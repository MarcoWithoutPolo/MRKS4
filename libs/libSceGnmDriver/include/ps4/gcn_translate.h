#pragma once
// GCN -> SPIR-V shader translation (stage G3, docs/gpu.md "Shader translation").
//
// Model: one GCN lane is one SPIR-V invocation. Every scalar and vector register the program
// touches is a Private 32-bit variable; the 16 user-data SGPRs (SPI_SHADER_USER_DATA_*) arrive
// in a uniform block at binding 0 and are copied into s0..s15 on entry. Resource descriptors
// the program uses (V# buffers, T# images, S# samplers) become further bindings of set 0; the
// draw binds the memory or image each descriptor names. Address arithmetic stays in the
// shader, reading stride and offsets from the descriptor words at run time.
//
// What is translated so far: straight-line programs (no branches; EXEC only copied, saved and
// restored), the scalar and vector ALU instructions listed in docs/gpu.md, constant-buffer
// loads (S_BUFFER_LOAD_*), typed and untyped buffer loads, IMAGE_SAMPLE on 2D images,
// attribute interpolation and exports to position, parameters and colour targets. Anything
// else throws std::runtime_error naming the instruction, so a draw that needs it is skipped
// loudly rather than drawn wrong.

#include <cstdint>
#include <string>
#include <vector>

#include "ps4/common.hpp"
#include "ps4/gcn.h"

namespace ps4::gcn {

enum class ShaderKind : uint8_t { Vertex, Pixel };

struct TranslateOptions {
    ShaderKind kind = ShaderKind::Vertex;
    uint32_t user_sgprs = 16;  // SGPRs filled from user data (SPI_SHADER_PGM_RSRC2 USER_SGPR)
    /// Pixel shaders: input location of each interpolated attribute (from SPI_PS_INPUT_CNTL_n);
    /// -1 keeps the attribute's own number.
    int8_t ps_input_location[32] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
};

/// A descriptor-set-0 binding of a translated shader.
struct ShaderBinding {
    enum class Kind : uint8_t { UserData, Buffer, Image, Sampler };
    Kind kind;
    uint32_t binding;
    uint32_t sgpr;  // first user-data SGPR of the descriptor (UserData: 0)
};

struct Translation {
    std::vector<uint32_t> spirv;
    std::vector<ShaderBinding> bindings;  // binding 0 is always the user-data block
    uint32_t param_exports = 0;  // vertex shaders: parameters written (bit n = param n)
    uint32_t inputs_read = 0;    // pixel shaders: attributes read (bit n = attr n)
    uint32_t colour_targets = 0; // pixel shaders: MRTs written (bit n = mrt n)
};

/// Translates a decoded program (decode_program). Throws std::runtime_error for what is not
/// translated yet, naming the instruction.
PS4_API Translation translate(const std::vector<Instruction>& program, const TranslateOptions& options);

}  // namespace ps4::gcn
