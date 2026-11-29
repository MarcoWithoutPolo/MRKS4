#include "elf_parser.hpp"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>

namespace ps4rl {
namespace {

static_assert(std::numeric_limits<unsigned char>::digits == 8);
static_assert(std::endian::native == std::endian::little,
              "ps4-relinker currently assumes a little-endian host");

constexpr std::uint8_t kElfMagic[4] = {0x7F, 'E', 'L', 'F'};
constexpr std::uint8_t kSelfMagic[4] = {0x4F, 0x15, 0x3D, 0x1D};
constexpr std::uint8_t ELFCLASS64 = 2;
constexpr std::uint8_t ELFDATA2LSB = 1;

std::string hex(std::uint64_t v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
    return buf;
}

/// Bounds-checked little-endian reader over the whole file.
class Reader {
public:
    explicit Reader(std::span<const std::uint8_t> data) : data_(data) {}

    void require(std::uint64_t offset, std::uint64_t size, const char* what) const {
        if (offset > data_.size() || size > data_.size() - offset) {
            throw ElfError(std::string("truncated or out-of-bounds ") + what + " at offset " +
                           hex(offset) + " (size " + hex(size) + ", file size " +
                           hex(data_.size()) + ")");
        }
    }

    template <typename T>
    T read(std::uint64_t offset, const char* what) const {
        require(offset, sizeof(T), what);
        T value{};
        // Assemble little-endian bytes, then copy the low sizeof(T) bytes (LE host).
        std::uint64_t acc = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            acc |= static_cast<std::uint64_t>(data_[offset + i]) << (8 * i);
        }
        std::memcpy(&value, &acc, sizeof(T));
        return value;
    }

    std::string cstring(std::uint64_t offset, std::uint64_t limit, const char* what) const {
        require(offset, 0, what);
        const std::uint64_t end = std::min<std::uint64_t>(limit, data_.size());
        std::string out;
        for (std::uint64_t i = offset; i < end; ++i) {
            if (data_[i] == 0) return out;
            out.push_back(static_cast<char>(data_[i]));
        }
        throw ElfError(std::string("unterminated string in ") + what + " at offset " + hex(offset));
    }

private:
    std::span<const std::uint8_t> data_;
};

struct DynamicInfo {
    std::vector<std::uint64_t> needed;          // DT_NEEDED name offsets
    std::vector<std::uint64_t> needed_modules;  // DT_SCE_NEEDED_MODULE values
    std::vector<std::uint64_t> import_libs;     // DT_SCE_IMPORT_LIB values
    std::vector<std::uint64_t> export_libs;     // DT_SCE_EXPORT_LIB values
    std::optional<std::uint64_t> module_info, soname;
    std::optional<std::uint64_t> strtab, strsz, symtab, symtabsz, syment;
    std::optional<std::uint64_t> jmprel, pltrelsz, rela, relasz, relaent;
};

}  // namespace

std::optional<std::uint64_t> decode_sce_base64(std::string_view text) {
    if (text.empty() || text.size() > 10) return std::nullopt;  // 10 * 6 = 60 bits max
    std::uint64_t value = 0;
    for (char c : text) {
        std::uint64_t digit;
        if (c >= 'A' && c <= 'Z') digit = static_cast<std::uint64_t>(c - 'A');
        else if (c >= 'a' && c <= 'z') digit = 26 + static_cast<std::uint64_t>(c - 'a');
        else if (c >= '0' && c <= '9') digit = 52 + static_cast<std::uint64_t>(c - '0');
        else if (c == '+') digit = 62;
        else if (c == '-') digit = 63;
        else return std::nullopt;
        value = (value << 6) | digit;
    }
    return value;
}

ElfImage ElfImage::from_bytes(std::vector<std::uint8_t> bytes) {
    ElfImage image;
    image.bytes_ = std::move(bytes);
    image.parse();
    return image;
}

