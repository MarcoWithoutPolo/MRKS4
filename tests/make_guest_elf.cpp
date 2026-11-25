// Writes a small, fully synthetic PS4 ELF (no console code or data) for end-to-end tests:
//
//   make_guest_elf <out.elf> ok|unresolved|stub
//   make_guest_elf <out.elf> module <out_module.elf>
//
// The guest entry point (System V, called by libkernel's ps4_start) checks, in order:
//   1. rdi points at GuestParams with argc == 1                          (exit 1)
//   2. `syscall` getpid (FreeBSD #20) succeeds: CF clear, rax != 0        (exit 2)
//   3. fs:[0] is a self pointer                                          (exit 3)
//   4. a static TLS variable (R_X86_64_TPOFF64) holds its initial value 42 (exit 4)
//   5. a pointer fixed up by R_X86_64_RELATIVE points at 0x1234           (exit 5)
//   6. sceKernelGetProcessTime, imported by NID, is monotonic             (exit 6)
//   7. process-entry ABI: rdi -> {argc, argv[0]="eboot..", NULL, NULL (envp),
//      AT_PAGESZ 0x4000, ...}, rsi == rdx == cleanup function            (exit 7)
//   8. generic fs: forms: fs:[rcx], read-modify-write fs:[disp32],
//      fs:[rcx + rdx*4]                                                  (exit 8)
// then calls the cleanup function (as atexit would) and returns 42. Variant "unresolved" then calls a NID of a module we have no library
// for; variant "stub" calls sceKernelReportUnpatchedFunctionCall (a PS4_UNIMPLEMENTED stub).
// Both must abort loudly. Variant "module" also writes a bundled module (PRX) libSceTestMod
// whose DT_INIT stores 7 and whose exported function returns its own TLS value (0x30, read
// through libkernel's __tls_get_addr) + 7; the guest checks it gets 0x37            (exit 9)

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace {

// ELF constants (format facts).
constexpr std::uint16_t ET_SCE_DYNEXEC = 0xFE10, ET_SCE_DYNAMIC = 0xFE18;
constexpr std::int64_t DT_NEEDED = 1, DT_INIT = 12, DT_SONAME = 14, DT_SCE_MODULE_INFO = 0x6100000D,
                       DT_SCE_EXPORT_LIB = 0x61000013;
constexpr std::uint32_t R_DTPMOD64 = 16, R_DTPOFF64 = 17;
constexpr std::uint32_t PT_LOAD = 1, PT_DYNAMIC = 2, PT_TLS = 7, PT_SCE_DYNLIBDATA = 0x61000000;
constexpr std::uint32_t PF_X = 1, PF_W = 2, PF_R = 4;
constexpr std::int64_t DT_NULL = 0, DT_SCE_NEEDED_MODULE = 0x6100000F, DT_SCE_IMPORT_LIB = 0x61000015,
                       DT_SCE_JMPREL = 0x61000029, DT_SCE_PLTRELSZ = 0x6100002D, DT_SCE_RELA = 0x6100002F,
                       DT_SCE_RELASZ = 0x61000031, DT_SCE_RELAENT = 0x61000033, DT_SCE_STRTAB = 0x61000035,
                       DT_SCE_STRSZ = 0x61000037, DT_SCE_SYMTAB = 0x61000039, DT_SCE_SYMENT = 0x6100003B,
                       DT_SCE_SYMTABSZ = 0x6100003F;
constexpr std::uint32_t R_JUMP_SLOT = 7, R_RELATIVE = 8, R_TPOFF64 = 18;
constexpr std::uint8_t STT_FUNC = 2, STT_TLS = 6;

// Guest memory map (ELF vaddrs; the relinker loads ET_SCE_DYNEXEC at 0x400000).
constexpr std::uint64_t kText = 0x0000;
constexpr std::uint64_t kData = 0x4000;
constexpr std::uint64_t kGotTime = kData + 0x00;   // JUMP_SLOT sceKernelGetProcessTime
constexpr std::uint64_t kGotOther = kData + 0x08;  // JUMP_SLOT variant import
constexpr std::uint64_t kTpoff = kData + 0x10;     // TPOFF64 of the TLS variable
constexpr std::uint64_t kRelPtr = kData + 0x18;    // RELATIVE -> kMagic
constexpr std::uint64_t kMagic = kData + 0x20;     // 0x1234
constexpr std::uint64_t kTlsImage = kData + 0x80;  // PT_TLS: 4 bytes init (42), 16 bytes total

class Bytes {
public:
    std::vector<std::uint8_t> b;
    void put(std::size_t at, std::uint64_t v, std::size_t n) {
        if (b.size() < at + n) b.resize(at + n, 0);
        for (std::size_t i = 0; i < n; ++i) b[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
    }
    void raw(std::size_t at, const std::vector<std::uint8_t>& v) {
        if (b.size() < at + v.size()) b.resize(at + v.size(), 0);
        for (std::size_t i = 0; i < v.size(); ++i) b[at + i] = v[i];
    }
};

/// Minimal assembler: raw bytes, rel32 jumps to labels, rip-relative disp32 to vaddrs.
class Asm {
public:
    explicit Asm(std::uint64_t vaddr) : vaddr_(vaddr) {}
    std::vector<std::uint8_t> code;

    void op(std::initializer_list<std::uint8_t> bytes) { code.insert(code.end(), bytes); }
    void imm32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) code.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
    /// disp32 for [rip + disp] where the disp is the instruction's last field.
    void rip(std::uint64_t target) {
        const std::uint64_t next = vaddr_ + code.size() + 4;
        imm32(static_cast<std::uint32_t>(static_cast<std::int64_t>(target - next)));
    }
    /// disp32 for [rip + disp] followed by an immediate of `imm_size` bytes.
    void rip_imm(std::uint64_t target, std::size_t imm_size) {
        const std::uint64_t next = vaddr_ + code.size() + 4 + imm_size;
        imm32(static_cast<std::uint32_t>(static_cast<std::int64_t>(target - next)));
    }
    void label(const std::string& name) { labels_[name] = code.size(); }
    void jcc(std::uint8_t cc, const std::string& target) {  // 0F 8x rel32
        op({0x0F, static_cast<std::uint8_t>(0x80 | cc)});
        ref(target);
    }
    void jmp(const std::string& target) {
        op({0xE9});
        ref(target);
    }
    void finish() {
        for (const auto& [at, name] : refs_) {
            const auto rel = static_cast<std::int64_t>(labels_.at(name)) - static_cast<std::int64_t>(at + 4);
            for (int i = 0; i < 4; ++i) code[at + i] = static_cast<std::uint8_t>(static_cast<std::uint64_t>(rel) >> (8 * i));
        }
    }

private:
    void ref(const std::string& name) {
        refs_.emplace_back(code.size(), name);
        imm32(0);
    }
    std::uint64_t vaddr_;
    std::map<std::string, std::size_t> labels_;
    std::vector<std::pair<std::size_t, std::string>> refs_;
};

constexpr std::uint8_t JB = 0x2, JE = 0x4, JNE = 0x5;

std::vector<std::uint8_t> guest_code(const std::string& variant) {
    Asm a(kText);
    a.op({0x53});                                // push rbx
    a.op({0x41, 0x54});                          // push r12
    a.op({0x41, 0x55});                          // push r13   (rsp now 16-byte aligned)
    // 1. params
    a.op({0x48, 0x83, 0x3F, 0x01});              // cmp qword [rdi], 1
    a.jcc(JNE, "fail1");
    // 7. rest of the process-entry ABI (before rdi/rsi/rdx are reused)
    a.op({0x49, 0x89, 0xF5});                    // mov r13, rsi   (cleanup, called at the end)
    a.op({0x48, 0x39, 0xD6});                    // cmp rsi, rdx
    a.jcc(JNE, "fail7");
    a.op({0x48, 0x85, 0xF6});                    // test rsi, rsi
    a.jcc(JE, "fail7");
    a.op({0x48, 0x8B, 0x47, 0x08});              // mov rax, [rdi+8]      argv[0]
    a.op({0x80, 0x38, 0x65});                    // cmp byte [rax], 'e'
    a.jcc(JNE, "fail7");
    a.op({0x48, 0x83, 0x7F, 0x10, 0x00});        // cmp qword [rdi+16], 0 argv terminator
    a.jcc(JNE, "fail7");
    a.op({0x48, 0x83, 0x7F, 0x18, 0x00});        // cmp qword [rdi+24], 0 empty envp
    a.jcc(JNE, "fail7");
    a.op({0x48, 0x83, 0x7F, 0x20, 0x06});        // cmp qword [rdi+32], 6 AT_PAGESZ
    a.jcc(JNE, "fail7");
    a.op({0x48, 0x81, 0x7F, 0x28, 0x00, 0x40, 0x00, 0x00});  // cmp qword [rdi+40], 0x4000
    a.jcc(JNE, "fail7");
    // 2. getpid via raw syscall (FreeBSD wrapper shape)
    a.op({0xB8, 0x14, 0x00, 0x00, 0x00});        // mov eax, 20
    a.op({0x49, 0x89, 0xCA});                    // mov r10, rcx
    a.op({0x0F, 0x05});                          // syscall
    a.jcc(JB, "fail2");                          // CF set -> error
    a.op({0x48, 0x85, 0xC0});                    // test rax, rax
    a.jcc(JE, "fail2");
    // 3. fs:[0] self pointer
    a.op({0x64, 0x48, 0x8B, 0x1C, 0x25, 0x00, 0x00, 0x00, 0x00});  // mov rbx, fs:[0]
    a.op({0x48, 0x39, 0x1B});                    // cmp [rbx], rbx
    a.jcc(JNE, "fail3");
    // 4. static TLS variable
    a.op({0x48, 0x8B, 0x05});                    // mov rax, [rip + tpoff]
    a.rip(kTpoff);
    a.op({0x8B, 0x04, 0x03});                    // mov eax, [rbx + rax]
    a.op({0x83, 0xF8, 0x2A});                    // cmp eax, 42
    a.jcc(JNE, "fail4");
    // 8. generic fs: forms against the same TLS block (tp-16: 42, tp-12: 0)
    a.op({0x48, 0xC7, 0xC1, 0xF0, 0xFF, 0xFF, 0xFF});  // mov rcx, -16
    a.op({0x64, 0x8B, 0x01});                    // mov eax, dword ptr fs:[rcx]
    a.op({0x83, 0xF8, 0x2A});                    // cmp eax, 42
    a.jcc(JNE, "fail8");
    a.op({0x64, 0x83, 0x04, 0x25, 0xF4, 0xFF, 0xFF, 0xFF, 0x05});  // add dword ptr fs:[-12], 5
    a.op({0xBA, 0x01, 0x00, 0x00, 0x00});        // mov edx, 1
    a.op({0x64, 0x8B, 0x04, 0x91});              // mov eax, dword ptr fs:[rcx + rdx*4]
    a.op({0x83, 0xF8, 0x05});                    // cmp eax, 5
    a.jcc(JNE, "fail8");
    // 5. RELATIVE-relocated pointer
    a.op({0x48, 0x8B, 0x05});                    // mov rax, [rip + relptr]
    a.rip(kRelPtr);
    a.op({0x48, 0x81, 0x38, 0x34, 0x12, 0x00, 0x00});  // cmp qword [rax], 0x1234
    a.jcc(JNE, "fail5");
    // 6. imported function, twice
    a.op({0xFF, 0x15});                          // call [rip + got_time]
    a.rip(kGotTime);
    a.op({0x49, 0x89, 0xC4});                    // mov r12, rax
    a.op({0xFF, 0x15});                          // call [rip + got_time]
    a.rip(kGotTime);
    a.op({0x4C, 0x39, 0xE0});                    // cmp rax, r12
    a.jcc(JB, "fail6");
    if (variant == "module") {
        a.op({0xFF, 0x15});                      // call [rip + got_other]  (bundled module)
        a.rip(kGotOther);
        a.op({0x83, 0xF8, 0x37});                // cmp eax, 0x37
        a.jcc(JNE, "fail9");
    } else if (variant != "ok") {
        a.op({0xFF, 0x15});                      // call [rip + got_other]  (must abort)
        a.rip(kGotOther);
    }
    a.op({0x41, 0xFF, 0xD5});                    // call r13   (cleanup, as atexit would)
    a.op({0xB8, 0x2A, 0x00, 0x00, 0x00});        // mov eax, 42
    a.jmp("done");
    for (int i = 1; i <= 9; ++i) {
        a.label("fail" + std::to_string(i));
        a.op({0xB8, static_cast<std::uint8_t>(i), 0x00, 0x00, 0x00});  // mov eax, i
        a.jmp("done");
    }
    a.label("done");
    a.op({0x41, 0x5D});                          // pop r13
    a.op({0x41, 0x5C});                          // pop r12
    a.op({0x5B});                                // pop rbx
    a.op({0xC3});                                // ret
    a.finish();
    return a.code;
}

std::vector<std::uint8_t> build(const std::string& variant) {
    Bytes f;
    const auto code = guest_code(variant);

    // ---- dynlib data: strings, symbols, relocations --------------------------------------
    std::string strtab(1, '\0');
    auto str = [&](const std::string& s) {
        const auto off = strtab.size();
        strtab += s;
        strtab.push_back('\0');
        return static_cast<std::uint64_t>(off);
    };
    const auto s_kernel = str("libkernel");
    const auto s_second_mod = str(variant == "module" ? "libSceTestMod" : "libSceNoNativeLib");
    const auto s_time = str("4J2sUJmuHZQ#B#B");  // sceKernelGetProcessTime, libkernel
    // "AAAAAAAAAAA" is a made-up NID in a module we have no native library for.
    const auto s_other = str(variant == "stub"     ? "M0z6Dr6TNnM#B#B"   // sceKernelReportUnpatchedFunctionCall
                             : variant == "module" ? "TestModFunc#C#C"   // exported by libSceTestMod
                                                   : "AAAAAAAAAAA#C#C");
    const auto s_tls = str("guest_tls_var");

    constexpr std::size_t kDynlib = 0x4000, kSym = 24, kRela = 24;
    const std::size_t symtab = (strtab.size() + 7) & ~std::size_t{7};
    const std::size_t nsym = 4;
    const std::size_t jmprel = symtab + nsym * kSym;
    const std::size_t rela = jmprel + 2 * kRela;
    const std::size_t dynlib_size = rela + 2 * kRela;
    f.raw(kDynlib, std::vector<std::uint8_t>(strtab.begin(), strtab.end()));
    auto sym = [&](std::size_t i, std::uint64_t name, std::uint8_t type, std::uint16_t shndx, std::uint64_t value) {
        const std::size_t at = kDynlib + symtab + i * kSym;
        f.put(at + 0, name, 4);
        f.put(at + 4, (1u << 4) | type, 1);  // STB_GLOBAL
        f.put(at + 6, shndx, 2);
        f.put(at + 8, value, 8);
        f.put(at + 16, 0, 8);
    };
    sym(0, 0, 0, 0, 0);
    sym(1, s_time, STT_FUNC, 0, 0);
    sym(2, s_other, STT_FUNC, 0, 0);
    sym(3, s_tls, STT_TLS, 1, 0);  // defined: offset 0 in the TLS block
    auto rel = [&](std::size_t at, std::uint64_t off, std::uint64_t s, std::uint32_t type, std::int64_t addend) {
        f.put(at + 0, off, 8);
        f.put(at + 8, (s << 32) | type, 8);
        f.put(at + 16, static_cast<std::uint64_t>(addend), 8);
    };
    rel(kDynlib + jmprel, kGotTime, 1, R_JUMP_SLOT, 0);
    rel(kDynlib + jmprel + kRela, kGotOther, 2, R_JUMP_SLOT, 0);
    rel(kDynlib + rela, kTpoff, 3, R_TPOFF64, 0);
    rel(kDynlib + rela + kRela, kRelPtr, 0, R_RELATIVE, static_cast<std::int64_t>(kMagic));

    // ---- dynamic table -------------------------------------------------------------------
    constexpr std::size_t kDyn = 0x3000;
    const std::vector<std::pair<std::int64_t, std::uint64_t>> dyn = {
        {DT_SCE_NEEDED_MODULE, (1ull << 48) | (1ull << 40) | s_kernel},
        {DT_SCE_NEEDED_MODULE, (2ull << 48) | (1ull << 40) | s_second_mod},
        {DT_SCE_IMPORT_LIB, (1ull << 48) | (1ull << 32) | s_kernel},
        {DT_SCE_IMPORT_LIB, (2ull << 48) | (1ull << 32) | s_second_mod},
        {DT_SCE_STRTAB, 0},
        {DT_SCE_STRSZ, strtab.size()},
        {DT_SCE_SYMTAB, symtab},
        {DT_SCE_SYMTABSZ, nsym * kSym},
        {DT_SCE_SYMENT, kSym},
        {DT_SCE_JMPREL, jmprel},
        {DT_SCE_PLTRELSZ, 2 * kRela},
        {DT_SCE_RELA, rela},
        {DT_SCE_RELASZ, 2 * kRela},
        {DT_SCE_RELAENT, kRela},
        {DT_NULL, 0},
    };
    for (std::size_t i = 0; i < dyn.size(); ++i) {
        f.put(kDyn + 16 * i, static_cast<std::uint64_t>(dyn[i].first), 8);
        f.put(kDyn + 16 * i + 8, dyn[i].second, 8);
    }

    // ---- segments ------------------------------------------------------------------------
    constexpr std::size_t kTextOff = 0x1000, kDataOff = 0x2000;
    f.raw(kTextOff, code);
    f.put(kDataOff + (kMagic - kData), 0x1234, 8);
    f.put(kDataOff + (kTlsImage - kData), 42, 4);

    struct Ph { std::uint32_t type, flags; std::uint64_t off, vaddr, filesz, memsz, align; };
    const std::vector<Ph> phs = {
        {PT_LOAD, PF_R | PF_X, kTextOff, kText, code.size(), code.size(), 0x4000},
        {PT_LOAD, PF_R | PF_W, kDataOff, kData, 0x100, 0x1000, 0x4000},
        {PT_TLS, PF_R, kDataOff + (kTlsImage - kData), kTlsImage, 4, 16, 8},
        {PT_DYNAMIC, PF_R | PF_W, kDyn, 0, dyn.size() * 16, dyn.size() * 16, 8},
        {PT_SCE_DYNLIBDATA, PF_R, kDynlib, 0, dynlib_size, 0, 0x10},
    };

    // ---- ELF header ----------------------------------------------------------------------
    f.raw(0, {0x7F, 'E', 'L', 'F', 2, 1, 1, 9});
    f.put(16, ET_SCE_DYNEXEC, 2);
    f.put(18, 62, 2);  // x86-64
    f.put(20, 1, 4);
    f.put(24, kText, 8);  // e_entry
    f.put(32, 64, 8);     // e_phoff
    f.put(52, 64, 2);
    f.put(54, 56, 2);
    f.put(56, phs.size(), 2);
    for (std::size_t i = 0; i < phs.size(); ++i) {
        const std::size_t at = 64 + 56 * i;
        f.put(at + 0, phs[i].type, 4);
        f.put(at + 4, phs[i].flags, 4);
        f.put(at + 8, phs[i].off, 8);
        f.put(at + 16, phs[i].vaddr, 8);
        f.put(at + 24, phs[i].vaddr, 8);
        f.put(at + 32, phs[i].filesz, 8);
        f.put(at + 40, phs[i].memsz, 8);
        f.put(at + 48, phs[i].align, 8);
    }
    if (f.b.size() < kDynlib + dynlib_size) f.b.resize(kDynlib + dynlib_size, 0);
    return f.b;
}

// ---- Bundled module (PRX) for variant "module" ----------------------------------------------
constexpr std::uint64_t kModInitFlag = 0x4000;  // u32 set by DT_INIT
constexpr std::uint64_t kModGotTls = 0x4008;    // JUMP_SLOT __tls_get_addr
constexpr std::uint64_t kModTlsIndex = 0x4010;  // {DTPMOD64, DTPOFF64} of the module's TLS var
constexpr std::uint64_t kModTlsImage = 0x4080;  // PT_TLS: 4 bytes init (0x30), 16 bytes total
constexpr std::uint64_t kModFunc = 0x40;

std::vector<std::uint8_t> module_code() {
    Asm a(0);
    // DT_INIT at 0: int init(args, argp, start)
    a.op({0xC7, 0x05});                          // mov dword [rip + flag], 7
    a.rip_imm(kModInitFlag, 4);
    a.imm32(7);
    a.op({0x31, 0xC0});                          // xor eax, eax
    a.op({0xC3});                                // ret
    while (a.code.size() < kModFunc) a.op({0xCC});
    // TestModFunc at 0x40: returns *__tls_get_addr(&index) + flag
    a.op({0x48, 0x83, 0xEC, 0x08});              // sub rsp, 8   (re-align for the call)
    a.op({0x48, 0x8D, 0x3D});                    // lea rdi, [rip + tls_index]
    a.rip(kModTlsIndex);
    a.op({0xFF, 0x15});                          // call [rip + got___tls_get_addr]
    a.rip(kModGotTls);
    a.op({0x8B, 0x00});                          // mov eax, [rax]
    a.op({0x03, 0x05});                          // add eax, [rip + flag]
    a.rip(kModInitFlag);
    a.op({0x48, 0x83, 0xC4, 0x08});              // add rsp, 8
    a.op({0xC3});                                // ret
    a.finish();
    return a.code;
}

std::vector<std::uint8_t> build_module() {
    Bytes f;
    const auto code = module_code();
    std::string strtab(1, '\0');
    auto str = [&](const std::string& s) {
        const auto off = strtab.size();
        strtab += s;
        strtab.push_back('\0');
        return static_cast<std::uint64_t>(off);
    };
    const auto s_self = str("libSceTestMod");
    const auto s_kernel = str("libkernel");
    const auto s_kprx = str("libkernel.prx");
    const auto s_soname = str("libSceTestMod.prx");
    const auto s_tls_get = str("vNe1w4diLCs#B#B");  // __tls_get_addr, libkernel
    const auto s_func = str("TestModFunc#A#A");     // export library 0, module 0

    constexpr std::size_t kDynlib = 0x4000, kSym = 24, kRela = 24;
    const std::size_t symtab = (strtab.size() + 7) & ~std::size_t{7};
    const std::size_t nsym = 4;
    const std::size_t jmprel = symtab + nsym * kSym;
    const std::size_t rela = jmprel + 1 * kRela;
    const std::size_t dynlib_size = rela + 2 * kRela;
    f.raw(kDynlib, std::vector<std::uint8_t>(strtab.begin(), strtab.end()));
    auto sym = [&](std::size_t i, std::uint64_t name, std::uint8_t bind, std::uint8_t type, std::uint16_t shndx,
                   std::uint64_t value) {
        const std::size_t at = kDynlib + symtab + i * kSym;
        f.put(at + 0, name, 4);
        f.put(at + 4, static_cast<std::uint64_t>((bind << 4) | type), 1);
        f.put(at + 6, shndx, 2);
        f.put(at + 8, value, 8);
        f.put(at + 16, 0, 8);
    };
    sym(0, 0, 0, 0, 0, 0);
    sym(1, s_tls_get, 1, STT_FUNC, 0, 0);       // global, undefined
    sym(2, s_func, 1, STT_FUNC, 1, kModFunc);   // global, defined: the export
    sym(3, 0, 0, STT_TLS, 1, 0);                // local TLS variable at offset 0
    auto rel = [&](std::size_t at, std::uint64_t off, std::uint64_t s, std::uint32_t type) {
        f.put(at + 0, off, 8);
        f.put(at + 8, (s << 32) | type, 8);
        f.put(at + 16, 0, 8);
    };
    rel(kDynlib + jmprel, kModGotTls, 1, R_JUMP_SLOT);
    rel(kDynlib + rela, kModTlsIndex, 3, R_DTPMOD64);
    rel(kDynlib + rela + kRela, kModTlsIndex + 8, 3, R_DTPOFF64);

    constexpr std::size_t kDyn = 0x3000;
    const std::vector<std::pair<std::int64_t, std::uint64_t>> dyn = {
        {DT_NEEDED, s_kprx},
        {DT_SONAME, s_soname},
        {DT_INIT, 0},
        {DT_SCE_MODULE_INFO, (1ull << 40) | (1ull << 32) | s_self},
        {DT_SCE_EXPORT_LIB, (1ull << 32) | s_self},
        {DT_SCE_NEEDED_MODULE, (1ull << 48) | (1ull << 40) | s_kernel},
        {DT_SCE_IMPORT_LIB, (1ull << 48) | (1ull << 32) | s_kernel},
        {DT_SCE_STRTAB, 0},
        {DT_SCE_STRSZ, strtab.size()},
        {DT_SCE_SYMTAB, symtab},
        {DT_SCE_SYMTABSZ, nsym * kSym},
        {DT_SCE_SYMENT, kSym},
        {DT_SCE_JMPREL, jmprel},
        {DT_SCE_PLTRELSZ, 1 * kRela},
        {DT_SCE_RELA, rela},
        {DT_SCE_RELASZ, 2 * kRela},
        {DT_SCE_RELAENT, kRela},
        {DT_NULL, 0},
    };
    for (std::size_t i = 0; i < dyn.size(); ++i) {
        f.put(kDyn + 16 * i, static_cast<std::uint64_t>(dyn[i].first), 8);
        f.put(kDyn + 16 * i + 8, dyn[i].second, 8);
    }

    constexpr std::size_t kTextOff = 0x1000, kDataOff = 0x2000;
    f.raw(kTextOff, code);
    f.put(kDataOff + (kModTlsImage - kData), 0x30, 4);
    struct Ph { std::uint32_t type, flags; std::uint64_t off, vaddr, filesz, memsz, align; };
    const std::vector<Ph> phs = {
        {PT_LOAD, PF_R | PF_X, kTextOff, 0, code.size(), code.size(), 0x4000},
        {PT_LOAD, PF_R | PF_W, kDataOff, kData, 0x100, 0x1000, 0x4000},
        {PT_TLS, PF_R, kDataOff + (kModTlsImage - kData), kModTlsImage, 4, 16, 8},
        {PT_DYNAMIC, PF_R | PF_W, kDyn, 0, dyn.size() * 16, dyn.size() * 16, 8},
        {PT_SCE_DYNLIBDATA, PF_R, kDynlib, 0, dynlib_size, 0, 0x10},
    };
    f.raw(0, {0x7F, 'E', 'L', 'F', 2, 1, 1, 9});
    f.put(16, ET_SCE_DYNAMIC, 2);
    f.put(18, 62, 2);
    f.put(20, 1, 4);
    f.put(24, 0, 8);
    f.put(32, 64, 8);
    f.put(52, 64, 2);
    f.put(54, 56, 2);
    f.put(56, phs.size(), 2);
    for (std::size_t i = 0; i < phs.size(); ++i) {
        const std::size_t at = 64 + 56 * i;
        f.put(at + 0, phs[i].type, 4);
        f.put(at + 4, phs[i].flags, 4);
        f.put(at + 8, phs[i].off, 8);
        f.put(at + 16, phs[i].vaddr, 8);
        f.put(at + 24, phs[i].vaddr, 8);
        f.put(at + 32, phs[i].filesz, 8);
        f.put(at + 40, phs[i].memsz, 8);
        f.put(at + 48, phs[i].align, 8);
    }
    if (f.b.size() < kDynlib + dynlib_size) f.b.resize(kDynlib + dynlib_size, 0);
    return f.b;
}

bool write_file(const char* path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string variant = argc >= 3 ? argv[2] : "";
    const bool module = variant == "module";
    if (argc != (module ? 4 : 3)) {
        std::fprintf(stderr, "usage: make_guest_elf <out.elf> ok|unresolved|stub\n"
                             "       make_guest_elf <out.elf> module <out_module.elf>\n");
        return 1;
    }
    if (variant != "ok" && variant != "unresolved" && variant != "stub" && !module) {
        std::fprintf(stderr, "unknown variant '%s'\n", argv[2]);
        return 1;
    }
    if (!write_file(argv[1], build(variant))) return 1;
    if (module && !write_file(argv[3], build_module())) return 1;
    return 0;
}
