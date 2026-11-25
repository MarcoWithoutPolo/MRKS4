#pragma once
// GCN shader instruction decoder (Sea Islands / GFX7, the PS4 GPU's instruction set).
//
// Stage G3 (docs/gpu.md) translates the programs titles bind into SPIR-V; this is its first
// step: turning a program's 32-bit words into instructions with named opcodes and decoded
// fields. Encodings come from AMD's public "Sea Islands Series Instruction Set Architecture"
// (chapter 13, Microcode Formats); the places where that document is wrong, and how titles'
// shaders show it, are listed in docs/gpu.md. Opcode names come from
// libs/libSceGnmDriver/data/gcn_opcodes.csv.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "ps4/common.hpp"

namespace ps4::gcn {

/// Microcode formats (the order matches tools/gcn_opcodes.py).
enum class Format : uint8_t { SOP2, SOPK, SOP1, SOPC, SOPP, SMRD, VOP2, VOP1, VOPC, VOP3, VINTRP, DS, MUBUF, MTBUF, MIMG, FLAT, EXP };

/// Source operand codes: 8 bits in scalar fields, 9 bits in vector source fields.
namespace operand {
inline constexpr uint32_t kSgprLast = 103;          // 0-103: s0-s103
inline constexpr uint32_t kVccLo = 106, kVccHi = 107;
inline constexpr uint32_t kTbaLo = 108, kTbaHi = 109, kTmaLo = 110, kTmaHi = 111;
inline constexpr uint32_t kTtmpFirst = 112, kTtmpLast = 123;
inline constexpr uint32_t kM0 = 124;
inline constexpr uint32_t kExecLo = 126, kExecHi = 127;
inline constexpr uint32_t kZero = 128;               // integer 0
inline constexpr uint32_t kIntPosFirst = 129, kIntPosLast = 192;  // 1 .. 64
inline constexpr uint32_t kIntNegFirst = 193, kIntNegLast = 208;  // -1 .. -16
inline constexpr uint32_t kFloatFirst = 240, kFloatLast = 247;    // 0.5 -0.5 1 -1 2 -2 4 -4
inline constexpr uint32_t kVccz = 251, kExecz = 252, kScc = 253;
inline constexpr uint32_t kLdsDirect = 254;          // vector sources only
inline constexpr uint32_t kLiteral = 255;            // a 32-bit literal follows the instruction
inline constexpr uint32_t kVgprFirst = 256;          // 256-511: v0-v255
}  // namespace operand

// Memory instruction flag bits (Instruction::flags).
inline constexpr uint16_t kFlagOffen = 1u << 0, kFlagIdxen = 1u << 1, kFlagGlc = 1u << 2, kFlagSlc = 1u << 3,
                          kFlagTfe = 1u << 4, kFlagAddr64 = 1u << 5, kFlagLds = 1u << 6, kFlagUnorm = 1u << 7,
                          kFlagDa = 1u << 8, kFlagR128 = 1u << 9, kFlagLwe = 1u << 10, kFlagGds = 1u << 11;

struct Instruction {
    Format format{};
    uint16_t opcode = 0;     // within the format (VOP3: 0-511)
    const char* name = "";   // from the ISA opcode tables
    uint8_t size = 1;        // dwords, including a literal
    uint32_t words[2] = {};  // the encoding (64-bit formats use both)
    bool has_literal = false;
    uint32_t literal = 0;

    // Operands, as operand codes (see ps4::gcn::operand); unused fields are 0.
    uint32_t dst = 0;         // SDST, VDST (VGPR number) or, for VOPC in VOP3, the SGPR result
    uint32_t src[3] = {};     // vector instructions: 9-bit codes (VGPRs from 256); scalar: 8-bit
    uint32_t sdst = 0;        // VOP3b: scalar carry / condition destination
    int32_t simm16 = 0;       // SOPK, SOPP (sign-extended)

    // VOP3 modifiers (bit n applies to source n).
    uint8_t abs = 0, neg = 0, omod = 0;
    bool clamp = false;

    // Memory.
    uint32_t offset = 0;      // SMRD (dwords or SGPR), MUBUF/MTBUF (bytes), DS offset0 | offset1 << 8
    bool imm = false;         // SMRD: offset is an immediate
    uint8_t sbase = 0;        // SMRD: first SGPR of the base (even)
    uint8_t vaddr = 0, vdata = 0, srsrc = 0, ssamp = 0, soffset = 0;  // srsrc / ssamp: first SGPR
    uint8_t dfmt = 0, nfmt = 0, dmask = 0;
    uint16_t flags = 0;       // kFlag*
    uint8_t data1 = 0;        // DS second data VGPR

    // VINTRP.
    uint8_t attr = 0, attr_chan = 0;

    // EXP.
    uint8_t exp_en = 0, exp_target = 0;
    bool exp_compr = false, exp_done = false, exp_vm = false;
    uint8_t exp_src[4] = {};
};

/// Name of `opcode` in `format` (VOP3 opcodes 0-255 / 256-319 / 384-511 are the VOPC / VOP2 /
/// VOP1 instructions), or nullptr when the ISA tables have none.
PS4_API const char* opcode_name(Format format, uint16_t opcode);
PS4_API const char* format_name(Format format);

/// Decodes the instruction at code[pos]. Throws std::runtime_error for an unknown encoding or
/// opcode, or an instruction running past `count`.
PS4_API Instruction decode(const uint32_t* code, std::size_t count, std::size_t pos);
/// Decodes from the start up to and including the first S_ENDPGM that no earlier branch
/// jumps past (programs may end early on one path and continue after it).
PS4_API std::vector<Instruction> decode_program(const uint32_t* code, std::size_t count);

/// Text of an operand code ("s4", "v7", "vcc_lo", "-2", "0.5", "0x3f800000" for a literal...).
PS4_API std::string operand_text(uint32_t code, uint32_t literal);
/// One line of disassembly, for diagnostics ("v_mov_b32 v0, 0").
PS4_API std::string disassemble(const Instruction& inst);

}  // namespace ps4::gcn
