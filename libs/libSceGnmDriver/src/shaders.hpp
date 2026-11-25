#pragma once
// Shader programs the title binds, found by their GPU address.
//
// The PGM_LO/PGM_HI registers of a stage hold a shader's address (bits 39:8 and 47:40). A
// GCN program is a stream of 32-bit instruction words that ends with S_ENDPGM; the registry
// measures each program once (to the S_ENDPGM no branch jumps past), keeps a copy and a content hash, and is the place where stage
// G3 (docs/gpu.md) will translate programs and cache the results. With PS4RL_DUMP_SHADERS
// set to a folder, every new program is written there as <stage>_<hash>.bin for study.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ps4::gnm {

enum class ShaderStage { Vertex, Pixel, Compute };

struct ShaderProgram {
    ShaderStage stage;
    uint64_t address;
    std::vector<uint32_t> code;  // up to and including the S_ENDPGM word
    uint64_t hash;               // FNV-1a 64 of the code
};

inline constexpr uint32_t kSEndpgm = 0xBF810000u;  // SOPP opcode 1, simm16 0
inline constexpr std::size_t kMaxShaderDwords = 1u << 16;

/// The shader at `address` (cached per stage and address). Throws std::runtime_error when no
/// S_ENDPGM is found within kMaxShaderDwords.
const ShaderProgram& shader_at(ShaderStage stage, uint64_t address);
/// Address held by a PGM_LO / PGM_HI register pair.
inline uint64_t shader_address(uint32_t pgm_lo, uint32_t pgm_hi) {
    return (static_cast<uint64_t>(pgm_lo) << 8) | (static_cast<uint64_t>(pgm_hi & 0xFFu) << 40);
}
/// Number of distinct programs seen.
std::size_t shaders_seen();
const char* stage_name(ShaderStage stage);

}  // namespace ps4::gnm
