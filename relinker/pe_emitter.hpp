#pragma once
// PE32+ emitter: lays out PS4 segments as PE sections and (eventually) writes a native
// Windows executable whose Import Address Table binds to our libs/*.dll.
//
// Base address: PS4 code is linked to run at guest address 0x400000 (ET_SCE_EXEC uses
// absolute vaddrs; ET_SCE_DYNEXEC vaddrs are relative and the PS4 kernel loads them there).
// We keep every guest byte at its original address, so the image is NOT relocatable:
//   * IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE (ASLR) and HIGH_ENTROPY_VA are cleared,
//   * IMAGE_FILE_RELOCS_STRIPPED is set, so the loader must honour ImageBase.
// PE headers must sit at RVA 0, which would overlap guest address 0x400000, so ImageBase is
// placed `header_reserve` (64 KiB, the PE ImageBase granularity) below the guest base:
// ImageBase = 0x3F0000 and guest 0x400000 == RVA 0x10000.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "elf_parser.hpp"

namespace ps4rl {

namespace pe {
inline constexpr std::uint16_t IMAGE_FILE_MACHINE_AMD64 = 0x8664;
inline constexpr std::uint16_t IMAGE_FILE_RELOCS_STRIPPED = 0x0001;
inline constexpr std::uint16_t IMAGE_FILE_EXECUTABLE_IMAGE = 0x0002;
inline constexpr std::uint16_t IMAGE_FILE_LARGE_ADDRESS_AWARE = 0x0020;
inline constexpr std::uint16_t IMAGE_NT_OPTIONAL_HDR64_MAGIC = 0x020B;
inline constexpr std::uint16_t IMAGE_SUBSYSTEM_WINDOWS_CUI = 3;
inline constexpr std::uint16_t IMAGE_DLLCHARACTERISTICS_HIGH_ENTROPY_VA = 0x0020;
inline constexpr std::uint16_t IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE = 0x0040;
inline constexpr std::uint16_t IMAGE_DLLCHARACTERISTICS_NX_COMPAT = 0x0100;
inline constexpr std::uint16_t IMAGE_DLLCHARACTERISTICS_TERMINAL_SERVER_AWARE = 0x8000;
inline constexpr std::uint32_t IMAGE_SCN_CNT_CODE = 0x00000020;
inline constexpr std::uint32_t IMAGE_SCN_CNT_INITIALIZED_DATA = 0x00000040;
inline constexpr std::uint32_t IMAGE_SCN_CNT_UNINITIALIZED_DATA = 0x00000080;
inline constexpr std::uint32_t IMAGE_SCN_MEM_EXECUTE = 0x20000000;
inline constexpr std::uint32_t IMAGE_SCN_MEM_READ = 0x40000000;
inline constexpr std::uint32_t IMAGE_SCN_MEM_WRITE = 0x80000000;
inline constexpr std::size_t DOS_HEADER_SIZE = 64;
inline constexpr std::size_t FILE_HEADER_SIZE = 20;
inline constexpr std::size_t OPTIONAL_HEADER64_SIZE = 240;
inline constexpr std::size_t SECTION_HEADER_SIZE = 40;
}  // namespace pe

struct PeEmitOptions {
    std::uint64_t guest_base = 0x400000;     ///< load address of relocatable PS4 images
    std::uint32_t header_reserve = 0x10000;  ///< space below guest_base for PE headers
    std::uint32_t section_alignment = 0x1000;
    std::uint32_t file_alignment = 0x200;
    std::uint16_t subsystem = pe::IMAGE_SUBSYSTEM_WINDOWS_CUI;
};

struct PeSection {
    std::string name;  ///< <= 8 chars
    std::uint32_t rva = 0;
    std::uint32_t virtual_size = 0;
    std::uint32_t raw_offset = 0;  ///< file offset in the output PE (0 if no raw data)
    std::uint32_t raw_size = 0;
    std::uint32_t characteristics = 0;
    std::uint64_t source_offset = 0;  ///< offset of the data in the input ELF
    std::uint64_t source_size = 0;    ///< bytes to copy from the input ELF
};

struct PeImportLibrary {
    std::string dll;                  ///< e.g. "libkernel.dll"
    std::vector<std::string> nids;    ///< unique NIDs imported from this DLL
};

struct PeLayout {
    std::uint64_t image_base = 0;
    std::uint32_t entry_rva = 0;
    std::uint32_t size_of_headers = 0;
    std::uint32_t size_of_image = 0;
    std::vector<PeSection> sections;
    std::vector<PeImportLibrary> imports;
    std::vector<std::string> unsupported_libraries;  ///< PS4 modules with no native DLL yet
};

/// Maps a PS4 module name (DT_SCE_NEEDED_MODULE) to the native DLL that replaces it.
std::optional<std::string_view> native_dll_for_module(std::string_view ps4_module);

class PeEmitter {
public:
    explicit PeEmitter(PeEmitOptions options = {}) : options_(options) {}

    const PeEmitOptions& options() const { return options_; }

    /// Computes section layout and import grouping. Throws std::runtime_error on images
    /// that cannot be placed at their preferred address.
    PeLayout plan(const ElfImage& image) const;

    /// Serializes DOS header, NT headers and section table, padded to file_alignment.
    std::vector<std::uint8_t> build_headers(const PeLayout& layout) const;

    /// Writes the final executable. Not implemented yet:
    /// throws "UNIMPLEMENTED: relinker::PeEmitter::emit ...".
    void emit(const ElfImage& image, const std::filesystem::path& output) const;

private:
    PeEmitOptions options_;
};

}  // namespace ps4rl
