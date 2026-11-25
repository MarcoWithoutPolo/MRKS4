// GCN -> SPIR-V shader translation (see include/ps4/gcn_translate.h and docs/gpu.md).
//
// Instruction semantics are those of AMD's Sea Islands ISA (chapter 13 descriptions); the
// buffer address rule and descriptor fields are from its section 8 (V#: base [47:0], stride
// [61:48]; address = base + soffset + offset + voffset + stride * index).

#include "ps4/gcn_translate.h"

#include <spirv/unified1/GLSL.std.450.h>

#include <cstdio>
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
        if (code == op::kExecLo || code == op::kExecHi) not_translated(in, "writes EXEC");
        full_.erase(code & ~1u);  // the pair no longer holds a known full mask
        m_.op_void(spv::OpStore, {sgpr_var(in, code), value});
        if (code <= op::kSgprLast) sources_[code] = source;
    }
    std::optional<DwordSource> source_of(uint32_t code) const {
        return code <= op::kSgprLast ? sources_[code] : std::nullopt;
    }
    void write_vgpr(uint32_t index, uint32_t value) { m_.op_void(spv::OpStore, {vgpr_var(index), value}); }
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
        if (in.clamp) value = ext(GLSLstd450FClamp, f32_, {value, f(0.0f), f(1.0f)});
        write_vgpr(in.dst, to_u(value));
    }
    void dst_u(const Instruction& in, uint32_t value) {
        if (in.clamp || in.omod != 0) not_translated(in, "output modifiers on an integer result");
        write_vgpr(in.dst, value);
    }

    // ---- resources ----
    uint32_t constant_word(uint32_t index);
    std::vector<DwordSource> descriptor(const Instruction& in, uint32_t sgpr, uint32_t count, const char* what);
    uint32_t specialize(const Instruction& in, const DwordSource& source, uint32_t mask);
    uint32_t buffer_var(const Instruction& in, uint32_t sgpr);
    uint32_t load_dword(uint32_t buffer, uint32_t byte_offset);
    uint32_t image_var(const Instruction& in, uint32_t sgpr);
    uint32_t sampler_var(const Instruction& in, uint32_t sgpr);

    // ---- instructions ----
    void scalar(const Instruction& in);
    void smrd(const Instruction& in);
    void vector_alu(const Instruction& in, const std::string& name);
    void interp(const Instruction& in);
    void buffer_load(const Instruction& in, const std::string& name);
    void image(const Instruction& in, const std::string& name);
    void export_(const Instruction& in);
    bool step(const Instruction& in);  // true at the end of the program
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
    uint32_t position_ = 0, vertex_index_ = 0;
    uint32_t runtime_array_ = 0;
    uint32_t next_binding_ = 1;
    std::optional<DwordSource> sources_[op::kSgprLast + 1];  // where each SGPR's value comes from
    std::vector<uint32_t> slot_values_;                      // table words for opt_.draw
    bool in_fetch_ = false;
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
std::vector<uint32_t> key_of(const std::vector<DwordSource>& words) {
    std::vector<uint32_t> key;
    for (const DwordSource& w : words) key.push_back((static_cast<uint32_t>(w.kind) << 24) | w.index);
    return key;
}
}  // namespace

uint32_t Translator::buffer_var(const Instruction& in, uint32_t sgpr) {
    const auto words = descriptor(in, sgpr, 4, "buffer descriptor");
    const auto it = buffers_.find(key_of(words));
    if (it != buffers_.end()) return it->second;
    if (runtime_array_ == 0) {
        runtime_array_ = m_.type_runtime_array(u32_);
        m_.decorate(runtime_array_, spv::DecorationArrayStride, {4});
    }
    const uint32_t block = m_.type_struct({runtime_array_});
    m_.decorate(block, spv::DecorationBlock);
    m_.member_decorate(block, 0, spv::DecorationOffset, {0});
    m_.member_decorate(block, 0, spv::DecorationNonWritable);
    const uint32_t var = m_.variable(m_.type_pointer(spv::StorageClassStorageBuffer, block), spv::StorageClassStorageBuffer);
    const uint32_t binding = next_binding_++;
    m_.decorate(var, spv::DecorationDescriptorSet, {0});
    m_.decorate(var, spv::DecorationBinding, {binding});
    m_.name(var, "buffer_s" + std::to_string(sgpr));
    out_.bindings.push_back({ShaderBinding::Kind::Buffer, binding, sgpr, words});
    buffers_.emplace(key_of(words), var);  // SPIR-V 1.3 entry interfaces list only Input / Output variables
    return var;
}

