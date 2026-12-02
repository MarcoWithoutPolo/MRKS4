// GCN -> SPIR-V shader translation (see include/ps4/gcn_translate.h and docs/gpu.md).
//
// Instruction semantics are those of AMD's Sea Islands ISA (chapter 13 descriptions); the
// buffer address rule and descriptor fields are from its section 8 (V#: base [47:0], stride
// [61:48]; address = base + soffset + offset + voffset + stride * index).

#include "ps4/gcn_translate.h"

#include <spirv/unified1/GLSL.std.450.h>

#include <cmath>
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <bit>
#include <cctype>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>

#include "ps4/spirv_module.h"

namespace ps4::gcn {
namespace {

using spirv::Module;
namespace op = operand;

[[noreturn]] void not_translated(const Instruction& in, const std::string& why = "") {
    throw std::runtime_error(std::string("GCN translate: ") + in.name + " is not translated yet" +
                             (why.empty() ? "" : " (" + why + ")"));
}

uint32_t float_bits(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}

class Translator {
public:
    explicit Translator(const TranslateOptions& options) : opt_(options) {}
    Translation run(const std::vector<Instruction>& program);

private:
    // ---- types and helpers ----
    uint32_t ext(GLSLstd450 inst, uint32_t type, std::initializer_list<uint32_t> args) {
        std::vector<uint32_t> ops{glsl_, static_cast<uint32_t>(inst)};
        ops.insert(ops.end(), args.begin(), args.end());
        return m_.op(spv::OpExtInst, type, ops);
    }
    uint32_t u(uint32_t v) { return m_.constant_u32(v); }
    uint32_t f(float v) { return m_.constant_f32(v); }
    uint32_t to_f(uint32_t bits) { return m_.op(spv::OpBitcast, f32_, {bits}); }
    uint32_t to_u(uint32_t value) { return m_.op(spv::OpBitcast, u32_, {value}); }
    uint32_t to_i(uint32_t value) { return m_.op(spv::OpBitcast, i32_, {value}); }
    uint32_t select(uint32_t cond, uint32_t a, uint32_t b, uint32_t type) {
        return m_.op(spv::OpSelect, type, {cond, a, b});
    }

    // ---- registers ----
    uint32_t reg_var(std::map<uint32_t, uint32_t>& vars, uint32_t key, const std::string& name) {
        const auto it = vars.find(key);
        if (it != vars.end()) return it->second;
        const uint32_t var = m_.variable(m_.type_pointer(spv::StorageClassPrivate, u32_), spv::StorageClassPrivate, u(0));
        m_.name(var, name);
        vars.emplace(key, var);
        return var;
    }
    uint32_t sgpr_var(const Instruction& in, uint32_t code) {
        if (code <= op::kSgprLast) return reg_var(sgprs_, code, "s" + std::to_string(code));
        switch (code) {
            case op::kVccLo: return reg_var(sgprs_, code, "vcc_lo");
            case op::kVccHi: return reg_var(sgprs_, code, "vcc_hi");
            case op::kM0: return reg_var(sgprs_, code, "m0");
            case op::kExecLo: return reg_var(sgprs_, code, "exec_lo");
            case op::kExecHi: return reg_var(sgprs_, code, "exec_hi");
            default: not_translated(in, "scalar register " + operand_text(code, 0));
        }
    }
    uint32_t vgpr_var(uint32_t index) { return reg_var(vgprs_, index, "v" + std::to_string(index)); }
    uint32_t scc_var() { return reg_var(sgprs_, op::kScc, "scc"); }

    uint32_t read(const Instruction& in, uint32_t code) {
        if (code >= op::kVgprFirst) return m_.op(spv::OpLoad, u32_, {vgpr_var(code - op::kVgprFirst)});
        if (code <= op::kSgprLast || code == op::kVccLo || code == op::kVccHi || code == op::kM0 ||
            code == op::kExecLo || code == op::kExecHi) {
            return m_.op(spv::OpLoad, u32_, {sgpr_var(in, code)});
        }
        if (code == op::kZero) return u(0);
        if (code >= op::kIntPosFirst && code <= op::kIntPosLast) return u(code - op::kIntPosFirst + 1);
        if (code >= op::kIntNegFirst && code <= op::kIntNegLast) {
            return u(static_cast<uint32_t>(-static_cast<int32_t>(code - op::kIntNegFirst + 1)));
        }
        if (code >= op::kFloatFirst && code <= op::kFloatLast) {
            static const float values[] = {0.5f, -0.5f, 1.0f, -1.0f, 2.0f, -2.0f, 4.0f, -4.0f};
            return u(float_bits(values[code - op::kFloatFirst]));
        }
        if (code == op::kLiteral) return u(in.literal);
        if (code == op::kScc) return m_.op(spv::OpLoad, u32_, {scc_var()});
        not_translated(in, "operand " + operand_text(code, in.literal));
    }
    uint32_t read_f(const Instruction& in, uint32_t code) { return to_f(read(in, code)); }

    void write_sgpr(const Instruction& in, uint32_t code, uint32_t value,
                    std::optional<DwordSource> source = std::nullopt) {
        if ((code == op::kExecLo || code == op::kExecHi) && !dynamic_) not_translated(in, "writes EXEC");
        full_.erase(code & ~1u);  // the pair no longer holds a known full mask
        m_.op_void(spv::OpStore, {sgpr_var(in, code), value});
        if (code <= op::kSgprLast) {
            sources_[code] = source;
            buffer_words_[code].reset();
        }
    }
    // Where an SGPR's draw-time value comes from. A dword an S_BUFFER_LOAD read at a known
    // offset through a V# known at draw time becomes a table load here, when something (a
    // pointer, a descriptor) needs it: Bloodborne's shaders load pointers from constant
    // buffers. (Not before: most such loads are plain constants, read in the shader.)
    std::optional<DwordSource> source_of(uint32_t code) {
        if (code > op::kSgprLast) return std::nullopt;
        if (!sources_[code] && buffer_words_[code]) {
            const BufferWord w = *buffer_words_[code];
            if (const auto slot = table_slots(w.lo, w.hi, w.byte_offset, 1, std::nullopt, nullptr)) {
                sources_[code] = DwordSource{DwordSource::Kind::Loaded, *slot};
            }
        }
        return sources_[code];
    }
    // The constants-block slots of `count` words at (hi:lo) + byte_offset (+ the offset
    // source's value): an earlier load's that covers them, or a new load. Nothing if the slots
    // are used up or (with draw values) the words cannot be read; `error` says which.
    std::optional<uint32_t> table_slots(DwordSource lo, DwordSource hi, uint32_t byte_offset, uint32_t count,
                                        std::optional<DwordSource> offset_source, std::string* error) {
        for (const TableLoad& l : out_.loads) {
            const bool same_offset = l.has_offset_source == offset_source.has_value() &&
                                     (!offset_source || l.offset_source == *offset_source);
            if (l.address_lo == lo && l.address_hi == hi && same_offset && byte_offset >= l.byte_offset &&
                byte_offset + count * 4 <= l.byte_offset + l.count * 4) {
                return l.first_slot + (byte_offset - l.byte_offset) / 4;
            }
        }
        const uint32_t first = out_.loaded_words;
        if (16 + first + count > kConstantWords) {
            if (error != nullptr) *error = "more than " + std::to_string(kConstantWords - 16) + " table words";
            return std::nullopt;
        }
        TableLoad load{lo, hi, byte_offset, count, first};
        if (offset_source) {
            load.has_offset_source = true;
            load.offset_source = *offset_source;
        }
        out_.loads.push_back(load);
        out_.loaded_words += count;
        if (opt_.draw != nullptr) {
            std::string why;
            if (!evaluate_loads(out_, *opt_.draw, slot_values_, &why)) {
                out_.loads.pop_back();
                out_.loaded_words -= count;
                if (error != nullptr) *error = why;
                return std::nullopt;
            }
        }
        return first;
    }
    // Scalars spilled into VGPR lanes (V_WRITELANE_B32 with a constant lane) keep their
    // draw-time source, so one restored with V_READLANE_B32 does too: Bloodborne's shaders spill
    // the user-data table pointer this way and later load through the restored copy. Keyed by
    // vgpr << 6 | lane; any other write to the VGPR forgets its lanes.
    std::map<uint32_t, DwordSource> lane_sources_;
    void forget_lanes(uint32_t index) {
        if (lane_sources_.empty()) return;
        lane_sources_.erase(lane_sources_.lower_bound(index << 6), lane_sources_.lower_bound((index + 1) << 6));
    }
    void write_vgpr(uint32_t index, uint32_t value) {
        forget_lanes(index);
        if (dynamic_) value = select(active(), value, m_.op(spv::OpLoad, u32_, {vgpr_var(index)}), u32_);
        m_.op_void(spv::OpStore, {vgpr_var(index), value});
    }

    // ---- lanes and masks (programs with compares, branches or EXEC changes) ----
    // EXEC, VCC and SGPR-pair masks hold the real per-lane bits of the subgroup (ballots); a
    // lane's own bit is tested with SubgroupLocalInvocationId. Scalar values stay uniform.
    // PS4RL_LANES_ALONE=1 (diagnosis): non-compute stages run as waves of one lane - lane 0,
    // and a ballot is the invocation's own bit. A misdrawn picture that this changes owes to how
    // a wave's lanes are combined (masks, ballots), not to each lane's arithmetic or its data.
    bool lanes_alone() const {
        static const bool on = std::getenv("PS4RL_LANES_ALONE") != nullptr;
        return on && opt_.kind != ShaderKind::Compute;
    }
    uint32_t lane() { return lanes_alone() ? u(0) : m_.op(spv::OpLoad, u32_, {lane_var_}); }
    uint32_t lane_bit(uint32_t lo, uint32_t hi) {
        const uint32_t l = lane();
        const uint32_t word = select(m_.op(spv::OpUGreaterThanEqual, bool_, {l, u(32)}), hi, lo, u32_);
        const uint32_t bit = m_.op(spv::OpBitwiseAnd, u32_,
                                   {m_.op(spv::OpShiftRightLogical, u32_, {word, m_.op(spv::OpBitwiseAnd, u32_, {l, u(31)})}), u(1)});
        return m_.op(spv::OpINotEqual, bool_, {bit, u(0)});
    }
    uint32_t load_reg(uint32_t code, const char* name) { return m_.op(spv::OpLoad, u32_, {reg_var(sgprs_, code, name)}); }
    uint32_t active() { return lane_bit(load_reg(op::kExecLo, "exec_lo"), load_reg(op::kExecHi, "exec_hi")); }
    std::pair<uint32_t, uint32_t> ballot(uint32_t cond) {
        if (lanes_alone()) return {select(cond, u(1), u(0), u32_), u(0)};
        if (wave_emu_) {
            // Over the emulated 64-lane wave: every lane ORs its bit into a shared pair.
            workgroup_barrier();
            m_.op_void(spv::OpStore, {wave_word(u(64)), u(0)});
            m_.op_void(spv::OpStore, {wave_word(u(65)), u(0)});
            workgroup_barrier();
            const uint32_t l = lane();
            const uint32_t bit = select(cond, m_.op(spv::OpShiftLeftLogical, u32_, {u(1), m_.op(spv::OpBitwiseAnd, u32_, {l, u(31)})}), u(0), u32_);
            const uint32_t word = wave_word(m_.op(spv::OpIAdd, u32_, {u(64), m_.op(spv::OpShiftRightLogical, u32_, {l, u(5)})}));
            m_.op(spv::OpAtomicOr, u32_, {word, u(spv::ScopeWorkgroup), u(0), bit});
            workgroup_barrier();
            const uint32_t lo = m_.op(spv::OpLoad, u32_, {wave_word(u(64))}), hi = m_.op(spv::OpLoad, u32_, {wave_word(u(65))});
            workgroup_barrier();
            return {lo, hi};
        }
        const uint32_t b = m_.op(spv::OpGroupNonUniformBallot, v4u_, {u(spv::ScopeSubgroup), cond});
        return {m_.op(spv::OpCompositeExtract, u32_, {b, 0}), m_.op(spv::OpCompositeExtract, u32_, {b, 1})};
    }
    // `value` of lane `src` (0..63).
    uint32_t shuffle(uint32_t value, uint32_t src) {
        if (wave_emu_) {
            workgroup_barrier();
            m_.op_void(spv::OpStore, {wave_word(m_.op(spv::OpBitwiseAnd, u32_, {lane(), u(63)})), value});
            workgroup_barrier();
            const uint32_t r = m_.op(spv::OpLoad, u32_, {wave_word(m_.op(spv::OpBitwiseAnd, u32_, {src, u(63)}))});
            workgroup_barrier();
            return r;
        }
        if (lanes_alone()) return value;  // (the one lane)
        return m_.op(spv::OpGroupNonUniformShuffle, u32_, {u(spv::ScopeSubgroup), value, src});
    }
    void workgroup_barrier() {
        m_.op_void(spv::OpControlBarrier, {u(spv::ScopeWorkgroup), u(spv::ScopeWorkgroup),
                                           u(spv::MemorySemanticsAcquireReleaseMask | spv::MemorySemanticsWorkgroupMemoryMask |
                                             spv::MemorySemanticsUniformMemoryMask)});
    }
    uint32_t wave_word(uint32_t index) {
        return m_.op(spv::OpAccessChain, m_.type_pointer(spv::StorageClassWorkgroup, u32_), {wave_shared_, index});
    }
    uint32_t nonzero(std::pair<uint32_t, uint32_t> v) {
        return m_.op(spv::OpINotEqual, bool_, {m_.op(spv::OpBitwiseOr, u32_, {v.first, v.second}), u(0)});
    }
    std::pair<uint32_t, uint32_t> read_pair(const Instruction& in, uint32_t code) {
        if (code <= op::kSgprLast - 1 || code == op::kVccLo || code == op::kExecLo) return {read(in, code), read(in, code + 1)};
        if (code == op::kZero || (code >= op::kIntPosFirst && code <= op::kIntNegLast)) {  // sign-extended
            return {read(in, code), u(code >= op::kIntNegFirst ? 0xFFFFFFFFu : 0u)};
        }
        if (code == op::kLiteral) return {u(in.literal), u(0)};
        not_translated(in, "64-bit operand " + operand_text(code, in.literal));
    }
    void write_pair(const Instruction& in, uint32_t code, std::pair<uint32_t, uint32_t> v) {
        if (code != op::kVccLo && code != op::kExecLo && (code > op::kSgprLast - 1 || code % 2 != 0)) {
            not_translated(in, "64-bit destination " + operand_text(code, 0));
        }
        write_sgpr(in, code, v.first);
        write_sgpr(in, code + 1, v.second);
    }
    bool scalar64(const Instruction& in, const std::string& name);
    void compare(const Instruction& in);
    void kill_inactive();
    void emit_blocks(const std::vector<Instruction>& program);
    void write_scc(uint32_t cond) { m_.op_void(spv::OpStore, {scc_var(), select(cond, u(1), u(0), u32_)}); }

    // VOP3 input modifiers on float sources, output modifiers on float results.
    uint32_t src_f(const Instruction& in, int i) {
        uint32_t v = read_f(in, in.src[i]);
        if (in.abs & (1u << i)) v = ext(GLSLstd450FAbs, f32_, {v});
        if (in.neg & (1u << i)) v = m_.op(spv::OpFNegate, f32_, {v});
        return v;
    }
    uint32_t src_u(const Instruction& in, int i) {
        if (((in.abs | in.neg) >> i) & 1u) not_translated(in, "float modifiers on an integer operand");
        return read(in, in.src[i]);
    }
    void dst_f(const Instruction& in, uint32_t value) {
        if (in.omod == 1) value = m_.op(spv::OpFMul, f32_, {value, f(2.0f)});
        if (in.omod == 2) value = m_.op(spv::OpFMul, f32_, {value, f(4.0f)});
        if (in.omod == 3) value = m_.op(spv::OpFMul, f32_, {value, f(0.5f)});
        if (in.clamp) value = ext(GLSLstd450NClamp, f32_, {value, f(0.0f), f(1.0f)});
        write_vgpr(in.dst, to_u(value));
    }
    void dst_u(const Instruction& in, uint32_t value) {
        if (in.clamp || in.omod != 0) not_translated(in, "output modifiers on an integer result");
        write_vgpr(in.dst, value);
    }

    // ---- doubles: a register pair (low dword first), as the bits of an IEEE double ----
    uint32_t f64_ = 0, v2u_ = 0;
    uint32_t f64_type() {
        if (f64_ == 0) {
            m_.capability(spv::CapabilityFloat64);
            f64_ = m_.type_float(64);
            v2u_ = m_.type_vector(u32_, 2);
        }
        return f64_;
    }
    uint32_t double_of(uint32_t lo, uint32_t hi) {
        f64_type();
        return m_.op(spv::OpBitcast, f64_, {m_.op(spv::OpCompositeConstruct, v2u_, {lo, hi})});
    }
    uint32_t d(double value) {
        uint64_t bits;
        std::memcpy(&bits, &value, 8);
        return double_of(u(static_cast<uint32_t>(bits)), u(static_cast<uint32_t>(bits >> 32)));
    }
    uint32_t read_f64(const Instruction& in, uint32_t code) {
        if (code >= op::kVgprFirst) {
            const uint32_t v = code - op::kVgprFirst;
            return double_of(m_.op(spv::OpLoad, u32_, {vgpr_var(v)}), m_.op(spv::OpLoad, u32_, {vgpr_var(v + 1)}));
        }
        if (code <= op::kSgprLast - 1 || code == op::kVccLo || code == op::kExecLo) return double_of(read(in, code), read(in, code + 1));
        if (code == op::kZero) return d(0.0);
        if (code >= op::kIntPosFirst && code <= op::kIntPosLast) return d(static_cast<double>(code - op::kIntPosFirst + 1));
        if (code >= op::kIntNegFirst && code <= op::kIntNegLast) return d(-static_cast<double>(code - op::kIntNegFirst + 1));
        if (code >= op::kFloatFirst && code <= op::kFloatLast) {  // the same values, as doubles
            static const double values[] = {0.5, -0.5, 1.0, -1.0, 2.0, -2.0, 4.0, -4.0};
            return d(values[code - op::kFloatFirst]);
        }
        if (code == op::kLiteral) return double_of(u(0), u(in.literal));  // a literal is the high dword
        not_translated(in, "double operand " + operand_text(code, in.literal));
    }
    uint32_t src_f64(const Instruction& in, int i) {
        uint32_t v = read_f64(in, in.src[i]);
        if (in.abs & (1u << i)) v = ext(GLSLstd450FAbs, f64_, {v});
        if (in.neg & (1u << i)) v = m_.op(spv::OpFNegate, f64_, {v});
        return v;
    }
    void dst_f64(const Instruction& in, uint32_t value) {
        if (in.omod == 1) value = m_.op(spv::OpFMul, f64_, {value, d(2.0)});
        if (in.omod == 2) value = m_.op(spv::OpFMul, f64_, {value, d(4.0)});
        if (in.omod == 3) value = m_.op(spv::OpFMul, f64_, {value, d(0.5)});
        if (in.clamp) value = ext(GLSLstd450NClamp, f64_, {value, d(0.0), d(1.0)});
        const uint32_t bits = m_.op(spv::OpBitcast, v2u_, {value});
        write_vgpr(in.dst, m_.op(spv::OpCompositeExtract, u32_, {bits, 0}));
        write_vgpr(in.dst + 1, m_.op(spv::OpCompositeExtract, u32_, {bits, 1}));
    }
    bool vector_f64(const Instruction& in, const std::string& name);

    // ---- resources ----
    uint32_t constant_word(uint32_t index);
    std::vector<DwordSource> descriptor(const Instruction& in, uint32_t sgpr, uint32_t count, const char* what);
    uint32_t specialize(const Instruction& in, const DwordSource& source, uint32_t mask);
    uint32_t buffer_var(const Instruction& in, uint32_t sgpr);
    uint32_t buffer_var(const Instruction& in, uint32_t sgpr, const std::vector<DwordSource>& words);
    uint32_t load_dword(uint32_t buffer, uint32_t byte_offset);
    uint32_t image_var(const Instruction& in, uint32_t sgpr, ImageView view, ImageComponent comp, bool depth,
                       uint32_t* type);
    uint32_t sampler_var(const Instruction& in, uint32_t sgpr, bool compare);
    uint32_t vec(uint32_t component, const std::vector<uint32_t>& parts);

    // ---- instructions ----
    void scalar(const Instruction& in);
    void smrd(const Instruction& in);
    void vector_alu(const Instruction& in, const std::string& name);
    void interp(const Instruction& in);
    void buffer_load(const Instruction& in, const std::string& name);
    void buffer_store(const Instruction& in, const std::string& name, uint32_t buffer, uint32_t address);
    void lds(const Instruction& in, const std::string& name);
    uint32_t lds_pointer(uint32_t byte_address);
    void audit(const std::string& what) {
        if (std::find(out_.audits.begin(), out_.audits.end(), what) == out_.audits.end()) out_.audits.push_back(what);
    }
    void if_active(const std::function<void()>& body);
    uint32_t buffer_pointer(uint32_t buffer, uint32_t byte_offset);
    void image(const Instruction& in, const std::string& name);
    void export_(const Instruction& in);
    bool step(const Instruction& in);  // true at the end of the program
    uint32_t bound_byte(uint32_t buffer, uint32_t byte_offset);
    uint32_t typed_component(const Instruction& in, uint32_t buffer, uint32_t address, unsigned index, uint32_t dfmt,
                             uint32_t nfmt);
    uint32_t swizzle(const uint32_t raw[4], uint32_t dst_sel, unsigned channel, bool float_like);
    uint32_t convert_component(const Instruction& in, uint32_t word, uint32_t shift, unsigned bits, uint32_t nfmt);

    uint32_t input_var(uint32_t attr);
    uint32_t output_var(std::map<uint32_t, uint32_t>& vars, uint32_t location, const char* prefix);

