#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "elf_parser.hpp"
#include "nid_resolver.hpp"
#include "pe_emitter.hpp"
#include "ps4/runtime_abi.hpp"
#include "synthetic_elf.hpp"
#include "test_framework.hpp"

using namespace ps4rl;

namespace {

std::uint64_t le(const std::vector<std::uint8_t>& b, std::size_t at, std::size_t n) {
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < n; ++i) v |= std::uint64_t{b.at(at + i)} << (8 * i);
    return v;
}

void check_layout(const PeLayout& layout) {
    CHECK_EQ(layout.image_base, std::uint64_t{0x3F0000});
    CHECK_EQ(layout.entry_rva, std::uint32_t{0x10000});  // guest 0x400000
    CHECK_EQ(layout.size_of_image, std::uint32_t{0x19000});

    // gap, .text, gap, .data, gap, .relro — virtually contiguous from RVA 0x1000.
    CHECK_EQ(layout.sections.size(), std::size_t{6});
    CHECK_EQ(layout.sections[0].name, std::string(".gap"));
    CHECK_EQ(layout.sections[0].rva, std::uint32_t{0x1000});
    CHECK_EQ(layout.sections[1].name, std::string(".text"));
    CHECK_EQ(layout.sections[1].rva, std::uint32_t{0x10000});
    CHECK_EQ(layout.sections[1].source_offset, std::uint64_t{0x1000});
    CHECK_EQ(layout.sections[3].name, std::string(".data"));
    CHECK_EQ(layout.sections[3].rva, std::uint32_t{0x14000});
    CHECK_EQ(layout.sections[3].virtual_size, std::uint32_t{0x2000});
    CHECK_EQ(layout.sections[5].name, std::string(".relro"));
    CHECK_EQ(layout.sections[5].rva, std::uint32_t{0x18000});
    std::uint32_t cursor = 0x1000;
    for (const auto& s : layout.sections) {
        CHECK_EQ(s.rva, cursor);
        cursor = s.rva + s.virtual_size;
    }
}

}  // namespace

TEST_CASE(plans_relocatable_image_at_0x400000) {
    check_layout(PeEmitter().plan(ElfImage::from_bytes(synth::build())));
}

TEST_CASE(plans_absolute_sce_exec_identically) {
    synth::Options opt;
    opt.e_type = elf::ET_SCE_EXEC;
    opt.vaddr_base = 0x400000;
    check_layout(PeEmitter().plan(ElfImage::from_bytes(synth::build(opt))));
}

TEST_CASE(groups_imports_by_native_dll) {
    const auto layout = PeEmitter().plan(ElfImage::from_bytes(synth::build()));
    CHECK_EQ(layout.imports.size(), std::size_t{2});
    CHECK_EQ(layout.imports[0].dll, std::string("libSceVideoOut.dll"));
    CHECK_EQ(layout.imports[0].nids.size(), std::size_t{1});
    CHECK_EQ(layout.imports[1].dll, std::string("libkernel.dll"));
    CHECK_EQ(layout.imports[1].nids.size(), std::size_t{2});
    CHECK(layout.unsupported_libraries.empty());
    CHECK(native_dll_for_module("libScePad").has_value());
    CHECK(native_dll_for_module("libSceNpTrophy").has_value());
    CHECK(native_dll_for_module("libSceFiber").has_value());
    CHECK(native_dll_for_module("libSceShareUtility").has_value());
    CHECK(native_dll_for_module("libSceNpTus").has_value());
    CHECK(native_dll_for_module("libSceNpScore").has_value());
    CHECK(native_dll_for_module("libSceNpMatching2").has_value());
    CHECK(native_dll_for_module("libSceNpWebApi").has_value());
    CHECK(native_dll_for_module("libSceNpAuth").has_value());
    CHECK(native_dll_for_module("libSceNpCommerce").has_value());
    CHECK(native_dll_for_module("libSceNpUtility").has_value());
    CHECK(native_dll_for_module("libSceAudio3d").has_value());
    CHECK(native_dll_for_module("libSceMsgDialog").has_value());
    CHECK(native_dll_for_module("libSceSaveDataDialog").has_value());
    CHECK(native_dll_for_module("libSceRtc").has_value());
    CHECK(native_dll_for_module("libSceAvPlayer").has_value());
    CHECK(native_dll_for_module("libSceImeDialog").has_value());
    CHECK(!native_dll_for_module("libSceNoNativeLib").has_value());  // a made-up module
}

