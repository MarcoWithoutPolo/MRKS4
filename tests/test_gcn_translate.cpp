// Tests for the GCN -> SPIR-V translator (libSceGnmDriver, include/ps4/gcn_translate.h).
//
// The programs are synthetic, shaped like a title's loading screen: a vertex shader fetching
// position and texture coordinate from a vertex buffer, a pixel shader writing a colour from a
// constant buffer and one sampling a texture. Every result is checked with spirv-val (Vulkan
// SDK) when it is installed.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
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
uint32_t sop2(uint32_t op, uint32_t sdst, uint32_t s0, uint32_t s1) { return (2u << 30) | (op << 23) | (sdst << 16) | (s1 << 8) | s0; }
uint32_t sopc(uint32_t op, uint32_t s0, uint32_t s1) { return (0x17Eu << 23) | (op << 16) | (s1 << 8) | s0; }
uint32_t sopk(uint32_t op, uint32_t sdst, uint16_t imm) { return (0xBu << 28) | (op << 23) | (sdst << 16) | imm; }
uint32_t vopc(uint32_t op, uint32_t src0, uint32_t vsrc1) { return (0x3Eu << 25) | (op << 17) | (vsrc1 << 9) | src0; }
// A branch at dword `at` to dword `to`: SIMM16 counts dwords after the branch.
uint16_t rel(int at, int to) { return static_cast<uint16_t>(to - (at + 1)); }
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

// MUBUF: op vdata, vaddr, s[4 * srsrc_quad:+3], soffset (128: 0) [idxen] [offen] offset:<offset>
std::vector<uint32_t> mubuf(uint32_t op, uint32_t vdata, uint32_t vaddr, uint32_t srsrc_quad, uint32_t soffset, bool idxen, bool offen,
                            uint32_t offset = 0) {
    return {(0x38u << 26) | (op << 18) | (idxen ? 1u << 13 : 0u) | (offen ? 1u << 12 : 0u) | offset,
            (soffset << 24) | (srsrc_quad << 16) | (vdata << 8) | vaddr};
}
// DS: op vdst, addr, data0 offset:<offset> (offset0 | offset1 << 8 for the *2 forms)
std::vector<uint32_t> ds(uint32_t op, uint32_t vdst, uint32_t addr, uint32_t data0, uint32_t offset = 0) {
    return {(0x36u << 26) | (op << 18) | offset, (vdst << 24) | (data0 << 8) | addr};
}
// Opcodes used below (Sea Islands): SOP2 S_LSHL_B32 30; SOP1 S_AND_SAVEEXEC_B64 36; SOPP
// S_WAITCNT 12; VOP1 V_MOV_B32 1; VOP2 V_MUL_U32_U24 11, V_LSHRREV_B32 22, V_LSHLREV_B32 26,
// V_ADD_I32 37, V_SUB_I32 38; VOPC V_CMP_GT_U32 196; SMRD S_BUFFER_LOAD_DWORDX4 10; MUBUF
// BUFFER_LOAD_FORMAT_X 0, BUFFER_STORE_FORMAT_X 4, BUFFER_STORE_FORMAT_XYZW 7, BUFFER_STORE_DWORD
// 28; DS DS_WRITE_B32 13, DS_READ_B32 54. Operand codes: s<n> n, inline integer k 128 + k,
// 1.0 242, VCC 106, v<n> in a 9-bit source 256 + n.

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
    CHECK_EQ(t.bindings.size(), 2u);  // constants + the vertex buffer
    CHECK(t.bindings[0].kind == gcn::ShaderBinding::Kind::Constants);
    CHECK(t.bindings[1].kind == gcn::ShaderBinding::Kind::Buffer);
    CHECK_EQ(t.bindings[1].sgpr, 0u);
    CHECK(!t.bindings[1].written);  // only read: the renderer may bind a video-memory copy
    CHECK(t.bindings[1].read);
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

    // PS4RL_SHADER_EXPORT: the named program gets an export buffer that registers are written
    // to before the chosen instructions (dword 3: the first v_mov; dword 5: the first convert);
    // another program is translated as before.
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Pixel;
    o.program = 0x1234abcd5678ef00ull;
#ifdef _WIN32
    _putenv_s("PS4RL_SHADER_EXPORT", "1234abcd5678ef00:3/5:v1,s0,s1:4");
#else
    setenv("PS4RL_SHADER_EXPORT", "1234abcd5678ef00:3/5:v1,s0,s1:4", 1);
#endif
    const auto program = gcn::decode_program(w.data(), w.size());
    const auto e = gcn::translate(program, o);
    CHECK_EQ(e.bindings.size(), 3u);
    CHECK(std::any_of(e.bindings.begin(), e.bindings.end(), [](const gcn::ShaderBinding& b) { return b.kind == gcn::ShaderBinding::Kind::Export; }));
    CHECK(e.writes_memory);
    check_valid(e, "ps_export");
    o.program = 0x1111;
    CHECK_EQ(gcn::translate(program, o).bindings.size(), 2u);
    // A vertex shader's registers by vertex index: v1 before the position export (dword 1).
    std::vector<uint32_t> vs{vop1(1, 1, 256 + 0)};  // v_mov_b32 v1, v0
    append(vs, exp(12, 0xF, false, true, {1, 1, 1, 1}));
    vs.push_back(kEndpgm);
    gcn::TranslateOptions ov;
    ov.kind = gcn::ShaderKind::Vertex;
    ov.program = 0x1234abcd5678ef00ull;
#ifdef _WIN32
    _putenv_s("PS4RL_SHADER_EXPORT", "1234abcd5678ef00:1:v1:1");
#else
    setenv("PS4RL_SHADER_EXPORT", "1234abcd5678ef00:1:v1:1", 1);
#endif
    const auto ve = gcn::translate(gcn::decode_program(vs.data(), vs.size()), ov);
    CHECK(std::any_of(ve.bindings.begin(), ve.bindings.end(), [](const gcn::ShaderBinding& b) { return b.kind == gcn::ShaderBinding::Kind::Export; }));
    check_valid(ve, "vs_export");
#ifdef _WIN32
    _putenv_s("PS4RL_SHADER_EXPORT", "");
#else
    unsetenv("PS4RL_SHADER_EXPORT");
#endif
}

TEST_CASE(dual_source_blending_exports_a_second_source) {
    // exp mrt0 and exp mrt1: with target 0 blending a SRC1_* factor, MRT 1 is the second source
    // (location 0, index 1), not a target.
    std::vector<uint32_t> w = {vop1(1, 0, 242), vop1(1, 1, 128)};  // v0 = 1.0, v1 = 0
    append(w, exp(0, 0xF, false, false, {0, 0, 0, 0}));
    append(w, exp(1, 0xF, false, true, {1, 1, 1, 0}));
    w.push_back(kEndpgm);
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Pixel;
    const auto plain = gcn::translate(gcn::decode_program(w.data(), w.size()), o);
    CHECK_EQ(plain.colour_targets, 3u);
    CHECK(!plain.dual_source);
    o.dual_source = true;
    const auto dual = gcn::translate(gcn::decode_program(w.data(), w.size()), o);
    CHECK_EQ(dual.colour_targets, 1u);
    CHECK(dual.dual_source);
    bool index1 = false;  // OpDecorate (71) <id> Index (32) 1
    for (std::size_t i = 5; i + 3 < dual.spirv.size() && (dual.spirv[i] >> 16) != 0; i += dual.spirv[i] >> 16) {
        index1 = index1 || ((dual.spirv[i] & 0xFFFFu) == 71 && dual.spirv[i + 2] == 32 && dual.spirv[i + 3] == 1);
    }
    CHECK(index1);
    check_valid(dual, "ps_dual_source");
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
    // A branch out of the program.
    const std::vector<uint32_t> branch = {sopp(2, 7), kEndpgm};
    CHECK_THROWS_WITH(translate_words(branch, gcn::ShaderKind::Vertex), "ends without S_ENDPGM");  // decode_program reads on
    // A 64-bit float compare: not yet.
    const std::vector<uint32_t> cmp = {vopc(33, 128, 0), kEndpgm};
    CHECK_THROWS_WITH(translate_words(cmp, gcn::ShaderKind::Vertex), "V_CMP_LT_F64");
    // A descriptor the shader computed itself (s_add_u32 s0, s0, 1; a moved constant would be known).
    const std::vector<uint32_t> computed = {sop2(0, 0, 0, 129), smrd(8, 4, 0, 0), kEndpgm};
    CHECK_THROWS_WITH(translate_words(computed, gcn::ShaderKind::Pixel), "computed by the shader");
    // EXEC narrowed to an unknown mask.
    const std::vector<uint32_t> exec = {sop1(4, 126, 0), kEndpgm};
    CHECK_THROWS_WITH(translate_words(exec, gcn::ShaderKind::Pixel), "may clear lanes");
    // A table load through a pointer the shader computed.
    const std::vector<uint32_t> load = {sop2(0, 0, 0, 129), smrd(2, 4, 0, 0), kEndpgm};
    CHECK_THROWS_WITH(translate_words(load, gcn::ShaderKind::Pixel), "pointer in s0 was computed by the shader");
    // A vertex shader calling a fetch shader nobody supplied.
    const std::vector<uint32_t> call = {sop1(33, 0, 0), kEndpgm};
    CHECK_THROWS_WITH(translate_words(call, gcn::ShaderKind::Vertex), "fetch shader not supplied");
}

TEST_CASE(translate_descriptors_loaded_from_tables) {
    // s[0:1] points to a table of pointers; its first entry points to a resource table holding
    // a T# (8 dwords at +16 bytes) and an S# (4 dwords at +48 bytes).
    std::vector<uint32_t> w = {
        smrd(1, 2, 0, 0),    // s_load_dwordx2 s[2:3], s[0:1], 0x0        (pointer from a table)
        smrd(3, 4, 1, 4),    // s_load_dwordx8 s[4:11], s[2:3], 0x4       (T#)
        smrd(2, 12, 1, 12),  // s_load_dwordx4 s[12:15], s[2:3], 0xc      (S#)
        sopp(12, 0x7F),
        vintrp(0, 2, 0, 0, 0), vintrp(1, 2, 1, 0, 0), vintrp(0, 3, 0, 0, 1), vintrp(1, 3, 1, 0, 1),
        (0x3Cu << 26) | (32u << 18) | (0xFu << 8), (3u << 21) | (1u << 16) | (0u << 8) | 2u,  // image_sample s[4:11], s[12:15]
        sopp(12, 0x0F70),
        vop2(47, 0, 256 + 0, 1), vop2(47, 1, 256 + 2, 3)};
    append(w, exp(0, 0xF, true, true, {0, 1}));
    w.push_back(kEndpgm);
    const auto t = translate_words(w, gcn::ShaderKind::Pixel);
    CHECK_EQ(t.loads.size(), 3u);
    CHECK(t.loads[0].address_lo.kind == gcn::DwordSource::Kind::UserData);
    CHECK_EQ(t.loads[0].address_lo.index, 0u);
    CHECK(t.loads[1].address_lo.kind == gcn::DwordSource::Kind::Loaded);  // pointer from the first load
    CHECK_EQ(t.loads[1].address_lo.index, 0u);
    CHECK_EQ(t.loads[1].byte_offset, 16u);
    CHECK_EQ(t.loads[2].first_slot, 10u);
    CHECK_EQ(t.loaded_words, 14u);
    CHECK_EQ(t.bindings.size(), 3u);
    CHECK_EQ(t.bindings[1].descriptor.size(), 8u);
    CHECK_EQ(t.bindings[1].descriptor[0].index, 2u);  // T# word 0 = slot 2
    CHECK_EQ(t.bindings[2].descriptor[3].index, 13u);
    check_valid(t, "ps_tables");
}