ElfImage ElfImage::from_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw ElfError("cannot open input file: " + path.string());
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
    if (in.bad()) throw ElfError("I/O error while reading: " + path.string());
    return from_bytes(std::move(bytes));
}

bool ElfImage::is_ps4_executable() const { return header_.type >= 0xFE00; }

bool ElfImage::is_relocatable() const {
    return header_.type == elf::ET_SCE_DYNEXEC || header_.type == elf::ET_SCE_DYNAMIC ||
           header_.type == elf::ET_SCE_RELEXEC || header_.type == elf::ET_DYN;
}

const ProgramHeader* ElfImage::find_segment(std::uint32_t type) const {
    for (const auto& ph : phdrs_) {
        if (ph.type == type) return &ph;
    }
    return nullptr;
}

std::span<const std::uint8_t> ElfImage::segment_data(const ProgramHeader& ph) const {
    Reader(bytes_).require(ph.offset, ph.filesz, "segment data");
    return std::span<const std::uint8_t>(bytes_).subspan(ph.offset, ph.filesz);
}

void ElfImage::parse() {
    const Reader r(bytes_);
    if (bytes_.size() >= 4 && std::memcmp(bytes_.data(), kSelfMagic, 4) == 0) {
        throw ElfError(
            "input is a signed/encrypted SELF container (magic 4F 15 3D 1D); "
            "ps4-relinker only accepts a decrypted ELF (eboot.elf)");
    }
    r.require(0, elf::EHDR_SIZE, "ELF header");
    if (std::memcmp(bytes_.data(), kElfMagic, 4) != 0) throw ElfError("not an ELF file (bad magic)");
    if (bytes_[4] != ELFCLASS64) throw ElfError("not a 64-bit ELF (EI_CLASS != ELFCLASS64)");
    if (bytes_[5] != ELFDATA2LSB) throw ElfError("not a little-endian ELF");

    header_.os_abi = bytes_[7];
    header_.type = r.read<std::uint16_t>(16, "e_type");
    header_.machine = r.read<std::uint16_t>(18, "e_machine");
    header_.entry = r.read<std::uint64_t>(24, "e_entry");
    header_.phoff = r.read<std::uint64_t>(32, "e_phoff");
    header_.phentsize = r.read<std::uint16_t>(54, "e_phentsize");
    header_.phnum = r.read<std::uint16_t>(56, "e_phnum");

    if (header_.machine != elf::EM_X86_64) {
        throw ElfError("unsupported e_machine " + std::to_string(header_.machine) +
                       " (expected x86-64 = 62)");
    }
    if (header_.phnum > 0 && header_.phentsize != elf::PHDR_SIZE) {
        throw ElfError("unexpected e_phentsize " + std::to_string(header_.phentsize));
    }

    phdrs_.reserve(header_.phnum);
    for (std::uint16_t i = 0; i < header_.phnum; ++i) {
        const std::uint64_t base = header_.phoff + std::uint64_t{i} * elf::PHDR_SIZE;
        r.require(base, elf::PHDR_SIZE, "program header");
        ProgramHeader ph;
        ph.type = r.read<std::uint32_t>(base + 0, "p_type");
        ph.flags = r.read<std::uint32_t>(base + 4, "p_flags");
        ph.offset = r.read<std::uint64_t>(base + 8, "p_offset");
        ph.vaddr = r.read<std::uint64_t>(base + 16, "p_vaddr");
        ph.paddr = r.read<std::uint64_t>(base + 24, "p_paddr");
        ph.filesz = r.read<std::uint64_t>(base + 32, "p_filesz");
        ph.memsz = r.read<std::uint64_t>(base + 40, "p_memsz");
        ph.align = r.read<std::uint64_t>(base + 48, "p_align");
        if (ph.filesz > 0) r.require(ph.offset, ph.filesz, "segment contents");
        if (ph.is_mapped() && ph.memsz < ph.filesz) {
            throw ElfError("segment " + std::to_string(i) + " has p_memsz < p_filesz");
        }
        phdrs_.push_back(ph);
    }

    parse_dynamic();
}

