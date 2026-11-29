// SPIR-V module builder (see include/ps4/spirv_module.h).

#include "ps4/spirv_module.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace ps4::spirv {

Module::Module() = default;

std::vector<uint32_t> Module::string_words(const std::string& s) {
    std::vector<uint32_t> words(s.size() / 4 + 1, 0);
    std::memcpy(words.data(), s.data(), s.size());
    return words;
}

void Module::emit(std::vector<uint32_t>& section, spv::Op op, const std::vector<uint32_t>& operands) {
    const std::size_t count = operands.size() + 1;
    if (count > 0xFFFF) throw std::length_error("SPIR-V instruction with more than 65535 words");
    section.push_back(static_cast<uint32_t>(count << 16) | static_cast<uint32_t>(op));
    section.insert(section.end(), operands.begin(), operands.end());
}

void Module::capability(spv::Capability cap) {
    if (std::find(seen_capabilities_.begin(), seen_capabilities_.end(), static_cast<uint32_t>(cap)) !=
        seen_capabilities_.end()) {
        return;
    }
    seen_capabilities_.push_back(static_cast<uint32_t>(cap));
    emit(capabilities_, spv::OpCapability, {static_cast<uint32_t>(cap)});
}

void Module::extension(const std::string& name) { emit(extensions_, spv::OpExtension, string_words(name)); }

uint32_t Module::ext_inst_import(const std::string& name) {
    const auto it = imports_by_name_.find(name);
    if (it != imports_by_name_.end()) return it->second;
    const uint32_t result = id();
    std::vector<uint32_t> ops{result};
    const auto s = string_words(name);
    ops.insert(ops.end(), s.begin(), s.end());
    emit(imports_, spv::OpExtInstImport, ops);
    imports_by_name_.emplace(name, result);
    return result;
}

void Module::memory_model(spv::AddressingModel addressing, spv::MemoryModel memory) {
    memory_model_.clear();
    emit(memory_model_, spv::OpMemoryModel, {static_cast<uint32_t>(addressing), static_cast<uint32_t>(memory)});
}

void Module::entry_point(spv::ExecutionModel model, uint32_t function, const std::string& name,
                         const std::vector<uint32_t>& interface) {
    std::vector<uint32_t> ops{static_cast<uint32_t>(model), function};
    const auto s = string_words(name);
    ops.insert(ops.end(), s.begin(), s.end());
    ops.insert(ops.end(), interface.begin(), interface.end());
    emit(entry_points_, spv::OpEntryPoint, ops);
}

void Module::execution_mode(uint32_t function, spv::ExecutionMode mode, std::initializer_list<uint32_t> literals) {
    std::vector<uint32_t> ops{function, static_cast<uint32_t>(mode)};
    ops.insert(ops.end(), literals.begin(), literals.end());
    emit(execution_modes_, spv::OpExecutionMode, ops);
}

void Module::name(uint32_t target, const std::string& name) {
    std::vector<uint32_t> ops{target};
    const auto s = string_words(name);
    ops.insert(ops.end(), s.begin(), s.end());
    emit(debug_, spv::OpName, ops);
}

void Module::decorate(uint32_t target, spv::Decoration decoration, std::initializer_list<uint32_t> literals) {
    std::vector<uint32_t> ops{target, static_cast<uint32_t>(decoration)};
    ops.insert(ops.end(), literals.begin(), literals.end());
    emit(annotations_, spv::OpDecorate, ops);
}

void Module::member_decorate(uint32_t type, uint32_t member, spv::Decoration decoration,
                             std::initializer_list<uint32_t> literals) {
    std::vector<uint32_t> ops{type, member, static_cast<uint32_t>(decoration)};
    ops.insert(ops.end(), literals.begin(), literals.end());
    emit(annotations_, spv::OpMemberDecorate, ops);
}

uint32_t Module::type(spv::Op op, const std::vector<uint32_t>& operands) {
    std::vector<uint32_t> key{static_cast<uint32_t>(op)};
    key.insert(key.end(), operands.begin(), operands.end());
    const auto it = types_.find(key);
    if (it != types_.end()) return it->second;
    const uint32_t result = id();
    std::vector<uint32_t> ops{result};
    ops.insert(ops.end(), operands.begin(), operands.end());
    emit(globals_, op, ops);
    types_.emplace(std::move(key), result);
    return result;
}

