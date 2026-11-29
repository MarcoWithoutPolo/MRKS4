// Tests for the GCN instruction decoder (libSceGnmDriver, include/ps4/gcn.h).
//
// Instructions are encoded here from the field layouts of AMD's Sea Islands ISA (chapter 13),
// so no title's shader is needed.

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "ps4/gcn.h"
#include "test_framework.hpp"

namespace gcn = ps4::gcn;

namespace {

constexpr uint32_t kEndpgm = 0xBF810000u;

uint32_t sop1(uint32_t op, uint32_t sdst, uint32_t ssrc0) { return (0x17Du << 23) | (sdst << 16) | (op << 8) | ssrc0; }
uint32_t sop2(uint32_t op, uint32_t sdst, uint32_t s0, uint32_t s1) { return (2u << 30) | (op << 23) | (sdst << 16) | (s1 << 8) | s0; }
uint32_t sopp(uint32_t op, uint16_t imm) { return (0x17Fu << 23) | (op << 16) | imm; }
uint32_t sopk(uint32_t op, uint32_t sdst, uint16_t imm) { return (0xBu << 28) | (op << 23) | (sdst << 16) | imm; }
uint32_t smrd(uint32_t op, uint32_t sdst, uint32_t sbase_pair, bool imm, uint32_t offset) {
    return (0x18u << 27) | (op << 22) | (sdst << 15) | (sbase_pair << 9) | (imm ? 1u << 8 : 0u) | offset;
}
uint32_t vop1(uint32_t op, uint32_t vdst, uint32_t src0) { return (0x3Fu << 25) | (vdst << 17) | (op << 9) | src0; }
uint32_t vop2(uint32_t op, uint32_t vdst, uint32_t src0, uint32_t vsrc1) { return (op << 25) | (vdst << 17) | (vsrc1 << 9) | src0; }
uint32_t vopc(uint32_t op, uint32_t src0, uint32_t vsrc1) { return (0x3Eu << 25) | (op << 17) | (vsrc1 << 9) | src0; }

}  // namespace

TEST_CASE(decode_scalar_formats) {
    // s_mov_b32 s5, 0x12345678 (literal) / s_add_u32 s0, s1, -3 / s_movk_i32 s2, 0xfffe
    const std::vector<uint32_t> code = {sop1(3, 5, 255), 0x12345678u, sop2(0, 0, 1, 195), sopk(0, 2, 0xFFFE),
                                        smrd(10, 4, 2, true, 0x10), smrd(0, 7, 1, false, 9), sopp(12, 0x0F70), kEndpgm};
    const auto prog = gcn::decode_program(code.data(), code.size());  // decode_program
    CHECK_EQ(prog.size(), 7u);
    CHECK_EQ(std::string(prog[0].name), std::string("S_MOV_B32"));
    CHECK(prog[0].format == gcn::Format::SOP1);
    CHECK(prog[0].has_literal);
    CHECK_EQ(prog[0].literal, 0x12345678u);
    CHECK_EQ(prog[0].size, 2u);
    CHECK_EQ(gcn::disassemble(prog[0]), std::string("s_mov_b32 s5, 0x12345678"));  // disassemble
    CHECK_EQ(gcn::disassemble(prog[1]), std::string("s_add_u32 s0, s1, -3"));
    CHECK_EQ(prog[2].simm16, -2);  // SOPK immediates are signed
    CHECK(prog[3].format == gcn::Format::SMRD);
    CHECK_EQ(gcn::disassemble(prog[3]), std::string("s_buffer_load_dwordx4 s[4:7], s[4:7], 0x10"));
    CHECK_EQ(gcn::disassemble(prog[4]), std::string("s_load_dword s7, s[2:3], s9"));  // offset from an SGPR
    CHECK_EQ(gcn::disassemble(prog[5]), std::string("s_waitcnt 0xf70"));
    CHECK_EQ(std::string(prog[6].name), std::string("S_ENDPGM"));
}