uint32_t Translator::load_dword(uint32_t buffer, uint32_t byte_offset) {
    const uint32_t index = m_.op(spv::OpShiftRightLogical, u32_, {byte_offset, u(2)});
    const uint32_t ptr = m_.type_pointer(spv::StorageClassStorageBuffer, u32_);
    return m_.op(spv::OpLoad, u32_, {m_.op(spv::OpAccessChain, ptr, {buffer, u(0), index})});
}

uint32_t Translator::image_var(const Instruction& in, uint32_t sgpr) {
    const auto words = descriptor(in, sgpr, (in.flags & kFlagR128) ? 4 : 8, "image descriptor");
    const auto it = images_.find(key_of(words));
    if (it != images_.end()) return it->second;
    const uint32_t type = m_.type_image(f32_, spv::Dim2D, 0, 0, 0, 1, spv::ImageFormatUnknown);
    const uint32_t var = m_.variable(m_.type_pointer(spv::StorageClassUniformConstant, type), spv::StorageClassUniformConstant);
    const uint32_t binding = next_binding_++;
    m_.decorate(var, spv::DecorationDescriptorSet, {0});
    m_.decorate(var, spv::DecorationBinding, {binding});
    m_.name(var, "image_s" + std::to_string(sgpr));
    out_.bindings.push_back({ShaderBinding::Kind::Image, binding, sgpr, words});
    images_.emplace(key_of(words), var);
    return var;
}

uint32_t Translator::sampler_var(const Instruction& in, uint32_t sgpr) {
    const auto words = descriptor(in, sgpr, 4, "sampler descriptor");
    const auto it = samplers_.find(key_of(words));
    if (it != samplers_.end()) return it->second;
    const uint32_t type = m_.type_sampler();
    const uint32_t var = m_.variable(m_.type_pointer(spv::StorageClassUniformConstant, type), spv::StorageClassUniformConstant);
    const uint32_t binding = next_binding_++;
    m_.decorate(var, spv::DecorationDescriptorSet, {0});
    m_.decorate(var, spv::DecorationBinding, {binding});
    m_.name(var, "sampler_s" + std::to_string(sgpr));
    out_.bindings.push_back({ShaderBinding::Kind::Sampler, binding, sgpr, words});
    samplers_.emplace(key_of(words), var);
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
    m_.decorate(var, spv::DecorationLocation, {location});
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
    if (name == "S_MOV_B32") {
        write_sgpr(in, in.dst, read(in, in.src[0]), source_of(in.src[0]));
        return;
    }
    if (name == "S_MOVK_I32") {
        write_sgpr(in, in.dst, u(static_cast<uint32_t>(in.simm16)));
        return;
    }
    if (name == "S_MOV_B64" || name == "S_WQM_B64") {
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
            } else not_translated(in);
            write_scc(m_.op(spv::OpINotEqual, bool_, {r, u(0)}));
        }
        write_sgpr(in, in.dst, r);
        return;
    }
    not_translated(in);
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
        if (!in.imm) not_translated(in, "table offset in an SGPR");
        const uint32_t first = out_.loaded_words;
        if (16 + first + count > kConstantWords) not_translated(in, "more than " + std::to_string(kConstantWords - 16) + " table words");
        out_.loads.push_back({*lo, *hi, in.offset * 4, count, first});
        out_.loaded_words += count;
        if (opt_.draw != nullptr) {
            std::string error;
            if (!evaluate_loads(out_, *opt_.draw, slot_values_, &error)) not_translated(in, error);
        }
        for (unsigned i = 0; i < count; ++i) {
            write_sgpr(in, in.dst + i, constant_word(16 + first + i), DwordSource{DwordSource::Kind::Loaded, first + i});
        }
        return;
    }
    const uint32_t buffer = buffer_var(in, in.sbase);
    // Immediate offsets count dwords, SGPR offsets bytes.
    const uint32_t base = in.imm ? u(in.offset * 4) : read(in, in.offset);
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t address = m_.op(spv::OpIAdd, u32_, {base, u(4 * i)});
        write_sgpr(in, in.dst + i, load_dword(buffer, address));
    }
}

