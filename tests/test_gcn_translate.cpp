// Tests for the GCN -> SPIR-V translator (libSceGnmDriver, include/ps4/gcn_translate.h).
//
// The programs are synthetic, shaped like a title's loading screen: a vertex shader fetching
// position and texture coordinate from a vertex buffer, a pixel shader writing a colour from a
// constant buffer and one sampling a texture. Every result is checked with spirv-val (Vulkan
// SDK) when it is installed.

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "ps4/gcn.h"
#include "ps4/gcn_translate.h"
#include "spirv_validate.hpp"
#include "test_framework.hpp"

namespace gcn = ps4::gcn;

namespace {

constexpr uint32_t kEndpgm = 0xBF810000u;
uint32_t sop1(uint32_t op, uint32_t sdst, uint32_t ssrc0) { return (0x17Du << 23) | (sdst << 16) | (op << 8) | ssrc0; }
uint32_t sopp(uint32_t op, uint16_t imm) { return (0x17Fu << 23) | (op << 16) | imm; }
uint32_t smrd(uint32_t op, uint32_t sdst, uint32_t sbase_pair, uint32_t offset) {
    return (0x18u << 27) | (op << 22) | (sdst << 15) | (sbase_pair << 9) | (1u << 8) | offset;
}
uint32_t vop1(uint32_t op, uint32_t vdst, uint32_t src0) { return (0x3Fu << 25) | (vdst << 17) | (op << 9) | src0; }
uint32_t vop2(uint32_t op, uint32_t vdst, uint32_t src0, uint32_t vsrc1) { return (op << 25) | (vdst << 17) | (vsrc1 << 9) | src0; }
uint32_t vintrp(uint32_t op, uint32_t vdst, uint32_t vsrc, uint32_t attr, uint32_t chan) {
    return (0x32u << 26) | (vdst << 18) | (op << 16) | (attr << 10) | (chan << 8) | vsrc;
}
// tbuffer_load_format_<n> vdata, vaddr(index), s[srsrc], 0 idxen, format 32_32_32_32 float
std::vector<uint32_t> tbuffer_load(uint32_t op, uint32_t vdata, uint32_t vaddr, uint32_t srsrc_quad) {
    return {(0x3Au << 26) | (7u << 23) | (14u << 19) | (op << 16) | (1u << 13), (128u << 24) | (srsrc_quad << 16) | (vdata << 8) | vaddr};
}
std::vector<uint32_t> exp(uint32_t target, uint32_t en, bool compr, bool done, std::vector<uint32_t> v) {
    v.resize(4, 0);
    return {(0x3Eu << 26) | (1u << 12) | (done ? 1u << 11 : 0u) | (compr ? 1u << 10 : 0u) | (target << 4) | en,
            (v[3] << 24) | (v[2] << 16) | (v[1] << 8) | v[0]};
}

gcn::Translation translate_words(const std::vector<uint32_t>& words, gcn::ShaderKind kind) {
    gcn::TranslateOptions o;
    o.kind = kind;
    return gcn::translate(gcn::decode_program(words.data(), words.size()), o);
}

void append(std::vector<uint32_t>& v, const std::vector<uint32_t>& w) { v.insert(v.end(), w.begin(), w.end()); }

void check_valid(const gcn::Translation& t, const char* tag) {
    if (!spirv_test::validator_available()) return;
    const std::string message = spirv_test::validate(t.spirv, tag);
    if (!message.empty()) std::fprintf(stderr, "%s\n", message.c_str());
    CHECK_EQ(message, std::string());
}

}  // namespace

TEST_CASE(translate_vertex_shader_fetching_and_exporting) {
    std::vector<uint32_t> w = {sop1(3, 107, 255), 0xB,  // s_mov_b32 vcc_hi, 0xb (toolchain marker)
                               sopp(22, 0)};           // s_ttracedata
    append(w, tbuffer_load(3, 1, 0, 0));               // v[1:4] = position (index v0, V# s[0:3])
    // v_sad_u32 v0, 4, 0, v0  (index + 4)
    w.push_back((0x34u << 26) | (349u << 17) | 0u);
    w.push_back(((256u + 0) << 18) | (128u << 9) | 132u);
    append(w, tbuffer_load(1, 5, 0, 0));                // v[5:6] = texture coordinate
    w.push_back(vop1(1, 0, 128));                       // v_mov_b32 v0, 0
    w.push_back(vop1(53, 7, 240));                      // v_sin_f32 v7, 0.5 (half a turn)
    w.push_back(sopp(12, 0x0F70));                      // s_waitcnt
    append(w, exp(12, 0xF, false, true, {1, 2, 3, 4})); // exp pos0
    append(w, exp(32, 0xF, false, false, {5, 6, 0, 0}));// exp param0
    w.push_back(kEndpgm);
    const auto t = translate_words(w, gcn::ShaderKind::Vertex);  // translate
    CHECK_EQ(t.param_exports, 1u);
    CHECK_EQ(t.bindings.size(), 2u);  // user data + the vertex buffer
    CHECK(t.bindings[0].kind == gcn::ShaderBinding::Kind::UserData);
    CHECK(t.bindings[1].kind == gcn::ShaderBinding::Kind::Buffer);
    CHECK_EQ(t.bindings[1].sgpr, 0u);
    check_valid(t, "vs_fetch");
}

