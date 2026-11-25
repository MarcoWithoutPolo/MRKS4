#pragma once
// Where code ends inside an executable segment.
//
// PS4 images carry no section headers, and the R-X PT_LOAD holds .init/.text/.fini/.plt
// followed by .rodata, .eh_frame_hdr and .eh_frame. Disassembling the data part "finds"
// instructions in strings and jump tables (ASCII 'd' is 0x64, the fs prefix) that the
// patcher would then rewrite, corrupting read-only data. The end of code is taken from:
//
//   * the .eh_frame_hdr binary-search table (PT_GNU_EH_FRAME): the pc range of every FDE;
//   * the PLT: each R_X86_64_JUMP_SLOT GOT slot initially holds the address of its own
//     16-byte PLT stub + 6 (the lazy-binding `push`), so the last stub's end is known.
//
// The code part of a segment is [segment start, max(FDE ends, PLT stub ends, entry + 1)).
// When neither source says anything about a segment, or the unwind table is malformed or
// disagrees with its FDEs, the whole segment counts as code: unpatchable "sites" in data
// are then reported loudly instead of real code being skipped silently.

#include <cstdint>

#include "elf_parser.hpp"

namespace ps4rl {

struct CodeExtent {
    std::uint64_t begin = 0;      ///< ELF vaddr of the first code byte (segment start)
    std::uint64_t end = 0;        ///< exclusive; <= segment start + filesz
    bool from_metadata = false;   ///< false: no usable evidence, whole segment assumed
};

/// The code part of executable segment `segment` of `image`.
CodeExtent code_extent(const ElfImage& image, const ProgramHeader& segment);

}  // namespace ps4rl