TEST_CASE(table_loads_with_an_sgpr_offset_known_at_draw_time) {
    // s_load_dwordx4 s[4:7], s[0:1], s2: the byte offset in user-data s2 is added when the
    // words are read for a draw; one computed by the shader is refused.
    const uint32_t by_sgpr = (0x18u << 27) | (2u << 22) | (4u << 15) | (0u << 9) | 2u;  // IMM clear: SGPR offset
    std::vector<uint32_t> w = {by_sgpr, sopp(12, 0x7F), vop1(1, 0, 4), vop1(1, 1, 7)};  // v_mov_b32 v0, s4; v1, s7
    append(w, exp(0, 0xF, true, true, {0, 1}));
    w.push_back(kEndpgm);
    const auto t = translate_words(w, gcn::ShaderKind::Pixel);
    CHECK_EQ(t.loads.size(), 1u);
    CHECK(t.loads[0].has_offset_source);
    CHECK(t.loads[0].offset_source.kind == gcn::DwordSource::Kind::UserData);
    CHECK_EQ(t.loads[0].offset_source.index, 2u);
    CHECK_EQ(t.loads[0].byte_offset, 0u);
    static const uint32_t table[8] = {10, 11, 12, 13, 14, 15, 16, 17};
    gcn::DrawValues draw;
    draw.user_data[0] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(table));
    draw.user_data[1] = static_cast<uint32_t>(reinterpret_cast<uint64_t>(table) >> 32);
    draw.user_data[2] = 16;  // bytes: words 4..7
    draw.read_memory = [](uint64_t address, uint32_t count, uint32_t* out) {
        std::memcpy(out, reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), count * 4);
        return true;
    };
    std::vector<uint32_t> words;
    CHECK(gcn::evaluate_loads(t, draw, words, nullptr));
    CHECK_EQ(words[0], 14u);
    CHECK_EQ(words[3], 17u);
    draw.user_data[2] = 19;  // an unaligned byte offset: the address is truncated to a dword
    CHECK(gcn::evaluate_loads(t, draw, words, nullptr));
    CHECK_EQ(words[0], 14u);
    draw.user_data[2] = 16;
    check_valid(t, "ps_sgpr_table_offset");
    // Offset 255 with IMM clear: a 32-bit literal offset follows (two dwords). Like the 8-bit
    // immediate it counts dwords: 2 is byte 8.
    const uint32_t by_literal = (0x18u << 27) | (2u << 22) | (4u << 15) | (0u << 9) | 255u;
    std::vector<uint32_t> lw = {by_literal, 2u, sopp(12, 0x7F), vop1(1, 0, 4), vop1(1, 1, 7)};
    append(lw, exp(0, 0xF, true, true, {0, 1}));
    lw.push_back(kEndpgm);
    const auto lp = gcn::decode_program(lw.data(), lw.size());
    CHECK_EQ(lp[0].size, 2u);
    CHECK_EQ(lp[0].literal, 2u);
    const auto lt = translate_words(lw, gcn::ShaderKind::Pixel);
    CHECK(!lt.loads[0].has_offset_source);
    CHECK_EQ(lt.loads[0].byte_offset, 8u);
    CHECK(gcn::evaluate_loads(lt, draw, words, nullptr));
    CHECK_EQ(words[0], 12u);
    check_valid(lt, "ps_literal_table_offset");
    // s_add_u32 s2, s2, 4 first: the offset is the shader's own, so the memory from the
    // pointer on is bound as a window (a made-up V#: the pointer, 1 MiB, uint xyzw) and read at
    // run time; no table load.
    std::vector<uint32_t> c = {sop2(0, 2, 2, 128 + 4)};
    for (std::size_t i = 0; i < w.size(); ++i) c.push_back(w[i]);
    const auto ct = translate_words(c, gcn::ShaderKind::Pixel);
    CHECK_EQ(ct.loads.size(), 0u);
    const auto win = std::find_if(ct.bindings.begin(), ct.bindings.end(), [](const gcn::ShaderBinding& b) { return b.kind == gcn::ShaderBinding::Kind::Buffer; });
    CHECK(win != ct.bindings.end());
    CHECK(win->read);
    CHECK(win->descriptor[0].kind == gcn::DwordSource::Kind::UserData);
    CHECK_EQ(win->descriptor[0].index, 0u);
    CHECK(win->descriptor[2].kind == gcn::DwordSource::Kind::Constant);
    CHECK_EQ(win->descriptor[2].index, gcn::kTableWindowBytes);
    check_valid(ct, "ps_table_window");
}

TEST_CASE(pointers_loaded_from_constant_buffers_are_known_at_draw_time) {
    // s_buffer_load_dwordx2 s[4:5], s[0:3], 0x1 reads a pointer from a constant buffer whose V#
    // is user data s[0:3]; s_load_dwordx4 s[8:11], s[4:5], 0x0 reads through it. Both become
    // table loads evaluated at draw time.
    std::vector<uint32_t> w = {smrd(9, 4, 0, 1), sopp(12, 0x7F), smrd(2, 8, 2, 0), sopp(12, 0x7F),
                               vop1(1, 0, 8), vop1(1, 1, 11)};  // v_mov_b32 v0, s8; v1, s11
    append(w, exp(0, 0xF, true, true, {0, 1}));
    w.push_back(kEndpgm);
    const auto t = translate_words(w, gcn::ShaderKind::Pixel);
    CHECK_EQ(t.loads.size(), 3u);  // the pointer's two words, then the table
    CHECK(t.loads[2].address_lo.kind == gcn::DwordSource::Kind::Loaded);
    static const uint32_t table[4] = {21, 22, 23, 24};
    static uint32_t cbuffer[4] = {};
    cbuffer[1] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(table));
    cbuffer[2] = static_cast<uint32_t>(reinterpret_cast<uint64_t>(table) >> 32);
    gcn::DrawValues draw;
    draw.user_data[0] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cbuffer));
    draw.user_data[1] = static_cast<uint32_t>(reinterpret_cast<uint64_t>(cbuffer) >> 32);
    draw.read_memory = [](uint64_t address, uint32_t count, uint32_t* out) {
        std::memcpy(out, reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), count * 4);
        return true;
    };
    std::vector<uint32_t> words;
    CHECK(gcn::evaluate_loads(t, draw, words, nullptr));
    CHECK_EQ(words[t.loads[2].first_slot], 21u);
    CHECK_EQ(words[t.loads[2].first_slot + 3], 24u);
    check_valid(t, "ps_pointer_from_cbuffer");
}

TEST_CASE(descriptor_bases_are_40_bit_gpu_addresses) {
    // V#: base [47:0] in bytes; bits past 40 are not part of the address.
    CHECK_EQ(gcn::buffer_base(0xedc12000u, 0x7002u | (2u << 16)), 0x2edc12000ull);
    CHECK_EQ(gcn::buffer_base(0x1000u, 0xFFu), 0xFF00001000ull);
    // buffer_word_without_base: the address goes, the stride (word 1's upper half) and the
    // other words stay.
    const uint32_t w0 = 0xedc12000u, w1 = 0x7002u | (24u << 16);
    CHECK_EQ(gcn::buffer_base(gcn::buffer_word_without_base(0, w0), gcn::buffer_word_without_base(1, w1)), 0ull);
    CHECK_EQ(gcn::buffer_word_without_base(1, w1) >> 16, 24u);
    CHECK_EQ(gcn::buffer_word_without_base(2, 0x1234u), 0x1234u);
    CHECK_EQ(gcn::buffer_word_without_base(3, 0xFFFFFFFFu), 0xFFFFFFFFu);
    // Two buffers that differ only in where they are: the same words.
    CHECK_EQ(gcn::buffer_word_without_base(0, 0x1000u), gcn::buffer_word_without_base(0, w0));
    CHECK_EQ(gcn::buffer_word_without_base(1, 0xFFu | (24u << 16)), gcn::buffer_word_without_base(1, w1));
    // T#: base [39:0] in 256-byte units; unit bit 39 (word 1 bit 7) is past 40 address bits.
    CHECK_EQ(gcn::image_base(0x2fcdf00u, 0x80u | (0x3Fu << 20)), 0x2fcdf0000ull);
    CHECK_EQ(gcn::image_base(0xFFFFFFFFu, 0u), 0xFFFFFFFF00ull);
}

TEST_CASE(repeated_table_loads_share_slots) {
    // Compilers reload descriptors: a load of words an earlier load (same pointer) already read
    // reuses its slots, so a shader reloading one table many times fits the 496 slots.
    std::vector<uint32_t> w = {
        smrd(3, 4, 0, 0),    // s_load_dwordx8 s[4:11], s[0:1], 0x0
        smrd(2, 12, 0, 4),   // s_load_dwordx4 s[12:15], s[0:1], 0x4    (inside the first)
        smrd(3, 16, 0, 0),   // s_load_dwordx8 s[16:23], s[0:1], 0x0    (the first again)
        smrd(2, 24, 0, 6),   // s_load_dwordx4 s[24:27], s[0:1], 0x6    (past its end: a new load)
        smrd(2, 28, 1, 0)};  // s_load_dwordx4 s[28:31], s[2:3], 0x0    (another pointer)
    for (int i = 0; i < 70; ++i) w.push_back(smrd(2, 32, 0, 0));  // 280 words without sharing
    w.push_back(sopp(12, 0x7F));
    w.push_back(vop1(1, 0, 12));   // v_mov_b32 v0, s12 (word 4 of the table)
    w.push_back(vop1(1, 1, 18));   // v_mov_b32 v1, s18 (word 2)
    append(w, exp(0, 0xF, false, true, {0, 1, 0, 1}));
    w.push_back(kEndpgm);
    const auto t = translate_words(w, gcn::ShaderKind::Pixel);
    CHECK_EQ(t.loads.size(), 3u);
    CHECK_EQ(t.loaded_words, 16u);
    CHECK_EQ(t.loads[1].byte_offset, 24u);
    CHECK_EQ(t.loads[1].first_slot, 8u);
    CHECK_EQ(t.loads[2].address_lo.index, 2u);
    check_valid(t, "ps_shared_slots");
}

TEST_CASE(translate_vertex_shader_with_fetch_shader) {
    // Fetch shader: V# from a table at s[2:3], one XYZW attribute, return.
    std::vector<uint32_t> fetch = {smrd(2, 8, 1, 0), (0x38u << 26) | (3u << 18) | (1u << 13),
                                   (128u << 24) | (2u << 16) | (4u << 8) | 0u,  // buffer_load_format_xyzw v[4:7], v0, s[8:11], 0 idxen
                                   sopp(12, 0x0F70), sop1(32, 0, 0)};            // s_setpc_b64 s[0:1]
    std::vector<uint32_t> vs = {sop1(3, 107, 255), 0x8, sop1(33, 0, 0)};        // s_swappc_b64 s[0:1], s[0:1]
    append(vs, exp(12, 0xF, false, true, {4, 5, 6, 7}));
    vs.push_back(kEndpgm);
    // decode_program needs S_ENDPGM; a fetch program ends with S_SETPC_B64, so decode one by one.
    std::vector<gcn::Instruction> fetch_program;
    for (std::size_t pos = 0; pos < fetch.size();) {
        fetch_program.push_back(gcn::decode(fetch.data(), fetch.size(), pos));
        pos += fetch_program.back().size;
    }
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Vertex;
    o.fetch_program = &fetch_program;
    const auto program = gcn::decode_program(vs.data(), vs.size());
    CHECK_THROWS_WITH(gcn::translate(program, o), "needs draw-time descriptor values");
    // The draw: s[2:3] points at the V# (word 3: dst_sel x y z w, nfmt float, dfmt 32_32_32_32).
    const uint32_t word3 = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (7u << 12) | (14u << 15);
    static const uint32_t vsharp[4] = {0x1000, 16u << 16, 3, word3};
    gcn::DrawValues draw;
    draw.user_data[2] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(vsharp));
    draw.user_data[3] = static_cast<uint32_t>(reinterpret_cast<uint64_t>(vsharp) >> 32);
    draw.read_memory = [](uint64_t address, uint32_t count, uint32_t* out) {
        std::memcpy(out, reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), count * 4);  // evaluate_loads
        return true;
    };
    o.draw = &draw;
    const auto t = gcn::translate(program, o);
    std::vector<uint32_t> words;
    CHECK(gcn::evaluate_loads(t, draw, words, nullptr));
    CHECK_EQ(words[3], word3);
    CHECK(gcn::matches(t, draw, words));  // matches
    words[3] ^= 1u << 15;  // another vertex format: the translation does not fit
    CHECK(!gcn::matches(t, draw, words));
    gcn::DrawValues broken = draw;
    broken.user_data[2] = broken.user_data[3] = 0;  // a null table reads zeros (the console's null page)
    CHECK(gcn::evaluate_loads(t, broken, words, nullptr));
    CHECK_EQ(words[3], 0u);
    broken.user_data[2] = 0x40;  // other memory nobody can read fails
    broken.read_memory = [](uint64_t, uint32_t, uint32_t*) { return false; };
    std::string error;
    CHECK(!gcn::evaluate_loads(t, broken, words, &error));
    CHECK(error.find("not readable") != std::string::npos);
    CHECK_EQ(t.loads.size(), 1u);
    CHECK(t.loads[0].address_lo.kind == gcn::DwordSource::Kind::UserData);
    CHECK_EQ(t.loads[0].address_lo.index, 2u);
    CHECK_EQ(t.specializations.size(), 1u);
    CHECK_EQ(t.specializations[0].value, word3);
    CHECK_EQ(t.bindings[1].descriptor[0].index, 0u);  // the V# is slot 0..3
    check_valid(t, "vs_fetch_shader");
    // Other vertex formats: 16_16_16_16 snorm_ogl positions and 2_10_10_10 snorm normals.
    for (const uint32_t format : {(6u << 12) | (12u << 15), (1u << 12) | (9u << 15)}) {
        const uint32_t w3 = 4u | (5u << 3) | (6u << 6) | (1u << 9) | format;  // channels R G B, 1
        const uint32_t other[4] = {0x1000, 8u << 16, 3, w3};
        gcn::DrawValues d = draw;
        d.user_data[2] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(other));
        d.user_data[3] = static_cast<uint32_t>(reinterpret_cast<uint64_t>(other) >> 32);
        o.draw = &d;
        const auto packed = gcn::translate(program, o);
        CHECK_EQ(packed.specializations[0].value, w3);
        check_valid(packed, format == ((6u << 12) | (12u << 15)) ? "vs_snorm_ogl" : "vs_2_10_10_10");
    }
}

