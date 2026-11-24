#include "pe_emitter.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <stdexcept>
#include <string>

#include "unimplemented.hpp"

namespace ps4rl {
namespace {

constexpr std::uint64_t kImageBaseGranularity = 0x10000;  // PE ImageBase must be 64 KiB aligned

std::uint64_t align_up(std::uint64_t v, std::uint64_t a) { return (v + a - 1) / a * a; }
std::uint64_t align_down(std::uint64_t v, std::uint64_t a) { return v / a * a; }

std::uint32_t to_u32(std::uint64_t v, const char* what) {
    if (v > 0xFFFFFFFFull) throw std::runtime_error(std::string("PE field overflow: ") + what);
    return static_cast<std::uint32_t>(v);
}

class Writer {
public:
    explicit Writer(std::vector<std::uint8_t>& out) : out_(out) {}
    void u8(std::size_t at, std::uint8_t v) { grow(at + 1); out_[at] = v; }
    void u16(std::size_t at, std::uint16_t v) { put(at, v, 2); }
    void u32(std::size_t at, std::uint32_t v) { put(at, v, 4); }
    void u64(std::size_t at, std::uint64_t v) { put(at, v, 8); }
    void bytes(std::size_t at, std::string_view s, std::size_t max) {
        grow(at + max);
        for (std::size_t i = 0; i < s.size() && i < max; ++i) out_[at + i] = static_cast<std::uint8_t>(s[i]);
    }

private:
    void grow(std::size_t n) { if (out_.size() < n) out_.resize(n, 0); }
    void put(std::size_t at, std::uint64_t v, std::size_t n) {
        grow(at + n);
        for (std::size_t i = 0; i < n; ++i) out_[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
    }
    std::vector<std::uint8_t>& out_;
};

std::string section_name_for(const ProgramHeader& ph) {
    if (ph.type == elf::PT_SCE_RELRO) return ".relro";
    if (ph.is_executable()) return ".text";
    if (ph.is_writable()) return ".data";
    return ".rdata";
}

std::uint32_t section_characteristics_for(const ProgramHeader& ph) {
    std::uint32_t c = pe::IMAGE_SCN_MEM_READ;
    if (ph.is_executable()) c |= pe::IMAGE_SCN_CNT_CODE | pe::IMAGE_SCN_MEM_EXECUTE;
    else c |= pe::IMAGE_SCN_CNT_INITIALIZED_DATA;
    // RELRO is written by the dynamic linker (us) before being sealed read-only.
    if (ph.is_writable() || ph.type == elf::PT_SCE_RELRO) c |= pe::IMAGE_SCN_MEM_WRITE;
    return c;
}

}  // namespace

std::optional<std::string_view> native_dll_for_module(std::string_view ps4_module) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 5> kTable{{
        {"libkernel", "libkernel.dll"},
        {"libSceVideoOut", "libSceVideoOut.dll"},
        {"libSceGnmDriver", "libSceGnmDriver.dll"},
        {"libSceAudioOut", "libSceAudioOut.dll"},
        {"libScePad", "libScePad.dll"},
    }};
    for (const auto& [module, dll] : kTable) {
        if (module == ps4_module) return dll;
    }
    return std::nullopt;
}

PeLayout PeEmitter::plan(const ElfImage& image) const {
    const auto& o = options_;
    if (o.section_alignment == 0 || o.file_alignment == 0 || o.header_reserve == 0 ||
        o.header_reserve % kImageBaseGranularity != 0) {
        throw std::runtime_error("invalid PeEmitOptions alignment/header_reserve");
    }
    const bool relocatable = image.is_relocatable();
    auto guest_addr = [&](std::uint64_t vaddr) { return relocatable ? o.guest_base + vaddr : vaddr; };

    std::vector<const ProgramHeader*> segs;
    for (const auto& ph : image.program_headers()) {
        if (ph.is_mapped() && ph.memsz > 0) segs.push_back(&ph);
    }
    if (segs.empty()) throw std::runtime_error("ELF has no loadable segments");
    std::sort(segs.begin(), segs.end(),
              [](const ProgramHeader* a, const ProgramHeader* b) { return a->vaddr < b->vaddr; });

    PeLayout layout;
    const std::uint64_t lowest = align_down(guest_addr(segs.front()->vaddr), kImageBaseGranularity);
    if (lowest < o.header_reserve) {
        throw std::runtime_error("guest image starts below the PE header reserve");
    }
    layout.image_base = lowest - o.header_reserve;

    // 1. One section per mapped segment, at exactly its guest address.
    std::vector<PeSection> segment_sections;
    std::uint64_t prev_end = 0;
    for (const ProgramHeader* ph : segs) {
        const std::uint64_t start = guest_addr(ph->vaddr);
        const std::uint64_t aligned = align_down(start, o.section_alignment);
        const std::uint64_t lead = start - aligned;  // bytes of the page before the segment
        if (ph->offset < lead) throw std::runtime_error("segment file offset not page-congruent");
        if (aligned < prev_end) {
            relinker_unimplemented("PeEmitter::plan (segments sharing a page need merging)");
        }
        PeSection s;
        s.name = section_name_for(*ph);
        s.rva = to_u32(aligned - layout.image_base, "section rva");
        s.virtual_size = to_u32(align_up(ph->memsz + lead, o.section_alignment), "virtual size");
        s.characteristics = section_characteristics_for(*ph);
        s.source_offset = ph->offset - lead;
        s.source_size = ph->filesz + lead;
        s.raw_size = to_u32(align_up(s.source_size, o.file_alignment), "raw size");
        prev_end = aligned + s.virtual_size;
        segment_sections.push_back(s);
    }

    // 2. Windows requires sections to be virtually contiguous: fill holes with reserved,
    //    uninitialized, read-only sections (the header page counts as the first "section").
    std::uint64_t cursor = o.section_alignment;
    for (const auto& s : segment_sections) {
        if (s.rva > cursor) {
            PeSection gap;
            gap.name = ".gap";
            gap.rva = to_u32(cursor, "gap rva");
            gap.virtual_size = to_u32(s.rva - cursor, "gap size");
            gap.characteristics = pe::IMAGE_SCN_CNT_UNINITIALIZED_DATA | pe::IMAGE_SCN_MEM_READ;
            layout.sections.push_back(gap);
        }
        layout.sections.push_back(s);
        cursor = std::uint64_t{s.rva} + s.virtual_size;
    }
    layout.size_of_image = to_u32(align_up(cursor, o.section_alignment), "size of image");

    // 3. Headers and file offsets.
    const std::size_t header_bytes = pe::DOS_HEADER_SIZE + 4 + pe::FILE_HEADER_SIZE +
                                     pe::OPTIONAL_HEADER64_SIZE +
                                     pe::SECTION_HEADER_SIZE * layout.sections.size();
    layout.size_of_headers = to_u32(align_up(header_bytes, o.file_alignment), "headers");
    if (layout.size_of_headers > o.section_alignment) {
        relinker_unimplemented("PeEmitter::plan (section table larger than one page)");
    }
    std::uint64_t file_cursor = layout.size_of_headers;
    for (auto& s : layout.sections) {
        if (s.raw_size == 0) continue;
        s.raw_offset = to_u32(file_cursor, "raw offset");
        file_cursor += s.raw_size;
    }

    // 4. Entry point must land in executable code.
    const std::uint64_t entry = guest_addr(image.header().entry);
    if (entry < layout.image_base) throw std::runtime_error("entry point below image base");
    layout.entry_rva = to_u32(entry - layout.image_base, "entry rva");
    const bool entry_ok = std::any_of(layout.sections.begin(), layout.sections.end(), [&](const PeSection& s) {
        return (s.characteristics & pe::IMAGE_SCN_MEM_EXECUTE) && layout.entry_rva >= s.rva &&
               layout.entry_rva < s.rva + s.virtual_size;
    });
    if (!entry_ok) throw std::runtime_error("entry point is not inside an executable segment");

    // 5. Group imports by the native DLL that replaces each PS4 module.
    std::map<std::string, std::set<std::string>> by_dll;
    std::set<std::string> unsupported;
    for (const auto& imp : image.imports()) {
        const std::string& module = imp.module.empty() ? imp.library : imp.module;
        if (auto dll = native_dll_for_module(module)) {
            by_dll[std::string(*dll)].insert(imp.nid);
        } else {
            unsupported.insert(module.empty() ? "<unknown module id " + std::to_string(imp.module_id) + ">"
                                              : module);
        }
    }
    for (auto& [dll, nids] : by_dll) layout.imports.push_back({dll, {nids.begin(), nids.end()}});
    layout.unsupported_libraries.assign(unsupported.begin(), unsupported.end());
    return layout;
}

std::vector<std::uint8_t> PeEmitter::build_headers(const PeLayout& layout) const {
    std::vector<std::uint8_t> out;
    Writer w(out);

    // DOS header: only e_magic and e_lfanew matter to the Windows loader.
    w.u16(0x00, 0x5A4D);  // "MZ"
    const std::size_t nt = pe::DOS_HEADER_SIZE;
    w.u32(0x3C, static_cast<std::uint32_t>(nt));

    w.bytes(nt, std::string_view("PE\0\0", 4), 4);

    std::uint32_t size_code = 0, size_init = 0, size_uninit = 0, base_of_code = 0;
    for (const auto& s : layout.sections) {
        if (s.characteristics & pe::IMAGE_SCN_CNT_CODE) {
            size_code += s.raw_size;
            if (base_of_code == 0) base_of_code = s.rva;
        } else if (s.characteristics & pe::IMAGE_SCN_CNT_INITIALIZED_DATA) {
            size_init += s.raw_size;
        } else if (s.characteristics & pe::IMAGE_SCN_CNT_UNINITIALIZED_DATA) {
            size_uninit += s.virtual_size;
        }
    }

    // IMAGE_FILE_HEADER
    const std::size_t fh = nt + 4;
    w.u16(fh + 0, pe::IMAGE_FILE_MACHINE_AMD64);
    w.u16(fh + 2, static_cast<std::uint16_t>(layout.sections.size()));
    w.u32(fh + 4, 0);  // TimeDateStamp: 0 for reproducible output
    w.u32(fh + 8, 0);
    w.u32(fh + 12, 0);
    w.u16(fh + 16, static_cast<std::uint16_t>(pe::OPTIONAL_HEADER64_SIZE));
    w.u16(fh + 18, pe::IMAGE_FILE_EXECUTABLE_IMAGE | pe::IMAGE_FILE_LARGE_ADDRESS_AWARE |
                       pe::IMAGE_FILE_RELOCS_STRIPPED);

    // IMAGE_OPTIONAL_HEADER64
    const std::size_t oh = fh + pe::FILE_HEADER_SIZE;
    w.u16(oh + 0, pe::IMAGE_NT_OPTIONAL_HDR64_MAGIC);
    w.u8(oh + 2, 14);  // linker version (informational)
    w.u8(oh + 3, 0);
    w.u32(oh + 4, size_code);
    w.u32(oh + 8, size_init);
    w.u32(oh + 12, size_uninit);
    w.u32(oh + 16, layout.entry_rva);
    w.u32(oh + 20, base_of_code);
    w.u64(oh + 24, layout.image_base);
    w.u32(oh + 32, options_.section_alignment);
    w.u32(oh + 36, options_.file_alignment);
    w.u16(oh + 40, 6);  // OS version 6.0
    w.u16(oh + 42, 0);
    w.u16(oh + 44, 0);  // image version
    w.u16(oh + 46, 0);
    w.u16(oh + 48, 6);  // subsystem version 6.0
    w.u16(oh + 50, 0);
    w.u32(oh + 52, 0);  // Win32VersionValue
    w.u32(oh + 56, layout.size_of_image);
    w.u32(oh + 60, layout.size_of_headers);
    w.u32(oh + 64, 0);  // CheckSum
    w.u16(oh + 68, options_.subsystem);
    // ASLR deliberately OFF: no DYNAMIC_BASE, no HIGH_ENTROPY_VA.
    w.u16(oh + 70, pe::IMAGE_DLLCHARACTERISTICS_NX_COMPAT |
                       pe::IMAGE_DLLCHARACTERISTICS_TERMINAL_SERVER_AWARE);
    w.u64(oh + 72, 0x100000);  // stack reserve
    w.u64(oh + 80, 0x1000);    // stack commit
    w.u64(oh + 88, 0x100000);  // heap reserve
    w.u64(oh + 96, 0x1000);    // heap commit
    w.u32(oh + 104, 0);        // LoaderFlags
    w.u32(oh + 108, 16);       // NumberOfRvaAndSizes; directories (oh+112..) stay zero for now

    // Section table
    std::size_t sh = oh + pe::OPTIONAL_HEADER64_SIZE;
    for (const auto& s : layout.sections) {
        w.bytes(sh + 0, s.name, 8);
        w.u32(sh + 8, s.virtual_size);
        w.u32(sh + 12, s.rva);
        w.u32(sh + 16, s.raw_size);
        w.u32(sh + 20, s.raw_offset);
        w.u32(sh + 24, 0);
        w.u32(sh + 28, 0);
        w.u16(sh + 32, 0);
        w.u16(sh + 34, 0);
        w.u32(sh + 36, s.characteristics);
        sh += pe::SECTION_HEADER_SIZE;
    }

    out.resize(layout.size_of_headers, 0);
    return out;
}

void PeEmitter::emit(const ElfImage& image, const std::filesystem::path& output) const {
    const PeLayout layout = plan(image);
    relinker_unimplemented("PeEmitter::emit (section data + .idata/IAT for " +
                           std::to_string(layout.imports.size()) + " DLLs -> " +
                           output.filename().string() + ")");
}

}  // namespace ps4rl
