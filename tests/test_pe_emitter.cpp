#include <cstdint>
#include <string>
#include <vector>

#include "elf_parser.hpp"
#include "pe_emitter.hpp"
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
    CHECK(!native_dll_for_module("libSceNpTrophy").has_value());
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
    const auto dll_chars = le(h, oh + 70, 2);
    CHECK((dll_chars & pe::IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE) == 0);
    CHECK((dll_chars & pe::IMAGE_DLLCHARACTERISTICS_HIGH_ENTROPY_VA) == 0);
    CHECK((dll_chars & pe::IMAGE_DLLCHARACTERISTICS_NX_COMPAT) != 0);

    const std::size_t sh = oh + pe::OPTIONAL_HEADER64_SIZE;
    CHECK_EQ(std::string(reinterpret_cast<const char*>(&h[sh + pe::SECTION_HEADER_SIZE]), 5),
             std::string(".text"));
}

TEST_CASE(emit_fails_loudly) {
    const auto img = ElfImage::from_bytes(synth::build());
    CHECK_THROWS_WITH(PeEmitter().emit(img, "out.exe"), "UNIMPLEMENTED: relinker::PeEmitter::emit");
}

int main() { return tf::run_all(); }