TEST_CASE(headers_disable_aslr_and_pin_image_base) {
    const PeEmitter emitter;
    const auto layout = emitter.plan(ElfImage::from_bytes(synth::build()));
    const auto h = emitter.build_headers(layout);

    CHECK_EQ(h.size(), std::size_t{layout.size_of_headers});
    CHECK_EQ(le(h, 0, 2), std::uint64_t{0x5A4D});  // "MZ"
    const std::size_t nt = le(h, 0x3C, 4);
    CHECK_EQ(le(h, nt, 4), std::uint64_t{0x00004550});  // "PE\0\0"

    const std::size_t fh = nt + 4;
    CHECK_EQ(le(h, fh, 2), std::uint64_t{pe::IMAGE_FILE_MACHINE_AMD64});
    CHECK_EQ(le(h, fh + 2, 2), std::uint64_t{6});
    CHECK((le(h, fh + 18, 2) & pe::IMAGE_FILE_RELOCS_STRIPPED) != 0);

    const std::size_t oh = fh + pe::FILE_HEADER_SIZE;
    CHECK_EQ(le(h, oh, 2), std::uint64_t{pe::IMAGE_NT_OPTIONAL_HDR64_MAGIC});
    CHECK_EQ(le(h, oh + 16, 4), std::uint64_t{0x10000});  // AddressOfEntryPoint
    CHECK_EQ(le(h, oh + 24, 8), std::uint64_t{0x3F0000});  // ImageBase
    // The main thread's stack is committed whole: guest code takes big frames without probes.
    CHECK_EQ(le(h, oh + 72, 8), std::uint64_t{0x800000});  // SizeOfStackReserve
    CHECK_EQ(le(h, oh + 80, 8), le(h, oh + 72, 8));        // SizeOfStackCommit
    const auto dll_chars = le(h, oh + 70, 2);
    CHECK((dll_chars & pe::IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE) == 0);
    CHECK((dll_chars & pe::IMAGE_DLLCHARACTERISTICS_HIGH_ENTROPY_VA) == 0);
    CHECK((dll_chars & pe::IMAGE_DLLCHARACTERISTICS_NX_COMPAT) != 0);

    const std::size_t sh = oh + pe::OPTIONAL_HEADER64_SIZE;
    CHECK_EQ(std::string(reinterpret_cast<const char*>(&h[sh + pe::SECTION_HEADER_SIZE]), 5),
             std::string(".text"));
}

// ---------------------------------------------------------------------------
// Full build
// ---------------------------------------------------------------------------
namespace {

/// Reads a built PE back through its section table (what the Windows loader does).
struct LoadedPe {
    struct Sec {
        std::string name;
        std::uint32_t rva = 0, vsize = 0, raw_off = 0, raw_size = 0, chars = 0;
    };
    std::vector<std::uint8_t> file;
    std::uint64_t base = 0;
    std::size_t oh = 0;
    std::vector<Sec> secs;

