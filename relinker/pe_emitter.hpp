#pragma once
// PE32+ emitter: turns a PS4 ELF into a native Windows executable whose imports bind to our
// libs/*.dll.
//
// Base address: PS4 code is linked to run at guest address 0x400000 (ET_SCE_EXEC uses
// absolute vaddrs; ET_SCE_DYNEXEC vaddrs are relative and the PS4 kernel loads them there).
// We keep every guest byte at its original address, so the image is NOT relocatable:
//   * IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE (ASLR) and HIGH_ENTROPY_VA are cleared,
//   * IMAGE_FILE_RELOCS_STRIPPED is set, so the loader must honour ImageBase.
// PE headers must sit at RVA 0, which would overlap guest address 0x400000, so ImageBase is
// placed `header_reserve` (64 KiB, the PE ImageBase granularity) below the guest base:
// ImageBase = 0x3F0000 and guest 0x400000 == RVA 0x10000.
//
// Bundled modules (the title's own sce_module/*.prx, unwrapped to ELF) are linked into the
// same image: each is placed after the previous one on a 64 KiB boundary and relocated there.
//
// Output image (RVA order):
//   headers | .gap ... | guest segments at their guest addresses (pages shared by two
//   segments are merged into one section) | bundled modules' segments | .ps4rt | .ps4tr
//
//   .ps4rt (RW data): ps4::rt::StartInfo, the import fixup table, the import directory,
//          ILT/IAT, hint/name table and diagnostic strings.
//   .ps4tr (RX code): patch trampolines (patcher.hpp), the process entry stub
//          (calls libkernel's ps4_start), and one loud stub per unresolved import.
//
// Relocations are applied statically (the base never changes) except imports, which become
// ImportFixups: the Windows loader fills the IAT, then ps4_start copies each IAT entry into
// the guest GOT slot before the guest entry point runs.
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "elf_parser.hpp"
#include "nid_resolver.hpp"
#include "patcher.hpp"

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
    std::uint64_t stack_reserve = 0x800000;  ///< 8 MiB: the guest runs on the main thread stack
    /// All of it committed: PS4 code allocates large stack frames with a plain `sub rsp` and no
    /// probes (its stacks are fully mapped). Windows grows a stack one guard page at a time,
    /// so the first touch past the guard page would be an access violation.
    std::uint64_t stack_commit = 0x800000;
    /// Sites the patcher cannot rewrite safely become `ud2` (crash loudly if reached)
    /// instead of failing the relink.
    bool allow_unpatched = false;
    /// PS4 system module -> bundled module that also exports its NIDs. An import from such a
    /// module (when it is not bundled itself) binds to the bundled module's export if there
    /// is one, else takes the native-DLL path. libSceLibcInternal is the system's copy of
    /// libc: the title's own libc.prx exports the same NIDs.
    std::map<std::string, std::string> module_fallbacks = {{"libSceLibcInternal", "libc"}};
    /// Host folder the title sees as /app0 (its own files, read-only), stored in the output
    /// as given (callers pass an absolute path). Empty: /app0 is not mounted.
    std::string app0_dir;
};

struct PeSection {
    std::string name;  ///< <= 8 chars
    std::uint32_t rva = 0;
    std::uint32_t virtual_size = 0;
    std::uint32_t raw_offset = 0;  ///< file offset in the output PE (0 if no raw data)
    std::uint32_t raw_size = 0;
    std::uint32_t characteristics = 0;
    std::uint64_t source_offset = 0;  ///< offset of the data in the input ELF (first segment)
    std::uint64_t source_size = 0;    ///< bytes to copy from the input ELF (first segment)
    std::vector<std::size_t> segments;  ///< program header indices mapped by this section
    std::size_t module = 0;             ///< which linked image (0 = the executable)
};

/// Where one linked image lives (images[0] is the executable, then bundled modules).
struct PlacedModule {
    std::string name;
    std::uint64_t bias = 0;  ///< runtime address = ELF vaddr + bias
    std::uint64_t end = 0;   ///< first address past its mapped segments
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
    std::uint32_t import_directory_rva = 0;  ///< data directory 1
    std::uint32_t import_directory_size = 0;
    std::uint32_t iat_rva = 0;  ///< data directory 12
    std::uint32_t iat_size = 0;
    std::vector<PeImportLibrary> imports;
    std::vector<std::string> unsupported_libraries;  ///< PS4 modules with no native DLL yet
    std::vector<PlacedModule> modules;               ///< link order; TLS module id = index + 1
};

