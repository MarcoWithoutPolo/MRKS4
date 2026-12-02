#include "pe_emitter.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>

#include "ps4/runtime_abi.hpp"
#include "unimplemented.hpp"
#include "x86_code.hpp"

namespace ps4rl {
namespace {

constexpr std::uint64_t kImageBaseGranularity = 0x10000;  // PE ImageBase must be 64 KiB aligned
constexpr std::size_t kDataDirImport = 1;
constexpr std::size_t kDataDirIat = 12;
constexpr const char* kRuntimeDll = "libkernel.dll";

std::uint64_t align_up(std::uint64_t v, std::uint64_t a) { return (v + a - 1) / a * a; }
std::uint64_t align_down(std::uint64_t v, std::uint64_t a) { return v / a * a; }

std::uint32_t to_u32(std::uint64_t v, const char* what) {
    if (v > 0xFFFFFFFFull) throw std::runtime_error(std::string("PE field overflow: ") + what);
    return static_cast<std::uint32_t>(v);
}

std::string hex(std::uint64_t v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
    return buf;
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

/// Raw (file) size of a section's memory image: trailing zeros need no file bytes.
std::size_t used_size(const std::vector<std::uint8_t>& data) {
    std::size_t n = data.size();
    while (n > 0 && data[n - 1] == 0) --n;
    return n;
}

}  // namespace

std::optional<std::string_view> native_dll_for_module(std::string_view ps4_module) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 39> kTable{{
        {"libkernel", "libkernel.dll"},
        {"libSceVideoOut", "libSceVideoOut.dll"},
        {"libSceGnmDriver", "libSceGnmDriver.dll"},
        {"libSceAudioOut", "libSceAudioOut.dll"},
        {"libScePad", "libScePad.dll"},
        {"libc", "libc.dll"},
        {"libSceSysmodule", "libSceSysmodule.dll"},
        {"libSceAppContentUtil", "libSceAppContentUtil.dll"},
        {"libSceAppContent", "libSceAppContentUtil.dll"},  // library name used as module name
        {"libSceLibcInternal", "libSceLibcInternal.dll"},
        {"libScePlayGo", "libScePlayGo.dll"},
        {"libSceSystemService", "libSceSystemService.dll"},
        {"libSceNpManager", "libSceNpManager.dll"},
        {"libSceUserService", "libSceUserService.dll"},
        {"libSceCommonDialog", "libSceCommonDialog.dll"},
        {"libSceNetCtl", "libSceNetCtl.dll"},
        {"libSceDiscMap", "libSceDiscMap.dll"},
        {"libSceSaveData", "libSceSaveData.dll"},
        {"libSceNpTrophy", "libSceNpTrophy.dll"},
        {"libSceNet", "libSceNet.dll"},
        {"libSceAjm", "libSceAjm.dll"},
        {"libSceSsl", "libSceSsl.dll"},
        {"libSceHttp", "libSceHttp.dll"},
        {"libSceVideodec", "libSceVideodec.dll"},
        {"libSceFiber", "libSceFiber.dll"},
        {"libSceShareUtility", "libSceShareUtility.dll"},
        {"libSceNpTus", "libSceNpTus.dll"},
        {"libSceNpScore", "libSceNpScore.dll"},
        {"libSceNpMatching2", "libSceNpMatching2.dll"},
        {"libSceNpWebApi", "libSceNpWebApi.dll"},
        {"libSceNpAuth", "libSceNpAuth.dll"},
        {"libSceNpCommerce", "libSceNpCommerce.dll"},
        {"libSceNpUtility", "libSceNpUtility.dll"},
        {"libSceAudio3d", "libSceAudio3d.dll"},
        {"libSceMsgDialog", "libSceMsgDialog.dll"},
        {"libSceRtc", "libSceRtc.dll"},
        {"libSceAvPlayer", "libSceAvPlayer.dll"},
        {"libSceImeDialog", "libSceImeDialog.dll"},
        {"libSceSaveDataDialog", "libSceSaveDataDialog.dll"},
    }};
    for (const auto& [module, dll] : kTable) {
        if (module == ps4_module) return dll;
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// Module placement
// ---------------------------------------------------------------------------
namespace {

constexpr std::uint64_t kModuleAlignment = 0x10000;  // bundled modules start on 64 KiB

struct Placed {
    const ElfImage* image = nullptr;
    std::uint64_t bias = 0;  ///< runtime address = ELF vaddr + bias
    std::string name;
};

std::uint64_t mapped_end(const ElfImage& image, std::uint64_t bias) {
    std::uint64_t end = 0;
    for (const auto& ph : image.program_headers()) {
        if (ph.is_mapped() && ph.memsz > 0) end = std::max(end, bias + ph.vaddr + ph.memsz);
    }
    return end;
}

/// images[0] is the executable; the rest are bundled modules placed after it in order.
std::vector<Placed> place_modules(std::span<const ElfImage* const> images, const PeEmitOptions& o) {
    if (images.empty() || images[0] == nullptr) throw std::invalid_argument("no executable to link");
    std::vector<Placed> out;
    std::set<std::string> names;
    for (std::size_t i = 0; i < images.size(); ++i) {
        const ElfImage& image = *images[i];
        Placed p;
        p.image = &image;
        p.name = module_name(image, i);
        if (i == 0) {
            p.bias = image.is_relocatable() ? o.guest_base : 0;
        } else {
            if (!image.is_relocatable()) {
                throw std::runtime_error("bundled module " + p.name + " is not position independent");
            }
            if (!names.insert(p.name).second) throw std::runtime_error("module " + p.name + " given twice");
            p.bias = align_up(mapped_end(*out.back().image, out.back().bias), kModuleAlignment);
        }
        out.push_back(std::move(p));
    }
    return out;
}

}  // namespace

std::string_view missing_import_kind_name(MissingImport::Kind kind) {
    switch (kind) {
        case MissingImport::Kind::Stub: return "stub";
        case MissingImport::Kind::NoExport: return "no-export";
        case MissingImport::Kind::NoLibrary: return "no-library";
        case MissingImport::Kind::NotInModule: return "not-in-module";
        case MissingImport::Kind::PlainName: return "plain-name";
    }
    return "?";
}

std::string module_name(const ElfImage& image, std::size_t index) {
    if (image.module_info() && !image.module_info()->name.empty()) return image.module_info()->name;
    if (!image.soname().empty()) {
        std::string n = image.soname();
        for (const char* ext : {".sprx", ".prx"}) {
            const std::string e = ext;
            if (n.size() > e.size() && n.compare(n.size() - e.size(), e.size(), e) == 0) n.resize(n.size() - e.size());
        }
        return n;
    }
    return index == 0 ? "main" : "module" + std::to_string(index);
}

// ---------------------------------------------------------------------------
// Guest section layout
// ---------------------------------------------------------------------------
PeLayout PeEmitter::plan(const ElfImage& image) const {
    const ElfImage* one[] = {&image};
    return plan(std::span<const ElfImage* const>(one));
}

PeLayout PeEmitter::plan(std::span<const ElfImage* const> images) const {
    const auto& o = options_;
    if (o.section_alignment == 0 || o.file_alignment == 0 || o.header_reserve == 0 ||
        o.header_reserve % kImageBaseGranularity != 0) {
        throw std::runtime_error("invalid PeEmitOptions alignment/header_reserve");
    }
    const auto placed = place_modules(images, o);

    struct Seg {
        std::size_t module, index;
        std::uint64_t start;  // absolute
    };
    std::vector<Seg> segs;
    for (std::size_t m = 0; m < placed.size(); ++m) {
        const auto& phdrs = placed[m].image->program_headers();
        for (std::size_t i = 0; i < phdrs.size(); ++i) {
            if (phdrs[i].is_mapped() && phdrs[i].memsz > 0) segs.push_back({m, i, placed[m].bias + phdrs[i].vaddr});
        }
    }
    if (segs.empty()) throw std::runtime_error("ELF has no loadable segments");
    std::stable_sort(segs.begin(), segs.end(), [](const Seg& a, const Seg& b) { return a.start < b.start; });

    PeLayout layout;
    const std::uint64_t lowest = align_down(segs.front().start, kImageBaseGranularity);
    if (lowest < o.header_reserve) {
        throw std::runtime_error("guest image starts below the PE header reserve");
    }
    layout.image_base = lowest - o.header_reserve;

    // 1. One section per group of segments that share pages, at exactly its guest address.
    std::vector<PeSection> segment_sections;
    std::uint64_t group_end = 0;  // absolute, page aligned
    for (const Seg& sg : segs) {
        const ProgramHeader& ph = placed[sg.module].image->program_headers()[sg.index];
        const std::uint64_t start = sg.start;
        const std::uint64_t aligned = align_down(start, o.section_alignment);
        const std::uint64_t end = align_up(start + ph.memsz, o.section_alignment);
        if (!segment_sections.empty() && aligned < group_end) {
            PeSection& s = segment_sections.back();
            if (s.module != sg.module) {
                throw std::runtime_error("modules " + placed[s.module].name + " and " + placed[sg.module].name +
                                         " overlap");
            }
            // Shares a page with the previous section: merge (permissions are the union).
            group_end = std::max(group_end, end);
            s.virtual_size = to_u32(group_end - (layout.image_base + s.rva), "virtual size");
            s.characteristics |= section_characteristics_for(ph);
            if (s.characteristics & pe::IMAGE_SCN_CNT_CODE) {
                s.characteristics &= ~pe::IMAGE_SCN_CNT_INITIALIZED_DATA;
                s.name = ".text";
            }
            s.segments.push_back(sg.index);
            continue;
        }
        const std::uint64_t lead = start - aligned;  // bytes of the page before the segment
        PeSection s;
        s.name = section_name_for(ph);
        s.module = sg.module;
        s.rva = to_u32(aligned - layout.image_base, "section rva");
        s.virtual_size = to_u32(end - aligned, "virtual size");
        s.characteristics = section_characteristics_for(ph);
        s.source_offset = ph.offset >= lead ? ph.offset - lead : 0;
        s.source_size = ph.filesz + lead;
        s.raw_size = to_u32(align_up(s.source_size, o.file_alignment), "raw size");
        s.segments.push_back(sg.index);
        group_end = end;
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
                                     pe::SECTION_HEADER_SIZE * (layout.sections.size() + 2);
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

    // 4. Guest entry point (the executable's) must land in executable code.
    const std::uint64_t entry = placed[0].bias + images[0]->header().entry;
    if (entry < layout.image_base) throw std::runtime_error("entry point below image base");
    layout.entry_rva = to_u32(entry - layout.image_base, "entry rva");
    const bool entry_ok = std::any_of(layout.sections.begin(), layout.sections.end(), [&](const PeSection& s) {
        return (s.characteristics & pe::IMAGE_SCN_MEM_EXECUTE) && layout.entry_rva >= s.rva &&
               layout.entry_rva < s.rva + s.virtual_size;
    });
    if (!entry_ok) throw std::runtime_error("entry point is not inside an executable segment");

    // 5. Group imports by the native DLL that replaces each PS4 module (imports served by a
    //    bundled module are linked statically and need no DLL).
    std::set<std::string> bundled;
    for (std::size_t m = 1; m < placed.size(); ++m) bundled.insert(placed[m].name);
    std::map<std::string, std::set<std::string>> by_dll;
    std::set<std::string> unsupported;
    for (const auto& p : placed) {
        for (const auto& imp : p.image->imports()) {
            const std::string& module = imp.module.empty() ? imp.library : imp.module;
            if (bundled.count(module) != 0) continue;
            if (auto dll = native_dll_for_module(module)) {
                by_dll[std::string(*dll)].insert(imp.nid);
            } else {
                unsupported.insert(module.empty() ? "<unknown module id " + std::to_string(imp.module_id) + ">"
                                                  : module);
            }
        }
    }
    for (auto& [dll, nids] : by_dll) layout.imports.push_back({dll, {nids.begin(), nids.end()}});
    layout.unsupported_libraries.assign(unsupported.begin(), unsupported.end());
    for (const auto& p : placed) layout.modules.push_back({p.name, p.bias, mapped_end(*p.image, p.bias)});
    return layout;
}

// ---------------------------------------------------------------------------
// Headers
// ---------------------------------------------------------------------------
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
    w.u64(oh + 72, options_.stack_reserve);
    w.u64(oh + 80, options_.stack_commit);
    w.u64(oh + 88, 0x100000);  // heap reserve
    w.u64(oh + 96, 0x1000);    // heap commit
    w.u32(oh + 104, 0);        // LoaderFlags
    w.u32(oh + 108, 16);       // NumberOfRvaAndSizes
    const std::size_t dirs = oh + 112;
    w.u32(dirs + 8 * kDataDirImport, layout.import_directory_rva);
    w.u32(dirs + 8 * kDataDirImport + 4, layout.import_directory_size);
    w.u32(dirs + 8 * kDataDirIat, layout.iat_rva);
    w.u32(dirs + 8 * kDataDirIat + 4, layout.iat_size);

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

// ---------------------------------------------------------------------------
// Full image
// ---------------------------------------------------------------------------
namespace {

/// Import table under construction: DLL -> ordered unique export names.
class ImportTable {
public:
    void want(const std::string& dll, const std::string& symbol) {
        auto& syms = dlls_[dll];
        if (std::find(syms.begin(), syms.end(), symbol) == syms.end()) syms.push_back(symbol);
    }
    const std::map<std::string, std::vector<std::string>>& dlls() const { return dlls_; }

    // Filled by layout(): offset of each IAT slot inside the runtime section.
    std::map<std::pair<std::string, std::string>, std::size_t> slot_offset;

private:
    std::map<std::string, std::vector<std::string>> dlls_;
};

struct ImportBinding {
    enum Kind { Native, Static, UnresolvedFunction, UnresolvedData } kind = Native;
    std::string dll, symbol;   // Native
    std::size_t stub = 0;      // UnresolvedFunction: index into unresolved stubs
    std::size_t provider = 0;  // Static: index of the bundled module that exports it
    std::uint64_t value = 0;   // Static: st_value in the provider (vaddr, or TLS offset)
    std::uint8_t type = 0;     // Static: STT_* of the export
};

/// Exports of one bundled module, by NID (and by library + NID when the library is known).
struct ExportIndex {
    std::map<std::pair<std::string, std::string>, const ExportedSymbol*> by_lib;
    std::map<std::string, const ExportedSymbol*> by_nid;

    explicit ExportIndex(const ElfImage& image) {
        for (const auto& e : image.exports()) {
            by_lib.emplace(std::make_pair(e.library, e.nid), &e);
            by_nid.emplace(e.nid, &e);
        }
    }
    const ExportedSymbol* find(const std::string& library, const std::string& nid) const {
        if (auto it = by_lib.find({library, nid}); it != by_lib.end()) return it->second;
        if (auto it = by_nid.find(nid); it != by_nid.end()) return it->second;
        return nullptr;
    }
};

/// Bundled modules (indices >= 1) in initialization order: a module runs after the bundled
/// modules it lists in DT_NEEDED; ties keep link order; a cycle falls back to link order.
std::vector<std::size_t> init_order(const std::vector<Placed>& placed, std::vector<std::string>& warnings) {
    auto file_names = [](const Placed& p) {
        std::set<std::string> n;
        if (!p.image->soname().empty()) n.insert(p.image->soname());
        n.insert(p.name + ".prx");
        n.insert(p.name + ".sprx");
        return n;
    };
    std::map<std::string, std::size_t> by_file;
    for (std::size_t m = 1; m < placed.size(); ++m) {
        for (const auto& f : file_names(placed[m])) by_file[f] = m;
    }
    std::vector<std::set<std::size_t>> deps(placed.size());
    for (std::size_t m = 1; m < placed.size(); ++m) {
        for (const auto& f : placed[m].image->needed_files()) {
            if (auto it = by_file.find(f); it != by_file.end() && it->second != m) deps[m].insert(it->second);
        }
    }
    std::vector<std::size_t> order;
    std::vector<bool> done(placed.size(), false);
    for (bool progress = true; progress;) {
        progress = false;
        for (std::size_t m = 1; m < placed.size(); ++m) {
            if (done[m]) continue;
            if (std::all_of(deps[m].begin(), deps[m].end(), [&](std::size_t d) { return done[d]; })) {
                order.push_back(m);
                done[m] = true;
                progress = true;
            }
        }
    }
    for (std::size_t m = 1; m < placed.size(); ++m) {
        if (!done[m]) {
            warnings.push_back("module " + placed[m].name + " is in a DT_NEEDED cycle; initialized in link order");
            order.push_back(m);
        }
    }
    return order;
}

}  // namespace

std::vector<std::uint8_t> PeEmitter::build(const ElfImage& image, const NidResolver& resolver,
                                           EmitReport* report_out) const {
    const ElfImage* one[] = {&image};
    return build(std::span<const ElfImage* const>(one), resolver, report_out);
}

std::vector<std::uint8_t> PeEmitter::build(std::span<const ElfImage* const> images, const NidResolver& resolver,
                                           EmitReport* report_out) const {
    namespace rt = ps4::rt;
    const auto& o = options_;
    EmitReport report;
    PeLayout layout = plan(images);
    const auto placed = place_modules(images, o);
    const std::uint64_t base = layout.image_base;
    const ElfImage& main_image = *placed[0].image;

    // ---- 1. Guest memory images -------------------------------------------------------
    std::vector<std::vector<std::uint8_t>> mem(layout.sections.size());
    for (std::size_t i = 0; i < layout.sections.size(); ++i) {
        const PeSection& s = layout.sections[i];
        if (s.segments.empty()) continue;
        const Placed& p = placed[s.module];
        mem[i].assign(s.virtual_size, 0);
        for (std::size_t idx : s.segments) {
            const ProgramHeader& ph = p.image->program_headers()[idx];
            const auto data = p.image->segment_data(ph);
            const std::uint64_t at = ph.vaddr + p.bias - (base + s.rva);
            std::copy(data.begin(), data.end(), mem[i].begin() + static_cast<std::ptrdiff_t>(at));
        }
    }
    auto guest_bytes = [&](std::uint64_t addr, std::size_t n) -> std::uint8_t* {
        for (std::size_t i = 0; i < layout.sections.size(); ++i) {
            const PeSection& s = layout.sections[i];
            const std::uint64_t start = base + s.rva;
            if (!s.segments.empty() && addr >= start && addr - start + n <= s.virtual_size) {
                return mem[i].data() + (addr - start);
            }
        }
        throw std::runtime_error("address " + hex(addr) + " is outside the mapped guest image");
    };
    auto put64 = [&](std::uint64_t addr, std::uint64_t v) {
        std::uint8_t* p = guest_bytes(addr, 8);
        for (int b = 0; b < 8; ++b) p[b] = static_cast<std::uint8_t>(v >> (8 * b));
    };

    // ---- 2. Resolve imports: bundled modules first, then native DLLs ---------------------
    std::map<std::string, std::size_t> provider_of;
    std::vector<ExportIndex> exports;
    for (std::size_t m = 0; m < placed.size(); ++m) {
        exports.emplace_back(*placed[m].image);
        if (m > 0) provider_of[placed[m].name] = m;
    }
    ImportTable imports;
    for (const char* sym : {rt::kStartSymbol, rt::kTrapSyscallSymbol, rt::kTrapFsLoadSymbol,
                            rt::kUnresolvedImportSymbol}) {
        imports.want(kRuntimeDll, sym);
    }
    std::vector<std::vector<ImportBinding>> bindings(placed.size());
    std::vector<std::string> unresolved_msgs;  // one stub per message
    std::map<std::string, std::size_t> unresolved_index;
    std::set<std::string> stubbed, unresolved_report;
    std::set<std::tuple<std::size_t, std::string, std::string>> missing_seen;
    auto note_missing = [&](std::size_t importer, const ImportedSymbol& imp, const std::string& module,
                            MissingImport::Kind kind, const std::string& name = {}) {
        if (!missing_seen.emplace(importer, module, imp.nid).second) return;
        report.missing.push_back(MissingImport{kind, placed[importer].name, module, imp.library, imp.nid,
                                               name, imp.is_function(), imp.weak});
    };
    auto unresolved = [&](ImportBinding& b, const ImportedSymbol& imp, const std::string& msg,
                          const std::string& why) {
        unresolved_report.insert(msg + " - " + why);
        if (imp.weak) {  // ELF: an unresolved weak reference is 0
            b.kind = ImportBinding::UnresolvedData;
        } else if (imp.is_function()) {
            b.kind = ImportBinding::UnresolvedFunction;
            auto [it, inserted] = unresolved_index.emplace(msg, unresolved_msgs.size());
            if (inserted) unresolved_msgs.push_back(msg);
            b.stub = it->second;
        } else {
            b.kind = ImportBinding::UnresolvedData;
            report.warnings.push_back("data import " + msg + " has no definition; bound to NULL");
        }
    };
    for (std::size_t m = 0; m < placed.size(); ++m) {
        const ElfImage& img = *placed[m].image;
        bindings[m].resize(img.imports().size());
        for (std::size_t i = 0; i < img.imports().size(); ++i) {
            const ImportedSymbol& imp = img.imports()[i];
            ImportBinding& b = bindings[m][i];
            const std::string module = !imp.module.empty() ? imp.module
                                       : !imp.library.empty() ? imp.library
                                       : "<module id " + std::to_string(imp.module_id) + ">";
            const std::string msg = module + "::nid_" + imp.nid + " (" + imp.nid + ")";
            if (imp.plain_name) {  // only weak references are plain; the PS4 linker never resolves them
                unresolved(b, imp, imp.nid + " (weak, plain name)", "not a NID: never resolved");
                note_missing(m, imp, module, MissingImport::Kind::PlainName);
                continue;
            }

            if (auto pv = provider_of.find(module); pv != provider_of.end() && pv->second != m) {
                const ExportedSymbol* e = exports[pv->second].find(imp.library, imp.nid);
                if (e == nullptr) {
                    unresolved(b, imp, msg, "not exported by bundled module " + module);
                    note_missing(m, imp, module, MissingImport::Kind::NotInModule);
                    continue;
                }
                b.kind = ImportBinding::Static;
                b.provider = pv->second;
                b.value = e->value;
                b.type = e->type;
                ++report.static_bindings;
                continue;
            }
            if (auto fb = o.module_fallbacks.find(module); fb != o.module_fallbacks.end()) {
                if (auto pv = provider_of.find(fb->second); pv != provider_of.end()) {
                    if (const ExportedSymbol* e = exports[pv->second].find(imp.library, imp.nid)) {
                        b.kind = ImportBinding::Static;
                        b.provider = pv->second;
                        b.value = e->value;
                        b.type = e->type;
                        ++report.static_bindings;
                        continue;
                    }
                }
            }

            const auto dll = native_dll_for_module(module);
            auto found = dll ? resolver.resolve(module, imp.nid) : std::nullopt;
            if (found && !found->implemented && !imp.is_function()) {
                // A generated stub is code: binding a data import to it would let the guest read
                // instruction bytes as data. Treat it as missing (NULL + warning) instead.
                report.warnings.push_back("data import " + module + "::" + found->name + " (" + imp.nid +
                                          ") is only a PS4_UNIMPLEMENTED stub in " + std::string(*dll) +
                                          "; bound to NULL");
                b.kind = ImportBinding::UnresolvedData;
                unresolved_report.insert(module + "::" + found->name + " (" + imp.nid +
                                         ") - data import without a native definition");
                note_missing(m, imp, module, MissingImport::Kind::Stub, found->name);
                continue;
            }
            if (found) {
                b.kind = ImportBinding::Native;
                b.dll = std::string(*dll);
                b.symbol = found->export_name;
                imports.want(b.dll, b.symbol);
                if (!found->implemented) {
                    stubbed.insert(module + "::" + found->name + " (" + imp.nid + ")");
                    note_missing(m, imp, module, MissingImport::Kind::Stub, found->name);
                }
                continue;
            }
            unresolved(b, imp, msg, dll ? "not exported by " + std::string(*dll) : "no native library for " + module);
            note_missing(m, imp, module, dll ? MissingImport::Kind::NoExport : MissingImport::Kind::NoLibrary);
        }
    }

    std::size_t fixup_count = 0;
    for (std::size_t m = 0; m < placed.size(); ++m) {
        for (const auto& rel : placed[m].image->relocations()) {
            if (rel.import_index >= 0 &&
                bindings[m][static_cast<std::size_t>(rel.import_index)].kind == ImportBinding::Native) {
                ++fixup_count;
            }
        }
    }

    // TLS: one static block per module, module k (1-based) = placed[k-1].
    std::vector<rt::TlsModule> tls_modules;
    {
        std::uint64_t previous = 0;
        for (const auto& p : placed) {
            const ProgramHeader* tls = p.image->find_segment(elf::PT_TLS);
            rt::TlsModule t{};
            if (tls != nullptr) {
                t.image = tls->filesz ? p.bias + tls->vaddr : 0;
                t.filesz = tls->filesz;
                t.memsz = tls->memsz;
                t.align = tls->align == 0 ? 1 : tls->align;
            } else {
                t.align = 1;
            }
            t.offset = rt::next_static_tls_offset(previous, t.memsz, t.align);
            previous = t.offset;
            tls_modules.push_back(t);
        }
    }

    // Module initializers, dependencies first.
    struct InitCall {
        std::uint64_t address;
        std::string name;
    };
    std::vector<InitCall> inits;
    for (std::size_t m : init_order(placed, report.warnings)) {
        const InitInfo& ii = placed[m].image->init_info();
        if (ii.init) {
            inits.push_back({placed[m].bias + *ii.init, placed[m].name});
        } else if (ii.init_array_size != 0 || ii.preinit_array_size != 0) {
            relinker_unimplemented("module " + placed[m].name + " has init arrays but no DT_INIT");
        }
    }
    for (const auto& c : inits) report.module_inits.push_back(c.name);

    // ---- 3. Runtime data section (.ps4rt) layout ----------------------------------------
    const std::uint32_t rt_rva = layout.size_of_image;
    std::size_t cur = 0;
    const std::size_t o_start = cur;
    cur += sizeof(rt::StartInfo);
    const std::size_t o_fixups = cur;
    cur += fixup_count * sizeof(rt::ImportFixup);
    const std::size_t o_tls = cur;
    cur += tls_modules.size() * sizeof(rt::TlsModule);
    const std::size_t o_inits = cur;
    cur += inits.size() * sizeof(rt::ModuleInit);
    const std::size_t o_mods = cur;
    cur += (placed.size() - 1) * sizeof(rt::LinkedModule);
    cur = align_up(cur, 8);
    const std::size_t o_idir = cur;
    const std::size_t ndll = imports.dlls().size();
    cur += 20 * (ndll + 1);
    cur = align_up(cur, 8);
    std::map<std::string, std::size_t> ilt_off, iat_off, dll_name_off;
    for (const auto& [dll, syms] : imports.dlls()) {
        ilt_off[dll] = cur;
        cur += 8 * (syms.size() + 1);
    }
    const std::size_t o_iat = cur;
    for (const auto& [dll, syms] : imports.dlls()) {
        iat_off[dll] = cur;
        for (std::size_t k = 0; k < syms.size(); ++k) imports.slot_offset[{dll, syms[k]}] = cur + 8 * k;
        cur += 8 * (syms.size() + 1);
    }
    const std::size_t iat_size = cur - o_iat;
    std::map<std::pair<std::string, std::string>, std::size_t> hint_off;
    for (const auto& [dll, syms] : imports.dlls()) {
        for (const auto& sym : syms) {
            hint_off[{dll, sym}] = cur;
            cur = align_up(cur + 2 + sym.size() + 1, 2);
        }
    }
    for (const auto& [dll, syms] : imports.dlls()) {
        dll_name_off[dll] = cur;
        cur += dll.size() + 1;
    }
    std::vector<std::size_t> msg_off;
    for (const auto& m : unresolved_msgs) {
        msg_off.push_back(cur);
        cur += m.size() + 1;
    }
    std::vector<std::size_t> init_name_off;
    for (const auto& c : inits) {
        init_name_off.push_back(cur);
        cur += c.name.size() + 1;
    }
    std::vector<std::size_t> mod_name_off, mod_file_off;
    for (std::size_t m = 1; m < placed.size(); ++m) {
        mod_name_off.push_back(cur);
        cur += placed[m].name.size() + 1;
        mod_file_off.push_back(cur);
        cur += placed[m].image->soname().size() + 1;
    }
    const std::size_t o_app0 = cur;
    if (!o.app0_dir.empty()) cur += o.app0_dir.size() + 1;
    const std::size_t rt_size = align_up(std::max<std::size_t>(cur, 1), 16);
    auto slot_abs = [&](const std::string& dll, const std::string& sym) {
        return base + rt_rva + imports.slot_offset.at({dll, sym});
    };

    // ---- 4. Code: patch sites, entry stub, unresolved-import stubs (.ps4tr) ---------------
    const std::uint32_t tr_rva = to_u32(align_up(rt_rva + rt_size, o.section_alignment), "tr rva");
    const std::uint64_t tr_base = base + tr_rva;

    // Sites come from the Zydis sweep (every syscall / fs: memory instruction); the byte scan
    // is kept as a cross-check and reports how many of its hits were false positives.
    x86::CodeBuffer tr;
    struct Unpatched {
        std::size_t module;
        RejectedSite site;
    };
    std::vector<Unpatched> unpatched;
    for (std::size_t m = 0; m < placed.size(); ++m) {
        const ElfImage& img = *placed[m].image;
        const CodeMap code_map = CodeMap::build(img);
        const auto candidates = scan_image(img);
        const auto verified = verify_patch_sites(code_map, candidates);
        const auto sites = find_patch_sites(code_map);
        tr.align(16);
        TrampolineConfig tcfg;
        tcfg.load_bias = placed[m].bias;
        tcfg.base = tr_base + tr.size();
        tcfg.syscall_hook_slot = slot_abs(kRuntimeDll, rt::kTrapSyscallSymbol);
        tcfg.fs_load_hook_slot = slot_abs(kRuntimeDll, rt::kTrapFsLoadSymbol);
        const auto rewritten = rewrite_patch_sites(code_map, sites, tcfg);
        report.patch_candidates += candidates.size();
        report.false_positives += verified.rejected.size();
        for (const auto& s : rewritten.patched) {
            switch (s.kind) {
                case PatchKind::Syscall: ++report.patched_syscalls; break;
                case PatchKind::FsTlsLoad: ++report.patched_fs_loads; break;
                case PatchKind::FsAccess: ++report.patched_fs_accesses; break;
            }
        }
        for (const auto& u : rewritten.unpatchable) unpatched.push_back({m, u});
        for (const auto& e : rewritten.edits) {
            std::copy(e.bytes.begin(), e.bytes.end(), guest_bytes(e.vaddr + placed[m].bias, e.bytes.size()));
        }
        tr.raw(rewritten.trampolines);
    }
    auto where = [&](const Unpatched& u) {
        return (placed.size() > 1 ? placed[u.module].name + ":" : std::string()) + hex(u.site.site.vaddr);
    };
    for (const auto& u : unpatched) {
        RejectedSite r = u.site;
        if (placed.size() > 1) r.reason = "[" + placed[u.module].name + "] " + r.reason;
        report.unpatchable.push_back(r);
    }
    if (!unpatched.empty() && !o.allow_unpatched) {
        std::string msg = std::to_string(unpatched.size()) + " instruction site(s) cannot be rewritten safely:";
        for (std::size_t i = 0; i < unpatched.size() && i < 8; ++i) {
            msg += "\n  " + std::string(patch_kind_name(unpatched[i].site.site.kind)) + " at " + where(unpatched[i]) +
                   ": " + unpatched[i].site.reason;
        }
        msg += "\n(--allow-unpatched turns them into ud2 traps)";
        throw std::runtime_error(msg);
    }
    for (const auto& u : unpatched) {  // only reached with allow_unpatched
        std::uint8_t* p = guest_bytes(u.site.site.vaddr + placed[u.module].bias, u.site.site.length);
        std::fill(p, p + u.site.site.length, 0xCC);
        p[0] = 0x0F;  // ud2
        p[1] = 0x0B;
    }

    tr.align(16);
    const std::size_t entry_off = tr.size();
    tr.raw({0x48, 0x83, 0xEC, 0x28});                     // sub rsp, 40
    tr.raw({0x48, 0xB9});                                 // mov rcx, &StartInfo
    tr.u64(base + rt_rva + o_start);
    tr.mov_imm64(0, slot_abs(kRuntimeDll, rt::kStartSymbol));  // mov rax, &IAT[ps4_start]
    tr.raw({0xFF, 0x10});                                 // call qword ptr [rax]
    tr.u8(0xCC);                                          // int3 (ps4_start never returns)
    std::vector<std::uint64_t> stub_addr;
    for (std::size_t k = 0; k < unresolved_msgs.size(); ++k) {
        tr.align(16);
        stub_addr.push_back(tr_base + tr.size());
        tr.raw({0x48, 0xB9});  // mov rcx, &message   (Win64 arg 0)
        tr.u64(base + rt_rva + msg_off[k]);
        tr.raw({0x48, 0x89, 0xCF});  // mov rdi, rcx  (SysV arg 0)
        tr.mov_imm64(0, slot_abs(kRuntimeDll, rt::kUnresolvedImportSymbol));
        tr.raw({0xFF, 0x20});  // jmp qword ptr [rax]  (never returns)
    }

    // ---- 5. Relocations ----------------------------------------------------------------
    std::vector<rt::ImportFixup> fixups;
    for (std::size_t m = 0; m < placed.size(); ++m) {
        const ElfImage& img = *placed[m].image;
        const std::uint64_t bias = placed[m].bias;
        const bool has_tls = img.find_segment(elf::PT_TLS) != nullptr;
        for (const auto& rel : img.relocations()) {
            const std::uint64_t P = rel.offset + bias;
            const bool has_symbol = rel.symbol_index != 0;
            const bool local = !has_symbol || rel.symbol_defined;
            const ImportBinding* b =
                rel.import_index >= 0 ? &bindings[m].at(static_cast<std::size_t>(rel.import_index)) : nullptr;
            const bool static_tls = b != nullptr && b->kind == ImportBinding::Static && b->type == elf::STT_TLS;
            auto where_rel = [&] { return placed[m].name + ":" + hex(rel.offset); };
            switch (rel.type) {
                case elf::R_X86_64_NONE:
                    break;
                case elf::R_X86_64_RELATIVE:
                    put64(P, bias + static_cast<std::uint64_t>(rel.addend));
                    break;
                case elf::R_X86_64_64:
                case elf::R_X86_64_GLOB_DAT:
                case elf::R_X86_64_JUMP_SLOT: {
                    const std::int64_t A = rel.type == elf::R_X86_64_64 ? rel.addend : 0;
                    if (local) {
                        const std::uint64_t S = rel.symbol_defined ? bias + rel.symbol_value : 0;
                        put64(P, S + static_cast<std::uint64_t>(A));
                        break;
                    }
                    if (b->kind == ImportBinding::Native) {
                        fixups.push_back({P, slot_abs(b->dll, b->symbol), A});
                        put64(P, 0);  // filled by ps4_start
                    } else if (b->kind == ImportBinding::Static) {
                        if (b->type == elf::STT_TLS) {
                            relinker_unimplemented("absolute relocation against TLS export at " + where_rel());
                        }
                        put64(P, placed[b->provider].bias + b->value + static_cast<std::uint64_t>(A));
                    } else if (b->kind == ImportBinding::UnresolvedFunction) {
                        put64(P, stub_addr[b->stub] + static_cast<std::uint64_t>(A));
                    } else {
                        put64(P, 0);
                    }
                    break;
                }
                case elf::R_X86_64_DTPMOD64:
                    if (local) {
                        put64(P, m + 1);  // TLS module id = link position + 1
                    } else if (static_tls) {
                        put64(P, b->provider + 1);
                    } else {
                        relinker_unimplemented("R_X86_64_DTPMOD64 against an unbound import at " + where_rel());
                    }
                    break;
                case elf::R_X86_64_DTPOFF64:
                    if (local) {
                        put64(P, rel.symbol_value + static_cast<std::uint64_t>(rel.addend));
                    } else if (static_tls) {
                        put64(P, b->value + static_cast<std::uint64_t>(rel.addend));
                    } else {
                        relinker_unimplemented("R_X86_64_DTPOFF64 against an unbound import at " + where_rel());
                    }
                    break;
                case elf::R_X86_64_TPOFF64:
                    if (local) {
                        if (!has_tls) throw std::runtime_error("R_X86_64_TPOFF64 without a PT_TLS segment at " + where_rel());
                        put64(P, rel.symbol_value + static_cast<std::uint64_t>(rel.addend) - tls_modules[m].offset);
                    } else if (static_tls) {
                        put64(P, b->value + static_cast<std::uint64_t>(rel.addend) - tls_modules[b->provider].offset);
                    } else {
                        relinker_unimplemented("R_X86_64_TPOFF64 against an unbound import at " + where_rel());
                    }
                    break;
                default:
                    relinker_unimplemented("relocation type " + std::to_string(rel.type) + " (" +
                                           std::string(reloc_type_name(rel.type)) + ") at " + where_rel());
            }
        }
    }
    if (fixups.size() != fixup_count) throw std::logic_error("import fixup count mismatch");

    // ---- 6. Runtime data contents ---------------------------------------------------------
    std::vector<std::uint8_t> rtd;
    Writer w(rtd);
    w.u32(o_start + 0, rt::kStartInfoMagic);
    w.u32(o_start + 4, rt::kStartInfoVersion);
    w.u64(o_start + 8, main_image.header().entry + placed[0].bias);
    w.u64(o_start + 16, base + rt_rva + o_fixups);
    w.u64(o_start + 24, fixups.size());
    w.u64(o_start + 32, base + rt_rva + o_tls);
    w.u64(o_start + 40, tls_modules.size());
    w.u64(o_start + 48, base + rt_rva + o_inits);
    w.u64(o_start + 56, inits.size());
    const ProgramHeader* proc_param = main_image.find_segment(elf::PT_SCE_PROCPARAM);
    w.u64(o_start + 64, proc_param != nullptr ? placed[0].bias + proc_param->vaddr : 0);
    if (!o.app0_dir.empty()) {
        w.u64(o_start + 72, base + rt_rva + o_app0);
        w.bytes(o_app0, o.app0_dir, o.app0_dir.size());
    } else {
        w.u64(o_start + 72, 0);
    }
    w.u64(o_start + 80, placed.size() > 1 ? base + rt_rva + o_mods : 0);
    w.u64(o_start + 88, placed.size() - 1);
    for (std::size_t m = 1; m < placed.size(); ++m) {
        const std::size_t at = o_mods + sizeof(rt::LinkedModule) * (m - 1);
        const std::string& file = placed[m].image->soname();
        w.u64(at + 0, base + rt_rva + mod_name_off[m - 1]);
        w.bytes(mod_name_off[m - 1], placed[m].name, placed[m].name.size());
        w.u64(at + 8, file.empty() ? 0 : base + rt_rva + mod_file_off[m - 1]);
        w.bytes(mod_file_off[m - 1], file, file.size());
    }
    for (std::size_t i = 0; i < fixups.size(); ++i) {
        w.u64(o_fixups + 24 * i + 0, fixups[i].target);
        w.u64(o_fixups + 24 * i + 8, fixups[i].slot);
        w.u64(o_fixups + 24 * i + 16, static_cast<std::uint64_t>(fixups[i].addend));
    }
    for (std::size_t k = 0; k < tls_modules.size(); ++k) {
        const auto& t = tls_modules[k];
        const std::size_t at = o_tls + sizeof(rt::TlsModule) * k;
        w.u64(at + 0, t.image);
        w.u64(at + 8, t.filesz);
        w.u64(at + 16, t.memsz);
        w.u64(at + 24, t.align);
        w.u64(at + 32, t.offset);
    }
    for (std::size_t k = 0; k < inits.size(); ++k) {
        const std::size_t at = o_inits + sizeof(rt::ModuleInit) * k;
        w.u64(at + 0, inits[k].address);
        w.u64(at + 8, base + rt_rva + init_name_off[k]);
        w.bytes(init_name_off[k], inits[k].name, inits[k].name.size());
    }
    std::size_t d = 0;
    for (const auto& [dll, syms] : imports.dlls()) {
        const std::size_t e = o_idir + 20 * d++;
        w.u32(e + 0, to_u32(rt_rva + ilt_off[dll], "ilt"));  // OriginalFirstThunk
        w.u32(e + 4, 0);                                    // TimeDateStamp
        w.u32(e + 8, 0);                                    // ForwarderChain
        w.u32(e + 12, to_u32(rt_rva + dll_name_off[dll], "dll name"));
        w.u32(e + 16, to_u32(rt_rva + iat_off[dll], "iat"));  // FirstThunk
        for (std::size_t k = 0; k < syms.size(); ++k) {
            const std::uint64_t hint_rva = rt_rva + hint_off[{dll, syms[k]}];  // import by name
            w.u64(ilt_off[dll] + 8 * k, hint_rva);
            w.u64(iat_off[dll] + 8 * k, hint_rva);
            w.u16(hint_off[{dll, syms[k]}], 0);
            w.bytes(hint_off[{dll, syms[k]}] + 2, syms[k], syms[k].size());
        }
        w.bytes(dll_name_off[dll], dll, dll.size());
    }
    for (std::size_t k = 0; k < unresolved_msgs.size(); ++k) {
        w.bytes(msg_off[k], unresolved_msgs[k], unresolved_msgs[k].size());
    }
    rtd.resize(rt_size, 0);

    // ---- 7. Final section list and file layout ---------------------------------------------
    PeSection rts;
    rts.name = ".ps4rt";
    rts.rva = rt_rva;
    rts.virtual_size = to_u32(align_up(rt_size, o.section_alignment), "rt size");
    rts.characteristics = pe::IMAGE_SCN_CNT_INITIALIZED_DATA | pe::IMAGE_SCN_MEM_READ | pe::IMAGE_SCN_MEM_WRITE;
    PeSection trs;
    trs.name = ".ps4tr";
    trs.rva = tr_rva;
    trs.virtual_size = to_u32(align_up(tr.size(), o.section_alignment), "tr size");
    trs.characteristics = pe::IMAGE_SCN_CNT_CODE | pe::IMAGE_SCN_MEM_READ | pe::IMAGE_SCN_MEM_EXECUTE;
    layout.sections.push_back(rts);
    mem.push_back(std::move(rtd));
    layout.sections.push_back(trs);
    mem.push_back(tr.bytes);

    layout.entry_rva = to_u32(tr_rva + entry_off, "entry rva");
    layout.size_of_image = to_u32(align_up(std::uint64_t{tr_rva} + trs.virtual_size, o.section_alignment),
                                  "size of image");
    layout.import_directory_rva = to_u32(rt_rva + o_idir, "import dir");
    layout.import_directory_size = to_u32(20 * (ndll + 1), "import dir size");
    layout.iat_rva = to_u32(rt_rva + o_iat, "iat");
    layout.iat_size = to_u32(iat_size, "iat size");
    layout.imports.clear();
    for (const auto& [dll, syms] : imports.dlls()) layout.imports.push_back({dll, syms});

    const std::size_t header_bytes = pe::DOS_HEADER_SIZE + 4 + pe::FILE_HEADER_SIZE +
                                     pe::OPTIONAL_HEADER64_SIZE +
                                     pe::SECTION_HEADER_SIZE * layout.sections.size();
    layout.size_of_headers = to_u32(align_up(header_bytes, o.file_alignment), "headers");
    if (layout.size_of_headers > o.section_alignment) {
        relinker_unimplemented("PeEmitter::build (section table larger than one page)");
    }
    std::uint64_t file_cursor = layout.size_of_headers;
    for (std::size_t i = 0; i < layout.sections.size(); ++i) {
        PeSection& s = layout.sections[i];
        const std::size_t used = mem[i].empty() ? 0 : used_size(mem[i]);
        s.raw_size = to_u32(align_up(used, o.file_alignment), "raw size");
        s.raw_offset = s.raw_size ? to_u32(file_cursor, "raw offset") : 0;
        file_cursor += s.raw_size;
    }

    std::vector<std::uint8_t> out = build_headers(layout);
    out.resize(file_cursor, 0);
    for (std::size_t i = 0; i < layout.sections.size(); ++i) {
        const PeSection& s = layout.sections[i];
        if (s.raw_size == 0) continue;
        const std::size_t n = std::min<std::size_t>(s.raw_size, mem[i].size());
        std::copy_n(mem[i].begin(), n, out.begin() + s.raw_offset);
    }

    report.import_fixups = fixups.size();
    report.stubbed.assign(stubbed.begin(), stubbed.end());
    report.unresolved.assign(unresolved_report.begin(), unresolved_report.end());
    report.layout = layout;
    if (report_out != nullptr) *report_out = std::move(report);
    return out;
}

void PeEmitter::emit(const ElfImage& image, const NidResolver& resolver,
                     const std::filesystem::path& output, EmitReport* report) const {
    const ElfImage* one[] = {&image};
    emit(std::span<const ElfImage* const>(one), resolver, output, report);
}

void PeEmitter::emit(std::span<const ElfImage* const> images, const NidResolver& resolver,
                     const std::filesystem::path& output, EmitReport* report) const {
    const auto bytes = build(images, resolver, report);
    std::ofstream out(output, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("cannot open output file: " + output.string());
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out) throw std::runtime_error("I/O error while writing: " + output.string());
}

}  // namespace ps4rl