void Translator::vector_alu(const Instruction& in, const std::string& name) {
    auto F = [&](int i) { return src_f(in, i); };
    auto U = [&](int i) { return src_u(in, i); };
    auto fop = [&](spv::Op o, uint32_t a, uint32_t b) { return m_.op(o, f32_, {a, b}); };
    auto uop = [&](spv::Op o, uint32_t a, uint32_t b) { return m_.op(o, u32_, {a, b}); };
    auto shift_amount = [&](uint32_t v) { return uop(spv::OpBitwiseAnd, v, u(31)); };

    if (name == "V_NOP") return;
    if (name == "V_MOV_B32") return dst_u(in, U(0));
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
    if (name == "V_MAD_F32") return dst_f(in, fop(spv::OpFAdd, fop(spv::OpFMul, F(0), F(1)), F(2)));
    if (name == "V_FMA_F32") return dst_f(in, ext(GLSLstd450Fma, f32_, {F(0), F(1), F(2)}));
    if (name == "V_MADMK_F32") return dst_f(in, fop(spv::OpFAdd, fop(spv::OpFMul, F(0), to_f(u(in.literal))), F(1)));
    if (name == "V_MADAK_F32") return dst_f(in, fop(spv::OpFAdd, fop(spv::OpFMul, F(0), F(1)), to_f(u(in.literal))));
    if (name == "V_MIN_F32") return dst_f(in, ext(GLSLstd450FMin, f32_, {F(0), F(1)}));
    if (name == "V_MAX_F32") return dst_f(in, ext(GLSLstd450FMax, f32_, {F(0), F(1)}));
    if (name == "V_MIN3_F32") return dst_f(in, ext(GLSLstd450FMin, f32_, {ext(GLSLstd450FMin, f32_, {F(0), F(1)}), F(2)}));
    if (name == "V_MAX3_F32") return dst_f(in, ext(GLSLstd450FMax, f32_, {ext(GLSLstd450FMax, f32_, {F(0), F(1)}), F(2)}));
    if (name == "V_MED3_F32") {
        const uint32_t a = F(0), b = F(1), c = F(2);
        const uint32_t lo = ext(GLSLstd450FMin, f32_, {a, b}), hi = ext(GLSLstd450FMax, f32_, {a, b});
        return dst_f(in, ext(GLSLstd450FMax, f32_, {lo, ext(GLSLstd450FMin, f32_, {hi, c})}));
    }
    if (name == "V_RCP_F32") return dst_f(in, fop(spv::OpFDiv, f(1.0f), F(0)));
    if (name == "V_RSQ_F32") return dst_f(in, ext(GLSLstd450InverseSqrt, f32_, {F(0)}));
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
    if (name == "V_CVT_I32_F32") return dst_u(in, to_u(m_.op(spv::OpConvertFToS, i32_, {F(0)})));
    if (name == "V_CVT_U32_F32") {
        return dst_u(in, m_.op(spv::OpConvertFToU, u32_, {ext(GLSLstd450FMax, f32_, {F(0), f(0.0f)})}));
    }
    if (name == "V_CVT_FLR_I32_F32") return dst_u(in, to_u(m_.op(spv::OpConvertFToS, i32_, {ext(GLSLstd450Floor, f32_, {F(0)})})));
    if (name == "V_CVT_RPI_I32_F32") {
        return dst_u(in, to_u(m_.op(spv::OpConvertFToS, i32_, {ext(GLSLstd450Floor, f32_, {fop(spv::OpFAdd, F(0), f(0.5f))})})));
    }
    for (unsigned b = 0; b < 4; ++b) {
        if (name == "V_CVT_F32_UBYTE" + std::to_string(b)) {
            const uint32_t byte = m_.op(spv::OpBitFieldUExtract, u32_, {U(0), u(8 * b), u(8)});
            return dst_f(in, m_.op(spv::OpConvertUToF, f32_, {byte}));
        }
    }
    if (name == "V_CVT_PKRTZ_F16_F32") {
        // Packs S0 into the low and S1 into the high half. The rounding of packHalf2x16 is not
        // specified as toward zero; the difference is one half-float ulp at most.
        const uint32_t pair = m_.op(spv::OpCompositeConstruct, v2f_, {F(0), F(1)});
        return dst_u(in, ext(GLSLstd450PackHalf2x16, u32_, {pair}));
    }
    // Integer and bit operations.
    if (name == "V_AND_B32") return dst_u(in, uop(spv::OpBitwiseAnd, U(0), U(1)));
    if (name == "V_OR_B32") return dst_u(in, uop(spv::OpBitwiseOr, U(0), U(1)));
    if (name == "V_XOR_B32") return dst_u(in, uop(spv::OpBitwiseXor, U(0), U(1)));
    if (name == "V_NOT_B32") return dst_u(in, m_.op(spv::OpNot, u32_, {U(0)}));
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
    if (name == "V_MUL_U32_U24") {
        const uint32_t mask = u(0xFFFFFF);
        return dst_u(in, uop(spv::OpIMul, uop(spv::OpBitwiseAnd, U(0), mask), uop(spv::OpBitwiseAnd, U(1), mask)));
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
    const uint32_t var = input_var(in.attr);
    if (std::string(in.name) == "V_INTERP_MOV_F32") m_.decorate(var, spv::DecorationFlat);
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
        default: throw std::runtime_error("GCN translate: descriptor channel select " +
                                          std::to_string((dst_sel >> (3 * channel)) & 7u));
    }
}

