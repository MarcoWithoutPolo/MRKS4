#include "pe_emitter.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>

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

// ---------------------------------------------------------------------------
// Guest section layout
// ---------------------------------------------------------------------------
PeLayout PeEmitter::plan(const ElfImage& image) const {
    const auto& o = options_;
    if (o.section_alignment == 0 || o.file_alignment == 0 || o.header_reserve == 0 ||
        o.header_reserve % kImageBaseGranularity != 0) {
        throw std::runtime_error("invalid PeEmitOptions alignment/header_reserve");
    }
    const bool relocatable = image.is_relocatable();
    auto guest_addr = [&](std::uint64_t vaddr) { return relocatable ? o.guest_base + vaddr : vaddr; };

    std::vector<std::size_t> segs;
    const auto& phdrs = image.program_headers();
    for (std::size_t i = 0; i < phdrs.size(); ++i) {
        if (phdrs[i].is_mapped() && phdrs[i].memsz > 0) segs.push_back(i);
    }
    if (segs.empty()) throw std::runtime_error("ELF has no loadable segments");
    std::sort(segs.begin(), segs.end(),
              [&](std::size_t a, std::size_t b) { return phdrs[a].vaddr < phdrs[b].vaddr; });

    PeLayout layout;
    const std::uint64_t lowest = align_down(guest_addr(phdrs[segs.front()].vaddr), kImageBaseGranularity);
    if (lowest < o.header_reserve) {
        throw std::runtime_error("guest image starts below the PE header reserve");
    }
    layout.image_base = lowest - o.header_reserve;

    // 1. One section per group of segments that share pages, at exactly its guest address.
    std::vector<PeSection> segment_sections;
    std::uint64_t group_end = 0;  // absolute, page aligned
    for (std::size_t idx : segs) {
        const ProgramHeader& ph = phdrs[idx];
        const std::uint64_t start = guest_addr(ph.vaddr);
        const std::uint64_t aligned = align_down(start, o.section_alignment);
        const std::uint64_t end = align_up(start + ph.memsz, o.section_alignment);
        if (!segment_sections.empty() && aligned < group_end) {
            // Shares a page with the previous section: merge (permissions are the union).
            PeSection& s = segment_sections.back();
            group_end = std::max(group_end, end);
            s.virtual_size = to_u32(group_end - (layout.image_base + s.rva), "virtual size");
            s.characteristics |= section_characteristics_for(ph);
            if (s.characteristics & pe::IMAGE_SCN_CNT_CODE) {
                s.characteristics &= ~pe::IMAGE_SCN_CNT_INITIALIZED_DATA;
                s.name = ".text";
            }
            s.segments.push_back(idx);
            continue;
        }
        const std::uint64_t lead = start - aligned;  // bytes of the page before the segment
        PeSection s;
        s.name = section_name_for(ph);
        s.rva = to_u32(aligned - layout.image_base, "section rva");
        s.virtual_size = to_u32(end - aligned, "virtual size");
        s.characteristics = section_characteristics_for(ph);
        s.source_offset = ph.offset >= lead ? ph.offset - lead : 0;
        s.source_size = ph.filesz + lead;
        s.raw_size = to_u32(align_up(s.source_size, o.file_alignment), "raw size");
        s.segments.push_back(idx);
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

    // 4. Guest entry point must land in executable code.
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
    enum Kind { Native, UnresolvedFunction, UnresolvedData } kind = Native;
    std::string dll, symbol;  // Native
    std::size_t stub = 0;     // UnresolvedFunction: index into unresolved stubs
};

}  // namespace