    TranslateOptions opt_;
    Module m_;
    Translation out_;
    uint32_t glsl_ = 0, void_ = 0, bool_ = 0, u32_ = 0, i32_ = 0, f32_ = 0, v2f_ = 0, v4f_ = 0, v4u_ = 0;
    uint32_t constants_ = 0;
    std::map<uint32_t, uint32_t> sgprs_, vgprs_;
    std::map<std::vector<uint32_t>, uint32_t> buffers_, images_, samplers_;  // descriptor sources -> variable
    std::map<uint32_t, uint32_t> inputs_, params_, colours_;
    uint32_t position_ = 0, vertex_index_ = 0, frag_depth_ = 0;
    uint32_t lds_ = 0;  // compute: LDS as a Workgroup array of dwords; other stages: see lds_pointer
    uint32_t lds_own_dwords_ = 0;  // outside compute: the size of an invocation's own LDS (0: no DS instruction)
    std::set<uint32_t> flat_inputs_;  // attributes decorated Flat (once each)
    // PS4RL_SHADER_PROBE=<dwords>:<pc>:<mrt>:<a>,<b>,<c>: the pixel shader of that many dwords
    // exports VGPRs a, b and c, as they are before the instruction at dword `pc`, to colour
    // target `mrt` (alpha 1) - a register read out on screen or in a target dump.
    struct Probe {
        bool on = false;
        uint32_t pc = 0, mrt = 0, regs[3] = {}, vars[3] = {};
    } probe_;
    void probe_at(uint32_t dword);
    // PS4RL_SHADER_EXPORT (see kExportGridWidth in the header): registers at chosen points into
    // the export buffer.
    struct Export {
        bool on = false;
        std::vector<uint32_t> pcs;
        std::vector<std::pair<bool, uint32_t>> regs;  // (vector register, index)
        uint32_t step = 8;
        uint32_t buffer = 0;  // the storage buffer variable
        uint32_t base = 0;    // Private: this pixel's first word (its slot, or the scratch slot)
    } reg_export_;
    void export_setup();
    void export_at(uint32_t dword);
    uint32_t frag_coord_ = 0;  // the FragCoord input, once declared
    uint32_t frag_coord_var() {
        if (frag_coord_ == 0) {
            frag_coord_ = m_.variable(m_.type_pointer(spv::StorageClassInput, v4f_), spv::StorageClassInput);
            m_.decorate(frag_coord_, spv::DecorationBuiltIn, {spv::BuiltInFragCoord});
            interface_.push_back(frag_coord_);
        }
        return frag_coord_;
    }
    uint32_t gds_ = 0;  // the global data share, a storage buffer
    std::map<uint32_t, uint32_t> buffer_slots_;  // buffer variable -> its offset word
    std::map<uint32_t, std::size_t> buffer_bindings_;  // buffer variable -> its entry in out_.bindings
    uint32_t gds_var();
    // Tessellation (TranslateOptions::tess): the draw's storage buffers by kind, the dword index
    // of this invocation's threadgroup's LDS in the Lds buffer (an id of the entry block), and
    // Hull's tess factor offset SGPR.
    std::map<ShaderBinding::Kind, uint32_t> tess_vars_;
    uint32_t tess_storage(ShaderBinding::Kind kind, const char* name);
    uint32_t lds_base_ = 0;
    uint32_t tf_sgpr_ = ~0u;
    void tess_entry(const Instruction& first, uint32_t group, uint32_t local);  // Local and Hull: the registers
    void domain_entry(const Instruction& first);
    void append(const Instruction& in, bool consume);
    uint32_t runtime_array_ = 0;
    uint32_t next_binding_ = 1;
    std::optional<DwordSource> sources_[op::kSgprLast + 1];  // where each SGPR's value comes from
    struct BufferWord {  // a dword an S_BUFFER_LOAD read: V# base source, byte offset
        DwordSource lo, hi;
        uint32_t byte_offset;
    };
    std::optional<BufferWord> buffer_words_[op::kSgprLast + 1];
    // The draw-time sources at a point of the program, for branch targets: a target gets what
    // all its predecessors agree on (a register they disagree on has no known source).
    struct SourceState {
        std::vector<std::optional<DwordSource>> sources;
        std::vector<std::optional<BufferWord>> buffer_words;
        std::map<uint32_t, DwordSource> lanes;
    };
    SourceState source_state() const {
        return {std::vector<std::optional<DwordSource>>(std::begin(sources_), std::end(sources_)),
                std::vector<std::optional<BufferWord>>(std::begin(buffer_words_), std::end(buffer_words_)), lane_sources_};
    }
    void set_source_state(const SourceState& st) {
        std::copy(st.sources.begin(), st.sources.end(), std::begin(sources_));
        std::copy(st.buffer_words.begin(), st.buffer_words.end(), std::begin(buffer_words_));
        lane_sources_ = st.lanes;
    }
    static void merge_source_state(SourceState& into, const SourceState& other) {
        for (std::size_t r = 0; r < into.sources.size(); ++r) {
            if (into.sources[r] && !(other.sources[r] && *other.sources[r] == *into.sources[r])) into.sources[r].reset();
            const auto& a = into.buffer_words[r];
            const auto& b = other.buffer_words[r];
            if (a && !(b && b->lo == a->lo && b->hi == a->hi && b->byte_offset == a->byte_offset)) into.buffer_words[r].reset();
        }
        for (auto it = into.lanes.begin(); it != into.lanes.end();) {
            const auto o = other.lanes.find(it->first);
            it = o != other.lanes.end() && o->second == it->second ? std::next(it) : into.lanes.erase(it);
        }
    }
    std::vector<uint32_t> slot_values_;                      // table words for opt_.draw
    bool in_fetch_ = false;
    bool dynamic_ = false;   // real lane masks (see lane_bit)
    uint32_t lane_var_ = 0;  // SubgroupLocalInvocationId (LocalInvocationIndex when the wave is emulated)
    bool wave_emu_ = false;  // see TranslateOptions::subgroup_size
    uint32_t wave_shared_ = 0;  // Workgroup uint[66]: a value per lane, and a ballot's two words
    // 64-bit register pairs (by their even first code) known to hold "every lane": EXEC at
    // entry, and copies of it. EXEC may only ever be set from such a pair.
    std::set<uint32_t> full_{op::kExecLo};
    std::vector<uint32_t> interface_;
};

uint32_t Translator::constant_word(uint32_t index) {
    const uint32_t ptr = m_.type_pointer(spv::StorageClassUniform, v4u_);
    const uint32_t vec = m_.op(spv::OpLoad, v4u_, {m_.op(spv::OpAccessChain, ptr, {constants_, u(0), u(index / 4)})});
    return m_.op(spv::OpCompositeExtract, u32_, {vec, index % 4});
}

std::vector<DwordSource> Translator::descriptor(const Instruction& in, uint32_t sgpr, uint32_t count, const char* what) {
    std::vector<DwordSource> words;
    for (uint32_t i = sgpr; i < sgpr + count; ++i) {
        const auto src = source_of(i);
        if (!src) not_translated(in, std::string(what) + " in s" + std::to_string(sgpr) + " was computed by the shader");
        words.push_back(*src);
    }
    return words;
}

uint32_t Translator::specialize(const Instruction& in, const DwordSource& source, uint32_t mask) {
    if (source.kind == DwordSource::Kind::Constant) return source.index & mask;
    if (opt_.draw == nullptr) not_translated(in, "needs draw-time descriptor values");
    const uint32_t value = (source.kind == DwordSource::Kind::UserData ? opt_.draw->user_data[source.index & 15]
                                                                       : slot_values_.at(source.index)) & mask;
    for (const Specialization& sp : out_.specializations) {
        if (sp.source == source && sp.mask == mask) return value;
    }
    out_.specializations.push_back({source, mask, value});
    return value;
}

namespace {
struct ImageDim {
    spv::Dim dim;
    uint32_t arrayed;
    unsigned coords;  // address VGPRs of the body (coordinates, slice or face), without LOD
    unsigned spatial; // coordinates that offsets and gradients apply to
};
ImageDim image_dim(ImageView v) {
    switch (v) {
        case ImageView::D1: return {spv::Dim1D, 0, 1, 1};
        case ImageView::D2: return {spv::Dim2D, 0, 2, 2};
        case ImageView::D3: return {spv::Dim3D, 0, 3, 3};
        case ImageView::Cube: return {spv::DimCube, 0, 3, 2};
        case ImageView::D1Array: return {spv::Dim1D, 1, 2, 1};
        case ImageView::D2Array: return {spv::Dim2D, 1, 3, 2};
        case ImageView::CubeArray: return {spv::DimCube, 1, 3, 2};
    }
    return {spv::Dim2D, 0, 2, 2};
}

std::vector<uint32_t> key_of(const std::vector<DwordSource>& words) {
    std::vector<uint32_t> key;
    for (const DwordSource& w : words) {
        key.push_back(static_cast<uint32_t>(w.kind));
        key.push_back(w.index);
    }
    return key;
}
}  // namespace

uint32_t Translator::buffer_var(const Instruction& in, uint32_t sgpr) {
    return buffer_var(in, sgpr, descriptor(in, sgpr, 4, "buffer descriptor"));
}

uint32_t Translator::buffer_var(const Instruction& in, uint32_t sgpr, const std::vector<DwordSource>& words) {
    const auto it = buffers_.find(key_of(words));
    if (it != buffers_.end()) return it->second;
    if (runtime_array_ == 0) {
        runtime_array_ = m_.type_runtime_array(u32_);
        m_.decorate(runtime_array_, spv::DecorationArrayStride, {4});
    }
    const uint32_t block = m_.type_struct({runtime_array_});
    m_.decorate(block, spv::DecorationBlock);
    m_.member_decorate(block, 0, spv::DecorationOffset, {0});
    if (!out_.writes_memory) m_.member_decorate(block, 0, spv::DecorationNonWritable);
    const uint32_t var = m_.variable(m_.type_pointer(spv::StorageClassStorageBuffer, block), spv::StorageClassStorageBuffer);
    const uint32_t binding = next_binding_++;
    m_.decorate(var, spv::DecorationDescriptorSet, {opt_.descriptor_set});
    m_.decorate(var, spv::DecorationBinding, {binding});
    m_.name(var, "buffer_s" + std::to_string(sgpr));
    const uint32_t slot = kConstantWords + static_cast<uint32_t>(buffer_slots_.size());
    if (slot >= kConstantBlockWords) not_translated(in, "more than " + std::to_string(kBufferOffsetWords) + " buffers");
    buffer_slots_[var] = slot;
    buffer_bindings_[var] = out_.bindings.size();
    out_.bindings.push_back({ShaderBinding::Kind::Buffer, binding, sgpr, words, ImageView::D2, ImageComponent::Float, false, slot});
    buffers_.emplace(key_of(words), var);  // SPIR-V 1.3 entry interfaces list only Input / Output variables
    return var;
}

uint32_t Translator::bound_byte(uint32_t buffer, uint32_t byte_offset) {
    // Offsets are from the V# base, which lies the slot's bytes above the bound offset.
    const auto it = buffer_slots_.find(buffer);
    return it != buffer_slots_.end() ? m_.op(spv::OpIAdd, u32_, {byte_offset, constant_word(it->second)}) : byte_offset;
}

uint32_t Translator::buffer_pointer(uint32_t buffer, uint32_t byte_offset) {
    const uint32_t index = m_.op(spv::OpShiftRightLogical, u32_, {bound_byte(buffer, byte_offset), u(2)});
    const uint32_t ptr = m_.type_pointer(spv::StorageClassStorageBuffer, u32_);
    return m_.op(spv::OpAccessChain, ptr, {buffer, u(0), index});
}

uint32_t Translator::load_dword(uint32_t buffer, uint32_t byte_offset) {
    return m_.op(spv::OpLoad, u32_, {buffer_pointer(buffer, byte_offset)});
}

void Translator::if_active(const std::function<void()>& body) {
    // Memory writes happen only for lanes on in EXEC (register writes select instead).
    if (!dynamic_) {
        body();
        return;
    }
    const uint32_t cond = active();  // before the merge: it must directly precede the branch
    const uint32_t then = m_.id(), merge = m_.id();
    m_.op_void(spv::OpSelectionMerge, {merge, spv::SelectionControlMaskNone});
    m_.op_void(spv::OpBranchConditional, {cond, then, merge});
    m_.block(then);
    body();
    m_.op_void(spv::OpBranch, {merge});
    m_.block(merge);
}

uint32_t Translator::image_var(const Instruction& in, uint32_t sgpr, ImageView view, ImageComponent comp, bool depth,
                               uint32_t* type_out) {
    const auto words = descriptor(in, sgpr, (in.flags & kFlagR128) ? 4 : 8, "image descriptor");
    const ImageDim id = image_dim(view);
    const uint32_t ctype = comp == ImageComponent::Uint ? u32_ : comp == ImageComponent::Sint ? i32_ : f32_;
    const uint32_t type = m_.type_image(ctype, id.dim, depth ? 1 : 0, id.arrayed, 0, 1, spv::ImageFormatUnknown);
    *type_out = type;
    if (id.dim == spv::Dim1D) m_.capability(spv::CapabilitySampled1D);
    if (view == ImageView::CubeArray) m_.capability(spv::CapabilitySampledCubeArray);
    auto key = key_of(words);  // one variable per descriptor and view
    key.push_back((static_cast<uint32_t>(view) << 16) | (static_cast<uint32_t>(comp) << 8) | (depth ? 1u : 0u));
    const auto it = images_.find(key);
    if (it != images_.end()) return it->second;
    const uint32_t var = m_.variable(m_.type_pointer(spv::StorageClassUniformConstant, type), spv::StorageClassUniformConstant);
    const uint32_t binding = next_binding_++;
    m_.decorate(var, spv::DecorationDescriptorSet, {opt_.descriptor_set});
    m_.decorate(var, spv::DecorationBinding, {binding});
    m_.name(var, "image_s" + std::to_string(sgpr));
    out_.bindings.push_back({ShaderBinding::Kind::Image, binding, sgpr, words, view, comp, depth});
    images_.emplace(key, var);
    return var;
}

uint32_t Translator::sampler_var(const Instruction& in, uint32_t sgpr, bool compare) {
    const auto words = descriptor(in, sgpr, 4, "sampler descriptor");
    auto key = key_of(words);  // a comparing sampler is its own binding
    key.push_back(compare ? 1u : 0u);
    const auto it = samplers_.find(key);
    if (it != samplers_.end()) return it->second;
    const uint32_t type = m_.type_sampler();
    const uint32_t var = m_.variable(m_.type_pointer(spv::StorageClassUniformConstant, type), spv::StorageClassUniformConstant);
    const uint32_t binding = next_binding_++;
    m_.decorate(var, spv::DecorationDescriptorSet, {opt_.descriptor_set});
    m_.decorate(var, spv::DecorationBinding, {binding});
    m_.name(var, "sampler_s" + std::to_string(sgpr));
    out_.bindings.push_back({ShaderBinding::Kind::Sampler, binding, sgpr, words, ImageView::D2, ImageComponent::Float, compare});
    samplers_.emplace(key, var);
    return var;
}

uint32_t Translator::input_var(uint32_t attr) {
    const auto it = inputs_.find(attr);
    if (it != inputs_.end()) return it->second;
    const int8_t mapped = attr < 32 ? opt_.ps_input_location[attr] : -1;
    const uint32_t location = mapped >= 0 ? static_cast<uint32_t>(mapped) : attr;
    const uint32_t var = m_.variable(m_.type_pointer(spv::StorageClassInput, v4f_), spv::StorageClassInput);
    m_.decorate(var, spv::DecorationLocation, {location});
    m_.name(var, "attr" + std::to_string(attr));
    inputs_.emplace(attr, var);
    interface_.push_back(var);
    out_.inputs_read |= 1u << attr;
    return var;
}

uint32_t Translator::output_var(std::map<uint32_t, uint32_t>& vars, uint32_t location, const char* prefix) {
    const auto it = vars.find(location);
    if (it != vars.end()) return it->second;
    const uint32_t var = m_.variable(m_.type_pointer(spv::StorageClassOutput, v4f_), spv::StorageClassOutput);
    if (opt_.kind == ShaderKind::Pixel && opt_.dual_source && &vars == &colours_ && location == 1) {
        m_.decorate(var, spv::DecorationLocation, {0});  // the second source of target 0
        m_.decorate(var, spv::DecorationIndex, {1});
    } else {
        m_.decorate(var, spv::DecorationLocation, {location});
    }
    m_.name(var, prefix + std::to_string(location));
    vars.emplace(location, var);
    interface_.push_back(var);
    return var;
}

void Translator::scalar(const Instruction& in) {
    const std::string name = in.name;
    if (name == "S_NOP" || name == "S_WAITCNT" || name == "S_TTRACEDATA" || name == "S_SETPRIO" || name == "S_DCACHE_INV") {
        return;  // scheduling hints and markers: no effect on results
    }
    // A constant moved into an SGPR is a known draw-time value too (God of War builds V#s from
    // user data and literals: s_mov_b32 s10, -1 / s11, 0x2000c004).
    if (name == "S_MOV_B32") {
        std::optional<DwordSource> source = source_of(in.src[0]);
        const uint32_t c = in.src[0];
        if (c == op::kLiteral) source = DwordSource{DwordSource::Kind::Constant, in.literal};
        else if (c >= 128 && c <= 192) source = DwordSource{DwordSource::Kind::Constant, c - 128};
        else if (c >= 193 && c <= 208) source = DwordSource{DwordSource::Kind::Constant, static_cast<uint32_t>(-static_cast<int32_t>(c - 192))};
        write_sgpr(in, in.dst, read(in, in.src[0]), source);
        return;
    }
    if (name == "S_MOVK_I32") {
        write_sgpr(in, in.dst, u(static_cast<uint32_t>(in.simm16)), DwordSource{DwordSource::Kind::Constant, static_cast<uint32_t>(in.simm16)});
        return;
    }
    if (scalar64(in, name)) return;
    if (in.format == Format::SOPC) {
        const uint32_t a = read(in, in.src[0]), b = read(in, in.src[1]);
        static const std::map<std::string, spv::Op> cmps = {
            {"S_CMP_EQ_I32", spv::OpIEqual},          {"S_CMP_LG_I32", spv::OpINotEqual},
            {"S_CMP_GT_I32", spv::OpSGreaterThan},    {"S_CMP_GE_I32", spv::OpSGreaterThanEqual},
            {"S_CMP_LT_I32", spv::OpSLessThan},       {"S_CMP_LE_I32", spv::OpSLessThanEqual},
            {"S_CMP_EQ_U32", spv::OpIEqual},          {"S_CMP_LG_U32", spv::OpINotEqual},
            {"S_CMP_GT_U32", spv::OpUGreaterThan},    {"S_CMP_GE_U32", spv::OpUGreaterThanEqual},
            {"S_CMP_LT_U32", spv::OpULessThan},       {"S_CMP_LE_U32", spv::OpULessThanEqual}};
        const auto it = cmps.find(name);
        if (it != cmps.end()) {
            write_scc(m_.op(it->second, bool_, {a, b}));
            return;
        }
        if (name == "S_BITCMP0_B32" || name == "S_BITCMP1_B32") {
            const uint32_t bit = m_.op(spv::OpBitwiseAnd, u32_,
                                       {m_.op(spv::OpShiftRightLogical, u32_, {a, m_.op(spv::OpBitwiseAnd, u32_, {b, u(31)})}), u(1)});
            write_scc(m_.op(name == "S_BITCMP1_B32" ? spv::OpINotEqual : spv::OpIEqual, bool_, {bit, u(0)}));
            return;
        }
        not_translated(in);
    }
    if (in.format == Format::SOPK) {
        const uint32_t d = read(in, in.dst);
        const uint32_t k = u(static_cast<uint32_t>(in.simm16));                       // sign-extended
        const uint32_t ku = u(static_cast<uint32_t>(static_cast<uint16_t>(in.simm16)));  // zero-extended
        static const std::map<std::string, spv::Op> cmps = {
            {"S_CMPK_EQ_I32", spv::OpIEqual},       {"S_CMPK_LG_I32", spv::OpINotEqual},
            {"S_CMPK_GT_I32", spv::OpSGreaterThan}, {"S_CMPK_GE_I32", spv::OpSGreaterThanEqual},
            {"S_CMPK_LT_I32", spv::OpSLessThan},    {"S_CMPK_LE_I32", spv::OpSLessThanEqual},
            {"S_CMPK_EQ_U32", spv::OpIEqual},       {"S_CMPK_LG_U32", spv::OpINotEqual},
            {"S_CMPK_GT_U32", spv::OpUGreaterThan}, {"S_CMPK_GE_U32", spv::OpUGreaterThanEqual},
            {"S_CMPK_LT_U32", spv::OpULessThan},    {"S_CMPK_LE_U32", spv::OpULessThanEqual}};
        const auto it = cmps.find(name);
        if (it != cmps.end()) {
            write_scc(m_.op(it->second, bool_, {d, name.back() == '2' && name[name.size() - 3] == 'U' ? ku : k}));
            return;
        }
        if (name == "S_ADDK_I32") {
            const uint32_t r = m_.op(spv::OpIAdd, u32_, {d, k});
            // Signed overflow: both inputs share a sign the result does not.
            const uint32_t ov = m_.op(spv::OpBitwiseAnd, u32_, {m_.op(spv::OpBitwiseXor, u32_, {d, r}), m_.op(spv::OpBitwiseXor, u32_, {k, r})});
            write_scc(m_.op(spv::OpSLessThan, bool_, {to_i(ov), m_.constant_i32(0)}));
            write_sgpr(in, in.dst, r);
            return;
        }
        if (name == "S_MULK_I32") {
            write_sgpr(in, in.dst, m_.op(spv::OpIMul, u32_, {d, k}));
            return;
        }
        if (name == "S_CMOVK_I32") {
            write_sgpr(in, in.dst, select(m_.op(spv::OpINotEqual, bool_, {read(in, op::kScc), u(0)}), k, d, u32_));
            return;
        }
        not_translated(in);
    }
    if (in.format == Format::SOP1 && name != "S_MOV_B64" && name != "S_WQM_B64") {
        const uint32_t a = read(in, in.src[0]);
        if (name == "S_NOT_B32") {
            const uint32_t r = m_.op(spv::OpNot, u32_, {a});
            write_scc(m_.op(spv::OpINotEqual, bool_, {r, u(0)}));
            write_sgpr(in, in.dst, r);
            return;
        }
        if (name == "S_BCNT1_I32_B32") {
            const uint32_t r = m_.op(spv::OpBitCount, u32_, {a});
            write_scc(m_.op(spv::OpINotEqual, bool_, {r, u(0)}));
            write_sgpr(in, in.dst, r);
            return;
        }
        if (name == "S_FF1_I32_B32") {  // lowest set bit, -1 when none (FindILsb gives -1 for 0)
            write_sgpr(in, in.dst, ext(GLSLstd450FindILsb, u32_, {a}));
            return;
        }
        if (name == "S_BREV_B32") {
            write_sgpr(in, in.dst, m_.op(spv::OpBitReverse, u32_, {a}));
            return;
        }
        if (name == "S_BITSET0_B32" || name == "S_BITSET1_B32") {  // D[S0[4:0]] = 0 / 1, the rest kept
            const uint32_t bit = m_.op(spv::OpShiftLeftLogical, u32_, {u(1), m_.op(spv::OpBitwiseAnd, u32_, {a, u(31)})});
            const uint32_t d = read(in, in.dst);
            write_sgpr(in, in.dst, name == "S_BITSET1_B32" ? m_.op(spv::OpBitwiseOr, u32_, {d, bit})
                                                           : m_.op(spv::OpBitwiseAnd, u32_, {d, m_.op(spv::OpNot, u32_, {bit})}));
            return;
        }
        not_translated(in);
    }
    if ((name == "S_MOV_B64" || name == "S_WQM_B64") && !dynamic_) {
        // Copies of a full mask, and whole-quad mode of one, stay full. EXEC only ever takes
        // such a value here: anything that could clear lanes is control flow (not yet).
        const uint32_t src = in.src[0];
        const bool src_pair = src <= op::kSgprLast || src == op::kVccLo || src == op::kExecLo;
        const bool src_full = src_pair && full_.count(src) != 0;
        if (in.dst == op::kExecLo) {
            if (!src_full) not_translated(in, "EXEC set to a mask that may clear lanes");
            return;
        }
        if (in.dst != op::kVccLo && (in.dst > op::kSgprLast || in.dst % 2 != 0)) not_translated(in);
        if (name == "S_WQM_B64" && !src_full) not_translated(in, "whole-quad mode of a partial mask");
        uint32_t lo, hi;
        if (src_full) {
            lo = hi = u(0xFFFFFFFFu);
        } else if (src_pair && src != op::kExecLo) {
            lo = read(in, src);
            hi = read(in, src + 1);
            write_sgpr(in, in.dst, lo, source_of(src));  // a copied pointer or descriptor keeps its source
            write_sgpr(in, in.dst + 1, hi, source_of(src + 1));
            return;
        } else if (src == op::kZero || (src >= op::kIntPosFirst && src <= op::kIntNegLast) || src == op::kLiteral) {
            lo = read(in, src);  // integer constants are sign-extended to 64 bits
            hi = u(src >= op::kIntNegFirst && src <= op::kIntNegLast ? 0xFFFFFFFFu : 0u);
        } else {
            not_translated(in, "64-bit source " + operand_text(src, in.literal));
        }
        write_sgpr(in, in.dst, lo);
        write_sgpr(in, in.dst + 1, hi);
        if (src_full) full_.insert(in.dst);
        return;
    }
    if (in.format == Format::SOP2) {
        const uint32_t a = read(in, in.src[0]), b = read(in, in.src[1]);
        uint32_t r = 0;
        if (name == "S_ADD_U32") {
            r = m_.op(spv::OpIAdd, u32_, {a, b});
            write_scc(m_.op(spv::OpULessThan, bool_, {r, a}));  // carry out
        } else if (name == "S_SUB_U32") {
            r = m_.op(spv::OpISub, u32_, {a, b});
            write_scc(m_.op(spv::OpULessThan, bool_, {a, b}));  // borrow
        } else if (name == "S_MUL_I32") {
            r = m_.op(spv::OpIMul, u32_, {a, b});
        } else if (name == "S_ADD_I32" || name == "S_SUB_I32") {
            const bool add = name == "S_ADD_I32";
            r = m_.op(add ? spv::OpIAdd : spv::OpISub, u32_, {a, b});
            // Signed overflow: add when a and b share a sign r does not; sub when a and b differ
            // in sign and r differs from a.
            const uint32_t ov = add ? m_.op(spv::OpBitwiseAnd, u32_, {m_.op(spv::OpBitwiseXor, u32_, {a, r}), m_.op(spv::OpBitwiseXor, u32_, {b, r})})
                                    : m_.op(spv::OpBitwiseAnd, u32_, {m_.op(spv::OpBitwiseXor, u32_, {a, b}), m_.op(spv::OpBitwiseXor, u32_, {a, r})});
            write_scc(m_.op(spv::OpSLessThan, bool_, {to_i(ov), m_.constant_i32(0)}));
        } else if (name == "S_ADDC_U32" || name == "S_SUBB_U32") {
            const uint32_t cin = read(in, op::kScc);
            const uint32_t st = m_.type_struct({u32_, u32_});
            if (name == "S_ADDC_U32") {
                const uint32_t t = m_.op(spv::OpIAddCarry, st, {a, b});
                const uint32_t t2 = m_.op(spv::OpIAddCarry, st, {m_.op(spv::OpCompositeExtract, u32_, {t, 0}), cin});
                r = m_.op(spv::OpCompositeExtract, u32_, {t2, 0});
                write_scc(m_.op(spv::OpINotEqual, bool_, {m_.op(spv::OpBitwiseOr, u32_, {m_.op(spv::OpCompositeExtract, u32_, {t, 1}), m_.op(spv::OpCompositeExtract, u32_, {t2, 1})}), u(0)}));
            } else {
                const uint32_t t = m_.op(spv::OpISubBorrow, st, {a, b});
                const uint32_t t2 = m_.op(spv::OpISubBorrow, st, {m_.op(spv::OpCompositeExtract, u32_, {t, 0}), cin});
                r = m_.op(spv::OpCompositeExtract, u32_, {t2, 0});
                write_scc(m_.op(spv::OpINotEqual, bool_, {m_.op(spv::OpBitwiseOr, u32_, {m_.op(spv::OpCompositeExtract, u32_, {t, 1}), m_.op(spv::OpCompositeExtract, u32_, {t2, 1})}), u(0)}));
            }
        } else if (name == "S_BFM_B32") {
            // A bit-field mask: ((1 << S0[4:0]) - 1) << S1[4:0]; SCC is left as it was.
            const uint32_t width = m_.op(spv::OpBitwiseAnd, u32_, {a, u(31)});
            const uint32_t mask = m_.op(spv::OpISub, u32_, {m_.op(spv::OpShiftLeftLogical, u32_, {u(1), width}), u(1)});
            r = m_.op(spv::OpShiftLeftLogical, u32_, {mask, m_.op(spv::OpBitwiseAnd, u32_, {b, u(31)})});
        } else if (name == "S_CSELECT_B32") {
            r = select(m_.op(spv::OpINotEqual, bool_, {read(in, op::kScc), u(0)}), a, b, u32_);
        } else if (name == "S_MIN_I32" || name == "S_MAX_I32" || name == "S_MIN_U32" || name == "S_MAX_U32") {
            const bool min = name.compare(2, 3, "MIN") == 0, sgn = name.back() == '2' && name[name.size() - 3] == 'I';
            const spv::Op cmp = min ? (sgn ? spv::OpSLessThan : spv::OpULessThan) : (sgn ? spv::OpSGreaterThan : spv::OpUGreaterThan);
            const uint32_t pick_a = m_.op(cmp, bool_, {a, b});
            r = select(pick_a, a, b, u32_);
            write_scc(pick_a);  // SCC = 1 if S0 is chosen
        } else {
            if (name == "S_AND_B32") r = m_.op(spv::OpBitwiseAnd, u32_, {a, b});
            else if (name == "S_OR_B32") r = m_.op(spv::OpBitwiseOr, u32_, {a, b});
            else if (name == "S_XOR_B32") r = m_.op(spv::OpBitwiseXor, u32_, {a, b});
            else if (name == "S_ANDN2_B32") r = m_.op(spv::OpBitwiseAnd, u32_, {a, m_.op(spv::OpNot, u32_, {b})});
            else if (name == "S_LSHL_B32") r = m_.op(spv::OpShiftLeftLogical, u32_, {a, m_.op(spv::OpBitwiseAnd, u32_, {b, u(31)})});
            else if (name == "S_LSHR_B32") r = m_.op(spv::OpShiftRightLogical, u32_, {a, m_.op(spv::OpBitwiseAnd, u32_, {b, u(31)})});
            else if (name == "S_ASHR_I32") r = m_.op(spv::OpShiftRightArithmetic, u32_, {a, m_.op(spv::OpBitwiseAnd, u32_, {b, u(31)})});
            else if (name == "S_BFE_U32") {
                const uint32_t offset = m_.op(spv::OpBitwiseAnd, u32_, {b, u(31)});
                const uint32_t width = m_.op(spv::OpBitwiseAnd, u32_, {m_.op(spv::OpShiftRightLogical, u32_, {b, u(16)}), u(0x7F)});
                const uint32_t mask = m_.op(spv::OpISub, u32_, {m_.op(spv::OpShiftLeftLogical, u32_, {u(1), width}), u(1)});
                r = m_.op(spv::OpBitwiseAnd, u32_, {m_.op(spv::OpShiftRightLogical, u32_, {a, offset}), mask});
            } else if (name == "S_BFE_I32") {
                // S0 >> S1[4:0], sign-extended from its S1[22:16]-bit field (0 bits: 0; 32 or more:
                // the whole shifted word). Bloodborne's hull shaders sign-extend 24 bits so.
                const uint32_t offset = m_.op(spv::OpBitwiseAnd, u32_, {b, u(31)});
                const uint32_t width = m_.op(spv::OpBitwiseAnd, u32_, {m_.op(spv::OpShiftRightLogical, u32_, {b, u(16)}), u(0x7F)});
                const uint32_t shifted = to_u(m_.op(spv::OpShiftRightArithmetic, i32_, {to_i(a), offset}));
                const uint32_t up = m_.op(spv::OpISub, u32_, {u(32), ext(GLSLstd450UMin, u32_, {width, u(32)})});
                const uint32_t narrow = to_u(m_.op(spv::OpShiftRightArithmetic, i32_,
                                                   {to_i(m_.op(spv::OpShiftLeftLogical, u32_, {shifted, ext(GLSLstd450UMin, u32_, {up, u(31)})})),
                                                    ext(GLSLstd450UMin, u32_, {up, u(31)})}));
                r = select(m_.op(spv::OpIEqual, bool_, {width, u(0)}), u(0),
                           select(m_.op(spv::OpUGreaterThanEqual, bool_, {width, u(32)}), shifted, narrow, u32_), u32_);
            } else not_translated(in);
            write_scc(m_.op(spv::OpINotEqual, bool_, {r, u(0)}));
        }
        write_sgpr(in, in.dst, r);
        return;
    }
    not_translated(in);
}

bool Translator::scalar64(const Instruction& in, const std::string& name) {
    using Pair = std::pair<uint32_t, uint32_t>;
    auto each = [&](Pair a, Pair b, spv::Op o) { return Pair{m_.op(o, u32_, {a.first, b.first}), m_.op(o, u32_, {a.second, b.second})}; };
    auto inv = [&](Pair a) { return Pair{m_.op(spv::OpNot, u32_, {a.first}), m_.op(spv::OpNot, u32_, {a.second})}; };
    // The two-input mask logic shared by S_*_B64 and S_*_SAVEEXEC_B64.
    auto logic = [&](const std::string& opname, Pair a, Pair b, bool* known) -> Pair {
        *known = true;
        if (opname == "AND") return each(a, b, spv::OpBitwiseAnd);
        if (opname == "OR") return each(a, b, spv::OpBitwiseOr);
        if (opname == "XOR") return each(a, b, spv::OpBitwiseXor);
        if (opname == "ANDN2") return each(a, inv(b), spv::OpBitwiseAnd);
        if (opname == "ORN2") return each(a, inv(b), spv::OpBitwiseOr);
        if (opname == "NAND") return inv(each(a, b, spv::OpBitwiseAnd));
        if (opname == "NOR") return inv(each(a, b, spv::OpBitwiseOr));
        if (opname == "XNOR") return inv(each(a, b, spv::OpBitwiseXor));
        *known = false;
        return {};
    };
    if (name == "S_MOV_B64" && dynamic_) {  // with real masks (programs without them take the path in scalar())
        const Pair v = read_pair(in, in.src[0]);
        const auto lo = source_of(in.src[0]), hi = source_of(in.src[0] + 1);
        write_pair(in, in.dst, v);
        if (in.dst <= op::kSgprLast - 1) {  // a copied pointer or descriptor keeps its source
            sources_[in.dst] = in.src[0] <= op::kSgprLast - 1 ? lo : std::nullopt;
            sources_[in.dst + 1] = in.src[0] <= op::kSgprLast - 1 ? hi : std::nullopt;
        }
        return true;
    }
    if (name == "S_WQM_B64" && dynamic_) {  // a quad is on when any of its four lanes is
        const Pair v = read_pair(in, in.src[0]);
        auto wqm = [&](uint32_t w) {
            uint32_t any = w;
            for (uint32_t sh = 1; sh < 4; ++sh) any = m_.op(spv::OpBitwiseOr, u32_, {any, m_.op(spv::OpShiftRightLogical, u32_, {w, u(sh)})});
            const uint32_t q = m_.op(spv::OpBitwiseAnd, u32_, {any, u(0x11111111u)});
            return m_.op(spv::OpIMul, u32_, {q, u(0xF)});
        };
        const Pair r{wqm(v.first), wqm(v.second)};
        write_pair(in, in.dst, r);
        write_scc(nonzero(r));
        return true;
    }
    if (name == "S_LSHL_B64" || name == "S_LSHR_B64") {  // D = S0 shifted by S1[5:0]; SCC = D != 0
        const Pair v = read_pair(in, in.src[0]);
        auto uop = [&](spv::Op o, uint32_t a, uint32_t b) { return m_.op(o, u32_, {a, b}); };
        const uint32_t sh = uop(spv::OpBitwiseAnd, read(in, in.src[1]), u(63));
        const uint32_t small = m_.op(spv::OpULessThan, bool_, {sh, u(32)});
        const uint32_t s32 = uop(spv::OpBitwiseAnd, sh, u(31));
        const uint32_t none = m_.op(spv::OpIEqual, bool_, {s32, u(0)});
        const uint32_t back = uop(spv::OpISub, u(32), s32);
        Pair r;
        if (name == "S_LSHL_B64") {
            const uint32_t carried = select(none, u(0), uop(spv::OpShiftRightLogical, v.first, back), u32_);
            r.first = select(small, uop(spv::OpShiftLeftLogical, v.first, s32), u(0), u32_);
            r.second = select(small, uop(spv::OpBitwiseOr, uop(spv::OpShiftLeftLogical, v.second, s32), carried),
                              uop(spv::OpShiftLeftLogical, v.first, s32), u32_);
        } else {
            const uint32_t carried = select(none, u(0), uop(spv::OpShiftLeftLogical, v.second, back), u32_);
            r.first = select(small, uop(spv::OpBitwiseOr, uop(spv::OpShiftRightLogical, v.first, s32), carried),
                             uop(spv::OpShiftRightLogical, v.second, s32), u32_);
            r.second = select(small, uop(spv::OpShiftRightLogical, v.second, s32), u(0), u32_);
        }
        write_pair(in, in.dst, r);
        write_scc(nonzero(r));
        return true;
    }
    if (name == "S_NOT_B64") {
        const Pair r = inv(read_pair(in, in.src[0]));
        write_pair(in, in.dst, r);
        write_scc(nonzero(r));
        return true;
    }
    if (name == "S_BCNT1_I32_B64") {
        const Pair v = read_pair(in, in.src[0]);
        const uint32_t r = m_.op(spv::OpIAdd, u32_, {m_.op(spv::OpBitCount, u32_, {v.first}), m_.op(spv::OpBitCount, u32_, {v.second})});
        write_scc(m_.op(spv::OpINotEqual, bool_, {r, u(0)}));
        write_sgpr(in, in.dst, r);
        return true;
    }
    if (name == "S_FF1_I32_B64") {
        const Pair v = read_pair(in, in.src[0]);
        const uint32_t lo_bit = ext(GLSLstd450FindILsb, u32_, {v.first});
        const uint32_t hi_bit = m_.op(spv::OpIAdd, u32_, {ext(GLSLstd450FindILsb, u32_, {v.second}), u(32)});
        const uint32_t hi_or_none = select(m_.op(spv::OpINotEqual, bool_, {v.second, u(0)}), hi_bit, u(0xFFFFFFFFu), u32_);
        write_sgpr(in, in.dst, select(m_.op(spv::OpINotEqual, bool_, {v.first, u(0)}), lo_bit, hi_or_none, u32_));
        return true;
    }
    if (name == "S_CSELECT_B64") {
        const Pair a = read_pair(in, in.src[0]), b = read_pair(in, in.src[1]);
        const uint32_t c = m_.op(spv::OpINotEqual, bool_, {read(in, op::kScc), u(0)});
        write_pair(in, in.dst, {select(c, a.first, b.first, u32_), select(c, a.second, b.second, u32_)});
        return true;
    }
    if (name.size() > 6 && name.compare(name.size() - 4, 4, "_B64") == 0 && name.rfind("S_", 0) == 0) {
        const std::string body = name.substr(2, name.size() - 6);  // e.g. "AND", "ANDN2_SAVEEXEC"
        bool known = false;
        if (body.size() > 9 && body.compare(body.size() - 9, 9, "_SAVEEXEC") == 0) {
            // D = EXEC; EXEC = S0 op EXEC; SCC = EXEC != 0.
            if (!dynamic_) not_translated(in, "EXEC changes need lane masks");
            const Pair s0 = read_pair(in, in.src[0]);
            const Pair exec{load_reg(op::kExecLo, "exec_lo"), load_reg(op::kExecHi, "exec_hi")};
            const Pair r = logic(body.substr(0, body.size() - 9), s0, exec, &known);
            if (!known) not_translated(in);
            write_pair(in, in.dst, exec);
            write_pair(in, op::kExecLo, r);
            write_scc(nonzero(r));
            return true;
        }
        if (in.format == Format::SOP2) {
            const Pair r = logic(body, read_pair(in, in.src[0]), read_pair(in, in.src[1]), &known);
            if (known) {
                write_pair(in, in.dst, r);
                write_scc(nonzero(r));
                return true;
            }
        }
    }
    return false;
}

void Translator::compare(const Instruction& in) {
    // V_CMP{,X,S,SX}_<op>_<type>: the result is a mask of the active lanes where the comparison
    // holds; CMPX also writes it to EXEC.
    const std::string name = in.name;
    const std::size_t a = name.find('_', 2), b = name.rfind('_');
    const std::string kind = name.substr(2, a - 2), cmp = name.substr(a + 1, b - a - 1), type = name.substr(b + 1);
    if (!dynamic_) not_translated(in, "compares need lane masks");
    const bool wide = type == "U64" || type == "I64";
    if ((cmp == "CLASS" && type != "F32") || (type != "F32" && type != "I32" && type != "U32" && !wide)) not_translated(in);
    if (wide && cmp != "EQ" && cmp != "LG" && cmp != "NE" && cmp != "F" && cmp != "TRU") not_translated(in);
    uint32_t cond = 0;
    if (wide && cmp != "F" && cmp != "TRU") {  // 64-bit (in)equality: both halves
        auto halves = [&](uint32_t code) -> std::pair<uint32_t, uint32_t> {
            if (code >= op::kVgprFirst) {
                return {m_.op(spv::OpLoad, u32_, {vgpr_var(code - op::kVgprFirst)}), m_.op(spv::OpLoad, u32_, {vgpr_var(code - op::kVgprFirst + 1)})};
            }
            return read_pair(in, code);
        };
        const auto x = halves(in.src[0]), y = halves(in.src[1]);
        const uint32_t eq = m_.op(spv::OpLogicalAnd, bool_, {m_.op(spv::OpIEqual, bool_, {x.first, y.first}),
                                                             m_.op(spv::OpIEqual, bool_, {x.second, y.second})});
        cond = cmp == "EQ" ? eq : m_.op(spv::OpLogicalNot, bool_, {eq});
    } else if (cmp == "CLASS") {
        // Bit n of S1 selects class n of S0: 0 signalling NaN, 1 quiet NaN, 2 -inf, 3 -normal,
        // 4 -denormal, 5 -0, 6 +0, 7 +denormal, 8 +normal, 9 +inf.
        const uint32_t bits = to_u(src_f(in, 0)), mask = src_u(in, 1);
        const uint32_t exp = m_.op(spv::OpBitFieldUExtract, u32_, {bits, u(23), u(8)});
        const uint32_t mant = m_.op(spv::OpBitwiseAnd, u32_, {bits, u(0x7FFFFFu)});
        const uint32_t neg = m_.op(spv::OpINotEqual, bool_, {m_.op(spv::OpShiftRightLogical, u32_, {bits, u(31)}), u(0)});
        const uint32_t max_exp = m_.op(spv::OpIEqual, bool_, {exp, u(255)}), zero_exp = m_.op(spv::OpIEqual, bool_, {exp, u(0)});
        const uint32_t zero_mant = m_.op(spv::OpIEqual, bool_, {mant, u(0)});
        const uint32_t quiet = m_.op(spv::OpINotEqual, bool_, {m_.op(spv::OpBitwiseAnd, u32_, {mant, u(1u << 22)}), u(0)});
        auto by_sign = [&](uint32_t n, uint32_t p) { return select(neg, u(n), u(p), u32_); };
        const uint32_t nan = select(quiet, u(1), u(0), u32_);
        const uint32_t special = select(zero_mant, by_sign(2, 9), nan, u32_);
        const uint32_t small = select(zero_mant, by_sign(5, 6), by_sign(4, 7), u32_);
        const uint32_t cls = select(max_exp, special, select(zero_exp, small, by_sign(3, 8), u32_), u32_);
        cond = m_.op(spv::OpINotEqual, bool_, {m_.op(spv::OpBitwiseAnd, u32_, {m_.op(spv::OpShiftRightLogical, u32_, {mask, cls}), u(1)}), u(0)});
    } else if (cmp == "F") {
        cond = m_.constant_bool(false);
    } else if (cmp == "TRU") {
        cond = m_.constant_bool(true);
    } else if (type == "F32") {
        const uint32_t x = src_f(in, 0), y = src_f(in, 1);
        static const std::map<std::string, spv::Op> ops = {
            {"LT", spv::OpFOrdLessThan},          {"EQ", spv::OpFOrdEqual},          {"LE", spv::OpFOrdLessThanEqual},
            {"GT", spv::OpFOrdGreaterThan},       {"LG", spv::OpFOrdNotEqual},       {"GE", spv::OpFOrdGreaterThanEqual},
            {"NGE", spv::OpFUnordLessThan},       {"NLG", spv::OpFUnordEqual},       {"NGT", spv::OpFUnordLessThanEqual},
            {"NLE", spv::OpFUnordGreaterThan},    {"NEQ", spv::OpFUnordNotEqual},    {"NLT", spv::OpFUnordGreaterThanEqual}};
        const auto it = ops.find(cmp);
        if (it != ops.end()) {
            cond = m_.op(it->second, bool_, {x, y});
        } else if (cmp == "O" || cmp == "U") {
            const uint32_t nan = m_.op(spv::OpLogicalOr, bool_, {m_.op(spv::OpIsNan, bool_, {x}), m_.op(spv::OpIsNan, bool_, {y})});
            cond = cmp == "U" ? nan : m_.op(spv::OpLogicalNot, bool_, {nan});
        } else {
            not_translated(in);
        }
    } else {
        const uint32_t x = src_u(in, 0), y = src_u(in, 1);
        const bool sgn = type == "I32";
        static const std::map<std::string, std::pair<spv::Op, spv::Op>> ops = {
            {"LT", {spv::OpSLessThan, spv::OpULessThan}},       {"EQ", {spv::OpIEqual, spv::OpIEqual}},
            {"LE", {spv::OpSLessThanEqual, spv::OpULessThanEqual}}, {"GT", {spv::OpSGreaterThan, spv::OpUGreaterThan}},
            {"LG", {spv::OpINotEqual, spv::OpINotEqual}},       {"GE", {spv::OpSGreaterThanEqual, spv::OpUGreaterThanEqual}}};
        const auto it = ops.find(cmp);
        if (it == ops.end()) not_translated(in);
        cond = m_.op(sgn ? it->second.first : it->second.second, bool_, {x, y});
    }
    const auto mask = ballot(m_.op(spv::OpLogicalAnd, bool_, {cond, active()}));
    write_pair(in, in.format == Format::VOPC ? op::kVccLo : in.dst, mask);
    if (kind == "CMPX" || kind == "CMPSX") write_pair(in, op::kExecLo, mask);
}

void Translator::kill_inactive() {
    // Pixels whose lane is off at the final export (with the valid-mask bit) are discarded.
    const uint32_t alive = active();
    const uint32_t merge = m_.id(), kill = m_.id();
    m_.op_void(spv::OpSelectionMerge, {merge, spv::SelectionControlMaskNone});
    m_.op_void(spv::OpBranchConditional, {alive, merge, kill});
    m_.block(kill);
    m_.op_void(spv::OpKill, {});
    m_.block(merge);
}

void Translator::smrd(const Instruction& in) {
    const std::string name = in.name;
    if (name == "S_DCACHE_INV" || name == "S_DCACHE_INV_VOL") return;
    static const char* const loads[] = {"S_BUFFER_LOAD_DWORD", "S_BUFFER_LOAD_DWORDX2", "S_BUFFER_LOAD_DWORDX4",
                                        "S_BUFFER_LOAD_DWORDX8", "S_BUFFER_LOAD_DWORDX16"};
    unsigned count = 0;
    for (unsigned i = 0; i < 5; ++i) {
        if (name == loads[i]) count = 1u << i;
    }
    if (count == 0) {
        static const char* const table_loads[] = {"S_LOAD_DWORD", "S_LOAD_DWORDX2", "S_LOAD_DWORDX4", "S_LOAD_DWORDX8",
                                                  "S_LOAD_DWORDX16"};
        for (unsigned i = 0; i < 5; ++i) {
            if (name == table_loads[i]) count = 1u << i;
        }
        if (count == 0) not_translated(in);
        // A table in memory, through a pointer whose draw-time value is known: the draw reads
        // the words and passes them in the constants block.
        const auto lo = source_of(in.sbase), hi = source_of(in.sbase + 1u);
        if (!lo || !hi) not_translated(in, "pointer in s" + std::to_string(in.sbase) + " was computed by the shader");
        // An offset in an SGPR (bytes) must be known at draw time too: it is added to the
        // address when the words are read (Bloodborne's character preview indexes a table so).
        std::optional<DwordSource> offset_source;
        // A 32-bit literal offset (Sea Islands), in the next dword, counts dwords like the 8-bit
        // immediate (docs/gpu.md, "SMRD offsets").
        const bool literal_offset = !in.imm && in.offset == op::kLiteral;
        if (!in.imm && !literal_offset) {
            offset_source = source_of(in.offset);
            if (!offset_source) {
                // Computed by the shader (a loop index, the workgroup id): the memory from the
                // pointer on is bound as a buffer (a V# made of the pointer's sources: base,
                // stride 0, kTableWindowBytes records, 32-bit uint xyzw) and read at run time.
                const DwordSource c3{DwordSource::Kind::Constant, 4u | 5u << 3 | 6u << 6 | 7u << 9 | 4u << 12 | 4u << 15};
                const uint32_t window = buffer_var(in, in.sbase, {*lo, *hi, DwordSource{DwordSource::Kind::Constant, kTableWindowBytes}, c3});
                if (const auto bit = buffer_bindings_.find(window); bit != buffer_bindings_.end()) out_.bindings[bit->second].read = true;
                // (Byte offset, truncated to a dword like the address.)
                const uint32_t base = m_.op(spv::OpBitwiseAnd, u32_, {read(in, in.offset), u(~3u)});
                for (unsigned i = 0; i < count; ++i) {
                    write_sgpr(in, in.dst + i, load_dword(window, m_.op(spv::OpIAdd, u32_, {base, u(4 * i)})));
                }
                audit("a table read at a shader-computed offset (bound as a window of memory)");
                return;
            }
        }
        // Words an earlier load already read (same pointer, a range inside it) reuse its slots:
        // compilers reload descriptors (a tiled-light culling shader loads one V# seven times),
        // and the slots are few.
        const uint32_t byte_offset = in.imm ? in.offset * 4 : literal_offset ? in.literal * 4 : 0;
        std::string error;
        const auto slot = table_slots(*lo, *hi, byte_offset, count, offset_source, &error);
        if (!slot) not_translated(in, error);
        const uint32_t first = *slot;
        for (unsigned i = 0; i < count; ++i) {
            write_sgpr(in, in.dst + i, constant_word(16 + first + i), DwordSource{DwordSource::Kind::Loaded, first + i});
        }
        return;
    }
    const uint32_t buffer = buffer_var(in, in.sbase);
    if (const auto it = buffer_bindings_.find(buffer); it != buffer_bindings_.end()) out_.bindings[it->second].read = true;
    // Immediate and literal offsets count dwords, SGPR offsets bytes.
    const bool literal_offset = !in.imm && in.offset == op::kLiteral;
    const uint32_t base = in.imm ? u(in.offset * 4) : literal_offset ? u(in.literal * 4) : read(in, in.offset);
    // A known V# and a constant offset: the words can be had at draw time too (source_of).
    const auto v_lo = sources_[in.sbase], v_hi = sources_[in.sbase + 1u];
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t address = m_.op(spv::OpIAdd, u32_, {base, u(4 * i)});
        write_sgpr(in, in.dst + i, load_dword(buffer, address));
        if (v_lo && v_hi && (in.imm || literal_offset) && in.dst + i <= op::kSgprLast) {
            buffer_words_[in.dst + i] = BufferWord{*v_lo, *v_hi, (in.imm ? in.offset : in.literal) * 4 + 4 * i};
        }
    }
}

// Double-precision VALU operations (titles use them where float sums lose precision: the
// test title's exposure metering). False for the ones not translated yet.
bool Translator::vector_f64(const Instruction& in, const std::string& name) {
    f64_type();
    auto D = [&](int i) { return src_f64(in, i); };
    auto dop = [&](spv::Op o, uint32_t a, uint32_t b) { return m_.op(o, f64_, {a, b}); };
    if (name == "V_ADD_F64") return dst_f64(in, dop(spv::OpFAdd, D(0), D(1))), true;
    if (name == "V_MUL_F64") return dst_f64(in, dop(spv::OpFMul, D(0), D(1))), true;
    if (name == "V_FMA_F64") return dst_f64(in, ext(GLSLstd450Fma, f64_, {D(0), D(1), D(2)})), true;
    if (name == "V_MIN_F64") return dst_f64(in, ext(GLSLstd450NMin, f64_, {D(0), D(1)})), true;
    if (name == "V_MAX_F64") return dst_f64(in, ext(GLSLstd450NMax, f64_, {D(0), D(1)})), true;
    if (name == "V_RCP_F64") return dst_f64(in, dop(spv::OpFDiv, d(1.0), D(0))), true;
    if (name == "V_RSQ_F64") return dst_f64(in, ext(GLSLstd450InverseSqrt, f64_, {D(0)})), true;
    if (name == "V_SQRT_F64") return dst_f64(in, ext(GLSLstd450Sqrt, f64_, {D(0)})), true;
    if (name == "V_CVT_F64_I32") return dst_f64(in, m_.op(spv::OpConvertSToF, f64_, {to_i(src_u(in, 0))})), true;
    if (name == "V_CVT_F64_U32") return dst_f64(in, m_.op(spv::OpConvertUToF, f64_, {src_u(in, 0)})), true;
    if (name == "V_CVT_F64_F32") return dst_f64(in, m_.op(spv::OpFConvert, f64_, {src_f(in, 0)})), true;
    if (name == "V_CVT_F32_F64") return dst_f(in, m_.op(spv::OpFConvert, f32_, {D(0)})), true;
    if (name == "V_CVT_I32_F64" || name == "V_CVT_U32_F64") {
        // As the float conversions: NaN gives 0, out of range the nearest limit.
        const uint32_t x = ext(GLSLstd450Trunc, f64_, {D(0)});
        const bool sign = name == "V_CVT_I32_F64";
        const uint32_t c = ext(GLSLstd450NClamp, f64_, {x, d(sign ? -2147483648.0 : 0.0), d(sign ? 2147483647.0 : 4294967295.0)});
        const uint32_t v = sign ? to_u(m_.op(spv::OpConvertFToS, i32_, {c})) : m_.op(spv::OpConvertFToU, u32_, {c});
        return dst_u(in, select(m_.op(spv::OpIsNan, bool_, {x}), u(0), v, u32_)), true;
    }
    return false;
}

void Translator::vector_alu(const Instruction& in, const std::string& name) {
    auto F = [&](int i) { return src_f(in, i); };
    auto U = [&](int i) { return src_u(in, i); };
    auto fop = [&](spv::Op o, uint32_t a, uint32_t b) { return m_.op(o, f32_, {a, b}); };
    auto uop = [&](spv::Op o, uint32_t a, uint32_t b) { return m_.op(o, u32_, {a, b}); };
    auto shift_amount = [&](uint32_t v) { return uop(spv::OpBitwiseAnd, v, u(31)); };

    if (name == "V_NOP") return;
    if (in.format == Format::VOP3 && in.opcode < 256) return compare(in);
    if (name.find("F64") != std::string::npos && vector_f64(in, name)) return;
    auto mask_bit = [&](uint32_t code) {  // this lane's bit of a mask operand (VCC for VOP2)
        const auto pair = read_pair(in, code);
        return lane_bit(pair.first, pair.second);
    };
    if (name == "V_CNDMASK_B32") {
        if (!dynamic_) not_translated(in, "masks need lane masks");
        const uint32_t c = mask_bit(in.format == Format::VOP3 ? in.src[2] : op::kVccLo);
        if (in.format == Format::VOP3 && (in.abs | in.neg) != 0) {  // float modifiers select between floats
            return dst_f(in, select(c, src_f(in, 1), src_f(in, 0), f32_));
        }
        return dst_u(in, select(c, U(1), U(0), u32_));
    }
    if (name == "V_ADD_I32" || name == "V_SUB_I32" || name == "V_SUBREV_I32" || name == "V_ADDC_U32" ||
        name == "V_SUBB_U32" || name == "V_SUBBREV_U32") {
        // Carry / borrow out goes to VCC (VOP2) or the VOP3b scalar destination, as a mask.
        if (!dynamic_) not_translated(in, "carries need lane masks");
        const bool rev = name == "V_SUBREV_I32" || name == "V_SUBBREV_U32";
        const bool add = name == "V_ADD_I32" || name == "V_ADDC_U32";
        const bool with_carry = name == "V_ADDC_U32" || name == "V_SUBB_U32" || name == "V_SUBBREV_U32";
        uint32_t x = U(0), y = U(1);
        if (rev) std::swap(x, y);
        const uint32_t st = m_.type_struct({u32_, u32_});
        const spv::Op o = add ? spv::OpIAddCarry : spv::OpISubBorrow;
        const uint32_t t = m_.op(o, st, {x, y});
        uint32_t r = m_.op(spv::OpCompositeExtract, u32_, {t, 0});
        uint32_t carry = m_.op(spv::OpCompositeExtract, u32_, {t, 1});
        if (with_carry) {
            const uint32_t cin = select(mask_bit(in.format == Format::VOP3 ? in.src[2] : op::kVccLo), u(1), u(0), u32_);
            const uint32_t t2 = m_.op(o, st, {r, cin});
            r = m_.op(spv::OpCompositeExtract, u32_, {t2, 0});
            carry = m_.op(spv::OpBitwiseOr, u32_, {carry, m_.op(spv::OpCompositeExtract, u32_, {t2, 1})});
        }
        const auto mask = ballot(m_.op(spv::OpLogicalAnd, bool_, {m_.op(spv::OpINotEqual, bool_, {carry, u(0)}), active()}));
        write_pair(in, in.format == Format::VOP3 ? in.sdst : op::kVccLo, mask);
        return dst_u(in, r);
    }
    if (name == "V_READFIRSTLANE_B32") {  // to an SGPR: the value of the first active lane
        if (!dynamic_) not_translated(in, "lane reads need lane masks");
        const uint32_t lo = load_reg(op::kExecLo, "exec_lo"), hi = load_reg(op::kExecHi, "exec_hi");
        const uint32_t first = select(m_.op(spv::OpINotEqual, bool_, {lo, u(0)}), ext(GLSLstd450FindILsb, u32_, {lo}),
                                      select(m_.op(spv::OpINotEqual, bool_, {hi, u(0)}),
                                             m_.op(spv::OpIAdd, u32_, {ext(GLSLstd450FindILsb, u32_, {hi}), u(32)}), u(0), u32_),
                                      u32_);
        const uint32_t v = shuffle(U(0), first);
        write_sgpr(in, in.dst, v);
        return;
    }
    // VGPRs indexed by M0 at run time (an array in registers): each VGPR is a variable of its
    // own, so the access selects among the 64 from the base on (M0 past that is not modelled).
    if (name == "V_MOVRELS_B32" || name == "V_MOVRELD_B32" || name == "V_MOVRELSD_B32") {
        constexpr uint32_t kSpan = 64;
        const uint32_t m0 = read(in, op::kM0);
        const bool rel_src = name != "V_MOVRELD_B32", rel_dst = name != "V_MOVRELS_B32";
        if (rel_src && in.src[0] < op::kVgprFirst) not_translated(in, "relative source that is not a VGPR");
        uint32_t value = U(0);
        if (rel_src) {
            const uint32_t base = in.src[0] - op::kVgprFirst;
            for (uint32_t k = 0; k < kSpan && base + k < 256; ++k) {
                const uint32_t here = m_.op(spv::OpIEqual, bool_, {m0, u(k)});
                value = select(here, m_.op(spv::OpLoad, u32_, {vgpr_var(base + k)}), value, u32_);
            }
        }
        if (!rel_dst) return dst_u(in, value);
        for (uint32_t k = 0; k < kSpan && in.dst + k < 256; ++k) {
            const uint32_t at = m_.op(spv::OpIEqual, bool_, {m0, u(k)});
            const uint32_t here = dynamic_ ? m_.op(spv::OpLogicalAnd, bool_, {at, active()}) : at;
            forget_lanes(in.dst + k);
            m_.op_void(spv::OpStore, {vgpr_var(in.dst + k), select(here, value, m_.op(spv::OpLoad, u32_, {vgpr_var(in.dst + k)}), u32_)});
        }
        return;
    }
    if (name == "V_LDEXP_F32") return dst_f(in, ext(GLSLstd450Ldexp, f32_, {F(0), to_i(U(1))}));  // S0 * 2^S1 (S1 an integer)
    if (name == "V_BCNT_U32_B32") return dst_u(in, uop(spv::OpIAdd, m_.op(spv::OpBitCount, u32_, {U(0)}), U(1)));  // bits set in S0, plus S1
    if (name == "V_MBCNT_LO_U32_B32" || name == "V_MBCNT_HI_U32_B32") {
        // Bits of S0 below this lane's position (low or high half of the wave) + S1.
        if (!dynamic_) not_translated(in, "lane counts need lane masks");
        const uint32_t l = lane();
        const uint32_t ge32 = m_.op(spv::OpUGreaterThanEqual, bool_, {l, u(32)});
        const uint32_t below = m_.op(spv::OpISub, u32_, {m_.op(spv::OpShiftLeftLogical, u32_, {u(1), m_.op(spv::OpBitwiseAnd, u32_, {l, u(31)})}), u(1)});
        const uint32_t mask = name == "V_MBCNT_LO_U32_B32" ? select(ge32, u(0xFFFFFFFFu), below, u32_) : select(ge32, below, u(0), u32_);
        return dst_u(in, m_.op(spv::OpIAdd, u32_, {m_.op(spv::OpBitCount, u32_, {m_.op(spv::OpBitwiseAnd, u32_, {U(0), mask})}), U(1)}));
    }
    if (name == "V_MOV_B32") {
        // VOP3 moves with ABS / NEG are float moves (compilers negate with them).
        if (in.format == Format::VOP3 && ((in.abs | in.neg) & 1u) != 0) return dst_f(in, F(0));
        return dst_u(in, U(0));
    }
    // Float arithmetic.
    if (name == "V_ADD_F32") return dst_f(in, fop(spv::OpFAdd, F(0), F(1)));
    if (name == "V_SUB_F32") return dst_f(in, fop(spv::OpFSub, F(0), F(1)));
    if (name == "V_SUBREV_F32") return dst_f(in, fop(spv::OpFSub, F(1), F(0)));
    if (name == "V_MUL_F32") return dst_f(in, fop(spv::OpFMul, F(0), F(1)));
    if (name == "V_MUL_LEGACY_F32") {  // DX9 rule: 0 * anything = 0
        const uint32_t a = F(0), b = F(1);
        const uint32_t zero = m_.op(spv::OpLogicalOr, bool_, {m_.op(spv::OpFOrdEqual, bool_, {a, f(0.0f)}),
                                                             m_.op(spv::OpFOrdEqual, bool_, {b, f(0.0f)})});
        return dst_f(in, select(zero, f(0.0f), fop(spv::OpFMul, a, b), f32_));
    }
    if (name == "V_MAC_F32") {
        const uint32_t acc = to_f(m_.op(spv::OpLoad, u32_, {vgpr_var(in.dst)}));
        return dst_f(in, fop(spv::OpFAdd, fop(spv::OpFMul, F(0), F(1)), acc));
    }
    if (name == "V_MAC_LEGACY_F32") {  // D = S0 * S1 + D, the product by the DX9 rule (0 * anything = 0)
        const uint32_t acc = to_f(m_.op(spv::OpLoad, u32_, {vgpr_var(in.dst)}));
        const uint32_t a = F(0), b = F(1);
        const uint32_t zero = m_.op(spv::OpLogicalOr, bool_, {m_.op(spv::OpFOrdEqual, bool_, {a, f(0.0f)}),
                                                             m_.op(spv::OpFOrdEqual, bool_, {b, f(0.0f)})});
        return dst_f(in, fop(spv::OpFAdd, select(zero, f(0.0f), fop(spv::OpFMul, a, b), f32_), acc));
    }
    if (name == "V_MAD_F32") return dst_f(in, fop(spv::OpFAdd, fop(spv::OpFMul, F(0), F(1)), F(2)));
    if (name == "V_MAD_LEGACY_F32") {  // S0 * S1 + S2, the product by the DX9 rule (0 * anything = 0)
        const uint32_t a = F(0), b = F(1);
        const uint32_t zero = m_.op(spv::OpLogicalOr, bool_, {m_.op(spv::OpFOrdEqual, bool_, {a, f(0.0f)}),
                                                             m_.op(spv::OpFOrdEqual, bool_, {b, f(0.0f)})});
        return dst_f(in, fop(spv::OpFAdd, select(zero, f(0.0f), fop(spv::OpFMul, a, b), f32_), F(2)));
    }
    if (name == "V_FMA_F32") return dst_f(in, ext(GLSLstd450Fma, f32_, {F(0), F(1), F(2)}));
    if (name == "V_MADMK_F32") return dst_f(in, fop(spv::OpFAdd, fop(spv::OpFMul, F(0), to_f(u(in.literal))), F(1)));
    if (name == "V_MADAK_F32") return dst_f(in, fop(spv::OpFAdd, fop(spv::OpFMul, F(0), F(1)), to_f(u(in.literal))));
    // GPU min / max ignore a NaN operand (IEEE minNum / maxNum): titles clean NaNs with
    // max(x, 0); GLSL's FMin / FMax leave that undefined, so N(Min|Max|Clamp) are used.
    if (name == "V_MIN_F32") return dst_f(in, ext(GLSLstd450NMin, f32_, {F(0), F(1)}));
    if (name == "V_MAX_F32") return dst_f(in, ext(GLSLstd450NMax, f32_, {F(0), F(1)}));
    if (name == "V_MIN3_F32") return dst_f(in, ext(GLSLstd450NMin, f32_, {ext(GLSLstd450NMin, f32_, {F(0), F(1)}), F(2)}));
    if (name == "V_MAX3_F32") return dst_f(in, ext(GLSLstd450NMax, f32_, {ext(GLSLstd450NMax, f32_, {F(0), F(1)}), F(2)}));
    {
        // Integer MIN3 / MAX3 / MED3.
        const bool sgn = name == "V_MIN3_I32" || name == "V_MAX3_I32" || name == "V_MED3_I32";
        const GLSLstd450 mn = sgn ? GLSLstd450SMin : GLSLstd450UMin, mx = sgn ? GLSLstd450SMax : GLSLstd450UMax;
        auto op2 = [&](GLSLstd450 e, uint32_t a, uint32_t b) {
            return sgn ? to_u(ext(e, i32_, {to_i(a), to_i(b)})) : ext(e, u32_, {a, b});
        };
        if (name == "V_MIN3_I32" || name == "V_MIN3_U32") return dst_u(in, op2(mn, op2(mn, U(0), U(1)), U(2)));
        if (name == "V_MAX3_I32" || name == "V_MAX3_U32") return dst_u(in, op2(mx, op2(mx, U(0), U(1)), U(2)));
        if (name == "V_MED3_I32" || name == "V_MED3_U32") {
            const uint32_t a = U(0), b = U(1), c = U(2);
            return dst_u(in, op2(mx, op2(mn, a, b), op2(mn, op2(mx, a, b), c)));
        }
    }
    if (name == "V_MUL_I32_I24" || name == "V_MUL_HI_I32_I24") {  // signed 24-bit factors, low or high 32 bits
        const uint32_t a = m_.op(spv::OpBitFieldSExtract, i32_, {to_i(U(0)), u(0), u(24)});
        const uint32_t b = m_.op(spv::OpBitFieldSExtract, i32_, {to_i(U(1)), u(0), u(24)});
        const uint32_t st = m_.type_struct({i32_, i32_});
        const uint32_t r = m_.op(spv::OpSMulExtended, st, {a, b});
        return dst_u(in, to_u(m_.op(spv::OpCompositeExtract, i32_, {r, name == "V_MUL_I32_I24" ? 0u : 1u})));
    }
    if (name == "V_MAD_U64_U32" || name == "V_MAD_I64_I32") {
        // {D+1, D} = S0 * S1 (32 x 32 -> 64) + {S2+1, S2}; the carry out goes to SDST.
        const bool sgn = name == "V_MAD_I64_I32";
        const uint32_t st = sgn ? m_.type_struct({i32_, i32_}) : m_.type_struct({u32_, u32_});
        const uint32_t prod = sgn ? m_.op(spv::OpSMulExtended, st, {to_i(U(0)), to_i(U(1))}) : m_.op(spv::OpUMulExtended, st, {U(0), U(1)});
        const uint32_t et = sgn ? i32_ : u32_;
        uint32_t lo = m_.op(spv::OpCompositeExtract, et, {prod, 0}), hi = m_.op(spv::OpCompositeExtract, et, {prod, 1});
        if (sgn) {
            lo = to_u(lo);
            hi = to_u(hi);
        }
        uint32_t c_lo, c_hi;
        if (in.src[2] >= op::kVgprFirst) {
            c_lo = m_.op(spv::OpLoad, u32_, {vgpr_var(in.src[2] - op::kVgprFirst)});
            c_hi = m_.op(spv::OpLoad, u32_, {vgpr_var(in.src[2] - op::kVgprFirst + 1)});
        } else {
            const auto p = read_pair(in, in.src[2]);
            c_lo = p.first;
            c_hi = p.second;
        }
        const uint32_t cst = m_.type_struct({u32_, u32_});
        const uint32_t s1 = m_.op(spv::OpIAddCarry, cst, {lo, c_lo});
        const uint32_t r_lo = m_.op(spv::OpCompositeExtract, u32_, {s1, 0});
        const uint32_t r_hi = m_.op(spv::OpIAdd, u32_, {m_.op(spv::OpIAdd, u32_, {hi, c_hi}), m_.op(spv::OpCompositeExtract, u32_, {s1, 1})});
        if (in.sdst == op::kVccLo || (in.sdst < op::kSgprLast && in.sdst % 2 == 0)) {
            write_pair(in, in.sdst, {u(0), u(0)});  // carry out of 64 bits: not modelled (0)
            audit("the carry out of a 64-bit add is taken as 0");
        }
        write_vgpr(in.dst, r_lo);
        write_vgpr(in.dst + 1u, r_hi);
        return;
    }
    if (name == "V_MED3_F32") {
        const uint32_t a = F(0), b = F(1), c = F(2);
        const uint32_t lo = ext(GLSLstd450NMin, f32_, {a, b}), hi = ext(GLSLstd450NMax, f32_, {a, b});
        return dst_f(in, ext(GLSLstd450NMax, f32_, {lo, ext(GLSLstd450NMin, f32_, {hi, c})}));
    }
    if (name == "V_RCP_F32" || name == "V_RCP_IFLAG_F32") return dst_f(in, fop(spv::OpFDiv, f(1.0f), F(0)));
    if (name == "V_CUBEID_F32" || name == "V_CUBESC_F32" || name == "V_CUBETC_F32" || name == "V_CUBEMA_F32") {
        // Cube face of the direction (x, y, z): the major axis is z when |z| >= |x| and |y|,
        // else y when |y| >= |x|, else x. ID: face 0..5 (+X -X +Y -Y +Z -Z); MA: 2 * major;
        // SC / TC: the face's s and t before division (ISA, V_CUBE*).
        const uint32_t x = F(0), y = F(1), z = F(2);
        const uint32_t ax = ext(GLSLstd450FAbs, f32_, {x}), ay = ext(GLSLstd450FAbs, f32_, {y}), az = ext(GLSLstd450FAbs, f32_, {z});
        const uint32_t zmaj = m_.op(spv::OpLogicalAnd, bool_, {m_.op(spv::OpFOrdGreaterThanEqual, bool_, {az, ax}),
                                                              m_.op(spv::OpFOrdGreaterThanEqual, bool_, {az, ay})});
        const uint32_t ymaj = m_.op(spv::OpFOrdGreaterThanEqual, bool_, {ay, ax});
        auto neg = [&](uint32_t v) { return m_.op(spv::OpFOrdLessThan, bool_, {v, f(0.0f)}); };
        auto minus = [&](uint32_t v) { return m_.op(spv::OpFNegate, f32_, {v}); };
        uint32_t r;
        if (name == "V_CUBEID_F32") {
            r = select(zmaj, select(neg(z), f(5.0f), f(4.0f), f32_),
                       select(ymaj, select(neg(y), f(3.0f), f(2.0f), f32_), select(neg(x), f(1.0f), f(0.0f), f32_), f32_), f32_);
        } else if (name == "V_CUBEMA_F32") {
            r = fop(spv::OpFMul, f(2.0f), select(zmaj, z, select(ymaj, y, x, f32_), f32_));
        } else if (name == "V_CUBESC_F32") {
            r = select(zmaj, select(neg(z), minus(x), x, f32_), select(ymaj, x, select(neg(x), z, minus(z), f32_), f32_), f32_);
        } else {
            r = select(zmaj, minus(y), select(ymaj, select(neg(y), minus(z), z, f32_), minus(y), f32_), f32_);
        }
        return dst_f(in, r);
    }
    if (name == "V_RSQ_F32") return dst_f(in, ext(GLSLstd450InverseSqrt, f32_, {F(0)}));
    // _CLAMP: an infinite result becomes +-max_float; _LEGACY: +-0 (Sea Islands ISA).
    if (name == "V_RCP_CLAMP_F32" || name == "V_RSQ_CLAMP_F32" || name == "V_RCP_LEGACY_F32" || name == "V_RSQ_LEGACY_F32") {
        const bool rsq = name.rfind("V_RSQ", 0) == 0, legacy = name.find("LEGACY") != std::string::npos;
        const uint32_t r = rsq ? ext(GLSLstd450InverseSqrt, f32_, {F(0)}) : fop(spv::OpFDiv, f(1.0f), F(0));
        const uint32_t edge = legacy ? fop(spv::OpFMul, ext(GLSLstd450FSign, f32_, {r}), f(0.0f))
                                     : fop(spv::OpFMul, ext(GLSLstd450FSign, f32_, {r}), f(3.402823466e38f));
        return dst_f(in, select(m_.op(spv::OpIsInf, bool_, {r}), edge, r, f32_));
    }
    if (name == "V_SQRT_F32") return dst_f(in, ext(GLSLstd450Sqrt, f32_, {F(0)}));
    if (name == "V_EXP_F32") return dst_f(in, ext(GLSLstd450Exp2, f32_, {F(0)}));
    if (name == "V_LOG_F32") return dst_f(in, ext(GLSLstd450Log2, f32_, {F(0)}));
    if (name == "V_FRACT_F32") return dst_f(in, ext(GLSLstd450Fract, f32_, {F(0)}));
    // V_SIN / V_COS take turns, not radians (docs/gpu.md: titles scale by 1/(2*pi) first).
    if (name == "V_SIN_F32") return dst_f(in, ext(GLSLstd450Sin, f32_, {fop(spv::OpFMul, F(0), f(6.28318531f))}));
    if (name == "V_COS_F32") return dst_f(in, ext(GLSLstd450Cos, f32_, {fop(spv::OpFMul, F(0), f(6.28318531f))}));
    if (name == "V_FLOOR_F32") return dst_f(in, ext(GLSLstd450Floor, f32_, {F(0)}));
    if (name == "V_CEIL_F32") return dst_f(in, ext(GLSLstd450Ceil, f32_, {F(0)}));
    if (name == "V_TRUNC_F32") return dst_f(in, ext(GLSLstd450Trunc, f32_, {F(0)}));
    if (name == "V_RNDNE_F32") return dst_f(in, ext(GLSLstd450RoundEven, f32_, {F(0)}));
    // Conversions.
    if (name == "V_CVT_F32_I32") return dst_f(in, m_.op(spv::OpConvertSToF, f32_, {to_i(U(0))}));
    if (name == "V_CVT_F32_U32") return dst_f(in, m_.op(spv::OpConvertUToF, f32_, {U(0)}));
    // Float to integer as on the GPU: NaN gives 0, values out of range the nearest limit (in
    // SPIR-V both are undefined).
    auto to_int = [&](uint32_t x) {
        const uint32_t c = ext(GLSLstd450NClamp, f32_, {x, f(-2147483648.0f), f(2147483520.0f)});
        return select(m_.op(spv::OpIsNan, bool_, {x}), u(0), to_u(m_.op(spv::OpConvertFToS, i32_, {c})), u32_);
    };
    if (name == "V_CVT_I32_F32") return dst_u(in, to_int(ext(GLSLstd450Trunc, f32_, {F(0)})));
    if (name == "V_CVT_U32_F32") {
        const uint32_t x = F(0);
        const uint32_t c = ext(GLSLstd450NClamp, f32_, {x, f(0.0f), f(4294967040.0f)});
        return dst_u(in, select(m_.op(spv::OpIsNan, bool_, {x}), u(0), m_.op(spv::OpConvertFToU, u32_, {c}), u32_));
    }
    if (name == "V_CVT_FLR_I32_F32") return dst_u(in, to_int(ext(GLSLstd450Floor, f32_, {F(0)})));
    if (name == "V_CVT_RPI_I32_F32") return dst_u(in, to_int(ext(GLSLstd450Floor, f32_, {fop(spv::OpFAdd, F(0), f(0.5f))})));
    for (unsigned b = 0; b < 4; ++b) {
        if (name == "V_CVT_F32_UBYTE" + std::to_string(b)) {
            const uint32_t byte = m_.op(spv::OpBitFieldUExtract, u32_, {U(0), u(8 * b), u(8)});
            return dst_f(in, m_.op(spv::OpConvertUToF, f32_, {byte}));
        }
    }
    if (name == "V_CVT_OFF_F32_I4") {  // S0[3:0] as a signed 4-bit number / 16: -0.5 .. 0.4375
        const uint32_t n = m_.op(spv::OpBitFieldSExtract, i32_, {to_i(U(0)), u(0), u(4)});
        return dst_f(in, m_.op(spv::OpFMul, f32_, {m_.op(spv::OpConvertSToF, f32_, {n}), f(1.0f / 16.0f)}));
    }
    if (name == "V_CVT_F16_F32") {  // S0 as a half in D[15:0], D[31:16] zero
        const uint32_t pair = m_.op(spv::OpCompositeConstruct, v2f_, {F(0), f(0.0f)});
        return dst_u(in, uop(spv::OpBitwiseAnd, ext(GLSLstd450PackHalf2x16, u32_, {pair}), u(0xFFFF)));
    }
    if (name == "V_CVT_F32_F16") {  // the half in S0[15:0]
        return dst_f(in, m_.op(spv::OpCompositeExtract, f32_, {ext(GLSLstd450UnpackHalf2x16, v2f_, {U(0)}), 0}));
    }
    if (name == "V_LSHL_B64") {  // D.u64 = S0.u64 << S1[5:0], in 32-bit halves
        uint32_t lo, hi;
        if (in.src[0] >= op::kVgprFirst) {
            lo = m_.op(spv::OpLoad, u32_, {vgpr_var(in.src[0] - op::kVgprFirst)});
            hi = m_.op(spv::OpLoad, u32_, {vgpr_var(in.src[0] - op::kVgprFirst + 1)});
        } else {
            const auto p = read_pair(in, in.src[0]);
            lo = p.first;
            hi = p.second;
        }
        const uint32_t s = uop(spv::OpBitwiseAnd, U(1), u(63));
        const uint32_t small = m_.op(spv::OpULessThan, bool_, {s, u(32)});
        const uint32_t s32 = uop(spv::OpBitwiseAnd, s, u(31));
        // s < 32: hi << s | lo >> (32 - s) (nothing from lo when s is 0); else lo << (s - 32).
        const uint32_t carried = select(m_.op(spv::OpIEqual, bool_, {s32, u(0)}), u(0),
                                        uop(spv::OpShiftRightLogical, lo, uop(spv::OpISub, u(32), s32)), u32_);
        const uint32_t hi_small = uop(spv::OpBitwiseOr, uop(spv::OpShiftLeftLogical, hi, s32), carried);
        const uint32_t r_hi = select(small, hi_small, uop(spv::OpShiftLeftLogical, lo, s32), u32_);
        const uint32_t r_lo = select(small, uop(spv::OpShiftLeftLogical, lo, s32), u(0), u32_);
        write_vgpr(in.dst, r_lo);
        write_vgpr(in.dst + 1u, r_hi);
        return;
    }
    if (name == "V_CVT_PKRTZ_F16_F32") {
        // Packs S0 into the low and S1 into the high half, rounding toward zero: a finite value
        // past the half range becomes +-65504, never infinity (packHalf2x16 rounds to nearest,
        // which overflows to infinity; in range the difference is one half ulp at most).
        // Infinities and NaN stay what they are.
        auto rtz = [&](uint32_t x) {
            const uint32_t special = m_.op(spv::OpLogicalOr, bool_, {m_.op(spv::OpIsNan, bool_, {x}), m_.op(spv::OpIsInf, bool_, {x})});
            return select(special, x, ext(GLSLstd450NClamp, f32_, {x, f(-65504.0f), f(65504.0f)}), f32_);
        };
        const uint32_t pair = m_.op(spv::OpCompositeConstruct, v2f_, {rtz(F(0)), rtz(F(1))});
        return dst_u(in, ext(GLSLstd450PackHalf2x16, u32_, {pair}));
    }
    if (name == "V_CVT_PKNORM_U16_F32" || name == "V_CVT_PKNORM_I16_F32") {  // S0 low, S1 high
        const uint32_t pair = m_.op(spv::OpCompositeConstruct, v2f_, {F(0), F(1)});
        return dst_u(in, ext(name == "V_CVT_PKNORM_U16_F32" ? GLSLstd450PackUnorm2x16 : GLSLstd450PackSnorm2x16, u32_, {pair}));
    }
    if (name == "V_CVT_PK_U16_U32") {  // {S1[15:0], S0[15:0]}
        return dst_u(in, m_.op(spv::OpBitwiseOr, u32_, {m_.op(spv::OpBitwiseAnd, u32_, {U(0), u(0xFFFF)}),
                                                        m_.op(spv::OpShiftLeftLogical, u32_, {U(1), u(16)})}));
    }
    if (name == "V_CVT_PK_U8_F32") {  // byte S1[1:0] of S2 = u8(S0), rounded and clamped
        const uint32_t byte = m_.op(spv::OpConvertFToU, u32_, {ext(GLSLstd450NClamp, f32_, {ext(GLSLstd450RoundEven, f32_, {F(0)}), f(0.0f), f(255.0f)})});
        const uint32_t shift = m_.op(spv::OpShiftLeftLogical, u32_, {m_.op(spv::OpBitwiseAnd, u32_, {U(1), u(3)}), u(3)});
        const uint32_t cleared = m_.op(spv::OpBitwiseAnd, u32_, {U(2), m_.op(spv::OpNot, u32_, {m_.op(spv::OpShiftLeftLogical, u32_, {u(0xFF), shift})})});
        return dst_u(in, m_.op(spv::OpBitwiseOr, u32_, {cleared, m_.op(spv::OpShiftLeftLogical, u32_, {byte, shift})}));
    }
    // Integer and bit operations.
    if (name == "V_AND_B32") return dst_u(in, uop(spv::OpBitwiseAnd, U(0), U(1)));
    if (name == "V_OR_B32") return dst_u(in, uop(spv::OpBitwiseOr, U(0), U(1)));
    if (name == "V_XOR_B32") return dst_u(in, uop(spv::OpBitwiseXor, U(0), U(1)));
    if (name == "V_NOT_B32") return dst_u(in, m_.op(spv::OpNot, u32_, {U(0)}));
    if (name == "V_BFREV_B32") return dst_u(in, m_.op(spv::OpBitReverse, u32_, {U(0)}));
    if (name == "V_LSHL_B32") return dst_u(in, uop(spv::OpShiftLeftLogical, U(0), shift_amount(U(1))));
    if (name == "V_LSHR_B32") return dst_u(in, uop(spv::OpShiftRightLogical, U(0), shift_amount(U(1))));
    if (name == "V_ASHR_I32") return dst_u(in, uop(spv::OpShiftRightArithmetic, U(0), shift_amount(U(1))));
    if (name == "V_LSHLREV_B32") return dst_u(in, uop(spv::OpShiftLeftLogical, U(1), shift_amount(U(0))));
    if (name == "V_LSHRREV_B32") return dst_u(in, uop(spv::OpShiftRightLogical, U(1), shift_amount(U(0))));
    if (name == "V_ASHRREV_I32") return dst_u(in, uop(spv::OpShiftRightArithmetic, U(1), shift_amount(U(0))));
    if (name == "V_MIN_I32") return dst_u(in, ext(GLSLstd450SMin, u32_, {U(0), U(1)}));
    if (name == "V_MAX_I32") return dst_u(in, ext(GLSLstd450SMax, u32_, {U(0), U(1)}));
    if (name == "V_MIN_U32") return dst_u(in, ext(GLSLstd450UMin, u32_, {U(0), U(1)}));
    if (name == "V_MAX_U32") return dst_u(in, ext(GLSLstd450UMax, u32_, {U(0), U(1)}));
    if (name == "V_MUL_LO_U32" || name == "V_MUL_LO_I32") return dst_u(in, uop(spv::OpIMul, U(0), U(1)));
    if (name == "V_MUL_HI_U32") {  // high 32 bits of the 64-bit product
        const uint32_t r = m_.op(spv::OpUMulExtended, m_.type_struct({u32_, u32_}), {U(0), U(1)});
        return dst_u(in, m_.op(spv::OpCompositeExtract, u32_, {r, 1}));
    }
    if (name == "V_MUL_HI_I32") {
        const uint32_t r = m_.op(spv::OpSMulExtended, m_.type_struct({i32_, i32_}), {to_i(U(0)), to_i(U(1))});
        return dst_u(in, to_u(m_.op(spv::OpCompositeExtract, i32_, {r, 1})));
    }
    if (name == "V_MUL_U32_U24") {
        const uint32_t mask = u(0xFFFFFF);
        return dst_u(in, uop(spv::OpIMul, uop(spv::OpBitwiseAnd, U(0), mask), uop(spv::OpBitwiseAnd, U(1), mask)));
    }
    if (name == "V_MAD_I32_I24") {  // signed 24-bit factors
        const uint32_t a = m_.op(spv::OpBitFieldSExtract, i32_, {to_i(U(0)), u(0), u(24)});
        const uint32_t b = m_.op(spv::OpBitFieldSExtract, i32_, {to_i(U(1)), u(0), u(24)});
        return dst_u(in, m_.op(spv::OpIAdd, u32_, {to_u(m_.op(spv::OpIMul, i32_, {a, b})), U(2)}));
    }
    // V_READLANE / V_WRITELANE: the lane select is an SGPR or constant (in the VOP2 form, the
    // VSRC1 field holds it, which the decoder reads as a VGPR number).
    auto lane_select = [&] {
        const uint32_t code = in.format == Format::VOP2 ? in.src[1] - op::kVgprFirst : in.src[1];
        return m_.op(spv::OpBitwiseAnd, u32_, {read(in, code), u(63)});
    };
    // A constant lane select (an inline constant 0..63): the lane a spill uses.
    auto constant_lane = [&]() -> std::optional<uint32_t> {
        // (VOP2: the select is in the VGPR field, as for lane_select.)
        const uint32_t code = in.format == Format::VOP2 ? in.src[1] - op::kVgprFirst : in.src[1];
        if (code >= 128 && code <= 128 + 63) return code - 128;
        if (code == op::kLiteral && in.literal < 64) return in.literal;
        return std::nullopt;
    };
    if (name == "V_READLANE_B32") {  // to an SGPR: S0 in the selected lane
        if (!dynamic_) not_translated(in, "lane reads need lane masks");
        const uint32_t v = shuffle(U(0), lane_select());
        std::optional<DwordSource> source;
        if (const auto l = constant_lane(); l && in.src[0] >= op::kVgprFirst) {
            if (const auto it = lane_sources_.find(((in.src[0] - op::kVgprFirst) << 6) | *l); it != lane_sources_.end()) source = it->second;
        }
        write_sgpr(in, in.dst, v, source);
        return;
    }
    if (name == "V_WRITELANE_B32") {  // VDST in lane S1 = S0 (a scalar)
        if (!dynamic_) not_translated(in, "lane writes need lane masks");
        if (const auto l = constant_lane()) {
            const uint32_t key = (in.dst << 6) | *l;
            if (const auto source = source_of(in.src[0])) {
                lane_sources_[key] = *source;
            } else {
                lane_sources_.erase(key);
            }
        } else {
            forget_lanes(in.dst);
        }
        const uint32_t here = m_.op(spv::OpIEqual, bool_, {lane(), lane_select()});
        m_.op_void(spv::OpStore, {vgpr_var(in.dst), select(here, U(0), m_.op(spv::OpLoad, u32_, {vgpr_var(in.dst)}), u32_)});
        return;
    }
    if (name == "V_MAD_U32_U24") {
        const uint32_t mask = u(0xFFFFFF);
        const uint32_t p = uop(spv::OpIMul, uop(spv::OpBitwiseAnd, U(0), mask), uop(spv::OpBitwiseAnd, U(1), mask));
        return dst_u(in, uop(spv::OpIAdd, p, U(2)));
    }
    if (name == "V_SAD_U32") {  // |S0 - S1| + S2, unsigned
        const uint32_t a = U(0), b = U(1);
        const uint32_t diff = select(m_.op(spv::OpUGreaterThan, bool_, {a, b}), uop(spv::OpISub, a, b), uop(spv::OpISub, b, a), u32_);
        return dst_u(in, uop(spv::OpIAdd, diff, U(2)));
    }
    if (name == "V_BFE_U32") {
        return dst_u(in, m_.op(spv::OpBitFieldUExtract, u32_, {U(0), shift_amount(U(1)), shift_amount(U(2))}));
    }
    if (name == "V_BFI_B32") {  // (S0 & S1) | (~S0 & S2)
        const uint32_t mask = U(0);
        return dst_u(in, uop(spv::OpBitwiseOr, uop(spv::OpBitwiseAnd, mask, U(1)),
                             uop(spv::OpBitwiseAnd, m_.op(spv::OpNot, u32_, {mask}), U(2))));
    }
    if (name == "V_BFM_B32") {  // ((1 << S0[4:0]) - 1) << S1[4:0]
        const uint32_t ones = uop(spv::OpISub, uop(spv::OpShiftLeftLogical, u(1), shift_amount(U(0))), u(1));
        return dst_u(in, uop(spv::OpShiftLeftLogical, ones, shift_amount(U(1))));
    }
    not_translated(in);
}

void Translator::interp(const Instruction& in) {
    if (opt_.kind != ShaderKind::Pixel) not_translated(in, "interpolation outside a pixel shader");
    // P1 and P2 together interpolate attr.chan at the pixel; the Vulkan input variable is
    // already interpolated, so both write the final value (P2 overwrites P1's partial result).
    // MOV reads a vertex's value for flat attributes: the input then must be flat.
    // An attribute no vertex output feeds is a constant (TranslateOptions::ps_input_default).
    if (const int8_t fixed = in.attr < 32 ? opt_.ps_input_default[in.attr] : int8_t{-1}; fixed >= 0) {
        const bool one = in.attr_chan == 3 ? (fixed & 1) != 0 : (fixed & 2) != 0;
        write_vgpr(in.dst, u(float_bits(one ? 1.0f : 0.0f)));
        return;
    }
    const uint32_t var = input_var(in.attr);
    if (std::string(in.name) == "V_INTERP_MOV_F32" && flat_inputs_.insert(in.attr).second) m_.decorate(var, spv::DecorationFlat);
    const uint32_t vec = m_.op(spv::OpLoad, v4f_, {var});
    write_vgpr(in.dst, to_u(m_.op(spv::OpCompositeExtract, f32_, {vec, in.attr_chan})));
}

uint32_t Translator::swizzle(const uint32_t raw[4], uint32_t dst_sel, unsigned channel, bool float_like) {
    // DST_SEL: 0 = 0, 1 = 1, 4..7 = R, G, B, A.
    switch ((dst_sel >> (3 * channel)) & 7u) {
        case 0: return u(0);
        case 1: return float_like ? u(float_bits(1.0f)) : u(1);
        case 4: return raw[0];
        case 5: return raw[1];
        case 6: return raw[2];
        case 7: return raw[3];
        default:  // 2 and 3 are not defined (Sea Islands ISA, V#): read as 0 (God of War has one)
            audit("a descriptor channel select of 2 or 3 (undefined) reads 0");
            return u(0);
    }
}

uint32_t Translator::typed_component(const Instruction& in, uint32_t buffer, uint32_t address, unsigned index,
                                     uint32_t dfmt, uint32_t nfmt) {
    // DFMT: 1 8, 2 16, 3 8_8, 4 32, 5 16_16, 10 8_8_8_8, 11 32_32, 12 16_16_16_16, 13 32_32_32,
    // 14 32_32_32_32. NFMT: 0 unorm, 1 snorm, 2 uscaled, 3 sscaled, 4 uint, 5 sint, 6 snorm_ogl,
    // 7 float.
    unsigned components = 0, bits = 0;
    if (dfmt == 8 || dfmt == 9) {
        // One dword, fields named from the most significant bit down with X lowest (docs/gpu.md):
        // 2_10_10_10 (9) is X [9:0], Y [19:10], Z [29:20], W [31:30]; 10_10_10_2 (8) is
        // X [1:0], Y [11:2], Z [21:12], W [31:22].
        static const unsigned offsets[2][4] = {{0, 2, 12, 22}, {0, 10, 20, 30}};
        static const unsigned widths[2][4] = {{2, 10, 10, 10}, {10, 10, 10, 2}};
        const uint32_t word = load_dword(buffer, address);
        return convert_component(in, word, u(offsets[dfmt - 8][index]), widths[dfmt - 8][index], nfmt);
    }
    if (dfmt == 6 || dfmt == 7) {
        // 10_11_11 / 11_11_10 (see the store): X lowest. W reads 1.
        static const unsigned widths[2][3] = {{11, 11, 10}, {10, 11, 11}};
        const unsigned* w = widths[dfmt - 6];
        if (index == 3) return nfmt == 4 || nfmt == 5 ? u(1) : u(float_bits(1.0f));
        const unsigned offset = index == 0 ? 0 : index == 1 ? w[0] : w[0] + w[1], mant = w[index] - 5;
        if (nfmt != 7) {
            // Integer fields (unorm, snorm, scaled, uint, sint): converted like any other field
            // (Bloodborne's vertex fetches read 11_11_10 USCALED).
            return convert_component(in, load_dword(buffer, address), u(offset), w[index], nfmt);
        }
        // Float: small unsigned floats with a 5-bit exponent (bias 15) and a 6- or 5-bit mantissa.
        const uint32_t v = m_.op(spv::OpBitwiseAnd, u32_, {m_.op(spv::OpShiftRightLogical, u32_, {load_dword(buffer, address), u(offset)}), u((1u << w[index]) - 1)});
        const uint32_t e = m_.op(spv::OpShiftRightLogical, u32_, {v, u(mant)});
        const uint32_t m = m_.op(spv::OpBitwiseAnd, u32_, {v, u((1u << mant) - 1)});
        const uint32_t m23 = m_.op(spv::OpShiftLeftLogical, u32_, {m, u(23 - mant)});
        const uint32_t normal = m_.op(spv::OpBitwiseOr, u32_, {m_.op(spv::OpShiftLeftLogical, u32_, {m_.op(spv::OpIAdd, u32_, {e, u(112)}), u(23)}), m23});
        const uint32_t special = m_.op(spv::OpBitwiseOr, u32_, {u(0x7F800000u), m23});  // infinity, NaN
        const uint32_t denormal = to_u(m_.op(spv::OpFMul, f32_, {m_.op(spv::OpConvertUToF, f32_, {m}), f(std::ldexp(1.0f, -14 - static_cast<int>(mant)))}));
        return select(m_.op(spv::OpIEqual, bool_, {e, u(0)}), denormal,
                      select(m_.op(spv::OpIEqual, bool_, {e, u(31)}), special, normal, u32_), u32_);
    }
    switch (dfmt) {
        case 1: components = 1, bits = 8; break;
        case 2: components = 1, bits = 16; break;
        case 3: components = 2, bits = 8; break;
        case 4: components = 1, bits = 32; break;
        case 5: components = 2, bits = 16; break;
        case 10: components = 4, bits = 8; break;
        case 11: components = 2, bits = 32; break;
        case 12: components = 4, bits = 16; break;
        case 13: components = 3, bits = 32; break;
        case 14: components = 4, bits = 32; break;
        default: not_translated(in, "data format " + std::to_string(dfmt));
    }
    const bool float_like = nfmt != 4 && nfmt != 5;
    if (index >= components) return index == 3 ? (float_like ? u(float_bits(1.0f)) : u(1)) : u(0);
    const uint32_t byte = m_.op(spv::OpIAdd, u32_, {address, u(index * bits / 8)});
    const uint32_t word = load_dword(buffer, byte);
    if (bits == 32) {
        if (nfmt == 4 || nfmt == 5 || nfmt == 7) return word;
        // Normalized and scaled 32-bit integers (Bloodborne's skinned meshes): the whole dword.
        const uint32_t as_float_u = m_.op(spv::OpConvertUToF, f32_, {word});
        const uint32_t as_float_s = m_.op(spv::OpConvertSToF, f32_, {to_i(word)});
        switch (nfmt) {
            case 0: return to_u(m_.op(spv::OpFDiv, f32_, {as_float_u, f(4294967295.0f)}));
            case 1: return to_u(ext(GLSLstd450NMax, f32_, {m_.op(spv::OpFDiv, f32_, {as_float_s, f(2147483647.0f)}), f(-1.0f)}));
            case 2: return to_u(as_float_u);
            case 3: return to_u(as_float_s);
            case 6:
                return to_u(m_.op(spv::OpFDiv, f32_, {m_.op(spv::OpFAdd, f32_, {m_.op(spv::OpFMul, f32_, {as_float_s, f(2.0f)}), f(1.0f)}),
                                                     f(4294967295.0f)}));
            default: not_translated(in, "number format " + std::to_string(nfmt));
        }
    }
    // The component's place in its dword is that of its byte in the bound buffer: a V# base need
    // not be dword-aligned (16-bit attributes two bytes into a dword).
    const uint32_t place = m_.op(spv::OpBitwiseAnd, u32_, {bound_byte(buffer, byte), u(3)});
    return convert_component(in, word, m_.op(spv::OpShiftLeftLogical, u32_, {place, u(3)}), bits, nfmt);
}

uint32_t Translator::convert_component(const Instruction& in, uint32_t word, uint32_t shift, unsigned bits, uint32_t nfmt) {
    const uint32_t raw = m_.op(spv::OpBitFieldUExtract, u32_, {word, shift, u(bits)});
    const uint32_t sraw = m_.op(spv::OpBitFieldSExtract, i32_, {to_i(word), shift, u(bits)});
    const float max_u = static_cast<float>((1u << bits) - 1), max_s = static_cast<float>((1u << (bits - 1)) - 1);
    switch (nfmt) {
        case 0: return to_u(m_.op(spv::OpFDiv, f32_, {m_.op(spv::OpConvertUToF, f32_, {raw}), f(max_u)}));
        case 1: return to_u(ext(GLSLstd450NMax, f32_, {m_.op(spv::OpFDiv, f32_, {m_.op(spv::OpConvertSToF, f32_, {sraw}), f(max_s)}), f(-1.0f)}));
        case 2: return to_u(m_.op(spv::OpConvertUToF, f32_, {raw}));
        case 3: return to_u(m_.op(spv::OpConvertSToF, f32_, {sraw}));
        case 4: return raw;
        case 5: return to_u(sraw);
        case 6:  // SNORM_OGL: OpenGL's legacy signed-normalized mapping, (2c + 1) / (2^b - 1)
            return to_u(m_.op(spv::OpFDiv, f32_,
                              {m_.op(spv::OpFAdd, f32_, {m_.op(spv::OpFMul, f32_, {m_.op(spv::OpConvertSToF, f32_, {sraw}), f(2.0f)}), f(1.0f)}),
                               f(max_u)}));
        case 7:
            if (bits != 16) {
                // FLOAT with 8- or 10-bit fields is no valid format pair (Sea Islands ISA, buffer
                // formats); Bloodborne's vertex fetches name some. Read as UNORM, the
                // nearest meaning.
                audit(std::to_string(bits) + "-bit fields with number format FLOAT read as UNORM");
                return to_u(m_.op(spv::OpFDiv, f32_, {m_.op(spv::OpConvertUToF, f32_, {raw}), f(max_u)}));
            }
            return to_u(m_.op(spv::OpCompositeExtract, f32_, {ext(GLSLstd450UnpackHalf2x16, v2f_, {raw}), 0}));
        default: not_translated(in, "number format " + std::to_string(nfmt));
    }
}

void Translator::buffer_load(const Instruction& in, const std::string& name) {
    if (in.flags & (kFlagAddr64 | kFlagLds | kFlagTfe)) not_translated(in, "ADDR64, LDS or TFE addressing");
    if (name.find("_STORE_") == std::string::npos && name.find("_ATOMIC_") == std::string::npos &&
        name.find("_LOAD_") == std::string::npos) {
        not_translated(in);  // cache controls (BUFFER_WBINVL1...) are handled in step
    }
    if (opt_.tess == TranslateOptions::Tess::Hull && in.soffset == tf_sgpr_ && name.find("_STORE_") != std::string::npos) {
        // A tess factor: to the draw's tess factor buffer, at the offset SGPR (this threadgroup's
        // first patch) plus the store's own offsets; the title's ring V# is not used.
        if (name.rfind("BUFFER_STORE_DWORD", 0) != 0 || (in.flags & kFlagIdxen) != 0) not_translated(in, "a tess factor store of this form");
        uint32_t address = m_.op(spv::OpIAdd, u32_, {read(in, in.soffset), u(in.offset)});
        if (in.flags & kFlagOffen) address = m_.op(spv::OpIAdd, u32_, {address, m_.op(spv::OpLoad, u32_, {vgpr_var(in.vaddr)})});
        buffer_store(in, name, tess_storage(ShaderBinding::Kind::TessFactors, "tess_factors"), address);
        return;
    }
    const uint32_t buffer = buffer_var(in, in.srsrc);
    // address = soffset + offset + voffset + stride * index (relative to the bound V# base).
    uint32_t address = m_.op(spv::OpIAdd, u32_, {read(in, in.soffset), u(in.offset)});
    uint32_t next_vaddr = in.vaddr;
    if (in.flags & kFlagIdxen) {
        const uint32_t word1 = read(in, in.srsrc + 1u);  // V# word 1: stride [29:16]
        const uint32_t stride = m_.op(spv::OpBitFieldUExtract, u32_, {word1, u(16), u(14)});
        const uint32_t index = m_.op(spv::OpLoad, u32_, {vgpr_var(next_vaddr++)});
        address = m_.op(spv::OpIAdd, u32_, {address, m_.op(spv::OpIMul, u32_, {index, stride})});
    }
    if (in.flags & kFlagOffen) {
        address = m_.op(spv::OpIAdd, u32_, {address, m_.op(spv::OpLoad, u32_, {vgpr_var(next_vaddr)})});
    }
    if (name.find("_STORE_") != std::string::npos || name.find("_ATOMIC_") != std::string::npos) {
        buffer_store(in, name, buffer, address);
        return;
    }
    if (const auto it = buffer_bindings_.find(buffer); it != buffer_bindings_.end()) out_.bindings[it->second].read = true;
    if (in.format == Format::MTBUF) {
        if (name.rfind("TBUFFER_LOAD_FORMAT_", 0) != 0) not_translated(in);
        const unsigned count = static_cast<unsigned>(name.size() - std::string("TBUFFER_LOAD_FORMAT_").size());
        for (unsigned i = 0; i < count; ++i) {
            write_vgpr(in.vdata + i, typed_component(in, buffer, address, i, in.dfmt, in.nfmt));
        }
        return;
    }
    if (name.rfind("BUFFER_LOAD_FORMAT_", 0) == 0) {
        // The format and channel selects come from V# word 3 (dst_sel [11:0], nfmt [14:12],
        // dfmt [18:15]): fixed for the draw, so the translation is specialized on them.
        const auto words = descriptor(in, in.srsrc, 4, "buffer descriptor");
        const uint32_t w3 = specialize(in, words[3], 0x7FFFFu);
        const uint32_t dfmt = (w3 >> 15) & 0xFu, nfmt = (w3 >> 12) & 7u;
        const unsigned loaded = static_cast<unsigned>(name.size() - std::string("BUFFER_LOAD_FORMAT_").size());
        if (dfmt == 0 || dfmt == 15) {
            // Data format INVALID marks an unbound resource (Sea Islands ISA, MUBUF): the
            // load returns 0 in every channel, whatever the channel selects say. 15 is
            // reserved: taken the same way.
            for (unsigned i = 0; i < loaded; ++i) write_vgpr(in.vdata + i, u(0));
            return;
        }
        uint32_t raw[4];
        for (unsigned i = 0; i < 4; ++i) raw[i] = typed_component(in, buffer, address, i, dfmt, nfmt);
        for (unsigned i = 0; i < loaded; ++i) write_vgpr(in.vdata + i, swizzle(raw, w3 & 0xFFFu, i, nfmt != 4 && nfmt != 5));
        return;
    }
    unsigned count = 0;
    if (name == "BUFFER_LOAD_DWORD") count = 1;
    else if (name == "BUFFER_LOAD_DWORDX2") count = 2;
    else if (name == "BUFFER_LOAD_DWORDX3") count = 3;
    else if (name == "BUFFER_LOAD_DWORDX4") count = 4;
    else not_translated(in);
    for (unsigned i = 0; i < count; ++i) {
        write_vgpr(in.vdata + i, load_dword(buffer, m_.op(spv::OpIAdd, u32_, {address, u(4 * i)})));
    }
}

uint32_t Translator::vec(uint32_t component, const std::vector<uint32_t>& parts) {
    if (parts.size() == 1) return parts[0];
    return m_.op(spv::OpCompositeConstruct, m_.type_vector(component, static_cast<uint32_t>(parts.size())), parts);
}

void Translator::image(const Instruction& in, const std::string& name) {
    auto fop = [&](spv::Op o, uint32_t a, uint32_t b) { return m_.op(o, f32_, {a, b}); };
    // IMAGE_<op>[_C][_D|_CD][_B][_L|_LZ][_CL][_O]: depth compare, gradients, bias, explicit
    // LOD or level 0, LOD clamp, texel offsets.
    std::string base;
    for (const char* b : {"IMAGE_SAMPLE", "IMAGE_GATHER4", "IMAGE_LOAD_MIP", "IMAGE_LOAD", "IMAGE_GET_RESINFO",
                          "IMAGE_STORE_MIP", "IMAGE_STORE"}) {
        if (name.rfind(b, 0) == 0) {
            base = b;
            break;
        }
    }
    const bool atomic = name.rfind("IMAGE_ATOMIC_", 0) == 0;
    if (atomic) base = "IMAGE_ATOMIC";
    if (base.empty()) not_translated(in);
    const bool sampling = base == "IMAGE_SAMPLE" || base == "IMAGE_GATHER4";
    std::set<std::string> mods;
    for (std::size_t at = atomic ? name.size() : base.size(); at < name.size();) {
        if (name[at] != '_') not_translated(in);
        const std::size_t end = name.find('_', at + 1);
        const std::string mod = name.substr(at + 1, end == std::string::npos ? std::string::npos : end - at - 1);
        static const std::set<std::string> known = {"C", "D", "CD", "B", "L", "LZ", "CL", "O"};
        if (!sampling || known.count(mod) == 0) not_translated(in);
        mods.insert(mod);
        at = end == std::string::npos ? name.size() : end;
    }
    const bool compare = mods.count("C") != 0, derivs = mods.count("D") + mods.count("CD") != 0, bias = mods.count("B") != 0,
               lod = mods.count("L") != 0, lz = mods.count("LZ") != 0, clamp = mods.count("CL") != 0,
               offset = mods.count("O") != 0;
    if (in.flags & (kFlagTfe | kFlagLwe)) not_translated(in, "TFE / LWE");
    if (sampling && (in.flags & kFlagUnorm)) not_translated(in, "unnormalized coordinates");

    // The view and channel selects come from the T# (word 3: dst_sel [11:0], type [31:28];
    // word 1: number format [29:26]), fixed for the draw.
    ImageView view = ImageView::D2;
    ImageComponent comp = ImageComponent::Float;
    uint32_t dst_sel = 04 | (05 << 3) | (06 << 6) | (07 << 9);  // R, G, B, A
    if (opt_.draw != nullptr) {
        const auto words = descriptor(in, in.srsrc, (in.flags & kFlagR128) ? 4 : 8, "image descriptor");
        const uint32_t w3 = specialize(in, words[3], 0xF0000FFFu);
        if ((w3 >> 28) < 8) {
            // Not an image (types 8..15): a slot the title left stale or empty for this path. The
            // GPU drops stores through such a descriptor and reads zeros.
            if (base == "IMAGE_STORE" || base == "IMAGE_STORE_MIP") return;
            if (atomic) {  // (dropped; with GLC the pre-op value reads 0)
                if (in.flags & kFlagGlc) write_vgpr(in.vdata, u(0));
                return;
            }
            const unsigned n = base == "IMAGE_GATHER4" ? 4u : static_cast<unsigned>(std::popcount(in.dmask & 0xFu));
            for (unsigned c = 0; c < n; ++c) write_vgpr(in.vdata + c, u(0));
            return;
        }
        switch (w3 >> 28) {
            case 8: view = ImageView::D1; break;
            case 9: view = ImageView::D2; break;
            case 10: view = ImageView::D3; break;
            case 11: view = ImageView::Cube; break;  // faces addressed by V_CUBEID's face number
            case 12: view = ImageView::D1Array; break;
            case 13: view = ImageView::D2Array; break;
            case 14:
            case 15: {
                // 2D MSAA and 2D MSAA array: LAST_LEVEL [19:16] holds the samples (as log2; Sea
                // Islands ISA, T#: "for msaa, holds number of samples"). Addresses are those of
                // 2D (array) images with the fragment index last, which one sample ignores:
                // such an image is a plain 2D (array) image. More samples are not translated.
                const uint32_t log2_samples = (specialize(in, words[3], 0x000F0000u) >> 16) & 0xFu;
                if (log2_samples != 0) not_translated(in, "multisampled image of " + std::to_string(1u << log2_samples) + " samples");
                view = (w3 >> 28) == 14 ? ImageView::D2 : ImageView::D2Array;
                audit("a multisampled image (T# type 14 / 15) of one sample, read as a 2D image");
                break;
            }
            default: not_translated(in, "image type " + std::to_string(w3 >> 28));
        }
        dst_sel = w3 & 0xFFFu;
        if (!sampling) {  // loads and stores: the T# number format picks the component type
            const uint32_t nfmt = (specialize(in, words[1], 0x3C000000u) >> 26) & 0xFu;
            comp = nfmt == 4 ? ImageComponent::Uint : nfmt == 5 ? ImageComponent::Sint : ImageComponent::Float;
        }
    }
    const ImageDim id = image_dim(view);
    const uint32_t ctype = comp == ImageComponent::Uint ? u32_ : comp == ImageComponent::Sint ? i32_ : f32_;
    if (base == "IMAGE_ATOMIC") {
        // A 32-bit atomic on the texel at the integer coordinates in VADDR (God of War's light
        // binning), for active lanes; with GLC VDATA gets the value from before. Vulkan wants the
        // image's format known for atomics: R32ui / R32i, as the T#'s number format says.
        static const std::map<std::string, spv::Op> ops = {
            {"ADD", spv::OpAtomicIAdd},  {"SUB", spv::OpAtomicISub}, {"SMIN", spv::OpAtomicSMin}, {"UMIN", spv::OpAtomicUMin},
            {"SMAX", spv::OpAtomicSMax}, {"UMAX", spv::OpAtomicUMax}, {"AND", spv::OpAtomicAnd},  {"OR", spv::OpAtomicOr},
            {"XOR", spv::OpAtomicXor},   {"SWAP", spv::OpAtomicExchange}};
        const auto it = ops.find(name.substr(std::string("IMAGE_ATOMIC_").size()));
        if (it == ops.end()) not_translated(in);
        if (comp == ImageComponent::Float) not_translated(in, "an atomic on a float image");
        if (opt_.draw != nullptr) {  // the texel must be one 32-bit channel (T# data format 4, word 1 [25:20])
            const auto t = descriptor(in, in.srsrc, (in.flags & kFlagR128) ? 4 : 8, "image descriptor");
            const uint32_t dfmt = (specialize(in, t[1], 0x03F00000u) >> 20) & 0x3Fu;
            if (dfmt != 4) not_translated(in, "an atomic on an image of data format " + std::to_string(dfmt));
        }
        if (view == ImageView::CubeArray || view == ImageView::Cube) not_translated(in, "atomics on cube images");
        if (id.dim == spv::Dim1D) m_.capability(spv::CapabilityImage1D);
        const uint32_t type = m_.type_image(ctype, id.dim, 0, id.arrayed, 0, 2, comp == ImageComponent::Sint ? spv::ImageFormatR32i : spv::ImageFormatR32ui);
        const auto words = descriptor(in, in.srsrc, (in.flags & kFlagR128) ? 4 : 8, "image descriptor");
        auto key = key_of(words);
        key.push_back(0x20000000u | (static_cast<uint32_t>(view) << 16) | (static_cast<uint32_t>(comp) << 8));
        uint32_t var;
        if (const auto found = images_.find(key); found != images_.end()) {
            var = found->second;
        } else {
            var = m_.variable(m_.type_pointer(spv::StorageClassUniformConstant, type), spv::StorageClassUniformConstant);
            const uint32_t binding = next_binding_++;
            m_.decorate(var, spv::DecorationDescriptorSet, {opt_.descriptor_set});
            m_.decorate(var, spv::DecorationBinding, {binding});
            m_.name(var, "atomic_s" + std::to_string(in.srsrc));
            out_.bindings.push_back({ShaderBinding::Kind::StorageImage, binding, in.srsrc, words, view, comp});
            out_.bindings.back().atomic = true;
            images_.emplace(key, var);
        }
        out_.writes_memory = true;
        unsigned a = in.vaddr;
        std::vector<uint32_t> coord;
        for (unsigned i = 0; i < id.coords; ++i) coord.push_back(to_i(m_.op(spv::OpLoad, u32_, {vgpr_var(a++)})));
        const uint32_t data = m_.op(spv::OpLoad, u32_, {vgpr_var(in.vdata)});
        const bool glc = (in.flags & kFlagGlc) != 0;
        if_active([&] {
            const uint32_t ptr = m_.op(spv::OpImageTexelPointer, m_.type_pointer(spv::StorageClassImage, ctype), {var, vec(i32_, coord), u(0)});
            const uint32_t value = comp == ImageComponent::Sint ? to_i(data) : data;
            const uint32_t old = m_.op(it->second, ctype, {ptr, u(1), u(0), value});  // device scope, relaxed
            if (glc) {
                forget_lanes(in.vdata);
                m_.op_void(spv::OpStore, {vgpr_var(in.vdata), comp == ImageComponent::Sint ? to_u(old) : old});
            }
        });
        return;
    }
    if (base == "IMAGE_STORE" || base == "IMAGE_STORE_MIP") {
        // VDATA's dmask components (in order, the rest 0) to the texel at the integer
        // coordinates (and slice) in VADDR, for active lanes. Level 0 only.
        // A cube's texel is addressed (x, y, face) - the face as a third integer coordinate, as
        // a cube storage image takes it. Cube arrays (face and slice in one) are not yet.
        if (view == ImageView::CubeArray) not_translated(in, "stores to cube array images");
        m_.capability(spv::CapabilityStorageImageWriteWithoutFormat);
        if (id.dim == spv::Dim1D) m_.capability(spv::CapabilityImage1D);
        const uint32_t type = m_.type_image(ctype, id.dim, 0, id.arrayed, 0, 2, spv::ImageFormatUnknown);
        const auto words = descriptor(in, in.srsrc, (in.flags & kFlagR128) ? 4 : 8, "image descriptor");
        auto key = key_of(words);
        key.push_back(0x10000000u | (static_cast<uint32_t>(view) << 16) | (static_cast<uint32_t>(comp) << 8));
        uint32_t var;
        if (const auto it = images_.find(key); it != images_.end()) {
            var = it->second;
        } else {
            var = m_.variable(m_.type_pointer(spv::StorageClassUniformConstant, type), spv::StorageClassUniformConstant);
            const uint32_t binding = next_binding_++;
            m_.decorate(var, spv::DecorationDescriptorSet, {opt_.descriptor_set});
            m_.decorate(var, spv::DecorationBinding, {binding});
            m_.decorate(var, spv::DecorationNonReadable);
            m_.name(var, "storage_s" + std::to_string(in.srsrc));
            out_.bindings.push_back({ShaderBinding::Kind::StorageImage, binding, in.srsrc, words, view, comp});
            images_.emplace(key, var);
        }
        out_.writes_memory = true;
        unsigned a = in.vaddr;
        std::vector<uint32_t> coord;
        for (unsigned i = 0; i < id.coords; ++i) coord.push_back(to_i(m_.op(spv::OpLoad, u32_, {vgpr_var(a++)})));
        uint32_t texel[4];
        unsigned next = in.vdata;
        for (unsigned c = 0; c < 4; ++c) {
            if ((in.dmask >> c) & 1u) {
                const uint32_t bits = m_.op(spv::OpLoad, u32_, {vgpr_var(next++)});
                texel[c] = comp == ImageComponent::Float ? to_f(bits) : comp == ImageComponent::Sint ? to_i(bits) : bits;
            } else {
                texel[c] = comp == ImageComponent::Float ? f(0.0f) : comp == ImageComponent::Sint ? m_.constant_i32(0) : u(0);
            }
        }
        // The T# channel select names the memory channel each component reads from (a B G R A
        // surface reads X from channel 2), so a store puts each component in that channel.
        uint32_t stored[4];
        for (unsigned c = 0; c < 4; ++c) stored[c] = comp == ImageComponent::Float ? f(0.0f) : comp == ImageComponent::Sint ? m_.constant_i32(0) : u(0);
        for (unsigned c = 0; c < 4; ++c) {
            const uint32_t sel = (dst_sel >> (3 * c)) & 7u;
            if (sel >= 4) stored[sel - 4] = texel[c];
        }
        if_active([&] {
            const uint32_t image_value = m_.op(spv::OpLoad, type, {var});
            m_.op_void(spv::OpImageWrite, {image_value, vec(i32_, coord), vec(ctype, {stored[0], stored[1], stored[2], stored[3]})});
        });
        return;
    }
    uint32_t image_type = 0;
    // Depth compares (_C) are done here, not by Vulkan's Dref sampling: the GPU compares the red
    // channel of any format (titles compare float colour targets too), Vulkan only depth
    // formats. The image is then a plain sampled image.
    const uint32_t var = image_var(in, in.srsrc, view, comp, false, &image_type);
    const uint32_t image_value = m_.op(spv::OpLoad, image_type, {var});
    unsigned a = in.vaddr;
    auto next_u = [&] { return m_.op(spv::OpLoad, u32_, {vgpr_var(a++)}); };
    auto next_f = [&] { return to_f(next_u()); };
    auto to_bits = [&](uint32_t value) {
        return comp == ImageComponent::Float ? to_u(value) : comp == ImageComponent::Sint ? m_.op(spv::OpBitcast, u32_, {value}) : value;
    };
    uint32_t raw[4];
    bool float_like = comp == ImageComponent::Float;

    if (base == "IMAGE_GET_RESINFO") {
        // Width, height, depth or slices, and the number of levels, at the level in vaddr.
        m_.capability(spv::CapabilityImageQuery);
        const uint32_t level = to_i(next_u());
        const unsigned n = id.coords - (view == ImageView::Cube || view == ImageView::CubeArray ? 1 : 0) + (view == ImageView::CubeArray ? 1 : 0);
        const uint32_t size = m_.op(spv::OpImageQuerySizeLod, n == 1 ? i32_ : m_.type_vector(i32_, n), {image_value, level});
        for (unsigned c = 0; c < 3; ++c) {
            raw[c] = c < n ? m_.op(spv::OpBitcast, u32_, {n == 1 ? size : m_.op(spv::OpCompositeExtract, i32_, {size, c})}) : u(1);
        }
        if (view == ImageView::Cube) raw[2] = u(6);
        raw[3] = m_.op(spv::OpBitcast, u32_, {m_.op(spv::OpImageQueryLevels, i32_, {image_value})});
        unsigned out = 0;
        for (unsigned c = 0; c < 4; ++c) {
            if ((in.dmask >> c) & 1u) write_vgpr(in.vdata + out++, raw[c]);
        }
        return;
    }

    if (!sampling) {
        // IMAGE_LOAD[_MIP]: integer texel coordinates (and slice), then the level.
        if (view == ImageView::Cube || view == ImageView::CubeArray) not_translated(in, "loads from cube images");
        // Out of range (a coordinate past the level's size or slices, or a level past the
        // last) reads 0, as on the GPU; the fetch itself uses clamped values.
        m_.capability(spv::CapabilityImageQuery);
        std::vector<uint32_t> coord;
        for (unsigned i = 0; i < id.coords; ++i) coord.push_back(next_u());
        const uint32_t levels = m_.op(spv::OpBitcast, u32_, {m_.op(spv::OpImageQueryLevels, i32_, {image_value})});
        const uint32_t level_u = base == "IMAGE_LOAD_MIP" ? next_u() : u(0);
        uint32_t inside = m_.op(spv::OpULessThan, bool_, {level_u, levels});
        const uint32_t level = to_i(ext(GLSLstd450UMin, u32_, {level_u, m_.op(spv::OpISub, u32_, {levels, u(1)})}));
        const unsigned n = id.coords;
        const uint32_t size = m_.op(spv::OpImageQuerySizeLod, n == 1 ? i32_ : m_.type_vector(i32_, n), {image_value, level});
        std::vector<uint32_t> clamped;
        for (unsigned i = 0; i < n; ++i) {
            const uint32_t extent = m_.op(spv::OpBitcast, u32_, {n == 1 ? size : m_.op(spv::OpCompositeExtract, i32_, {size, i})});
            inside = m_.op(spv::OpLogicalAnd, bool_, {inside, m_.op(spv::OpULessThan, bool_, {coord[i], extent})});
            clamped.push_back(to_i(ext(GLSLstd450UMin, u32_, {coord[i], m_.op(spv::OpISub, u32_, {extent, u(1)})})));
        }
        const uint32_t texel = m_.op(spv::OpImageFetch, m_.type_vector(ctype, 4),
                                     {image_value, vec(i32_, clamped), spv::ImageOperandsLodMask, level});
        for (unsigned c = 0; c < 4; ++c) {
            raw[c] = select(inside, to_bits(m_.op(spv::OpCompositeExtract, ctype, {texel, c})), u(0), u32_);
        }
    } else {
        // Sampling and gathers: address VGPRs are offset, bias, compare value, gradients,
        // coordinates, then LOD or clamp.
        const uint32_t offsets = offset ? next_u() : 0;
        const uint32_t bias_value = bias ? next_f() : 0;
        const uint32_t dref = compare ? next_f() : 0;
        std::vector<uint32_t> ddx, ddy;
        if (derivs) {
            if (view == ImageView::Cube || view == ImageView::CubeArray) not_translated(in, "gradients on cube images");
            for (unsigned i = 0; i < id.spatial; ++i) ddx.push_back(next_f());
            for (unsigned i = 0; i < id.spatial; ++i) ddy.push_back(next_f());
        }
        std::vector<uint32_t> c;
        for (unsigned i = 0; i < id.coords; ++i) c.push_back(next_f());
        // The compare: S# DEPTH_COMPARE_FUNC [14:12] (never, less, equal, less-equal, greater,
        // not-equal, greater-equal, always: reference OP texel) and XY_MAG_FILTER [21:20] bit 0
        // (bilinear: the four texels' results are blended, as the GPU's PCF).
        uint32_t cmp_func = 3;
        bool cmp_linear = true;
        if (compare && opt_.draw != nullptr) {
            const auto sw = descriptor(in, in.ssamp, 4, "sampler descriptor");
            cmp_func = (specialize(in, sw[0], 0x7000u) >> 12) & 7u;
            cmp_linear = ((specialize(in, sw[2], 0x300000u) >> 20) & 1u) != 0;
            // A compare that makes no sense is more likely an instruction misread than a
            // title's mistake (opcode 71, a plain gather, was once taken for a compare: the
            // test title's motion blur). T# word 1: surface format [25:20].
            if (cmp_func == 0) audit(name + " with a sampler whose depth compare never passes");
            const auto tw = descriptor(in, in.srsrc, (in.flags & kFlagR128) ? 4 : 8, "image descriptor");
            const uint32_t surface = (specialize(in, tw[1], 0x03F00000u) >> 20) & 0x3Fu;
            const bool several_channels = surface == 3 || (surface >= 5 && surface <= 7) || (surface >= 9 && surface <= 14);
            if (several_channels) audit(name + " (a depth compare) on an image of several channels (surface format " + std::to_string(surface) + ")");
        }
        auto passes = [&](uint32_t texel) {
            static const spv::Op ops[8] = {spv::OpNop, spv::OpFOrdLessThan, spv::OpFOrdEqual, spv::OpFOrdLessThanEqual,
                                           spv::OpFOrdGreaterThan, spv::OpFUnordNotEqual, spv::OpFOrdGreaterThanEqual, spv::OpNop};
            if (cmp_func == 0) return f(0.0f);
            if (cmp_func == 7) return f(1.0f);
            return select(m_.op(ops[cmp_func], bool_, {dref, texel}), f(1.0f), f(0.0f), f32_);
        };
        const std::vector<uint32_t> face_st = c;  // before a cube's (s, t, face) becomes a direction
        const uint32_t lod_value = lod ? next_f() : 0;
        if (clamp) {
            next_f();  // the LOD clamp is not applied
            audit("a LOD clamp (" + name + ") is not applied");
        }
        if (offset) {
            // 6-bit signed texel offsets at bits [5:0], [13:8], [21:16]: added as a fraction of
            // the level-0 size.
            if (view == ImageView::Cube || view == ImageView::CubeArray) not_translated(in, "offsets on cube images");
            m_.capability(spv::CapabilityImageQuery);
            const unsigned n = id.coords;
            const uint32_t size = m_.op(spv::OpImageQuerySizeLod, n == 1 ? i32_ : m_.type_vector(i32_, n), {image_value, m_.constant_i32(0)});
            for (unsigned i = 0; i < id.spatial; ++i) {
                const uint32_t shifted = m_.op(spv::OpShiftLeftLogical, u32_, {offsets, u(26 - 8 * i)});
                const uint32_t off = m_.op(spv::OpShiftRightArithmetic, i32_, {to_i(shifted), m_.constant_i32(26)});
                const uint32_t extent = n == 1 ? size : m_.op(spv::OpCompositeExtract, i32_, {size, i});
                const uint32_t frac = fop(spv::OpFDiv, m_.op(spv::OpConvertSToF, f32_, {off}), m_.op(spv::OpConvertSToF, f32_, {extent}));
                c[i] = fop(spv::OpFAdd, c[i], frac);
            }
        }
        if (view == ImageView::Cube || view == ImageView::CubeArray) {
            // (s, t, face) from V_CUBESC / V_CUBETC / V_CUBEID, with s and t in [1, 2]
            // (sc / |ma| + 1.5): back to a direction for the face.
            const uint32_t uu = fop(spv::OpFMul, fop(spv::OpFSub, c[0], f(1.5f)), f(2.0f));
            const uint32_t vv = fop(spv::OpFMul, fop(spv::OpFSub, c[1], f(1.5f)), f(2.0f));
            const uint32_t layer = view == ImageView::CubeArray ? ext(GLSLstd450Floor, f32_, {fop(spv::OpFMul, c[2], f(0.125f))}) : 0;
            const uint32_t face_f = view == ImageView::CubeArray ? fop(spv::OpFSub, c[2], fop(spv::OpFMul, layer, f(8.0f))) : c[2];
            const uint32_t face = m_.op(spv::OpConvertFToU, u32_, {ext(GLSLstd450RoundEven, f32_, {face_f})});
            const uint32_t nu = m_.op(spv::OpFNegate, f32_, {uu}), nv = m_.op(spv::OpFNegate, f32_, {vv});
            auto pick = [&](const uint32_t (&v)[6]) {
                uint32_t r = v[5];
                for (int k = 4; k >= 0; --k) r = select(m_.op(spv::OpIEqual, bool_, {face, u(static_cast<uint32_t>(k))}), v[k], r, f32_);
                return r;
            };
            // Faces +X -X +Y -Y +Z -Z: (1,-v,-u) (-1,-v,u) (u,1,v) (u,-1,-v) (u,-v,1) (-u,-v,-1).
            const uint32_t one = f(1.0f), mone = f(-1.0f);
            const uint32_t x = pick({one, mone, uu, uu, uu, nu});
            const uint32_t y = pick({nv, nv, one, mone, nv, nv});
            const uint32_t z = pick({nu, uu, vv, nv, one, mone});
            c = {x, y, z};
            if (view == ImageView::CubeArray) c.push_back(layer);
        }
        // S# FORCE_DEGAMMA [20]: the texture holds sRGB-encoded colour, decoded to linear on
        // read (red, green and blue; not alpha) - for the formats with an sRGB form only (T#
        // data formats 8, 8_8, 8_8_8_8, BC1-3 and BC7): one sampler often serves a pass's float
        // textures and colour tables too. Titles keep sRGB in 8-bit UNORM targets and sample
        // them this way. The GPU decodes before filtering, this after: equal for the
        // one-texel-per-pixel passes that use it.
        bool degamma = false;
        if (!compare && opt_.draw != nullptr) {
            const auto sw = descriptor(in, in.ssamp, 4, "sampler descriptor");
            if ((specialize(in, sw[0], 1u << 20) & (1u << 20)) != 0) {
                const auto tw = descriptor(in, in.srsrc, 4, "image descriptor");
                const uint32_t dfmt = (specialize(in, tw[1], 0x03F00000u) >> 20) & 0x3Fu;
                degamma = dfmt == 1 || dfmt == 3 || dfmt == 10 || (dfmt >= 35 && dfmt <= 37) || dfmt == 41;
            }
        }
        auto decode = [&](uint32_t x) {  // sRGB to linear
            const uint32_t low = fop(spv::OpFDiv, x, f(12.92f));
            const uint32_t high = ext(GLSLstd450Pow, f32_, {fop(spv::OpFDiv, fop(spv::OpFAdd, ext(GLSLstd450NMax, f32_, {x, f(0.0f)}), f(0.055f)), f(1.055f)), f(2.4f)});
            return select(m_.op(spv::OpFOrdLessThanEqual, bool_, {x, f(0.04045f)}), low, high, f32_);
        };
        const uint32_t coord = vec(f32_, c);
        const uint32_t smp = m_.op(spv::OpLoad, m_.type_sampler(), {sampler_var(in, in.ssamp, false)});
        const uint32_t combined = m_.op(spv::OpSampledImage, m_.type_sampled_image(image_type), {image_value, smp});
        const bool pixel = opt_.kind == ShaderKind::Pixel;
        if (base == "IMAGE_GATHER4") {
            // One channel (dmask) of the four texels of the footprint, in the order (0,1),
            // (1,1), (1,0), (0,0) - Vulkan's too. The T# channel select picks the source.
            // Gathers are defined on 2D, 2D array and cube images only (Sea Islands ISA, image
            // address table; Vulkan's OpImageGather likewise): others are refused, not made
            // into a module the driver rejects.
            if (id.dim != spv::Dim2D && id.dim != spv::DimCube) not_translated(in, "gathers on 1D or 3D images");
            unsigned ch = 0;
            while (ch < 4 && ((in.dmask >> ch) & 1u) == 0) ++ch;
            if (ch == 4 || (in.dmask & ~(1u << ch)) != 0) not_translated(in, "gather with dmask " + std::to_string(in.dmask));
            const uint32_t sel = (dst_sel >> (3 * ch)) & 7u;
            uint32_t texels;
            if (compare) {
                const uint32_t red = m_.op(spv::OpImageGather, v4f_, {combined, coord, u(0)});
                uint32_t r[4];
                for (unsigned k = 0; k < 4; ++k) r[k] = passes(m_.op(spv::OpCompositeExtract, f32_, {red, k}));
                texels = m_.op(spv::OpCompositeConstruct, v4f_, {r[0], r[1], r[2], r[3]});
            } else if (sel >= 4) {
                texels = m_.op(spv::OpImageGather, v4f_, {combined, coord, u(sel - 4)});
                if (degamma && sel < 7) {
                    uint32_t t[4];
                    for (unsigned k = 0; k < 4; ++k) t[k] = decode(m_.op(spv::OpCompositeExtract, f32_, {texels, k}));
                    texels = m_.op(spv::OpCompositeConstruct, v4f_, {t[0], t[1], t[2], t[3]});
                }
            } else {
                const uint32_t k = f(sel == 1 ? 1.0f : 0.0f);
                texels = m_.op(spv::OpCompositeConstruct, v4f_, {k, k, k, k});
            }
            for (unsigned i = 0; i < 4; ++i) write_vgpr(in.vdata + i, to_u(m_.op(spv::OpCompositeExtract, f32_, {texels, i})));
            return;
        }
        // Image operands: gradients, an explicit level (outside pixel shaders always), or the
        // implicit level with an optional bias.
        std::vector<uint32_t> operands;
        bool explicit_lod = true;
        if (derivs) {
            operands = {spv::ImageOperandsGradMask, vec(f32_, ddx), vec(f32_, ddy)};
        } else if (lod) {
            operands = {spv::ImageOperandsLodMask, lod_value};
        } else if (lz || !pixel) {
            operands = {spv::ImageOperandsLodMask, bias && !lz ? bias_value : f(0.0f)};
        } else {
            explicit_lod = false;
            if (bias) operands = {spv::ImageOperandsBiasMask, bias_value};
        }
        if (compare) {
            uint32_t result;
            if (cmp_linear && id.dim != spv::Dim1D && id.dim != spv::Dim3D) {  // (gathers are 2D and cube only)
                // Gather the red channel of the 2 x 2 footprint ((0,1) (1,1) (1,0) (0,0)),
                // compare each and weight by the position inside it (level 0).
                m_.capability(spv::CapabilityImageQuery);
                const uint32_t red = m_.op(spv::OpImageGather, v4f_, {combined, coord, u(0)});
                uint32_t pass[4];
                for (unsigned k = 0; k < 4; ++k) pass[k] = passes(m_.op(spv::OpCompositeExtract, f32_, {red, k}));
                const unsigned dims = (id.dim == spv::DimCube ? 2u : id.spatial) + id.arrayed;
                const uint32_t size = m_.op(spv::OpImageQuerySizeLod, m_.type_vector(i32_, dims), {image_value, m_.constant_i32(0)});
                uint32_t frac[2];
                for (unsigned k = 0; k < 2; ++k) {
                    const uint32_t extent = m_.op(spv::OpConvertSToF, f32_, {m_.op(spv::OpCompositeExtract, i32_, {size, k})});
                    // A cube face's s and t run over [1, 2].
                    const uint32_t unit = id.dim == spv::DimCube ? fop(spv::OpFSub, face_st[k], f(1.0f)) : c[k];
                    frac[k] = ext(GLSLstd450Fract, f32_, {fop(spv::OpFSub, fop(spv::OpFMul, unit, extent), f(0.5f))});
                }
                const uint32_t fx = frac[0], fy = frac[1];
                const uint32_t gx = fop(spv::OpFSub, f(1.0f), fx), gy = fop(spv::OpFSub, f(1.0f), fy);
                result = fop(spv::OpFAdd, fop(spv::OpFAdd, fop(spv::OpFMul, pass[3], fop(spv::OpFMul, gx, gy)),
                                                           fop(spv::OpFMul, pass[2], fop(spv::OpFMul, fx, gy))),
                             fop(spv::OpFAdd, fop(spv::OpFMul, pass[0], fop(spv::OpFMul, gx, fy)), fop(spv::OpFMul, pass[1], fop(spv::OpFMul, fx, fy))));
            } else {
                std::vector<uint32_t> args{combined, coord};
                args.insert(args.end(), operands.begin(), operands.end());
                const uint32_t texel = m_.op(explicit_lod ? spv::OpImageSampleExplicitLod : spv::OpImageSampleImplicitLod, v4f_, args);
                result = passes(m_.op(spv::OpCompositeExtract, f32_, {texel, 0}));
            }
            const uint32_t r = to_u(result);
            raw[0] = raw[1] = raw[2] = raw[3] = r;
            dst_sel = 04 | (04 << 3) | (04 << 6) | (04 << 9);
        } else {
            std::vector<uint32_t> args{combined, coord};
            args.insert(args.end(), operands.begin(), operands.end());
            const uint32_t texel = m_.op(explicit_lod ? spv::OpImageSampleExplicitLod : spv::OpImageSampleImplicitLod, v4f_, args);
            for (unsigned ch = 0; ch < 4; ++ch) {
                const uint32_t v = m_.op(spv::OpCompositeExtract, f32_, {texel, ch});
                raw[ch] = to_u(degamma && ch < 3 ? decode(v) : v);
            }
        }
        float_like = true;
    }
    unsigned out = 0;
    for (unsigned c = 0; c < 4; ++c) {
        if ((in.dmask >> c) & 1u) write_vgpr(in.vdata + out++, swizzle(raw, dst_sel, c, float_like));
    }
}

void Translator::buffer_store(const Instruction& in, const std::string& name, uint32_t buffer, uint32_t address) {
    if (const auto it = buffer_bindings_.find(buffer); it != buffer_bindings_.end()) out_.bindings[it->second].written = true;
    auto vdata = [&](unsigned i) { return m_.op(spv::OpLoad, u32_, {vgpr_var(in.vdata + i)}); };
    if (name.find("_ATOMIC_") != std::string::npos) {
        // BUFFER_ATOMIC_<op>: on the dword at the address; GLC returns the value before.
        const std::string op = name.substr(name.find("_ATOMIC_") + 8);
        const bool glc = (in.flags & kFlagGlc) != 0;
        if_active([&] {
            const uint32_t ptr = buffer_pointer(buffer, address);
            const uint32_t scope = u(spv::ScopeDevice), sem = u(0);
            uint32_t old = 0;
            if (op == "CMPSWAP") {
                old = m_.op(spv::OpAtomicCompareExchange, u32_, {ptr, scope, sem, sem, vdata(0), vdata(1)});
            } else {
                static const std::map<std::string, spv::Op> ops = {
                    {"ADD", spv::OpAtomicIAdd}, {"SUB", spv::OpAtomicISub}, {"SMIN", spv::OpAtomicSMin},
                    {"UMIN", spv::OpAtomicUMin}, {"SMAX", spv::OpAtomicSMax}, {"UMAX", spv::OpAtomicUMax},
                    {"AND", spv::OpAtomicAnd}, {"OR", spv::OpAtomicOr}, {"XOR", spv::OpAtomicXor}, {"SWAP", spv::OpAtomicExchange}};
                const auto it = ops.find(op);
                if (it == ops.end()) not_translated(in);
                old = m_.op(it->second, u32_, {ptr, scope, sem, vdata(0)});
            }
            if (glc) {
                forget_lanes(in.vdata);
                m_.op_void(spv::OpStore, {vgpr_var(in.vdata), old});
            }
        });
        return;
    }
    unsigned count = 0;
    uint32_t dfmt = 0, nfmt = 0;
    if (name.rfind("TBUFFER_STORE_FORMAT_", 0) == 0) {
        count = static_cast<unsigned>(name.size() - std::string("TBUFFER_STORE_FORMAT_").size());
        dfmt = in.dfmt;
        nfmt = in.nfmt;
    } else if (name.rfind("BUFFER_STORE_FORMAT_", 0) == 0) {
        count = static_cast<unsigned>(name.size() - std::string("BUFFER_STORE_FORMAT_").size());
        const auto words = descriptor(in, in.srsrc, 4, "buffer descriptor");
        const uint32_t w3 = specialize(in, words[3], 0x7F000u);  // nfmt [14:12], dfmt [18:15]
        dfmt = (w3 >> 15) & 0xFu;
        nfmt = (w3 >> 12) & 7u;
    } else if (name == "BUFFER_STORE_DWORD") count = 1;
    else if (name == "BUFFER_STORE_DWORDX2") count = 2;
    else if (name == "BUFFER_STORE_DWORDX3") count = 3;
    else if (name == "BUFFER_STORE_DWORDX4") count = 4;
    else if (name == "BUFFER_STORE_BYTE" || name == "BUFFER_STORE_SHORT") {
        // A byte or half of a dword, written with two atomics so neighbours stay intact.
        const uint32_t bits = name == "BUFFER_STORE_BYTE" ? 8 : 16;
        if_active([&] {
            const uint32_t shift = m_.op(spv::OpShiftLeftLogical, u32_, {m_.op(spv::OpBitwiseAnd, u32_, {address, u(3)}), u(3)});
            const uint32_t mask = m_.op(spv::OpShiftLeftLogical, u32_, {u((1u << bits) - 1), shift});
            const uint32_t value = m_.op(spv::OpShiftLeftLogical, u32_, {m_.op(spv::OpBitwiseAnd, u32_, {vdata(0), u((1u << bits) - 1)}), shift});
            const uint32_t ptr = buffer_pointer(buffer, address);
            m_.op(spv::OpAtomicAnd, u32_, {ptr, u(spv::ScopeDevice), u(0), m_.op(spv::OpNot, u32_, {mask})});
            m_.op(spv::OpAtomicOr, u32_, {ptr, u(spv::ScopeDevice), u(0), value});
        });
        return;
    } else {
        not_translated(in);
    }
    // Packed formats narrower than 32 bits a component: 8 (1), 16 (2), 8_8 (3), 16_16 (5),
    // 10_10_10_2 (8: X the low two bits), 2_10_10_10 (9: X lowest, W the top two bits),
    // 8_8_8_8 (10), 16_16_16_16 (12). Each
    // component is converted by the number format and packed X lowest; components the
    // instruction does not supply are written as 0 (Sea Islands ISA, MUBUF). A store of fewer
    // than 32 bits keeps the rest of its dword (two atomics).
    static const std::map<uint32_t, std::vector<unsigned>> packed_layouts = {
        {1, {8}}, {2, {16}}, {3, {8, 8}}, {5, {16, 16}}, {8, {2, 10, 10, 10}}, {9, {10, 10, 10, 2}}, {10, {8, 8, 8, 8}}, {12, {16, 16, 16, 16}}};
    if (const auto layout = packed_layouts.find(dfmt); layout != packed_layouts.end()) {
        const std::vector<unsigned>& widths = layout->second;
        // Number formats: 0 unorm, 1 snorm, 2 uscaled, 3 sscaled, 4 uint, 5 sint, 7 float (16-bit
        // components only: halves). 6 (snorm_ogl) is a read mapping the ISA gives no store for.
        if (nfmt == 6 || (nfmt == 7 && widths[0] != 16)) {
            not_translated(in, "typed store of format " + std::to_string(dfmt) + "/" + std::to_string(nfmt));
        }
        count = std::min<unsigned>(count, static_cast<unsigned>(widths.size()));
        // A component's bits (not shifted into place). Normalized and scaled values are clamped
        // to the range and rounded to nearest even (the ISA gives no rounding for stores; this is
        // what the 8_8_8_8 path has always done); NaN becomes the low end. Integers keep their
        // low bits.
        auto field = [&](unsigned i) {
            const unsigned b = widths[i];
            const uint32_t mask = u((1u << b) - 1);
            if (i >= count) return u(0);
            if (nfmt == 4 || nfmt == 5) return m_.op(spv::OpBitwiseAnd, u32_, {vdata(i), mask});
            if (nfmt == 7) {
                const uint32_t pair = m_.op(spv::OpCompositeConstruct, v2f_, {to_f(vdata(i)), f(0.0f)});
                return m_.op(spv::OpBitwiseAnd, u32_, {ext(GLSLstd450PackHalf2x16, u32_, {pair}), mask});
            }
            const bool sgn = nfmt == 1 || nfmt == 3, norm = nfmt <= 1;
            const float top = sgn ? static_cast<float>((1u << (b - 1)) - 1) : static_cast<float>((1u << b) - 1);
            const float lo = sgn ? (norm ? -1.0f : -top - 1.0f) : 0.0f, hi = norm ? 1.0f : top;
            uint32_t x = ext(GLSLstd450NClamp, f32_, {to_f(vdata(i)), f(lo), f(hi)});
            if (norm) x = m_.op(spv::OpFMul, f32_, {x, f(top)});
            const uint32_t r = ext(GLSLstd450RoundEven, f32_, {x});
            return m_.op(spv::OpBitwiseAnd, u32_, {to_u(m_.op(spv::OpConvertFToS, i32_, {r})), mask});
        };
        unsigned total = 0;
        for (const unsigned b : widths) total += b;
        if_active([&] {
            std::vector<uint32_t> words((total + 31) / 32, u(0));
            for (unsigned i = 0, at = 0; i < widths.size(); at += widths[i++]) {
                const uint32_t v = field(i);
                words[at / 32] = m_.op(spv::OpBitwiseOr, u32_, {words[at / 32], at % 32 == 0 ? v : m_.op(spv::OpShiftLeftLogical, u32_, {v, u(at % 32)})});
            }
            if (total < 32) {
                const uint32_t shift = m_.op(spv::OpShiftLeftLogical, u32_, {m_.op(spv::OpBitwiseAnd, u32_, {address, u(3)}), u(3)});
                const uint32_t ptr = buffer_pointer(buffer, address);
                m_.op(spv::OpAtomicAnd, u32_, {ptr, u(spv::ScopeDevice), u(0), m_.op(spv::OpNot, u32_, {m_.op(spv::OpShiftLeftLogical, u32_, {u((1u << total) - 1), shift})})});
                m_.op(spv::OpAtomicOr, u32_, {ptr, u(spv::ScopeDevice), u(0), m_.op(spv::OpShiftLeftLogical, u32_, {words[0], shift})});
                return;
            }
            for (std::size_t k = 0; k < words.size(); ++k) {
                m_.op_void(spv::OpStore, {buffer_pointer(buffer, m_.op(spv::OpIAdd, u32_, {address, u(4 * static_cast<uint32_t>(k))})), words[k]});
            }
        });
        return;
    }
    if ((dfmt == 6 || dfmt == 7) && nfmt == 7) {
        // 10_11_11 / 11_11_10 float: three small unsigned floats (5-bit exponent, 6- or 5-bit
        // mantissa, no sign) in one dword, X lowest. Formats are named from the top component
        // down: 10_11_11 has X and Y 11 bits, Z 10; 11_11_10 has X 10 bits, Y and Z 11.
        // Negative and NaN inputs give 0, values past the largest finite one that largest.
        const unsigned widths[2][3] = {{11, 11, 10}, {10, 11, 11}};
        const unsigned* bits = widths[dfmt - 6];
        auto small_float = [&](unsigned i) {
            if (i >= count) return u(0);
            const unsigned mant = bits[i] - 5;
            const float largest = (2.0f - std::ldexp(1.0f, -static_cast<int>(mant))) * 32768.0f;
            const uint32_t x = ext(GLSLstd450NClamp, f32_, {to_f(vdata(i)), f(0.0f), f(largest)});
            const uint32_t xb = to_u(x);
            const uint32_t exponent = m_.op(spv::OpShiftRightLogical, u32_, {xb, u(23)});  // (no sign: x >= 0)
            // Normal: rebias 127 -> 15 and round the mantissa to nearest (a carry moves into the
            // exponent, as it should).
            const uint32_t rebased = m_.op(spv::OpBitwiseOr, u32_, {m_.op(spv::OpShiftLeftLogical, u32_, {m_.op(spv::OpISub, u32_, {exponent, u(112)}), u(23)}),
                                                                   m_.op(spv::OpBitwiseAnd, u32_, {xb, u(0x7FFFFFu)})});
            const uint32_t normal = m_.op(spv::OpShiftRightLogical, u32_, {m_.op(spv::OpIAdd, u32_, {rebased, u(1u << (22 - mant))}), u(23 - mant)});
            // Below 2^-14: a denormal, the value in units of 2^-(14 + mant).
            const uint32_t denormal = m_.op(spv::OpConvertFToU, u32_, {ext(GLSLstd450RoundEven, f32_, {m_.op(spv::OpFMul, f32_, {x, f(std::ldexp(1.0f, 14 + static_cast<int>(mant)))})})});
            return select(m_.op(spv::OpUGreaterThan, bool_, {exponent, u(112)}), normal, denormal, u32_);
        };
        if_active([&] {
            const uint32_t word = m_.op(spv::OpBitwiseOr, u32_, {small_float(0), m_.op(spv::OpBitwiseOr, u32_, {
                m_.op(spv::OpShiftLeftLogical, u32_, {small_float(1), u(bits[0])}), m_.op(spv::OpShiftLeftLogical, u32_, {small_float(2), u(bits[0] + bits[1])})})});
            m_.op_void(spv::OpStore, {buffer_pointer(buffer, address), word});
        });
        return;
    }
    if (dfmt != 0) {
        // Typed stores: 32-bit components (formats 32, 32_32, 32_32_32, 32_32_32_32) as raw
        // dwords for uint, sint and float.
        const unsigned comps = dfmt == 4 ? 1 : dfmt == 11 ? 2 : dfmt == 13 ? 3 : dfmt == 14 ? 4 : 0;
        if (comps == 0 || (nfmt != 4 && nfmt != 5 && nfmt != 7)) {
            not_translated(in, "typed store of format " + std::to_string(dfmt) + "/" + std::to_string(nfmt));
        }
        count = std::min(count, comps);
    }
    if_active([&] {
        for (unsigned i = 0; i < count; ++i) {
            m_.op_void(spv::OpStore, {buffer_pointer(buffer, m_.op(spv::OpIAdd, u32_, {address, u(4 * i)})), vdata(i)});
        }
    });
}

uint32_t Translator::tess_storage(ShaderBinding::Kind kind, const char* name) {
    if (const auto it = tess_vars_.find(kind); it != tess_vars_.end()) return it->second;
    if (runtime_array_ == 0) {
        runtime_array_ = m_.type_runtime_array(u32_);
        m_.decorate(runtime_array_, spv::DecorationArrayStride, {4});
    }
    const uint32_t block = m_.type_struct({runtime_array_});
    m_.decorate(block, spv::DecorationBlock);
    m_.member_decorate(block, 0, spv::DecorationOffset, {0});
    const uint32_t var = m_.variable(m_.type_pointer(spv::StorageClassStorageBuffer, block), spv::StorageClassStorageBuffer);
    const uint32_t binding = next_binding_++;
    m_.decorate(var, spv::DecorationDescriptorSet, {opt_.descriptor_set});
    m_.decorate(var, spv::DecorationBinding, {binding});
    m_.name(var, name);
    ShaderBinding b{kind, binding, 0, {}};
    b.read = true;
    b.written = kind != ShaderBinding::Kind::Indices;
    out_.bindings.push_back(b);
    if (b.written) out_.writes_memory = true;
    tess_vars_.emplace(kind, var);
    return var;
}

// Local and Hull (compute shaders, one invocation per input / output control point of the
// workgroup's HS threadgroup): the registers the hardware fills (docs/gpu.md, "Tessellation").
void Translator::tess_entry(const Instruction& first, uint32_t group, uint32_t local) {
    lds_base_ = m_.op(spv::OpIMul, u32_, {group, u(opt_.lds_bytes / 4)});
    if (opt_.tess == TranslateOptions::Tess::Local) {
        // v0 the vertex index (the draw's index for this control point), v1 the control point's
        // place in the threadgroup, v2 (and v3) the instance: 0.
        const uint32_t global = m_.op(spv::OpIAdd, u32_, {m_.op(spv::OpIMul, u32_, {group, u(opt_.patches * opt_.input_cp)}), local});
        const uint32_t indices = tess_storage(ShaderBinding::Kind::Indices, "indices");
        write_vgpr(0, load_dword(indices, m_.op(spv::OpShiftLeftLogical, u32_, {global, u(2)})));
        write_vgpr(1, local);
        write_vgpr(2, u(0));
        write_vgpr(3, u(0));
        return;
    }
    // Hull: v0 the patch id, v1 the patch's place in the threadgroup [7:0] and the output
    // control point [12:8]; after the user SGPRs, the threadgroup's tess factor offset (patch p
    // of the draw at p * 4 * factors_per_patch bytes: no control word).
    const uint32_t p = m_.op(spv::OpUDiv, u32_, {local, u(opt_.output_cp)}), c = m_.op(spv::OpUMod, u32_, {local, u(opt_.output_cp)});
    const uint32_t first_patch = m_.op(spv::OpIMul, u32_, {group, u(opt_.patches)});
    write_vgpr(0, m_.op(spv::OpIAdd, u32_, {first_patch, p}));
    write_vgpr(1, m_.op(spv::OpBitwiseOr, u32_, {p, m_.op(spv::OpShiftLeftLogical, u32_, {c, u(8)})}));
    tf_sgpr_ = opt_.user_sgprs;
    m_.op_void(spv::OpStore, {sgpr_var(first, tf_sgpr_), m_.op(spv::OpIMul, u32_, {first_patch, u(4 * factors_per_patch(opt_.tf_param))})});
    sources_[tf_sgpr_] = std::nullopt;
}

// The domain shader as a tessellation evaluation shader: v0, v1 the domain point (u, v), v2 the
// patch's place in its HS threadgroup, v3 the patch id.
void Translator::domain_entry(const Instruction& first) {
    (void)first;
    const uint32_t v3f = m_.type_vector(f32_, 3);
    const uint32_t coord = m_.variable(m_.type_pointer(spv::StorageClassInput, v3f), spv::StorageClassInput);
    m_.decorate(coord, spv::DecorationBuiltIn, {spv::BuiltInTessCoord});
    interface_.push_back(coord);
    const uint32_t primitive = m_.variable(m_.type_pointer(spv::StorageClassInput, i32_), spv::StorageClassInput);
    m_.decorate(primitive, spv::DecorationBuiltIn, {spv::BuiltInPrimitiveId});
    interface_.push_back(primitive);
    const uint32_t tc = m_.op(spv::OpLoad, v3f, {coord});
    const uint32_t id = to_u(m_.op(spv::OpLoad, i32_, {primitive}));
    write_vgpr(0, to_u(m_.op(spv::OpCompositeExtract, f32_, {tc, 0})));
    write_vgpr(1, to_u(m_.op(spv::OpCompositeExtract, f32_, {tc, 1})));
    write_vgpr(2, m_.op(spv::OpUMod, u32_, {id, u(opt_.patches)}));
    write_vgpr(3, id);
    lds_base_ = m_.op(spv::OpIMul, u32_, {m_.op(spv::OpUDiv, u32_, {id, u(opt_.patches)}), u(opt_.lds_bytes / 4)});
}

uint32_t Translator::gds_var() {
    if (gds_ == 0) {
        if (runtime_array_ == 0) {
            runtime_array_ = m_.type_runtime_array(u32_);
            m_.decorate(runtime_array_, spv::DecorationArrayStride, {4});
        }
        const uint32_t block = m_.type_struct({runtime_array_});
        m_.decorate(block, spv::DecorationBlock);
        m_.member_decorate(block, 0, spv::DecorationOffset, {0});
        gds_ = m_.variable(m_.type_pointer(spv::StorageClassStorageBuffer, block), spv::StorageClassStorageBuffer);
        const uint32_t binding = next_binding_++;
        m_.decorate(gds_, spv::DecorationDescriptorSet, {opt_.descriptor_set});
        m_.decorate(gds_, spv::DecorationBinding, {binding});
        m_.name(gds_, "gds");
        out_.bindings.push_back({ShaderBinding::Kind::Gds, binding, 0, {}});
    }
    return gds_;
}

void Translator::append(const Instruction& in, bool consume) {
    // DS_APPEND / DS_CONSUME: the counter at M0.base [15:0] + offset (GDS or LDS) goes up or
    // down by the number of active lanes, and every lane gets the value before. One lane (the
    // first active one) updates it; the others read its result. Waves are this GPU's
    // subgroups, so a GCN wave may count as two.
    if (!dynamic_) not_translated(in, "append counters need lane masks");
    const uint32_t lo = load_reg(op::kExecLo, "exec_lo"), hi = load_reg(op::kExecHi, "exec_hi");
    const uint32_t count = m_.op(spv::OpIAdd, u32_, {m_.op(spv::OpBitCount, u32_, {lo}), m_.op(spv::OpBitCount, u32_, {hi})});
    const uint32_t first = select(m_.op(spv::OpINotEqual, bool_, {lo, u(0)}), ext(GLSLstd450FindILsb, u32_, {lo}),
                                  m_.op(spv::OpIAdd, u32_, {ext(GLSLstd450FindILsb, u32_, {hi}), u(32)}), u32_);
    const uint32_t address = m_.op(spv::OpIAdd, u32_, {m_.op(spv::OpBitwiseAnd, u32_, {read(in, op::kM0), u(0xFFFFu)}), u(in.offset)});
    const uint32_t result = m_.local_variable(m_.type_pointer(spv::StorageClassFunction, u32_));
    m_.op_void(spv::OpStore, {result, u(0)});
    const uint32_t elected = m_.op(spv::OpIEqual, bool_, {lane(), first});
    const uint32_t then = m_.id(), merge = m_.id();
    m_.op_void(spv::OpSelectionMerge, {merge, spv::SelectionControlMaskNone});
    m_.op_void(spv::OpBranchConditional, {elected, then, merge});
    m_.block(then);
    uint32_t ptr;
    if (in.flags & kFlagGds) {
        const uint32_t index = m_.op(spv::OpShiftRightLogical, u32_, {address, u(2)});
        ptr = m_.op(spv::OpAccessChain, m_.type_pointer(spv::StorageClassStorageBuffer, u32_), {gds_var(), u(0), index});
    } else {
        ptr = lds_pointer(address);
    }
    const uint32_t scope = u(in.flags & kFlagGds ? spv::ScopeDevice : spv::ScopeWorkgroup);
    m_.op_void(spv::OpStore, {result, m_.op(consume ? spv::OpAtomicISub : spv::OpAtomicIAdd, u32_, {ptr, scope, u(0), count})});
    m_.op_void(spv::OpBranch, {merge});
    m_.block(merge);
    const uint32_t old = shuffle(m_.op(spv::OpLoad, u32_, {result}), first);
    write_vgpr(in.dst, old);
}

uint32_t Translator::lds_pointer(uint32_t byte_address) {
    if (opt_.tess != TranslateOptions::Tess::None) {
        // A tessellated draw's LS, HS and domain shader share their threadgroup's LDS: its slice
        // of the Lds buffer (TranslateOptions::tess).
        if (lds_base_ == 0) throw std::runtime_error("GCN translate: LDS access before the tessellation registers are set");
        const uint32_t buffer = tess_storage(ShaderBinding::Kind::Lds, "lds");
        const uint32_t index = m_.op(spv::OpIAdd, u32_, {lds_base_, m_.op(spv::OpShiftRightLogical, u32_, {byte_address, u(2)})});
        return m_.op(spv::OpAccessChain, m_.type_pointer(spv::StorageClassStorageBuffer, u32_), {buffer, u(0), index});
    }
    if (opt_.kind != ShaderKind::Compute) {
        // A wave of a vertex or pixel shader has LDS too, and compilers spill registers there
        // when a large shader runs out of them: every lane to a slot of its own, at its number
        // times four plus the slot's offset (the test title's skin shader: three slots). A
        // lane is an invocation here, with memory of its own: what one lane stores another
        // cannot load, which spills never ask for. The array holds the largest offset in the
        // program on top of 64 lanes' slots; an address past it is held to the last dword.
        if (lds_own_dwords_ == 0) throw std::runtime_error("GCN translate: LDS access without LDS");
        if (lds_ == 0) {
            const uint32_t array = m_.type_array(u32_, lds_own_dwords_);
            lds_ = m_.variable(m_.type_pointer(spv::StorageClassPrivate, array), spv::StorageClassPrivate);
            m_.name(lds_, "lds_own");
        }
        const uint32_t index = ext(GLSLstd450UMin, u32_, {m_.op(spv::OpShiftRightLogical, u32_, {byte_address, u(2)}), u(lds_own_dwords_ - 1)});
        return m_.op(spv::OpAccessChain, m_.type_pointer(spv::StorageClassPrivate, u32_), {lds_, index});
    }
    if (lds_ == 0) {
        // LDS_SIZE [23:15] in 128-dword units.
        const uint32_t dwords = ((opt_.compute_rsrc2 >> 15) & 0x1FFu) * 128;
        if (dwords == 0) throw std::runtime_error("GCN translate: LDS access without LDS");
        const uint32_t array = m_.type_array(u32_, dwords);
        lds_ = m_.variable(m_.type_pointer(spv::StorageClassWorkgroup, array), spv::StorageClassWorkgroup);
        m_.name(lds_, "lds");  // (SPIR-V 1.3 interfaces list only Input / Output variables)
    }
    const uint32_t index = m_.op(spv::OpShiftRightLogical, u32_, {byte_address, u(2)});
    return m_.op(spv::OpAccessChain, m_.type_pointer(spv::StorageClassWorkgroup, u32_), {lds_, index});
}

void Translator::lds(const Instruction& in, const std::string& name) {
    // DS: LDS at ADDR + offset (bytes). WRITE2 / READ2 take two 8-bit offsets in dwords (ST64:
    // in 64-dword steps). Writes and atomics happen for active lanes only.
    if (name == "DS_APPEND" || name == "DS_CONSUME") {
        if ((in.flags & kFlagGds) == 0 && opt_.kind != ShaderKind::Compute) not_translated(in, "LDS counters outside compute");
        return append(in, name == "DS_CONSUME");
    }
    if (name == "DS_SWIZZLE_B32") {
        // ADDR's value from another lane, no LDS access. OFFSET[15] set: quad permute, lane
        // (l & ~3) | OFFSET[2(l & 3)+1 : 2(l & 3)]; clear: within 32 lanes, source
        // ((l & AND) | OR) ^ XOR with AND [4:0], OR [9:5], XOR [14:10].
        if (!dynamic_) not_translated(in, "lane swizzles need lane masks");
        const uint32_t l = lane();
        uint32_t src;
        if (in.offset & 0x8000u) {
            const uint32_t pos = m_.op(spv::OpBitwiseAnd, u32_, {l, u(3)});
            const uint32_t sel = m_.op(spv::OpBitFieldUExtract, u32_, {u(in.offset & 0xFFu), m_.op(spv::OpShiftLeftLogical, u32_, {pos, u(1)}), u(2)});
            src = m_.op(spv::OpBitwiseOr, u32_, {m_.op(spv::OpBitwiseAnd, u32_, {l, u(~3u)}), sel});
        } else {
            const uint32_t and_mask = in.offset & 0x1Fu, or_mask = (in.offset >> 5) & 0x1Fu, xor_mask = (in.offset >> 10) & 0x1Fu;
            const uint32_t low = m_.op(spv::OpBitwiseXor, u32_, {m_.op(spv::OpBitwiseOr, u32_, {m_.op(spv::OpBitwiseAnd, u32_, {l, u(and_mask)}), u(or_mask)}), u(xor_mask)});
            src = m_.op(spv::OpBitwiseOr, u32_, {m_.op(spv::OpBitwiseAnd, u32_, {l, u(~31u)}), m_.op(spv::OpBitwiseAnd, u32_, {low, u(31)})});
        }
        const uint32_t v = shuffle(m_.op(spv::OpLoad, u32_, {vgpr_var(in.vaddr)}), src);
        return write_vgpr(in.dst, v);  // (the value comes in the ADDR field)
    }
    if (in.flags & kFlagGds) not_translated(in, "GDS");
    const uint32_t addr = m_.op(spv::OpLoad, u32_, {vgpr_var(in.vaddr)});
    auto at = [&](uint32_t bytes) { return m_.op(spv::OpIAdd, u32_, {addr, u(bytes)}); };
    auto data = [&](uint32_t reg) { return m_.op(spv::OpLoad, u32_, {vgpr_var(reg)}); };
    const uint32_t off0 = in.offset & 0xFFu, off1 = (in.offset >> 8) & 0xFFu;
    if (name == "DS_NOP") return;
    if (name == "DS_READ_B32") return write_vgpr(in.dst, m_.op(spv::OpLoad, u32_, {lds_pointer(at(in.offset))}));
    if (name == "DS_READ_B64") {
        const uint32_t a = m_.op(spv::OpLoad, u32_, {lds_pointer(at(in.offset))});
        const uint32_t b = m_.op(spv::OpLoad, u32_, {lds_pointer(at(in.offset + 4))});
        write_vgpr(in.dst, a);
        write_vgpr(in.dst + 1u, b);
        return;
    }
    if (name == "DS_READ2_B32" || name == "DS_READ2ST64_B32") {
        const uint32_t unit = name == "DS_READ2_B32" ? 4 : 256;
        const uint32_t a = m_.op(spv::OpLoad, u32_, {lds_pointer(at(off0 * unit))});
        const uint32_t b = m_.op(spv::OpLoad, u32_, {lds_pointer(at(off1 * unit))});
        write_vgpr(in.dst, a);
        write_vgpr(in.dst + 1u, b);
        return;
    }
    if (name == "DS_READ2_B64" || name == "DS_READ2ST64_B64") {
        const uint32_t unit = name == "DS_READ2_B64" ? 8 : 512;
        uint32_t v[4];
        for (uint32_t k = 0; k < 4; ++k) v[k] = m_.op(spv::OpLoad, u32_, {lds_pointer(at((k < 2 ? off0 : off1) * unit + 4 * (k & 1)))});
        for (uint32_t k = 0; k < 4; ++k) write_vgpr(in.dst + k, v[k]);
        return;
    }
    if (name == "DS_READ_U8" || name == "DS_READ_I8" || name == "DS_READ_U16" || name == "DS_READ_I16") {
        const uint32_t bits = name.find("8") != std::string::npos ? 8 : 16;
        const uint32_t a = at(in.offset);
        const uint32_t word = m_.op(spv::OpLoad, u32_, {lds_pointer(a)});
        const uint32_t shift = m_.op(spv::OpShiftLeftLogical, u32_, {m_.op(spv::OpBitwiseAnd, u32_, {a, u(3)}), u(3)});
        const bool sign = name[8] == 'I';
        const uint32_t v = sign ? to_u(m_.op(spv::OpBitFieldSExtract, i32_, {to_i(word), shift, u(bits)}))
                                : m_.op(spv::OpBitFieldUExtract, u32_, {word, shift, u(bits)});
        return write_vgpr(in.dst, v);
    }
    if (name == "DS_WRITE_B32" || name == "DS_WRITE_B64" || name == "DS_WRITE2_B32" || name == "DS_WRITE2ST64_B32" ||
        name == "DS_WRITE2_B64" || name == "DS_WRITE2ST64_B64" || name == "DS_WRITE_B8" || name == "DS_WRITE_B16") {
        if_active([&] {
            auto store = [&](uint32_t bytes, uint32_t value) { m_.op_void(spv::OpStore, {lds_pointer(at(bytes)), value}); };
            if (name == "DS_WRITE_B32") {
                store(in.offset, data(in.vdata));
            } else if (name == "DS_WRITE_B64") {
                store(in.offset, data(in.vdata));
                store(in.offset + 4, data(in.vdata + 1u));
            } else if (name == "DS_WRITE2_B32" || name == "DS_WRITE2ST64_B32") {
                const uint32_t unit = name == "DS_WRITE2_B32" ? 4 : 256;
                store(off0 * unit, data(in.vdata));
                store(off1 * unit, data(in.data1));
            } else if (name == "DS_WRITE2_B64" || name == "DS_WRITE2ST64_B64") {
                const uint32_t unit = name == "DS_WRITE2_B64" ? 8 : 512;
                store(off0 * unit, data(in.vdata));
                store(off0 * unit + 4, data(in.vdata + 1u));
                store(off1 * unit, data(in.data1));
                store(off1 * unit + 4, data(in.data1 + 1u));
            } else {  // a byte or half: two atomics keep the rest of the dword
                const uint32_t bits = name == "DS_WRITE_B8" ? 8 : 16;
                const uint32_t a = at(in.offset);
                const uint32_t shift = m_.op(spv::OpShiftLeftLogical, u32_, {m_.op(spv::OpBitwiseAnd, u32_, {a, u(3)}), u(3)});
                const uint32_t mask = m_.op(spv::OpShiftLeftLogical, u32_, {u((1u << bits) - 1), shift});
                const uint32_t value = m_.op(spv::OpShiftLeftLogical, u32_, {m_.op(spv::OpBitwiseAnd, u32_, {data(in.vdata), u((1u << bits) - 1)}), shift});
                const uint32_t ptr = lds_pointer(a);
                m_.op(spv::OpAtomicAnd, u32_, {ptr, u(spv::ScopeWorkgroup), u(0), m_.op(spv::OpNot, u32_, {mask})});
                m_.op(spv::OpAtomicOr, u32_, {ptr, u(spv::ScopeWorkgroup), u(0), value});
            }
        });
        return;
    }
    // Atomics: DS_<op>_U32 and DS_<op>_RTN_U32 (the value before into VDST).
    std::string op = name.substr(3);
    const bool rtn = op.find("_RTN_") != std::string::npos;
    if (rtn) op.erase(op.find("_RTN_"), 4);
    static const std::map<std::string, spv::Op> ops = {
        {"ADD_U32", spv::OpAtomicIAdd}, {"SUB_U32", spv::OpAtomicISub}, {"MIN_I32", spv::OpAtomicSMin},
        {"MAX_I32", spv::OpAtomicSMax}, {"MIN_U32", spv::OpAtomicUMin}, {"MAX_U32", spv::OpAtomicUMax},
        {"AND_B32", spv::OpAtomicAnd}, {"OR_B32", spv::OpAtomicOr}, {"XOR_B32", spv::OpAtomicXor},
        {"WRXCHG_B32", spv::OpAtomicExchange}};
    const auto it = ops.find(op);
    if (it == ops.end() && op != "CMPST_B32") not_translated(in);
    if_active([&] {
        const uint32_t ptr = lds_pointer(at(in.offset));
        const uint32_t scope = u(spv::ScopeWorkgroup), sem = u(0);
        // CMPST: MEM = (MEM == DATA0) ? DATA1 : MEM.
        const uint32_t old = op == "CMPST_B32" ? m_.op(spv::OpAtomicCompareExchange, u32_, {ptr, scope, sem, sem, data(in.data1), data(in.vdata)})
                                               : m_.op(it->second, u32_, {ptr, scope, sem, data(in.vdata)});
        if (rtn) {
            forget_lanes(in.dst);
            m_.op_void(spv::OpStore, {vgpr_var(in.dst), old});
        }
    });
}

void Translator::export_(const Instruction& in) {
    const unsigned target = in.exp_target;
    if (dynamic_ && opt_.kind == ShaderKind::Pixel && in.exp_vm && (target <= 7 || target == 9)) kill_inactive();
    if (target == 9) return;  // null export: no colour output
    uint32_t c[4];
    auto vg = [&](unsigned r) { return m_.op(spv::OpLoad, u32_, {vgpr_var(r)}); };
    if (in.exp_compr) {
        // Two registers, each holding two packed 16-bit values: half floats, or what the
        // target's SPI_SHADER_COL_FORMAT says (normalized integers, as V_CVT_PKNORM_* packs).
        using Packed = TranslateOptions::Packed;
        const Packed packed = opt_.kind == ShaderKind::Pixel && target <= 7 ? opt_.mrt_packed[target] : Packed::Half;
        if (packed == Packed::Uint || packed == Packed::Sint) not_translated(in, "compressed export of 16-bit integers");
        const GLSLstd450 unpack = packed == Packed::Unorm   ? GLSLstd450UnpackUnorm2x16
                                  : packed == Packed::Snorm ? GLSLstd450UnpackSnorm2x16
                                                            : GLSLstd450UnpackHalf2x16;
        for (unsigned pair = 0; pair < 2; ++pair) {
            const bool enabled = ((in.exp_en >> (2 * pair)) & 3u) != 0;
            const uint32_t halves = enabled ? ext(unpack, v2f_, {vg(in.exp_src[pair])})
                                            : m_.constant_composite(v2f_, {f(0.0f), f(0.0f)});
            c[2 * pair] = m_.op(spv::OpCompositeExtract, f32_, {halves, 0});
            c[2 * pair + 1] = m_.op(spv::OpCompositeExtract, f32_, {halves, 1});
        }
    } else {
        for (unsigned i = 0; i < 4; ++i) c[i] = (in.exp_en >> i) & 1u ? to_f(vg(in.exp_src[i])) : f(0.0f);
    }
    if (opt_.kind == ShaderKind::Pixel && target == 8) {
        // MRTZ: R is the depth (G stencil and B the sample mask are not used yet).
        if ((in.exp_en & 1u) == 0 || in.exp_compr) return;
        if (frag_depth_ == 0) {
            frag_depth_ = m_.variable(m_.type_pointer(spv::StorageClassOutput, f32_), spv::StorageClassOutput);
            m_.decorate(frag_depth_, spv::DecorationBuiltIn, {spv::BuiltInFragDepth});
            interface_.push_back(frag_depth_);
        }
        uint32_t depth = c[0];
        if (dynamic_) depth = select(active(), depth, m_.op(spv::OpLoad, f32_, {frag_depth_}), f32_);
        m_.op_void(spv::OpStore, {frag_depth_, depth});
        return;
    }
    if (probe_.on && opt_.kind == ShaderKind::Pixel && target == probe_.mrt) {
        for (int k = 0; k < 3; ++k) c[k] = to_f(m_.op(spv::OpLoad, u32_, {probe_.vars[k]}));
        c[3] = f(1.0f);
    }
    uint32_t value = m_.op(spv::OpCompositeConstruct, v4f_, {c[0], c[1], c[2], c[3]});
    uint32_t var = 0;
    if (opt_.kind == ShaderKind::Vertex && target == 12) {
        if (position_ == 0) {
            position_ = m_.variable(m_.type_pointer(spv::StorageClassOutput, v4f_), spv::StorageClassOutput);
            m_.decorate(position_, spv::DecorationBuiltIn, {spv::BuiltInPosition});
            m_.decorate(position_, spv::DecorationInvariant);  // see exact_arithmetic in run()
            interface_.push_back(position_);
        }
        var = position_;
    } else if (opt_.kind == ShaderKind::Vertex && target >= 32 && target <= 63) {
        var = output_var(params_, target - 32, "param");
        out_.param_exports |= 1u << (target - 32);
    } else if (opt_.kind == ShaderKind::Pixel && target == 1 && opt_.dual_source) {
        // Target 0's second blend source: location 0, index 1.
        var = output_var(colours_, 1, "mrt");
        if (out_.colour_targets & 2u) not_translated(in, "MRT 1 as a target and as a second blend source");
        out_.dual_source = true;
        if (opt_.mrt_swap[0] == 1) value = m_.op(spv::OpVectorShuffle, v4f_, {value, value, 2, 1, 0, 3});  // as target 0's
    } else if (opt_.kind == ShaderKind::Pixel && target <= 7) {
        var = output_var(colours_, target, "mrt");
        out_.colour_targets |= 1u << target;
        if (opt_.mrt_swap[target] == 1) {  // SWAP_ALT: memory order B G R A for an R G B A export
            value = m_.op(spv::OpVectorShuffle, v4f_, {value, value, 2, 1, 0, 3});
        } else if (opt_.mrt_swap[target] != 0) {
            not_translated(in, "colour swap " + std::to_string(opt_.mrt_swap[target]));
        }
    } else {
        not_translated(in, "export target " + std::to_string(target));
    }
    uint32_t stored = value;
    if (dynamic_) {  // SPIR-V 1.3 selects vectors with a vector of conditions
        const uint32_t a = active();
        const uint32_t all = m_.op(spv::OpCompositeConstruct, m_.type_vector(bool_, 4), {a, a, a, a});
        stored = select(all, value, m_.op(spv::OpLoad, v4f_, {var}), v4f_);
    }
    m_.op_void(spv::OpStore, {var, stored});
}

void Translator::export_setup() {
    const char* e = std::getenv("PS4RL_SHADER_EXPORT");
    if (e == nullptr || opt_.kind == ShaderKind::Compute || opt_.program == 0 || opt_.tess != TranslateOptions::Tess::None) return;
    // <hash>:<pcs>:<regs>[:<step>]
    std::vector<std::string> parts;
    for (std::string s = e;;) {
        const std::size_t c = s.find(':');
        parts.push_back(s.substr(0, c));
        if (c == std::string::npos) break;
        s = s.substr(c + 1);
    }
    if (parts.size() < 3 || std::strtoull(parts[0].c_str(), nullptr, 16) != opt_.program) return;
    auto split = [](const std::string& s, char sep) {
        std::vector<std::string> out;
        std::size_t at = 0;
        for (std::size_t c; (c = s.find(sep, at)) != std::string::npos; at = c + 1) out.push_back(s.substr(at, c - at));
        out.push_back(s.substr(at));
        return out;
    };
    for (const std::string& pc : split(parts[1], '/')) reg_export_.pcs.push_back(static_cast<uint32_t>(std::strtoul(pc.c_str(), nullptr, 10)));
    for (const std::string& r : split(parts[2], ',')) {
        if (r.size() < 2 || (r[0] != 'v' && r[0] != 's')) throw std::runtime_error("PS4RL_SHADER_EXPORT: register '" + r + "' (v<n> or s<n>)");
        reg_export_.regs.emplace_back(r[0] == 'v', static_cast<uint32_t>(std::strtoul(r.c_str() + 1, nullptr, 10)));
    }
    if (parts.size() > 3) reg_export_.step = std::max<uint32_t>(1, static_cast<uint32_t>(std::strtoul(parts[3].c_str(), nullptr, 10)));
    reg_export_.on = true;
    // The buffer: a runtime array of dwords, like the GDS.
    if (runtime_array_ == 0) {
        runtime_array_ = m_.type_runtime_array(u32_);
        m_.decorate(runtime_array_, spv::DecorationArrayStride, {4});
    }
    const uint32_t block = m_.type_struct({runtime_array_});
    m_.decorate(block, spv::DecorationBlock);
    m_.member_decorate(block, 0, spv::DecorationOffset, {0});
    reg_export_.buffer = m_.variable(m_.type_pointer(spv::StorageClassStorageBuffer, block), spv::StorageClassStorageBuffer);
    const uint32_t binding = next_binding_++;
    m_.decorate(reg_export_.buffer, spv::DecorationDescriptorSet, {opt_.descriptor_set});
    m_.decorate(reg_export_.buffer, spv::DecorationBinding, {binding});
    m_.name(reg_export_.buffer, "shader_export");
    out_.bindings.push_back({ShaderBinding::Kind::Export, binding, 0, {}});
    out_.writes_memory = true;
    const uint32_t words = static_cast<uint32_t>(reg_export_.pcs.size() * (1 + reg_export_.regs.size()));
    const uint32_t scratch = static_cast<uint32_t>(kExportRegionBytes / 4 / words) - 1;
    const uint32_t step = u(reg_export_.step);
    reg_export_.base = m_.variable(m_.type_pointer(spv::StorageClassPrivate, u32_), spv::StorageClassPrivate);
    if (opt_.kind == ShaderKind::Vertex) {
        // This vertex's slot: every step-th vertex index (the index value, base vertex added).
        const uint32_t index = to_u(m_.op(spv::OpLoad, i32_, {vertex_index_}));
        const uint32_t slot = m_.op(spv::OpUDiv, u32_, {index, step});
        const uint32_t inside = m_.op(spv::OpLogicalAnd, bool_, {m_.op(spv::OpIEqual, bool_, {m_.op(spv::OpUMod, u32_, {index, step}), u(0)}),
                                                                 m_.op(spv::OpULessThan, bool_, {slot, u(scratch)})});
        m_.op_void(spv::OpStore, {reg_export_.base, m_.op(spv::OpIMul, u32_, {select(inside, slot, u(scratch), u32_), u(words)})});
        return;
    }
    // This pixel's slot.
    const uint32_t coord = m_.op(spv::OpLoad, v4f_, {frag_coord_var()});
    const uint32_t x = m_.op(spv::OpConvertFToU, u32_, {m_.op(spv::OpCompositeExtract, f32_, {coord, 0})});
    const uint32_t y = m_.op(spv::OpConvertFToU, u32_, {m_.op(spv::OpCompositeExtract, f32_, {coord, 1})});
    const uint32_t on_grid = m_.op(spv::OpLogicalAnd, bool_, {m_.op(spv::OpIEqual, bool_, {m_.op(spv::OpUMod, u32_, {x, step}), u(0)}),
                                                             m_.op(spv::OpIEqual, bool_, {m_.op(spv::OpUMod, u32_, {y, step}), u(0)})});
    const uint32_t slot = m_.op(spv::OpIAdd, u32_, {m_.op(spv::OpIMul, u32_, {m_.op(spv::OpUDiv, u32_, {y, step}), u(kExportGridWidth / reg_export_.step)}),
                                                    m_.op(spv::OpUDiv, u32_, {x, step})});
    const uint32_t inside = m_.op(spv::OpLogicalAnd, bool_, {on_grid, m_.op(spv::OpULessThan, bool_, {slot, u(scratch)})});
    m_.op_void(spv::OpStore, {reg_export_.base, m_.op(spv::OpIMul, u32_, {select(inside, slot, u(scratch), u32_), u(words)})});
}

void Translator::export_at(uint32_t dword) {
    if (!reg_export_.on) return;
    const uint32_t per = static_cast<uint32_t>(1 + reg_export_.regs.size());
    const uint32_t ptr_type = m_.type_pointer(spv::StorageClassStorageBuffer, u32_);
    for (std::size_t p = 0; p < reg_export_.pcs.size(); ++p) {
        if (reg_export_.pcs[p] != dword) continue;
        const uint32_t base = m_.op(spv::OpIAdd, u32_, {m_.op(spv::OpLoad, u32_, {reg_export_.base}), u(static_cast<uint32_t>(p) * per)});
        auto store = [&](uint32_t k, uint32_t value) {
            const uint32_t at = m_.op(spv::OpIAdd, u32_, {base, u(k)});
            m_.op_void(spv::OpStore, {m_.op(spv::OpAccessChain, ptr_type, {reg_export_.buffer, u(0), at}), value});
        };
        // (Programs without a lane variable keep EXEC whole: every lane is active.)
        store(0, lanes_alone() || lane_var_ != 0 ? select(active(), u(1), u(0), u32_) : u(1));
        for (std::size_t k = 0; k < reg_export_.regs.size(); ++k) {
            const auto [vector, index] = reg_export_.regs[k];
            const uint32_t var = vector ? vgpr_var(index) : reg_var(sgprs_, index, "s" + std::to_string(index));
            store(static_cast<uint32_t>(k + 1), m_.op(spv::OpLoad, u32_, {var}));
        }
    }
}

void Translator::probe_at(uint32_t dword) {
    export_at(dword);
    if (!probe_.on || dword != probe_.pc) return;
    for (int k = 0; k < 3; ++k) m_.op_void(spv::OpStore, {probe_.vars[k], m_.op(spv::OpLoad, u32_, {vgpr_var(probe_.regs[k])})});
}

bool Translator::step(const Instruction& in) {
    const std::string name = in.name;
    switch (in.format) {
        case Format::SOPP:
            if (name == "S_ENDPGM") return true;
            if (name == "S_BARRIER") {
                // All waves of the workgroup, with LDS and buffer writes before it visible.
                if (opt_.kind != ShaderKind::Compute) not_translated(in, "a barrier outside a compute shader");
                workgroup_barrier();
                return false;
            }
            if (name.rfind("S_CBRANCH", 0) == 0 || name == "S_BRANCH") not_translated(in, "a branch inside the fetch shader");
            scalar(in);
            return false;
        case Format::SOP1:
            if (name == "S_SWAPPC_B64") {
                // A call: on the PS4 only vertex shaders make one, to their fetch shader, which
                // loads the vertex attributes and returns with S_SETPC_B64. It is inlined.
                if (in_fetch_) not_translated(in, "a call inside the fetch shader");
                if (opt_.fetch_program == nullptr) not_translated(in, "fetch shader not supplied");
                in_fetch_ = true;
                bool returned = false;
                for (const Instruction& f : *opt_.fetch_program) {
                    if (std::string(f.name) == "S_SETPC_B64") {
                        returned = true;
                        break;
                    }
                    if (step(f)) not_translated(f, "S_ENDPGM inside the fetch shader");
                }
                in_fetch_ = false;
                if (!returned) not_translated(in, "fetch shader without S_SETPC_B64");
                write_sgpr(in, in.dst, u(0));  // the return address: not meaningful here
                write_sgpr(in, in.dst + 1u, u(0));
                return false;
            }
            scalar(in);
            return false;
        case Format::SOP2:
        case Format::SOPK:
        case Format::SOPC: scalar(in); return false;
        case Format::SMRD: smrd(in); return false;
        case Format::VOP1:
        case Format::VOP2:
        case Format::VOP3: vector_alu(in, name); return false;
        case Format::VOPC: compare(in); return false;
        case Format::VINTRP: interp(in); return false;
        case Format::MUBUF:
        case Format::MTBUF:
            // L1 cache invalidations: every access here goes to memory.
            if (name == "BUFFER_WBINVL1" || name == "BUFFER_WBINVL1_VOL") return false;
            buffer_load(in, name);
            return false;
        case Format::DS:
            lds(in, name);
            if (wave_emu_) workgroup_barrier();  // the wave's lanes see each other's LDS accesses in order
            return false;
        case Format::MIMG: image(in, name); return false;
        case Format::EXP: export_(in); return false;
        default: not_translated(in);
    }
}

void Translator::emit_blocks(const std::vector<Instruction>& program) {
    // Branches are wave-uniform (SCC, VCCZ, EXECZ...), so the program becomes basic blocks run
    // by a dispatch loop: loop { switch (pc) { case block: ...; pc = next } } until pc = END.
    // This is structured for any branch pattern; recognising if / loop shapes is an
    // optimisation for later.
    const std::size_t n = program.size();
    std::vector<uint32_t> pos(n + 1, 0);
    for (std::size_t i = 0; i < n; ++i) pos[i + 1] = pos[i] + program[i].size;
    auto index_at = [&](int64_t dword, const Instruction& from) -> std::size_t {
        const auto it = std::lower_bound(pos.begin(), pos.begin() + static_cast<long>(n), static_cast<uint32_t>(dword));
        if (dword < 0 || it == pos.begin() + static_cast<long>(n) || *it != static_cast<uint32_t>(dword)) {
            not_translated(from, "branch target outside the program");
        }
        return static_cast<std::size_t>(it - pos.begin());
    };
    auto is_branch = [&](const Instruction& in) {
        const std::string nm = in.name;
        return in.format == Format::SOPP && (nm == "S_BRANCH" || nm.rfind("S_CBRANCH", 0) == 0);
    };
    std::set<std::size_t> leaders{0};
    std::vector<std::size_t> target(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        const Instruction& in = program[i];
        if (is_branch(in)) {
            target[i] = index_at(static_cast<int64_t>(pos[i]) + 1 + in.simm16, in);
            leaders.insert(target[i]);
            if (i + 1 < n) leaders.insert(i + 1);
        } else if (std::strcmp(in.name, "S_ENDPGM") == 0 && i + 1 < n) {
            leaders.insert(i + 1);
        }
    }
    const std::vector<std::size_t> starts(leaders.begin(), leaders.end());
    std::map<std::size_t, uint32_t> block_of;
    for (std::size_t b = 0; b < starts.size(); ++b) block_of[starts[b]] = static_cast<uint32_t>(b);
    const uint32_t end = static_cast<uint32_t>(starts.size());

    const uint32_t pc = m_.local_variable(m_.type_pointer(spv::StorageClassFunction, u32_));
    m_.op_void(spv::OpStore, {pc, u(0)});
    // Blocks run, capped: a program whose loop never ends here stops after kMaxBlocks instead
    // of hanging the GPU (device lost). Loops can end only through data: the test title's
    // tiled lighting walks a per-tile light list (written by a compute pass) to its 0xFFFF end,
    // so a list never written loops to the cap. 8192 blocks is far above any real per-pixel
    // loop seen so far (128 lights a tile).
    constexpr uint32_t kMaxBlocks = 1u << 13;
    const uint32_t runs = m_.local_variable(m_.type_pointer(spv::StorageClassFunction, u32_));
    m_.op_void(spv::OpStore, {runs, u(0)});
    const uint32_t header = m_.id(), body = m_.id(), cont = m_.id(), merge = m_.id(), sw_merge = m_.id();
    std::vector<uint32_t> labels(starts.size());
    for (auto& l : labels) l = m_.id();
    m_.op_void(spv::OpBranch, {header});
    m_.block(header);
    m_.op_void(spv::OpLoopMerge, {merge, cont, spv::LoopControlMaskNone});
    m_.op_void(spv::OpBranch, {body});
    m_.block(body);
    std::vector<uint32_t> sw{m_.op(spv::OpLoad, u32_, {pc}), sw_merge};
    for (std::size_t b = 0; b < starts.size(); ++b) {
        sw.push_back(static_cast<uint32_t>(b));
        sw.push_back(labels[b]);
    }
    m_.op_void(spv::OpSelectionMerge, {sw_merge, spv::SelectionControlMaskNone});
    m_.op_void(spv::OpSwitch, sw);
    // Sources into each block from the blocks before it that lead there (forward edges; a
    // loop's back edge comes later and is not merged in).
    std::map<std::size_t, SourceState> incoming;
    auto flow_to = [&](std::size_t start) {
        const auto it = incoming.find(start);
        if (it == incoming.end()) {
            incoming.emplace(start, source_state());
        } else {
            merge_source_state(it->second, source_state());
        }
    };
    for (std::size_t b = 0; b < starts.size(); ++b) {
        m_.block(labels[b]);
        const std::size_t first = starts[b], last = b + 1 < starts.size() ? starts[b + 1] : n;
        if (const auto it = incoming.find(first); it != incoming.end()) set_source_state(it->second);
        uint32_t next = 0;
        bool decided = false;
        for (std::size_t i = first; i < last && !decided; ++i) {
            const Instruction& in = program[i];
            const std::string nm = in.name;
            probe_at(pos[i]);
            if (nm == "S_ENDPGM") {
                next = u(end);
                decided = true;
            } else if (is_branch(in)) {
                const uint32_t taken = u(block_of.at(target[i]));
                if (target[i] > i) flow_to(target[i]);
                if (nm == "S_BRANCH") {
                    next = taken;
                } else {
                    if (i + 1 < n) flow_to(i + 1);
                    uint32_t cond = 0;
                    const uint32_t scc = m_.op(spv::OpINotEqual, bool_, {read(in, op::kScc), u(0)});
                    if (nm == "S_CBRANCH_SCC0") cond = m_.op(spv::OpLogicalNot, bool_, {scc});
                    else if (nm == "S_CBRANCH_SCC1") cond = scc;
                    else if (nm == "S_CBRANCH_VCCZ") cond = m_.op(spv::OpLogicalNot, bool_, {nonzero(read_pair(in, op::kVccLo))});
                    else if (nm == "S_CBRANCH_VCCNZ") cond = nonzero(read_pair(in, op::kVccLo));
                    else if (nm == "S_CBRANCH_EXECZ") cond = m_.op(spv::OpLogicalNot, bool_, {nonzero(read_pair(in, op::kExecLo))});
                    else if (nm == "S_CBRANCH_EXECNZ") cond = nonzero(read_pair(in, op::kExecLo));
                    else not_translated(in);
                    if (i + 1 >= n) not_translated(in, "falls off the end of the program");
                    next = select(cond, taken, u(block_of.at(i + 1)), u32_);
                }
                decided = true;
            } else {
                step(in);
            }
        }
        if (!decided) {
            if (last >= n) throw std::runtime_error("GCN translate: program without S_ENDPGM");
            next = u(static_cast<uint32_t>(b + 1));
            flow_to(last);
        }
        m_.op_void(spv::OpStore, {pc, next});
        m_.op_void(spv::OpBranch, {sw_merge});
    }
    m_.block(sw_merge);
    m_.op_void(spv::OpBranch, {cont});
    m_.block(cont);
    const uint32_t count = m_.op(spv::OpIAdd, u32_, {m_.op(spv::OpLoad, u32_, {runs}), u(1)});
    m_.op_void(spv::OpStore, {runs, count});
    const uint32_t done = m_.op(spv::OpLogicalOr, bool_, {m_.op(spv::OpIEqual, bool_, {m_.op(spv::OpLoad, u32_, {pc}), u(end)}),
                                                         m_.op(spv::OpUGreaterThanEqual, bool_, {count, u(kMaxBlocks)})});
    m_.op_void(spv::OpBranchConditional, {done, merge, header});
    m_.block(merge);
}

Translation Translator::run(const std::vector<Instruction>& program) {
    if (opt_.user_sgprs > 16) throw std::invalid_argument("GCN translate: more than 16 user-data SGPRs");
    m_.capability(spv::CapabilityShader);
    glsl_ = m_.ext_inst_import("GLSL.std.450");
    m_.memory_model(spv::AddressingModelLogical, spv::MemoryModelGLSL450);
    // GCN's V_MAD_F32 / V_MAC_F32 round the product before the add, and a title computes the
    // same position in several programs (a depth pre-pass, then the G-buffer pass testing
    // GREATER_EQUAL against it) relying on the results being bit-identical. Left free, the
    // host compiler fuses multiply-adds differently in each pipeline (straight-line code in
    // one, the branch dispatch loop in the other), the last bits differ and the second pass
    // loses the depth test in scattered patches. Vertex shaders therefore get unfused
    // arithmetic, which is also what the hardware does.
    m_.exact_arithmetic(opt_.kind == ShaderKind::Vertex);
    void_ = m_.type_void();
    bool_ = m_.type_bool();
    u32_ = m_.type_int(32, false);
    i32_ = m_.type_int(32, true);
    f32_ = m_.type_float(32);
    v2f_ = m_.type_vector(f32_, 2);
    v4f_ = m_.type_vector(f32_, 4);
    v4u_ = m_.type_vector(u32_, 4);

    // Constants: binding 0, user data then table-load words, as uvec4s.
    const uint32_t ud_array = m_.type_array(v4u_, kConstantBlockWords / 4);
    m_.decorate(ud_array, spv::DecorationArrayStride, {16});
    const uint32_t ud_block = m_.type_struct({ud_array});
    m_.decorate(ud_block, spv::DecorationBlock);
    m_.member_decorate(ud_block, 0, spv::DecorationOffset, {0});
    constants_ = m_.variable(m_.type_pointer(spv::StorageClassUniform, ud_block), spv::StorageClassUniform);
    m_.decorate(constants_, spv::DecorationDescriptorSet, {opt_.descriptor_set});
    m_.decorate(constants_, spv::DecorationBinding, {0});
    m_.name(constants_, "constants");
    out_.bindings.push_back({ShaderBinding::Kind::Constants, 0, 0, {}});

    // Programs with compares, branches or EXEC changes need real lane masks.
    auto needs_lanes = [&](const Instruction& in) {
        const std::string n = in.name;
        if (in.format == Format::VOPC || (in.format == Format::VOP3 && in.opcode < 256)) return true;
        if (in.format == Format::SOPP && (n == "S_BRANCH" || n.rfind("S_CBRANCH", 0) == 0)) return true;
        if (n.find("SAVEEXEC") != std::string::npos) return true;
        static const std::set<std::string> lane_ops = {"DS_APPEND", "DS_CONSUME", "DS_SWIZZLE_B32", "V_CNDMASK_B32", "V_WRITELANE_B32", "V_READLANE_B32", "V_ADD_I32", "V_SUB_I32", "V_SUBREV_I32", "V_ADDC_U32",
                                                       "V_SUBB_U32", "V_SUBBREV_U32", "V_READFIRSTLANE_B32",
                                                       "V_MBCNT_LO_U32_B32", "V_MBCNT_HI_U32_B32"};
        if (lane_ops.count(n) != 0) return true;
        return (in.format == Format::SOP1 || in.format == Format::SOP2) && in.dst == op::kExecLo && n != "S_MOV_B64" &&
               n != "S_WQM_B64";
    };
    for (const Instruction& in : program) dynamic_ = dynamic_ || needs_lanes(in);
    if (opt_.fetch_program != nullptr) {
        for (const Instruction& in : *opt_.fetch_program) dynamic_ = dynamic_ || needs_lanes(in);
    }
    if (opt_.kind != ShaderKind::Compute) {
        // An invocation's own LDS (lds_pointer): 64 lanes' dwords past the farthest offset.
        // (READ2 / WRITE2 take two 8-bit offsets, in dwords or qwords, ST64: 64 of them.)
        uint32_t farthest = 0;
        bool any = false;
        auto note = [&](const Instruction& in) {
            if (in.format != Format::DS) return;
            const std::string n = in.name;
            if (n == "DS_SWIZZLE_B32" || n == "DS_NOP" || (in.flags & kFlagGds) != 0) return;
            any = true;
            uint32_t bytes = in.offset & 0xFFFFu;
            if (n.find("2ST64") != std::string::npos || n.find("2_B") != std::string::npos) {
                const uint32_t unit = (n.find("B64") != std::string::npos ? 8u : 4u) * (n.find("ST64") != std::string::npos ? 64u : 1u);
                bytes = std::max(in.offset & 0xFFu, (in.offset >> 8) & 0xFFu) * unit;
            }
            farthest = std::max(farthest, bytes + 8);
        };
        for (const Instruction& in : program) note(in);
        if (opt_.fetch_program != nullptr) {
            for (const Instruction& in : *opt_.fetch_program) note(in);
        }
        if (any) lds_own_dwords_ = (64 * 4 + farthest + 3) / 4;
    }
    if (opt_.kind == ShaderKind::Compute && opt_.subgroup_size < 64 &&
        opt_.threads[0] * opt_.threads[1] * opt_.threads[2] <= 64) {
        bool lds_used = false;
        for (const Instruction& in : program) lds_used = lds_used || in.format == Format::DS;
        wave_emu_ = dynamic_ || lds_used;
        if (wave_emu_) {
            wave_shared_ = m_.variable(m_.type_pointer(spv::StorageClassWorkgroup, m_.type_array(u32_, 66)), spv::StorageClassWorkgroup);
            m_.name(wave_shared_, "wave");
        }
    }
    if (wave_emu_ && !dynamic_) {  // lanes are needed for the LDS ordering only
        lane_var_ = m_.variable(m_.type_pointer(spv::StorageClassInput, u32_), spv::StorageClassInput);
        m_.decorate(lane_var_, spv::DecorationBuiltIn, {spv::BuiltInLocalInvocationIndex});
        interface_.push_back(lane_var_);
    }
    if (dynamic_) {
        m_.capability(spv::CapabilityGroupNonUniform);
        m_.capability(spv::CapabilityGroupNonUniformBallot);
        m_.capability(spv::CapabilityGroupNonUniformShuffle);
        lane_var_ = m_.variable(m_.type_pointer(spv::StorageClassInput, u32_), spv::StorageClassInput);
        m_.decorate(lane_var_, spv::DecorationBuiltIn, {wave_emu_ ? spv::BuiltInLocalInvocationIndex : spv::BuiltInSubgroupLocalInvocationId});
        if (opt_.kind == ShaderKind::Pixel) m_.decorate(lane_var_, spv::DecorationFlat);
        m_.name(lane_var_, "lane");
        interface_.push_back(lane_var_);
    }

    // Programs that store to memory get writable storage buffers.
    for (const Instruction& in : program) {
        const std::string n = in.name;
        if (((in.format == Format::MUBUF || in.format == Format::MTBUF) &&
             (n.find("_STORE_") != std::string::npos || n.find("_ATOMIC_") != std::string::npos)) ||
            (in.format == Format::MIMG && n.rfind("IMAGE_STORE", 0) == 0)) {
            out_.writes_memory = true;
        }
    }
    const uint32_t main = m_.begin_function(void_, m_.type_function(void_, {}));
    m_.block();
    for (uint32_t i = 0; i < opt_.user_sgprs; ++i) {
        m_.op_void(spv::OpStore, {sgpr_var(program.front(), i), constant_word(i)});
        sources_[i] = DwordSource{DwordSource::Kind::UserData, i};
    }
    // EXEC first: the registers written below (a compute shader's thread ids) are written for
    // the active lanes only.
    if (dynamic_) {  // EXEC: the invocations running in this subgroup
        const auto all = ballot(m_.constant_bool(true));
        m_.op_void(spv::OpStore, {sgpr_var(program.front(), op::kExecLo), all.first});
        m_.op_void(spv::OpStore, {sgpr_var(program.front(), op::kExecHi), all.second});
    } else {
        m_.op_void(spv::OpStore, {sgpr_var(program.front(), op::kExecLo), u(0xFFFFFFFFu)});
        m_.op_void(spv::OpStore, {sgpr_var(program.front(), op::kExecHi), u(0xFFFFFFFFu)});
    }
    if (opt_.kind == ShaderKind::Compute) {
        // SGPRs after the user data: the workgroup id x, y, z (each when enabled), then
        // TG_SIZE; VGPRs v0..v2: the thread id in the group (TIDIG_COMP_CNT + 1 of them).
        const uint32_t v3u = m_.type_vector(u32_, 3);
        const uint32_t group = m_.variable(m_.type_pointer(spv::StorageClassInput, v3u), spv::StorageClassInput);
        m_.decorate(group, spv::DecorationBuiltIn, {spv::BuiltInWorkgroupId});
        interface_.push_back(group);
        const uint32_t local = m_.variable(m_.type_pointer(spv::StorageClassInput, v3u), spv::StorageClassInput);
        m_.decorate(local, spv::DecorationBuiltIn, {spv::BuiltInLocalInvocationId});
        interface_.push_back(local);
        const uint32_t g = m_.op(spv::OpLoad, v3u, {group}), l = m_.op(spv::OpLoad, v3u, {local});
        uint32_t next = opt_.user_sgprs;
        for (uint32_t c = 0; c < 3; ++c) {
            if (opt_.compute_rsrc2 & (1u << (7 + c))) {
                m_.op_void(spv::OpStore, {sgpr_var(program.front(), next), m_.op(spv::OpCompositeExtract, u32_, {g, c})});
                sources_[next++] = std::nullopt;
            }
        }
        if (opt_.compute_rsrc2 & (1u << 10)) {
            // TG_SIZE: wave id in the group [5:0]... taken as 64-lane waves: the wave holding
            // this thread and the group's wave count [11:6].
            const uint32_t flat = m_.op(spv::OpIAdd, u32_, {m_.op(spv::OpCompositeExtract, u32_, {l, 0}),
                                                           m_.op(spv::OpIMul, u32_, {m_.op(spv::OpCompositeExtract, u32_, {l, 1}), u(opt_.threads[0])})});
            const uint32_t waves = (opt_.threads[0] * opt_.threads[1] * opt_.threads[2] + 63) / 64;
            const uint32_t value = m_.op(spv::OpBitwiseOr, u32_, {m_.op(spv::OpShiftRightLogical, u32_, {flat, u(6)}), u(waves << 6)});
            m_.op_void(spv::OpStore, {sgpr_var(program.front(), next), value});
            sources_[next++] = std::nullopt;
        }
        const uint32_t components = ((opt_.compute_rsrc2 >> 11) & 3u) + 1;
        for (uint32_t c = 0; c < components && c < 3; ++c) write_vgpr(c, m_.op(spv::OpCompositeExtract, u32_, {l, c}));
        if (opt_.tess == TranslateOptions::Tess::Local || opt_.tess == TranslateOptions::Tess::Hull) {
            tess_entry(program.front(), m_.op(spv::OpCompositeExtract, u32_, {g, 0}), m_.op(spv::OpCompositeExtract, u32_, {l, 0}));
        }
    }
    if (opt_.kind == ShaderKind::Vertex && opt_.tess == TranslateOptions::Tess::Domain) {
        domain_entry(program.front());
    } else if (opt_.kind == ShaderKind::Vertex) {  // v0: the vertex index
        vertex_index_ = m_.variable(m_.type_pointer(spv::StorageClassInput, i32_), spv::StorageClassInput);
        m_.decorate(vertex_index_, spv::DecorationBuiltIn, {spv::BuiltInVertexIndex});
        interface_.push_back(vertex_index_);
        write_vgpr(0, to_u(m_.op(spv::OpLoad, i32_, {vertex_index_})));
        // v3: the instance index (programs load per-instance data, such as each copy's
        // transform, by it). Draws start at instance 0, so InstanceIndex is the instance.
        const uint32_t instance = m_.variable(m_.type_pointer(spv::StorageClassInput, i32_), spv::StorageClassInput);
        m_.decorate(instance, spv::DecorationBuiltIn, {spv::BuiltInInstanceIndex});
        interface_.push_back(instance);
        write_vgpr(3, to_u(m_.op(spv::OpLoad, i32_, {instance})));
    }
    if (opt_.kind == ShaderKind::Pixel && (opt_.ps_input_addr & 0xFF00u) != 0) {
        // The rasterizer's values in v0 and up, in SPI_PS_INPUT_ADDR bit order (see the option).
        static const uint8_t registers[16] = {2, 2, 2, 3, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1};
        const uint32_t coord = m_.op(spv::OpLoad, v4f_, {frag_coord_var()});
        auto part = [&](uint32_t c) { return m_.op(spv::OpCompositeExtract, f32_, {coord, c}); };
        uint32_t reg = 0;
        for (uint32_t bit = 0; bit < 16; ++bit) {
            if ((opt_.ps_input_addr & (1u << bit)) == 0) continue;
            switch (bit) {
                case 8: case 9: case 10: write_vgpr(reg, to_u(part(bit - 8))); break;
                case 11:  // view w: FragCoord.w is its reciprocal
                    write_vgpr(reg, to_u(m_.op(spv::OpFDiv, f32_, {f(1.0f), part(3)})));
                    break;
                case 12: {
                    const uint32_t facing = m_.variable(m_.type_pointer(spv::StorageClassInput, bool_), spv::StorageClassInput);
                    m_.decorate(facing, spv::DecorationBuiltIn, {spv::BuiltInFrontFacing});
                    interface_.push_back(facing);
                    write_vgpr(reg, select(m_.op(spv::OpLoad, bool_, {facing}), u(0xFFFFFFFFu), u(0), u32_));
                    break;
                }
                case 13: write_vgpr(reg, u(0)); break;  // sample 0, layer 0
                case 14: write_vgpr(reg, u(1)); break;  // targets are single-sampled
                case 15: {
                    const uint32_t x = m_.op(spv::OpConvertFToU, u32_, {part(0)}), y = m_.op(spv::OpConvertFToU, u32_, {part(1)});
                    write_vgpr(reg, m_.op(spv::OpBitwiseOr, u32_, {m_.op(spv::OpBitwiseAnd, u32_, {x, u(0xFFFFu)}),
                                                                 m_.op(spv::OpShiftLeftLogical, u32_, {y, u(16)})}));
                    break;
                }
                default: break;  // barycentrics, line stipple
            }
            reg += registers[bit];
        }
    }

    if (const char* e = std::getenv("PS4RL_SHADER_PROBE"); e != nullptr && opt_.kind == ShaderKind::Pixel) {
        uint32_t dwords = 0, total = 0;
        for (const Instruction& in : program) total += in.size;
        if (std::sscanf(e, "%u:%u:%u:%u,%u,%u", &dwords, &probe_.pc, &probe_.mrt, &probe_.regs[0], &probe_.regs[1], &probe_.regs[2]) == 6 &&
            dwords == total) {
            probe_.on = true;
            for (uint32_t& v : probe_.vars) {
                v = m_.variable(m_.type_pointer(spv::StorageClassPrivate, u32_), spv::StorageClassPrivate);
                m_.op_void(spv::OpStore, {v, u(0)});
            }
        }
    }
    export_setup();
    bool branches = false;
    for (const Instruction& in : program) {
        const std::string n = in.name;
        branches = branches || (in.format == Format::SOPP && (n == "S_BRANCH" || n.rfind("S_CBRANCH", 0) == 0));
    }
    if (branches) {
        emit_blocks(program);
    } else {
        bool ended = false;
        uint32_t dword = 0;
        for (const Instruction& in : program) {
            probe_at(dword);
            dword += in.size;
            if ((ended = step(in))) break;
        }
        if (!ended) throw std::runtime_error("GCN translate: program without S_ENDPGM");
    }
    m_.op_void(spv::OpReturn, {});
    m_.end_function();
    if (opt_.kind == ShaderKind::Vertex && opt_.tess == TranslateOptions::Tess::Domain) {
        // VGT_TF_PARAM: TYPE 0 isoline, 1 triangle, 2 quad; PARTITIONING 0 integer, 1 pow2 (the
        // fixed function treats it as integer), 2 fractional odd, 3 fractional even; TOPOLOGY 0
        // point, 1 line, 2 triangle clockwise, 3 counter-clockwise (docs/gpu.md).
        m_.capability(spv::CapabilityTessellation);
        m_.entry_point(spv::ExecutionModelTessellationEvaluation, main, "main", interface_);
        const uint32_t type = opt_.tf_param & 3u, partitioning = (opt_.tf_param >> 2) & 7u, topology = (opt_.tf_param >> 5) & 7u;
        m_.execution_mode(main, type == 0 ? spv::ExecutionModeIsolines : type == 1 ? spv::ExecutionModeTriangles : spv::ExecutionModeQuads);
        m_.execution_mode(main, partitioning == 2   ? spv::ExecutionModeSpacingFractionalOdd
                                : partitioning == 3 ? spv::ExecutionModeSpacingFractionalEven
                                                    : spv::ExecutionModeSpacingEqual);
        if (topology == 0) m_.execution_mode(main, spv::ExecutionModePointMode);
        else if (topology == 3) m_.execution_mode(main, spv::ExecutionModeVertexOrderCcw);
        else m_.execution_mode(main, spv::ExecutionModeVertexOrderCw);
    } else if (opt_.kind == ShaderKind::Vertex) {
        m_.entry_point(spv::ExecutionModelVertex, main, "main", interface_);
    } else if (opt_.kind == ShaderKind::Compute) {
        m_.entry_point(spv::ExecutionModelGLCompute, main, "main", interface_);
        m_.execution_mode(main, spv::ExecutionModeLocalSize, {opt_.threads[0], opt_.threads[1], opt_.threads[2]});
    } else {
        m_.entry_point(spv::ExecutionModelFragment, main, "main", interface_);
        m_.execution_mode(main, spv::ExecutionModeOriginUpperLeft);
        if (frag_depth_ != 0) m_.execution_mode(main, spv::ExecutionModeDepthReplacing);
    }
    out_.spirv = m_.assemble();
    return std::move(out_);
}

}  // namespace

