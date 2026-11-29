// Tests for the SPIR-V module builder (libSceGnmDriver, include/ps4/spirv_module.h).

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

#include "ps4/gnm_quads.h"
#include "ps4/spirv_module.h"
#include "spirv_validate.hpp"
#include "test_framework.hpp"

namespace {

struct Inst {
    uint32_t op;
    std::vector<uint32_t> operands;
};

// Splits a module's words after the 5-word header into instructions; every word must belong
// to exactly one instruction.
std::vector<Inst> instructions(const std::vector<uint32_t>& m) {
    std::vector<Inst> out;
    std::size_t i = 5;
    while (i < m.size()) {
        const uint32_t count = m[i] >> 16;
        if (count == 0 || i + count > m.size()) throw std::runtime_error("bad word count");
        out.push_back({m[i] & 0xFFFFu, std::vector<uint32_t>(m.begin() + i + 1, m.begin() + i + count)});
        i += count;
    }
    return out;
}

std::size_t first(const std::vector<Inst>& v, spv::Op op) {
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (v[i].op == static_cast<uint32_t>(op)) return i;
    }
    return v.size();
}

// A fragment shader writing a constant colour: the shape the translator produces.
std::vector<uint32_t> constant_colour_shader(ps4::spirv::Module& m) {
    m.capability(spv::CapabilityShader);
    m.capability(spv::CapabilityShader);  // repeated capabilities are emitted once
    const uint32_t glsl = m.ext_inst_import("GLSL.std.450");
    CHECK_EQ(m.ext_inst_import("GLSL.std.450"), glsl);
    m.memory_model(spv::AddressingModelLogical, spv::MemoryModelGLSL450);
    const uint32_t f32 = m.type_float(32);
    const uint32_t vec4 = m.type_vector(f32, 4);
    const uint32_t out_ptr = m.type_pointer(spv::StorageClassOutput, vec4);
    const uint32_t colour = m.variable(out_ptr, spv::StorageClassOutput);
    m.decorate(colour, spv::DecorationLocation, {0});
    m.name(colour, "mrt0");
    const uint32_t void_t = m.type_void();
    const uint32_t main = m.begin_function(void_t, m.type_function(void_t, {}));
    m.block();
    const uint32_t value = m.constant_composite(vec4, {m.constant_f32(1.0f), m.constant_f32(0.5f), m.constant_f32(0.0f),
                                                       m.constant_f32(1.0f)});
    const uint32_t tmp = m.local_variable(m.type_pointer(spv::StorageClassFunction, vec4));  // declared after code
    m.op_void(spv::OpStore, {tmp, value});
    const uint32_t loaded = m.op(spv::OpLoad, vec4, {tmp});
    m.op_void(spv::OpStore, {colour, loaded});
    m.op_void(spv::OpReturn, {});
    m.end_function();
    m.entry_point(spv::ExecutionModelFragment, main, "main", {colour});
    m.execution_mode(main, spv::ExecutionModeOriginUpperLeft);
    return m.assemble();
}

}  // namespace

TEST_CASE(module_sections_come_in_the_required_order) {
    ps4::spirv::Module m;
    const auto words = constant_colour_shader(m);  // assemble
    CHECK_EQ(words[0], spv::MagicNumber);
    CHECK_EQ(words[1], 0x00010300u);  // SPIR-V 1.3
    const auto insts = instructions(words);  // every word belongs to one instruction
    CHECK(words[3] > 10u);  // the id bound
    const std::size_t cap = first(insts, spv::OpCapability), imp = first(insts, spv::OpExtInstImport),
                      mem = first(insts, spv::OpMemoryModel), ep = first(insts, spv::OpEntryPoint),
                      mode = first(insts, spv::OpExecutionMode), name = first(insts, spv::OpName),
                      deco = first(insts, spv::OpDecorate), ty = first(insts, spv::OpTypeFloat),
                      fn = first(insts, spv::OpFunction);
    CHECK(cap < imp && imp < mem && mem < ep && ep < mode && mode < name && name < deco && deco < ty && ty < fn);
    CHECK_EQ(cap, 0u);
    std::size_t caps = 0;
    for (const auto& in : insts) caps += in.op == spv::OpCapability ? 1 : 0;
    CHECK_EQ(caps, 1u);
    // The function-local OpVariable opens the first block, though it was declared after code.
    const std::size_t label = first(insts, spv::OpLabel);
    CHECK_EQ(insts[label + 1].op, static_cast<uint32_t>(spv::OpVariable));
    CHECK_EQ(insts[label + 1].operands[2], static_cast<uint32_t>(spv::StorageClassFunction));
    CHECK_EQ(insts.back().op, static_cast<uint32_t>(spv::OpFunctionEnd));
    // Entry point name as a literal string: "main" + NUL padding in two words.
    CHECK_EQ(insts[ep].operands[2], 0x6E69616Du);  // "main"
    CHECK_EQ(insts[ep].operands[3], 0u);
}

