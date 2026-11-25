// SELF unwrapping (relinker/self_file.hpp), on synthetic containers only.

#include <cstdint>
#include <vector>

#include "elf_parser.hpp"
#include "patcher.hpp"
#include "self_file.hpp"
#include "synthetic_elf.hpp"
#include "synthetic_self.hpp"
#include "test_framework.hpp"

using namespace ps4rl;

TEST_CASE(unwraps_plain_self_back_to_the_original_elf) {
    const auto elf = synth::build();
    const auto self = synth_self::wrap(elf);
    CHECK(is_self(self));
    CHECK(!is_self(elf));

    SelfInfo info;
    const auto out = unwrap_self(self, &info);
    CHECK(out == elf);  // byte-identical: header, program headers, every segment
    CHECK(info.warnings.empty());
    CHECK_EQ(info.entries.size(), std::size_t{6});  // metadata + 5 segments
    CHECK(!info.entries[0].has_segment_data());
    CHECK(info.entries[1].has_segment_data());
    CHECK_EQ(info.entries[1].segment_index(), 0u);
}

TEST_CASE(elf_image_accepts_a_self_transparently) {
    const auto direct = ElfImage::from_bytes(synth::build());
    const auto wrapped = ElfImage::from_bytes(synth_self::wrap(synth::build()));
    CHECK(wrapped.from_self());
    CHECK(!direct.from_self());
    CHECK_EQ(wrapped.imports().size(), direct.imports().size());
    CHECK_EQ(wrapped.relocations().size(), direct.relocations().size());
    CHECK_EQ(scan_image(wrapped).size(), scan_image(direct).size());
}

TEST_CASE(refuses_encrypted_segments) {
    synth_self::Options o;
    o.encrypt_first = true;
    CHECK_THROWS_WITH(ElfImage::from_bytes(synth_self::wrap(synth::build(), o)),
                      "is encrypted; ps4-relinker does not decrypt");
}

TEST_CASE(refuses_compressed_segments) {
    synth_self::Options o;
    o.compress_first = true;
    CHECK_THROWS_WITH(unwrap_self(synth_self::wrap(synth::build(), o)), "compressed");
}

TEST_CASE(refuses_selfs_missing_segments_needed_to_run) {
    synth_self::Options o;
    o.drop_type = elf::PT_SCE_DYNLIBDATA;
    CHECK_THROWS_WITH(unwrap_self(synth_self::wrap(synth::build(), o)),
                      "SELF has no data for PT_SCE_DYNLIBDATA");
}

TEST_CASE(refuses_inconsistent_or_truncated_selfs) {
    synth_self::Options o;
    o.wrong_size_first = true;
    CHECK_THROWS_WITH(unwrap_self(synth_self::wrap(synth::build(), o)), "but program header 0 has p_filesz");

    std::vector<std::uint8_t> header_only(0x20, 0);
    header_only[0] = 0x4F; header_only[1] = 0x15; header_only[2] = 0x3D; header_only[3] = 0x1D;
    header_only[0x18] = 3;  // claims 3 entries, has none
    CHECK_THROWS_WITH(unwrap_self(header_only), "SELF: truncated entry");

    auto bad = synth_self::wrap(synth::build());
    bad[0x20 + 0x20 * 6] = 0;  // corrupt the embedded ELF magic
    CHECK_THROWS_WITH(unwrap_self(bad), "no embedded ELF header");
}

int main() { return tf::run_all(); }