bool evaluate_loads(const Translation& t, const DrawValues& draw, std::vector<uint32_t>& words, std::string* error) {
    words.assign(t.loaded_words, 0);
    auto value = [&](const DwordSource& s) {
        return s.kind == DwordSource::Kind::UserData ? draw.user_data[s.index & 15]
               : s.kind == DwordSource::Kind::Constant ? s.index
                                                        : words.at(s.index);
    };
    for (const TableLoad& load : t.loads) {
        const uint64_t base = (static_cast<uint64_t>(value(load.address_hi) & 0xFFFFu) << 32) | value(load.address_lo);
        // "Memory Address = BASE + OFFSET, truncated to a Dword address" (Sea Islands ISA, SMRD).
        const uint64_t address = (base + load.byte_offset + (load.has_offset_source ? value(load.offset_source) : 0u)) & ~uint64_t{3};
        // A null pointer reads zeros, as the console's GPU does for its unmapped null page:
        // Bloodborne passes null tables (and so all-zero descriptors: nothing drawn) to some
        // shadow-caster draws, unconditionally loaded through. Other unreadable memory fails.
        if (base == 0) {
            std::fill(words.begin() + load.first_slot, words.begin() + load.first_slot + load.count, 0u);
            continue;
        }
        if (!draw.read_memory || !draw.read_memory(address, load.count, words.data() + load.first_slot)) {
            if (error != nullptr) {
                char b[96];
                std::snprintf(b, sizeof b, "table of %u dwords at 0x%llx is not readable", load.count,
                              static_cast<unsigned long long>(address));
                *error = b;
            }
            return false;
        }
    }
    return true;
}

