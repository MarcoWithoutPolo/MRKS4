#pragma once
// Builds a small, fully synthetic PS4-style ELF in memory for tests.
// No real PS4 binaries are ever used or committed (see AGENTS.md clean-room policy).
//
// Layout (file offsets):
//   0x0000 ELF header + program headers
//   0x1000 .text  PT_LOAD R-X  vaddr base+0x0000  (mov rax,20; mov r10,rcx; syscall;
//                                                  mov rax,fs:[0]; mov r11,fs:[0x10]; ret)
//   0x2000 .data  PT_LOAD RW-  vaddr base+0x4000  filesz 0x40, memsz 0x2000
//   0x2100 relro  PT_SCE_RELRO vaddr base+0x8000
//   0x3000 PT_DYNAMIC
//   0x4000 PT_SCE_DYNLIBDATA (strtab, symtab, jmprel, rela)
//
// Imports: TestNidKern (func, libkernel), TestNidVout (func, libSceVideoOut),
//          TestNidData (object, libkernel, via R_X86_64_GLOB_DAT).

#include <cstdint>
#include <string>
#include <vector>

#include "elf_parser.hpp"

namespace synth {

struct Options {
    std::uint16_t e_type = ps4rl::elf::ET_SCE_DYNEXEC;
    std::uint64_t vaddr_base = 0;  // 0 for ET_SCE_DYNEXEC, 0x400000 for ET_SCE_EXEC
    bool with_dynamic = true;
    std::uint64_t data_vaddr = 0x4000;  // relative to vaddr_base; < 0x1000 shares .text's page
    // Optional pieces after the code in the R-X segment (all off by default):
    bool with_rodata = false;        // text+0x41: bytes that decode as mov rax, fs:[0]
    bool with_plt = false;           // text+0x20: 16-byte PLT stub; its GOT slot holds stub+6
    bool with_eh_frame = false;      // text+0x60 .eh_frame_hdr, +0x80 .eh_frame (FDE 0..0x1F)
    bool eh_frame_mismatch = false;  // search table disagrees with the FDE's pc_begin
    bool with_procparam = false;     // PT_SCE_PROCPARAM over .data + 0x30 (0x10 bytes)
};

constexpr std::uint64_t kTextOffset = 0x1000;
constexpr std::uint8_t kCode[] = {
    0x48, 0xC7, 0xC0, 0x14, 0x00, 0x00, 0x00,              // 0x00 mov rax, 20
    0x49, 0x89, 0xCA,                                      // 0x07 mov r10, rcx
    0x0F, 0x05,                                            // 0x0A syscall
    0x64, 0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00,  // 0x0C mov rax, fs:[0]
    0x64, 0x4C, 0x8B, 0x1C, 0x25, 0x10, 0x00, 0x00, 0x00,  // 0x15 mov r11, fs:[0x10]
    0xC3,                                                  // 0x1E ret
};

class Buffer {
public:
    std::vector<std::uint8_t> bytes;
    void put(std::size_t at, std::uint64_t v, std::size_t n) {
        if (bytes.size() < at + n) bytes.resize(at + n, 0);
        for (std::size_t i = 0; i < n; ++i) bytes[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
    }
    void u8(std::size_t at, std::uint8_t v) { put(at, v, 1); }
    void u16(std::size_t at, std::uint16_t v) { put(at, v, 2); }
    void u32(std::size_t at, std::uint32_t v) { put(at, v, 4); }
    void u64(std::size_t at, std::uint64_t v) { put(at, v, 8); }
    void raw(std::size_t at, const std::uint8_t* p, std::size_t n) {
        if (bytes.size() < at + n) bytes.resize(at + n, 0);
        for (std::size_t i = 0; i < n; ++i) bytes[at + i] = p[i];
    }
};

inline std::vector<std::uint8_t> build(const Options& opt = {}) {
    namespace e = ps4rl::elf;
    Buffer b;
    const std::uint64_t base = opt.vaddr_base;
    const std::uint64_t data = base + opt.data_vaddr;

    // ---- dynlib blob -------------------------------------------------------
    std::string strtab(1, '\0');
    auto add_str = [&](const std::string& s) {
        const auto off = strtab.size();
        strtab += s;
        strtab.push_back('\0');
        return static_cast<std::uint64_t>(off);
    };
    const auto s_libkernel = add_str("libkernel");
    const auto s_videoout = add_str("libSceVideoOut");
    const auto s_prx = add_str("libkernel.prx");
    const auto s_kern = add_str("TestNidKern#B#B");  // lib id 1, module id 1
    const auto s_vout = add_str("TestNidVout#C#C");  // lib id 2, module id 2
    const auto s_data = add_str("TestNidData#B#B");

    const std::size_t dynlib_off = 0x4000;
    const std::size_t strtab_rel = 0;
    const std::size_t symtab_rel = (strtab.size() + 7) & ~std::size_t{7};
    const std::size_t sym_count = 4;
    const std::size_t jmprel_rel = symtab_rel + sym_count * e::SYM_SIZE;
    const std::size_t rela_rel = jmprel_rel + 2 * e::RELA_SIZE;
    const std::size_t dynlib_size = rela_rel + 2 * e::RELA_SIZE;

    b.raw(dynlib_off + strtab_rel, reinterpret_cast<const std::uint8_t*>(strtab.data()), strtab.size());
    auto put_sym = [&](std::size_t idx, std::uint64_t name, std::uint8_t type) {
        const std::size_t at = dynlib_off + symtab_rel + idx * e::SYM_SIZE;
        b.u32(at + 0, static_cast<std::uint32_t>(name));
        b.u8(at + 4, static_cast<std::uint8_t>((1u << 4) | type));  // STB_GLOBAL
        b.u8(at + 5, 0);
        b.u16(at + 6, e::SHN_UNDEF);
        b.u64(at + 8, 0);
        b.u64(at + 16, 0);
    };
    put_sym(0, 0, e::STT_NOTYPE);  // null symbol
    put_sym(1, s_kern, e::STT_FUNC);
    put_sym(2, s_vout, e::STT_FUNC);
    put_sym(3, s_data, e::STT_OBJECT);
    auto put_rela = [&](std::size_t at, std::uint64_t off, std::uint64_t sym, std::uint32_t type) {
        b.u64(at + 0, off);
        b.u64(at + 8, (sym << 32) | type);
        b.u64(at + 16, 0);
    };
    put_rela(dynlib_off + jmprel_rel, data + 0x10, 1, e::R_X86_64_JUMP_SLOT);
    put_rela(dynlib_off + jmprel_rel + e::RELA_SIZE, data + 0x18, 2, e::R_X86_64_JUMP_SLOT);
    put_rela(dynlib_off + rela_rel, data + 0x20, 3, e::R_X86_64_GLOB_DAT);
    put_rela(dynlib_off + rela_rel + e::RELA_SIZE, data + 0x28, 0, e::R_X86_64_RELATIVE);

    // ---- dynamic table -----------------------------------------------------
    const std::size_t dyn_off = 0x3000;
    std::vector<std::pair<std::int64_t, std::uint64_t>> dyn = {
        {e::DT_NEEDED, s_prx},
        {e::DT_SCE_NEEDED_MODULE, (1ull << 48) | (1ull << 40) | (1ull << 32) | s_libkernel},
        {e::DT_SCE_NEEDED_MODULE, (2ull << 48) | (1ull << 40) | (0ull << 32) | s_videoout},
        {e::DT_SCE_IMPORT_LIB, (1ull << 48) | (1ull << 32) | s_libkernel},
        {e::DT_SCE_IMPORT_LIB, (2ull << 48) | (1ull << 32) | s_videoout},
        {e::DT_SCE_STRTAB, strtab_rel},
        {e::DT_SCE_STRSZ, strtab.size()},
        {e::DT_SCE_SYMTAB, symtab_rel},
        {e::DT_SCE_SYMTABSZ, sym_count * e::SYM_SIZE},
        {e::DT_SCE_SYMENT, e::SYM_SIZE},
        {e::DT_SCE_JMPREL, jmprel_rel},
        {e::DT_SCE_PLTRELSZ, 2 * e::RELA_SIZE},
        {e::DT_SCE_PLTREL, static_cast<std::uint64_t>(e::DT_RELA)},
        {e::DT_SCE_RELA, rela_rel},
        {e::DT_SCE_RELASZ, 2 * e::RELA_SIZE},
        {e::DT_SCE_RELAENT, e::RELA_SIZE},
        {e::DT_NULL, 0},
    };
    for (std::size_t i = 0; i < dyn.size(); ++i) {
        b.u64(dyn_off + i * e::DYN_SIZE, static_cast<std::uint64_t>(dyn[i].first));
        b.u64(dyn_off + i * e::DYN_SIZE + 8, dyn[i].second);
    }

    // ---- code / data -------------------------------------------------------
    b.raw(kTextOffset, kCode, sizeof kCode);
    b.u64(0x2000, 0x1122334455667788ull);
    b.u64(0x2100, 0x8877665544332211ull);

    // ---- optional .plt / .rodata / .eh_frame after the code ----------------------------
    const std::uint64_t t = kTextOffset;  // file offset of vaddr base + 0
    if (opt.with_plt) {
        const std::uint64_t stub = base + 0x20;
        b.u8(t + 0x20, 0xFF);  // jmp [rip + GOT slot of TestNidKern]
        b.u8(t + 0x21, 0x25);
        b.u32(t + 0x22, static_cast<std::uint32_t>((data + 0x10) - (stub + 6)));
        b.u8(t + 0x26, 0x68);  // push 0
        b.u32(t + 0x27, 0);
        b.u8(t + 0x2B, 0xE9);  // jmp base + 0
        b.u32(t + 0x2C, static_cast<std::uint32_t>(base - (stub + 0x10)));
        b.u64(0x2010, stub + 6);  // lazy-binding GOT value: the stub's push
    }
    if (opt.with_rodata) {
        const std::uint8_t fake[] = {0x64, 0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00};
        // 0x41: the zero padding from 0x1F decodes as 2-byte `add`s, so a sweep of the
        // whole segment lands exactly on it.
        b.raw(t + 0x41, fake, sizeof fake);
    }
    if (opt.with_eh_frame) {
        const std::uint64_t hdr = 0x60, cie = 0x80, fde = 0x98;
        b.u8(t + hdr + 0, 1);     // version
        b.u8(t + hdr + 1, 0x1B);  // eh_frame_ptr: pcrel sdata4
        b.u8(t + hdr + 2, 0x03);  // fde_count: udata4
        b.u8(t + hdr + 3, 0x3B);  // table: datarel sdata4
        b.u32(t + hdr + 4, static_cast<std::uint32_t>(cie - (hdr + 4)));
        b.u32(t + hdr + 8, 1);
        const std::uint64_t loc = opt.eh_frame_mismatch ? 1 : 0;
        b.u32(t + hdr + 12, static_cast<std::uint32_t>(loc - hdr));
        b.u32(t + hdr + 16, static_cast<std::uint32_t>(fde - hdr));
        // CIE: version 1, "zR", caf 1, daf -8, ra 16, aug length 1, FDE encoding pcrel sdata4.
        const std::uint8_t cie_body[] = {0, 0, 0, 0, 1, 'z', 'R', 0, 0x01, 0x78, 0x10, 0x01, 0x1B};
        b.u32(t + cie, 0x14);
        b.raw(t + cie + 4, cie_body, sizeof cie_body);
        b.u32(t + fde, 0x14);
        b.u32(t + fde + 4, static_cast<std::uint32_t>(fde + 4 - cie));
        b.u32(t + fde + 8, static_cast<std::uint32_t>(0 - (fde + 8)));  // pc_begin = base + 0
        b.u32(t + fde + 12, sizeof kCode);                             // pc_range
        b.u32(t + 0xB0, 0);                                            // terminator
    }

    // ---- program headers ---------------------------------------------------
    struct Ph { std::uint32_t type, flags; std::uint64_t off, vaddr, filesz, memsz, align; };
    std::vector<Ph> phs = {
        {e::PT_LOAD, e::PF_R | e::PF_X, kTextOffset, base + 0x0000, 0x100, 0x100, 0x4000},
        {e::PT_LOAD, e::PF_R | e::PF_W, 0x2000, data, 0x40, 0x2000, 0x4000},
        {e::PT_SCE_RELRO, e::PF_R, 0x2100, base + 0x8000, 0x20, 0x20, 0x4000},
    };
    if (opt.with_procparam) {
        phs.push_back({e::PT_SCE_PROCPARAM, e::PF_R, 0x2030, data + 0x30, 0x10, 0x10, 8});
    }
    if (opt.with_eh_frame) {
        phs.push_back({e::PT_GNU_EH_FRAME, e::PF_R, kTextOffset + 0x60, base + 0x60, 0x14, 0x14, 4});
    }
    if (opt.with_dynamic) {
        phs.push_back({e::PT_DYNAMIC, e::PF_R | e::PF_W, dyn_off, 0, dyn.size() * e::DYN_SIZE,
                       dyn.size() * e::DYN_SIZE, 8});
        phs.push_back({e::PT_SCE_DYNLIBDATA, e::PF_R, dynlib_off, 0, dynlib_size, 0, 0x10});
    }

    // ---- ELF header --------------------------------------------------------
    const std::uint8_t ident[16] = {0x7F, 'E', 'L', 'F', 2, 1, 1, 9 /* FreeBSD */};
    b.raw(0, ident, sizeof ident);
    b.u16(16, opt.e_type);
    b.u16(18, e::EM_X86_64);
    b.u32(20, 1);
    b.u64(24, base + 0x0);  // e_entry
    b.u64(32, e::EHDR_SIZE);
    b.u64(40, 0);  // no section headers
    b.u32(48, 0);
    b.u16(52, static_cast<std::uint16_t>(e::EHDR_SIZE));
    b.u16(54, static_cast<std::uint16_t>(e::PHDR_SIZE));
    b.u16(56, static_cast<std::uint16_t>(phs.size()));
    for (std::size_t i = 0; i < phs.size(); ++i) {
        const std::size_t at = e::EHDR_SIZE + i * e::PHDR_SIZE;
        b.u32(at + 0, phs[i].type);
        b.u32(at + 4, phs[i].flags);
        b.u64(at + 8, phs[i].off);
        b.u64(at + 16, phs[i].vaddr);
        b.u64(at + 24, phs[i].vaddr);
        b.u64(at + 32, phs[i].filesz);
        b.u64(at + 40, phs[i].memsz);
        b.u64(at + 48, phs[i].align);
    }

    // Make sure the file covers the dynlib blob.
    if (b.bytes.size() < dynlib_off + dynlib_size) b.bytes.resize(dynlib_off + dynlib_size, 0);
    return b.bytes;
}

// ---------------------------------------------------------------------------
// A bundled-module (PRX, ET_SCE_DYNAMIC) counterpart, named "libSceVideoOut" by default so
// that build()'s TestNidVout import binds to it.
//
//   0x1000 .text PT_LOAD R-X vaddr 0x0000: DT_INIT at 0x20, exported TestNidVout at 0x10
//   0x2000 .data PT_LOAD RW- vaddr 0x4000 (filesz 0x40, memsz 0x100)
//            0x4000 RELATIVE -> 0x10      0x4008 DTPMOD64 (local TLS section symbol)
//            0x4010 JUMP_SLOT TestNidKern  0x4018 R_X86_64_64 TestNidWeak (weak, unresolved)
//            0x4020 PT_TLS image (8 of 0x20 bytes, align 8)
//   0x3000 PT_DYNAMIC, 0x4000 PT_SCE_DYNLIBDATA
// Exports: TestNidVout (func, 0x10), TestNidTlsV (TLS, offset 8).
// ---------------------------------------------------------------------------
constexpr std::uint64_t kPrxInit = 0x20;
constexpr std::uint64_t kPrxFunc = 0x10;

inline std::vector<std::uint8_t> build_prx(bool export_vout = true, const std::string& name = "libSceVideoOut") {
    namespace e = ps4rl::elf;
    Buffer b;
    std::string strtab(1, '\0');
    auto add_str = [&](const std::string& s) {
        const auto off = strtab.size();
        strtab += s;
        strtab.push_back('\0');
        return static_cast<std::uint64_t>(off);
    };
    const auto s_self = add_str(name);
    const auto s_kernel = add_str("libkernel");
    const auto s_kprx = add_str("libkernel.prx");
    const auto s_soname = add_str(name + ".prx");
    const auto s_kern = add_str("TestNidKern#B#B");  // import: lib id 1, module id 1
    const auto s_weak = add_str("TestNidWeak#B#B");
    const auto s_vout = add_str(export_vout ? "TestNidVout#A#A" : "OtherNidXyz#A#A");  // export lib 0, module 0
    const auto s_tlsv = add_str("TestNidTlsV#A#A");

    const std::size_t dynlib_off = 0x4000;
    const std::size_t symtab_rel = (strtab.size() + 7) & ~std::size_t{7};
    const std::size_t sym_count = 6;
    const std::size_t jmprel_rel = symtab_rel + sym_count * e::SYM_SIZE;
    const std::size_t rela_rel = jmprel_rel + 1 * e::RELA_SIZE;
    const std::size_t dynlib_size = rela_rel + 3 * e::RELA_SIZE;
    b.raw(dynlib_off, reinterpret_cast<const std::uint8_t*>(strtab.data()), strtab.size());
    auto put_sym = [&](std::size_t idx, std::uint64_t name, std::uint8_t bind, std::uint8_t type,
                       std::uint16_t shndx, std::uint64_t value) {
        const std::size_t at = dynlib_off + symtab_rel + idx * e::SYM_SIZE;
        b.u32(at + 0, static_cast<std::uint32_t>(name));
        b.u8(at + 4, static_cast<std::uint8_t>((bind << 4) | type));
        b.u16(at + 6, shndx);
        b.u64(at + 8, value);
        b.u64(at + 16, 0);
    };
    put_sym(0, 0, 0, 0, 0, 0);
    put_sym(1, s_kern, e::STB_GLOBAL, e::STT_FUNC, e::SHN_UNDEF, 0);
    put_sym(2, s_weak, e::STB_WEAK, e::STT_NOTYPE, e::SHN_UNDEF, 0);
    put_sym(3, s_vout, e::STB_GLOBAL, e::STT_FUNC, 1, kPrxFunc);
    put_sym(4, s_tlsv, e::STB_GLOBAL, e::STT_TLS, 1, 8);
    put_sym(5, 0, e::STB_LOCAL, 3 /* STT_SECTION */, e::SHN_UNDEF, 0);  // as in real PRXs
    auto put_rela = [&](std::size_t at, std::uint64_t off, std::uint64_t sym, std::uint32_t type, std::int64_t add) {
        b.u64(at + 0, off);
        b.u64(at + 8, (sym << 32) | type);
        b.u64(at + 16, static_cast<std::uint64_t>(add));
    };
    put_rela(dynlib_off + jmprel_rel, 0x4010, 1, e::R_X86_64_JUMP_SLOT, 0);
    put_rela(dynlib_off + rela_rel, 0x4000, 0, e::R_X86_64_RELATIVE, kPrxFunc);
    put_rela(dynlib_off + rela_rel + e::RELA_SIZE, 0x4008, 5, e::R_X86_64_DTPMOD64, 0);
    put_rela(dynlib_off + rela_rel + 2 * e::RELA_SIZE, 0x4018, 2, e::R_X86_64_64, 0);

    const std::size_t dyn_off = 0x3000;
    const std::vector<std::pair<std::int64_t, std::uint64_t>> dyn = {
        {e::DT_NEEDED, s_kprx},
        {e::DT_SONAME, s_soname},
        {e::DT_INIT, kPrxInit},
        {e::DT_SCE_MODULE_INFO, (0ull << 48) | (1ull << 40) | (1ull << 32) | s_self},
        {e::DT_SCE_EXPORT_LIB, (0ull << 48) | (1ull << 32) | s_self},
        {e::DT_SCE_NEEDED_MODULE, (1ull << 48) | (1ull << 40) | (1ull << 32) | s_kernel},
        {e::DT_SCE_IMPORT_LIB, (1ull << 48) | (1ull << 32) | s_kernel},
        {e::DT_SCE_STRTAB, 0},
        {e::DT_SCE_STRSZ, strtab.size()},
        {e::DT_SCE_SYMTAB, symtab_rel},
        {e::DT_SCE_SYMTABSZ, sym_count * e::SYM_SIZE},
        {e::DT_SCE_SYMENT, e::SYM_SIZE},
        {e::DT_SCE_JMPREL, jmprel_rel},
        {e::DT_SCE_PLTRELSZ, 1 * e::RELA_SIZE},
        {e::DT_SCE_RELA, rela_rel},
        {e::DT_SCE_RELASZ, 3 * e::RELA_SIZE},
        {e::DT_SCE_RELAENT, e::RELA_SIZE},
        {e::DT_NULL, 0},
    };
    for (std::size_t i = 0; i < dyn.size(); ++i) {
        b.u64(dyn_off + i * e::DYN_SIZE, static_cast<std::uint64_t>(dyn[i].first));
        b.u64(dyn_off + i * e::DYN_SIZE + 8, dyn[i].second);
    }

    const std::uint8_t func[] = {0xB8, 0x07, 0x00, 0x00, 0x00, 0xC3};  // mov eax, 7; ret
    const std::uint8_t init[] = {0x31, 0xC0, 0xC3};                    // xor eax, eax; ret
    b.raw(kTextOffset + kPrxFunc, func, sizeof func);
    b.raw(kTextOffset + kPrxInit, init, sizeof init);
    b.u64(0x2020, 0x5555555555555555ull);  // TLS image

    struct Ph { std::uint32_t type, flags; std::uint64_t off, vaddr, filesz, memsz, align; };
    const std::vector<Ph> phs = {
        {e::PT_LOAD, e::PF_R | e::PF_X, kTextOffset, 0x0000, 0x100, 0x100, 0x4000},
        {e::PT_LOAD, e::PF_R | e::PF_W, 0x2000, 0x4000, 0x40, 0x100, 0x4000},
        {e::PT_TLS, e::PF_R, 0x2020, 0x4020, 8, 0x20, 8},
        {e::PT_DYNAMIC, e::PF_R | e::PF_W, dyn_off, 0, dyn.size() * e::DYN_SIZE, dyn.size() * e::DYN_SIZE, 8},
        {e::PT_SCE_DYNLIBDATA, e::PF_R, dynlib_off, 0, dynlib_size, 0, 0x10},
    };
    const std::uint8_t ident[16] = {0x7F, 'E', 'L', 'F', 2, 1, 1, 9};
    b.raw(0, ident, sizeof ident);
    b.u16(16, e::ET_SCE_DYNAMIC);
    b.u16(18, e::EM_X86_64);
    b.u32(20, 1);
    b.u64(24, 0);
    b.u64(32, e::EHDR_SIZE);
    b.u16(52, static_cast<std::uint16_t>(e::EHDR_SIZE));
    b.u16(54, static_cast<std::uint16_t>(e::PHDR_SIZE));
    b.u16(56, static_cast<std::uint16_t>(phs.size()));
    for (std::size_t i = 0; i < phs.size(); ++i) {
        const std::size_t at = e::EHDR_SIZE + i * e::PHDR_SIZE;
        b.u32(at + 0, phs[i].type);
        b.u32(at + 4, phs[i].flags);
        b.u64(at + 8, phs[i].off);
        b.u64(at + 16, phs[i].vaddr);
        b.u64(at + 24, phs[i].vaddr);
        b.u64(at + 32, phs[i].filesz);
        b.u64(at + 40, phs[i].memsz);
        b.u64(at + 48, phs[i].align);
    }
    if (b.bytes.size() < dynlib_off + dynlib_size) b.bytes.resize(dynlib_off + dynlib_size, 0);
    return b.bytes;
}

}  // namespace synth