uint32_t Module::type_void() { return type(spv::OpTypeVoid, {}); }
uint32_t Module::type_bool() { return type(spv::OpTypeBool, {}); }
uint32_t Module::type_int(uint32_t width, bool is_signed) { return type(spv::OpTypeInt, {width, is_signed ? 1u : 0u}); }
uint32_t Module::type_float(uint32_t width) { return type(spv::OpTypeFloat, {width}); }
uint32_t Module::type_vector(uint32_t component, uint32_t count) { return type(spv::OpTypeVector, {component, count}); }
uint32_t Module::type_array(uint32_t element, uint32_t length) {
    return type(spv::OpTypeArray, {element, constant_u32(length)});
}
uint32_t Module::type_runtime_array(uint32_t element) { return type(spv::OpTypeRuntimeArray, {element}); }

uint32_t Module::type_struct(const std::vector<uint32_t>& members) {
    // Structs are not de-duplicated: two structs with the same members may need different
    // decorations (Block, offsets), so each call makes a new type.
    const uint32_t result = id();
    std::vector<uint32_t> ops{result};
    ops.insert(ops.end(), members.begin(), members.end());
    emit(globals_, spv::OpTypeStruct, ops);
    return result;
}

uint32_t Module::type_pointer(spv::StorageClass storage, uint32_t pointee) {
    return type(spv::OpTypePointer, {static_cast<uint32_t>(storage), pointee});
}

uint32_t Module::type_function(uint32_t result, const std::vector<uint32_t>& params) {
    std::vector<uint32_t> ops{result};
    ops.insert(ops.end(), params.begin(), params.end());
    return type(spv::OpTypeFunction, ops);
}

uint32_t Module::type_image(uint32_t sampled_type, spv::Dim dim, uint32_t depth, uint32_t arrayed, uint32_t ms,
                            uint32_t sampled, spv::ImageFormat format) {
    return type(spv::OpTypeImage, {sampled_type, static_cast<uint32_t>(dim), depth, arrayed, ms, sampled,
                                   static_cast<uint32_t>(format)});
}

uint32_t Module::type_sampler() { return type(spv::OpTypeSampler, {}); }
uint32_t Module::type_sampled_image(uint32_t image) { return type(spv::OpTypeSampledImage, {image}); }

uint32_t Module::constant_u32(uint32_t value) {
    const uint32_t t = type_int(32, false);
    const std::vector<uint32_t> key{t, static_cast<uint32_t>(spv::OpConstant), value};
    const auto it = constants_.find(key);
    if (it != constants_.end()) return it->second;
    const uint32_t result = id();
    emit(globals_, spv::OpConstant, {t, result, value});
    constants_.emplace(key, result);
    return result;
}

uint32_t Module::constant_i32(int32_t value) {
    const uint32_t t = type_int(32, true);
    const auto bits = static_cast<uint32_t>(value);
    const std::vector<uint32_t> key{t, static_cast<uint32_t>(spv::OpConstant), bits};
    const auto it = constants_.find(key);
    if (it != constants_.end()) return it->second;
    const uint32_t result = id();
    emit(globals_, spv::OpConstant, {t, result, bits});
    constants_.emplace(key, result);
    return result;
}

uint32_t Module::constant_f32(float value) {
    const uint32_t t = type_float(32);
    uint32_t bits;
    std::memcpy(&bits, &value, 4);
    const std::vector<uint32_t> key{t, static_cast<uint32_t>(spv::OpConstant), bits};
    const auto it = constants_.find(key);
    if (it != constants_.end()) return it->second;
    const uint32_t result = id();
    emit(globals_, spv::OpConstant, {t, result, bits});
    constants_.emplace(key, result);
    return result;
}

uint32_t Module::constant_bool(bool value) {
    const uint32_t t = type_bool();
    const spv::Op op = value ? spv::OpConstantTrue : spv::OpConstantFalse;
    const std::vector<uint32_t> key{t, static_cast<uint32_t>(op)};
    const auto it = constants_.find(key);
    if (it != constants_.end()) return it->second;
    const uint32_t result = id();
    emit(globals_, op, {t, result});
    constants_.emplace(key, result);
    return result;
}

uint32_t Module::constant_composite(uint32_t type, const std::vector<uint32_t>& constituents) {
    std::vector<uint32_t> key{type, static_cast<uint32_t>(spv::OpConstantComposite)};
    key.insert(key.end(), constituents.begin(), constituents.end());
    const auto it = constants_.find(key);
    if (it != constants_.end()) return it->second;
    const uint32_t result = id();
    std::vector<uint32_t> ops{type, result};
    ops.insert(ops.end(), constituents.begin(), constituents.end());
    emit(globals_, spv::OpConstantComposite, ops);
    constants_.emplace(std::move(key), result);
    return result;
}