TEST_CASE(image_descriptors_are_specialized) {
    std::vector<uint32_t> w = {
        vintrp(0, 2, 0, 0, 0), vintrp(1, 2, 1, 0, 0), vintrp(0, 3, 0, 0, 1), vintrp(1, 3, 1, 0, 1),
        (0x3Cu << 26) | (32u << 18) | (0xFu << 8), (2u << 21) | (0u << 16) | (0u << 8) | 2u,
        vop2(47, 0, 256 + 0, 1), vop2(47, 1, 256 + 2, 3)};
    append(w, exp(0, 0xF, true, true, {0, 1}));
    w.push_back(kEndpgm);
    const auto program = gcn::decode_program(w.data(), w.size());
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Pixel;
    gcn::DrawValues draw;  // the T# in s[0:7]: word 3 = 2D, channels B G R A
    draw.user_data[3] = (9u << 28) | 6u | (5u << 3) | (4u << 6) | (7u << 9);
    o.draw = &draw;
    const auto t = gcn::translate(program, o);
    CHECK_EQ(t.specializations.size(), 2u);
    CHECK_EQ(t.specializations[0].mask, 0xF0000FFFu);
    CHECK_EQ(t.specializations[1].mask, 1u << 20);  // the S#'s FORCE_DEGAMMA (clear: no T# format needed)
    check_valid(t, "ps_swizzle");
    draw.user_data[3] = (14u << 28) | (3u << 16);  // 2D MSAA of 8 samples: not translated
    CHECK_THROWS_WITH(gcn::translate(program, o), "multisampled image of 8 samples");
    draw.user_data[3] = 3u << 28;  // a reserved type: neither
    CHECK(gcn::translate(program, o).bindings.size() == 1);  // (read as no image: zeros, nothing bound)
}

namespace {
bool has_opcode(const std::vector<uint32_t>& spirv, uint32_t opcode);  // below
// Word position of the first OpStore (62) to the variable named `name` (OpName, 5); size() if none.
std::size_t first_store(const std::vector<uint32_t>& spirv, const std::string& name) {
    uint32_t id = 0;
    for (std::size_t i = 5; i < spirv.size() && (spirv[i] >> 16) != 0; i += spirv[i] >> 16) {
        if ((spirv[i] & 0xFFFFu) == 5 && std::strcmp(reinterpret_cast<const char*>(&spirv[i + 2]), name.c_str()) == 0) id = spirv[i + 1];
    }
    for (std::size_t i = 5; i < spirv.size() && (spirv[i] >> 16) != 0; i += spirv[i] >> 16) {
        if (id != 0 && (spirv[i] & 0xFFFFu) == 62 && spirv[i + 1] == id) return i;
    }
    return spirv.size();
}
bool has_ext_inst(const std::vector<uint32_t>& spirv, uint32_t instruction) {  // OpExtInst (12) of `instruction`
    for (std::size_t i = 5; i < spirv.size(); i += spirv[i] >> 16) {
        if ((spirv[i] >> 16) == 0) break;
        if ((spirv[i] & 0xFFFFu) == 12 && i + 4 < spirv.size() && spirv[i + 4] == instruction) return true;
    }
    return false;
}
std::vector<uint32_t> mimg(uint32_t op, uint32_t dmask, uint32_t vdata, uint32_t vaddr) {
    // T# in s[0:7], S# in s[8:11].
    return {(0x3Cu << 26) | (op << 18) | (dmask << 8), (2u << 21) | (0u << 16) | (vdata << 8) | vaddr};
}
std::vector<uint32_t> vop3(uint32_t op, uint32_t vdst, uint32_t s0, uint32_t s1, uint32_t s2) {
    return {(0x34u << 26) | (op << 17) | vdst, s0 | (s1 << 9) | (s2 << 18)};
}
// A pixel shader: v2, v3 = attribute 0 x, y; `body`; then v8..v11 exported to MRT 0.
gcn::Translation image_shader(const std::vector<uint32_t>& body, uint32_t word1, uint32_t word3, const char* tag,
                              uint32_t sampler0 = 0, uint32_t sampler2 = 0) {
    std::vector<uint32_t> w = {vintrp(0, 2, 0, 0, 0), vintrp(1, 2, 1, 0, 0), vintrp(0, 3, 0, 0, 1), vintrp(1, 3, 1, 0, 1)};
    append(w, body);
    append(w, exp(0, 0xF, false, true, {8, 9, 10, 11}));
    w.push_back(kEndpgm);
    const auto program = gcn::decode_program(w.data(), w.size());
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Pixel;
    gcn::DrawValues draw;
    draw.user_data[1] = word1;
    draw.user_data[3] = word3;
    draw.user_data[8] = sampler0;  // the S# in s[8:11]
    draw.user_data[10] = sampler2;
    o.draw = &draw;
    auto t = gcn::translate(program, o);
    check_valid(t, tag);
    return t;
}
const gcn::ShaderBinding* find_binding(const gcn::Translation& t, gcn::ShaderBinding::Kind kind) {
    for (const auto& b : t.bindings) {
        if (b.kind == kind) return &b;
    }
    return nullptr;
}
constexpr uint32_t kRgba = 4u | (5u << 3) | (6u << 6) | (7u << 9);
}  // namespace

TEST_CASE(images_of_every_kind_translate) {
    // Cube maps: V_CUBEID / SC / TC / MA of the direction (v2, v3, v3), then a sample at
    // (sc, tc, face) on a cube T# (type 11).
    std::vector<uint32_t> cube;
    append(cube, vop3(325, 5, 256 + 2, 256 + 3, 256 + 3));  // v_cubesc_f32 v5
    append(cube, vop3(326, 6, 256 + 2, 256 + 3, 256 + 3));  // v_cubetc_f32 v6
    append(cube, vop3(324, 7, 256 + 2, 256 + 3, 256 + 3));  // v_cubeid_f32 v7
    append(cube, vop3(327, 4, 256 + 2, 256 + 3, 256 + 3));  // v_cubema_f32 v4
    append(cube, mimg(32, 0xF, 8, 5));                     // image_sample v[8:11], v[5:7]
    const auto c = image_shader(cube, 0, (11u << 28) | kRgba, "ps_cube");
    CHECK(find_binding(c, gcn::ShaderBinding::Kind::Image)->view == gcn::ImageView::Cube);

    // Shadow maps: IMAGE_SAMPLE_C_LZ (compare value v2, coordinates v3, v4) on a 2D T#, with an
    // S# comparing less-or-equal, bilinear: the red channel of the footprint is gathered and
    // compared in the shader (Vulkan compares depth formats only), so the sampler and image are
    // plain ones. The S# fields are specialized.
    const auto shadow = image_shader(mimg(47, 1, 8, 2), 0, (9u << 28) | kRgba, "ps_sample_c_lz", 3u << 12, 1u << 20);
    CHECK(!find_binding(shadow, gcn::ShaderBinding::Kind::Sampler)->compare);
    CHECK(!find_binding(shadow, gcn::ShaderBinding::Kind::Image)->compare);
    CHECK(has_opcode(shadow.spirv, 96));   // OpImageGather
    CHECK(!has_opcode(shadow.spirv, 90));  // no OpImageSampleDrefExplicitLod
    // Point filtering compares one texel.
    const auto point = image_shader(mimg(47, 1, 8, 2), 0, (9u << 28) | kRgba, "ps_sample_c_lz_point", 6u << 12, 0);
    CHECK(!has_opcode(point.spirv, 96));

    // IMAGE_LOAD_MIP of a uint texture (T# number format 4, word 1 [29:26]): a texel fetch.
    const auto load = image_shader(mimg(1, 0xF, 8, 2), 4u << 26, (9u << 28) | kRgba, "ps_load_mip");
    CHECK(find_binding(load, gcn::ShaderBinding::Kind::Image)->component == gcn::ImageComponent::Uint);
    CHECK(has_opcode(load.spirv, 95));  // OpImageFetch

    // IMAGE_GATHER4_LZ_O of the green channel, offsets in v2, coordinates v3, v4.
    const auto gather = image_shader(mimg(87, 2, 8, 2), 0, (9u << 28) | kRgba, "ps_gather4_lz_o");
    CHECK(has_opcode(gather.spirv, 96));  // OpImageGather

    // 2D arrays, 3D and 1D images, and a size query.
    image_shader(mimg(32, 0xF, 8, 2), 0, (13u << 28) | kRgba, "ps_2d_array");
    image_shader(mimg(32, 0xF, 8, 2), 0, (10u << 28) | kRgba, "ps_3d");
    image_shader(mimg(39, 0xF, 8, 2), 0, (8u << 28) | kRgba, "ps_1d");
    image_shader(mimg(14, 0xF, 8, 2), 0, (9u << 28) | kRgba, "ps_get_resinfo");

    // S# FORCE_DEGAMMA (word 0 bit 20): an 8_8_8_8 texture (T# data format 10, word 1 [25:20])
    // is decoded from sRGB in the shader (a pow); a float one (16_16_16_16, 12) is not.
    const auto srgb = image_shader(mimg(32, 0xF, 8, 2), 10u << 20, (9u << 28) | kRgba, "ps_degamma", 1u << 20);
    CHECK(has_ext_inst(srgb.spirv, 26));  // GLSL.std.450 Pow
    const auto linear = image_shader(mimg(32, 0xF, 8, 2), 12u << 20, (9u << 28) | kRgba, "ps_degamma_float", 1u << 20);
    CHECK(!has_ext_inst(linear.spirv, 26));
    const auto plain = image_shader(mimg(32, 0xF, 8, 2), 10u << 20, (9u << 28) | kRgba, "ps_no_degamma");
    CHECK(!has_ext_inst(plain.spirv, 26));

    // A descriptor whose type is not an image (0..7: a slot left stale for this path): loads
    // read zeros and stores are dropped, as on the GPU, and nothing is bound.
    const auto stale_load = image_shader(mimg(1, 0xF, 8, 2), 0, (6u << 28) | kRgba, "ps_load_not_image");
    CHECK(find_binding(stale_load, gcn::ShaderBinding::Kind::Image) == nullptr);
    const auto stale_store = image_shader(mimg(8, 0xF, 8, 2), 0, (6u << 28) | kRgba, "ps_store_not_image");
    CHECK(find_binding(stale_store, gcn::ShaderBinding::Kind::StorageImage) == nullptr);

    // MSAA images (T# types 14 and 15) of one sample (LAST_LEVEL [19:16] = log2 of the samples
    // = 0) are 2D and 2D array images, sampled, loaded (x, y[, slice], fragment) and stored as
    // such (Bloodborne stores to and samples type 15). More samples are refused.
    const auto msaa = image_shader(mimg(32, 0xF, 8, 2), 0, (14u << 28) | kRgba, "ps_msaa_sample");
    CHECK(find_binding(msaa, gcn::ShaderBinding::Kind::Image) != nullptr && find_binding(msaa, gcn::ShaderBinding::Kind::Image)->view == gcn::ImageView::D2);
    CHECK(std::find(msaa.audits.begin(), msaa.audits.end(), "a multisampled image (T# type 14 / 15) of one sample, read as a 2D image") != msaa.audits.end());
    const auto msaa_array = image_shader(mimg(0, 0xF, 8, 2), 4u << 26, (15u << 28) | kRgba, "ps_msaa_array_load");
    CHECK(find_binding(msaa_array, gcn::ShaderBinding::Kind::Image)->view == gcn::ImageView::D2Array);
    const auto msaa_store = image_shader(mimg(8, 0xF, 8, 2), 10u << 20, (15u << 28) | kRgba, "ps_msaa_array_store");
    CHECK(find_binding(msaa_store, gcn::ShaderBinding::Kind::StorageImage)->view == gcn::ImageView::D2Array);
    CHECK_THROWS_WITH(image_shader(mimg(32, 0xF, 8, 2), 0, (14u << 28) | (2u << 16) | kRgba, "ps_msaa4"), "multisampled image of 4 samples");

    // Gathers on 1D and 3D images are not defined (the ISA lists 2D, 2D array and cube; SPIR-V
    // rejects OpImageGather on them): refused rather than made into an invalid module.
    CHECK_THROWS_WITH(image_shader(mimg(87, 2, 8, 2), 0, (10u << 28) | kRgba, "ps_gather_3d"), "gathers on 1D or 3D images");
    CHECK_THROWS_WITH(image_shader(mimg(87, 2, 8, 2), 0, (12u << 28) | kRgba, "ps_gather_1d_array"), "gathers on 1D or 3D images");
    image_shader(mimg(87, 2, 8, 2), 0, (13u << 28) | kRgba, "ps_gather_2d_array");  // (valid)

    // A depth export (MRTZ, target 8) next to the colour.
    std::vector<uint32_t> w = {vintrp(0, 2, 0, 0, 0), vintrp(1, 2, 0, 0, 0)};
    append(w, exp(8, 1, false, false, {2}));
    append(w, exp(0, 0xF, false, true, {2, 2, 2, 2}));
    w.push_back(kEndpgm);
    check_valid(translate_words(w, gcn::ShaderKind::Pixel), "ps_mrtz");
}

