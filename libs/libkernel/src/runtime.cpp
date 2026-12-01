// libkernel runtime: process start, trap hooks for relinker-patched instructions, guest TLS.
// Contract with the relinker: ps4/runtime_abi.hpp.

#include "ps4/libkernel_runtime.h"

#include "ps4/libkernel.h"
#include "ps4/survey.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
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

// The executable's process parameters (PT_SCE_PROCPARAM), set by ps4_start.
std::atomic<void*> g_proc_param{nullptr};

// Static TLS layout of every linked module (index k-1 = module k), fixed before the first
// thread pointer is created.
std::mutex g_tls_mutex;
std::vector<ps4::rt::TlsModule> g_tls;

std::size_t static_tls_size(const std::vector<ps4::rt::TlsModule>& mods) {
    std::size_t total = 0;
    for (const auto& m : mods) total = std::max<std::size_t>(total, static_cast<std::size_t>(m.offset));
    return total;
}

std::size_t static_tls_align(const std::vector<ps4::rt::TlsModule>& mods) {
    std::size_t align = 16;
    for (const auto& m : mods) align = std::max<std::size_t>(align, static_cast<std::size_t>(m.align));
    return align;
}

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

void set_tls_modules(const ps4::rt::TlsModule* modules, std::size_t count) {
    std::vector<ps4::rt::TlsModule> mods(modules, modules + count);
    std::uint64_t previous = 0;
    for (std::size_t k = 0; k < mods.size(); ++k) {
        auto& m = mods[k];
        const std::string which = "TLS module " + std::to_string(k + 1);
        if (m.align == 0) m.align = 1;
        if ((m.align & (m.align - 1)) != 0) throw std::invalid_argument(which + ": alignment is not a power of two");
        if (m.filesz > m.memsz) throw std::invalid_argument(which + ": filesz > memsz");
        if (m.offset < previous || m.offset < m.memsz || m.offset % m.align != 0) {
            throw std::invalid_argument(which + ": bad static offset");
        }
        previous = m.offset;
    }
    const std::lock_guard<std::mutex> lock(g_tls_mutex);
    g_tls = std::move(mods);
}

void set_tls_template(const void* image, std::size_t filesz, std::size_t memsz, std::size_t align) {
    const ps4::rt::TlsModule m{static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(image)), filesz, memsz,
                               align == 0 ? 1 : align, ps4::rt::static_tls_offset(memsz, align)};
    set_tls_modules(&m, 1);
}

std::uint8_t* thread_pointer() {
    if (t_block.tp != nullptr) return t_block.tp;
    std::vector<ps4::rt::TlsModule> mods;
    {
        const std::lock_guard<std::mutex> lock(g_tls_mutex);
        mods = g_tls;
    }
    const std::size_t offset = static_tls_size(mods);
    const std::size_t align = static_tls_align(mods);
    const std::size_t total = offset + kTcbSize;
    auto* base = static_cast<std::uint8_t*>(::operator new(total, std::align_val_t{align}));
    std::memset(base, 0, total);
    std::uint8_t* const tp_at = base + offset;
    for (const auto& m : mods) {  // module k's block starts at tp - offset_k
        if (m.filesz > 0) {
            std::memcpy(tp_at - m.offset, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(m.image)),
                        static_cast<std::size_t>(m.filesz));
        }
    }

    std::uint8_t* tp = tp_at;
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
        tls_offset = static_tls_size(g_tls);
    }
    const std::int64_t lo = -static_cast<std::int64_t>(tls_offset);
    const std::int64_t hi = static_cast<std::int64_t>(kTcbSize) - 8;
    if (disp < lo || disp > hi) {
        throw std::out_of_range("fs:[" + std::to_string(disp) +
                                "] is outside the modelled static TLS block and TCB");
    }
    std::memcpy(dest, tp + disp, sizeof *dest);
}

void set_proc_param(void* address) { g_proc_param.store(address); }

std::filesystem::path host_executable_dir() {
#if defined(_WIN32)
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    buf.resize(n);
    return std::filesystem::path(buf).parent_path();
#else
    return std::filesystem::read_symlink("/proc/self/exe").parent_path();
#endif
}

void mount_title_filesystem(const char* app0_dir) {
    if (app0_dir != nullptr && *app0_dir != '\0') {
        ps4::libkernel::mount("/app0", std::filesystem::path(reinterpret_cast<const char8_t*>(app0_dir)), true);
    }
    const auto root = host_executable_dir() / "ps4fs";
    for (const char* name : {"temp0", "download0", "data"}) {
        std::error_code ec;
        std::filesystem::create_directories(root / name, ec);
        if (ec) throw std::runtime_error("cannot create " + (root / name).string() + ": " + ec.message());
        ps4::libkernel::mount(std::string("/") + name, root / name, false);
    }
}

