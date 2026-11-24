#pragma once
// Code patcher: finds PS4-specific instruction sites in executable segments that must be
// rewritten into trampolines calling our native libkernel.
//
//  * `syscall` (0F 05): the PS4 kernel ABI differs from the host OS; every site becomes a
//    call into libkernel's syscall dispatcher.
//  * `mov r64, fs:[disp32]` (64 [REX] 8B /r, SIB 0x25): PS4 code reads its thread control
//    block through the fs segment. x64 Windows user mode cannot use fs this way, so these
//    loads become calls to libkernel's TLS accessor.
//
// LIMITATION: scan_code() is a raw byte scan. Byte patterns can also appear inside other
// instructions' immediates/displacements, so results are *candidates*. Rewriting must be
// driven by a real disassembler (linear sweep + symbol/relocation hints) — tracked in
// docs/debt as relinker work. A 2-byte `syscall` is also too short for a rel32 jump, so
// rewriting needs to relocate neighbouring instructions into the trampoline.

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "elf_parser.hpp"

namespace ps4rl {

enum class PatchKind : std::uint8_t {
    Syscall,    ///< 0F 05
    FsTlsLoad,  ///< mov r64, qword ptr fs:[disp32]
};

struct PatchSite {
    PatchKind kind = PatchKind::Syscall;
    std::uint64_t vaddr = 0;        ///< guest virtual address of the first instruction byte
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

/// Rewrites the given sites in a copy of the image into trampolines.
/// Not implemented yet: throws "UNIMPLEMENTED: relinker::rewrite_patch_sites".
std::vector<std::uint8_t> rewrite_patch_sites(const ElfImage& image,
                                              std::span<const PatchSite> sites);

}  // namespace ps4rl