namespace {
bool has_opcode(const std::vector<uint32_t>& spirv, uint32_t opcode) {
    for (std::size_t i = 5; i < spirv.size(); i += spirv[i] >> 16) {
        if ((spirv[i] & 0xFFFFu) == opcode) return true;
        if ((spirv[i] >> 16) == 0) break;
    }
    return false;
}
}  // namespace

TEST_CASE(translate_divergent_if_with_masks) {
    // if (v2 > 0.5) v3 = 1.0;  v4 = vcc ? v3 : 0;  colour = (v3, v4, 0, 0)
    std::vector<uint32_t> w = {
        vintrp(0, 2, 0, 0, 0), vintrp(1, 2, 1, 0, 0),  // 0, 1: v2 = attr0.x
        vop1(1, 3, 128),                               // 2: v_mov_b32 v3, 0
        vopc(0x04, 240, 2),                            // 3: v_cmp_gt_f32 vcc, 0.5, v2  (0.5 > v2)
        sop1(36, 0, 106),                              // 4: s_and_saveexec_b64 s[0:1], vcc
        sopp(8, rel(5, 7)),                            // 5: s_cbranch_execz -> 7
        vop1(1, 3, 242),                               // 6: v_mov_b32 v3, 1.0
        sop2(17, 126, 126, 0),                         // 7: s_or_b64 exec, exec, s[0:1]
        vop2(0, 4, 128, 3),                            // 8: v_cndmask_b32 v4, 0, v3, vcc
        vop2(47, 5, 256 + 3, 4),                       // 9: v_cvt_pkrtz_f16_f32 v5, v3, v4
    };
    append(w, exp(0, 0xF, true, true, {5, 5}));
    w.push_back(kEndpgm);
    const auto t = translate_words(w, gcn::ShaderKind::Pixel);
    CHECK(has_opcode(t.spirv, 339));  // OpGroupNonUniformBallot
    CHECK(has_opcode(t.spirv, 251));  // OpSwitch: the dispatch loop
    check_valid(t, "ps_if");
}

TEST_CASE(translate_counted_loop) {
    // s2 = 3; do { v1 += 1.0; s2 -= 1 } while (s2 != 0)
    std::vector<uint32_t> w = {
        sopk(0, 2, 3),                 // 0: s_movk_i32 s2, 3
        vop1(1, 1, 128),               // 1: v_mov_b32 v1, 0
        vop2(3, 1, 242, 1),            // 2: v_add_f32 v1, 1.0, v1   <- loop
        sop2(1, 2, 2, 129),            // 3: s_sub_u32 s2, s2, 1
        sopc(7, 2, 128),               // 4: s_cmp_lg_u32 s2, 0
        sopp(5, rel(5, 2)),            // 5: s_cbranch_scc1 -> 2
    };
    append(w, exp(12, 0xF, false, true, {1, 1, 1, 1}));
    w.push_back(kEndpgm);
    const auto t = translate_words(w, gcn::ShaderKind::Vertex);
    CHECK(has_opcode(t.spirv, 246));  // OpLoopMerge
    check_valid(t, "vs_loop");
}

TEST_CASE(translate_discard) {
    // v_cmpx_lt_f32 0.5, v2 keeps lanes where 0.5 < v2; the others are discarded at exp null.
    std::vector<uint32_t> w = {vintrp(0, 2, 0, 0, 0), vintrp(1, 2, 1, 0, 0), vopc(0x11, 240, 2)};
    append(w, exp(9, 0, false, true, {}));
    w.push_back(kEndpgm);
    const auto t = translate_words(w, gcn::ShaderKind::Pixel);
    CHECK(has_opcode(t.spirv, 252));  // OpKill
    check_valid(t, "ps_discard");
}

namespace {
// How many instructions `opcode` there are whose words include `operand` after the first.
std::size_t count_with_operand(const std::vector<uint32_t>& spirv, uint32_t opcode, uint32_t operand) {
    std::size_t n = 0;
    for (std::size_t i = 5; i < spirv.size() && (spirv[i] >> 16) != 0; i += spirv[i] >> 16) {
        if ((spirv[i] & 0xFFFFu) != opcode) continue;
        for (std::size_t k = 1; k < (spirv[i] >> 16); ++k) {
            if (spirv[i + k] == operand) {
                ++n;
                break;
            }
        }
    }
    return n;
}
// The id of the 32-bit OpConstant (43) of `value`, or 0.
uint32_t constant_id(const std::vector<uint32_t>& spirv, uint32_t value) {
    for (std::size_t i = 5; i < spirv.size() && (spirv[i] >> 16) != 0; i += spirv[i] >> 16) {
        if ((spirv[i] & 0xFFFFu) == 43 && (spirv[i] >> 16) == 4 && spirv[i + 3] == value) return spirv[i + 2];
    }
    return 0;
}
// The constituents of the texel the first OpImageWrite (99) stores (an OpCompositeConstruct, 80).
std::vector<uint32_t> written_texel(const std::vector<uint32_t>& spirv) {
    uint32_t texel = 0;
    for (std::size_t i = 5; i < spirv.size() && (spirv[i] >> 16) != 0 && texel == 0; i += spirv[i] >> 16) {
        if ((spirv[i] & 0xFFFFu) == 99) texel = spirv[i + 3];
    }
    for (std::size_t i = 5; i < spirv.size() && (spirv[i] >> 16) != 0; i += spirv[i] >> 16) {
        if ((spirv[i] & 0xFFFFu) == 80 && spirv[i + 2] == texel) return {spirv.begin() + static_cast<long>(i) + 3, spirv.begin() + static_cast<long>(i + (spirv[i] >> 16))};
    }
    return {};
}
}  // namespace

TEST_CASE(pixel_inputs_without_a_vertex_output_read_constants) {
    // SPI_PS_INPUT_CNTL OFFSET bit 5: no vertex output feeds the attribute; it is the constant
    // DEFAULT_VAL names, and the shader has no input variable for it.
    std::vector<uint32_t> w = {vintrp(0, 2, 0, 0, 3), vintrp(1, 2, 1, 0, 3)};  // v2 = attr0.w
    append(w, exp(0, 0xF, false, true, {2, 2, 2, 2}));
    w.push_back(kEndpgm);
    const auto program = gcn::decode_program(w.data(), w.size());
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Pixel;
    const auto fed = gcn::translate(program, o);
    CHECK_EQ(fed.inputs_read, 1u);
    o.ps_input_default[0] = 1;  // (0, 0, 0, 1)
    const auto fixed = gcn::translate(program, o);
    CHECK_EQ(fixed.inputs_read, 0u);
    CHECK(constant_id(fixed.spirv, 0x3F800000u) != 0);  // w reads 1.0
    check_valid(fixed, "ps_default_input");
}

TEST_CASE(flat_attributes_are_decorated_once) {
    // Two V_INTERP_MOV_F32 of one attribute: one Flat decoration (14) on its input (a second is
    // invalid SPIR-V).
    std::vector<uint32_t> w = {vintrp(2, 2, 0, 0, 0), vintrp(2, 3, 0, 0, 1)};
    append(w, exp(0, 0xF, false, true, {2, 3, 2, 3}));
    w.push_back(kEndpgm);
    const auto t = translate_words(w, gcn::ShaderKind::Pixel);
    std::size_t flat = 0;
    for (std::size_t i = 5; i < t.spirv.size() && (t.spirv[i] >> 16) != 0; i += t.spirv[i] >> 16) {
        if (t.spirv[i] == ((3u << 16) | 71u) && t.spirv[i + 2] == 14) ++flat;  // OpDecorate <id> Flat
    }
    CHECK_EQ(flat, std::size_t{1});
    check_valid(t, "ps_flat_once");
}

TEST_CASE(image_stores_follow_the_channel_select) {
    // A T# of a B G R A surface (channel select Z Y X W): X is read from memory channel 2, so a
    // store puts its first component there. Components are loaded in order, so their ids rise.
    const auto plain = written_texel(image_shader(mimg(8, 0xF, 8, 2), 10u << 20, (9u << 28) | kRgba, "ps_store_rgba").spirv);
    const uint32_t bgra = 6u | (5u << 3) | (4u << 6) | (7u << 9);
    const auto swapped = written_texel(image_shader(mimg(8, 0xF, 8, 2), 10u << 20, (9u << 28) | bgra, "ps_store_bgra").spirv);
    CHECK_EQ(plain.size(), std::size_t{4});
    CHECK_EQ(swapped.size(), std::size_t{4});
    if (plain.size() == 4 && swapped.size() == 4) {
        CHECK(plain[0] < plain[2]);
        CHECK(swapped[0] > swapped[2]);
        CHECK(swapped[1] > swapped[2] && swapped[1] < swapped[0]);
        CHECK(swapped[3] > swapped[0]);
    }
    // A store to a cube (Bloodborne): (x, y, face) in v[2:4] onto a cube storage image.
    const auto cube = image_shader(mimg(8, 0xF, 8, 2), 10u << 20, (11u << 28) | kRgba, "ps_store_cube");
    const gcn::ShaderBinding* b = find_binding(cube, gcn::ShaderBinding::Kind::StorageImage);
    CHECK(b != nullptr && b->view == gcn::ImageView::Cube);
    CHECK_EQ(written_texel(cube.spirv).size(), std::size_t{4});
}

TEST_CASE(narrow_vertex_components_follow_the_bound_offset) {
    // A 16-bit attribute whose V# base is not dword-aligned lies two bytes into a dword of the
    // bound buffer: its place in the dword comes from the binding's offset word (constants block
    // word kConstantWords + n) as well as its dword does - two reads of that word for one
    // component; a 32-bit component reads it once.
    std::vector<uint32_t> fetch = {smrd(2, 8, 1, 0), (0x38u << 26) | (0u << 18) | (1u << 13),
                                   (128u << 24) | (2u << 16) | (4u << 8) | 0u,  // buffer_load_format_x v4, v0, s[8:11], 0 idxen
                                   sopp(12, 0x0F70), sop1(32, 0, 0)};
    std::vector<uint32_t> vs = {sop1(3, 107, 255), 0x8, sop1(33, 0, 0)};
    append(vs, exp(12, 0xF, false, true, {4, 4, 4, 4}));
    vs.push_back(kEndpgm);
    std::vector<gcn::Instruction> fetch_program;
    for (std::size_t pos = 0; pos < fetch.size();) {
        fetch_program.push_back(gcn::decode(fetch.data(), fetch.size(), pos));
        pos += fetch_program.back().size;
    }
    const auto program = gcn::decode_program(vs.data(), vs.size());
    std::size_t reads[2] = {};
    int k = 0;
    for (const uint32_t format : {(7u << 12) | (2u << 15), (7u << 12) | (4u << 15)}) {  // 16 float, 32 float
        const uint32_t vsharp[4] = {0x1002, 8u << 16, 3, 4u | (1u << 9) | format};
        gcn::DrawValues draw;
        draw.user_data[2] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(vsharp));
        draw.user_data[3] = static_cast<uint32_t>(reinterpret_cast<uint64_t>(vsharp) >> 32);
        draw.read_memory = [](uint64_t address, uint32_t count, uint32_t* out) {
            std::memcpy(out, reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), count * 4);
            return true;
        };
        gcn::TranslateOptions o;
        o.kind = gcn::ShaderKind::Vertex;
        o.fetch_program = &fetch_program;
        o.draw = &draw;
        const auto t = gcn::translate(program, o);
        check_valid(t, k == 0 ? "vs_half_attribute" : "vs_float_attribute");
        const uint32_t slot = constant_id(t.spirv, gcn::kConstantWords / 4);  // (the block is an array of 4-word vectors)
        CHECK(slot != 0);
        reads[k++] = count_with_operand(t.spirv, 65, slot);  // OpAccessChain ... slot
    }
    CHECK_EQ(reads[0], std::size_t{2});
    CHECK_EQ(reads[1], std::size_t{1});
}