void* tls_get_addr(const ps4::rt::TlsIndex* index) {
    if (index == nullptr) throw std::invalid_argument("__tls_get_addr: null tls_index");
    std::uint64_t offset = 0;
    {
        const std::lock_guard<std::mutex> lock(g_tls_mutex);
        if (index->module == 0 || index->module > g_tls.size()) {
            throw std::out_of_range("__tls_get_addr: unknown TLS module " + std::to_string(index->module));
        }
        const auto& m = g_tls[static_cast<std::size_t>(index->module - 1)];
        if (index->offset >= std::max<std::uint64_t>(m.memsz, 1)) {
            throw std::out_of_range("__tls_get_addr: offset " + std::to_string(index->offset) +
                                    " outside TLS module " + std::to_string(index->module));
        }
        offset = m.offset;
    }
    return thread_pointer() - offset + index->offset;
}

void run_module_inits(const ps4::rt::ModuleInit* inits, std::size_t count) {
    using Init = int(PS4_SYSV_ABI*)(std::uint64_t args, const void* argp, const void* start);
    for (std::size_t i = 0; i < count; ++i) {
        const char* name = reinterpret_cast<const char*>(static_cast<std::uintptr_t>(inits[i].name));
        const auto fn = reinterpret_cast<Init>(static_cast<std::uintptr_t>(inits[i].init));
        const int result = fn(0, nullptr, nullptr);
        if (result < 0) {
            char buf[32];
            std::snprintf(buf, sizeof buf, "0x%08x", static_cast<unsigned>(result));
            throw std::runtime_error(std::string("module ") + (name ? name : "?") +
                                     ": initializer failed with " + buf);
        }
    }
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
    set_tls_modules(reinterpret_cast<const ps4::rt::TlsModule*>(static_cast<std::uintptr_t>(info->tls_modules)),
                    static_cast<std::size_t>(info->tls_module_count));
    set_proc_param(reinterpret_cast<void*>(static_cast<std::uintptr_t>(info->proc_param)));
    mount_title_filesystem(reinterpret_cast<const char*>(static_cast<std::uintptr_t>(info->app0_dir)));
    (void)thread_pointer();
    set_linked_modules(reinterpret_cast<const ps4::rt::LinkedModule*>(static_cast<std::uintptr_t>(info->modules)),
                       static_cast<std::size_t>(info->module_count));
    run_module_inits(reinterpret_cast<const ps4::rt::ModuleInit*>(static_cast<std::uintptr_t>(info->module_inits)),
                     static_cast<std::size_t>(info->module_init_count));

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

namespace ps4::libkernel {

void* sceKernelGetProcParam() { return g_proc_param.load(); }

}  // namespace ps4::libkernel

namespace {

/// Host-ABI half of ps4_unresolved_import. Normally logs and aborts (AGENTS.md §2); in survey
/// mode records the call and returns ps4::kSurveyFailure sign-extended to 64 bits. The import's
/// real return type is unknown: a pointer result sees a non-null bad value, not nullptr.
PS4_NOINLINE std::int64_t unresolved_import(const char* what) noexcept {
    const char* text = what != nullptr ? what : "?";
    if (ps4::libkernel::survey::enabled()) {
        ps4_survey_hit(nullptr, text, nullptr, nullptr);
        return static_cast<std::int64_t>(ps4::kSurveyFailure);
    }
    const std::string msg = std::string("UNIMPLEMENTED: ") + text;
    std::fprintf(stderr, "[ps4] %s\n", msg.c_str());
    ps4::guest_fatal("unresolved import", msg.c_str());
}

}  // namespace

namespace ps4::libkernel {
void install_crash_report();  // crash_report.cpp
}

extern "C" {

PS4_API void ps4_start(const ps4::rt::StartInfo* info) {
    int code = 0;
    try {
        ps4::libkernel::install_crash_report();  // a crash nobody handles says where it happened
        ps4::libkernel::survey::start();  // no-op unless PS4RL_SURVEY is set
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

PS4_API void* PS4_SYSV_ABI sceKernelGetProcParam(void) {
    return ps4::guest_call<&ps4::libkernel::sceKernelGetProcParam>("sceKernelGetProcParam");
}
PS4_REGISTER_NID("959qrazPIrg", "sceKernelGetProcParam", sceKernelGetProcParam);

// __tls_get_addr: general-dynamic TLS access from guest code (libkernel export).
PS4_API void* PS4_SYSV_ABI ps4___tls_get_addr(const ps4::rt::TlsIndex* index) {
    return ps4::guest_call<&ps4::libkernel::rt::tls_get_addr>("__tls_get_addr", index);
}
PS4_REGISTER_NID("vNe1w4diLCs", "__tls_get_addr", ps4___tls_get_addr);

// The relinker's stub loads the message into both rcx and rdi and jumps here with the guest's
// return address on the stack (no Win64 shadow space), so this entry is System V: it may
// return to the guest. It holds no C++ objects (MinGW emits no SEH tables for sysv_abi);
// the work is in the host-ABI unresolved_import(). Not a PS4 function: no NID registration
// (tools/check_repo.py RUNTIME_HOOKS).
PS4_API std::int64_t PS4_SYSV_ABI ps4_unresolved_import(const char* what) {
    return ps4::guest_call<&unresolved_import>("ps4_unresolved_import", what);
}

}  // extern "C"
