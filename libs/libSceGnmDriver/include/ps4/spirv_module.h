#pragma once
// SPIR-V module builder for the GCN shader translator (stage G3, docs/gpu.md).
//
// Collects a module's instructions in the section order the SPIR-V specification requires
// (capabilities, extensions, imports, memory model, entry points, execution modes, debug names,
// decorations, types / constants / global variables, functions) and assembles the binary.
// Types and scalar constants are de-duplicated, as SPIR-V requires for non-aggregate types.
// Enum values come from Khronos' SPIRV-Headers (spirv/unified1/spirv.hpp).

#include <cstdint>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

#include <spirv/unified1/spirv.hpp>

#include "ps4/common.hpp"

namespace ps4::spirv {

class PS4_API Module {
public:
    Module();

    /// A fresh result id.
    uint32_t id() { return bound_++; }

    void capability(spv::Capability cap);
    void extension(const std::string& name);
    uint32_t ext_inst_import(const std::string& name);
    void memory_model(spv::AddressingModel addressing, spv::MemoryModel memory);
    void entry_point(spv::ExecutionModel model, uint32_t function, const std::string& name,
                     const std::vector<uint32_t>& interface);
    void execution_mode(uint32_t function, spv::ExecutionMode mode, std::initializer_list<uint32_t> literals = {});
    void name(uint32_t target, const std::string& name);
    void decorate(uint32_t target, spv::Decoration decoration, std::initializer_list<uint32_t> literals = {});
    void member_decorate(uint32_t type, uint32_t member, spv::Decoration decoration,
                         std::initializer_list<uint32_t> literals = {});

    // Types (de-duplicated, except structs, which are distinct by identity).
    uint32_t type_void();
    uint32_t type_bool();
    uint32_t type_int(uint32_t width, bool is_signed);
    uint32_t type_float(uint32_t width);
    uint32_t type_vector(uint32_t component, uint32_t count);
    uint32_t type_array(uint32_t element, uint32_t length);  // length: a literal count
    uint32_t type_runtime_array(uint32_t element);
    uint32_t type_struct(const std::vector<uint32_t>& members);
    uint32_t type_pointer(spv::StorageClass storage, uint32_t pointee);
    uint32_t type_function(uint32_t result, const std::vector<uint32_t>& params);
    uint32_t type_image(uint32_t sampled_type, spv::Dim dim, uint32_t depth, uint32_t arrayed, uint32_t ms,
                        uint32_t sampled, spv::ImageFormat format);
    uint32_t type_sampler();
    uint32_t type_sampled_image(uint32_t image);

    // Constants (scalars de-duplicated).
    uint32_t constant_u32(uint32_t value);
    uint32_t constant_i32(int32_t value);
    uint32_t constant_f32(float value);
    uint32_t constant_bool(bool value);
    uint32_t constant_composite(uint32_t type, const std::vector<uint32_t>& constituents);

    /// A module-scope variable (Function-storage variables go through local_variable()).
    uint32_t variable(uint32_t pointer_type, spv::StorageClass storage, uint32_t initializer = 0);

    // Functions. Instructions emitted between begin_function and end_function belong to it;
    // local_variable() places OpVariable at the start of the first block, as SPIR-V requires.
    uint32_t begin_function(uint32_t result_type, uint32_t function_type,
                            spv::FunctionControlMask control = spv::FunctionControlMaskNone);
    uint32_t local_variable(uint32_t pointer_type);
    /// Starts a block with a fresh label (or `label` if given) and returns the label id.
    uint32_t block(uint32_t label = 0);
    /// An instruction with a result: emits `op result_type result operands...`, returns result.
    uint32_t op(spv::Op op, uint32_t result_type, std::initializer_list<uint32_t> operands);
    uint32_t op(spv::Op op, uint32_t result_type, const std::vector<uint32_t>& operands);
    /// With `on`, every float add, subtract, multiply, divide and negate emitted from here on is
    /// decorated NoContraction: the driver may not fuse a multiply and an add into one FMA, so
    /// the same arithmetic rounds the same way in every program (see Translator, vertex
    /// shaders).
    void exact_arithmetic(bool on) { exact_ = on; }
    /// An instruction without a result (stores, branches, returns...).
    void op_void(spv::Op op, std::initializer_list<uint32_t> operands);
    void op_void(spv::Op op, const std::vector<uint32_t>& operands);
    void end_function();

    /// The assembled module (header + sections).
    std::vector<uint32_t> assemble() const;

    /// Encodes a string as SPIR-V literal words (UTF-8, NUL-terminated, zero-padded).
    static std::vector<uint32_t> string_words(const std::string& s);

private:
    static void emit(std::vector<uint32_t>& section, spv::Op op, const std::vector<uint32_t>& operands);
    uint32_t type(spv::Op op, const std::vector<uint32_t>& operands);  // de-duplicated

    uint32_t bound_ = 1;
    std::vector<uint32_t> capabilities_, extensions_, imports_, memory_model_, entry_points_, execution_modes_,
        debug_, annotations_, globals_, functions_;
    std::vector<uint32_t> function_vars_;  // OpVariables of the open function, spliced in at end_function
    std::vector<uint32_t> function_body_;
    std::size_t first_block_end_ = 0;      // where the first block's label ends in function_body_
    bool in_function_ = false;
    bool exact_ = false;  // see exact_arithmetic
    std::map<std::vector<uint32_t>, uint32_t> types_;      // op + operands -> id
    std::map<std::vector<uint32_t>, uint32_t> constants_;  // type, op, value -> id
    std::map<std::string, uint32_t> imports_by_name_;
    std::vector<uint32_t> seen_capabilities_;
};

}  // namespace ps4::spirv
