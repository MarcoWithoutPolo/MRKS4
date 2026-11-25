#pragma once
// Code patcher: finds PS4-specific instructions in executable segments and rewrites them
// into jumps to trampolines that call our native libkernel.
//
//  * `syscall` (0F 05): the PS4 kernel ABI differs from the host OS; every site becomes a
//    call to libkernel's ps4_trap_syscall.
//  * fs: memory operands: PS4 code reaches its thread pointer / static TLS through the fs
//    segment, which x64 Windows user mode cannot use this way.
//      - `mov r64, fs:[disp32]` (the common TCB/TLS read) becomes one ps4_trap_fs_load call;
//      - every other instruction with an fs: memory operand (any width, loads, stores,
//        read-modify-write, fs:[base + index*scale + disp]) gets the thread pointer from
//        ps4_trap_fs_load in a scratch register and is re-encoded by Zydis without the fs
//        prefix as [scratch + base + index*scale + disp].
//
// Pipeline:
//   1. scan_image()          raw byte scan of the code part -> candidates (may be false
//                            positives: the pattern can sit inside another instruction).
//   2. CodeMap::build()      Zydis linear sweep of the code part of every executable
//                            segment (code_extent.hpp: .rodata/.eh_frame are skipped):
//                            instruction boundaries, direct branch targets, every syscall
//                            and every instruction carrying an fs segment prefix.
//   3. find_patch_sites()    all syscall / fs-memory instructions found by the sweep;
//      verify_patch_sites()  confirms byte-scan candidates against the sweep (diagnostics).
//   4. rewrite_patch_sites() replaces each site (plus neighbouring instructions when the
//                            site is shorter than a 5-byte jmp rel32) by a jump to a
//                            generated trampoline.
//
// LIMITATIONS (sites are reported as unpatchable instead of being rewritten unsafely):
//   * a short site needs whole neighbouring instructions to reach 5 bytes; they must be
//     position-independent or RIP-relative data accesses (relative branches/calls are not
//     relocated), and no known branch target may point inside the replaced bytes;
//   * branch targets only come from direct branches, relocations and the entry point —
//     computed jumps (jump tables) into a replaced window cannot be seen;
//   * fs: instructions that use rsp (explicitly or implicitly: push/pop/call), branch
//     through fs:, use 32-bit addressing, vector (VSIB) indices or implicit string operands.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "elf_parser.hpp"

namespace ps4rl {

enum class PatchKind : std::uint8_t {
    Syscall,    ///< 0F 05
    FsTlsLoad,  ///< mov r64, qword ptr fs:[disp32]
    FsAccess,   ///< any other instruction with an fs: memory operand
};

struct PatchSite {
    PatchKind kind = PatchKind::Syscall;
    std::uint64_t vaddr = 0;        ///< ELF virtual address of the first instruction byte
    std::uint64_t file_offset = 0;  ///< offset of the first byte in the input file
    std::uint8_t length = 0;        ///< instruction length in bytes
    std::uint8_t dest_reg = 0;      ///< FsTlsLoad: destination GPR (0=rax ... 15=r15)
    std::int32_t displacement = 0;  ///< FsTlsLoad: fs-relative displacement
};

/// Scans one block of code. `vaddr`/`file_offset` describe where `code[0]` lives.
std::vector<PatchSite> scan_code(std::span<const std::uint8_t> code, std::uint64_t vaddr,
                                 std::uint64_t file_offset);

/// Scans every mapped, executable segment of the image.
std::vector<PatchSite> scan_image(const ElfImage& image);

std::string_view patch_kind_name(PatchKind kind);

/// One decoded instruction (subset of Zydis' output the patcher needs).
struct Instruction {
    std::uint64_t vaddr = 0;
    std::uint8_t length = 0;
    bool relative_branch = false;   ///< jmp/jcc/call/loop with a relative target
    std::uint64_t branch_target = 0;
    bool rip_relative = false;      ///< memory operand [rip + disp32]
    std::uint8_t disp_offset = 0;   ///< byte offset of the displacement (rip_relative)
    bool is_call = false;
    bool ends_flow = false;         ///< ret / unconditional jmp / ud2 / int3 / hlt
};

/// Linear-sweep disassembly of executable code: which addresses start an instruction and
/// which are targets of direct branches (or relocations / the entry point).
class CodeMap {
public:
    /// Sweeps all mapped executable segments of `image`. Addresses are ELF vaddrs.
    static CodeMap build(const ElfImage& image);
    /// Sweeps one block of code (tests, or callers that already extracted code).
    static CodeMap from_code(std::span<const std::uint8_t> code, std::uint64_t vaddr);

