#pragma once
// PS4 ELF64 parser: headers, program headers and the SCE NID import table.
//
// Input files are untrusted: every read is bounds-checked and failures throw ElfError.
// Constants below are facts about the file format (values only, written from scratch).

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace ps4rl {

class ElfError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

namespace elf {

// e_type
inline constexpr std::uint16_t ET_EXEC = 2;
inline constexpr std::uint16_t ET_DYN = 3;
inline constexpr std::uint16_t ET_SCE_EXEC = 0xFE00;
inline constexpr std::uint16_t ET_SCE_REPLAY_EXEC = 0xFE01;
inline constexpr std::uint16_t ET_SCE_RELEXEC = 0xFE04;
inline constexpr std::uint16_t ET_SCE_STUBLIB = 0xFE0C;
inline constexpr std::uint16_t ET_SCE_DYNEXEC = 0xFE10;
inline constexpr std::uint16_t ET_SCE_DYNAMIC = 0xFE18;

inline constexpr std::uint16_t EM_X86_64 = 62;

// p_type
inline constexpr std::uint32_t PT_NULL = 0;
inline constexpr std::uint32_t PT_LOAD = 1;
inline constexpr std::uint32_t PT_DYNAMIC = 2;
inline constexpr std::uint32_t PT_INTERP = 3;
inline constexpr std::uint32_t PT_TLS = 7;
inline constexpr std::uint32_t PT_SCE_RELA = 0x60000000;
inline constexpr std::uint32_t PT_SCE_DYNLIBDATA = 0x61000000;
inline constexpr std::uint32_t PT_SCE_PROCPARAM = 0x61000001;
inline constexpr std::uint32_t PT_SCE_MODULE_PARAM = 0x61000002;
inline constexpr std::uint32_t PT_SCE_RELRO = 0x61000010;
inline constexpr std::uint32_t PT_GNU_EH_FRAME = 0x6474E550;
inline constexpr std::uint32_t PT_SCE_COMMENT = 0x6FFFFF00;
inline constexpr std::uint32_t PT_SCE_LIBVERSION = 0x6FFFFF01;

// p_flags
inline constexpr std::uint32_t PF_X = 1;
inline constexpr std::uint32_t PF_W = 2;
inline constexpr std::uint32_t PF_R = 4;

// d_tag (standard)
inline constexpr std::int64_t DT_NULL = 0;
inline constexpr std::int64_t DT_NEEDED = 1;
inline constexpr std::int64_t DT_RELA = 7;
inline constexpr std::int64_t DT_INIT = 12;
inline constexpr std::int64_t DT_FINI = 13;
inline constexpr std::int64_t DT_SONAME = 14;
inline constexpr std::int64_t DT_INIT_ARRAY = 25;
inline constexpr std::int64_t DT_FINI_ARRAY = 26;
inline constexpr std::int64_t DT_INIT_ARRAYSZ = 27;
inline constexpr std::int64_t DT_FINI_ARRAYSZ = 28;
inline constexpr std::int64_t DT_PREINIT_ARRAY = 32;
inline constexpr std::int64_t DT_PREINIT_ARRAYSZ = 33;
// d_tag (SCE). Table offsets are relative to the PT_SCE_DYNLIBDATA segment.
inline constexpr std::int64_t DT_SCE_FINGERPRINT = 0x61000007;
inline constexpr std::int64_t DT_SCE_ORIGINAL_FILENAME = 0x61000009;
inline constexpr std::int64_t DT_SCE_MODULE_INFO = 0x6100000D;
inline constexpr std::int64_t DT_SCE_NEEDED_MODULE = 0x6100000F;
inline constexpr std::int64_t DT_SCE_MODULE_ATTR = 0x61000011;
inline constexpr std::int64_t DT_SCE_EXPORT_LIB = 0x61000013;
inline constexpr std::int64_t DT_SCE_IMPORT_LIB = 0x61000015;
inline constexpr std::int64_t DT_SCE_EXPORT_LIB_ATTR = 0x61000017;
inline constexpr std::int64_t DT_SCE_IMPORT_LIB_ATTR = 0x61000019;
inline constexpr std::int64_t DT_SCE_HASH = 0x61000025;
inline constexpr std::int64_t DT_SCE_PLTGOT = 0x61000027;
inline constexpr std::int64_t DT_SCE_JMPREL = 0x61000029;
inline constexpr std::int64_t DT_SCE_PLTREL = 0x6100002B;
inline constexpr std::int64_t DT_SCE_PLTRELSZ = 0x6100002D;
inline constexpr std::int64_t DT_SCE_RELA = 0x6100002F;
inline constexpr std::int64_t DT_SCE_RELASZ = 0x61000031;
inline constexpr std::int64_t DT_SCE_RELAENT = 0x61000033;
inline constexpr std::int64_t DT_SCE_STRTAB = 0x61000035;
inline constexpr std::int64_t DT_SCE_STRSZ = 0x61000037;
inline constexpr std::int64_t DT_SCE_SYMTAB = 0x61000039;
inline constexpr std::int64_t DT_SCE_SYMENT = 0x6100003B;
inline constexpr std::int64_t DT_SCE_HASHSZ = 0x6100003D;
inline constexpr std::int64_t DT_SCE_SYMTABSZ = 0x6100003F;

// Relocation types (x86-64)
inline constexpr std::uint32_t R_X86_64_NONE = 0;
inline constexpr std::uint32_t R_X86_64_64 = 1;
inline constexpr std::uint32_t R_X86_64_GLOB_DAT = 6;
inline constexpr std::uint32_t R_X86_64_JUMP_SLOT = 7;
inline constexpr std::uint32_t R_X86_64_RELATIVE = 8;
inline constexpr std::uint32_t R_X86_64_DTPMOD64 = 16;
inline constexpr std::uint32_t R_X86_64_DTPOFF64 = 17;
inline constexpr std::uint32_t R_X86_64_TPOFF64 = 18;

// Symbol types (low nibble of st_info)
inline constexpr std::uint8_t STT_NOTYPE = 0;
inline constexpr std::uint8_t STT_OBJECT = 1;
inline constexpr std::uint8_t STT_FUNC = 2;
inline constexpr std::uint8_t STT_TLS = 6;

// Symbol bindings (high nibble of st_info)
inline constexpr std::uint8_t STB_LOCAL = 0;
inline constexpr std::uint8_t STB_GLOBAL = 1;
inline constexpr std::uint8_t STB_WEAK = 2;

inline constexpr std::uint16_t SHN_UNDEF = 0;

inline constexpr std::size_t EHDR_SIZE = 64;
inline constexpr std::size_t PHDR_SIZE = 56;
inline constexpr std::size_t DYN_SIZE = 16;
inline constexpr std::size_t SYM_SIZE = 24;
inline constexpr std::size_t RELA_SIZE = 24;

}  // namespace elf

struct ElfHeader {
    std::uint8_t os_abi = 0;
    std::uint16_t type = 0;
    std::uint16_t machine = 0;
    std::uint64_t entry = 0;
    std::uint64_t phoff = 0;
    std::uint16_t phentsize = 0;
    std::uint16_t phnum = 0;
};

struct ProgramHeader {
    std::uint32_t type = 0;
    std::uint32_t flags = 0;
    std::uint64_t offset = 0;
    std::uint64_t vaddr = 0;
    std::uint64_t paddr = 0;
    std::uint64_t filesz = 0;
    std::uint64_t memsz = 0;
    std::uint64_t align = 0;

    bool is_executable() const { return (flags & elf::PF_X) != 0; }
    bool is_writable() const { return (flags & elf::PF_W) != 0; }
    /// Segments the PS4 kernel maps into memory (PT_LOAD and PT_SCE_RELRO).
    bool is_mapped() const { return type == elf::PT_LOAD || type == elf::PT_SCE_RELRO; }
};

/// A PS4 module (e.g. "libkernel") listed by DT_SCE_NEEDED_MODULE.
struct ModuleInfo {
    std::uint16_t id = 0;
    std::string name;
    std::uint8_t version_major = 0;
    std::uint8_t version_minor = 0;
};

/// A PS4 library inside a module, listed by DT_SCE_IMPORT_LIB.
struct LibraryInfo {
    std::uint16_t id = 0;
    std::string name;
    std::uint16_t version = 0;
};

/// One relocation that binds to an imported NID ("<nid>#<lib>#<mod>").
struct ImportedSymbol {
    std::string nid;
    std::uint16_t library_id = 0;
    std::uint16_t module_id = 0;
    std::string library;  ///< resolved library name, empty if unknown id
    std::string module;   ///< resolved module name, empty if unknown id
    std::uint32_t reloc_type = 0;
    std::uint64_t reloc_offset = 0;  ///< guest virtual address of the slot to patch
    std::int64_t addend = 0;         ///< r_addend
    std::uint8_t symbol_type = 0;    ///< STT_* of the symbol
    bool weak = false;               ///< STB_WEAK: may stay unresolved (binds to 0)
    /// A weak reference by plain name ("module_stop") instead of "<nid>#<lib>#<mod>": the PS4
    /// linker resolves imports by NID only, so it never resolves (nid holds the plain name,
    /// library / module are empty). Only weak references may be plain; strong ones are rejected.
    bool plain_name = false;

    bool is_function() const {
        return reloc_type == elf::R_X86_64_JUMP_SLOT || symbol_type == elf::STT_FUNC;
    }
};

/// A symbol this module (PRX) exports: defined, global or weak, named "<nid>#<lib>#<mod>".
struct ExportedSymbol {
    std::string nid;
    std::uint16_t library_id = 0;
    std::string library;      ///< DT_SCE_EXPORT_LIB name, empty if unknown id
    std::uint64_t value = 0;  ///< st_value (ELF vaddr; offset in the TLS block for STT_TLS)
    std::uint64_t size = 0;
    std::uint8_t type = 0;     ///< STT_*
    std::uint8_t binding = 0;  ///< STB_*
};

/// Constructors the loader runs for a shared module (DT_INIT etc.). Addresses are vaddrs.
struct InitInfo {
    std::optional<std::uint64_t> init;  ///< DT_INIT (0 is a valid address in a PRX)
    std::optional<std::uint64_t> fini;  ///< DT_FINI
    std::uint64_t preinit_array = 0, preinit_array_size = 0;
    std::uint64_t init_array = 0, init_array_size = 0;
};

/// Any dynamic relocation (DT_SCE_JMPREL and DT_SCE_RELA), in table order.
struct Relocation {
    std::uint64_t offset = 0;  ///< r_offset (ELF virtual address)
    std::uint32_t type = 0;    ///< R_X86_64_*
    std::int64_t addend = 0;
    std::uint32_t symbol_index = 0;  ///< 0 = no symbol (e.g. R_X86_64_RELATIVE)
    bool symbol_defined = false;     ///< symbol is defined in this image (st_shndx != UNDEF)
    std::uint64_t symbol_value = 0;  ///< st_value of a defined symbol
    std::uint8_t symbol_type = 0;    ///< STT_*
    std::int32_t import_index = -1;  ///< index into ElfImage::imports() for imported symbols
};

class ElfImage {
public:
    /// Parses an in-memory ELF. Throws ElfError on malformed or unsupported input.
    static ElfImage from_bytes(std::vector<std::uint8_t> bytes);
    /// Reads and parses a file. Throws ElfError (also for I/O errors).
    static ElfImage from_file(const std::filesystem::path& path);

    const ElfHeader& header() const { return header_; }
    const std::vector<ProgramHeader>& program_headers() const { return phdrs_; }
    const std::vector<std::string>& needed_files() const { return needed_files_; }
    const std::vector<ModuleInfo>& needed_modules() const { return modules_; }
    const std::vector<LibraryInfo>& imported_libraries() const { return libraries_; }
    const std::vector<ImportedSymbol>& imports() const { return imports_; }
    /// Symbols this module exports (empty for executables).
    const std::vector<ExportedSymbol>& exports() const { return exports_; }
    /// DT_SCE_EXPORT_LIB entries.
    const std::vector<LibraryInfo>& exported_libraries() const { return export_libraries_; }
    /// DT_SCE_MODULE_INFO: the module's own name ("libc"), if present.
    const std::optional<ModuleInfo>& module_info() const { return module_info_; }
    /// DT_SONAME ("libc.prx"), empty if absent.
    const std::string& soname() const { return soname_; }
    const InitInfo& init_info() const { return init_; }
    const std::vector<Relocation>& relocations() const { return relocations_; }
    const std::vector<std::uint8_t>& bytes() const { return bytes_; }

    /// True for SCE e_type values (ET_SCE_*).
    bool is_ps4_executable() const;
    /// True when p_vaddr values are relative and the kernel picks the base (ET_SCE_DYNEXEC...).
    bool is_relocatable() const;

    const ProgramHeader* find_segment(std::uint32_t type) const;
    /// File bytes of a segment (filesz bytes starting at offset).
    std::span<const std::uint8_t> segment_data(const ProgramHeader& ph) const;

private:
    ElfImage() = default;
    void parse();
    void parse_dynamic();

    std::vector<std::uint8_t> bytes_;
    ElfHeader header_;
    std::vector<ProgramHeader> phdrs_;
    std::vector<std::string> needed_files_;
    std::vector<ModuleInfo> modules_;
    std::vector<LibraryInfo> libraries_;
    std::vector<ImportedSymbol> imports_;
    std::vector<ExportedSymbol> exports_;
    std::vector<LibraryInfo> export_libraries_;
    std::optional<ModuleInfo> module_info_;
    std::string soname_;
    InitInfo init_;
    std::vector<Relocation> relocations_;
};

/// Decodes the SCE base64 numbers used in "<nid>#<lib>#<mod>" symbol names.
/// Alphabet: A-Z a-z 0-9 + -  (big-endian, 6 bits per character).
std::optional<std::uint64_t> decode_sce_base64(std::string_view text);

std::string_view elf_type_name(std::uint16_t type);
std::string_view program_header_type_name(std::uint32_t type);
std::string_view reloc_type_name(std::uint32_t type);

}  // namespace ps4rl
