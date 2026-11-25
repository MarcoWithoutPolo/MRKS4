#pragma once
// Binary contract between ps4-relinker output and libkernel's runtime hooks.
//
// The relinker writes these structures into the translated executable and emits machine
// code that calls the hooks below; libkernel implements them. Both sides include this
// header, so any layout change here must bump kStartInfoVersion.
//
// Everything here is our own design (no PS4 SDK structures).
//
// Runtime hooks exported by libkernel (host ABI, never called by name from guest code):
//
//   void ps4_start(const ps4::rt::StartInfo*)              process entry, never returns
//   void ps4_trap_syscall(ps4::rt::GuestFrame*, uint64_t)  patched `syscall`
//   void ps4_trap_fs_load(ps4::rt::GuestFrame*, uint64_t)  patched `mov r64, fs:[disp32]`
//   void ps4_unresolved_import(const char*)                import with no native export

#include <cstddef>
#include <cstdint>

namespace ps4::rt {

inline constexpr const char* kStartSymbol = "ps4_start";
inline constexpr const char* kTrapSyscallSymbol = "ps4_trap_syscall";
inline constexpr const char* kTrapFsLoadSymbol = "ps4_trap_fs_load";
inline constexpr const char* kUnresolvedImportSymbol = "ps4_unresolved_import";
inline constexpr const char* kRuntimeModule = "libkernel";

/// Bytes below the guest stack pointer that trampolines must not touch
/// (System V x86-64 red zone).
inline constexpr std::size_t kRedZone = 128;

/// Register state a trampoline saves before calling a trap hook, in memory order (lowest
/// address first). The trampoline pushes rflags, then rax ... r15, then stores xmm0-15
/// below them, so the hook receives a pointer to this structure. The hook may modify any
/// field; the trampoline restores all of them. The guest rsp at the trapped instruction is
/// `reinterpret_cast<uintptr_t>(frame) + sizeof(GuestFrame) + kRedZone`.
struct GuestFrame {
    std::uint64_t xmm[16][2];
    std::uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    std::uint64_t rdi, rsi, rbp, rbx, rdx, rcx, rax;
    std::uint64_t rflags;
};
static_assert(sizeof(GuestFrame) == 16 * 16 + 16 * 8, "GuestFrame layout is fixed");

/// Order in which trampolines push GPRs (x86 register numbers; 4 = rsp is never saved).
inline constexpr std::uint8_t kPushOrder[15] = {0, 1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

/// Field for x86 GPR number `reg` (0 = rax ... 15 = r15). rsp (4) has no slot: nullptr.
inline std::uint64_t* gpr(GuestFrame& f, unsigned reg) {
    switch (reg) {
        case 0: return &f.rax;
        case 1: return &f.rcx;
        case 2: return &f.rdx;
        case 3: return &f.rbx;
        case 5: return &f.rbp;
        case 6: return &f.rsi;
        case 7: return &f.rdi;
        case 8: return &f.r8;
        case 9: return &f.r9;
        case 10: return &f.r10;
        case 11: return &f.r11;
        case 12: return &f.r12;
        case 13: return &f.r13;
        case 14: return &f.r14;
        case 15: return &f.r15;
        default: return nullptr;
    }
}

inline constexpr std::uint64_t kFlagCarry = 1;

/// Second argument of ps4_trap_fs_load: destination register and fs displacement.
///   load:    dest = *(uint64_t*)(thread_pointer + displacement)   (mov r64, fs:[disp32])
///   address: dest = thread_pointer + displacement                 (fs base for any other
///            fs: instruction, which the relinker re-encodes as [dest + base + index*scale])
inline constexpr std::uint64_t kFsAddressOnly = std::uint64_t{1} << 40;
constexpr std::uint64_t encode_fs_load(unsigned dest_reg, std::int32_t displacement) {
    return (std::uint64_t{dest_reg} << 32) | static_cast<std::uint32_t>(displacement);
}
constexpr std::uint64_t encode_fs_address(unsigned dest_reg, std::int32_t displacement) {
    return encode_fs_load(dest_reg, displacement) | kFsAddressOnly;
}
constexpr bool fs_is_address_only(std::uint64_t info) { return (info & kFsAddressOnly) != 0; }
constexpr unsigned fs_load_reg(std::uint64_t info) { return static_cast<unsigned>((info >> 32) & 0xF); }
constexpr std::int32_t fs_load_disp(std::uint64_t info) {
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(info));
}

/// Thread-pointer layout (x86-64 "variant II", as on FreeBSD): fs:[0] holds the thread
/// pointer itself, and static TLS blocks sit below it. Every module linked into the image
/// has one: module k's block starts at `tp - offset_k`, where offsets accumulate in link
/// order (the executable first, so its block ends at the thread pointer):
///   offset_1 = static_tls_offset(memsz_1, align_1)
///   offset_k = next_static_tls_offset(offset_{k-1}, memsz_k, align_k)
/// TPOFF64 relocations of module k use -offset_k as the block base.
constexpr std::uint64_t next_static_tls_offset(std::uint64_t previous, std::uint64_t memsz,
                                               std::uint64_t align) {
    if (align == 0) align = 1;
    return (previous + memsz + align - 1) / align * align;
}
constexpr std::uint64_t static_tls_offset(std::uint64_t memsz, std::uint64_t align) {
    return next_static_tls_offset(0, memsz, align);
}

/// One module's static TLS block (module ids are 1-based: TlsModule[k-1] is module k, the
/// value R_X86_64_DTPMOD64 stores and __tls_get_addr receives). memsz may be 0.
struct TlsModule {
    std::uint64_t image;   ///< PT_TLS initialisation image (absolute), 0 if none
    std::uint64_t filesz;
    std::uint64_t memsz;
    std::uint64_t align;
    std::uint64_t offset;  ///< the block starts at thread_pointer - offset
};
static_assert(sizeof(TlsModule) == 40);

/// Argument of __tls_get_addr (general-dynamic TLS access).
struct TlsIndex {
    std::uint64_t module;  ///< 1-based TLS module id
    std::uint64_t offset;  ///< offset inside that module's block
};

/// A bundled module's initializer (its DT_INIT), run by ps4_start in this order before the
/// executable's entry point. System V call: int init(uint64_t args, const void* argp,
/// const void* start); ps4_start passes (0, nullptr, nullptr), as for a module loaded at
/// process start. A negative result is fatal.
struct ModuleInit {
    std::uint64_t init;  ///< absolute address
    std::uint64_t name;  ///< C string (diagnostics)
};
static_assert(sizeof(ModuleInit) == 16);

/// A bundled module linked into the image (every linked module except the executable), in
/// link order: LinkedModule[i] is linked module i + 1, whose module handle is i + 2 (the same
/// number as its TLS module id). A title that loads one of its own modules at run time
/// (sceKernelLoadStartModule) gets this already-linked, already-started copy.
struct LinkedModule {
    std::uint64_t name;  ///< C string: module name (module info, else file name without extension)
    std::uint64_t file;  ///< C string: DT_SONAME file name ("libc.prx"), 0 if the module has none
};
static_assert(sizeof(LinkedModule) == 16);

/// *target = *slot + addend, applied by ps4_start before the guest runs. `slot` is an IAT
/// entry the Windows loader filled with a DLL export address.
struct ImportFixup {
    std::uint64_t target;
    std::uint64_t slot;
    std::int64_t addend;
};
static_assert(sizeof(ImportFixup) == 24);

inline constexpr std::uint32_t kStartInfoMagic = 0x54524C50;  // "PLRT"
inline constexpr std::uint32_t kStartInfoVersion = 5;

/// Written into the executable by the relinker; all addresses are absolute (the image is
/// never relocated, see pe_emitter.hpp).
struct StartInfo {
    std::uint32_t magic;
    std::uint32_t version;
    std::uint64_t guest_entry;  ///< System V: int entry(GuestParams*, void (*exit_handler)())
    std::uint64_t fixups;       ///< ImportFixup[fixup_count]
    std::uint64_t fixup_count;
    std::uint64_t tls_modules;  ///< TlsModule[tls_module_count], one per linked module
    std::uint64_t tls_module_count;
    std::uint64_t module_inits;  ///< ModuleInit[module_init_count], in call order
    std::uint64_t module_init_count;
    std::uint64_t proc_param;  ///< the executable's PT_SCE_PROCPARAM (absolute), 0 if none
    std::uint64_t app0_dir;    ///< UTF-8 C string: host folder mounted read-only as /app0, 0 if none
    std::uint64_t modules;     ///< LinkedModule[module_count]
    std::uint64_t module_count;
};
static_assert(sizeof(StartInfo) == 96);

// ---------------------------------------------------------------------------
// Guest process entry (what ps4_start hands to the ELF entry point, `_start`)
// ---------------------------------------------------------------------------
// The PS4 OS is FreeBSD-derived, so we follow the FreeBSD amd64 process start layout:
//
//   rdi -> uint64_t block[] = { argc, argv[0] .. argv[argc-1], 0,
//                               envp[0] .. envp[n-1], 0,
//                               auxv: (type, value) pairs ..., AT_NULL, 0 }
//   rsi == rdx == cleanup function (System V ABI, no arguments) for atexit(); FreeBSD's
//                 loader passes it in rsi, the generic x86-64 psABI in rdx: both are set.
//   rsp: 16-byte aligned before the call, i.e. a normal System V function call.
//
// Not verified against a retail PS4 `_start` yet: run `ps4-relinker <eboot.elf> --dump-entry`
// to see which of these registers the title's entry code actually reads.
inline constexpr std::uint64_t kAtNull = 0;
inline constexpr std::uint64_t kAtPageSize = 6;  // AT_PAGESZ
inline constexpr std::uint64_t kAtEntry = 9;     // AT_ENTRY
inline constexpr std::uint64_t kGuestPageSize = 0x4000;  // PS4 pages are 16 KiB

}  // namespace ps4::rt
