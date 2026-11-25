#pragma once
// Draw-time shader translation (stage G3): for each draw, the vertex shader (with the fetch
// shader it calls) and the pixel shader it binds are translated to SPIR-V, or found in the
// cache, using the draw's user data and guest memory. Until draws are rendered this measures
// how much of a title's GPU work translates; failures are logged once per reason.

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ps4::gnm {

struct DrawShaderStats {
    uint64_t draws_ready = 0;       // draws whose shaders all translated
    uint64_t draws_blocked = 0;     // draws with a shader that does not translate (yet)
    uint64_t translations = 0;      // distinct translations made
    uint64_t failures = 0;          // distinct (program, reason) failures
    uint64_t nanoseconds = 0;       // time spent preparing draws
    std::vector<std::pair<std::string, uint64_t>> top_blockers;  // reason -> draws it blocked, most first
};

/// Prepares the shaders of a draw given the queue's register file. Never throws: a shader that
/// cannot be translated blocks the draw and is reported.
bool prepare_draw_shaders(const std::vector<uint32_t>& regs);
DrawShaderStats draw_shader_stats();

/// Whether [address, address + bytes) is committed, readable guest memory.
bool guest_readable(uint64_t address, uint64_t bytes);

}  // namespace ps4::gnm