    explicit LoadedPe(std::vector<std::uint8_t> bytes) : file(std::move(bytes)) {
        const std::size_t nt = le(file, 0x3C, 4);
        const std::size_t fh = nt + 4;
        const std::size_t count = le(file, fh + 2, 2);
        oh = fh + pe::FILE_HEADER_SIZE;
        base = le(file, oh + 24, 8);
        std::size_t sh = oh + pe::OPTIONAL_HEADER64_SIZE;
        for (std::size_t i = 0; i < count; ++i, sh += pe::SECTION_HEADER_SIZE) {
            Sec s;
            s.name = std::string(reinterpret_cast<const char*>(&file[sh]), 8).c_str();
            s.vsize = static_cast<std::uint32_t>(le(file, sh + 8, 4));
            s.rva = static_cast<std::uint32_t>(le(file, sh + 12, 4));
            s.raw_size = static_cast<std::uint32_t>(le(file, sh + 16, 4));
            s.raw_off = static_cast<std::uint32_t>(le(file, sh + 20, 4));
            s.chars = static_cast<std::uint32_t>(le(file, sh + 36, 4));
            secs.push_back(s);
        }
    }
    const Sec* section_at(std::uint64_t addr) const {
        for (const auto& s : secs) {
            if (addr >= base + s.rva && addr < base + s.rva + s.vsize) return &s;
        }
        return nullptr;
    }
    std::string section_name(std::uint64_t addr) const {
        const Sec* s = section_at(addr);
        return s != nullptr ? s->name : std::string("<none>");
    }
    std::uint64_t read(std::uint64_t addr, std::size_t n) const {
        std::uint64_t v = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const Sec* s = section_at(addr + i);
            if (s == nullptr) throw std::runtime_error("read outside image");
            const std::uint64_t off = addr + i - base - s->rva;
            const std::uint8_t byte = off < s->raw_size ? file.at(s->raw_off + off) : 0;
            v |= std::uint64_t{byte} << (8 * i);
        }
        return v;
    }
    std::string cstr(std::uint64_t addr) const {
        std::string out;
        while (const auto c = static_cast<char>(read(addr++, 1))) out.push_back(c);
        return out;
    }
    std::uint32_t dir(std::size_t index, bool size = false) const {
        return static_cast<std::uint32_t>(le(file, oh + 112 + 8 * index + (size ? 4 : 0), 4));
    }
};

MapNidResolver test_resolver() {
    MapNidResolver r;
    r.add("libkernel", "TestNidKern", {"sceKernelUsleep", "sceKernelUsleep", true});
    // TestNidVout (function) and TestNidData (object) stay unresolved on purpose.
    return r;
}

}  // namespace

TEST_CASE(data_import_is_never_bound_to_a_function_stub) {
    // TestNidData is an object (R_X86_64_GLOB_DAT). If the library only has a generated
    // PS4_UNIMPLEMENTED stub for it, the slot must stay NULL rather than point at code.
    MapNidResolver r = test_resolver();
    r.add("libkernel", "TestNidData", {"ps4_nid_TestNidData", "someDataSymbol", false});
    const auto img = ElfImage::from_bytes(synth::build());
    EmitReport report;
    const LoadedPe pe(PeEmitter().build(img, r, &report));
    CHECK_EQ(report.import_fixups, std::size_t{1});            // only the real function
    CHECK_EQ(pe.read(0x404020, 8), std::uint64_t{0});
    CHECK_EQ(report.warnings.size(), std::size_t{1});
    CHECK(report.warnings[0].find("only a PS4_UNIMPLEMENTED stub") != std::string::npos);
}