uint32_t Translator::typed_component(const Instruction& in, uint32_t buffer, uint32_t address, unsigned index,
                                     uint32_t dfmt, uint32_t nfmt) {
    // DFMT: 1 8, 2 16, 3 8_8, 4 32, 5 16_16, 10 8_8_8_8, 11 32_32, 12 16_16_16_16, 13 32_32_32,
    // 14 32_32_32_32. NFMT: 0 unorm, 1 snorm, 2 uscaled, 3 sscaled, 4 uint, 5 sint, 6 snorm_ogl,
    // 7 float.
    unsigned components = 0, bits = 0;
    if (dfmt == 9) {
        // 2_10_10_10: one dword, components listed from the most significant bit down, so
        // X [9:0], Y [19:10], Z [29:20], W [31:30] (docs/gpu.md).
        static const unsigned offsets[4] = {0, 10, 20, 30}, widths[4] = {10, 10, 10, 2};
        const uint32_t word = load_dword(buffer, address);
        return convert_component(in, word, u(offsets[index]), widths[index], nfmt);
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
        not_translated(in, "32-bit normalized or scaled data");
    }
    const uint32_t shift = m_.op(spv::OpShiftLeftLogical, u32_, {m_.op(spv::OpBitwiseAnd, u32_, {byte, u(3)}), u(3)});
    return convert_component(in, word, shift, bits, nfmt);
}