TEST_CASE(translate_pixel_shader_with_constant_colour) {
    const std::vector<uint32_t> w = {
        sop1(3, 107, 255), 0x7,
        smrd(10, 0, 0, 0),                // s_buffer_load_dwordx4 s[0:3], s[0:3], 0
        sopp(12, 0x7F),
        vop1(1, 1, 1), vop1(1, 0, 3),     // v_mov_b32 v1, s1 / v0, s3
        vop2(47, 1, 0, 1), vop2(47, 0, 2, 0),  // v_cvt_pkrtz_f16_f32 v1, s0, v1 / v0, s2, v0
        exp(0, 0xF, true, true, {1, 0, 0, 0})[0], exp(0, 0xF, true, true, {1, 0, 0, 0})[1],
        kEndpgm};
    const auto t = translate_words(w, gcn::ShaderKind::Pixel);
    CHECK_EQ(t.colour_targets, 1u);
    CHECK_EQ(t.bindings.size(), 2u);  // user data + the constant buffer
    check_valid(t, "ps_constant");
}

TEST_CASE(translate_pixel_shader_sampling_a_texture) {
    std::vector<uint32_t> w = {
        sop1(3, 107, 255), 0xC,
        sop1(3, 124, 12),                 // s_mov_b32 m0, s12
        sop1(4, 106, 126),                // s_mov_b64 vcc, exec
        sop1(10, 126, 126),               // s_wqm_b64 exec, exec
        vintrp(0, 2, 0, 0, 0), vintrp(1, 2, 1, 0, 0),  // v2 = attr0.x
        vintrp(0, 3, 0, 0, 1), vintrp(1, 3, 1, 0, 1),  // v3 = attr0.y
        // image_sample v[0:3], v[2:3], s[0:7], s[8:11] dmask:0xf
        (0x3Cu << 26) | (32u << 18) | (0xFu << 8), (2u << 21) | (0u << 16) | (0u << 8) | 2u,
        sopp(12, 0x0F70),
        vop2(47, 0, 256 + 0, 1), vop2(47, 1, 256 + 2, 3),
        sop1(4, 14, 126),                 // s_mov_b64 s[14:15], exec (saved in SGPRs too)
        sop1(4, 126, 14),                 // s_mov_b64 exec, s[14:15]
        sop1(4, 126, 106),                // s_mov_b64 exec, vcc
    };
    append(w, exp(0, 0xF, true, true, {0, 1}));
    w.push_back(kEndpgm);
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Pixel;
    o.ps_input_location[0] = 3;  // SPI_PS_INPUT_CNTL_0 maps attr0 to the vertex shader's param 3
    const auto t = gcn::translate(gcn::decode_program(w.data(), w.size()), o);
    CHECK_EQ(t.inputs_read, 1u);
    CHECK_EQ(t.bindings.size(), 3u);  // user data, image, sampler
    CHECK(t.bindings[1].kind == gcn::ShaderBinding::Kind::Image);
    CHECK_EQ(t.bindings[2].sgpr, 8u);
    check_valid(t, "ps_texture");
}

TEST_CASE(translation_names_what_it_cannot_do_yet) {
    // A branch.
    const std::vector<uint32_t> branch = {sopp(2, 1), kEndpgm, kEndpgm};
    CHECK_THROWS_WITH(translate_words(branch, gcn::ShaderKind::Vertex), "S_BRANCH is not translated yet");
    // A vector compare (per-lane masks).
    const std::vector<uint32_t> cmp = {(0x3Eu << 25) | (0x81u << 17) | (0u << 9) | 128u, kEndpgm};
    CHECK_THROWS_WITH(translate_words(cmp, gcn::ShaderKind::Vertex), "V_CMP_LT_I32");
    // A descriptor the shader computed itself.
    const std::vector<uint32_t> computed = {sop1(3, 0, 128), smrd(8, 4, 0, 0), kEndpgm};
    CHECK_THROWS_WITH(translate_words(computed, gcn::ShaderKind::Pixel), "computed by the shader");
    // EXEC narrowed to an unknown mask.
    const std::vector<uint32_t> exec = {sop1(4, 126, 0), kEndpgm};
    CHECK_THROWS_WITH(translate_words(exec, gcn::ShaderKind::Pixel), "may clear lanes");
    // A descriptor read through a pointer.
    const std::vector<uint32_t> load = {smrd(2, 4, 0, 0), kEndpgm};
    CHECK_THROWS_WITH(translate_words(load, gcn::ShaderKind::Pixel), "through pointers");
}

int main() { return tf::run_all(); }