bool matches(const Translation& t, const DrawValues& draw, const std::vector<uint32_t>& words) {
    for (const Specialization& sp : t.specializations) {
        const uint32_t v = sp.source.kind == DwordSource::Kind::Constant ? sp.source.index
                           : sp.source.kind == DwordSource::Kind::UserData ? draw.user_data[sp.source.index & 15]
                                                                          : (sp.source.index < words.size() ? words[sp.source.index] : 0u);
        if ((v & sp.mask) != sp.value) return false;
    }
    return true;
}

namespace {

// Translation::BufferCopy: the whole program is (in this order, S_WAITCNT, S_NOP and S_MOV_B32
// to registers it does not use anywhere)
//   s_lshl_b32   sA, <group id x>, log2(threads)
//   v_add_i32    vI, sA, v0
//   buffer_load_{format_x,dword}  vD, vI, s[R:R+3], 0 idxen
//  [v_cmp_gt_u32 vcc, s[W+2], vI  (or v_cmp_lt_u32 vI, s[W+2])
//   s_and_saveexec_b64 sX, vcc]
//   buffer_store_{format_x,dword} vD, vI, s[W:W+3], 0 idxen
//   s_endpgm
Translation::BufferCopy find_buffer_copy(const std::vector<Instruction>& program, const TranslateOptions& o, const Translation& t) {
    Translation::BufferCopy none;
    const uint32_t threads = o.threads[0];
    if (o.kind != ShaderKind::Compute || (o.compute_rsrc2 & (1u << 7)) == 0 || o.threads[1] != 1 || o.threads[2] != 1 || threads == 0 ||
        (threads & (threads - 1)) != 0) {
        return none;
    }
    uint32_t shift = 0;
    while ((1u << shift) < threads) ++shift;
    const uint32_t group_x = o.user_sgprs;  // TGID_X follows the user SGPRs
    constexpr uint32_t kNone = ~0u;
    uint32_t step = 0;  // 0 lshl, 1 add, 2 load, 3 cmp or store, 4 saveexec, 5 store, 6 endpgm, 7 done
    uint32_t sa = kNone, vi = kNone, vd = kNone, rs = kNone, ws = kNone, records = kNone, cond = kNone;
    bool formatted = false, guarded = false;
    std::vector<uint32_t> scalar_written;  // SGPRs the program writes (none may be a descriptor's)
    auto mubuf_ok = [](const Instruction& in) {
        return (in.flags & kFlagIdxen) != 0 && (in.flags & (kFlagOffen | kFlagAddr64 | kFlagLds | kFlagTfe)) == 0 && in.offset == 0 &&
               in.soffset == operand::kZero;
    };
    auto is = [](const Instruction& in, const char* name) {  // (the ISA tables' names are upper case)
        std::size_t k = 0;
        for (; name[k] != '\0' && in.name[k] != '\0'; ++k) {
            if (std::tolower(static_cast<unsigned char>(in.name[k])) != name[k]) return false;
        }
        return name[k] == in.name[k];
    };
    for (const Instruction& in : program) {
        if (is(in, "s_waitcnt") || is(in, "s_nop")) continue;
        if (is(in, "s_mov_b32")) {
            scalar_written.push_back(in.dst);
            continue;
        }
        if (step == 0 && is(in, "s_lshl_b32") && in.src[0] == group_x && in.src[1] == operand::kZero + shift && in.dst <= operand::kSgprLast) {
            sa = in.dst;
            scalar_written.push_back(sa);
            step = 1;
        } else if (step == 1 && is(in, "v_add_i32") && in.format == Format::VOP2 && in.src[0] == sa && in.src[1] == operand::kVgprFirst) {
            vi = in.dst;
            step = 2;
        } else if (step == 2 && (is(in, "buffer_load_format_x") || is(in, "buffer_load_dword")) && mubuf_ok(in) && in.vaddr == vi && in.vdata != vi) {
            formatted = is(in, "buffer_load_format_x");
            vd = in.vdata;
            rs = in.srsrc;
            step = 3;
        } else if (step == 3 && in.format == Format::VOPC &&
                   ((is(in, "v_cmp_gt_u32") && in.src[0] <= operand::kSgprLast && in.src[1] == operand::kVgprFirst + vi) ||
                    (is(in, "v_cmp_lt_u32") && in.src[0] == operand::kVgprFirst + vi && in.src[1] <= operand::kSgprLast))) {
            records = is(in, "v_cmp_gt_u32") ? in.src[0] : in.src[1];
            cond = operand::kVccLo;
            step = 4;
        } else if (step == 4 && is(in, "s_and_saveexec_b64") && in.src[0] == cond && in.dst <= operand::kSgprLast) {
            scalar_written.push_back(in.dst);
            scalar_written.push_back(in.dst + 1);
            guarded = true;
            step = 5;
        } else if ((step == 3 || step == 5) && (is(in, "buffer_store_format_x") || is(in, "buffer_store_dword")) && mubuf_ok(in) &&
                   in.vaddr == vi && in.vdata == vd && is(in, "buffer_store_format_x") == formatted) {
            ws = in.srsrc;
            step = 6;
        } else if (step == 6 && is(in, "s_endpgm")) {
            step = 7;
        } else {
            return none;
        }
    }
    if (step != 7 || rs == ws || (guarded && records != ws + 2)) return none;
    // The descriptors are the program's input: nothing it writes may be one of their SGPRs.
    for (const uint32_t s : scalar_written) {
        if ((s >= rs && s < rs + 4) || (s >= ws && s < ws + 4)) return none;
    }
    Translation::BufferCopy c;
    bool src = false, dst = false;
    for (uint32_t i = 0; i < t.bindings.size(); ++i) {
        const ShaderBinding& b = t.bindings[i];
        if (b.kind != ShaderBinding::Kind::Buffer) continue;
        if (b.sgpr == rs && b.read && !b.written) {
            c.src_binding = i;
            src = true;
        } else if (b.sgpr == ws && b.written && !b.read) {
            c.dst_binding = i;
            dst = true;
        }
    }
    if (!src || !dst) return none;
    c.is = true;
    c.threads = threads;
    c.formatted = formatted;
    c.guarded = guarded;
    return c;
}

// Translation::BufferFill, found by evaluating the program symbolically: every register is
// unknown, a value kt * (thread id x) + kg * (group id x) + c, or a component of the loaded
// value. Only straight-line code of the operations below is followed; the stores must all
// write the whole loaded value to one V#, at index thread + kg * group + c_j, with the c_j
// covering each group's kg elements exactly once (c_j = 0, threads, 2 * threads, ...).
Translation::BufferFill find_buffer_fill(const std::vector<Instruction>& program, const TranslateOptions& o, const Translation& t) {
    Translation::BufferFill none;
    const uint32_t threads = o.threads[0];
    if (o.kind != ShaderKind::Compute || (o.compute_rsrc2 & (1u << 7)) == 0 || o.threads[1] != 1 || o.threads[2] != 1 || threads == 0) return none;
    struct Val {
        enum Kind : uint8_t { Unknown, Affine, Fill } kind = Unknown;
        int64_t kt = 0, kg = 0, c = 0;
        uint32_t comp = 0;
    };
    auto affine = [](int64_t kt, int64_t kg, int64_t c) { return Val{Val::Affine, kt, kg, c, 0}; };
    std::vector<Val> s(128), v(256);
    s[o.user_sgprs] = affine(0, 1, 0);  // TGID_X follows the user SGPRs
    v[0] = affine(1, 0, 0);             // thread id x
    std::vector<uint32_t> scalar_written;
    auto operand = [&](uint32_t code) -> Val {
        if (code <= operand::kSgprLast) return s[code];
        if (code >= operand::kVgprFirst) return v[code - operand::kVgprFirst];
        if (code == operand::kZero) return affine(0, 0, 0);
        if (code >= operand::kIntPosFirst && code <= operand::kIntPosLast) return affine(0, 0, code - operand::kZero);
        if (code >= operand::kIntNegFirst && code <= operand::kIntNegLast) return affine(0, 0, -static_cast<int64_t>(code - operand::kIntNegFirst) - 1);
        return Val{};
    };
    auto constant = [](const Val& x) { return x.kind == Val::Affine && x.kt == 0 && x.kg == 0 ? x.c : -1; };
    auto shl = [&](const Val& x, int64_t n) {
        if (x.kind != Val::Affine || n < 0 || n > 20) return Val{};
        return affine(x.kt << n, x.kg << n, x.c << n);
    };
    auto shr = [&](const Val& x, int64_t n) {
        // Exact only where nothing below bit n is left: (kg * group + tid) >> n with the thread
        // id below 2^n and kg a multiple of 2^n.
        if (x.kind != Val::Affine || n < 0 || n > 20 || x.c != 0 || x.kg % (int64_t{1} << n) != 0) return Val{};
        if (x.kt != 0 && !(x.kt == 1 && threads <= (1u << n))) return Val{};
        return affine(0, x.kg >> n, 0);
    };
    auto sum = [&](const Val& a, const Val& b, int64_t sign) {
        if (a.kind != Val::Affine || b.kind != Val::Affine) return Val{};
        return affine(a.kt + sign * b.kt, a.kg + sign * b.kg, a.c + sign * b.c);
    };
    auto is = [](const Instruction& in, const char* name) {
        std::size_t k = 0;
        for (; name[k] != '\0' && in.name[k] != '\0'; ++k) {
            if (std::tolower(static_cast<unsigned char>(in.name[k])) != name[k]) return false;
        }
        return name[k] == in.name[k];
    };
    bool loaded = false, ended = false, formatted = false;
    uint32_t value_sbase = 0, value_offset = 0, dst = ~0u, components = 0;
    std::vector<int64_t> offsets;
    int64_t per_group = 0;
    for (const Instruction& in : program) {
        if (ended) return none;
        if (is(in, "s_waitcnt") || is(in, "s_nop")) continue;
        const bool vop = in.format == Format::VOP2 || in.format == Format::VOP1 || in.format == Format::VOP3;
        if (is(in, "s_endpgm")) {
            ended = true;
        } else if (is(in, "s_mov_b32") && in.dst <= operand::kSgprLast) {
            s[in.dst] = operand(in.src[0]);
            scalar_written.push_back(in.dst);
        } else if (is(in, "s_mov_b32")) {
            // (vcc_hi and the like: nothing this follows)
        } else if (is(in, "s_lshl_b32") && in.dst <= operand::kSgprLast) {
            s[in.dst] = shl(operand(in.src[0]), constant(operand(in.src[1])));
            scalar_written.push_back(in.dst);
        } else if (is(in, "s_buffer_load_dwordx4") && !loaded && in.imm && in.dst + 3 <= operand::kSgprLast) {
            for (uint32_t i = 0; i < 4; ++i) s[in.dst + i] = Val{Val::Fill, 0, 0, 0, i};
            for (uint32_t i = 0; i < 4; ++i) scalar_written.push_back(in.dst + i);
            loaded = true;
            value_sbase = in.sbase;
            value_offset = in.offset * 4;
        } else if (vop && is(in, "v_mov_b32")) {
            v[in.dst & 0xFF] = operand(in.src[0]);
        } else if (vop && is(in, "v_add_i32")) {
            v[in.dst & 0xFF] = sum(operand(in.src[0]), operand(in.src[1]), 1);
        } else if (vop && is(in, "v_sub_i32")) {
            v[in.dst & 0xFF] = sum(operand(in.src[0]), operand(in.src[1]), -1);
        } else if (vop && is(in, "v_lshlrev_b32")) {
            v[in.dst & 0xFF] = shl(operand(in.src[1]), constant(operand(in.src[0])));
        } else if (vop && is(in, "v_lshrrev_b32")) {
            v[in.dst & 0xFF] = shr(operand(in.src[1]), constant(operand(in.src[0])));
        } else if (is(in, "buffer_store_format_xyzw") || is(in, "buffer_store_format_x") || is(in, "buffer_store_dwordx4") ||
                   is(in, "buffer_store_dword")) {
            const uint32_t n = is(in, "buffer_store_format_x") || is(in, "buffer_store_dword") ? 1 : 4;
            const bool f = is(in, "buffer_store_format_xyzw") || is(in, "buffer_store_format_x");
            if ((in.flags & kFlagIdxen) == 0 || (in.flags & (kFlagOffen | kFlagAddr64 | kFlagLds | kFlagTfe)) != 0 || in.offset != 0 ||
                in.soffset != operand::kZero) {
                return none;
            }
            if (!offsets.empty() && (in.srsrc != dst || n != components || f != formatted)) return none;
            for (uint32_t i = 0; i < n; ++i) {
                const Val& d = v[(in.vdata + i) & 0xFF];
                if (d.kind != Val::Fill || d.comp != i) return none;
            }
            const Val& index = v[in.vaddr];
            if (index.kind != Val::Affine || index.kt != 1 || index.kg <= 0 || (!offsets.empty() && index.kg != per_group)) return none;
            dst = in.srsrc;
            components = n;
            formatted = f;
            per_group = index.kg;
            offsets.push_back(index.c);
        } else {
            return none;
        }
    }
    if (!ended || !loaded || offsets.empty()) return none;
    std::sort(offsets.begin(), offsets.end());
    for (std::size_t j = 0; j < offsets.size(); ++j) {
        if (offsets[j] != static_cast<int64_t>(j) * threads) return none;
    }
    if (static_cast<int64_t>(offsets.size()) * threads != per_group) return none;
    for (const uint32_t r : scalar_written) {
        if ((r >= dst && r < dst + 4) || (r >= value_sbase && r < value_sbase + 4)) return none;
    }
    Translation::BufferFill fill;
    bool have_value = false, have_dst = false;
    for (uint32_t i = 0; i < t.bindings.size(); ++i) {
        const ShaderBinding& b = t.bindings[i];
        if (b.kind != ShaderBinding::Kind::Buffer) continue;
        if (b.sgpr == value_sbase && !b.written) {
            fill.value_binding = i;
            have_value = true;
        } else if (b.sgpr == dst && b.written && !b.read) {
            fill.dst_binding = i;
            have_dst = true;
        }
    }
    if (!have_value || !have_dst) return none;
    fill.is = true;
    fill.value_offset = value_offset;
    fill.per_group = static_cast<uint32_t>(per_group);
    fill.components = components;
    fill.formatted = formatted;
    return fill;
}

}  // namespace

