#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

#include "code_extent.hpp"
#include "elf_parser.hpp"
#include "patcher.hpp"
#include "ps4/common.hpp"
#include "ps4/runtime_abi.hpp"
#include "synthetic_elf.hpp"
#include "test_framework.hpp"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <sys/mman.h>
#endif

using namespace ps4rl;

// ---------------------------------------------------------------------------
// 1. Byte scan (candidates)
// ---------------------------------------------------------------------------
TEST_CASE(finds_syscall_and_fs_loads_in_image) {
    const auto img = ElfImage::from_bytes(synth::build());
    const auto sites = scan_image(img);
    CHECK_EQ(sites.size(), std::size_t{3});

    CHECK(sites[0].kind == PatchKind::Syscall);
    CHECK_EQ(sites[0].vaddr, std::uint64_t{0x0A});
    CHECK_EQ(sites[0].file_offset, std::uint64_t{0x100A});
    CHECK_EQ(int{sites[0].length}, 2);

    CHECK(sites[1].kind == PatchKind::FsTlsLoad);
    CHECK_EQ(sites[1].vaddr, std::uint64_t{0x0C});
    CHECK_EQ(int{sites[1].length}, 9);
    CHECK_EQ(int{sites[1].dest_reg}, 0);  // rax
    CHECK_EQ(sites[1].displacement, 0);

    CHECK(sites[2].kind == PatchKind::FsTlsLoad);
    CHECK_EQ(sites[2].vaddr, std::uint64_t{0x15});
    CHECK_EQ(int{sites[2].dest_reg}, 11);  // r11 via REX.R
    CHECK_EQ(sites[2].displacement, 0x10);
}

TEST_CASE(uses_absolute_vaddrs_for_sce_exec) {
    synth::Options opt;
    opt.e_type = elf::ET_SCE_EXEC;
    opt.vaddr_base = 0x400000;
    const auto sites = scan_image(ElfImage::from_bytes(synth::build(opt)));
    CHECK_EQ(sites.size(), std::size_t{3});
    CHECK_EQ(sites[0].vaddr, std::uint64_t{0x40000A});
}

TEST_CASE(ignores_truncated_patterns) {
    const std::vector<std::uint8_t> code = {0x90, 0x0F, 0x64, 0x48, 0x8B, 0x04, 0x25, 0x00};
    CHECK(scan_code(code, 0, 0).empty());
}

TEST_CASE(ignores_non_tls_fs_forms) {
    // 64 8B 04 25 ... is a 32-bit load (no REX.W): not the TCB pointer read we rewrite.
    const std::vector<std::uint8_t> code = {0x64, 0x8B, 0x04, 0x25, 0, 0, 0, 0};
    CHECK(scan_code(code, 0, 0).empty());
}

// ---------------------------------------------------------------------------
// 2./3. Zydis sweep + verification
// ---------------------------------------------------------------------------
TEST_CASE(zydis_confirms_real_sites) {
    const auto img = ElfImage::from_bytes(synth::build());
    const auto map = CodeMap::build(img);
    CHECK(map.instruction_count() > 6);
    CHECK(map.is_instruction_start(0x07));
    CHECK(!map.is_instruction_start(0x08));
    CHECK(map.is_branch_target(0x00));  // entry point

    const auto v = verify_patch_sites(map, scan_image(img));
    CHECK_EQ(v.confirmed.size(), std::size_t{3});
    CHECK(v.rejected.empty());
    CHECK_EQ(int{v.confirmed[2].dest_reg}, 11);
    CHECK_EQ(v.confirmed[2].displacement, 0x10);
    CHECK_EQ(int{v.confirmed[2].length}, 9);
}