TEST_CASE(report_lists_missing_imports_as_records) {
    // What `ps4-relinker --list-missing` prints: one record per import nothing implements.
    MapNidResolver r = test_resolver();
    r.add("libSceVideoOut", "TestNidVout", {"sceVideoOutTest", "sceVideoOutTest", false});  // a stub
    const auto img = ElfImage::from_bytes(synth::build());
    EmitReport report;
    (void)PeEmitter().build(img, r, &report);
    CHECK_EQ(report.missing.size(), std::size_t{2});
    const MissingImport* vout = nullptr;
    const MissingImport* data = nullptr;
    for (const auto& m : report.missing) (m.nid == "TestNidVout" ? vout : data) = &m;
    CHECK(vout != nullptr && data != nullptr);
    if (vout == nullptr || data == nullptr) return;
    CHECK(vout->kind == MissingImport::Kind::Stub);
    CHECK_EQ(vout->module, std::string("libSceVideoOut"));
    CHECK_EQ(vout->name, std::string("sceVideoOutTest"));
    CHECK(vout->function);
    CHECK(!vout->weak);
    CHECK_EQ(vout->importer, report.layout.modules[0].name);
    CHECK(data->kind == MissingImport::Kind::NoExport);  // libkernel has a library, not this NID
    CHECK_EQ(data->nid, std::string("TestNidData"));
    CHECK(data->name.empty());
    CHECK(!data->function);
    CHECK_EQ(report.stubbed.size(), std::size_t{1});  // the text lists agree
    CHECK_EQ(report.unresolved.size(), std::size_t{1});
    CHECK_EQ(std::string(missing_import_kind_name(MissingImport::Kind::NoLibrary)), std::string("no-library"));

    // An implemented import is not listed; a bundled module's own missing imports name the module.
    const auto exe = ElfImage::from_bytes(synth::build());
    const auto prx = ElfImage::from_bytes(synth::build_prx());
    const ElfImage* images[] = {&exe, &prx};
    EmitReport linked;
    (void)PeEmitter().build(std::span<const ElfImage* const>(images), test_resolver(), &linked);
    CHECK_EQ(linked.missing.size(), std::size_t{2});  // exe's TestNidData + the module's weak ref
    bool from_module = false;
    for (const auto& m : linked.missing) {
        CHECK(m.nid != "TestNidVout");  // bound to the bundled module
        CHECK(m.nid != "TestNidKern");  // implemented natively
        if (m.importer == "libSceVideoOut") from_module = m.weak;
    }
    CHECK(from_module);
}