Translation translate(const std::vector<Instruction>& program, const TranslateOptions& options) {
    if (program.empty()) throw std::invalid_argument("GCN translate: empty program");
    Translation t = Translator(options).run(program);
    t.buffer_copy = find_buffer_copy(program, options, t);
    t.buffer_fill = find_buffer_fill(program, options, t);
    return t;
}

std::vector<uint32_t> rect_list_geometry_shader(uint32_t param_exports) {
    // A rectangle list (VGT_DI_PRIM_TYPE 17) gives three corners per rectangle; the fourth is
    // implied. Drawn as triangles, each triangle goes through this geometry shader: the corner
    // with the right angle is c (the one whose edges to the other two are perpendicular), the
    // other two a and b, and the fourth d = a + b - c - for the position and every parameter
    // (exact for the screen-aligned rectangles the hardware draws, where values are affine).
    // Out: the strip a, c, d, b - the two halves of the rectangle.
    Module m;
    m.capability(spv::CapabilityShader);
    m.capability(spv::CapabilityGeometry);
    const uint32_t glsl = m.ext_inst_import("GLSL.std.450");
    m.memory_model(spv::AddressingModelLogical, spv::MemoryModelGLSL450);
    const uint32_t void_t = m.type_void(), f32 = m.type_float(32), v4f = m.type_vector(f32, 4), v2f = m.type_vector(f32, 2);
    const uint32_t bool_t = m.type_bool();
    const uint32_t arr = m.type_array(v4f, 3);
    std::vector<uint32_t> interface_vars;
    auto in_var = [&](uint32_t location, bool position) {
        const uint32_t v = m.variable(m.type_pointer(spv::StorageClassInput, arr), spv::StorageClassInput);
        if (position) m.decorate(v, spv::DecorationBuiltIn, {spv::BuiltInPosition});
        else m.decorate(v, spv::DecorationLocation, {location});
        interface_vars.push_back(v);
        return v;
    };
    auto out_var = [&](uint32_t location, bool position) {
        const uint32_t v = m.variable(m.type_pointer(spv::StorageClassOutput, v4f), spv::StorageClassOutput);
        if (position) m.decorate(v, spv::DecorationBuiltIn, {spv::BuiltInPosition});
        else m.decorate(v, spv::DecorationLocation, {location});
        interface_vars.push_back(v);
        return v;
    };
    struct Slot {
        uint32_t in, out;
    };
    std::vector<Slot> slots{{in_var(0, true), out_var(0, true)}};  // first: the position
    for (uint32_t n = 0; n < 32; ++n) {
        if ((param_exports >> n) & 1u) slots.push_back({in_var(n, false), out_var(n, false)});
    }
    const uint32_t main = m.begin_function(void_t, m.type_function(void_t, {}));
    m.block();
    const uint32_t in_ptr = m.type_pointer(spv::StorageClassInput, v4f);
    auto load = [&](uint32_t var, uint32_t k) { return m.op(spv::OpLoad, v4f, {m.op(spv::OpAccessChain, in_ptr, {var, m.constant_u32(k)})}); };
    // The corner with the right angle: the smallest |(p_j - p_i) . (p_k - p_i)| (in x/w, y/w).
    uint32_t p[3];
    for (uint32_t k = 0; k < 3; ++k) {
        const uint32_t pos = load(slots[0].in, k);
        const uint32_t w = m.op(spv::OpCompositeExtract, f32, {pos, 3});
        const uint32_t xy = m.op(spv::OpVectorShuffle, v2f, {pos, pos, 0, 1});
        p[k] = m.op(spv::OpFDiv, v2f, {xy, m.op(spv::OpCompositeConstruct, v2f, {w, w})});
    }
    uint32_t dots[3];
    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t e1 = m.op(spv::OpFSub, v2f, {p[(i + 1) % 3], p[i]}), e2 = m.op(spv::OpFSub, v2f, {p[(i + 2) % 3], p[i]});
        dots[i] = m.op(spv::OpExtInst, f32, {glsl, GLSLstd450FAbs, m.op(spv::OpDot, f32, {e1, e2})});
    }
    const uint32_t c0 = m.op(spv::OpLogicalAnd, bool_t, {m.op(spv::OpFOrdLessThanEqual, bool_t, {dots[0], dots[1]}),
                                                         m.op(spv::OpFOrdLessThanEqual, bool_t, {dots[0], dots[2]})});
    const uint32_t c1 = m.op(spv::OpFOrdLessThanEqual, bool_t, {dots[1], dots[2]});
    // c = 0 when c0; else 1 when c1; else 2. a = c + 1, b = c + 2 (mod 3). (OpSelect of vectors
    // takes a vector condition before SPIR-V 1.4: the choices, splatted.)
    const uint32_t v4b = m.type_vector(bool_t, 4);
    const uint32_t c0v = m.op(spv::OpCompositeConstruct, v4b, {c0, c0, c0, c0}), c1v = m.op(spv::OpCompositeConstruct, v4b, {c1, c1, c1, c1});
    auto pick = [&](uint32_t v0, uint32_t v1, uint32_t v2) {
        return m.op(spv::OpSelect, v4f, {c0v, v0, m.op(spv::OpSelect, v4f, {c1v, v1, v2})});
    };
    std::vector<uint32_t> a_vals, b_vals, c_vals, d_vals;
    for (const Slot& s : slots) {
        const uint32_t v0 = load(s.in, 0), v1 = load(s.in, 1), v2 = load(s.in, 2);
        const uint32_t c = pick(v0, v1, v2), a = pick(v1, v2, v0), b = pick(v2, v0, v1);
        c_vals.push_back(c);
        a_vals.push_back(a);
        b_vals.push_back(b);
        d_vals.push_back(m.op(spv::OpFSub, v4f, {m.op(spv::OpFAdd, v4f, {a, b}), c}));
    }
    for (const std::vector<uint32_t>* corner : {&a_vals, &c_vals, &d_vals, &b_vals}) {
        for (std::size_t k = 0; k < slots.size(); ++k) m.op_void(spv::OpStore, {slots[k].out, (*corner)[k]});
        m.op_void(spv::OpEmitVertex, {});
    }
    m.op_void(spv::OpEndPrimitive, {});
    m.op_void(spv::OpReturn, {});
    m.end_function();
    m.entry_point(spv::ExecutionModelGeometry, main, "main", interface_vars);
    m.execution_mode(main, spv::ExecutionModeTriangles);
    m.execution_mode(main, spv::ExecutionModeInvocations, {1});
    m.execution_mode(main, spv::ExecutionModeOutputTriangleStrip);
    m.execution_mode(main, spv::ExecutionModeOutputVertices, {4});
    return m.assemble();
}