    /// Marks extra addresses as branch targets (ignored if outside executable code).
    void add_branch_target(std::uint64_t vaddr);

    bool contains(std::uint64_t vaddr) const { return region_for(vaddr) != nullptr; }
    bool is_instruction_start(std::uint64_t vaddr) const;
    bool is_branch_target(std::uint64_t vaddr) const;
    /// Decodes the instruction at `vaddr` (must be an instruction start).
    std::optional<Instruction> decode(std::uint64_t vaddr) const;
    /// The instruction that precedes the one at `vaddr` in the sweep.
    std::optional<std::uint64_t> previous_instruction(std::uint64_t vaddr) const;
    /// Bytes at `vaddr` (empty if outside the swept code).
    std::span<const std::uint8_t> bytes(std::uint64_t vaddr, std::size_t size) const;

    std::size_t instruction_count() const { return instruction_count_; }
    std::size_t undecodable_bytes() const { return undecodable_bytes_; }
    /// Instructions the sweep decoded as `syscall`, in address order.
    const std::vector<std::uint64_t>& syscalls() const { return syscalls_; }
    /// Instructions carrying an fs segment prefix, in address order.
    const std::vector<std::uint64_t>& fs_prefixed() const { return fs_prefixed_; }

private:
    struct Region {
        std::uint64_t vaddr = 0;
        std::vector<std::uint8_t> code;
        std::vector<bool> starts;
        std::vector<bool> targets;
    };
    const Region* region_for(std::uint64_t vaddr) const;
    void sweep(Region& region);

    std::vector<Region> regions_;
    std::size_t instruction_count_ = 0;
    std::size_t undecodable_bytes_ = 0;
    std::vector<std::uint64_t> syscalls_;
    std::vector<std::uint64_t> fs_prefixed_;
};

struct RejectedSite {
    PatchSite site;
    std::string reason;
};

struct SiteVerification {
    std::vector<PatchSite> confirmed;  ///< exact length/register/displacement from Zydis
    std::vector<RejectedSite> rejected;
};

/// Confirms byte-scan candidates with the disassembler (step 3 above).
SiteVerification verify_patch_sites(const CodeMap& map, std::span<const PatchSite> candidates);

/// Every site the sweep found (step 3): syscalls, `mov r64, fs:[disp32]` (FsTlsLoad) and
/// any other instruction with an fs: memory operand (FsAccess). fs prefixes on instructions
/// without a memory operand are ignored (the CPU ignores them too).
std::vector<PatchSite> find_patch_sites(const CodeMap& map);

/// Disassembly of the ELF entry point, to check the process-entry ABI of a real title.
struct EntryProbe {
    std::vector<std::string> lines;  ///< "vaddr  bytes  intel-syntax"
    /// Argument registers (rdi, rsi, rdx, rcx, r8, r9) read before being written.
    std::vector<std::string> args_read_first;
    /// A stack slot (e.g. argc at [rsp]) is read before rsp is first modified.
    bool reads_initial_stack = false;
};

/// Follows the code at the entry point linearly for up to `max_instructions`, stopping at
/// the first ret / unconditional jmp. Throws std::runtime_error if the entry is not in code.
EntryProbe probe_entry(const ElfImage& image, std::size_t max_instructions = 40);

/// Where trampolines live and how they reach libkernel. All addresses are runtime addresses.
struct TrampolineConfig {
    std::uint64_t load_bias = 0;          ///< runtime address = ELF vaddr + load_bias
    std::uint64_t base = 0;               ///< runtime address of trampolines[0]
    std::uint64_t syscall_hook_slot = 0;  ///< 8-byte cell holding &ps4_trap_syscall
    std::uint64_t fs_load_hook_slot = 0;  ///< 8-byte cell holding &ps4_trap_fs_load
};

/// Bytes to overwrite in the guest image (ELF vaddr).
struct CodeEdit {
    std::uint64_t vaddr = 0;
    std::vector<std::uint8_t> bytes;
};

struct RewriteResult {
    std::vector<CodeEdit> edits;
    std::vector<std::uint8_t> trampolines;  ///< to be mapped at TrampolineConfig::base
    std::vector<PatchSite> patched;
    std::vector<RejectedSite> unpatchable;
};

/// Rewrites confirmed sites into `jmp rel32` + trampoline (step 4 above). Sites that cannot
/// be rewritten safely are returned in `unpatchable`; the caller decides whether to fail.
RewriteResult rewrite_patch_sites(const CodeMap& map, std::span<const PatchSite> confirmed,
                                  const TrampolineConfig& config);

}  // namespace ps4rl