uint32_t Translator::convert_component(const Instruction& in, uint32_t word, uint32_t shift, unsigned bits, uint32_t nfmt) {
    const uint32_t raw = m_.op(spv::OpBitFieldUExtract, u32_, {word, shift, u(bits)});
    const uint32_t sraw = m_.op(spv::OpBitFieldSExtract, i32_, {to_i(word), shift, u(bits)});
    const float max_u = static_cast<float>((1u << bits) - 1), max_s = static_cast<float>((1u << (bits - 1)) - 1);
    switch (nfmt) {
        case 0: return to_u(m_.op(spv::OpFDiv, f32_, {m_.op(spv::OpConvertUToF, f32_, {raw}), f(max_u)}));
        case 1: return to_u(ext(GLSLstd450FMax, f32_, {m_.op(spv::OpFDiv, f32_, {m_.op(spv::OpConvertSToF, f32_, {sraw}), f(max_s)}), f(-1.0f)}));
        case 2: return to_u(m_.op(spv::OpConvertUToF, f32_, {raw}));
        case 3: return to_u(m_.op(spv::OpConvertSToF, f32_, {sraw}));
        case 4: return raw;
        case 5: return to_u(sraw);
        case 6:  // SNORM_OGL: OpenGL's legacy signed-normalized mapping, (2c + 1) / (2^b - 1)
            return to_u(m_.op(spv::OpFDiv, f32_,
                              {m_.op(spv::OpFAdd, f32_, {m_.op(spv::OpFMul, f32_, {m_.op(spv::OpConvertSToF, f32_, {sraw}), f(2.0f)}), f(1.0f)}),
                               f(max_u)}));
        case 7:
            if (bits != 16) not_translated(in, "8-bit float data");
            return to_u(m_.op(spv::OpCompositeExtract, f32_, {ext(GLSLstd450UnpackHalf2x16, v2f_, {raw}), 0}));
        default: not_translated(in, "number format " + std::to_string(nfmt));
    }
}