TEST_CASE(build_writes_a_complete_image) {
    const auto img = ElfImage::from_bytes(synth::build());
    EmitReport report;
    const LoadedPe pe(PeEmitter().build(img, test_resolver(), &report));

    CHECK_EQ(pe.base, std::uint64_t{0x3F0000});
    CHECK_EQ(report.patch_candidates, std::size_t{3});
    CHECK_EQ(report.patched_syscalls, std::size_t{1});
    CHECK_EQ(report.patched_fs_loads, std::size_t{2});
    CHECK(report.unpatchable.empty());
    CHECK_EQ(report.import_fixups, std::size_t{1});
    CHECK_EQ(report.unresolved.size(), std::size_t{2});
    CHECK_EQ(report.warnings.size(), std::size_t{1});  // the data import bound to NULL

    // Sections: guest layout unchanged, runtime data + trampoline code appended.
    CHECK_EQ(pe.secs.size(), std::size_t{8});
    CHECK_EQ(pe.secs[1].name, std::string(".text"));
    CHECK_EQ(pe.secs[1].rva, std::uint32_t{0x10000});
    CHECK_EQ(pe.secs[6].name, std::string(".ps4rt"));
    CHECK_EQ(pe.secs[7].name, std::string(".ps4tr"));
    CHECK((pe.secs[7].chars & pe::IMAGE_SCN_MEM_EXECUTE) != 0);
    std::uint32_t cursor = 0x1000;
    for (const auto& s : pe.secs) {
        CHECK_EQ(s.rva, cursor);
        cursor = s.rva + s.vsize;
    }
    CHECK_EQ(static_cast<std::uint32_t>(le(pe.file, pe.oh + 56, 4)), cursor);  // SizeOfImage

    // Entry point: our stub in .ps4tr, not the guest entry.
    const auto entry_rva = le(pe.file, pe.oh + 16, 4);
    CHECK_EQ(pe.section_name(pe.base + entry_rva), std::string(".ps4tr"));

    // Guest data at its guest address; relocations applied statically.
    CHECK_EQ(pe.read(0x404000, 8), std::uint64_t{0x1122334455667788ull});
    CHECK_EQ(pe.read(0x404028, 8), std::uint64_t{0x400000});  // R_X86_64_RELATIVE, addend 0
    CHECK_EQ(pe.read(0x404010, 8), std::uint64_t{0});         // import: filled by ps4_start
    CHECK_EQ(pe.read(0x404020, 8), std::uint64_t{0});         // unresolved data import
    const std::uint64_t vout_stub = pe.read(0x404018, 8);     // unresolved function -> loud stub
    CHECK_EQ(pe.section_name(vout_stub), std::string(".ps4tr"));
    CHECK_EQ(pe.read(vout_stub, 2), std::uint64_t{0xB948});  // mov rcx, imm64 (message)
    CHECK_EQ(pe.cstr(pe.read(vout_stub + 2, 8)),
             std::string("libSceVideoOut::nid_TestNidVout (TestNidVout)"));

    // Patched code: the syscall window starts with jmp rel32 into .ps4tr.
    CHECK_EQ(pe.read(0x400007, 1), std::uint64_t{0xE9});
    const auto rel = static_cast<std::int32_t>(pe.read(0x400008, 4));
    CHECK_EQ(pe.section_name(0x40000C + static_cast<std::int64_t>(rel)), std::string(".ps4tr"));
    CHECK_EQ(pe.read(0x40000C, 1), std::uint64_t{0xE9});  // fs load #1

    // Import directory: one DLL (libkernel.dll) with the runtime hooks + the resolved NID.
    const std::uint64_t idir = pe.base + pe.dir(1);
    CHECK_EQ(pe.dir(1, true), std::uint32_t{40});  // one descriptor + terminator
    CHECK_EQ(pe.cstr(pe.base + pe.read(idir + 12, 4)), std::string("libkernel.dll"));
    std::vector<std::string> names;
    const std::uint64_t ilt = pe.base + pe.read(idir, 4);
    while (const std::uint64_t e = pe.read(ilt + 8 * names.size(), 8)) names.push_back(pe.cstr(pe.base + e + 2));
    CHECK_EQ(names.size(), std::size_t{5});
    CHECK_EQ(names[0], std::string("ps4_start"));
    CHECK_EQ(names[4], std::string("sceKernelUsleep"));
    const std::uint64_t iat = pe.base + pe.read(idir + 16, 4);
    CHECK_EQ(std::uint64_t{pe.dir(12)}, iat - pe.base);

    // StartInfo at the start of .ps4rt.
    const std::uint64_t si = pe.base + pe.secs[6].rva;
    CHECK_EQ(pe.read(si, 4), std::uint64_t{0x54524C50});
    CHECK_EQ(pe.read(si + 8, 8), std::uint64_t{0x400000});  // guest entry
    CHECK_EQ(pe.read(si + 24, 8), std::uint64_t{1});        // one fixup
    const std::uint64_t fix = pe.read(si + 16, 8);
    CHECK_EQ(pe.read(fix, 8), std::uint64_t{0x404010});    // GOT slot
    CHECK_EQ(pe.read(fix + 8, 8), iat + 8 * 4);             // IAT[sceKernelUsleep]
}

