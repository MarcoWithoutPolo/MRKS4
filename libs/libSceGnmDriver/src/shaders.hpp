#pragma once
// Shader programs the title binds, found by their GPU address.
//
// The PGM_LO/PGM_HI registers of a stage hold a shader's address (bits 39:8 and 47:40). A
// GCN program is a stream of 32-bit instruction words that ends with S_ENDPGM; the registry
// measures each program once (to the S_ENDPGM no branch jumps past) and keeps a copy and a
// content hash. With PS4RL_DUMP_SHADERS set to a folder, every new program is written there
// as <stage>_<hash>.bin for study.
//
// An address does not name a program for good: a title unloads programs and loads others
// where they were (levels streamed in and out, pools reused). The memory at a bound address is
// therefore compared with the copy every time - a sample of its words each time, all of them
// every kWholeCompareMs - and words that are another program's make it one (the earlier ones
// are kept: a pool may alternate between them, and their translations are keyed by content).

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ps4::gnm {

// Local and Hull: a tessellated draw's LS and HS programs (their domain shader runs in the
// vertex slot).
enum class ShaderStage { Vertex, Pixel, Compute, Local, Hull };

struct ShaderProgram {
    ShaderStage stage;
    uint64_t address;
    std::vector<uint32_t> code;  // up to and including the S_ENDPGM word
    uint64_t hash;               // FNV-1a 64 of the code
};

inline constexpr uint32_t kSEndpgm = 0xBF810000u;  // SOPP opcode 1, simm16 0
inline constexpr std::size_t kMaxShaderDwords = 1u << 16;

inline constexpr uint64_t kWholeCompareMs = 250;

/// The shader at `address` now (see above; the reference stays valid for good). Throws
/// std::runtime_error when no S_ENDPGM is found within kMaxShaderDwords.
const ShaderProgram& shader_at(ShaderStage stage, uint64_t address);
/// Whether the memory `words` still holds program `p`: a sample of its words (the first and
/// last two and a few between), or with `whole` every word.
bool same_program(const ShaderProgram& p, const uint32_t* words, bool whole);
/// Address held by a PGM_LO / PGM_HI register pair.
inline uint64_t shader_address(uint32_t pgm_lo, uint32_t pgm_hi) {
    return (static_cast<uint64_t>(pgm_lo) << 8) | (static_cast<uint64_t>(pgm_hi & 0xFFu) << 40);
}
/// Number of distinct programs seen (per stage and address), and how often an address was
/// found holding another program than the last time.
std::size_t shaders_seen();
uint64_t shaders_replaced();
const char* stage_name(ShaderStage stage);

}  // namespace ps4::gnm
