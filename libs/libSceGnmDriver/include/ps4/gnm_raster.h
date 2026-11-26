#pragma once
// Rasteriser state of a draw: face culling and polygon offset (depth bias), from
// PA_SU_SC_MODE_CNTL and the PA_SU_POLY_OFFSET_* registers.
//
// Fields are from the Linux amdgpu header gfx_7_2_sh_mask.h (facts only):
//   PA_SU_SC_MODE_CNTL: CULL_FRONT bit 0, CULL_BACK bit 1, FACE bit 2 (0: counter-clockwise
//   triangles are front faces, 1: clockwise), POLY_OFFSET_FRONT_ENABLE bit 11,
//   POLY_OFFSET_BACK_ENABLE bit 12.
//   PA_SU_POLY_OFFSET_DB_FMT_CNTL: POLY_OFFSET_NEG_NUM_DB_BITS [7:0] (a negative number: minus
//   the depth bits), POLY_OFFSET_DB_IS_FLOAT_FMT bit 8.
//   PA_SU_POLY_OFFSET_CLAMP, _FRONT_SCALE, _FRONT_OFFSET, _BACK_SCALE, _BACK_OFFSET: floats.
//
// The offset added to a fragment's depth is SCALE / 16 * (the polygon's depth slope) + OFFSET *
// r, clamped to CLAMP when that is not 0. r is the depth buffer's resolution: 2 ^ NEG_NUM_DB_BITS
// for fixed-point depth, and for float depth 2 ^ (e + NEG_NUM_DB_BITS) with e the exponent of
// the polygon's largest depth.

#include <cmath>
#include <cstdint>

namespace ps4::gnm {

struct RasterState {
    bool cull_front = false, cull_back = false;
    bool front_clockwise = false;
    bool bias = false;  // polygon offset on (for the faces that are drawn)
    // In Vulkan's terms: depthBiasConstantFactor (in units of the host depth format's own
    // resolution), depthBiasSlopeFactor, depthBiasClamp.
    float bias_constant = 0.0f, bias_slope = 0.0f, bias_clamp = 0.0f;
};

/// `offsets`: clamp, front scale, front offset, back scale, back offset. `host_float`: the host
/// depth format is 32-bit float (resolution 2 ^ (e - 23)); otherwise 16-bit fixed point
/// (2 ^ -16).
///
/// Vulkan has one bias for both faces: the front face's values serve unless only back faces are
/// offset or drawn. A fixed-point resolution on a float host buffer (24-bit depth is kept as
/// float) is taken at depths in [0.5, 1), where the float resolution is 2 ^ -24.
inline RasterState raster_state(uint32_t mode, uint32_t db_format, const float offsets[5], bool host_float) {
    RasterState r;
    r.cull_front = (mode & 1u) != 0;
    r.cull_back = (mode & 2u) != 0;
    r.front_clockwise = (mode & 4u) != 0;
    const bool front = (mode & (1u << 11)) != 0 && !r.cull_front;
    const bool back = (mode & (1u << 12)) != 0 && !r.cull_back;
    if (!front && !back) return r;
    const float scale = front ? offsets[1] : offsets[3], offset = front ? offsets[2] : offsets[4];
    if (scale == 0.0f && offset == 0.0f) return r;
    r.bias = true;
    r.bias_slope = scale / 16.0f;
    r.bias_clamp = offsets[0];
    const int neg_bits = static_cast<int8_t>(db_format & 0xFFu);
    const bool guest_float = (db_format & 0x100u) != 0;
    // offset * guest resolution / host resolution, the exponent e cancelling when both are
    // float and taken as -1 otherwise.
    const int guest_exp = guest_float ? neg_bits - (host_float ? 0 : 1) : neg_bits;
    const int host_exp = host_float ? (guest_float ? -23 : -24) : -16;
    r.bias_constant = std::ldexp(offset, guest_exp - host_exp);
    return r;
}

}  // namespace ps4::gnm
