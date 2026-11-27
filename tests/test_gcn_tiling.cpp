// Tests for GFX7 surface tiling (libSceGnmDriver, include/ps4/gcn_tiling.h): every worked
// example of docs/gpu/tiling.md section 14 (illustrative configurations, not PS4 values).

#include <cstdint>
#include <set>
#include <stdexcept>
#include <vector>

#include "ps4/gcn_tiling.h"
#include "test_framework.hpp"

namespace t = ps4::gcn::tiling;

namespace {

// 14.1 configuration E1.
t::Params e1(uint32_t array_mode, t::Micro micro, uint32_t E = 4) {
    t::Params p;
    p.array_mode = array_mode;
    p.micro = micro;
    p.element_bytes = E;
    p.pitch = 256;
    p.height = 128;
    p.pipe_interleave = 256;
    p.pipe_config = 12;  // P8_32x32_16x16
    p.banks = 16;
    p.bank_width = 1;
    p.bank_height = 1;
    p.aspect = 2;
    p.tile_split = 1024;
    return p;
}

}  // namespace

TEST_CASE(tiling_e1_2d_thin_thin_and_display) {
    const auto thin = e1(4, t::Micro::Thin), disp = e1(4, t::Micro::Display);
    struct Row { uint32_t x, y, z; uint64_t thin, display; };
    const Row rows[] = {{0, 0, 0, 0, 0},           {1, 0, 0, 4, 4},          {0, 1, 0, 8, 16},
                        {8, 0, 0, 256, 256},       {0, 8, 0, 16640, 16640},  {13, 5, 0, 460, 436},
                        {100, 70, 0, 70880, 70880}, {255, 127, 0, 127484, 127484}, {13, 5, 1, 145868, 145844},
                        {13, 5, 2, 291276, 291252}};
    for (const Row& r : rows) {
        CHECK_EQ(t::offset(thin, r.x, r.y, r.z), r.thin);  // offset
        CHECK_EQ(t::offset(disp, r.x, r.y, r.z), r.display);
    }
    CHECK_EQ(t::offset(e1(4, t::Micro::Thin, 1), 13, 5), 307u);
    CHECK_EQ(t::offset(e1(4, t::Micro::Thin, 1), 100, 70), 5304u);
    CHECK_EQ(t::offset(e1(4, t::Micro::Thin, 16), 13, 5), 98608u);
    CHECK_EQ(t::offset(e1(4, t::Micro::Thin, 16), 100, 70), 365696u);
}

TEST_CASE(tiling_e1_3d_thick_prt) {
    const uint64_t thin3d[] = {460, 131788, 264140, 395468};
    for (uint32_t z = 0; z < 4; ++z) CHECK_EQ(t::offset(e1(12, t::Micro::Thin), 13, 5, z), thin3d[z]);
    const auto thick = e1(7, t::Micro::Thick);
    CHECK_EQ(t::offset(thick, 13, 5, 0), 98572u);
    CHECK_EQ(t::offset(thick, 13, 5, 1), 98604u);
    CHECK_EQ(t::offset(thick, 13, 5, 4), 637196u);
    CHECK_EQ(t::offset(thick, 100, 70, 5), 896096u);
    const auto prt = e1(5, t::Micro::Thin);
    CHECK_EQ(t::offset(prt, 13, 5, 0), 460u);
    CHECK_EQ(t::offset(prt, 141, 5, 0), 33228u);
    CHECK_EQ(t::offset(prt, 13, 69, 0), 65996u);
    CHECK_EQ(t::offset(prt, 13, 5, 1), 131532u);
    CHECK_EQ(t::thickness(8), 8u);  // thickness
    CHECK_EQ(t::pipes(12), 8u);     // pipes
    CHECK_THROWS_WITH(t::pipes(3), "unused");
}

TEST_CASE(tiling_e1_msaa_depth_swizzle) {
    auto msaa = e1(4, t::Micro::Thin);
    msaa.samples = 8;
    CHECK_EQ(t::offset(msaa, 13, 5, 0, 0), 460u);
    CHECK_EQ(t::offset(msaa, 13, 5, 0, 3), 98764u);
    CHECK_EQ(t::offset(msaa, 13, 5, 0, 4), 543180u);
    CHECK_EQ(t::offset(msaa, 13, 5, 0, 7), 641484u);
    auto depth = e1(4, t::Micro::Depth);
    depth.samples = 4;
    depth.tile_split = 512;
    const uint64_t depth_offsets[] = {313648, 313652, 313656, 313660};
    for (uint32_t s = 0; s < 4; ++s) CHECK_EQ(t::offset(depth, 13, 5, 0, s), depth_offsets[s]);
    auto sw = e1(4, t::Micro::Thin);
    sw.pipe_swizzle = 3;
    sw.bank_swizzle = 5;
    CHECK_EQ(t::offset(sw, 0, 0), 11008u);
    CHECK_EQ(t::offset(sw, 13, 5), 10956u);
}

