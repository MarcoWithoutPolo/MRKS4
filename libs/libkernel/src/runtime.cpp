// libkernel runtime: process start, trap hooks for relinker-patched instructions, guest TLS.
// Contract with the relinker: ps4/runtime_abi.hpp.

#include "ps4/libkernel_runtime.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>

#if defined(_WIN32)
#  include <process.h>
#else
#  include <unistd.h>
#endif

namespace {

namespace rt = ps4::rt;

// Bytes reserved at and above the thread pointer. fs:[0] is the self pointer; the rest is
// zero until a guest-visible field is modelled.
constexpr std::size_t kTcbSize = 0x100;

// FreeBSD system call numbers (public ABI) handled natively.
constexpr std::uint64_t kSysGetpid = 20;

struct TlsTemplate {
    const std::uint8_t* image = nullptr;
    std::size_t filesz = 0;
    std::size_t memsz = 0;
    std::size_t align = 1;
};

std::mutex g_tls_mutex;
TlsTemplate g_tls;

struct ThreadBlock {
    std::uint8_t* base = nullptr;
    std::size_t align = 16;
    std::uint8_t* tp = nullptr;
    ThreadBlock() = default;
    ThreadBlock(const ThreadBlock&) = delete;
    ThreadBlock& operator=(const ThreadBlock&) = delete;
    ~ThreadBlock() {
        if (base != nullptr) ::operator delete(base, std::align_val_t{align});
    }
};
thread_local ThreadBlock t_block;

// Cleanup function handed to the guest entry (rsi/rdx); the guest registers it with
// atexit(). Nothing native needs tearing down yet besides flushing stdio.
void run_guest_exit_cleanup() { std::fflush(nullptr); }

void PS4_SYSV_ABI guest_exit_cleanup() {
    ps4::guest_call<&run_guest_exit_cleanup>("process cleanup (atexit)");
}

std::uint64_t host_pid() {
#if defined(_WIN32)
    return static_cast<std::uint64_t>(_getpid());
#else
    return static_cast<std::uint64_t>(getpid());
#endif
}

}  // namespace

namespace ps4::libkernel::rt {

void apply_fixups(const ps4::rt::ImportFixup* fixups, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        const auto& f = fixups[i];
        std::uint64_t value = 0;
        std::memcpy(&value, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(f.slot)),
                    sizeof value);
        value += static_cast<std::uint64_t>(f.addend);
        std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(f.target)), &value,
                    sizeof value);
    }
}

void set_tls_template(const void* image, std::size_t filesz, std::size_t memsz, std::size_t align) {
    if (filesz > memsz) throw std::invalid_argument("TLS template: filesz > memsz");
    if (align != 0 && (align & (align - 1)) != 0) {
        throw std::invalid_argument("TLS template: alignment is not a power of two");
    }
    const std::lock_guard<std::mutex> lock(g_tls_mutex);
    g_tls = {static_cast<const std::uint8_t*>(image), filesz, memsz, align == 0 ? 1 : align};
}

std::uint8_t* thread_pointer() {
    if (t_block.tp != nullptr) return t_block.tp;
    TlsTemplate t;
    {
        const std::lock_guard<std::mutex> lock(g_tls_mutex);
        t = g_tls;
    }
    const std::size_t offset = ps4::rt::static_tls_offset(t.memsz, t.align);
    const std::size_t align = std::max<std::size_t>(t.align, 16);
    const std::size_t total = offset + kTcbSize;
    auto* base = static_cast<std::uint8_t*>(::operator new(total, std::align_val_t{align}));
    std::memset(base, 0, total);
    if (t.filesz > 0) std::memcpy(base, t.image, t.filesz);  // block starts at tp - offset

    std::uint8_t* tp = base + offset;
    const auto self = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(tp));
    std::memcpy(tp, &self, sizeof self);  // fs:[0] == thread pointer
    t_block.base = base;
    t_block.align = align;
    t_block.tp = tp;
    return tp;
}

void handle_fs_load(ps4::rt::GuestFrame& frame, std::uint64_t info) {
    const unsigned reg = ps4::rt::fs_load_reg(info);
    const std::int32_t disp = ps4::rt::fs_load_disp(info);
    std::uint64_t* dest = ps4::rt::gpr(frame, reg);
    if (dest == nullptr) throw std::invalid_argument("fs load into rsp is not supported");

    std::uint8_t* tp = thread_pointer();
    if (ps4::rt::fs_is_address_only(info)) {
        // fs base for a re-encoded fs: instruction; the guest performs the access itself.
        *dest = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(tp)) +
                static_cast<std::uint64_t>(static_cast<std::int64_t>(disp));
        return;
    }
    std::size_t tls_offset = 0;
    {
        const std::lock_guard<std::mutex> lock(g_tls_mutex);
        tls_offset = ps4::rt::static_tls_offset(g_tls.memsz, g_tls.align);
    }
    const std::int64_t lo = -static_cast<std::int64_t>(tls_offset);
    const std::int64_t hi = static_cast<std::int64_t>(kTcbSize) - 8;
    if (disp < lo || disp > hi) {
        throw std::out_of_range("fs:[" + std::to_string(disp) +
                                "] is outside the modelled static TLS block and TCB");
    }
    std::memcpy(dest, tp + disp, sizeof *dest);
}