TEST_CASE(scalar_bitfield_masks_translate) {
    // s_bfm_b32 s2, s0, s1 (God of War's compute shaders): ((1 << s0[4:0]) - 1) << s1[4:0].
    std::vector<uint32_t> w = {sop2(36, 2, 0, 1), kEndpgm};
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Compute;
    o.compute_rsrc2 = 1u << 7;
    check_valid(gcn::translate(gcn::decode_program(w.data(), w.size()), o), "cs_s_bfm_b32");
    // s_bfe_i32 s2, s0, 0x180000 (a hull shader's): the low 24 bits of s0, sign-extended.
    w = {sop2(40, 2, 0, 255), 0x180000u, kEndpgm};
    const auto program = gcn::decode_program(w.data(), w.size());
    CHECK_EQ(std::string(program[0].name), std::string("S_BFE_I32"));
    check_valid(gcn::translate(program, o), "cs_s_bfe_i32");
}

TEST_CASE(dword_copy_programs_are_recognised) {
    // The shape of Bloodborne's buffer copy, written here: s_lshl_b32 s2, s12, 6;
    // v_add_i32 v3, s2, v0; buffer_load_format_x v5, v3, s[4:7], 0 idxen; v_cmp_gt_u32 vcc, s10,
    // v3; s_and_saveexec_b64 s[0:1], vcc; s_waitcnt; buffer_store_format_x v5, v3, s[8:11], 0 idxen.
    std::vector<uint32_t> w = {sop2(30, 2, 12, 128 + 6), vop2(37, 3, 2, 0)};
    append(w, mubuf(0, 5, 3, 1, 128, true, false));
    w.push_back(vopc(196, 10, 3));
    w.push_back(sop1(36, 0, 106));
    w.push_back(sopp(12, 0x0F70));
    append(w, mubuf(4, 5, 3, 2, 128, true, false));
    w.push_back(kEndpgm);
    const auto program = gcn::decode_program(w.data(), w.size());
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Compute;
    o.user_sgprs = 12;
    o.compute_rsrc2 = (12u << 1) | (1u << 7);
    gcn::DrawValues draw;
    o.draw = &draw;
    for (const uint32_t s : {4u, 8u}) {
        draw.user_data[s + 1] = 4u << 16;  // stride 4
        draw.user_data[s + 2] = 1024;
        draw.user_data[s + 3] = 4u | (4u << 12) | (4u << 15);  // x, 32 uint
    }
    auto t = gcn::translate(program, o);
    check_valid(t, "cs_dword_copy");
    CHECK(t.buffer_copy.is);
    CHECK_EQ(t.buffer_copy.threads, 64u);
    CHECK(t.buffer_copy.formatted);
    CHECK(t.buffer_copy.guarded);
    CHECK_EQ(t.bindings[t.buffer_copy.src_binding].sgpr, 4u);
    CHECK_EQ(t.bindings[t.buffer_copy.dst_binding].sgpr, 8u);
    // Not a copy: another group size than the index's shift, or a stored value that is not the
    // loaded one (v_add_i32 v5, s2, v5 between them).
    o.threads[0] = 128;
    CHECK(!gcn::translate(program, o).buffer_copy.is);
    o.threads[0] = 64;
    std::vector<uint32_t> changed = w;
    changed.insert(changed.begin() + 6, vop2(37, 5, 2, 5));
    CHECK(!gcn::translate(gcn::decode_program(changed.data(), changed.size()), o).buffer_copy.is);
}

TEST_CASE(fill_programs_are_recognised) {
    // The shape of Bloodborne's target clear, written here: s_lshl_b32 s1, s12, 6;
    // v_add_i32 v2, s1, v0 (64 g + t); s_buffer_load_dwordx4 s[16:19], s[8:11], 0;
    // v_lshrrev_b32 v3, 6, v2 (g); v_lshlrev_b32 v4, 6, v3; v_sub_i32 v2, v2, v4 (t);
    // v_lshlrev_b32 v3, 7, v3; v_add_i32 v2, v2, v3 (t + 128 g); s_waitcnt; v[8:11] = s[16:19];
    // v_add_i32 v6, 64, v2; buffer_store_format_xyzw v[8:11] at v2 and at v6 to s[4:7] idxen:
    // each group of 64 threads fills 128 elements.
    std::vector<uint32_t> w = {sop2(30, 1, 12, 128 + 6), vop2(37, 2, 1, 0), smrd(10, 16, 4, 0), vop2(22, 3, 128 + 6, 2),
                               vop2(26, 4, 128 + 6, 3), vop2(38, 2, 256 + 2, 4), vop2(26, 3, 128 + 7, 3), vop2(37, 2, 256 + 2, 3),
                               sopp(12, 0x007F)};
    for (uint32_t k = 0; k < 4; ++k) w.push_back(vop1(1, 8 + k, 16 + k));
    const std::size_t second_index = w.size();
    w.push_back(vop2(37, 6, 128 + 64, 2));
    append(w, mubuf(7, 8, 2, 1, 128, true, false));
    append(w, mubuf(7, 8, 6, 1, 128, true, false));
    w.push_back(kEndpgm);
    const auto program = gcn::decode_program(w.data(), w.size());
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Compute;
    o.user_sgprs = 12;
    o.compute_rsrc2 = (12u << 1) | (1u << 7);
    gcn::DrawValues draw;
    o.draw = &draw;
    draw.user_data[5] = 4u << 16;  // the target: stride 4, 8_8_8_8 unorm
    draw.user_data[6] = 1024;
    draw.user_data[7] = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (0u << 12) | (10u << 15);
    draw.user_data[9] = 16u << 16;  // the value: one 16-byte record
    draw.user_data[10] = 1;
    draw.user_data[11] = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (7u << 12) | (14u << 15);
    auto t = gcn::translate(program, o);
    check_valid(t, "cs_fill");
    CHECK(t.buffer_fill.is);
    CHECK(!t.buffer_copy.is);
    CHECK_EQ(t.buffer_fill.per_group, 128u);
    CHECK_EQ(t.buffer_fill.components, 4u);
    CHECK(t.buffer_fill.formatted);
    CHECK_EQ(t.buffer_fill.value_offset, 0u);
    CHECK_EQ(t.bindings[t.buffer_fill.dst_binding].sgpr, 4u);
    CHECK_EQ(t.bindings[t.buffer_fill.value_binding].sgpr, 8u);
    // With 128 threads a group the two stores would overlap the next group's: not a fill.
    o.threads[0] = 128;
    CHECK(!gcn::translate(program, o).buffer_fill.is);
    // The second store 63 elements on instead of 64 (v_add_i32 v6, 63, v2): a gap.
    o.threads[0] = 64;
    std::vector<uint32_t> gap = w;
    gap[second_index] = vop2(37, 6, 128 + 63, 2);
    CHECK(!gcn::translate(gcn::decode_program(gap.data(), gap.size()), o).buffer_fill.is);
}

TEST_CASE(tessellation_stages_translate_with_lds_in_a_buffer) {
    // A quad-domain tessellated draw in the shape Bloodborne's floors use: one control point a
    // patch, 4 patches an HS threadgroup, 256 bytes of LDS each.
    gcn::TranslateOptions o;
    o.patches = 4;
    o.input_cp = 1;
    o.output_cp = 1;
    o.lds_bytes = 256;
    o.tf_param = 0x42;  // quad, integer, triangles clockwise
    auto kinds = [](const gcn::Translation& t) {
        std::set<gcn::ShaderBinding::Kind> k;
        for (const auto& b : t.bindings) k.insert(b.kind);
        return k;
    };
    using Kind = gcn::ShaderBinding::Kind;
    // LS: v_lshlrev_b32 v4, 4, v1; v_mov_b32 v5, 1.0; ds_write_b32 v4, v5; ds_write_b32 v4, v0
    // offset:4 (its control point's slot: 1.0 and the vertex index).
    std::vector<uint32_t> ls = {vop2(26, 4, 128 + 4, 1), vop1(1, 5, 242)};
    append(ls, ds(13, 0, 4, 5));
    append(ls, ds(13, 0, 4, 0, 4));
    ls.push_back(kEndpgm);
    o.kind = gcn::ShaderKind::Compute;
    o.tess = gcn::TranslateOptions::Tess::Local;
    o.threads[0] = o.patches * o.input_cp;
    const auto lt = gcn::translate(gcn::decode_program(ls.data(), ls.size()), o);
    check_valid(lt, "ls_tess");
    CHECK(kinds(lt).count(Kind::Lds) == 1);
    CHECK(kinds(lt).count(Kind::Indices) == 1);
    // HS: v_mul_u32_u24 v4, 24, v1 (its patch's factors); v_mov_b32 v2, 1.0; two
    // buffer_store_dword v2, v4, s[4:7], s2 offen (offsets 0 and 16): the tess factor SGPR is s2,
    // after the two user SGPRs. They go to the tess factor buffer, not to s[4:7].
    std::vector<uint32_t> hs = {vop2(11, 4, 128 + 24, 1), vop1(1, 2, 242)};
    append(hs, mubuf(28, 2, 4, 1, 2, false, true));
    append(hs, mubuf(28, 2, 4, 1, 2, false, true, 16));
    hs.push_back(kEndpgm);
    o.tess = gcn::TranslateOptions::Tess::Hull;
    o.user_sgprs = 2;
    o.threads[0] = o.patches * o.output_cp;
    const auto ht = gcn::translate(gcn::decode_program(hs.data(), hs.size()), o);
    check_valid(ht, "hs_tess");
    CHECK(kinds(ht).count(Kind::TessFactors) == 1);
    CHECK(kinds(ht).count(Kind::Buffer) == 0);
    CHECK(ht.writes_memory);
    // Domain shader: v_lshlrev_b32 v4, 4, v2 (its patch's slot); ds_read_b32 v5, v4; exp pos0
    // v0, v1, v5, v5 done (the domain point and the LS's value).
    std::vector<uint32_t> dsh = {vop2(26, 4, 128 + 4, 2)};
    append(dsh, ds(54, 5, 4, 0));
    append(dsh, exp(12, 0xF, false, true, {0, 1, 5, 5}));
    dsh.push_back(kEndpgm);
    o.kind = gcn::ShaderKind::Vertex;
    o.tess = gcn::TranslateOptions::Tess::Domain;
    o.user_sgprs = 0;
    const auto dt = gcn::translate(gcn::decode_program(dsh.data(), dsh.size()), o);
    check_valid(dt, "ds_tess");
    CHECK(kinds(dt).count(Kind::Lds) == 1);
    // The generated stages.
    if (spirv_test::validator_available()) {
        for (const uint32_t param : {0x42u, 0x41u /* triangles */, 0x40u /* isolines */}) {
            CHECK_EQ(spirv_test::validate(gcn::tess_control_shader(param, 1, 1.0f, 3.0f), "tcs"), std::string());
        }
        CHECK_EQ(spirv_test::validate(gcn::tess_pass_vertex_shader(), "tess_vs"), std::string());
    }
    CHECK_EQ(gcn::factors_per_patch(0x42), 6u);
    CHECK_EQ(gcn::factors_per_patch(0x41), 4u);
    CHECK_EQ(gcn::factors_per_patch(0x40), 2u);
}