TEST_CASE(tiling_e2_e3) {
    t::Params e2;
    e2.array_mode = 4;
    e2.micro = t::Micro::Thin;
    e2.element_bytes = 2;
    e2.pitch = 128;
    e2.height = 128;
    e2.pipe_config = 5;
    e2.banks = 8;
    e2.bank_width = 1;
    e2.bank_height = 2;
    e2.aspect = 1;
    e2.tile_split = 512;
    CHECK_EQ(t::offset(e2, 0, 0), 0u);
    CHECK_EQ(t::offset(e2, 13, 5), 358u);
    CHECK_EQ(t::offset(e2, 40, 17), 14084u);
    CHECK_EQ(t::offset(e2, 127, 127), 31230u);
    t::Params e3 = e2;
    e3.element_bytes = 4;
    e3.pitch = 256;
    e3.height = 64;
    e3.pipe_config = 7;
    e3.bank_height = 1;
    e3.aspect = 2;
    e3.tile_split = 1024;
    CHECK_EQ(t::offset(e3, 8, 0), 256u);
    CHECK_EQ(t::offset(e3, 16, 0), 1024u);
    CHECK_EQ(t::offset(e3, 40, 0), 512u);  // the 8.6 step 3 term
}

TEST_CASE(tiling_1d_and_linear) {
    struct Row { uint32_t E; t::Micro micro; uint64_t v[6]; };
    const Row rows[] = {{1, t::Micro::Display, {1, 16, 51, 117, 1023, 1141}}, {1, t::Micro::Thin, {1, 2, 39, 115, 1023, 1139}},
                        {1, t::Micro::Rotated, {16, 1, 29, 117, 1023, 1141}}, {4, t::Micro::Display, {4, 16, 156, 436, 4092, 4532}},
                        {4, t::Micro::Thin, {4, 8, 156, 460, 4092, 4556}},    {4, t::Micro::Rotated, {16, 4, 116, 436, 4092, 4532}},
                        {16, t::Micro::Display, {32, 16, 624, 1712, 16368, 18096}},
                        {16, t::Micro::Thin, {16, 32, 624, 1840, 16368, 18224}}};
    const uint32_t pts[6][3] = {{1, 0, 0}, {0, 1, 0}, {3, 5, 0}, {13, 5, 0}, {63, 15, 0}, {13, 5, 1}};
    for (const Row& r : rows) {
        t::Params p;
        p.array_mode = 2;
        p.micro = r.micro;
        p.element_bytes = r.E;
        p.pitch = 64;
        p.height = 16;
        for (int i = 0; i < 6; ++i) CHECK_EQ(t::offset(p, pts[i][0], pts[i][1], pts[i][2]), r.v[i]);
    }
    t::Params thick;
    thick.array_mode = 3;
    thick.micro = t::Micro::Thick;
    thick.element_bytes = 4;
    thick.pitch = 32;
    thick.height = 16;
    CHECK_EQ(t::offset(thick, 1, 0, 0), 4u);
    CHECK_EQ(t::offset(thick, 0, 0, 1), 32u);
    CHECK_EQ(t::offset(thick, 3, 5, 2), 668u);
    CHECK_EQ(t::offset(thick, 13, 5, 6), 10124u);
    t::Params linear;
    linear.array_mode = 1;
    linear.element_bytes = 4;
    linear.pitch = 64;
    linear.height = 16;
    linear.slices = 2;
    CHECK_EQ(t::offset(linear, 0, 0, 0), 0u);
    CHECK_EQ(t::offset(linear, 5, 3, 0), 788u);
    CHECK_EQ(t::offset(linear, 63, 15, 1), 8188u);
    t::Params rot16 = linear;
    rot16.array_mode = 2;
    rot16.micro = t::Micro::Rotated;
    rot16.element_bytes = 16;
    CHECK_THROWS_WITH(t::offset(rot16, 0, 0), "16-byte");
}

