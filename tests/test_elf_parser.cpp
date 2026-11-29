#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "elf_parser.hpp"
#include "synthetic_elf.hpp"
#include "test_framework.hpp"

using namespace ps4rl;

TEST_CASE(parses_elf_header) {
    const auto img = ElfImage::from_bytes(synth::build());
    CHECK_EQ(img.header().type, elf::ET_SCE_DYNEXEC);
    CHECK_EQ(img.header().machine, elf::EM_X86_64);
    CHECK_EQ(img.header().entry, std::uint64_t{0});
    CHECK_EQ(img.header().phnum, std::uint16_t{5});
    CHECK(img.is_ps4_executable());
    CHECK(img.is_relocatable());
    CHECK_EQ(std::string(elf_type_name(img.header().type)), std::string("ET_SCE_DYNEXEC"));
}

TEST_CASE(parses_program_headers) {
    const auto img = ElfImage::from_bytes(synth::build());
    const auto& ph = img.program_headers();
    CHECK_EQ(ph.size(), std::size_t{5});
    CHECK_EQ(ph[0].type, elf::PT_LOAD);
    CHECK(ph[0].is_executable());
    CHECK_EQ(ph[0].offset, std::uint64_t{0x1000});
    CHECK_EQ(ph[1].memsz, std::uint64_t{0x2000});
    CHECK(ph[1].is_writable());
    CHECK_EQ(ph[2].type, elf::PT_SCE_RELRO);
    CHECK(ph[2].is_mapped());
    CHECK(img.find_segment(elf::PT_DYNAMIC) != nullptr);
    CHECK(img.find_segment(elf::PT_SCE_DYNLIBDATA) != nullptr);
    CHECK(img.find_segment(elf::PT_TLS) == nullptr);
    CHECK_EQ(std::string(program_header_type_name(elf::PT_SCE_DYNLIBDATA)),
             std::string("PT_SCE_DYNLIBDATA"));

    const auto text = img.segment_data(ph[0]);
    CHECK_EQ(text.size(), std::size_t{0x100});
    CHECK_EQ(int{text[10]}, 0x0F);  // syscall opcode byte
}

TEST_CASE(parses_modules_and_libraries) {
    const auto img = ElfImage::from_bytes(synth::build());
    CHECK_EQ(img.needed_files().size(), std::size_t{1});
    CHECK_EQ(img.needed_files()[0], std::string("libkernel.prx"));

    const auto& mods = img.needed_modules();
    CHECK_EQ(mods.size(), std::size_t{2});
    CHECK_EQ(mods[0].name, std::string("libkernel"));
    CHECK_EQ(mods[0].id, std::uint16_t{1});
    CHECK_EQ(int{mods[0].version_major}, 1);
    CHECK_EQ(int{mods[0].version_minor}, 1);
    CHECK_EQ(mods[1].name, std::string("libSceVideoOut"));
    CHECK_EQ(mods[1].id, std::uint16_t{2});

    const auto& libs = img.imported_libraries();
    CHECK_EQ(libs.size(), std::size_t{2});
    CHECK_EQ(libs[1].name, std::string("libSceVideoOut"));
    CHECK_EQ(libs[1].version, std::uint16_t{1});
}

TEST_CASE(extracts_nid_imports) {
    const auto img = ElfImage::from_bytes(synth::build());
    const auto& imps = img.imports();
    CHECK_EQ(imps.size(), std::size_t{3});  // R_X86_64_RELATIVE (symbol 0) is skipped

    CHECK_EQ(imps[0].nid, std::string("TestNidKern"));
    CHECK_EQ(imps[0].library, std::string("libkernel"));
    CHECK_EQ(imps[0].module, std::string("libkernel"));
    CHECK_EQ(imps[0].reloc_type, elf::R_X86_64_JUMP_SLOT);
    CHECK_EQ(imps[0].reloc_offset, std::uint64_t{0x4010});
    CHECK(imps[0].is_function());

    CHECK_EQ(imps[1].nid, std::string("TestNidVout"));
    CHECK_EQ(imps[1].library, std::string("libSceVideoOut"));
    CHECK_EQ(imps[1].library_id, std::uint16_t{2});

    CHECK_EQ(imps[2].nid, std::string("TestNidData"));
    CHECK_EQ(imps[2].reloc_type, elf::R_X86_64_GLOB_DAT);
    CHECK_EQ(int{imps[2].symbol_type}, int{elf::STT_OBJECT});
    CHECK(!imps[2].is_function());
}