TEST_CASE(decode_vector_alu_formats) {
    const std::vector<uint32_t> code = {
        vop1(1, 0, 128),             // v_mov_b32 v0, 0
        vop2(8, 3, 256 + 1, 2),      // v_mul_f32 v3, v1, v2
        vop2(32, 4, 256 + 5, 6), 0x3F800000u,  // v_madmk_f32 v4, v5, v6, 1.0 (literal always present)
        vopc(0x81, 242, 7),          // v_cmp_lt_i32 vcc, 1.0, v7
        // v_mad_f32 v8, |v1|, -v2, v3 clamp (VOP3, opcode 321)
        (0x34u << 26) | (321u << 17) | (1u << 11) | (1u << 8) | 8u, (2u << 29) | ((256u + 3) << 18) | ((256u + 2) << 9) | (256u + 1),
        // v_add_i32 v9, s[10:11], v1, v2 (VOP3b, opcode 293: scalar carry out)
        (0x34u << 26) | (293u << 17) | (10u << 8) | 9u, ((256u + 2) << 9) | (256u + 1),
        // v_cmp_eq_f32 s[12:13], v1, 0.5 (VOPC in VOP3, opcode 2)
        (0x34u << 26) | (2u << 17) | 12u, (240u << 9) | (256u + 1),
        kEndpgm};
    const auto prog = gcn::decode_program(code.data(), code.size());
    CHECK_EQ(prog.size(), 8u);
    CHECK_EQ(gcn::disassemble(prog[0]), std::string("v_mov_b32 v0, 0"));
    CHECK_EQ(gcn::disassemble(prog[1]), std::string("v_mul_f32 v3, v1, v2"));
    CHECK(prog[2].has_literal);
    CHECK_EQ(prog[2].size, 2u);
    CHECK_EQ(gcn::disassemble(prog[2]), std::string("v_madmk_f32 v4, v5, v6, 0x3f800000"));
    CHECK_EQ(gcn::disassemble(prog[3]), std::string("v_cmp_lt_i32 vcc, 1.0, v7"));
    CHECK(prog[4].format == gcn::Format::VOP3);
    CHECK_EQ(prog[4].abs, 1u);
    CHECK_EQ(prog[4].neg, 2u);
    CHECK(prog[4].clamp);
    CHECK_EQ(gcn::disassemble(prog[4]), std::string("v_mad_f32 v8, |v1|, -v2, v3 clamp"));
    CHECK_EQ(prog[5].sdst, 10u);
    CHECK_EQ(gcn::disassemble(prog[5]), std::string("v_add_i32 v9, s[10:11], v1, v2"));
    CHECK_EQ(gcn::disassemble(prog[6]), std::string("v_cmp_eq_f32 s[12:13], v1, 0.5"));
    CHECK_EQ(std::string(gcn::opcode_name(gcn::Format::VOP3, 384 + 1)), std::string("V_MOV_B32"));  // opcode_name
    CHECK_EQ(std::string(gcn::opcode_name(gcn::Format::VOP3, 256 + 8)), std::string("V_MUL_F32"));
    CHECK(gcn::opcode_name(gcn::Format::VOP3, 256 + 32) == nullptr);  // V_MADMK needs its literal
}