void Translator::buffer_load(const Instruction& in, const std::string& name) {
    if (in.flags & (kFlagAddr64 | kFlagLds | kFlagTfe)) not_translated(in, "ADDR64, LDS or TFE addressing");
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
    if (in.format == Format::MTBUF) {
        if (name.rfind("TBUFFER_LOAD_FORMAT_", 0) != 0) not_translated(in, "buffer stores");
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
        uint32_t raw[4];
        for (unsigned i = 0; i < 4; ++i) raw[i] = typed_component(in, buffer, address, i, dfmt, nfmt);
        const unsigned count = static_cast<unsigned>(name.size() - std::string("BUFFER_LOAD_FORMAT_").size());
        for (unsigned i = 0; i < count; ++i) write_vgpr(in.vdata + i, swizzle(raw, w3 & 0xFFFu, i, nfmt != 4 && nfmt != 5));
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

void Translator::image(const Instruction& in, const std::string& name) {
    if (name != "IMAGE_SAMPLE" && name != "IMAGE_SAMPLE_LZ") not_translated(in);
    if (in.flags & (kFlagDa | kFlagTfe | kFlagLwe | kFlagUnorm)) not_translated(in, "array, unnormalized or TFE sampling");
    const uint32_t image_type = m_.type_image(f32_, spv::Dim2D, 0, 0, 0, 1, spv::ImageFormatUnknown);
    const uint32_t img = m_.op(spv::OpLoad, image_type, {image_var(in, in.srsrc)});
    const uint32_t smp = m_.op(spv::OpLoad, m_.type_sampler(), {sampler_var(in, in.ssamp)});
    const uint32_t combined = m_.op(spv::OpSampledImage, m_.type_sampled_image(image_type), {img, smp});
    const uint32_t coord = m_.op(spv::OpCompositeConstruct, v2f_,
                                 {to_f(m_.op(spv::OpLoad, u32_, {vgpr_var(in.vaddr)})),
                                  to_f(m_.op(spv::OpLoad, u32_, {vgpr_var(in.vaddr + 1u)}))});
    uint32_t texel;
    if (name == "IMAGE_SAMPLE" && opt_.kind == ShaderKind::Pixel) {
        texel = m_.op(spv::OpImageSampleImplicitLod, v4f_, {combined, coord});
    } else {  // no derivatives outside pixel shaders: level 0
        texel = m_.op(spv::OpImageSampleExplicitLod, v4f_, {combined, coord, spv::ImageOperandsLodMask, f(0.0f)});
    }
    uint32_t raw[4];
    for (unsigned c = 0; c < 4; ++c) raw[c] = to_u(m_.op(spv::OpCompositeExtract, f32_, {texel, c}));
    uint32_t dst_sel = 04 | (05 << 3) | (06 << 6) | (07 << 9);  // R, G, B, A
    if (opt_.draw != nullptr) {
        // T# word 3: dst_sel [11:0], type [31:28] (9 = 2D).
        const auto words = descriptor(in, in.srsrc, (in.flags & kFlagR128) ? 4 : 8, "image descriptor");
        const uint32_t w3 = specialize(in, words[3], 0xF0000FFFu);
        if ((w3 >> 28) != 9) not_translated(in, "image type " + std::to_string(w3 >> 28));
        dst_sel = w3 & 0xFFFu;
    }
    unsigned out = 0;
    for (unsigned c = 0; c < 4; ++c) {
        if ((in.dmask >> c) & 1u) write_vgpr(in.vdata + out++, swizzle(raw, dst_sel, c, true));
    }
}

void Translator::export_(const Instruction& in) {
    const unsigned target = in.exp_target;
    if (target == 9) return;  // null export: no colour output
    uint32_t c[4];
    auto vg = [&](unsigned r) { return m_.op(spv::OpLoad, u32_, {vgpr_var(r)}); };
    if (in.exp_compr) {
        // Two registers, each holding two packed half floats.
        for (unsigned pair = 0; pair < 2; ++pair) {
            const bool enabled = ((in.exp_en >> (2 * pair)) & 3u) != 0;
            const uint32_t halves = enabled ? ext(GLSLstd450UnpackHalf2x16, v2f_, {vg(in.exp_src[pair])})
                                            : m_.constant_composite(v2f_, {f(0.0f), f(0.0f)});
            c[2 * pair] = m_.op(spv::OpCompositeExtract, f32_, {halves, 0});
            c[2 * pair + 1] = m_.op(spv::OpCompositeExtract, f32_, {halves, 1});
        }
    } else {
        for (unsigned i = 0; i < 4; ++i) c[i] = (in.exp_en >> i) & 1u ? to_f(vg(in.exp_src[i])) : f(0.0f);
    }
    const uint32_t value = m_.op(spv::OpCompositeConstruct, v4f_, {c[0], c[1], c[2], c[3]});
    uint32_t var = 0;
    if (opt_.kind == ShaderKind::Vertex && target == 12) {
        if (position_ == 0) {
            position_ = m_.variable(m_.type_pointer(spv::StorageClassOutput, v4f_), spv::StorageClassOutput);
            m_.decorate(position_, spv::DecorationBuiltIn, {spv::BuiltInPosition});
            interface_.push_back(position_);
        }
        var = position_;
    } else if (opt_.kind == ShaderKind::Vertex && target >= 32 && target <= 63) {
        var = output_var(params_, target - 32, "param");
        out_.param_exports |= 1u << (target - 32);
    } else if (opt_.kind == ShaderKind::Pixel && target <= 7) {
        var = output_var(colours_, target, "mrt");
        out_.colour_targets |= 1u << target;
    } else {
        not_translated(in, "export target " + std::to_string(target));
    }
    m_.op_void(spv::OpStore, {var, value});
}

bool Translator::step(const Instruction& in) {
    const std::string name = in.name;
    switch (in.format) {
        case Format::SOPP:
            if (name == "S_ENDPGM") return true;
            if (name.rfind("S_CBRANCH", 0) == 0 || name == "S_BRANCH") not_translated(in, "control flow");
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
        case Format::VOPC: not_translated(in, "vector compares write per-lane masks (control flow)");
        case Format::VINTRP: interp(in); return false;
        case Format::MUBUF:
        case Format::MTBUF: buffer_load(in, name); return false;
        case Format::MIMG: image(in, name); return false;
        case Format::EXP: export_(in); return false;
        default: not_translated(in);
    }
}

Translation Translator::run(const std::vector<Instruction>& program) {
    if (opt_.user_sgprs > 16) throw std::invalid_argument("GCN translate: more than 16 user-data SGPRs");
    m_.capability(spv::CapabilityShader);
    glsl_ = m_.ext_inst_import("GLSL.std.450");
    m_.memory_model(spv::AddressingModelLogical, spv::MemoryModelGLSL450);
    void_ = m_.type_void();
    bool_ = m_.type_bool();
    u32_ = m_.type_int(32, false);
    i32_ = m_.type_int(32, true);
    f32_ = m_.type_float(32);
    v2f_ = m_.type_vector(f32_, 2);
    v4f_ = m_.type_vector(f32_, 4);
    v4u_ = m_.type_vector(u32_, 4);

    // Constants: binding 0, user data then table-load words, as uvec4s.
    const uint32_t ud_array = m_.type_array(v4u_, kConstantWords / 4);
    m_.decorate(ud_array, spv::DecorationArrayStride, {16});
    const uint32_t ud_block = m_.type_struct({ud_array});
    m_.decorate(ud_block, spv::DecorationBlock);
    m_.member_decorate(ud_block, 0, spv::DecorationOffset, {0});
    constants_ = m_.variable(m_.type_pointer(spv::StorageClassUniform, ud_block), spv::StorageClassUniform);
    m_.decorate(constants_, spv::DecorationDescriptorSet, {0});
    m_.decorate(constants_, spv::DecorationBinding, {0});
    m_.name(constants_, "constants");
    out_.bindings.push_back({ShaderBinding::Kind::Constants, 0, 0, {}});

    const uint32_t main = m_.begin_function(void_, m_.type_function(void_, {}));
    m_.block();
    for (uint32_t i = 0; i < opt_.user_sgprs; ++i) {
        m_.op_void(spv::OpStore, {sgpr_var(program.front(), i), constant_word(i)});
        sources_[i] = DwordSource{DwordSource::Kind::UserData, i};
    }
    m_.op_void(spv::OpStore, {sgpr_var(program.front(), op::kExecLo), u(0xFFFFFFFFu)});
    m_.op_void(spv::OpStore, {sgpr_var(program.front(), op::kExecHi), u(0xFFFFFFFFu)});
    if (opt_.kind == ShaderKind::Vertex) {  // v0: the vertex index
        vertex_index_ = m_.variable(m_.type_pointer(spv::StorageClassInput, i32_), spv::StorageClassInput);
        m_.decorate(vertex_index_, spv::DecorationBuiltIn, {spv::BuiltInVertexIndex});
        interface_.push_back(vertex_index_);
        write_vgpr(0, to_u(m_.op(spv::OpLoad, i32_, {vertex_index_})));
    }

    bool ended = false;
    for (const Instruction& in : program) {
        if ((ended = step(in))) break;
    }
    if (!ended) throw std::runtime_error("GCN translate: program without S_ENDPGM");
    m_.op_void(spv::OpReturn, {});
    m_.end_function();
    if (opt_.kind == ShaderKind::Vertex) {
        m_.entry_point(spv::ExecutionModelVertex, main, "main", interface_);
    } else {
        m_.entry_point(spv::ExecutionModelFragment, main, "main", interface_);
        m_.execution_mode(main, spv::ExecutionModeOriginUpperLeft);
    }
    out_.spirv = m_.assemble();
    return std::move(out_);
}

}  // namespace

bool evaluate_loads(const Translation& t, const DrawValues& draw, std::vector<uint32_t>& words, std::string* error) {
    words.assign(t.loaded_words, 0);
    auto value = [&](const DwordSource& s) {
        return s.kind == DwordSource::Kind::UserData ? draw.user_data[s.index & 15] : words.at(s.index);
    };
    for (const TableLoad& load : t.loads) {
        const uint64_t base = (static_cast<uint64_t>(value(load.address_hi) & 0xFFFFu) << 32) | value(load.address_lo);
        const uint64_t address = base + load.byte_offset;
        if (base == 0 || address % 4 != 0 || !draw.read_memory ||
            !draw.read_memory(address, load.count, words.data() + load.first_slot)) {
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
        const uint32_t v = sp.source.kind == DwordSource::Kind::UserData ? draw.user_data[sp.source.index & 15]
                                                                          : (sp.source.index < words.size() ? words[sp.source.index] : 0u);
        if ((v & sp.mask) != sp.value) return false;
    }
    return true;
}

Translation translate(const std::vector<Instruction>& program, const TranslateOptions& options) {
    if (program.empty()) throw std::invalid_argument("GCN translate: empty program");
    return Translator(options).run(program);
}

}  // namespace ps4::gcn