void ElfImage::parse_dynamic() {
    const ProgramHeader* dyn = find_segment(elf::PT_DYNAMIC);
    const ProgramHeader* dynlib = find_segment(elf::PT_SCE_DYNLIBDATA);
    if (dyn == nullptr || dynlib == nullptr) return;  // statically linked / not a PS4 dynamic ELF

    const Reader r(bytes_);
    DynamicInfo info;
    const std::uint64_t count = dyn->filesz / elf::DYN_SIZE;
    for (std::uint64_t i = 0; i < count; ++i) {
        const std::uint64_t at = dyn->offset + i * elf::DYN_SIZE;
        const auto tag = r.read<std::int64_t>(at, "d_tag");
        const auto val = r.read<std::uint64_t>(at + 8, "d_val");
        if (tag == elf::DT_NULL) break;
        switch (tag) {
            case elf::DT_NEEDED: info.needed.push_back(val); break;
            case elf::DT_SCE_NEEDED_MODULE: info.needed_modules.push_back(val); break;
            case elf::DT_SCE_IMPORT_LIB: info.import_libs.push_back(val); break;
            case elf::DT_SCE_EXPORT_LIB: info.export_libs.push_back(val); break;
            case elf::DT_SCE_MODULE_INFO: info.module_info = val; break;
            case elf::DT_SONAME: info.soname = val; break;
            case elf::DT_INIT: init_.init = val; break;
            case elf::DT_FINI: init_.fini = val; break;
            case elf::DT_PREINIT_ARRAY: init_.preinit_array = val; break;
            case elf::DT_PREINIT_ARRAYSZ: init_.preinit_array_size = val; break;
            case elf::DT_INIT_ARRAY: init_.init_array = val; break;
            case elf::DT_INIT_ARRAYSZ: init_.init_array_size = val; break;
            case elf::DT_SCE_STRTAB: info.strtab = val; break;
            case elf::DT_SCE_STRSZ: info.strsz = val; break;
            case elf::DT_SCE_SYMTAB: info.symtab = val; break;
            case elf::DT_SCE_SYMTABSZ: info.symtabsz = val; break;
            case elf::DT_SCE_SYMENT: info.syment = val; break;
            case elf::DT_SCE_JMPREL: info.jmprel = val; break;
            case elf::DT_SCE_PLTRELSZ: info.pltrelsz = val; break;
            case elf::DT_SCE_RELA: info.rela = val; break;
            case elf::DT_SCE_RELASZ: info.relasz = val; break;
            case elf::DT_SCE_RELAENT: info.relaent = val; break;
            default: break;
        }
    }

    if (!info.strtab || !info.strsz) {
        throw ElfError("PS4 dynamic section lacks DT_SCE_STRTAB/DT_SCE_STRSZ");
    }
    if (*info.strtab > dynlib->filesz || *info.strsz > dynlib->filesz - *info.strtab) {
        throw ElfError("DT_SCE_STRTAB lies outside PT_SCE_DYNLIBDATA");
    }
    const std::uint64_t str_begin = dynlib->offset + *info.strtab;
    const std::uint64_t str_end = str_begin + *info.strsz;
    auto str_at = [&](std::uint64_t name_offset, const char* what) {
        if (name_offset >= *info.strsz) {
            throw ElfError(std::string(what) + " name offset " + hex(name_offset) +
                           " outside string table");
        }
        return r.cstring(str_begin + name_offset, str_end, what);
    };

    for (std::uint64_t v : info.needed) needed_files_.push_back(str_at(v, "DT_NEEDED"));
    for (std::uint64_t v : info.needed_modules) {
        ModuleInfo m;
        m.name = str_at(v & 0xFFFFFFFFu, "DT_SCE_NEEDED_MODULE");
        m.version_minor = static_cast<std::uint8_t>((v >> 32) & 0xFF);
        m.version_major = static_cast<std::uint8_t>((v >> 40) & 0xFF);
        m.id = static_cast<std::uint16_t>(v >> 48);
        modules_.push_back(std::move(m));
    }
    auto library_info = [&](std::uint64_t v, const char* what) {
        LibraryInfo l;
        l.name = str_at(v & 0xFFFFFFFFu, what);
        l.version = static_cast<std::uint16_t>((v >> 32) & 0xFFFF);
        l.id = static_cast<std::uint16_t>(v >> 48);
        return l;
    };
    for (std::uint64_t v : info.import_libs) libraries_.push_back(library_info(v, "DT_SCE_IMPORT_LIB"));
    for (std::uint64_t v : info.export_libs) export_libraries_.push_back(library_info(v, "DT_SCE_EXPORT_LIB"));
    if (info.module_info) {
        ModuleInfo m;
        m.name = str_at(*info.module_info & 0xFFFFFFFFu, "DT_SCE_MODULE_INFO");
        m.version_minor = static_cast<std::uint8_t>((*info.module_info >> 32) & 0xFF);
        m.version_major = static_cast<std::uint8_t>((*info.module_info >> 40) & 0xFF);
        m.id = static_cast<std::uint16_t>(*info.module_info >> 48);
        module_info_ = std::move(m);
    }
    if (info.soname) soname_ = str_at(*info.soname, "DT_SONAME");

    if (!info.symtab || !info.symtabsz) return;  // nothing imported
    if (info.syment && *info.syment != elf::SYM_SIZE) {
        throw ElfError("unexpected DT_SCE_SYMENT " + std::to_string(*info.syment));
    }
    if (*info.symtab > dynlib->filesz || *info.symtabsz > dynlib->filesz - *info.symtab) {
        throw ElfError("DT_SCE_SYMTAB lies outside PT_SCE_DYNLIBDATA");
    }
    const std::uint64_t sym_begin = dynlib->offset + *info.symtab;
    const std::uint64_t sym_count = *info.symtabsz / elf::SYM_SIZE;

    auto library_name = [&](std::uint16_t id) -> std::string {
        for (const auto& l : libraries_) if (l.id == id) return l.name;
        return {};
    };
    auto module_name = [&](std::uint16_t id) -> std::string {
        for (const auto& m : modules_) if (m.id == id) return m.name;
        return {};
    };

    // "<11-char NID>#<library id>#<module id>"
    struct NidName {
        std::string nid;
        std::uint16_t lib = 0, mod = 0;
    };
    auto split_nid_name = [&](const std::string& name) -> std::optional<NidName> {
        const auto h1 = name.find('#');
        const auto h2 = h1 == std::string::npos ? h1 : name.find('#', h1 + 1);
        if (h1 == std::string::npos || h2 == std::string::npos) return std::nullopt;
        const auto lib_id = decode_sce_base64(std::string_view(name).substr(h1 + 1, h2 - h1 - 1));
        const auto mod_id = decode_sce_base64(std::string_view(name).substr(h2 + 1));
        if (!lib_id || !mod_id || *lib_id > 0xFFFF || *mod_id > 0xFFFF) return std::nullopt;
        return NidName{name.substr(0, h1), static_cast<std::uint16_t>(*lib_id),
                       static_cast<std::uint16_t>(*mod_id)};
    };

    // Exports: defined global/weak symbols with NID names.
    for (std::uint64_t i = 1; i < sym_count; ++i) {
        const std::uint64_t sym = sym_begin + i * elf::SYM_SIZE;
        const auto st_info = r.read<std::uint8_t>(sym + 4, "st_info");
        const auto st_shndx = r.read<std::uint16_t>(sym + 6, "st_shndx");
        const auto binding = static_cast<std::uint8_t>(st_info >> 4);
        if (st_shndx == elf::SHN_UNDEF || binding == elf::STB_LOCAL) continue;
        const auto parsed = split_nid_name(str_at(r.read<std::uint32_t>(sym + 0, "st_name"), "symbol"));
        if (!parsed) continue;  // a plain-named helper, not part of the NID interface
        ExportedSymbol e;
        e.nid = parsed->nid;
        e.library_id = parsed->lib;
        for (const auto& l : export_libraries_) {
            if (l.id == e.library_id) e.library = l.name;
        }
        e.value = r.read<std::uint64_t>(sym + 8, "st_value");
        e.size = r.read<std::uint64_t>(sym + 16, "st_size");
        e.type = static_cast<std::uint8_t>(st_info & 0x0F);
        e.binding = binding;
        exports_.push_back(std::move(e));
    }

    auto scan_relocs = [&](std::optional<std::uint64_t> table, std::optional<std::uint64_t> size,
                           const char* what) {
        if (!table || !size || *size == 0) return;
        if (info.relaent && *info.relaent != elf::RELA_SIZE) {
            throw ElfError("unexpected DT_SCE_RELAENT " + std::to_string(*info.relaent));
        }
        if (*table > dynlib->filesz || *size > dynlib->filesz - *table) {
            throw ElfError(std::string(what) + " lies outside PT_SCE_DYNLIBDATA");
        }
        const std::uint64_t base = dynlib->offset + *table;
        for (std::uint64_t i = 0; i < *size / elf::RELA_SIZE; ++i) {
            const std::uint64_t at = base + i * elf::RELA_SIZE;
            const auto r_offset = r.read<std::uint64_t>(at, "r_offset");
            const auto r_info = r.read<std::uint64_t>(at + 8, "r_info");
            const auto r_addend = r.read<std::int64_t>(at + 16, "r_addend");
            const auto type = static_cast<std::uint32_t>(r_info & 0xFFFFFFFFu);
            const auto sym_index = r_info >> 32;

            Relocation rel;
            rel.offset = r_offset;
            rel.type = type;
            rel.addend = r_addend;
            if (sym_index == 0) {  // e.g. R_X86_64_RELATIVE
                relocations_.push_back(rel);
                continue;
            }
            if (sym_index >= sym_count) {
                throw ElfError(std::string(what) + " references symbol index " +
                               std::to_string(sym_index) + " beyond symbol table");
            }
            const std::uint64_t sym = sym_begin + sym_index * elf::SYM_SIZE;
            const auto st_name = r.read<std::uint32_t>(sym + 0, "st_name");
            const auto st_info = r.read<std::uint8_t>(sym + 4, "st_info");
            const auto st_shndx = r.read<std::uint16_t>(sym + 6, "st_shndx");
            rel.symbol_index = static_cast<std::uint32_t>(sym_index);
            rel.symbol_type = static_cast<std::uint8_t>(st_info & 0x0F);
            // Defined here, or local to this module (PS4 strips section headers, so a local
            // section symbol can carry SHN_UNDEF): not an import.
            if (st_shndx != elf::SHN_UNDEF || (st_info >> 4) == elf::STB_LOCAL) {
                rel.symbol_defined = true;
                rel.symbol_value = r.read<std::uint64_t>(sym + 8, "st_value");
                relocations_.push_back(rel);
                continue;
            }

            const std::string name = str_at(st_name, "symbol");
            const auto parsed = split_nid_name(name);
            if (!parsed && (st_info >> 4) == elf::STB_WEAK) {
                // e.g. a weak "module_stop" reference in bundled modules: unresolvable, binds to 0.
                ImportedSymbol s;
                s.nid = name;
                s.plain_name = true;
                s.weak = true;
                s.reloc_type = type;
                s.reloc_offset = r_offset;
                s.addend = r_addend;
                s.symbol_type = static_cast<std::uint8_t>(st_info & 0x0F);
                rel.import_index = static_cast<std::int32_t>(imports_.size());
                imports_.push_back(std::move(s));
                relocations_.push_back(rel);
                continue;
            }
            if (!parsed) throw ElfError("imported symbol '" + name + "' is not in NID#lib#mod form");

            ImportedSymbol s;
            s.nid = parsed->nid;
            s.library_id = parsed->lib;
            s.module_id = parsed->mod;
            s.weak = (st_info >> 4) == elf::STB_WEAK;
            s.library = library_name(s.library_id);
            s.module = module_name(s.module_id);
            s.reloc_type = type;
            s.reloc_offset = r_offset;
            s.addend = r_addend;
            s.symbol_type = static_cast<std::uint8_t>(st_info & 0x0F);
            rel.import_index = static_cast<std::int32_t>(imports_.size());
            imports_.push_back(std::move(s));
            relocations_.push_back(rel);
        }
    };

    scan_relocs(info.jmprel, info.pltrelsz, "DT_SCE_JMPREL");
    scan_relocs(info.rela, info.relasz, "DT_SCE_RELA");
}