uint32_t Module::variable(uint32_t pointer_type, spv::StorageClass storage, uint32_t initializer) {
    if (storage == spv::StorageClassFunction) throw std::logic_error("SPIR-V: use local_variable for Function storage");
    const uint32_t result = id();
    std::vector<uint32_t> ops{pointer_type, result, static_cast<uint32_t>(storage)};
    if (initializer != 0) ops.push_back(initializer);
    emit(globals_, spv::OpVariable, ops);
    return result;
}

uint32_t Module::begin_function(uint32_t result_type, uint32_t function_type, spv::FunctionControlMask control) {
    if (in_function_) throw std::logic_error("SPIR-V: functions cannot nest");
    in_function_ = true;
    function_vars_.clear();
    function_body_.clear();
    first_block_end_ = 0;
    const uint32_t result = id();
    emit(functions_, spv::OpFunction, {result_type, result, static_cast<uint32_t>(control), function_type});
    return result;
}

uint32_t Module::local_variable(uint32_t pointer_type) {
    if (!in_function_) throw std::logic_error("SPIR-V: local variable outside a function");
    const uint32_t result = id();
    emit(function_vars_, spv::OpVariable, {pointer_type, result, static_cast<uint32_t>(spv::StorageClassFunction)});
    return result;
}

uint32_t Module::block(uint32_t label) {
    if (!in_function_) throw std::logic_error("SPIR-V: block outside a function");
    if (label == 0) label = id();
    emit(function_body_, spv::OpLabel, {label});
    if (first_block_end_ == 0) first_block_end_ = function_body_.size();
    return label;
}

uint32_t Module::op(spv::Op op, uint32_t result_type, std::initializer_list<uint32_t> operands) {
    return this->op(op, result_type, std::vector<uint32_t>(operands));
}

uint32_t Module::op(spv::Op op, uint32_t result_type, const std::vector<uint32_t>& operands) {
    if (!in_function_ || first_block_end_ == 0) throw std::logic_error("SPIR-V: instruction outside a block");
    const uint32_t result = id();
    std::vector<uint32_t> ops{result_type, result};
    ops.insert(ops.end(), operands.begin(), operands.end());
    emit(function_body_, op, ops);
    if (exact_ && (op == spv::OpFAdd || op == spv::OpFSub || op == spv::OpFMul || op == spv::OpFDiv || op == spv::OpFNegate ||
                   op == spv::OpVectorTimesScalar || op == spv::OpDot)) {
        decorate(result, spv::DecorationNoContraction);
    }
    return result;
}

void Module::op_void(spv::Op op, std::initializer_list<uint32_t> operands) {
    op_void(op, std::vector<uint32_t>(operands));
}

void Module::op_void(spv::Op op, const std::vector<uint32_t>& operands) {
    if (!in_function_ || first_block_end_ == 0) throw std::logic_error("SPIR-V: instruction outside a block");
    emit(function_body_, op, operands);
}

void Module::end_function() {
    if (!in_function_ || first_block_end_ == 0) throw std::logic_error("SPIR-V: function without a block");
    // OpVariables must open the first block: label, variables, then the rest of the body.
    functions_.insert(functions_.end(), function_body_.begin(), function_body_.begin() + first_block_end_);
    functions_.insert(functions_.end(), function_vars_.begin(), function_vars_.end());
    functions_.insert(functions_.end(), function_body_.begin() + first_block_end_, function_body_.end());
    emit(functions_, spv::OpFunctionEnd, {});
    in_function_ = false;
}

std::vector<uint32_t> Module::assemble() const {
    if (in_function_) throw std::logic_error("SPIR-V: assemble with an open function");
    if (memory_model_.empty()) throw std::logic_error("SPIR-V: no memory model");
    std::vector<uint32_t> out{spv::MagicNumber, 0x00010300u /* SPIR-V 1.3 (Vulkan 1.1) */, 0 /* generator */, bound_, 0};
    for (const auto* s : {&capabilities_, &extensions_, &imports_, &memory_model_, &entry_points_, &execution_modes_,
                          &debug_, &annotations_, &globals_, &functions_}) {
        out.insert(out.end(), s->begin(), s->end());
    }
    return out;
}

}  // namespace ps4::spirv