TEST_CASE(format_buffer_accesses_of_unbound_and_8_bit_buffers) {
    // buffer_load_format_xyzw v[4:7], v0, s[0:3], 0 idxen, then buffer_store_format_xyzw of
    // v[4:7] to the same V# (Bloodborne's compute shaders).
    const uint32_t idxen = 1u << 13, soffset0 = 128u << 24;
    std::vector<uint32_t> w = {(0x38u << 26) | (3u << 18) | idxen, soffset0 | (0u << 16) | (4u << 8) | 0u,
                               sopp(12, 0x0F70),
                               (0x38u << 26) | (7u << 18) | idxen, soffset0 | (0u << 16) | (4u << 8) | 0u, kEndpgm};
    const auto program = gcn::decode_program(w.data(), w.size());
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Compute;
    o.compute_rsrc2 = 1u << 7;
    gcn::DrawValues draw;
    o.draw = &draw;
    // Data format INVALID (0): an unbound resource. The load gives zeros (no longer refused);
    // the store keeps its dword path.
    draw.user_data[1] = 16u << 16;  // stride 16
    draw.user_data[2] = 4;
    draw.user_data[3] = 4u | (5u << 3) | (6u << 6) | (7u << 9);  // dfmt 0
    check_valid(gcn::translate(program, o), "cs_unbound_format_load");
    // 8_8_8_8 unorm / snorm / uscaled / sscaled / uint / sint stores pack one dword.
    for (const uint32_t nfmt : {0u, 1u, 2u, 3u, 4u, 5u}) {
        draw.user_data[3] = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (nfmt << 12) | (10u << 15);
        const auto t = gcn::translate(program, o);
        CHECK(t.writes_memory);
        check_valid(t, "cs_8888_store");
    }
    // A store alone (buffer_store_format_xyzw v[4:7], v0, s[0:3], 0 idxen): every packed format
    // (8, 16, 8_8, 16_16, 10_10_10_2, 2_10_10_10 - God of War -, 8_8_8_8, 16_16_16_16) in every
    // number format it has; 8-bit float and snorm_ogl are refused by name.
    std::vector<uint32_t> store_only(w.begin() + 3, w.end());
    const auto store = gcn::decode_program(store_only.data(), store_only.size());
    for (const uint32_t dfmt : {1u, 2u, 3u, 5u, 8u, 9u, 10u, 12u}) {
        for (const uint32_t nfmt : {0u, 1u, 2u, 3u, 4u, 5u, 7u}) {
            draw.user_data[3] = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (nfmt << 12) | (dfmt << 15);
            const bool half = dfmt == 2 || dfmt == 5 || dfmt == 12;
            if (nfmt == 7 && !half) {
                CHECK_THROWS_WITH(gcn::translate(store, o), "typed store of format " + std::to_string(dfmt) + "/7");
                continue;
            }
            const auto t = gcn::translate(store, o);
            CHECK(t.writes_memory);
            check_valid(t, ("cs_store_format_" + std::to_string(dfmt) + "_" + std::to_string(nfmt)).c_str());
        }
    }
    draw.user_data[3] = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (6u << 12) | (9u << 15);
    CHECK_THROWS_WITH(gcn::translate(store, o), "typed store of format 9/6");
    // A load alone of 10_10_10_2 (God of War pixel shader 69c953bf8f34c402 reads one with
    // buffer_load_format_x) and 2_10_10_10, in every number format; float (no valid pair) reads
    // as UNORM with an audit.
    std::vector<uint32_t> load_only(w.begin(), w.begin() + 2);
    load_only.push_back(kEndpgm);
    const auto load = gcn::decode_program(load_only.data(), load_only.size());
    for (const uint32_t dfmt : {8u, 9u}) {
        for (const uint32_t nfmt : {0u, 1u, 2u, 3u, 4u, 5u, 6u}) {
            draw.user_data[3] = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (nfmt << 12) | (dfmt << 15);
            check_valid(gcn::translate(load, o), ("cs_load_format_" + std::to_string(dfmt) + "_" + std::to_string(nfmt)).c_str());
        }
        draw.user_data[3] = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (7u << 12) | (dfmt << 15);
        const auto t = gcn::translate(load, o);  // X: 2 bits (8) or 10 bits (9)
        const std::string expected = (dfmt == 8 ? "2" : "10") + std::string("-bit fields with number format FLOAT read as UNORM");
        CHECK(std::find(t.audits.begin(), t.audits.end(), expected) != t.audits.end());
        check_valid(t, "cs_load_format_float_10");
    }
    // 10_11_11 and 11_11_10 float (Bloodborne): three small floats packed into one dword.
    for (const uint32_t dfmt : {6u, 7u}) {
        draw.user_data[3] = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (7u << 12) | (dfmt << 15);
        const auto t = gcn::translate(program, o);
        CHECK(t.writes_memory);
        check_valid(t, dfmt == 6 ? "cs_10_11_11_store" : "cs_11_11_10_store");
    }
    draw.user_data[3] = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (0u << 12) | (6u << 15);
    CHECK_THROWS_WITH(gcn::translate(program, o), "typed store of format 6/0");  // (unorm stores: refused by name)
    // Loads alone of the integer and normalized variants (Bloodborne's vertex fetches read
    // 11_11_10 USCALED): every field converted like any other.
    for (const uint32_t dfmt : {6u, 7u}) {
        for (const uint32_t nfmt : {0u, 1u, 2u, 3u, 4u, 5u}) {
            draw.user_data[3] = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (nfmt << 12) | (dfmt << 15);
            check_valid(gcn::translate(load, o), "cs_packed_11_load");
        }
    }
}

TEST_CASE(format_loads_of_reserved_formats_and_undefined_selects) {
    // buffer_load_format_xyzw v[4:7], v0, s[0:3], 0 idxen (God of War): data format 15
    // (reserved) reads zeros like INVALID; channel selects 2 and 3 (undefined) read 0.
    const uint32_t idxen = 1u << 13, soffset0 = 128u << 24;
    std::vector<uint32_t> w = {(0x38u << 26) | (3u << 18) | idxen, soffset0 | (0u << 16) | (4u << 8) | 0u, sopp(12, 0x0F70), kEndpgm};
    const auto program = gcn::decode_program(w.data(), w.size());
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Compute;
    o.compute_rsrc2 = 1u << 7;
    gcn::DrawValues draw;
    o.draw = &draw;
    draw.user_data[1] = 16u << 16;
    draw.user_data[2] = 4;
    draw.user_data[3] = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (7u << 12) | (15u << 15);
    check_valid(gcn::translate(program, o), "cs_reserved_format_load");
    draw.user_data[3] = 4u | (2u << 3) | (3u << 6) | (7u << 9) | (7u << 12) | (14u << 15);  // X, 2, 3, W of 32_32_32_32 float
    const auto t = gcn::translate(program, o);
    CHECK(std::find(t.audits.begin(), t.audits.end(), "a descriptor channel select of 2 or 3 (undefined) reads 0") != t.audits.end());
    check_valid(t, "cs_undefined_select_load");
}

TEST_CASE(format_loads_of_32_bit_normalized_and_narrow_float_data) {
    // buffer_load_format_xyzw v[4:7], v0, s[0:3], 0 idxen with Bloodborne's skinned-mesh formats:
    // 32_32_32_32 unorm / snorm / uscaled / sscaled / snorm_ogl translate; 8_8_8_8 and
    // 2_10_10_10 with number format FLOAT (no valid pair) read as UNORM, with an audit.
    const uint32_t idxen = 1u << 13, soffset0 = 128u << 24;
    std::vector<uint32_t> w = {(0x38u << 26) | (3u << 18) | idxen, soffset0 | (0u << 16) | (4u << 8) | 0u, sopp(12, 0x0F70), kEndpgm};
    const auto program = gcn::decode_program(w.data(), w.size());
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Compute;
    o.compute_rsrc2 = 1u << 7;
    gcn::DrawValues draw;
    o.draw = &draw;
    draw.user_data[1] = 16u << 16;
    draw.user_data[2] = 4;
    const uint32_t xyzw = 4u | (5u << 3) | (6u << 6) | (7u << 9);
    for (const uint32_t nfmt : {0u, 1u, 2u, 3u, 6u}) {
        draw.user_data[3] = xyzw | (nfmt << 12) | (14u << 15);
        check_valid(gcn::translate(program, o), "cs_32_bit_normalized_load");
    }
    for (const uint32_t dfmt : {10u, 9u}) {
        draw.user_data[3] = xyzw | (7u << 12) | (dfmt << 15);
        const auto t = gcn::translate(program, o);
        const std::string expected = (dfmt == 10 ? "8" : "10") + std::string("-bit fields with number format FLOAT read as UNORM");
        CHECK(std::find(t.audits.begin(), t.audits.end(), expected) != t.audits.end());
        check_valid(t, "cs_narrow_float_load");
    }
}

// Rectangle lists (primitive 0x11, Bloodborne's final pass): a geometry shader turns each
// three-corner triangle into a four-corner strip, passing every parameter through.
TEST_CASE(rect_list_geometry_shader_is_valid_spirv) {
    for (const uint32_t params : {0u, 1u, 0x5u, 0xFFFFu}) {
        const std::vector<uint32_t> code = gcn::rect_list_geometry_shader(params);
        CHECK(code.size() > 5);
        CHECK_EQ(code[0], 0x07230203u);  // SPIR-V magic
        // OpExecutionMode main OutputVertices 4 (opcode 16, mode 26).
        bool four = false;
        for (size_t i = 5; i < code.size();) {
            const uint32_t n = code[i] >> 16;
            if ((code[i] & 0xFFFFu) == 16 && n == 4 && i + 3 < code.size() && code[i + 2] == 26 && code[i + 3] == 4) four = true;
            if (n == 0) break;
            i += n;
        }
        CHECK(four);
        gcn::Translation t;
        t.spirv = code;
        check_valid(t, params == 0 ? "gs_rect_list_0" : params == 1 ? "gs_rect_list_1" : params == 5 ? "gs_rect_list_5" : "gs_rect_list_16");
    }
}

TEST_CASE(pointers_spilled_to_vgpr_lanes_keep_their_source) {
    // v_writelane_b32 v3, s0, 0 / v3, s1, 1, later v_readlane_b32 s4, v3, 0 / s5, v3, 1: the
    // restored pair is still the user-data pointer, and s_load_dwordx4 s[8:11], s[4:5] reads
    // the table through it at draw time.
    std::vector<uint32_t> w;
    append(w, vop3(258, 3, 0, 128 + 0, 0));    // v_writelane_b32 v3, s0, 0
    append(w, vop3(258, 3, 1, 128 + 1, 0));    // v_writelane_b32 v3, s1, 1
    append(w, vop3(257, 4, 256 + 3, 128 + 0, 0));  // v_readlane_b32 s4, v3, 0
    append(w, vop3(257, 5, 256 + 3, 128 + 1, 0));  // v_readlane_b32 s5, v3, 1
    w.push_back(smrd(2, 8, 2, 0));
    w.push_back(sopp(12, 0x7F));
    w.push_back(vop1(1, 0, 8));
    w.push_back(vop1(1, 1, 11));
    append(w, exp(0, 0xF, true, true, {0, 1}));
    w.push_back(kEndpgm);
    const auto t = translate_words(w, gcn::ShaderKind::Pixel);
    CHECK_EQ(t.loads.size(), 1u);
    CHECK(t.loads[0].address_lo.kind == gcn::DwordSource::Kind::UserData);
    CHECK_EQ(t.loads[0].address_lo.index, 0u);
    CHECK_EQ(t.loads[0].address_hi.index, 1u);
    check_valid(t, "ps_lane_spill");
    // Another write to v3 in between: the restored pair is the shader's own.
    std::vector<uint32_t> c;
    append(c, vop3(258, 3, 0, 128 + 0, 0));
    append(c, vop3(258, 3, 1, 128 + 1, 0));
    c.push_back(vop1(1, 3, 256 + 0));  // v_mov_b32 v3, v0
    for (std::size_t i = 6; i < w.size(); ++i) c.push_back(w[i]);
    CHECK_THROWS_WITH(translate_words(c, gcn::ShaderKind::Pixel), "computed by the shader");
    // The VOP2 forms compilers use (the lane select in the VGPR field): the same.
    std::vector<uint32_t> v2 = {vop2(2, 3, 0, 128 + 0), vop2(2, 3, 1, 128 + 1), vop2(1, 4, 256 + 3, 128 + 0),
                                vop2(1, 5, 256 + 3, 128 + 1)};
    for (std::size_t i = 8; i < w.size(); ++i) v2.push_back(w[i]);
    const auto t2 = translate_words(v2, gcn::ShaderKind::Pixel);
    CHECK_EQ(t2.loads.size(), 1u);
    CHECK_EQ(t2.loads[0].address_hi.index, 1u);
}