TEST_CASE(zydis_rejects_patterns_inside_other_instructions) {
    const std::vector<std::uint8_t> code = {
        0xB8, 0x0F, 0x05, 0x00, 0x00,  // mov eax, 0x50F        (0F 05 inside the immediate)
        0x48, 0xB8, 0x64, 0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x00,  // movabs rax, imm64
        0xC3,                          // ret
    };
    const auto candidates = scan_code(code, 0x1000, 0);
    CHECK_EQ(candidates.size(), std::size_t{2});  // the byte scan is fooled...
    const auto v = verify_patch_sites(CodeMap::from_code(code, 0x1000), candidates);
    CHECK(v.confirmed.empty());  // ...the disassembler is not
    CHECK_EQ(v.rejected.size(), std::size_t{2});
    CHECK(v.rejected[0].reason.find("instruction boundary") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Code extent: .rodata after .text / .plt in the same R-X segment is not swept
// ---------------------------------------------------------------------------
namespace {
const ProgramHeader& text_segment(const ElfImage& img) {
    for (const auto& ph : img.program_headers()) {
        if (ph.is_mapped() && ph.is_executable()) return ph;
    }
    throw std::runtime_error("no executable segment");
}

bool any_site_at_or_after(const std::vector<PatchSite>& sites, std::uint64_t vaddr) {
    for (const auto& s : sites) {
        if (s.vaddr >= vaddr) return true;
    }
    return false;
}
}  // namespace

TEST_CASE(code_extent_ends_after_last_fde_and_plt_stub) {
    synth::Options opt;
    opt.with_rodata = opt.with_plt = opt.with_eh_frame = true;
    const auto img = ElfImage::from_bytes(synth::build(opt));
    const auto ext = code_extent(img, text_segment(img));
    CHECK(ext.from_metadata);
    CHECK_EQ(ext.begin, std::uint64_t{0});
    CHECK_EQ(ext.end, std::uint64_t{0x30});  // PLT stub 0x20..0x30 outlasts the FDE (..0x1F)

    // The fs: look-alike in .rodata (0x41) is neither a candidate nor a sweep site.
    const auto candidates = scan_image(img);
    CHECK_EQ(candidates.size(), std::size_t{3});
    const auto map = CodeMap::build(img);
    CHECK(!map.contains(0x41));
    const auto sites = find_patch_sites(map);
    CHECK_EQ(sites.size(), std::size_t{3});
    CHECK(!any_site_at_or_after(sites, 0x30));
    CHECK(verify_patch_sites(map, candidates).rejected.empty());
}

TEST_CASE(code_extent_from_eh_frame_alone) {
    synth::Options opt;
    opt.with_rodata = opt.with_eh_frame = true;
    const auto img = ElfImage::from_bytes(synth::build(opt));
    const auto ext = code_extent(img, text_segment(img));
    CHECK(ext.from_metadata);
    CHECK_EQ(ext.end, std::uint64_t{sizeof synth::kCode});
    CHECK_EQ(find_patch_sites(CodeMap::build(img)).size(), std::size_t{3});
}

TEST_CASE(code_extent_from_plt_alone_and_absolute_vaddrs) {
    synth::Options opt;
    opt.e_type = elf::ET_SCE_EXEC;
    opt.vaddr_base = 0x400000;
    opt.with_rodata = opt.with_plt = true;
    const auto img = ElfImage::from_bytes(synth::build(opt));
    const auto ext = code_extent(img, text_segment(img));
    CHECK(ext.from_metadata);
    CHECK_EQ(ext.begin, std::uint64_t{0x400000});
    CHECK_EQ(ext.end, std::uint64_t{0x400030});
    CHECK(!any_site_at_or_after(find_patch_sites(CodeMap::build(img)), 0x400030));
}

TEST_CASE(code_extent_is_whole_segment_without_metadata) {
    synth::Options opt;
    opt.with_rodata = true;
    const auto img = ElfImage::from_bytes(synth::build(opt));
    const auto ext = code_extent(img, text_segment(img));
    CHECK(!ext.from_metadata);
    CHECK_EQ(ext.end, std::uint64_t{0x100});
    // Nothing tells data from code, so the look-alike is still found (and later reported).
    CHECK_EQ(scan_image(img).size(), std::size_t{4});
    CHECK(any_site_at_or_after(find_patch_sites(CodeMap::build(img)), 0x41));
}

TEST_CASE(code_extent_distrusts_inconsistent_unwind_table) {
    synth::Options opt;
    opt.with_rodata = opt.with_plt = opt.with_eh_frame = opt.eh_frame_mismatch = true;
    const auto img = ElfImage::from_bytes(synth::build(opt));
    const auto ext = code_extent(img, text_segment(img));
    CHECK(!ext.from_metadata);  // even though the PLT alone would have given an end
    CHECK_EQ(ext.end, std::uint64_t{0x100});
}

// ---------------------------------------------------------------------------
// 4. Rewriting
// ---------------------------------------------------------------------------
TEST_CASE(rewrites_sites_into_jumps) {
    const auto img = ElfImage::from_bytes(synth::build());
    const auto map = CodeMap::build(img);
    const auto v = verify_patch_sites(map, scan_image(img));
    TrampolineConfig cfg;
    cfg.load_bias = 0x400000;
    cfg.base = 0x500000;
    cfg.syscall_hook_slot = 0x600000;
    cfg.fs_load_hook_slot = 0x600008;
    const auto r = rewrite_patch_sites(map, v.confirmed, cfg);

    CHECK(r.unpatchable.empty());
    CHECK_EQ(r.patched.size(), std::size_t{3});
    CHECK_EQ(r.edits.size(), std::size_t{3});
    // syscall (2 bytes) borrows the preceding `mov r10, rcx` (3 bytes) for the 5-byte jmp.
    CHECK_EQ(r.edits[0].vaddr, std::uint64_t{0x07});
    CHECK_EQ(r.edits[0].bytes.size(), std::size_t{5});
    CHECK_EQ(int{r.edits[0].bytes[0]}, 0xE9);
    // jmp rel32 from 0x400007 lands on the first trampoline at 0x500000.
    std::int32_t rel = 0;
    std::memcpy(&rel, &r.edits[0].bytes[1], 4);
    CHECK_EQ(0x400007 + 5 + static_cast<std::int64_t>(rel), std::int64_t{0x500000});
    // The trampoline starts with the displaced `mov r10, rcx`.
    CHECK_EQ(int{r.trampolines[0]}, 0x49);
    CHECK_EQ(int{r.trampolines[1]}, 0x89);
    CHECK_EQ(int{r.trampolines[2]}, 0xCA);
    // fs loads are long enough on their own; filler after the jmp is int3.
    CHECK_EQ(r.edits[1].vaddr, std::uint64_t{0x0C});
    CHECK_EQ(r.edits[1].bytes.size(), std::size_t{9});
    CHECK_EQ(int{r.edits[1].bytes[5]}, 0xCC);
}

TEST_CASE(reports_sites_it_cannot_rewrite_safely) {
    const std::vector<std::uint8_t> code = {
        0xEB, 0x00,  // jmp +0  -> makes the syscall a branch target
        0x0F, 0x05,  // syscall
        0xEB, 0x00,  // jmp +0  (relative: cannot be displaced)
        0xC3,        // ret
    };
    const auto map = CodeMap::from_code(code, 0);
    const auto v = verify_patch_sites(map, scan_code(code, 0, 0));
    CHECK_EQ(v.confirmed.size(), std::size_t{1});
    const auto r = rewrite_patch_sites(map, v.confirmed, TrampolineConfig{});
    CHECK(r.edits.empty());
    CHECK_EQ(r.unpatchable.size(), std::size_t{1});
    CHECK(!r.unpatchable[0].reason.empty());
}

// ---------------------------------------------------------------------------
// Execute generated trampolines in-process against fake hooks.
// ---------------------------------------------------------------------------
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
namespace {

std::uint64_t g_syscall_site = 0;

void fake_syscall_hook(ps4::rt::GuestFrame* f, std::uint64_t site) {
    g_syscall_site = site;
    f->rax = f->rax == 20 ? 0x100 : 0xBAD;
    f->rflags &= ~ps4::rt::kFlagCarry;
    // Clobber caller-saved vector state like real compiled code may; the trampoline restores it.
    asm volatile("xorps %%xmm0, %%xmm0" ::: "xmm0");
}

// Fake thread pointer for the fs tests; nullptr: loads return 0x10000 + disp instead.
std::uint8_t* g_fake_tp = nullptr;

void fake_fs_hook(ps4::rt::GuestFrame* f, std::uint64_t info) {
    std::uint64_t* dest = ps4::rt::gpr(*f, ps4::rt::fs_load_reg(info));
    const auto disp = static_cast<std::int64_t>(ps4::rt::fs_load_disp(info));
    if (ps4::rt::fs_is_address_only(info)) {
        *dest = reinterpret_cast<std::uintptr_t>(g_fake_tp) + static_cast<std::uint64_t>(disp);
    } else if (g_fake_tp != nullptr) {
        std::memcpy(dest, g_fake_tp + disp, 8);
    } else {
        *dest = 0x10000 + static_cast<std::uint64_t>(disp);
    }
    asm volatile("xorps %%xmm0, %%xmm0" ::: "xmm0");
}

// W^X: pages are writable while the code is assembled, then read+execute only.
std::uint8_t* alloc_writable(std::size_t size) {
#if defined(_WIN32)
    return static_cast<std::uint8_t*>(VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
#else
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? nullptr : static_cast<std::uint8_t*>(p);
#endif
}

bool make_executable(std::uint8_t* p, std::size_t size) {
#if defined(_WIN32)
    DWORD old = 0;
    return VirtualProtect(p, size, PAGE_EXECUTE_READ, &old) != 0 &&
           FlushInstructionCache(GetCurrentProcess(), p, size) != 0;
#else
    return mprotect(p, size, PROT_READ | PROT_EXEC) == 0;
#endif
}

}  // namespace

TEST_CASE(trampolines_run_and_preserve_guest_state) {
    // Guest-style code (System V): returns 0x100 + 0x10010 + rbx + r12 + xmm0.
    const std::vector<std::uint8_t> code = {
        0x53,                                      // push rbx
        0x41, 0x54,                                // push r12
        0x48, 0xC7, 0xC3, 0x11, 0x11, 0x00, 0x00,  // mov rbx, 0x1111
        0x49, 0xC7, 0xC4, 0x22, 0x22, 0x00, 0x00,  // mov r12, 0x2222
        0x66, 0x48, 0x0F, 0x6E, 0xC3,              // movq xmm0, rbx
        0x48, 0xC7, 0xC0, 0x14, 0x00, 0x00, 0x00,  // mov rax, 20
        0x49, 0x89, 0xCA,                          // mov r10, rcx
        0x0F, 0x05,                                // syscall              -> rax = 0x100
        0x48, 0x89, 0xC1,                          // mov rcx, rax
        0x64, 0x4C, 0x8B, 0x1C, 0x25, 0x10, 0x00, 0x00, 0x00,  // mov r11, fs:[0x10] -> 0x10010
        0x4C, 0x01, 0xD9,                          // add rcx, r11
        0x48, 0x01, 0xD9,                          // add rcx, rbx
        0x4C, 0x01, 0xE1,                          // add rcx, r12
        0x66, 0x48, 0x0F, 0x7E, 0xC0,              // movq rax, xmm0
        0x48, 0x01, 0xC1,                          // add rcx, rax
        0x48, 0x89, 0xC8,                          // mov rax, rcx
        0x41, 0x5C,                                // pop r12
        0x5B,                                      // pop rbx
        0xC3,                                      // ret
    };
    std::uint8_t* mem = alloc_writable(0x3000);
    CHECK(mem != nullptr);
    const auto base = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(mem));

    const auto map = CodeMap::from_code(code, 0);
    const auto v = verify_patch_sites(map, scan_code(code, 0, 0));
    CHECK_EQ(v.confirmed.size(), std::size_t{2});
    TrampolineConfig cfg;
    cfg.load_bias = base;
    cfg.base = base + 0x1000;
    cfg.syscall_hook_slot = base + 0x2000;
    cfg.fs_load_hook_slot = base + 0x2008;
    const auto r = rewrite_patch_sites(map, v.confirmed, cfg);
    CHECK(r.unpatchable.empty());
    CHECK_EQ(r.patched.size(), std::size_t{2});

    std::memcpy(mem, code.data(), code.size());
    for (const auto& e : r.edits) std::memcpy(mem + e.vaddr, e.bytes.data(), e.bytes.size());
    std::memcpy(mem + 0x1000, r.trampolines.data(), r.trampolines.size());
    void (*sys)(ps4::rt::GuestFrame*, std::uint64_t) = &fake_syscall_hook;
    void (*fs)(ps4::rt::GuestFrame*, std::uint64_t) = &fake_fs_hook;
    std::memcpy(mem + 0x2000, &sys, 8);
    std::memcpy(mem + 0x2008, &fs, 8);
    CHECK(make_executable(mem, 0x3000));  // hook slots are only read from here on

    using GuestFn = std::uint64_t(PS4_SYSV_ABI*)();
    const auto fn = reinterpret_cast<GuestFn>(mem);
    const std::uint64_t result = fn();
    CHECK_EQ(result, std::uint64_t{0x100 + 0x10010 + 0x1111 + 0x2222 + 0x1111});
    CHECK_EQ(g_syscall_site, base + 0x20);  // runtime address of the syscall instruction
}

// Every fs: form: 32-bit load, [base], [base + index*8], read-modify-write, fast-path load.
const std::vector<std::uint8_t> kFsForms = {
    0x53,                                            // push rbx
    0x48, 0xC7, 0xC3, 0x10, 0x00, 0x00, 0x00,        // mov rbx, 0x10
    0x64, 0x8B, 0x0C, 0x25, 0x08, 0x00, 0x00, 0x00,  // mov ecx, dword ptr fs:[0x8]
    0x64, 0x48, 0x8B, 0x13,                          // mov rdx, qword ptr fs:[rbx]
    0x48, 0xC7, 0xC6, 0x01, 0x00, 0x00, 0x00,        // mov rsi, 1
    0x64, 0x4C, 0x8B, 0x04, 0xF3,                    // mov r8, qword ptr fs:[rbx + rsi*8]
    0x64, 0x48, 0x83, 0x04, 0x25, 0x20, 0x00, 0x00, 0x00, 0x07,  // add qword ptr fs:[0x20], 7
    0x64, 0x48, 0x8B, 0x04, 0x25, 0x20, 0x00, 0x00, 0x00,        // mov rax, qword ptr fs:[0x20]
    0x48, 0x01, 0xC8,                                // add rax, rcx
    0x48, 0x01, 0xD0,                                // add rax, rdx
    0x4C, 0x01, 0xC0,                                // add rax, r8
    0x5B,                                            // pop rbx
    0xC3,                                            // ret
};

TEST_CASE(sweep_finds_every_fs_form) {
    const auto sites = find_patch_sites(CodeMap::from_code(kFsForms, 0));
    CHECK_EQ(sites.size(), std::size_t{5});
    CHECK(sites[0].kind == PatchKind::FsAccess);   // 32-bit load: not the fast path
    CHECK(sites[1].kind == PatchKind::FsAccess);   // [rbx]
    CHECK(sites[2].kind == PatchKind::FsAccess);   // [rbx + rsi*8]
    CHECK(sites[3].kind == PatchKind::FsAccess);   // add (read-modify-write)
    CHECK(sites[4].kind == PatchKind::FsTlsLoad);  // mov rax, fs:[0x20]
    CHECK_EQ(int{sites[4].dest_reg}, 0);
    CHECK_EQ(sites[4].displacement, 0x20);
    CHECK_EQ(sites[1].vaddr, std::uint64_t{16});
    CHECK_EQ(int{sites[1].length}, 4);
}

TEST_CASE(fs_forms_run_against_the_thread_pointer) {
    alignas(16) std::uint64_t tcb[8] = {};
    tcb[1] = 0x11;     // fs:[0x08] (read as dword)
    tcb[2] = 0x200;    // fs:[0x10] = fs:[rbx]
    tcb[3] = 0x3000;   // fs:[0x18] = fs:[rbx + rsi*8]
    tcb[4] = 0x40000;  // fs:[0x20] += 7
    g_fake_tp = reinterpret_cast<std::uint8_t*>(tcb);

    std::uint8_t* mem = alloc_writable(0x3000);
    CHECK(mem != nullptr);
    const auto base = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(mem));
    const auto map = CodeMap::from_code(kFsForms, 0);
    TrampolineConfig cfg;
    cfg.load_bias = base;
    cfg.base = base + 0x1000;
    cfg.syscall_hook_slot = base + 0x2000;
    cfg.fs_load_hook_slot = base + 0x2008;
    const auto r = rewrite_patch_sites(map, find_patch_sites(map), cfg);
    CHECK(r.unpatchable.empty());
    CHECK_EQ(r.patched.size(), std::size_t{5});

    std::memcpy(mem, kFsForms.data(), kFsForms.size());
    for (const auto& e : r.edits) std::memcpy(mem + e.vaddr, e.bytes.data(), e.bytes.size());
    std::memcpy(mem + 0x1000, r.trampolines.data(), r.trampolines.size());
    void (*sys)(ps4::rt::GuestFrame*, std::uint64_t) = &fake_syscall_hook;
    void (*fs)(ps4::rt::GuestFrame*, std::uint64_t) = &fake_fs_hook;
    std::memcpy(mem + 0x2000, &sys, 8);
    std::memcpy(mem + 0x2008, &fs, 8);
    CHECK(make_executable(mem, 0x3000));

    using GuestFn = std::uint64_t(PS4_SYSV_ABI*)();
    const std::uint64_t result = reinterpret_cast<GuestFn>(mem)();
    g_fake_tp = nullptr;
    CHECK_EQ(tcb[4], std::uint64_t{0x40007});  // the add wrote through the thread pointer
    CHECK_EQ(result, std::uint64_t{0x40007 + 0x11 + 0x200 + 0x3000});
}
#endif

TEST_CASE(fs_forms_that_cannot_be_rewritten_are_reported) {
    const std::vector<std::uint8_t> code = {
        0x64, 0x90,                                      // fs nop: prefix without memory, ignored
        0x64, 0xFF, 0x34, 0x25, 0x00, 0x00, 0x00, 0x00,  // push qword ptr fs:[0] (uses rsp)
        0xC3,
    };
    const auto map = CodeMap::from_code(code, 0);
    const auto sites = find_patch_sites(map);
    CHECK_EQ(sites.size(), std::size_t{1});
    CHECK(sites[0].kind == PatchKind::FsAccess);
    const auto r = rewrite_patch_sites(map, sites, TrampolineConfig{});
    CHECK(r.edits.empty());
    CHECK_EQ(r.unpatchable.size(), std::size_t{1});
    CHECK(r.unpatchable[0].reason.find("rsp") != std::string::npos);
}

TEST_CASE(entry_probe_reports_argument_registers) {
    synth::Options opt;  // synthetic _start: mov rax,20; mov r10,rcx; syscall; ...
    const auto probe = probe_entry(ElfImage::from_bytes(synth::build(opt)));
    CHECK(probe.lines.size() >= 3);
    CHECK(probe.lines[0].find("mov rax, 0x14") != std::string::npos);
    CHECK_EQ(probe.args_read_first.size(), std::size_t{1});
    CHECK_EQ(probe.args_read_first[0], std::string("rcx"));  // mov r10, rcx
    CHECK(!probe.reads_initial_stack);
}

int main() { return tf::run_all(); }