/// One import that no implementation stands behind, as a record (EmitReport::missing): the
/// same facts as the `stubbed` / `unresolved` lines, for tools that plan library work
/// (ps4-relinker --list-missing, tools/import_backlog.py).
struct MissingImport {
    enum class Kind {
        Stub,         ///< bound to a PS4_UNIMPLEMENTED stub of the native library
        NoExport,     ///< the native library has no export for this NID
        NoLibrary,    ///< the PS4 module has no native library
        NotInModule,  ///< the bundled module that should provide it does not export it
        PlainName,    ///< weak reference by plain name: never resolved on a PS4 either
    };
    Kind kind = Kind::NoExport;
    std::string importer;  ///< linked image that imports it (module_name())
    std::string module;    ///< PS4 module it is imported from
    std::string library;   ///< PS4 library inside that module
    std::string nid;
    std::string name;      ///< PS4 function name when the native library knows it
    bool function = true;  ///< false: a data import
    bool weak = false;

    friend bool operator==(const MissingImport&, const MissingImport&) = default;
};

std::string_view missing_import_kind_name(MissingImport::Kind kind);

/// What build() did, for the CLI and tests.
struct EmitReport {
    PeLayout layout;
    std::size_t patch_candidates = 0;  ///< byte-scan hits
    std::size_t false_positives = 0;   ///< candidates Zydis rejected
    std::size_t patched_syscalls = 0;
    std::size_t patched_fs_loads = 0;     ///< mov r64, fs:[disp32]
    std::size_t patched_fs_accesses = 0;  ///< any other fs: memory instruction
    std::vector<RejectedSite> unpatchable;
    std::size_t import_fixups = 0;
    std::vector<std::string> stubbed;     ///< imports bound to a PS4_UNIMPLEMENTED stub
    std::vector<std::string> unresolved;  ///< imports with no native export at all
    /// Both lists above as records, one per (importer, module, NID), in link order.
    std::vector<MissingImport> missing;
    std::vector<std::string> warnings;
    std::size_t static_bindings = 0;        ///< imports bound directly to a bundled module
    std::vector<std::string> module_inits;  ///< bundled modules whose DT_INIT runs, in order
};

/// Name a linked image is known by: DT_SCE_MODULE_INFO, else DT_SONAME without extension.
std::string module_name(const ElfImage& image, std::size_t index);

/// Maps a PS4 module name (DT_SCE_NEEDED_MODULE) to the native DLL that replaces it.
std::optional<std::string_view> native_dll_for_module(std::string_view ps4_module);

class PeEmitter {
public:
    explicit PeEmitter(PeEmitOptions options = {}) : options_(options) {}

    const PeEmitOptions& options() const { return options_; }

    /// Computes section layout and import grouping. Throws std::runtime_error on images
    /// that cannot be placed at their preferred address.
    PeLayout plan(const ElfImage& image) const;
    /// Same for an executable (images[0]) linked with bundled modules (PRX), which are
    /// placed after it on 64 KiB boundaries.
    PeLayout plan(std::span<const ElfImage* const> images) const;

    /// Serializes DOS header, NT headers and section table, padded to file_alignment.
    std::vector<std::uint8_t> build_headers(const PeLayout& layout) const;

    /// Builds the complete executable: guest sections, applied relocations, patched code,
    /// trampolines, import table and runtime start info. Throws std::runtime_error on input
    /// it cannot translate faithfully (and "UNIMPLEMENTED: relinker::..." for features that
    /// are not written yet).
    std::vector<std::uint8_t> build(const ElfImage& image, const NidResolver& resolver,
                                    EmitReport* report = nullptr) const;
    /// Static link of an executable (images[0]) with the title's bundled modules: an import
    /// from a module that is bundled binds directly to its export (never to a native DLL);
    /// every image is patched and relocated; each gets its own static TLS block (module id
    /// = position + 1); bundled modules' DT_INIT run before the entry point, dependencies
    /// first (see ps4::rt::StartInfo).
    std::vector<std::uint8_t> build(std::span<const ElfImage* const> images, const NidResolver& resolver,
                                    EmitReport* report = nullptr) const;

    /// build() and write the result to `output`.
    void emit(const ElfImage& image, const NidResolver& resolver,
              const std::filesystem::path& output, EmitReport* report = nullptr) const;
    void emit(std::span<const ElfImage* const> images, const NidResolver& resolver,
              const std::filesystem::path& output, EmitReport* report = nullptr) const;

private:
    PeEmitOptions options_;
};

}  // namespace ps4rl
