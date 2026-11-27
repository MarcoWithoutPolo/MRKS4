// The compute program of ps4/gnm_quads.h.

#include "ps4/gnm_quads.h"

#include <spirv/unified1/GLSL.std.450.h>

#include "ps4/spirv_module.h"

namespace ps4::gnm {

std::vector<uint32_t> quad_list_arguments_spirv() {
    spirv::Module m;
    m.capability(spv::CapabilityShader);
    const uint32_t glsl = m.ext_inst_import("GLSL.std.450");
    m.memory_model(spv::AddressingModelLogical, spv::MemoryModelGLSL450);
    const uint32_t void_t = m.type_void(), u32 = m.type_int(32, false);
    // Both buffers: a block holding dwords.
    const uint32_t dwords = m.type_runtime_array(u32);
    m.decorate(dwords, spv::DecorationArrayStride, {4});
    const uint32_t block = m.type_struct({dwords});
    m.decorate(block, spv::DecorationBlock);
    m.member_decorate(block, 0, spv::DecorationOffset, {0});
    const uint32_t block_ptr = m.type_pointer(spv::StorageClassStorageBuffer, block);
    const uint32_t source = m.variable(block_ptr, spv::StorageClassStorageBuffer);
    m.decorate(source, spv::DecorationDescriptorSet, {0});
    m.decorate(source, spv::DecorationBinding, {0});
    const uint32_t target = m.variable(block_ptr, spv::StorageClassStorageBuffer);
    m.decorate(target, spv::DecorationDescriptorSet, {0});
    m.decorate(target, spv::DecorationBinding, {1});
    // Push constants: where the arguments are, where to write, the quad limit, indexed (0 / 1).
    const uint32_t constants_t = m.type_struct({u32, u32, u32, u32});
    m.decorate(constants_t, spv::DecorationBlock);
    for (uint32_t i = 0; i < 4; ++i) m.member_decorate(constants_t, i, spv::DecorationOffset, {4 * i});
    const uint32_t constants = m.variable(m.type_pointer(spv::StorageClassPushConstant, constants_t), spv::StorageClassPushConstant);

    const uint32_t fn = m.begin_function(void_t, m.type_function(void_t, {}));
    m.block();
    const uint32_t constant_ptr = m.type_pointer(spv::StorageClassPushConstant, u32);
    const uint32_t dword_ptr = m.type_pointer(spv::StorageClassStorageBuffer, u32);
    auto constant = [&](uint32_t i) {
        return m.op(spv::OpLoad, u32, {m.op(spv::OpAccessChain, constant_ptr, {constants, m.constant_u32(i)})});
    };
    const uint32_t from = constant(0), to = constant(1), limit = constant(2), indexed = constant(3);
    // Argument i, or i + 1 with indices (never a dword the arguments do not have).
    auto argument = [&](uint32_t i, bool shifts = false) {
        uint32_t at = m.op(spv::OpIAdd, u32, {from, m.constant_u32(i)});
        if (shifts) at = m.op(spv::OpIAdd, u32, {at, indexed});
        return m.op(spv::OpLoad, u32, {m.op(spv::OpAccessChain, dword_ptr, {source, m.constant_u32(0), at})});
    };
    auto write = [&](uint32_t i, uint32_t value) {
        const uint32_t at = m.op(spv::OpIAdd, u32, {to, m.constant_u32(i)});
        m.op_void(spv::OpStore, {m.op(spv::OpAccessChain, dword_ptr, {target, m.constant_u32(0), at}), value});
    };
    const uint32_t quads = m.op(spv::OpExtInst, u32,
                                {glsl, static_cast<uint32_t>(GLSLstd450UMin),
                                 m.op(spv::OpShiftRightLogical, u32, {argument(0), m.constant_u32(2)}), limit});
    write(0, m.op(spv::OpIMul, u32, {quads, m.constant_u32(6)}));
    write(1, argument(1));
    // First index: 0, or the title's moved to the rearranged indices (times `indexed`).
    const uint32_t first = m.op(spv::OpIMul, u32, {m.op(spv::OpShiftRightLogical, u32, {argument(2), m.constant_u32(2)}), m.constant_u32(6)});
    write(2, m.op(spv::OpIMul, u32, {first, indexed}));
    write(3, argument(2, true));
    write(4, argument(3, true));
    m.op_void(spv::OpReturn, {});
    m.end_function();
    m.entry_point(spv::ExecutionModelGLCompute, fn, "main", {});
    m.execution_mode(fn, spv::ExecutionModeLocalSize, {1, 1, 1});
    return m.assemble();
}

}  // namespace ps4::gnm