// ---------------------------------------------------------------------------
// Bundled modules linked into the same image
// ---------------------------------------------------------------------------
TEST_CASE(build_links_a_bundled_module_statically) {
    const auto exe = ElfImage::from_bytes(synth::build());
    const auto prx = ElfImage::from_bytes(synth::build_prx());
    const ElfImage* images[] = {&exe, &prx};
    EmitReport report;
    const LoadedPe pe(PeEmitter().build(std::span<const ElfImage* const>(images), test_resolver(), &report));

    // Placement: after the executable (ends at 0x408020), on a 64 KiB boundary.
    const std::uint64_t mbase = 0x410000;
    CHECK_EQ(report.layout.modules.size(), std::size_t{2});
    CHECK_EQ(report.layout.modules[1].name, std::string("libSceVideoOut"));
    CHECK_EQ(report.layout.modules[1].bias, mbase);
    CHECK_EQ(pe.read(mbase + synth::kPrxFunc, 1), std::uint64_t{0xB8});  // module code is there

    // The executable's TestNidVout import binds straight to the module's export: no DLL,
    // no fixup, no loud stub.
    CHECK_EQ(pe.read(0x404018, 8), mbase + synth::kPrxFunc);
    CHECK_EQ(report.static_bindings, std::size_t{1});
    CHECK_EQ(report.unresolved.size(), std::size_t{2});  // exe's TestNidData + module's weak ref
    for (const auto& u : report.unresolved) CHECK(u.find("TestNidVout") == std::string::npos);

    // Module relocations use the module's bias and TLS module id.
    CHECK_EQ(pe.read(mbase + 0x4000, 8), mbase + synth::kPrxFunc);  // RELATIVE
    CHECK_EQ(pe.read(mbase + 0x4008, 8), std::uint64_t{2});         // DTPMOD64: TLS module 2
    CHECK_EQ(pe.read(mbase + 0x4018, 8), std::uint64_t{0});         // unresolved weak -> 0
    CHECK_EQ(report.import_fixups, std::size_t{2});  // exe + module both import TestNidKern natively

    // StartInfo v2: TLS table (exe: no TLS; module: 0x20 bytes) and the module's DT_INIT.
    const std::uint64_t si = pe.base + pe.secs[pe.secs.size() - 2].rva;
    CHECK_EQ(pe.read(si + 4, 4), std::uint64_t{ps4::rt::kStartInfoVersion});
    CHECK_EQ(pe.read(si + 40, 8), std::uint64_t{2});  // TLS modules
    const std::uint64_t tls = pe.read(si + 32, 8);
    CHECK_EQ(pe.read(tls + 32, 8), std::uint64_t{0});            // exe: offset 0 (no block)
    CHECK_EQ(pe.read(tls + 40 + 0, 8), mbase + 0x4020);          // module image
    CHECK_EQ(pe.read(tls + 40 + 16, 8), std::uint64_t{0x20});    // memsz
    CHECK_EQ(pe.read(tls + 40 + 32, 8), std::uint64_t{0x20});    // offset
    CHECK_EQ(pe.read(si + 56, 8), std::uint64_t{1});              // one module init
    const std::uint64_t init = pe.read(si + 48, 8);
    CHECK_EQ(pe.read(init, 8), mbase + synth::kPrxInit);
    CHECK_EQ(pe.cstr(pe.read(init + 8, 8)), std::string("libSceVideoOut"));
    CHECK_EQ(report.module_inits.size(), std::size_t{1});
    CHECK_EQ(pe.read(si + 64, 8), std::uint64_t{0});  // no PT_SCE_PROCPARAM in this executable
    // StartInfo v5: the bundled modules, for sceKernelLoadStartModule.
    CHECK_EQ(pe.read(si + 88, 8), std::uint64_t{1});
    const std::uint64_t mods = pe.read(si + 80, 8);
    CHECK_EQ(pe.cstr(pe.read(mods, 8)), std::string("libSceVideoOut"));
    CHECK_EQ(pe.read(mods + 8, 8) == 0 ? std::string() : pe.cstr(pe.read(mods + 8, 8)), prx.soname());
}

TEST_CASE(weak_plain_named_import_binds_to_zero) {
    auto bytes = synth::build_prx();
    const std::string from = "TestNidWeak#B#B";
    const auto it = std::search(bytes.begin(), bytes.end(), from.begin(), from.end());
    CHECK(it != bytes.end());
    if (it == bytes.end()) return;
    std::fill(it, it + static_cast<std::ptrdiff_t>(from.size()), 0);
    const std::string to = "module_stop";
    std::copy(to.begin(), to.end(), it);
    const auto exe = ElfImage::from_bytes(synth::build());
    const auto prx = ElfImage::from_bytes(bytes);
    const ElfImage* images[] = {&exe, &prx};
    EmitReport report;
    const LoadedPe pe(PeEmitter().build(std::span<const ElfImage* const>(images), test_resolver(), &report));
    const std::uint64_t mbase = 0x410000;
    CHECK_EQ(pe.read(mbase + 0x4018, 8), std::uint64_t{0});  // the plain weak reference -> 0
    bool reported = false;
    for (const auto& u : report.unresolved) reported = reported || u.find("module_stop (weak, plain name)") != std::string::npos;
    CHECK(reported);
}

