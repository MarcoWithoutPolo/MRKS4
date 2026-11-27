#pragma once
// Indirect quad lists whose arguments the GPU writes (a compute pass counting particles).
//
// Vulkan has no quad topology: a quad list is drawn as an indexed triangle list, two triangles
// (0 1 2, 0 2 3) a quad. When the vertex count is known on the CPU the indices are made there.
// When the GPU writes it, reading it back would mean waiting for everything recorded so far;
// instead a one-thread compute pass turns the title's arguments into those of an indexed draw
// over a fixed index buffer holding that pattern, and the draw stays on the GPU.

#include <algorithm>
#include <cstdint>
#include <vector>

#include "ps4/common.hpp"

namespace ps4::gnm {

/// Quads the fixed index buffer covers (6 indices each); longer lists are cut there.
inline constexpr uint32_t kMaxIndirectQuads = 1u << 18;

/// The title's arguments as those of the indexed draw (VkDrawIndexedIndirectCommand: index
/// count, instance count, first index, vertex offset, first instance). What
/// quad_list_arguments_spirv computes.
///
/// Without indices `in` is DRAW_INDIRECT's vertex count, instance count, first vertex and first
/// instance, and the draw goes over the fixed pattern from index 0. With indices it is
/// DRAW_INDEX_INDIRECT's index count, instance count, first index, base vertex and first
/// instance, and the draw goes over the title's own indices rearranged the same way (six for
/// each four, so the first index moves likewise).
inline void quad_list_arguments(const uint32_t* in, bool indexed, uint32_t max_quads, uint32_t out[5]) {
    out[0] = std::min(in[0] / 4, max_quads) * 6;
    out[1] = in[1];
    out[2] = indexed ? in[2] / 4 * 6 : 0;
    out[3] = indexed ? in[3] : in[2];
    out[4] = indexed ? in[4] : in[3];
}

/// The compute program doing that on the GPU: set 0 binding 0 is the buffer holding the title's
/// arguments, binding 1 the buffer written; push constants are the dword index of the arguments
/// in the first, the dword index to write at in the second, the quad limit, and 1 with indices
/// or 0 without.
PS4_API std::vector<uint32_t> quad_list_arguments_spirv();

}  // namespace ps4::gnm