TEST_CASE(decode_memory_interp_and_export_formats) {
    const std::vector<uint32_t> code = {
        // v_interp_p1_f32 v2, v0, attr1.y
        (0x32u << 26) | (2u << 18) | (0u << 16) | (1u << 10) | (1u << 8) | 0u,
        // tbuffer_load_format_xyzw v[1:4], v0, s[4:7], 0 idxen, dfmt 14 nfmt 7
        (0x3Au << 26) | (7u << 23) | (14u << 19) | (3u << 16) | (1u << 13), (128u << 24) | (1u << 16) | (1u << 8) | 0u,
        // buffer_load_dword v5, v6, s[8:11], s2 offen offset:16
        (0x38u << 26) | (12u << 18) | (1u << 12) | 16u, (2u << 24) | (2u << 16) | (5u << 8) | 6u,
        // image_sample v[0:3], v2, s[0:7], s[8:11] dmask:0xf
        (0x3Cu << 26) | (32u << 18) | (0xFu << 8), (2u << 21) | (0u << 16) | (0u << 8) | 2u,
        // ds_read_b32 v1, v0 offset:8
        (0x36u << 26) | (54u << 18) | 8u, (1u << 24) | 0u,
        // exp pos0, v1, v2, v3, v4 done
        (0x3Eu << 26) | (1u << 11) | (12u << 4) | 0xFu, (4u << 24) | (3u << 16) | (2u << 8) | 1u,
        kEndpgm};
    const auto prog = gcn::decode_program(code.data(), code.size());
    CHECK_EQ(prog.size(), 7u);
    CHECK_EQ(gcn::disassemble(prog[0]), std::string("v_interp_p1_f32 v2, v0, attr1.y"));
    CHECK(prog[1].format == gcn::Format::MTBUF);
    CHECK_EQ(prog[1].dfmt, 14u);
    CHECK_EQ(prog[1].nfmt, 7u);
    CHECK_EQ(prog[1].srsrc, 4u);
    CHECK_EQ(gcn::disassemble(prog[1]), std::string("tbuffer_load_format_xyzw v[1:4], v0, s[4:7], 0 format:[14,7] idxen"));
    CHECK_EQ(gcn::disassemble(prog[2]), std::string("buffer_load_dword v5, v6, s[8:11], s2 offset:16 offen"));
    CHECK_EQ(prog[3].ssamp, 8u);
    CHECK_EQ(gcn::disassemble(prog[3]), std::string("image_sample v[0:3], v2, s[0:7], s[8:11] dmask:0xf"));
    CHECK_EQ(gcn::disassemble(prog[4]), std::string("ds_read_b32 v1, v0, v0 offset:8"));
    CHECK(prog[5].exp_done);
    CHECK_EQ(gcn::disassemble(prog[5]), std::string("exp pos0, v1, v2, v3, v4 done"));
    // The gathers are numbered like the samples without the derivative forms (data/gcn_opcodes.csv
    // says why the ISA reference's table is not followed there): 71 is the gather at level 0, as
    // 87 is the one with offsets; 72 and 73 are the compares; 66 and 67 name nothing.
    auto image_name = [](uint32_t op) {
        const std::vector<uint32_t> one = {(0x3Cu << 26) | (op << 18) | (1u << 8), (2u << 21) | 2u, kEndpgm};
        return gcn::disassemble(gcn::decode_program(one.data(), one.size())[0]).substr(0, 22);
    };
    CHECK_EQ(image_name(71).substr(0, 17), std::string("image_gather4_lz "));
    CHECK_EQ(image_name(87).substr(0, 19), std::string("image_gather4_lz_o "));
    CHECK_EQ(image_name(68).substr(0, 16), std::string("image_gather4_l "));
    CHECK_EQ(image_name(72).substr(0, 16), std::string("image_gather4_c "));
    CHECK_EQ(image_name(73).substr(0, 19), std::string("image_gather4_c_cl "));
    CHECK_EQ(image_name(76).substr(0, 18), std::string("image_gather4_c_l "));
    const std::vector<uint32_t> reserved = {(0x3Cu << 26) | (66u << 18) | (1u << 8), (2u << 21) | 2u, kEndpgm};
    CHECK_THROWS_WITH(gcn::decode_program(reserved.data(), reserved.size()), "unknown MIMG opcode 66");
}

TEST_CASE(decode_rejects_what_it_does_not_know) {
    const uint32_t unknown_format[] = {0xD4000000u};  // leading bits 110101: no format
    CHECK_THROWS_WITH(gcn::decode(unknown_format, 1, 0), "unknown microcode format");  // decode
    const uint32_t reserved_opcode[] = {sopp(3, 0)};  // SOPP opcode 3 is reserved
    CHECK_THROWS_WITH(gcn::decode(reserved_opcode, 1, 0), "unknown SOPP opcode 3");
    const uint32_t cut_literal[] = {sop1(3, 0, 255)};
    CHECK_THROWS_WITH(gcn::decode(cut_literal, 1, 0), "literal constant cut off");
    const uint32_t cut_vop3[] = {(0x34u << 26) | (321u << 17)};
    CHECK_THROWS_WITH(gcn::decode(cut_vop3, 1, 0), "cut off");
    const uint32_t vop3_literal[] = {(0x34u << 26) | (321u << 17), 255u};
    CHECK_THROWS_WITH(gcn::decode(vop3_literal, 2, 0), "cannot take a literal");
    const uint32_t no_end[] = {vop1(1, 0, 128)};
    CHECK_THROWS_WITH(gcn::decode_program(no_end, 1), "without S_ENDPGM");
    CHECK_EQ(gcn::operand_text(gcn::operand::kExecLo, 0), std::string("exec_lo"));  // operand_text
    CHECK_EQ(gcn::operand_text(200, 0), std::string("-8"));
    CHECK_EQ(gcn::operand_text(256 + 255, 0), std::string("v255"));
    CHECK_EQ(std::string(gcn::format_name(gcn::Format::MIMG)), std::string("MIMG"));
}

TEST_CASE(decode_program_reads_past_an_early_end) {
    // s_cbranch_scc0 over an early S_ENDPGM: the program continues after it.
    const std::vector<uint32_t> code = {(0x17Fu << 23) | (4u << 16) | 1u, kEndpgm, (0x3Fu << 25) | (1u << 9) | 128u, kEndpgm};
    CHECK_EQ(gcn::decode_program(code.data(), code.size()).size(), 4u);
}

int main() { return tf::run_all(); }