TEST_CASE(start_info_carries_the_app0_folder) {
    PeEmitOptions opt;
    opt.app0_dir = "C:/games/title/uroot";
    const LoadedPe pe(PeEmitter(opt).build(ElfImage::from_bytes(synth::build()), test_resolver()));
    const std::uint64_t si = pe.base + pe.secs[pe.secs.size() - 2].rva;
    CHECK_EQ(pe.cstr(pe.read(si + 72, 8)), std::string("C:/games/title/uroot"));
    CHECK_EQ(pe.read(si + 88, 8), std::uint64_t{0});  // no bundled modules
    CHECK_EQ(pe.read(si + 80, 8), std::uint64_t{0});
    const LoadedPe none(PeEmitter().build(ElfImage::from_bytes(synth::build()), test_resolver()));
    CHECK_EQ(none.read(none.base + none.secs[none.secs.size() - 2].rva + 72, 8), std::uint64_t{0});
}

TEST_CASE(start_info_points_at_the_executables_proc_param) {
    synth::Options opt;
    opt.with_procparam = true;
    const LoadedPe pe(PeEmitter().build(ElfImage::from_bytes(synth::build(opt)), test_resolver()));
    const std::uint64_t si = pe.base + pe.secs[pe.secs.size() - 2].rva;
    CHECK_EQ(pe.read(si + 64, 8), std::uint64_t{0x404030});  // guest .data + 0x30
}

TEST_CASE(import_missing_from_a_bundled_module_gets_a_loud_stub_not_a_dll) {
    // The bundled module does not export TestNidVout: the import must not fall back to a
    // native DLL of the same name (two copies of one module); it becomes a loud stub.
    MapNidResolver r = test_resolver();
    r.add("libSceVideoOut", "TestNidVout", {"sceVideoOutOpen", "sceVideoOutOpen", true});
    const auto exe = ElfImage::from_bytes(synth::build());
    const auto prx = ElfImage::from_bytes(synth::build_prx(/*export_vout=*/false));
    const ElfImage* images[] = {&exe, &prx};
    EmitReport report;
    const LoadedPe pe(PeEmitter().build(std::span<const ElfImage* const>(images), r, &report));
    const std::uint64_t stub = pe.read(0x404018, 8);
    CHECK_EQ(pe.section_name(stub), std::string(".ps4tr"));
    bool reported = false;
    for (const auto& u : report.unresolved) {
        reported = reported || u.find("not exported by bundled module libSceVideoOut") != std::string::npos;
    }
    CHECK(reported);
    CHECK_EQ(report.static_bindings, std::size_t{0});
}

TEST_CASE(module_fallback_binds_to_a_bundled_module_exporting_the_nid) {
    // The executable imports TestNidVout from libSceVideoOut, which is not bundled; a bundled
    // "libc" exports that NID. With a fallback libSceVideoOut -> libc the import binds to it.
    const auto exe = ElfImage::from_bytes(synth::build());
    const auto libc = ElfImage::from_bytes(synth::build_prx(true, "libc"));
    const ElfImage* images[] = {&exe, &libc};
    PeEmitOptions opt;
    opt.module_fallbacks = {{"libSceVideoOut", "libc"}};
    EmitReport report;
    const LoadedPe pe(PeEmitter(opt).build(std::span<const ElfImage* const>(images), test_resolver(), &report));
    CHECK_EQ(pe.read(0x404018, 8), std::uint64_t{0x410000} + synth::kPrxFunc);
    CHECK_EQ(report.static_bindings, std::size_t{1});

    // Without the fallback the import takes the native path (unresolved with this resolver).
    EmitReport plain;
    const LoadedPe pe2(PeEmitter().build(std::span<const ElfImage* const>(images), test_resolver(), &plain));
    CHECK_EQ(pe2.section_name(pe2.read(0x404018, 8)), std::string(".ps4tr"));
    CHECK_EQ(plain.static_bindings, std::size_t{0});
}