void handle_syscall(ps4::rt::GuestFrame& frame, std::uint64_t /*site*/) {
    switch (frame.rax) {
        case kSysGetpid:
            frame.rax = host_pid();
            frame.rflags &= ~ps4::rt::kFlagCarry;
            return;
        default: {
            const std::string fn = "syscall_" + std::to_string(frame.rax);
            PS4_UNIMPLEMENTED("libkernel", fn.c_str(), "syscall");
        }
    }
}

int run(const ps4::rt::StartInfo* info) {
    if (info == nullptr || info->magic != ps4::rt::kStartInfoMagic) {
        throw std::runtime_error("ps4_start: bad StartInfo (not produced by ps4-relinker?)");
    }
    if (info->version != ps4::rt::kStartInfoVersion) {
        throw std::runtime_error("ps4_start: StartInfo version " + std::to_string(info->version) +
                                 " does not match this libkernel (" +
                                 std::to_string(ps4::rt::kStartInfoVersion) + "); relink the title");
    }
    apply_fixups(reinterpret_cast<const ps4::rt::ImportFixup*>(static_cast<std::uintptr_t>(info->fixups)),
                 static_cast<std::size_t>(info->fixup_count));
    set_tls_template(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(info->tls_image)),
                     static_cast<std::size_t>(info->tls_filesz), static_cast<std::size_t>(info->tls_memsz),
                     static_cast<std::size_t>(info->tls_align));
    (void)thread_pointer();

    // The block (and the strings it points to) must stay valid for the whole process.
    static const std::vector<const char*> argv = {"eboot.bin"};
    static const std::vector<const char*> envp = {};
    static std::vector<std::uint64_t> block = build_entry_block(info->guest_entry, argv, envp);
    return call_guest_entry(info->guest_entry, block.data());
}

std::vector<std::uint64_t> build_entry_block(std::uint64_t entry, const std::vector<const char*>& argv,
                                             const std::vector<const char*>& envp) {
    auto ptr = [](const char* s) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(s)); };
    std::vector<std::uint64_t> b;
    b.push_back(argv.size());
    for (const char* a : argv) b.push_back(ptr(a));
    b.push_back(0);
    for (const char* e : envp) b.push_back(ptr(e));
    b.push_back(0);
    b.push_back(ps4::rt::kAtPageSize);
    b.push_back(ps4::rt::kGuestPageSize);
    b.push_back(ps4::rt::kAtEntry);
    b.push_back(entry);
    b.push_back(ps4::rt::kAtNull);
    b.push_back(0);
    return b;
}

std::uint64_t guest_cleanup_address() {
    return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&guest_exit_cleanup));
}

int call_guest_entry(std::uint64_t entry, std::uint64_t* block) {
    using GuestEntry = int (PS4_SYSV_ABI*)(std::uint64_t* ap, std::uint64_t cleanup_rsi,
                                          std::uint64_t cleanup_rdx);
    const auto fn = reinterpret_cast<GuestEntry>(static_cast<std::uintptr_t>(entry));
    const std::uint64_t cleanup = guest_cleanup_address();
    return fn(block, cleanup, cleanup);  // System V: rdi, rsi, rdx
}

}  // namespace ps4::libkernel::rt

extern "C" {

PS4_API void ps4_start(const ps4::rt::StartInfo* info) {
    int code = 0;
    try {
        code = ps4::libkernel::rt::run(info);
    } catch (const std::exception& e) {
        ps4::guest_fatal("ps4_start", e.what());
    }
    std::fflush(nullptr);
    std::exit(code);
}

PS4_API void ps4_trap_syscall(ps4::rt::GuestFrame* frame, std::uint64_t site) {
    try {
        ps4::libkernel::rt::handle_syscall(*frame, site);
    } catch (const std::exception& e) {
        ps4::guest_fatal("syscall trap", e.what());
    }
}

PS4_API void ps4_trap_fs_load(ps4::rt::GuestFrame* frame, std::uint64_t info) {
    try {
        ps4::libkernel::rt::handle_fs_load(*frame, info);
    } catch (const std::exception& e) {
        ps4::guest_fatal("fs trap", e.what());
    }
}

PS4_API void ps4_unresolved_import(const char* what) {
    const std::string msg = std::string("UNIMPLEMENTED: ") + (what != nullptr ? what : "?");
    std::fprintf(stderr, "[ps4] %s\n", msg.c_str());
    ps4::guest_fatal("unresolved import", msg.c_str());
}

}  // extern "C"
