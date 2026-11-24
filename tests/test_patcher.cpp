#include <cstdint>
#include <vector>

#include "elf_parser.hpp"
#include "patcher.hpp"
#include "synthetic_elf.hpp"
#include "test_framework.hpp"

using namespace ps4rl;

TEST_CASE(finds_syscall_and_fs_loads_in_image) {
    const auto img = ElfImage::from_bytes(synth::build());
    const auto sites = scan_image(img);
    CHECK_EQ(sites.size(), std::size_t{3});

    CHECK(sites[0].kind == PatchKind::Syscall);
    CHECK_EQ(sites[0].vaddr, std::uint64_t{0x0A});
    CHECK_EQ(sites[0].file_offset, std::uint64_t{0x100A});
    CHECK_EQ(int{sites[0].length}, 2);

    CHECK(sites[1].kind == PatchKind::FsTlsLoad);
    CHECK_EQ(sites[1].vaddr, std::uint64_t{0x0C});
    CHECK_EQ(int{sites[1].length}, 9);
    CHECK_EQ(int{sites[1].dest_reg}, 0);  // rax
    CHECK_EQ(sites[1].displacement, 0);

    CHECK(sites[2].kind == PatchKind::FsTlsLoad);
    CHECK_EQ(sites[2].vaddr, std::uint64_t{0x15});
    CHECK_EQ(int{sites[2].dest_reg}, 11);  // r11 via REX.R
    CHECK_EQ(sites[2].displacement, 0x10);
}

TEST_CASE(uses_absolute_vaddrs_for_sce_exec) {
    synth::Options opt;
    opt.e_type = elf::ET_SCE_EXEC;
    opt.vaddr_base = 0x400000;
    const auto sites = scan_image(ElfImage::from_bytes(synth::build(opt)));
    CHECK_EQ(sites.size(), std::size_t{3});
    CHECK_EQ(sites[0].vaddr, std::uint64_t{0x40000A});
}

TEST_CASE(ignores_truncated_patterns) {
    const std::vector<std::uint8_t> code = {0x90, 0x0F, 0x64, 0x48, 0x8B, 0x04, 0x25, 0x00};
    CHECK(scan_code(code, 0, 0).empty());
}

TEST_CASE(ignores_non_tls_fs_forms) {
    // 64 8B 04 25 ... is a 32-bit load (no REX.W): not the TCB pointer read we rewrite.
    const std::vector<std::uint8_t> code = {0x64, 0x8B, 0x04, 0x25, 0, 0, 0, 0};
    CHECK(scan_code(code, 0, 0).empty());
}

TEST_CASE(rewrite_fails_loudly) {
    const auto img = ElfImage::from_bytes(synth::build());
    const auto sites = scan_image(img);
    CHECK_THROWS_WITH(rewrite_patch_sites(img, sites), "UNIMPLEMENTED: relinker::rewrite_patch_sites");
}

int main() { return tf::run_all(); }
