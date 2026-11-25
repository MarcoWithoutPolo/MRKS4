#pragma once
// Unwraps a PS4 SELF container whose segments are stored in plain form (the "fake-signed"
// SELF a console dump produces for a decrypted eboot.bin) back into an ELF.
//
// Layout (public format facts; all little-endian):
//   0x00  u32 magic 4F 15 3D 1D
//   0x18  u16 number of entries
//   0x20  entries, 0x20 bytes each: u64 props, u64 offset, u64 filesz, u64 memsz
//           props bit 1  = encrypted, bit 3 = compressed,
//           props bit 11 = entry carries segment data ("blocked"),
//           props bits 20-31 = index of the program header the data belongs to
//   0x20 + 0x20 * count: the original ELF header, followed by its program headers
//
// Encrypted or compressed segments are rejected: ps4-relinker never decrypts anything.
// Use the decrypted executable from your own console dump.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace ps4rl {

struct SelfEntry {
    std::uint64_t props = 0;
    std::uint64_t offset = 0;
    std::uint64_t filesz = 0;
    std::uint64_t memsz = 0;

    bool encrypted() const { return (props & 0x2) != 0; }
    bool compressed() const { return (props & 0x8) != 0; }
    bool has_segment_data() const { return (props & 0x800) != 0; }
    unsigned segment_index() const { return static_cast<unsigned>((props >> 20) & 0xFFF); }
};

struct SelfInfo {
    std::vector<SelfEntry> entries;
    std::uint64_t elf_offset = 0;       ///< where the embedded ELF header starts
    std::vector<std::string> warnings;  ///< segments left zero-filled (not needed to run)
};

/// True if `bytes` starts with the SELF magic.
bool is_self(std::span<const std::uint8_t> bytes);

/// Parses the SELF header and entry table (bounds-checked; throws ElfError).
SelfInfo parse_self(std::span<const std::uint8_t> bytes);

/// Rebuilds the ELF: header + program headers, each segment's data at its p_offset.
/// Throws ElfError for encrypted/compressed segments or when a segment needed to run
/// (PT_LOAD, PT_SCE_RELRO, PT_DYNAMIC, PT_SCE_DYNLIBDATA) has no data in the SELF.
std::vector<std::uint8_t> unwrap_self(std::span<const std::uint8_t> bytes, SelfInfo* info = nullptr);

}  // namespace ps4rl