TEST_CASE(tiling_surface_and_detile_are_one_to_one) {
    t::Config c;
    c.pipe_interleave = 256;
    c.row_size = 4096;
    c.tiles[14] = {4, 12, 0, t::Micro::Thin, 2};  // 2D thin, P8_32x32_16x16, sample split 4
    for (auto& m : c.macros) m = {1, 1, 2, 16};
    const auto p = t::surface(c, 14, 4, 256, 128, 0);  // surface: reproduces E1
    CHECK_EQ(p.tile_split, 1024u);
    CHECK_EQ(t::offset(p, 13, 5, 1), 145868u);
    // Every element maps to its own 4 bytes: detile a surface whose elements hold their index.
    const uint64_t bytes = t::surface_bytes(p);  // surface_bytes
    std::vector<uint8_t> tiled(bytes);
    std::set<uint64_t> seen;
    for (uint32_t y = 0; y < 128; ++y) {
        for (uint32_t x = 0; x < 256; ++x) {
            const uint64_t o = t::offset(p, x, y);
            CHECK(seen.insert(o).second);
            const uint32_t v = y * 256 + x;
            for (int k = 0; k < 4; ++k) tiled[o + k] = static_cast<uint8_t>(v >> (8 * k));
        }
    }
    std::vector<uint8_t> linear;
    t::detile(p, tiled.data(), tiled.size(), 256, 128, linear);  // detile
    bool ok = true;
    for (uint32_t i = 0; i < 256 * 128; ++i) {
        uint32_t v = 0;
        for (int k = 0; k < 4; ++k) v |= uint32_t{linear[i * 4 + k]} << (8 * k);
        ok = ok && v == i;
    }
    CHECK(ok);
    CHECK_THROWS_WITH(t::detile(p, tiled.data(), 16, 256, 128, linear), "outside");
}

TEST_CASE(mip_levels_of_1d_tiled_chains_follow_one_another) {
    // A 256 x 512 BC1 texture (8-byte blocks): 64 x 128 blocks, then 32 x 64, 16 x 32, 8 x 16,
    // each right after the one before; from 4 x 8 blocks on a level is one 8 x 8 micro tile.
    const auto bc1 = t::mip_chain_1d(256, 512, 256, 4, 8, 6);  // mip_chain_1d
    CHECK_EQ(bc1.size(), std::size_t{6});
    CHECK_EQ(bc1[0].offset, 0u);
    CHECK_EQ(bc1[1].offset, 0x10000u);
    CHECK_EQ(bc1[2].offset, 0x14000u);
    CHECK_EQ(bc1[3].offset, 0x15000u);
    CHECK_EQ(bc1[4].offset, 0x15400u);
    CHECK_EQ(bc1[5].offset, 0x15600u);
    CHECK_EQ(bc1[1].width, 32u);
    CHECK_EQ(bc1[1].height, 64u);
    CHECK_EQ(bc1[4].width, 4u);
    CHECK_EQ(bc1[4].pitch, 8u);
    CHECK_EQ(bc1[4].rows, 8u);
    // 256 x 64 BC3 (16-byte blocks) with levels 0..8: 28672 bytes, the test title's spacing
    // of such textures. The last levels are single blocks, a micro tile each.
    const auto bc3 = t::mip_chain_1d(256, 64, 256, 4, 16, 9);
    CHECK_EQ(bc3[8].offset + uint64_t{bc3[8].pitch} * bc3[8].rows * 16, 28672u);
    CHECK_EQ(bc3[8].width, 1u);
    CHECK_EQ(bc3[8].height, 1u);
    // Uncompressed texels, a pitch wider than the image on level 0 only.
    const auto rgba = t::mip_chain_1d(60, 64, 64, 1, 4, 3);
    CHECK_EQ(rgba[0].pitch, 64u);
    CHECK_EQ(rgba[1].offset, uint64_t{64} * 64 * 4);
    CHECK_EQ(rgba[1].width, 30u);
    CHECK_EQ(rgba[1].pitch, 32u);
    CHECK_THROWS_WITH(t::mip_chain_1d(0, 64, 64, 1, 4, 3), "empty");
}

TEST_CASE(uniform_memory_is_one_element_repeated) {
    // Any tile mode gives the same image for it, so it needs no layout.
    std::vector<uint8_t> zeros(4096, 0);
    CHECK(t::uniform(zeros.data(), zeros.size(), 1));
    CHECK(t::uniform(zeros.data(), zeros.size(), 16));
    zeros[4095] = 1;  // one byte differs, at the very end
    CHECK(!t::uniform(zeros.data(), zeros.size(), 1));
    CHECK(!t::uniform(zeros.data(), zeros.size(), 16));
    // Four-byte elements 01 02 03 04 repeated: uniform as dwords, not as bytes or words.
    std::vector<uint8_t> texels(4096);
    for (std::size_t i = 0; i < texels.size(); ++i) texels[i] = static_cast<uint8_t>(i % 4 + 1);
    CHECK(t::uniform(texels.data(), texels.size(), 4));
    CHECK(t::uniform(texels.data(), texels.size(), 8));
    CHECK(!t::uniform(texels.data(), texels.size(), 1));
    CHECK(!t::uniform(texels.data(), texels.size(), 2));
    texels[2048] = 9;  // the first byte of an element in the middle
    CHECK(!t::uniform(texels.data(), texels.size(), 4));
    CHECK(t::uniform(texels.data(), 4, 4));  // a single element
    CHECK_THROWS_WITH(t::uniform(texels.data(), 4, 0), "0 bytes");
}

int main() { return tf::run_all(); }