TEST_CASE(handles_elf_without_dynamic_section) {
    synth::Options opt;
    opt.with_dynamic = false;
    const auto img = ElfImage::from_bytes(synth::build(opt));
    CHECK(img.imports().empty());
    CHECK(img.needed_modules().empty());
    CHECK_EQ(img.program_headers().size(), std::size_t{3});
}

TEST_CASE(decodes_sce_base64_ids) {
    CHECK_EQ(decode_sce_base64("A").value(), std::uint64_t{0});
    CHECK_EQ(decode_sce_base64("B").value(), std::uint64_t{1});
    CHECK_EQ(decode_sce_base64("-").value(), std::uint64_t{63});
    CHECK_EQ(decode_sce_base64("BA").value(), std::uint64_t{64});
    CHECK(!decode_sce_base64("").has_value());
    CHECK(!decode_sce_base64("A*").has_value());
}

TEST_CASE(rejects_encrypted_self) {
    std::vector<std::uint8_t> self = {0x4F, 0x15, 0x3D, 0x1D, 0, 0, 0, 0};
    CHECK_THROWS_WITH(ElfImage::from_bytes(self), "SELF");
}

TEST_CASE(rejects_non_elf_and_truncated_input) {
    CHECK_THROWS_WITH(ElfImage::from_bytes({'M', 'Z', 0, 0}), "truncated");
    std::vector<std::uint8_t> not_elf(64, 0);
    CHECK_THROWS_WITH(ElfImage::from_bytes(not_elf), "not an ELF");

    auto bytes = synth::build();
    bytes.resize(0x1080);  // cut through the .text segment
    CHECK_THROWS_WITH(ElfImage::from_bytes(bytes), "out-of-bounds");
}

TEST_CASE(rejects_wrong_machine) {
    auto bytes = synth::build();
    bytes[18] = 0x03;  // EM_386
    bytes[19] = 0x00;
    CHECK_THROWS_WITH(ElfImage::from_bytes(bytes), "e_machine");
}

TEST_CASE(rejects_symbol_index_out_of_range) {
    auto bytes = synth::build();
    // First JMPREL entry: r_info lives 8 bytes in; bump the symbol index (high dword).
    const auto img = ElfImage::from_bytes(bytes);
    const auto* dynlib = img.find_segment(elf::PT_SCE_DYNLIBDATA);
    CHECK(dynlib != nullptr);
    // jmprel_rel = align8(strtab) + 4 * 24; locate it by scanning for JUMP_SLOT (type 7, sym 1).
    bool patched = false;
    for (std::size_t at = dynlib->offset; at + 8 <= bytes.size(); at += 8) {
        if (bytes[at] == 7 && bytes[at + 4] == 1 && bytes[at + 1] == 0 && bytes[at + 5] == 0) {
            bytes[at + 4] = 99;
            patched = true;
            break;
        }
    }
    CHECK(patched);
    CHECK_THROWS_WITH(ElfImage::from_bytes(bytes), "beyond symbol table");
}

