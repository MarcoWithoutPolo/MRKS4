// GCN instruction decoder (see include/ps4/gcn.h).

#include "ps4/gcn.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <stdexcept>

#include "gcn_opcodes.hpp"

namespace ps4::gcn {
namespace {

uint32_t bits(uint32_t w, unsigned hi, unsigned lo) { return (w >> lo) & ((1u << (hi - lo + 1)) - 1u); }

std::string hex(uint32_t v) {
    char b[16];
    std::snprintf(b, sizeof b, "0x%x", v);
    return b;
}

[[noreturn]] void fail(std::size_t pos, uint32_t word, const std::string& what) {
    throw std::runtime_error("GCN instruction at dword " + std::to_string(pos) + " (" + hex(word) + "): " + what);
}

// Identifies the microcode format from the leading bits of the first word.
bool detect(uint32_t w, Format* f) {
    if ((w >> 31) == 0) {
        const uint32_t top7 = w >> 25;
        *f = top7 == 0x3F ? Format::VOP1 : top7 == 0x3E ? Format::VOPC : Format::VOP2;
        return true;
    }
    if ((w >> 30) == 2) {
        switch (w >> 23) {
            case 0x17D: *f = Format::SOP1; return true;
            case 0x17E: *f = Format::SOPC; return true;
            case 0x17F: *f = Format::SOPP; return true;
            default: break;
        }
        *f = (w >> 28) == 0xB ? Format::SOPK : Format::SOP2;
        return true;
    }
    if ((w >> 27) == 0x18) {
        *f = Format::SMRD;
        return true;
    }
    switch (w >> 26) {
        case 0x34: *f = Format::VOP3; return true;
        case 0x32: *f = Format::VINTRP; return true;
        case 0x36: *f = Format::DS; return true;
        case 0x37: *f = Format::FLAT; return true;
        case 0x38: *f = Format::MUBUF; return true;
        case 0x3A: *f = Format::MTBUF; return true;
        case 0x3C: *f = Format::MIMG; return true;
        case 0x3E: *f = Format::EXP; return true;
        default: return false;
    }
}

bool is_64bit(Format f) {
    switch (f) {
        case Format::VOP3:
        case Format::DS:
        case Format::MUBUF:
        case Format::MTBUF:
        case Format::MIMG:
        case Format::EXP:
        case Format::FLAT: return true;
        default: return false;
    }
}

// VOP3 opcodes in the "b" layout (a scalar destination instead of ABS / CLAMP).
bool is_vop3b(uint16_t op) { return (op >= 293 && op <= 298) || op == 365 || op == 366 || op == 374 || op == 375; }

std::string lower(const char* s) {
    std::string r(s);
    std::transform(r.begin(), r.end(), r.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return r;
}

bool ends_with(const std::string& s, const char* suffix) {
    const std::string x(suffix);
    return s.size() >= x.size() && s.compare(s.size() - x.size(), x.size(), x) == 0;
}

// Registers a scalar operand of `count` dwords: "s4" or "s[4:5]".
std::string sreg(uint32_t code, unsigned count, uint32_t literal) {
    if (count <= 1 || code > operand::kSgprLast) {
        if (count == 2 && code == operand::kVccLo) return "vcc";
        if (count == 2 && code == operand::kExecLo) return "exec";
        return operand_text(code, literal);
    }
    return "s[" + std::to_string(code) + ":" + std::to_string(code + count - 1) + "]";
}

std::string vreg(uint32_t v, unsigned count) {
    if (count <= 1) return "v" + std::to_string(v);
    return "v[" + std::to_string(v) + ":" + std::to_string(v + count - 1) + "]";
}

unsigned scalar_width(const std::string& name) {
    return ends_with(name, "_b64") || ends_with(name, "_i64") || ends_with(name, "_u64") ? 2u : 1u;
}

}  // namespace

const char* format_name(Format format) {
    static const char* const names[] = {"SOP2", "SOPK", "SOP1", "SOPC", "SOPP",  "SMRD",  "VOP2", "VOP1", "VOPC",
                                        "VOP3", "VINTRP", "DS", "MUBUF", "MTBUF", "MIMG", "FLAT", "EXP"};
    return names[static_cast<int>(format)];
}

const char* opcode_name(Format format, uint16_t opcode) {
    if (format == Format::EXP) return "EXP";
    if (format == Format::VOP3) {
        if (opcode < 256) return opcode_name(Format::VOPC, opcode);
        if (opcode < 320) return opcode == 256 + 32 || opcode == 256 + 33 ? nullptr  // MADMK / MADAK need a literal
                                                                           : opcode_name(Format::VOP2, opcode - 256);
        if (opcode >= 384) return opcode_name(Format::VOP1, opcode - 384);
    }
    const OpcodeName* begin = kOpcodeNames;
    const OpcodeName* end = kOpcodeNames + kOpcodeNameCount;
    const auto it = std::lower_bound(begin, end, std::pair{format, opcode}, [](const OpcodeName& e, const auto& key) {
        return e.format != key.first ? e.format < key.first : e.opcode < key.second;
    });
    return it != end && it->format == format && it->opcode == opcode ? it->name : nullptr;
}

Instruction decode(const uint32_t* code, std::size_t count, std::size_t pos) {
    if (code == nullptr || pos >= count) throw std::out_of_range("GCN decode past the end of the program");
    const uint32_t w = code[pos];
    Instruction in;
    if (!detect(w, &in.format)) fail(pos, w, "unknown microcode format");
    in.words[0] = w;
    in.size = 1;
    if (is_64bit(in.format)) {
        if (pos + 1 >= count) fail(pos, w, std::string(format_name(in.format)) + " instruction cut off");
        in.words[1] = code[pos + 1];
        in.size = 2;
    }
    const uint32_t w1 = in.words[1];
    bool literal = false;
    switch (in.format) {
        case Format::SOP2:
            in.src[0] = bits(w, 7, 0);
            in.src[1] = bits(w, 15, 8);
            in.dst = bits(w, 22, 16);
            in.opcode = static_cast<uint16_t>(bits(w, 29, 23));
            literal = in.src[0] == operand::kLiteral || in.src[1] == operand::kLiteral;
            break;
        case Format::SOPK:
            in.simm16 = static_cast<int16_t>(bits(w, 15, 0));
            in.dst = bits(w, 22, 16);
            in.opcode = static_cast<uint16_t>(bits(w, 27, 23));
            literal = in.opcode == 21;  // S_SETREG_IMM32_B32 carries its value as a literal
            break;
        case Format::SOP1:
            in.src[0] = bits(w, 7, 0);
            in.opcode = static_cast<uint16_t>(bits(w, 15, 8));
            in.dst = bits(w, 22, 16);
            literal = in.src[0] == operand::kLiteral;
            break;
        case Format::SOPC:
            in.src[0] = bits(w, 7, 0);
            in.src[1] = bits(w, 15, 8);
            in.opcode = static_cast<uint16_t>(bits(w, 22, 16));
            literal = in.src[0] == operand::kLiteral || in.src[1] == operand::kLiteral;
            break;
        case Format::SOPP:
            in.simm16 = static_cast<int16_t>(bits(w, 15, 0));
            in.opcode = static_cast<uint16_t>(bits(w, 22, 16));
            break;
        case Format::SMRD:
            in.offset = bits(w, 7, 0);
            in.imm = bits(w, 8, 8) != 0;
            in.sbase = static_cast<uint8_t>(bits(w, 14, 9) * 2);
            in.dst = bits(w, 21, 15);
            in.opcode = static_cast<uint16_t>(bits(w, 26, 22));
            literal = !in.imm && in.offset == operand::kLiteral;  // a 32-bit dword offset follows (CI)
            break;
        case Format::VOP2:
            in.src[0] = bits(w, 8, 0);
            in.src[1] = operand::kVgprFirst + bits(w, 16, 9);
            in.dst = bits(w, 24, 17);
            in.opcode = static_cast<uint16_t>(bits(w, 30, 25));
            literal = in.src[0] == operand::kLiteral || in.opcode == 32 || in.opcode == 33;  // V_MADMK / V_MADAK
            break;
        case Format::VOP1:
            in.src[0] = bits(w, 8, 0);
            in.opcode = static_cast<uint16_t>(bits(w, 16, 9));
            in.dst = bits(w, 24, 17);
            literal = in.src[0] == operand::kLiteral;
            break;
        case Format::VOPC:
            in.src[0] = bits(w, 8, 0);
            in.src[1] = operand::kVgprFirst + bits(w, 16, 9);
            in.opcode = static_cast<uint16_t>(bits(w, 24, 17));
            in.dst = operand::kVccLo;
            literal = in.src[0] == operand::kLiteral;
            break;
        case Format::VOP3:
            in.dst = bits(w, 7, 0);
            in.opcode = static_cast<uint16_t>(bits(w, 25, 17));
            if (is_vop3b(in.opcode)) {
                in.sdst = bits(w, 14, 8);
            } else {
                in.abs = static_cast<uint8_t>(bits(w, 10, 8));
                in.clamp = bits(w, 11, 11) != 0;
            }
            in.src[0] = bits(w1, 8, 0);
            in.src[1] = bits(w1, 17, 9);
            in.src[2] = bits(w1, 26, 18);
            in.omod = static_cast<uint8_t>(bits(w1, 28, 27));
            in.neg = static_cast<uint8_t>(bits(w1, 31, 29));
            for (uint32_t s : in.src) {
                if (s == operand::kLiteral) fail(pos, w, "VOP3 instructions cannot take a literal constant");
            }
            break;
        case Format::VINTRP:
            in.src[0] = operand::kVgprFirst + bits(w, 7, 0);
            in.attr_chan = static_cast<uint8_t>(bits(w, 9, 8));
            in.attr = static_cast<uint8_t>(bits(w, 15, 10));
            in.opcode = static_cast<uint16_t>(bits(w, 17, 16));
            in.dst = bits(w, 25, 18);
            break;
        case Format::DS:
            in.offset = bits(w, 15, 0);
            if (bits(w, 17, 17) != 0) in.flags |= kFlagGds;
            in.opcode = static_cast<uint16_t>(bits(w, 25, 18));
            in.vaddr = static_cast<uint8_t>(bits(w1, 7, 0));
            in.vdata = static_cast<uint8_t>(bits(w1, 15, 8));
            in.data1 = static_cast<uint8_t>(bits(w1, 23, 16));
            in.dst = bits(w1, 31, 24);
            break;
        case Format::MUBUF:
        case Format::MTBUF:
            in.offset = bits(w, 11, 0);
            if (bits(w, 12, 12) != 0) in.flags |= kFlagOffen;
            if (bits(w, 13, 13) != 0) in.flags |= kFlagIdxen;
            if (bits(w, 14, 14) != 0) in.flags |= kFlagGlc;
            if (bits(w, 15, 15) != 0) in.flags |= kFlagAddr64;
            if (in.format == Format::MUBUF) {
                if (bits(w, 16, 16) != 0) in.flags |= kFlagLds;
                in.opcode = static_cast<uint16_t>(bits(w, 24, 18));
            } else {
                in.opcode = static_cast<uint16_t>(bits(w, 18, 16));
                in.dfmt = static_cast<uint8_t>(bits(w, 22, 19));
                in.nfmt = static_cast<uint8_t>(bits(w, 25, 23));
            }
            in.vaddr = static_cast<uint8_t>(bits(w1, 7, 0));
            in.vdata = static_cast<uint8_t>(bits(w1, 15, 8));
            in.srsrc = static_cast<uint8_t>(bits(w1, 20, 16) * 4);
            if (bits(w1, 22, 22) != 0) in.flags |= kFlagSlc;
            if (bits(w1, 23, 23) != 0) in.flags |= kFlagTfe;
            in.soffset = static_cast<uint8_t>(bits(w1, 31, 24));
            break;
        case Format::MIMG:
            in.dmask = static_cast<uint8_t>(bits(w, 11, 8));
            if (bits(w, 12, 12) != 0) in.flags |= kFlagUnorm;
            if (bits(w, 13, 13) != 0) in.flags |= kFlagGlc;
            if (bits(w, 14, 14) != 0) in.flags |= kFlagDa;
            if (bits(w, 15, 15) != 0) in.flags |= kFlagR128;
            if (bits(w, 16, 16) != 0) in.flags |= kFlagTfe;
            if (bits(w, 17, 17) != 0) in.flags |= kFlagLwe;
            in.opcode = static_cast<uint16_t>(bits(w, 24, 18));
            if (bits(w, 25, 25) != 0) in.flags |= kFlagSlc;
            in.vaddr = static_cast<uint8_t>(bits(w1, 7, 0));
            in.vdata = static_cast<uint8_t>(bits(w1, 15, 8));
            in.srsrc = static_cast<uint8_t>(bits(w1, 20, 16) * 4);
            in.ssamp = static_cast<uint8_t>(bits(w1, 25, 21) * 4);
            break;
        case Format::EXP:
            in.exp_en = static_cast<uint8_t>(bits(w, 3, 0));
            in.exp_target = static_cast<uint8_t>(bits(w, 9, 4));
            in.exp_compr = bits(w, 10, 10) != 0;
            in.exp_done = bits(w, 11, 11) != 0;
            in.exp_vm = bits(w, 12, 12) != 0;
            for (unsigned i = 0; i < 4; ++i) in.exp_src[i] = static_cast<uint8_t>(bits(w1, 8 * i + 7, 8 * i));
            break;
        case Format::FLAT:
            if (bits(w, 16, 16) != 0) in.flags |= kFlagGlc;
            if (bits(w, 17, 17) != 0) in.flags |= kFlagSlc;
            in.opcode = static_cast<uint16_t>(bits(w, 24, 18));
            in.vaddr = static_cast<uint8_t>(bits(w1, 7, 0));
            in.vdata = static_cast<uint8_t>(bits(w1, 15, 8));
            if (bits(w1, 23, 23) != 0) in.flags |= kFlagTfe;
            in.dst = bits(w1, 31, 24);
            break;
    }
    in.name = opcode_name(in.format, in.opcode);
    if (in.name == nullptr) fail(pos, w, std::string("unknown ") + format_name(in.format) + " opcode " + std::to_string(in.opcode));
    if (literal) {
        if (pos + in.size >= count) fail(pos, w, "literal constant cut off");
        in.has_literal = true;
        in.literal = code[pos + in.size];
        ++in.size;
    }
    return in;
}

std::vector<Instruction> decode_program(const uint32_t* code, std::size_t count) {
    std::vector<Instruction> out;
    std::size_t pos = 0;
    int64_t furthest = 0;  // the furthest branch target seen: code continues at least that far
    while (true) {
        if (pos >= count) throw std::runtime_error("GCN program ends without S_ENDPGM");
        out.push_back(decode(code, count, pos));
        const Instruction& in = out.back();
        // SOPP 2..9: S_BRANCH and S_CBRANCH_*; the target is SIMM16 dwords after the next one.
        if (in.format == Format::SOPP && in.opcode >= 2 && in.opcode <= 9) {
            furthest = std::max<int64_t>(furthest, static_cast<int64_t>(pos) + 1 + in.simm16);
        }
        pos += in.size;
        if (in.format == Format::SOPP && in.opcode == 1 && static_cast<int64_t>(pos) > furthest) return out;  // S_ENDPGM
    }
}

std::string operand_text(uint32_t code, uint32_t literal) {
    using namespace operand;
    if (code <= kSgprLast) return "s" + std::to_string(code);
    if (code >= kVgprFirst && code < kVgprFirst + 256) return "v" + std::to_string(code - kVgprFirst);
    if (code >= kTtmpFirst && code <= kTtmpLast) return "ttmp" + std::to_string(code - kTtmpFirst);
    if (code >= kIntPosFirst && code <= kIntPosLast) return std::to_string(code - kIntPosFirst + 1);
    if (code >= kIntNegFirst && code <= kIntNegLast) return "-" + std::to_string(code - kIntNegFirst + 1);
    if (code >= kFloatFirst && code <= kFloatLast) {
        static const char* const f[] = {"0.5", "-0.5", "1.0", "-1.0", "2.0", "-2.0", "4.0", "-4.0"};
        return f[code - kFloatFirst];
    }
    switch (code) {
        case kVccLo: return "vcc_lo";
        case kVccHi: return "vcc_hi";
        case kTbaLo: return "tba_lo";
        case kTbaHi: return "tba_hi";
        case kTmaLo: return "tma_lo";
        case kTmaHi: return "tma_hi";
        case kM0: return "m0";
        case kExecLo: return "exec_lo";
        case kExecHi: return "exec_hi";
        case kZero: return "0";
        case kVccz: return "vccz";
        case kExecz: return "execz";
        case kScc: return "scc";
        case kLdsDirect: return "lds_direct";
        case kLiteral: return hex(literal);
        default: return "reserved" + std::to_string(code);
    }
}

std::string disassemble(const Instruction& in) {
    const std::string name = lower(in.name);
    const unsigned sw = scalar_width(name);
    auto src = [&](int i) {
        std::string s = operand_text(in.src[i], in.literal);
        if (in.format == Format::VOP3) {
            if (in.abs & (1u << i)) s = "|" + s + "|";
            if (in.neg & (1u << i)) s = "-" + s;
        }
        return s;
    };
    std::string out = name;
    switch (in.format) {
        case Format::SOP2:
            out += " " + sreg(in.dst, sw, 0) + ", " + sreg(in.src[0], sw, in.literal) + ", " + sreg(in.src[1], sw, in.literal);
            break;
        case Format::SOPK:
            out += " " + sreg(in.dst, 1, 0) + ", " + hex(static_cast<uint16_t>(in.simm16));
            if (in.has_literal) out += ", " + hex(in.literal);
            break;
        case Format::SOP1: out += " " + sreg(in.dst, sw, 0) + ", " + sreg(in.src[0], sw, in.literal); break;
        case Format::SOPC: out += " " + sreg(in.src[0], sw, in.literal) + ", " + sreg(in.src[1], sw, in.literal); break;
        case Format::SOPP:
            if (in.opcode != 1) out += " " + hex(static_cast<uint16_t>(in.simm16));
            break;
        case Format::SMRD: {
            static const unsigned widths[] = {1, 2, 4, 8, 16};
            const unsigned n = widths[std::min<unsigned>(in.opcode & 7u, 4u)];
            const bool buffer = in.opcode >= 8 && in.opcode <= 12;
            if (in.opcode <= 12) {
                out += " " + sreg(in.dst, n, 0) + ", " + sreg(in.sbase, buffer ? 4 : 2, 0) + ", " +
                       (in.imm ? hex(in.offset) : operand_text(in.offset, in.literal));
            } else if (in.opcode == 30) {
                out += " " + sreg(in.dst, 2, 0);
            }
            break;
        }
        case Format::VOP2:
        case Format::VOP1:
        case Format::VOPC:
        case Format::VOP3: {
            const bool compare = in.format == Format::VOPC || (in.format == Format::VOP3 && in.opcode < 256);
            const int nsrc = in.format == Format::VOP1 || (in.format == Format::VOP3 && in.opcode >= 384) ? 1
                             : in.format == Format::VOP3 && in.opcode >= 320 && in.opcode < 384 ? 3
                                                                                                : 2;
            if (in.format == Format::VOP1 && in.opcode == 0) break;  // v_nop
            if (compare) {
                out += " " + (in.format == Format::VOPC ? std::string("vcc") : sreg(in.dst, 2, 0));
            } else {
                out += " v" + std::to_string(in.dst);
                if (in.format == Format::VOP3 && is_vop3b(in.opcode)) out += ", " + sreg(in.sdst, 2, 0);
            }
            for (int i = 0; i < nsrc; ++i) out += ", " + src(i);
            if (in.format == Format::VOP2 && (in.opcode == 32 || in.opcode == 33)) out += ", " + hex(in.literal);
            if (in.clamp) out += " clamp";
            if (in.omod != 0) out += in.omod == 1 ? " mul:2" : in.omod == 2 ? " mul:4" : " div:2";
            break;
        }
        case Format::VINTRP:
            out += " v" + std::to_string(in.dst) + ", " + operand_text(in.src[0], 0) + ", attr" + std::to_string(in.attr) +
                   "." + "xyzw"[in.attr_chan];
            break;
        case Format::DS:
            out += " v" + std::to_string(in.dst) + ", v" + std::to_string(in.vaddr) + ", v" + std::to_string(in.vdata) +
                   " offset:" + std::to_string(in.offset);
            if (in.flags & kFlagGds) out += " gds";
            break;
        case Format::MUBUF:
        case Format::MTBUF:
        case Format::MIMG: {
            unsigned n = 1;
            if (in.format == Format::MIMG) {
                n = 0;
                for (unsigned b = 0; b < 4; ++b) n += (in.dmask >> b) & 1u;
            } else if (ends_with(name, "_xy") || ends_with(name, "x2")) {
                n = 2;
            } else if (ends_with(name, "_xyz") || ends_with(name, "x3")) {
                n = 3;
            } else if (ends_with(name, "_xyzw") || ends_with(name, "x4")) {
                n = 4;
            }
            out += " " + vreg(in.vdata, std::max(n, 1u)) + ", v" + std::to_string(in.vaddr) + ", " +
                   sreg(in.srsrc, in.format == Format::MIMG && !(in.flags & kFlagR128) ? 8 : 4, 0);
            if (in.format == Format::MIMG) {
                out += ", " + sreg(in.ssamp, 4, 0) + " dmask:" + hex(in.dmask);
            } else {
                out += ", " + operand_text(in.soffset, 0);
                if (in.offset != 0) out += " offset:" + std::to_string(in.offset);
                if (in.format == Format::MTBUF) {
                    out += " format:[" + std::to_string(in.dfmt) + "," + std::to_string(in.nfmt) + "]";
                }
            }
            static const char* const flag_names[] = {"offen", "idxen", "glc", "slc", "tfe", "addr64",
                                                     "lds",   "unorm", "da",  "r128", "lwe", "gds"};
            for (unsigned b = 0; b < 12; ++b) {
                if (in.flags & (1u << b)) out += std::string(" ") + flag_names[b];
            }
            break;
        }
        case Format::EXP: {
            std::string target;
            const unsigned t = in.exp_target;
            if (t <= 7) target = "mrt" + std::to_string(t);
            else if (t == 8) target = "mrtz";
            else if (t == 9) target = "null";
            else if (t >= 12 && t <= 15) target = "pos" + std::to_string(t - 12);
            else if (t >= 32 && t <= 63) target = "param" + std::to_string(t - 32);
            else target = "target" + std::to_string(t);
            out = "exp " + target;
            for (unsigned i = 0; i < 4; ++i) out += (in.exp_en >> i) & 1u ? ", v" + std::to_string(in.exp_src[i]) : ", off";
            if (in.exp_compr) out += " compr";
            if (in.exp_done) out += " done";
            if (in.exp_vm) out += " vm";
            break;
        }
        case Format::FLAT:
            out += " v" + std::to_string(in.dst) + ", v[" + std::to_string(in.vaddr) + ":" + std::to_string(in.vaddr + 1) +
                   "], v" + std::to_string(in.vdata);
            break;
    }
    return out;
}

}  // namespace ps4::gcn