TEST_CASE(branch_targets_take_the_sources_of_their_predecessors) {
    // 0: s_cbranch_scc0 L; 1: s_load_dwordx4 s[0:3], s[0:1], 0 (overwrites the pointer);
    // 3: s_branch END; L 4: s_load_dwordx2 s[4:5], s[0:1], 0x2 - reached only from 0, where
    // s[0:1] is still user data (God of War's pixel shader 0dfee5137a86c57f).
    std::vector<uint32_t> w = {sopp(4, rel(0, 4)), smrd(2, 0, 0, 0), sopp(12, 0x7F), sopp(2, rel(3, 6)),
                               smrd(1, 4, 0, 2), sopp(12, 0x7F), vop1(1, 0, 4), vop1(1, 1, 5)};
    append(w, exp(0, 0xF, true, true, {0, 1}));
    w.push_back(kEndpgm);
    const auto t = translate_words(w, gcn::ShaderKind::Pixel);
    // Through the user-data pointer, the words lie inside the first load's: it is reused (a
    // second load through the overwritten s[0:1] would be one through loaded words).
    CHECK_EQ(t.loads.size(), 1u);
    CHECK(t.loads[0].address_lo.kind == gcn::DwordSource::Kind::UserData);
    check_valid(t, "ps_branch_sources");
}

TEST_CASE(descriptors_built_from_user_data_and_constants) {
    // s_mov_b32 s8, s0 / s9, s1 / s10, -1 / s11, 0x2000c004, then buffer_load_dword v3, v1,
    // s[8:11], 0 idxen: the V# is user data and constants, known at draw time (God of War).
    const uint32_t idxen = 1u << 13, soffset0 = 128u << 24;
    std::vector<uint32_t> w = {sop1(3, 8, 0), sop1(3, 9, 1), sop1(3, 10, 193), sop1(3, 11, 255), 0x2000c004u,
                               (0x38u << 26) | (12u << 18) | idxen, soffset0 | (2u << 16) | (3u << 8) | 1u, sopp(12, 0x0F70),
                               vop1(1, 0, 256 + 3)};
    append(w, exp(0, 0xF, true, true, {0, 0}));
    w.push_back(kEndpgm);
    const auto t = translate_words(w, gcn::ShaderKind::Pixel);
    const auto b = std::find_if(t.bindings.begin(), t.bindings.end(), [](const gcn::ShaderBinding& x) { return x.kind == gcn::ShaderBinding::Kind::Buffer; });
    CHECK(b != t.bindings.end());
    CHECK(b->descriptor[0].kind == gcn::DwordSource::Kind::UserData);
    CHECK(b->descriptor[2].kind == gcn::DwordSource::Kind::Constant);
    CHECK_EQ(b->descriptor[2].index, 0xFFFFFFFFu);
    CHECK_EQ(b->descriptor[3].index, 0x2000c004u);
    check_valid(t, "ps_constant_descriptor");
}

int main() { return tf::run_all(); }

TEST_CASE(compute_shaders_translate) {
    // LDS write, barrier, LDS read, a class compare, a buffer store and atomic through the V# in
    // s[0:3], and a GDS append counter at M0 + 4.
    std::vector<uint32_t> w = {
        (0x36u << 26) | (13u << 18), (1u << 8) | 0u,                     // ds_write_b32 v0, v1
        sopp(10, 0),                                                      // s_barrier
        (0x36u << 26) | (54u << 18), (2u << 24) | 0u,                    // ds_read_b32 v2, v0
        vopc(136, 256 + 2, 1),                                            // v_cmp_class_f32 vcc, v2, v1
        (0x38u << 26) | (28u << 18) | (1u << 12), (128u << 24) | (2u << 8) | 0u,            // buffer_store_dword v2, v0 offen
        (0x38u << 26) | (50u << 18) | (1u << 14) | (1u << 12), (128u << 24) | (2u << 8) | 0u,  // buffer_atomic_add ... glc
        sop1(3, 124, 128),                                                // s_mov_b32 m0, 0
        (0x36u << 26) | (62u << 18) | (1u << 17) | 4u, (3u << 24),       // ds_append v3 offset:4 gds
        kEndpgm};
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Compute;
    o.compute_rsrc2 = (1u << 7) | (1u << 15);  // group id x, 128 dwords of LDS
    const auto t = gcn::translate(gcn::decode_program(w.data(), w.size()), o);
    CHECK(t.writes_memory);
    bool gds = false, buffer = false;
    for (const auto& b : t.bindings) {
        gds = gds || b.kind == gcn::ShaderBinding::Kind::Gds;
        if (b.kind == gcn::ShaderBinding::Kind::Buffer) {
            buffer = true;
            CHECK_EQ(b.offset_slot, gcn::kConstantWords);  // the first buffer's offset word
            CHECK(b.written);                              // stored to: bound in place
            CHECK(!b.read);  // stored to and atomically updated, never loaded: dispatches doing only that need no barrier between them
        }
    }
    CHECK(gds);
    CHECK(buffer);
    check_valid(t, "cs_lds_store_append");
    // The thread id is written to v0 after EXEC holds the running lanes (writes are for active
    // lanes only: before, every thread kept v0 = 0).
    CHECK(first_store(t.spirv, "exec_lo") < first_store(t.spirv, "v0"));
    // On a GPU with 32-lane subgroups a 64-thread group is one emulated wave: lanes are the
    // group's invocations, masks go through workgroup memory, LDS accesses are fenced.
    o.subgroup_size = 32;
    const auto emu = gcn::translate(gcn::decode_program(w.data(), w.size()), o);
    check_valid(emu, "cs_wave_emulated");
    CHECK(emu.spirv.size() > t.spirv.size());
    o.threads[0] = 256;  // several waves: no emulation
    const auto multi = gcn::translate(gcn::decode_program(w.data(), w.size()), o);
    CHECK_EQ(multi.spirv.size(), t.spirv.size());  // only LocalSize's literal differs
    check_valid(multi, "cs_multi_wave");
    o.threads[0] = 64;
    o.subgroup_size = 64;
    // IMAGE_STORE of v[2:5] at (v0, v1): a storage image binding.
    std::vector<uint32_t> store = {(0x3Cu << 26) | (8u << 18) | (0xFu << 8), (2u << 8) | 0u, kEndpgm};
    o.compute_rsrc2 = 1u << 7;
    const auto st = gcn::translate(gcn::decode_program(store.data(), store.size()), o);
    CHECK(st.writes_memory);
    CHECK(st.bindings.back().kind == gcn::ShaderBinding::Kind::StorageImage);
    check_valid(st, "cs_image_store");
    // IMAGE_ATOMIC_ADD (MIMG 17) of v2 at (v0, v1), with GLC (bit 13: the value from before
    // back in v2): a uint image by its T# (type 2D, number format uint), R32ui for the atomic.
    {
        std::vector<uint32_t> atomic = {(0x3Cu << 26) | (17u << 18) | (1u << 13) | (1u << 8), (2u << 8) | 0u, kEndpgm};
        gcn::DrawValues dv;
        dv.user_data[1] = (4u << 26) | (4u << 20);  // number format uint, data format 32
        dv.user_data[3] = (9u << 28) | 04u | (05u << 3) | (06u << 6) | (07u << 9);  // 2D, R G B A
        gcn::TranslateOptions ao = o;
        ao.draw = &dv;
        const auto at = gcn::translate(gcn::decode_program(atomic.data(), atomic.size()), ao);
        CHECK(at.writes_memory);
        CHECK(at.bindings.back().kind == gcn::ShaderBinding::Kind::StorageImage);
        CHECK(at.bindings.back().component == gcn::ImageComponent::Uint);
        CHECK(at.bindings.back().atomic);  // (the renderer binds an R32 view, its stand-in included)
        check_valid(at, "cs_image_atomic_add");
        dv.user_data[1] = (7u << 26) | (4u << 20);  // a float image: refused by name
        CHECK_THROWS_WITH(gcn::translate(gcn::decode_program(atomic.data(), atomic.size()), ao), "atomic on a float image");
        dv.user_data[1] = (4u << 26) | (10u << 20);  // 8_8_8_8: not one 32-bit channel
        CHECK_THROWS_WITH(gcn::translate(gcn::decode_program(atomic.data(), atomic.size()), ao), "data format 10");
    }
    // Integer ops of compute shaders: V_READLANE_B32 (lane in s4), V_MIN3_U32, V_MUL_HI_U32,
    // V_MAD_U64_U32 (VOP3b: v[6:7] = v0 * v1 + v[2:3], carry to s[8:9]).
    std::vector<uint32_t> ints = {vop2(1, 10, 256 + 0, 4)};
    append(ints, vop3(339, 3, 256 + 0, 256 + 1, 256 + 2));
    append(ints, vop3(362, 4, 256 + 0, 256 + 1, 0));
    ints.push_back((0x34u << 26) | (374u << 17) | (8u << 8) | 6u);
    ints.push_back((256u + 0) | ((256u + 1) << 9) | ((256u + 2) << 18));
    ints.push_back(kEndpgm);
    check_valid(gcn::translate(gcn::decode_program(ints.data(), ints.size()), o), "cs_integer_ops");
    // DS_SWIZZLE_B32 v5, v0: quad permute (offset 0x80E4: identity order) and a bit-mask swap
    // Audits: a sample with a LOD clamp translates, and says the clamp is not applied.
    {
        // image_sample_cl v[0:3], v2, s[0:7], s[8:11] dmask:0xf (opcode 33)
        std::vector<uint32_t> clamped = {(0x3Cu << 26) | (33u << 18) | (0xFu << 8), (2u << 21) | (0u << 16) | (0u << 8) | 2u};
        const std::vector<uint32_t> out = exp(0, 0xF, false, true, {0, 1, 2, 3});
        clamped.insert(clamped.end(), out.begin(), out.end());
        clamped.push_back(kEndpgm);
        const auto t = translate_words(clamped, gcn::ShaderKind::Pixel);
        CHECK_EQ(t.audits.size(), std::size_t{1});
        CHECK(!t.audits.empty() && t.audits[0].find("LOD clamp") != std::string::npos);
        // A plain sample has nothing to say.
        std::vector<uint32_t> plain = {(0x3Cu << 26) | (32u << 18) | (0xFu << 8), (2u << 21) | (0u << 16) | (0u << 8) | 2u};
        plain.insert(plain.end(), out.begin(), out.end());
        plain.push_back(kEndpgm);
        CHECK(translate_words(plain, gcn::ShaderKind::Pixel).audits.empty());
    }
    // A pixel shader that spills to LDS (large ones run out of registers): ds_write_b32 at
    // v0 + 512, ds_read_b32 from there. Each invocation gets an array of its own (Private),
    // sized for 64 lanes' dwords past the farthest offset; no Workgroup memory.
    {
        std::vector<uint32_t> spill = {(0x36u << 26) | (13u << 18) | 512u, (1u << 8) | 0u,   // ds_write_b32 v0, v1 offset:512
                                       (0x36u << 26) | (54u << 18) | 512u, (2u << 24) | 0u};  // ds_read_b32 v2, v0 offset:512
        const std::vector<uint32_t> out = exp(0, 0xF, false, true, {2, 2, 2, 2});
        spill.insert(spill.end(), out.begin(), out.end());
        spill.push_back(kEndpgm);
        const auto ps = translate_words(spill, gcn::ShaderKind::Pixel);
        check_valid(ps, "ps_lds_spill");
        bool own = false, workgroup = false;
        uint32_t own_dwords = 0;
        std::vector<std::pair<uint32_t, uint32_t>> constants;  // (id, value) of 32-bit ones
        for (std::size_t i = 5; i < ps.spirv.size(); i += ps.spirv[i] >> 16) {
            const uint32_t op = ps.spirv[i] & 0xFFFFu, n = ps.spirv[i] >> 16;
            if (n == 0) break;
            if (op == 59 && n >= 4 && ps.spirv[i + 3] == 6) own = true;        // OpVariable, Private
            if (op == 59 && n >= 4 && ps.spirv[i + 3] == 4) workgroup = true;  // OpVariable, Workgroup
            if (op == 43 && n == 4) constants.emplace_back(ps.spirv[i + 2], ps.spirv[i + 3]);  // OpConstant
            if (op == 28 && n == 4) {  // OpTypeArray: its length is a constant's id
                for (const auto& [id, value] : constants) {
                    if (id == ps.spirv[i + 3] && value == (64u * 4 + 512 + 8 + 3) / 4) own_dwords = value;
                }
            }
        }
        CHECK(own);
        CHECK(!workgroup);
        CHECK_EQ(own_dwords, 194u);  // (256 + 512 + 8 bytes)
        // LDS counters (not the GDS's) have no meaning there.
        std::vector<uint32_t> counter = {(0x36u << 26) | (62u << 18) | 4u, (3u << 24), kEndpgm};  // ds_append v3 offset:4
        CHECK_THROWS_WITH(translate_words(counter, gcn::ShaderKind::Pixel), "LDS counters outside compute");
    }
    // of neighbours (XOR 1): lane exchanges without LDS, in a pixel shader too.
    std::vector<uint32_t> swz = {(0x36u << 26) | (53u << 18) | 0x80E4u, (5u << 24) | 0u,
                                 (0x36u << 26) | (53u << 18) | (1u << 10), (6u << 24) | 0u, kEndpgm};
    check_valid(gcn::translate(gcn::decode_program(swz.data(), swz.size()), o), "cs_ds_swizzle");
    o.compute_rsrc2 = (1u << 7) | (1u << 15);
    // Without LDS (LDS_SIZE 0) the LDS access is refused.
    o.compute_rsrc2 = 1u << 7;
    CHECK_THROWS_WITH(gcn::translate(gcn::decode_program(w.data(), w.size()), o), "LDS access without LDS");
}