std::vector<uint32_t> tess_pass_vertex_shader() {
    Module m;
    m.capability(spv::CapabilityShader);
    m.memory_model(spv::AddressingModelLogical, spv::MemoryModelGLSL450);
    const uint32_t void_t = m.type_void();
    const uint32_t main = m.begin_function(void_t, m.type_function(void_t, {}));
    m.block();
    m.op_void(spv::OpReturn, {});
    m.end_function();
    m.entry_point(spv::ExecutionModelVertex, main, "main", {});
    return m.assemble();
}

std::vector<uint32_t> tess_control_shader(uint32_t tf_param, uint32_t output_cp, float min_level, float max_level) {
    Module m;
    m.capability(spv::CapabilityShader);
    m.capability(spv::CapabilityTessellation);
    const uint32_t glsl = m.ext_inst_import("GLSL.std.450");
    m.memory_model(spv::AddressingModelLogical, spv::MemoryModelGLSL450);
    const uint32_t void_t = m.type_void(), u32 = m.type_int(32, false), i32 = m.type_int(32, true), f32 = m.type_float(32);
    const uint32_t bool_t = m.type_bool();
    const uint32_t outer_t = m.type_array(f32, 4), inner_t = m.type_array(f32, 2);
    std::vector<uint32_t> interface_vars;
    const uint32_t outer = m.variable(m.type_pointer(spv::StorageClassOutput, outer_t), spv::StorageClassOutput);
    m.decorate(outer, spv::DecorationBuiltIn, {spv::BuiltInTessLevelOuter});
    m.decorate(outer, spv::DecorationPatch);
    const uint32_t inner = m.variable(m.type_pointer(spv::StorageClassOutput, inner_t), spv::StorageClassOutput);
    m.decorate(inner, spv::DecorationBuiltIn, {spv::BuiltInTessLevelInner});
    m.decorate(inner, spv::DecorationPatch);
    const uint32_t primitive = m.variable(m.type_pointer(spv::StorageClassInput, i32), spv::StorageClassInput);
    m.decorate(primitive, spv::DecorationBuiltIn, {spv::BuiltInPrimitiveId});
    interface_vars = {outer, inner, primitive};
    // The tess factor buffer (set 2, binding 0): uint data[].
    const uint32_t runtime = m.type_runtime_array(u32);
    m.decorate(runtime, spv::DecorationArrayStride, {4});
    const uint32_t block = m.type_struct({runtime});
    m.decorate(block, spv::DecorationBlock);
    m.member_decorate(block, 0, spv::DecorationOffset, {0});
    m.member_decorate(block, 0, spv::DecorationNonWritable);
    const uint32_t factors = m.variable(m.type_pointer(spv::StorageClassStorageBuffer, block), spv::StorageClassStorageBuffer);
    m.decorate(factors, spv::DecorationDescriptorSet, {2});
    m.decorate(factors, spv::DecorationBinding, {0});
    const uint32_t main = m.begin_function(void_t, m.type_function(void_t, {}));
    m.block();
    const uint32_t per_patch = factors_per_patch(tf_param);
    const uint32_t id = m.op(spv::OpBitcast, u32, {m.op(spv::OpLoad, i32, {primitive})});
    const uint32_t base = m.op(spv::OpIMul, u32, {id, m.constant_u32(per_patch)});
    const uint32_t word_ptr = m.type_pointer(spv::StorageClassStorageBuffer, u32);
    std::vector<uint32_t> f(per_patch);
    for (uint32_t k = 0; k < per_patch; ++k) {
        const uint32_t at = m.op(spv::OpIAdd, u32, {base, m.constant_u32(k)});
        const uint32_t raw = m.op(spv::OpBitcast, f32, {m.op(spv::OpLoad, u32, {m.op(spv::OpAccessChain, word_ptr, {factors, m.constant_u32(0), at})})});
        // VGT_HOS_MIN / MAX_TESS_LEVEL clamp a factor; one not above 0 (or NaN) culls the patch
        // and is kept as it is, so the tessellator culls it too.
        const uint32_t clamped = m.op(spv::OpExtInst, f32, {glsl, GLSLstd450FClamp, raw, m.constant_f32(min_level), m.constant_f32(max_level)});
        f[k] = m.op(spv::OpSelect, f32, {m.op(spv::OpFOrdGreaterThan, bool_t, {raw, m.constant_f32(0.0f)}), clamped, raw});
    }
    const uint32_t f_out = m.type_pointer(spv::StorageClassOutput, f32);
    auto set = [&](uint32_t var, uint32_t k, uint32_t value) {
        m.op_void(spv::OpStore, {m.op(spv::OpAccessChain, f_out, {var, m.constant_u32(k)}), value});
    };
    const uint32_t type = tf_param & 3u;
    if (type == 0) {  // isoline: the ring has the two outer factors swapped
        set(outer, 0, f[1]);
        set(outer, 1, f[0]);
    } else if (type == 1) {  // triangle: three edges, then the inside
        for (uint32_t k = 0; k < 3; ++k) set(outer, k, f[k]);
        set(inner, 0, f[3]);
    } else {  // quad: four edges, then the two insides
        for (uint32_t k = 0; k < 4; ++k) set(outer, k, f[k]);
        set(inner, 0, f[4]);
        set(inner, 1, f[5]);
    }
    m.op_void(spv::OpReturn, {});
    m.end_function();
    m.entry_point(spv::ExecutionModelTessellationControl, main, "main", interface_vars);
    m.execution_mode(main, spv::ExecutionModeOutputVertices, {std::max(output_cp, 1u)});
    return m.assemble();
}

}  // namespace ps4::gcn