TEST_CASE(bundled_modules_must_be_position_independent_and_unique) {
    const auto exe = ElfImage::from_bytes(synth::build());
    synth::Options abs;
    abs.e_type = elf::ET_SCE_EXEC;
    abs.vaddr_base = 0x400000;
    const auto fixed = ElfImage::from_bytes(synth::build(abs));
    const ElfImage* bad[] = {&exe, &fixed};
    CHECK_THROWS_WITH(PeEmitter().plan(std::span<const ElfImage* const>(bad)), "not position independent");
    const auto prx = ElfImage::from_bytes(synth::build_prx());
    const ElfImage* twice[] = {&exe, &prx, &prx};
    CHECK_THROWS_WITH(PeEmitter().plan(std::span<const ElfImage* const>(twice)), "given twice");
}

TEST_CASE(dll_resolver_loads_a_shared_dll_by_its_own_name) {
    // libSceAppContent (a library name some titles use as module name) and
    // libSceAppContentUtil (the module) share libSceAppContentUtil.dll, built next to us.
    const DllNidResolver r(std::filesystem::path(PS4RL_TEST_LIB_DIR));  // set by tests/CMakeLists.txt
    for (const char* module : {"libSceAppContentUtil", "libSceAppContent"}) {
        const auto e = r.resolve(module, "R9lA82OraNs");
        CHECK(e.has_value());
        if (e) {
            CHECK_EQ(e->export_name, std::string("sceAppContentInitialize"));
            CHECK(e->implemented);
        }
    }
    CHECK(!r.resolve("libSceNoSuchModule", "R9lA82OraNs").has_value());
}

TEST_CASE(build_places_absolute_sce_exec_without_bias) {
    synth::Options opt;
    opt.e_type = elf::ET_SCE_EXEC;
    opt.vaddr_base = 0x400000;
    const auto a = PeEmitter().build(ElfImage::from_bytes(synth::build(opt)), test_resolver());
    const auto b = PeEmitter().build(ElfImage::from_bytes(synth::build()), test_resolver());
    CHECK_EQ(a.size(), b.size());
    const LoadedPe pe(a);
    CHECK_EQ(pe.read(0x400007, 1), std::uint64_t{0xE9});  // same patch site
    // R_X86_64_RELATIVE with addend 0: absolute 0 for ET_SCE_EXEC (no load bias), whereas
    // the relocatable (ET_SCE_DYNEXEC) build above yields 0x400000.
    CHECK_EQ(pe.read(0x404028, 8), std::uint64_t{0});
    CHECK_EQ(LoadedPe(b).read(0x404028, 8), std::uint64_t{0x400000});
}

TEST_CASE(segments_sharing_a_page_are_merged) {
    synth::Options opt;
    opt.data_vaddr = 0x800;  // .data starts inside .text's page
    const auto img = ElfImage::from_bytes(synth::build(opt));
    const auto layout = PeEmitter().plan(img);
    CHECK_EQ(layout.sections[1].name, std::string(".text"));
    CHECK_EQ(layout.sections[1].segments.size(), std::size_t{2});
    CHECK_EQ(layout.sections[1].virtual_size, std::uint32_t{0x3000});
    const auto rwx = pe::IMAGE_SCN_MEM_EXECUTE | pe::IMAGE_SCN_MEM_WRITE;
    CHECK_EQ(layout.sections[1].characteristics & rwx, rwx);

    const LoadedPe pe(PeEmitter().build(img, test_resolver()));
    CHECK_EQ(pe.read(0x400000, 1), std::uint64_t{0x48});                   // code
    CHECK_EQ(pe.read(0x400800, 8), std::uint64_t{0x1122334455667788ull});  // data, same page
    CHECK_EQ(pe.read(0x400828, 8), std::uint64_t{0x400000});               // relocated
}

TEST_CASE(emit_writes_the_file) {
    const auto img = ElfImage::from_bytes(synth::build());
    const auto path = std::filesystem::temp_directory_path() / "ps4rl_test_pe_emitter.exe";
    PeEmitter().emit(img, test_resolver(), path);
    CHECK_EQ(std::filesystem::file_size(path), PeEmitter().build(img, test_resolver()).size());
    std::filesystem::remove(path);
}

int main() { return tf::run_all(); }