TEST_CASE(double_precision_arithmetic_translates) {
    // v[2:3] = double(5); v[2:3] *= 2.0; v[4:5] = fma(v[2:3], v[2:3], v[2:3]); v0 = float(v[4:5]).
    std::vector<uint32_t> w = {vop1(4, 2, 133)};                     // v_cvt_f64_i32 v[2:3], 5
    append(w, vop3(357, 2, 256 + 2, 244, 0));                         // v_mul_f64 v[2:3], v[2:3], 2.0
    append(w, vop3(332, 4, 256 + 2, 256 + 2, 256 + 2));               // v_fma_f64 v[4:5], ...
    w.push_back(vop1(15, 0, 256 + 4));                                // v_cvt_f32_f64 v0, v[4:5]
    append(w, exp(0, 0xF, false, true, {0, 0, 0, 0}));
    w.push_back(kEndpgm);
    const auto program = gcn::decode_program(w.data(), w.size());
    CHECK_EQ(std::string(program[0].name), std::string("V_CVT_F64_I32"));
    CHECK_EQ(std::string(program[1].name), std::string("V_MUL_F64"));
    CHECK_EQ(std::string(program[2].name), std::string("V_FMA_F64"));
    CHECK_EQ(std::string(program[3].name), std::string("V_CVT_F32_F64"));
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Pixel;
    const auto t = gcn::translate(program, o);
    CHECK(has_opcode(t.spirv, 115));  // OpFConvert
    check_valid(t, "ps_f64");
}

TEST_CASE(compressed_exports_follow_the_targets_export_format) {
    // exp mrt0, v1, v0 compr: two registers of packed 16-bit pairs. SPI_SHADER_COL_FORMAT says
    // what they hold: half floats, or the normalized integers V_CVT_PKNORM_* packs.
    std::vector<uint32_t> w = exp(0, 0xF, true, true, {1, 0, 0, 0});
    w.push_back(kEndpgm);
    const auto program = gcn::decode_program(w.data(), w.size());
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Pixel;
    using Packed = gcn::TranslateOptions::Packed;
    const auto halves = gcn::translate(program, o);
    CHECK(has_ext_inst(halves.spirv, 62));  // GLSL.std.450 UnpackHalf2x16
    o.mrt_packed[0] = Packed::Unorm;
    const auto unorm = gcn::translate(program, o);
    CHECK(has_ext_inst(unorm.spirv, 61));  // UnpackUnorm2x16
    CHECK(!has_ext_inst(unorm.spirv, 62));
    check_valid(unorm, "ps_export_unorm16");
    o.mrt_packed[0] = Packed::Snorm;
    const auto snorm = gcn::translate(program, o);
    CHECK(has_ext_inst(snorm.spirv, 60));  // UnpackSnorm2x16
    check_valid(snorm, "ps_export_snorm16");
    // Another target's format does not apply.
    o.mrt_packed[0] = Packed::Half;
    o.mrt_packed[1] = Packed::Unorm;
    CHECK(has_ext_inst(gcn::translate(program, o).spirv, 62));
    o.mrt_packed[0] = Packed::Uint;
    CHECK_THROWS_WITH(gcn::translate(program, o), "compressed export of 16-bit integers");
}

namespace {
// Whether a variable is decorated BuiltIn (OpDecorate 71, decoration 11) `builtin`.
bool has_builtin(const std::vector<uint32_t>& spirv, uint32_t builtin) {
    for (std::size_t i = 5; i < spirv.size() && (spirv[i] >> 16) != 0; i += spirv[i] >> 16) {
        if ((spirv[i] & 0xFFFFu) == 71 && (spirv[i] >> 16) == 4 && spirv[i + 2] == 11 && spirv[i + 3] == builtin) return true;
    }
    return false;
}
}  // namespace

TEST_CASE(pixel_shaders_start_with_the_rasterizers_values) {
    // SPI_PS_INPUT_ADDR: perspective center (v0, v1), then position x and y (v2, v3), w (v4)
    // and front face (v5). The program exports them.
    std::vector<uint32_t> w = exp(0, 0xF, false, true, {2, 3, 4, 5});
    w.push_back(kEndpgm);
    const auto program = gcn::decode_program(w.data(), w.size());
    gcn::TranslateOptions o;
    o.kind = gcn::ShaderKind::Pixel;
    const auto none = gcn::translate(program, o);
    CHECK(!has_builtin(none.spirv, 15));  // FragCoord
    CHECK(!has_builtin(none.spirv, 17));  // FrontFacing
    o.ps_input_addr = (1u << 1) | (1u << 8) | (1u << 9) | (1u << 11) | (1u << 12);
    const auto t = gcn::translate(program, o);
    CHECK(has_builtin(t.spirv, 15));
    CHECK(has_builtin(t.spirv, 17));
    CHECK(has_opcode(t.spirv, 136));  // OpFDiv: w is the reciprocal of FragCoord.w
    check_valid(t, "ps_rasterizer_inputs");
    // Position only: no facing input, no division.
    o.ps_input_addr = (1u << 8) | (1u << 9) | (1u << 15);
    const auto position = gcn::translate(program, o);
    CHECK(has_builtin(position.spirv, 15));
    CHECK(!has_builtin(position.spirv, 17));
    CHECK(!has_opcode(position.spirv, 136));
    CHECK(has_opcode(position.spirv, 109));  // OpConvertFToU: the fixed-point position
    check_valid(position, "ps_rasterizer_position");
}

namespace {
// Whether an OpDecorate (71) gives some id `decoration` (no literals).
bool has_decoration(const std::vector<uint32_t>& spirv, uint32_t decoration) {
    for (std::size_t i = 5; i < spirv.size() && (spirv[i] >> 16) != 0; i += spirv[i] >> 16) {
        if ((spirv[i] & 0xFFFFu) == 71 && (spirv[i] >> 16) == 3 && spirv[i + 2] == decoration) return true;
    }
    return false;
}
}  // namespace

TEST_CASE(vertex_shaders_compute_positions_unfused) {
    // v_mac_f32 v1, v0, v0; exp pos0, v1, v1, v1, v1. A depth pre-pass and a later pass must
    // get bit-identical positions: the multiply and the add stay separate (NoContraction, 42)
    // and the position is Invariant (18). Pixel shaders keep the driver's freedom.
    std::vector<uint32_t> w{vop2(31, 1, 256, 0)};
    for (uint32_t x : exp(12, 0xF, false, true, {1, 1, 1, 1})) w.push_back(x);
    w.push_back(kEndpgm);
    const auto vs = translate_words(w, gcn::ShaderKind::Vertex);
    CHECK(has_decoration(vs.spirv, 42));
    CHECK(has_decoration(vs.spirv, 18));
    check_valid(vs, "vs_unfused");
    std::vector<uint32_t> p{vop2(31, 1, 256, 0)};
    for (uint32_t x : exp(0, 0xF, false, true, {1, 1, 1, 1})) p.push_back(x);
    p.push_back(kEndpgm);
    CHECK(!has_decoration(translate_words(p, gcn::ShaderKind::Pixel).spirv, 42));
    // v_mac_legacy_f32 v1, v0, v0 (opcode 6): the DX9 product (0 * anything = 0) plus v1.
    std::vector<uint32_t> l{vop2(6, 1, 256, 0)};
    for (uint32_t x : exp(0, 0xF, false, true, {1, 1, 1, 1})) l.push_back(x);
    l.push_back(kEndpgm);
    check_valid(translate_words(l, gcn::ShaderKind::Pixel), "ps_mac_legacy");
    // v_mad_legacy_f32 v1, v0, v0, v0 (VOP3 320): the same, with a third source.
    std::vector<uint32_t> ml = vop3(320, 1, 256, 256, 256);
    for (uint32_t x : exp(0, 0xF, false, true, {1, 1, 1, 1})) ml.push_back(x);
    ml.push_back(kEndpgm);
    check_valid(translate_words(ml, gcn::ShaderKind::Pixel), "ps_mad_legacy");
    // v_cvt_f32_f16 v1, v0 (VOP1 11), then v_lshl_b64 v[2:3], v[0:1], v1 (VOP3 353).
    std::vector<uint32_t> hs{vop1(11, 1, 256 + 0), vop1(10, 1, 256 + 1)};  // then v_cvt_f16_f32 v1, v1 (VOP1 10)
    append(hs, vop3(353, 2, 256 + 0, 256 + 1, 0));
    for (uint32_t x : exp(0, 0xF, false, true, {1, 2, 3, 1})) hs.push_back(x);
    hs.push_back(kEndpgm);
    check_valid(translate_words(hs, gcn::ShaderKind::Pixel), "ps_half_and_shift64");
    // s_brev_b32 s4, s0; s_bitset0_b32 s4, s1 (SOP1 11, 27); v_bfrev_b32 v1, s4 (VOP1 56);
    // v_cmp_lg_u64 vcc, v[0:1], v[2:3] (VOPC 229); v_cndmask_b32 v1, v1, v0 (VOP2 0).
    std::vector<uint32_t> bits = {sop1(11, 4, 0), sop1(27, 4, 1), vop1(56, 1, 4), vopc(229, 256 + 0, 2), vop2(0, 1, 256 + 1, 0),
                                  vop2(34, 1, 4, 1),   // v_bcnt_u32_b32 v1, s4, v1 (VOP2 34)
                                  vop2(43, 1, 256 + 1, 0),   // v_ldexp_f32 v1, v1, v0 (VOP2 43)
                                  sop1(3, 124, 129),          // s_mov_b32 m0, 1
                                  vop1(67, 1, 256 + 0),       // v_movrels_b32 v1, v[0 + m0]
                                  vop1(66, 2, 256 + 1),       // v_movreld_b32 v[2 + m0], v1
                                  sop2(31, 6, 0, 1),          // s_lshl_b64 s[6:7], s[0:1], s1 (SOP2 31)
                                  vop1(14, 1, 6)};            // v_cvt_off_f32_i4 v1, s6 (VOP1 14)
    for (uint32_t x : exp(0, 0xF, false, true, {1, 1, 1, 1})) bits.push_back(x);
    bits.push_back(kEndpgm);
    check_valid(translate_words(bits, gcn::ShaderKind::Pixel), "ps_bit_ops");
    // v_rcp_clamp / v_rcp_legacy / v_rsq_clamp / v_rsq_legacy v1, v0 (40, 41, 44, 45): an
    // infinite result becomes +-max_float or +-0.
    for (const uint32_t op : {40u, 41u, 44u, 45u}) {
        std::vector<uint32_t> c{vop1(op, 1, 256 + 0)};
        for (uint32_t x : exp(0, 0xF, false, true, {1, 1, 1, 1})) c.push_back(x);
        c.push_back(kEndpgm);
        check_valid(translate_words(c, gcn::ShaderKind::Pixel), "ps_rcp_rsq_variants");
    }
}

TEST_CASE(vertex_shaders_start_with_the_vertex_and_instance_index) {
    // v0 is the vertex index and v3 the instance index: programs load per-instance data (each
    // copy's transform) by it. exp pos0, v0, v3, v3, v3.
    std::vector<uint32_t> w = exp(12, 0xF, false, true, {0, 3, 3, 3});
    w.push_back(kEndpgm);
    const auto t = translate_words(w, gcn::ShaderKind::Vertex);
    CHECK(has_builtin(t.spirv, 42));  // VertexIndex
    CHECK(has_builtin(t.spirv, 43));  // InstanceIndex
    check_valid(t, "vs_instance_index");
    // Pixel shaders have neither.
    std::vector<uint32_t> p = exp(0, 0xF, false, true, {0, 0, 0, 0});
    p.push_back(kEndpgm);
    CHECK(!has_builtin(translate_words(p, gcn::ShaderKind::Pixel).spirv, 43));
}