TEST_CASE(parses_prx_exports_module_info_and_init) {
    const auto img = ElfImage::from_bytes(synth::build_prx());
    CHECK_EQ(img.header().type, elf::ET_SCE_DYNAMIC);
    CHECK(img.is_relocatable());
    CHECK(img.module_info().has_value());
    CHECK_EQ(img.module_info()->name, std::string("libSceVideoOut"));
    CHECK_EQ(img.soname(), std::string("libSceVideoOut.prx"));
    CHECK(img.init_info().init.has_value());
    CHECK_EQ(*img.init_info().init, synth::kPrxInit);
    CHECK_EQ(img.exported_libraries().size(), std::size_t{1});
    CHECK_EQ(img.exported_libraries()[0].name, std::string("libSceVideoOut"));

    CHECK_EQ(img.exports().size(), std::size_t{2});
    const auto& vout = img.exports()[0];
    CHECK_EQ(vout.nid, std::string("TestNidVout"));
    CHECK_EQ(vout.library, std::string("libSceVideoOut"));
    CHECK_EQ(vout.value, synth::kPrxFunc);
    CHECK_EQ(int{vout.type}, int{elf::STT_FUNC});
    CHECK_EQ(int{img.exports()[1].type}, int{elf::STT_TLS});
    CHECK_EQ(img.exports()[1].value, std::uint64_t{8});

    // Imports: the strong function and the weak reference; the local section symbol used by
    // DTPMOD64 is not an import even though it carries SHN_UNDEF.
    CHECK_EQ(img.imports().size(), std::size_t{2});
    CHECK_EQ(img.imports()[0].nid, std::string("TestNidKern"));
    CHECK(!img.imports()[0].weak);
    CHECK_EQ(img.imports()[1].nid, std::string("TestNidWeak"));
    CHECK(img.imports()[1].weak);
    bool saw_local_dtpmod = false;
    for (const auto& rel : img.relocations()) {
        if (rel.type == elf::R_X86_64_DTPMOD64) saw_local_dtpmod = rel.symbol_defined && rel.import_index < 0;
    }
    CHECK(saw_local_dtpmod);
}

namespace {
/// Overwrites a string in the synthetic PRX's string table (same length, NUL padded).
void rename_symbol(std::vector<std::uint8_t>& bytes, const std::string& from, const std::string& to) {
    CHECK(to.size() <= from.size());
    const auto it = std::search(bytes.begin(), bytes.end(), from.begin(), from.end());
    CHECK(it != bytes.end());
    if (it == bytes.end() || to.size() > from.size()) return;
    std::fill(it, it + static_cast<std::ptrdiff_t>(from.size()), 0);
    std::copy(to.begin(), to.end(), it);
}
}  // namespace

TEST_CASE(weak_plain_named_imports_are_kept_unresolvable) {
    // Bundled modules (Bloodborne's Fios2, Face, ...) carry a weak JUMP_SLOT reference named
    // plainly "module_stop": never resolvable by NID, so it binds to 0.
    auto bytes = synth::build_prx();
    rename_symbol(bytes, "TestNidWeak#B#B", "module_stop");
    const auto img = ElfImage::from_bytes(bytes);
    CHECK_EQ(img.imports().size(), std::size_t{2});
    const auto& plain = img.imports()[1];
    CHECK(plain.plain_name && plain.weak);
    CHECK_EQ(plain.nid, std::string("module_stop"));
    CHECK(plain.library.empty() && plain.module.empty());
    CHECK(!img.imports()[0].plain_name);

    // A strong reference must still be a NID.
    auto strong = synth::build_prx();
    rename_symbol(strong, "TestNidKern#B#B", "plain_func");
    CHECK_THROWS_WITH(ElfImage::from_bytes(strong), "not in NID#lib#mod form");
}

TEST_CASE(executables_have_no_exports) {
    const auto img = ElfImage::from_bytes(synth::build());
    CHECK(img.exports().empty());
    CHECK(!img.module_info().has_value());
    CHECK(!img.init_info().init.has_value());
}

TEST_CASE(missing_file_is_an_elf_error) {
    CHECK_THROWS_WITH(ElfImage::from_file("definitely/not/here/eboot.elf"), "cannot open");
}

int main() { return tf::run_all(); }