TEST_CASE(types_and_constants_are_deduplicated) {
    ps4::spirv::Module m;
    m.memory_model(spv::AddressingModelLogical, spv::MemoryModelGLSL450);
    const uint32_t f32 = m.type_float(32);
    CHECK_EQ(m.type_float(32), f32);  // type_float
    CHECK(m.type_int(32, false) != m.type_int(32, true));  // type_int
    CHECK_EQ(m.type_vector(f32, 4), m.type_vector(f32, 4));  // type_vector
    CHECK_EQ(m.type_pointer(spv::StorageClassPrivate, f32), m.type_pointer(spv::StorageClassPrivate, f32));
    CHECK(m.type_pointer(spv::StorageClassPrivate, f32) != m.type_pointer(spv::StorageClassOutput, f32));
    CHECK(m.type_struct({f32}) != m.type_struct({f32}));  // structs are distinct by identity
    CHECK_EQ(m.constant_f32(2.0f), m.constant_f32(2.0f));  // constant_f32
    CHECK(m.constant_u32(1) != m.constant_i32(1));  // constant_u32, constant_i32: different types
    CHECK_EQ(m.constant_bool(true), m.constant_bool(true));  // constant_bool
    CHECK_EQ(m.type_array(f32, 4), m.type_array(f32, 4));  // type_array
    const uint32_t img = m.type_image(f32, spv::Dim2D, 0, 0, 0, 1, spv::ImageFormatUnknown);  // type_image
    CHECK_EQ(m.type_sampled_image(img), m.type_sampled_image(img));  // type_sampled_image
    CHECK(m.type_sampler() != 0);  // type_sampler
    CHECK(m.type_runtime_array(f32) != 0);  // type_runtime_array
    const auto words = m.assemble();
    CHECK_EQ(instructions(words).size(), 20u);  // memory model + 19 distinct types / constants
}

TEST_CASE(exact_arithmetic_forbids_fused_multiply_adds) {
    // exact_arithmetic: float arithmetic is decorated NoContraction (42), other results not.
    for (const bool exact : {false, true}) {
        ps4::spirv::Module m;
        m.capability(spv::CapabilityShader);
        m.memory_model(spv::AddressingModelLogical, spv::MemoryModelGLSL450);
        m.exact_arithmetic(exact);
        const uint32_t f32 = m.type_float(32), u32 = m.type_int(32, false);
        const uint32_t void_t = m.type_void();
        m.begin_function(void_t, m.type_function(void_t, {}));
        m.block();
        const uint32_t a = m.constant_f32(2.0f), b = m.constant_f32(3.0f);
        const uint32_t product = m.op(spv::OpFMul, f32, {a, b});
        const uint32_t sum = m.op(spv::OpFAdd, f32, {product, a});
        const uint32_t bits = m.op(spv::OpBitcast, u32, {sum});
        m.op_void(spv::OpReturn, {});
        m.end_function();
        const auto words = m.assemble();
        auto decorated = [&](uint32_t id) {
            for (const Inst& in : instructions(words)) {
                if (in.op == spv::OpDecorate && in.operands.size() == 2 && in.operands[0] == id &&
                    in.operands[1] == spv::DecorationNoContraction) {
                    return true;
                }
            }
            return false;
        };
        CHECK_EQ(decorated(product), exact);  // exact_arithmetic
        CHECK_EQ(decorated(sum), exact);
        CHECK(!decorated(bits));
    }
}

TEST_CASE(misuse_fails_loudly) {
    ps4::spirv::Module m;
    CHECK_THROWS_WITH(m.assemble(), "no memory model");
    const uint32_t v = m.type_void();
    CHECK_THROWS_WITH(m.op_void(spv::OpReturn, {}), "outside a block");
    m.begin_function(v, m.type_function(v, {}));  // begin_function
    CHECK_THROWS_WITH(m.begin_function(v, m.type_function(v, {})), "cannot nest");
    CHECK_THROWS_WITH(m.op(spv::OpLoad, v, {1}), "outside a block");
    CHECK_THROWS_WITH(m.variable(m.type_pointer(spv::StorageClassFunction, v), spv::StorageClassFunction), "local_variable");
    m.block();  // block
    m.op_void(spv::OpReturn, {});
    m.end_function();  // end_function
    CHECK_EQ(ps4::spirv::Module::string_words("abcd").size(), 2u);  // string_words: NUL needs another word
    CHECK_EQ(ps4::spirv::Module::string_words("abc").size(), 1u);
}

TEST_CASE(built_modules_pass_the_khronos_validator) {
    if (!spirv_test::validator_available()) {
        std::fprintf(stderr, "[spirv] validator unavailable: install the Vulkan SDK to check modules\n");
        return;
    }
    ps4::spirv::Module m;
    const auto words = constant_colour_shader(m);
    CHECK_EQ(spirv_test::validate(words, "constant_colour"), std::string());
    // The validator really runs: a function without a terminator is rejected.
    ps4::spirv::Module bad;
    bad.capability(spv::CapabilityShader);
    bad.memory_model(spv::AddressingModelLogical, spv::MemoryModelGLSL450);
    const uint32_t v = bad.type_void();
    const uint32_t fn = bad.begin_function(v, bad.type_function(v, {}));
    bad.block();
    bad.end_function();
    bad.entry_point(spv::ExecutionModelFragment, fn, "main", {});
    bad.execution_mode(fn, spv::ExecutionModeOriginUpperLeft);
    CHECK(!spirv_test::validate(bad.assemble(), "no_terminator").empty());
}

TEST_CASE(the_quad_list_argument_program_is_valid) {
    // The renderer's own compute program (ps4/gnm_quads.h): two storage buffers and three
    // push constants, one thread.
    const auto words = ps4::gnm::quad_list_arguments_spirv();  // quad_list_arguments_spirv
    CHECK(words.size() > 5);
    CHECK_EQ(words[0], 0x07230203u);
    if (spirv_test::validator_available()) CHECK_EQ(spirv_test::validate(words, "quad_arguments"), std::string());
}

int main() { return tf::run_all(); }