std::string_view elf_type_name(std::uint16_t type) {
    switch (type) {
        case elf::ET_EXEC: return "ET_EXEC";
        case elf::ET_DYN: return "ET_DYN";
        case elf::ET_SCE_EXEC: return "ET_SCE_EXEC";
        case elf::ET_SCE_REPLAY_EXEC: return "ET_SCE_REPLAY_EXEC";
        case elf::ET_SCE_RELEXEC: return "ET_SCE_RELEXEC";
        case elf::ET_SCE_STUBLIB: return "ET_SCE_STUBLIB";
        case elf::ET_SCE_DYNEXEC: return "ET_SCE_DYNEXEC";
        case elf::ET_SCE_DYNAMIC: return "ET_SCE_DYNAMIC";
        default: return "ET_UNKNOWN";
    }
}

std::string_view program_header_type_name(std::uint32_t type) {
    switch (type) {
        case elf::PT_NULL: return "PT_NULL";
        case elf::PT_LOAD: return "PT_LOAD";
        case elf::PT_DYNAMIC: return "PT_DYNAMIC";
        case elf::PT_INTERP: return "PT_INTERP";
        case elf::PT_TLS: return "PT_TLS";
        case elf::PT_SCE_RELA: return "PT_SCE_RELA";
        case elf::PT_SCE_DYNLIBDATA: return "PT_SCE_DYNLIBDATA";
        case elf::PT_SCE_PROCPARAM: return "PT_SCE_PROCPARAM";
        case elf::PT_SCE_MODULE_PARAM: return "PT_SCE_MODULE_PARAM";
        case elf::PT_SCE_RELRO: return "PT_SCE_RELRO";
        case elf::PT_GNU_EH_FRAME: return "PT_GNU_EH_FRAME";
        case elf::PT_SCE_COMMENT: return "PT_SCE_COMMENT";
        case elf::PT_SCE_LIBVERSION: return "PT_SCE_LIBVERSION";
        default: return "PT_UNKNOWN";
    }
}

std::string_view reloc_type_name(std::uint32_t type) {
    switch (type) {
        case elf::R_X86_64_NONE: return "R_X86_64_NONE";
        case elf::R_X86_64_64: return "R_X86_64_64";
        case elf::R_X86_64_GLOB_DAT: return "R_X86_64_GLOB_DAT";
        case elf::R_X86_64_JUMP_SLOT: return "R_X86_64_JUMP_SLOT";
        case elf::R_X86_64_RELATIVE: return "R_X86_64_RELATIVE";
        case elf::R_X86_64_DTPMOD64: return "R_X86_64_DTPMOD64";
        case elf::R_X86_64_DTPOFF64: return "R_X86_64_DTPOFF64";
        case elf::R_X86_64_TPOFF64: return "R_X86_64_TPOFF64";
        default: return "R_X86_64_UNKNOWN";
    }
}

}  // namespace ps4rl