std::vector<std::uint8_t> PeEmitter::build(const ElfImage& image, const NidResolver& resolver,
                                           EmitReport* report_out) const {
    namespace rt = ps4::rt;
    const auto& o = options_;
    EmitReport report;
    PeLayout layout = plan(image);
    const std::uint64_t bias = image.is_relocatable() ? o.guest_base : 0;
    const std::uint64_t base = layout.image_base;
    const auto& phdrs = image.program_headers();

    // ---- 1. Guest memory images -------------------------------------------------------
    std::vector<std::vector<std::uint8_t>> mem(layout.sections.size());
    for (std::size_t i = 0; i < layout.sections.size(); ++i) {
        const PeSection& s = layout.sections[i];
        if (s.segments.empty()) continue;
        mem[i].assign(s.virtual_size, 0);
        for (std::size_t idx : s.segments) {
            const ProgramHeader& ph = phdrs[idx];
            const auto data = image.segment_data(ph);
            const std::uint64_t at = ph.vaddr + bias - (base + s.rva);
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

    // ---- 2. Resolve imports ----------------------------------------------------------
    ImportTable imports;
    for (const char* sym : {rt::kStartSymbol, rt::kTrapSyscallSymbol, rt::kTrapFsLoadSymbol,
                            rt::kUnresolvedImportSymbol}) {
        imports.want(kRuntimeDll, sym);
    }
    std::vector<ImportBinding> bindings(image.imports().size());
    std::vector<std::string> unresolved_msgs;  // one stub per message
    std::map<std::string, std::size_t> unresolved_index;
    std::set<std::string> stubbed, unresolved_report;
    for (std::size_t i = 0; i < image.imports().size(); ++i) {
        const ImportedSymbol& imp = image.imports()[i];
        const std::string module = !imp.module.empty() ? imp.module
                                   : !imp.library.empty() ? imp.library
                                   : "<module id " + std::to_string(imp.module_id) + ">";
        const auto dll = native_dll_for_module(module);
        const auto found = dll ? resolver.resolve(module, imp.nid) : std::nullopt;
        ImportBinding& b = bindings[i];
        if (found) {
            b.kind = ImportBinding::Native;
            b.dll = std::string(*dll);
            b.symbol = found->export_name;
            imports.want(b.dll, b.symbol);
            if (!found->implemented) stubbed.insert(module + "::" + found->name + " (" + imp.nid + ")");
            continue;
        }
        const std::string msg = module + "::nid_" + imp.nid + " (" + imp.nid + ")";
        unresolved_report.insert(msg + (dll ? " - not exported by " + std::string(*dll)
                                            : " - no native library for " + module));
        if (imp.is_function()) {
            b.kind = ImportBinding::UnresolvedFunction;
            auto [it, inserted] = unresolved_index.emplace(msg, unresolved_msgs.size());
            if (inserted) unresolved_msgs.push_back(msg);
            b.stub = it->second;
        } else {
            b.kind = ImportBinding::UnresolvedData;
            report.warnings.push_back("data import " + msg + " has no native export; bound to NULL");
        }
    }

    std::size_t fixup_count = 0;
    for (const auto& rel : image.relocations()) {
        if (rel.import_index >= 0 &&
            bindings[static_cast<std::size_t>(rel.import_index)].kind == ImportBinding::Native) {
            ++fixup_count;
        }
    }

    // ---- 3. Runtime data section (.ps4rt) layout ----------------------------------------
    const std::uint32_t rt_rva = layout.size_of_image;
    std::size_t cur = 0;
    const std::size_t o_start = cur;
    cur += sizeof(rt::StartInfo);
    const std::size_t o_fixups = cur;
    cur += fixup_count * sizeof(rt::ImportFixup);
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
    const std::size_t rt_size = align_up(std::max<std::size_t>(cur, 1), 16);
    auto slot_abs = [&](const std::string& dll, const std::string& sym) {
        return base + rt_rva + imports.slot_offset.at({dll, sym});
    };

    // ---- 4. Code: patch sites, entry stub, unresolved-import stubs (.ps4tr) ---------------
    const std::uint32_t tr_rva = to_u32(align_up(rt_rva + rt_size, o.section_alignment), "tr rva");
    const std::uint64_t tr_base = base + tr_rva;

    // Sites come from the Zydis sweep (every syscall / fs: memory instruction); the byte scan
    // is kept as a cross-check and reports how many of its hits were false positives.
    const CodeMap code_map = CodeMap::build(image);
    const auto candidates = scan_image(image);
    const auto verified = verify_patch_sites(code_map, candidates);
    const auto sites = find_patch_sites(code_map);
    TrampolineConfig tcfg;
    tcfg.load_bias = bias;
    tcfg.base = tr_base;
    tcfg.syscall_hook_slot = slot_abs(kRuntimeDll, rt::kTrapSyscallSymbol);
    tcfg.fs_load_hook_slot = slot_abs(kRuntimeDll, rt::kTrapFsLoadSymbol);
    const auto rewritten = rewrite_patch_sites(code_map, sites, tcfg);
    report.patch_candidates = candidates.size();
    report.false_positives = verified.rejected.size();
    for (const auto& s : rewritten.patched) {
        switch (s.kind) {
            case PatchKind::Syscall: ++report.patched_syscalls; break;
            case PatchKind::FsTlsLoad: ++report.patched_fs_loads; break;
            case PatchKind::FsAccess: ++report.patched_fs_accesses; break;
        }
    }
    report.unpatchable = rewritten.unpatchable;
    if (!rewritten.unpatchable.empty() && !o.allow_unpatched) {
        std::string msg = std::to_string(rewritten.unpatchable.size()) +
                          " instruction site(s) cannot be rewritten safely:";
        for (std::size_t i = 0; i < rewritten.unpatchable.size() && i < 8; ++i) {
            const auto& u = rewritten.unpatchable[i];
            msg += "\n  " + std::string(patch_kind_name(u.site.kind)) + " at " + hex(u.site.vaddr) +
                   ": " + u.reason;
        }
        msg += "\n(--allow-unpatched turns them into ud2 traps)";
        throw std::runtime_error(msg);
    }
    for (const auto& e : rewritten.edits) {
        std::copy(e.bytes.begin(), e.bytes.end(), guest_bytes(e.vaddr + bias, e.bytes.size()));
    }
    for (const auto& u : rewritten.unpatchable) {  // only reached with allow_unpatched
        std::uint8_t* p = guest_bytes(u.site.vaddr + bias, u.site.length);
        std::fill(p, p + u.site.length, 0xCC);
        p[0] = 0x0F;  // ud2
        p[1] = 0x0B;
    }

    x86::CodeBuffer tr;
    tr.raw(rewritten.trampolines);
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
    const ProgramHeader* tls = image.find_segment(elf::PT_TLS);
    const std::uint64_t tls_offset = tls ? rt::static_tls_offset(tls->memsz, tls->align) : 0;
    for (const auto& rel : image.relocations()) {
        const std::uint64_t P = rel.offset + bias;
        const bool has_symbol = rel.symbol_index != 0;
        const bool local = !has_symbol || rel.symbol_defined;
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
                const ImportBinding& b = bindings.at(static_cast<std::size_t>(rel.import_index));
                if (b.kind == ImportBinding::Native) {
                    fixups.push_back({P, slot_abs(b.dll, b.symbol), A});
                    put64(P, 0);  // filled by ps4_start
                } else if (b.kind == ImportBinding::UnresolvedFunction) {
                    put64(P, stub_addr[b.stub] + static_cast<std::uint64_t>(A));
                } else {
                    put64(P, 0);
                }
                break;
            }
            case elf::R_X86_64_DTPMOD64:
                if (!local) relinker_unimplemented("R_X86_64_DTPMOD64 against an imported symbol");
                put64(P, 1);  // the executable is TLS module 1
                break;
            case elf::R_X86_64_DTPOFF64:
                if (!local) relinker_unimplemented("R_X86_64_DTPOFF64 against an imported symbol");
                put64(P, rel.symbol_value + static_cast<std::uint64_t>(rel.addend));
                break;
            case elf::R_X86_64_TPOFF64:
                if (!local) relinker_unimplemented("R_X86_64_TPOFF64 against an imported symbol");
                if (tls == nullptr) throw std::runtime_error("R_X86_64_TPOFF64 without a PT_TLS segment");
                put64(P, rel.symbol_value + static_cast<std::uint64_t>(rel.addend) - tls_offset);
                break;
            default:
                relinker_unimplemented("relocation type " + std::to_string(rel.type) + " (" +
                                       std::string(reloc_type_name(rel.type)) + ") at " + hex(rel.offset));
        }
    }
    if (fixups.size() != fixup_count) throw std::logic_error("import fixup count mismatch");

    // ---- 6. Runtime data contents ---------------------------------------------------------
    std::vector<std::uint8_t> rtd;
    Writer w(rtd);
    w.u32(o_start + 0, rt::kStartInfoMagic);
    w.u32(o_start + 4, rt::kStartInfoVersion);
    w.u64(o_start + 8, image.header().entry + bias);
    w.u64(o_start + 16, base + rt_rva + o_fixups);
    w.u64(o_start + 24, fixups.size());
    w.u64(o_start + 32, tls ? tls->vaddr + bias : 0);
    w.u64(o_start + 40, tls ? tls->filesz : 0);
    w.u64(o_start + 48, tls ? tls->memsz : 0);
    w.u64(o_start + 56, tls ? tls->align : 0);
    for (std::size_t i = 0; i < fixups.size(); ++i) {
        w.u64(o_fixups + 24 * i + 0, fixups[i].target);
        w.u64(o_fixups + 24 * i + 8, fixups[i].slot);
        w.u64(o_fixups + 24 * i + 16, static_cast<std::uint64_t>(fixups[i].addend));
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
    const auto bytes = build(image, resolver, report);
    std::ofstream out(output, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("cannot open output file: " + output.string());
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out) throw std::runtime_error("I/O error while writing: " + output.string());
}

}  // namespace ps4rl
