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

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ps4::gnm {

/// Bytes per pixel of a colour target format (CB_COLORn_INFO.FORMAT [6:2]; 0 when unknown):
/// 1 8, 2 16, 3 8_8, 4 32, 5 16_16, 6 10_11_11, 7 11_11_10, 8 10_10_10_2, 9 2_10_10_10,
/// 10 8_8_8_8, 11 32_32, 12 16_16_16_16, 13 32_32_32, 14 32_32_32_32, 16 5_6_5, 17 1_5_5_5,
/// 18 5_5_5_1, 19 4_4_4_4, 20 8_24, 21 24_8, 22 X24_8_32.
inline uint32_t color_format_bytes(uint32_t format) {
    switch (format) {
        case 1: return 1;
        case 2: case 3: case 16: case 17: case 18: case 19: return 2;
        case 4: case 5: case 6: case 7: case 8: case 9: case 10: case 20: case 21: return 4;
        case 11: case 12: case 22: return 8;
        case 13: return 12;
        case 14: return 16;
        default: return 0;
    }
}

/// The address of slice `slice` (CB_COLORn_VIEW.SLICE_START [10:0]) of a colour target at
/// `base`: slices follow each other, each CB_COLORn_SLICE.TILE_MAX ([21:0]) + 1 tiles of 8x8
/// pixels. (A cube's six faces, an array's layers.)
inline uint64_t color_slice_address(uint64_t base, uint32_t slice, uint32_t slice_tile_max, uint32_t format) {
    return base + uint64_t{slice} * (uint64_t{slice_tile_max & 0x3FFFFFu} + 1) * 64 * color_format_bytes(format);
}

/// The pixels a draw may touch: [x0, x1) x [y0, y1) of the target (empty when x1 <= x0 or
/// y1 <= y0).
struct ScissorRect {
    int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool empty() const { return x1 <= x0 || y1 <= y0; }
};

/// The rasteriser's scissors intersected, within a target of `width` x `height`.
///
/// Fields are from the Linux amdgpu header gfx_7_2_sh_mask.h (facts only):
///   PA_SC_SCREEN_SCISSOR_TL / _BR: x [15:0], y [31:16] (signed), in target pixels.
///   PA_SC_WINDOW_SCISSOR, PA_SC_GENERIC_SCISSOR and PA_SC_VPORT_SCISSOR_0, each TL / BR:
///   x [14:0], y [30:16]; TL bit 31 WINDOW_OFFSET_DISABLE - without it PA_SC_WINDOW_OFFSET
///   (x [15:0], y [31:16], signed) is added to the rectangle.
///   PA_SC_MODE_CNTL_0 bit 1 VPORT_SCISSOR_ENABLE: the viewport scissor applies.
/// Bottom-right corners are exclusive. Each argument is the register pair {TL, BR}.
///
/// A pair whose BR is 0 on an axis was never programmed (registers start at 0, and a title
/// that wants nothing drawn does not draw): it is left out instead of clipping everything.
inline ScissorRect scissor_rect(const uint32_t screen[2], uint32_t window_offset, const uint32_t window[2], const uint32_t generic[2],
                                const uint32_t viewport[2], uint32_t mode_cntl_0, uint32_t width, uint32_t height) {
    ScissorRect r{0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height)};
    auto clip = [&](int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
        r.x0 = std::max(r.x0, x0);
        r.y0 = std::max(r.y0, y0);
        r.x1 = std::min(r.x1, x1);
        r.y1 = std::min(r.y1, y1);
    };
    auto s16 = [](uint32_t v) { return static_cast<int32_t>(static_cast<int16_t>(v & 0xFFFFu)); };
    if ((screen[1] & 0xFFFFu) != 0 && (screen[1] >> 16) != 0) clip(s16(screen[0]), s16(screen[0] >> 16), s16(screen[1]), s16(screen[1] >> 16));
    const int32_t ox = s16(window_offset), oy = s16(window_offset >> 16);
    auto offset_pair = [&](const uint32_t pair[2]) {
        const int32_t bx = static_cast<int32_t>(pair[1] & 0x7FFFu), by = static_cast<int32_t>((pair[1] >> 16) & 0x7FFFu);
        if (bx == 0 || by == 0) return;
        const bool offset = (pair[0] & 0x80000000u) == 0;
        const int32_t dx = offset ? ox : 0, dy = offset ? oy : 0;
        clip(static_cast<int32_t>(pair[0] & 0x7FFFu) + dx, static_cast<int32_t>((pair[0] >> 16) & 0x7FFFu) + dy, bx + dx, by + dy);
    };
    offset_pair(window);
    offset_pair(generic);
    if ((mode_cntl_0 & 2u) != 0) offset_pair(viewport);
    return r;
}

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

/// The largest anisotropy a sampler filters with (1: none), from its S# words 0 and 2:
/// MAX_ANISO_RATIO (word 0 [11:9]: 1, 2, 4, 8, 16 samples) counts when a filter is one of the
/// anisotropic ones (XY_MAG_FILTER word 2 [21:20] or XY_MIN_FILTER [23:22] of 2, point, or 3,
/// linear) - the ratio alone, with plain filters, does nothing.
/// `forced` (0: off) is an enhancement over the console: samplers that minify linearly across
/// mip levels (MIP_FILTER word 2 [27:26] not 0) and do not compare depth filter with at least
/// that much, however little the title asked for (titles ask for 2 to 4; surfaces seen at a
/// shallow angle are visibly sharper with 16).
inline float sampler_anisotropy(uint32_t word0, uint32_t word2, bool compare, uint32_t forced) {
    const uint32_t mag = (word2 >> 20) & 3u, min = (word2 >> 22) & 3u, mip = (word2 >> 26) & 3u;
    float ratio = 1.0f;
    if (mag >= 2 || min >= 2) ratio = static_cast<float>(1u << std::min((word0 >> 9) & 7u, 4u));
    const bool linear_min = min == 1 || min == 3;
    if (forced > 1 && !compare && linear_min && mip != 0) ratio = std::max(ratio, static_cast<float>(forced));
    return ratio;
}

/// Whether a draw's depth is clamped instead of clipped: PA_CL_CLIP_CNTL ZCLIP_NEAR_DISABLE (bit
/// 26) or ZCLIP_FAR_DISABLE (bit 27). With a plane's clipping off, geometry beyond it is still
/// rasterized, its depth clamped to the viewport's range - shadow maps are drawn so, to keep
/// casters between the light and the map's volume ("pancaking"). Vulkan's depth clamp turns
/// both planes' clipping off at once: with only one disabled, geometry beyond the other plane
/// is drawn too, at that end of the depth range (for a reversed-depth shadow map with far
/// clipping off, at the cleared depth, where it changes nothing).
inline bool depth_clamp(uint32_t clip_control) { return (clip_control & ((1u << 26) | (1u << 27))) != 0; }

/// The depth-bounds test's range for Vulkan from DB_DEPTH_BOUNDS_MIN / _MAX (floats, used with
/// DB_DEPTH_CONTROL.DEPTH_BOUNDS_ENABLE, bit 3): a pixel whose stored depth lies outside is
/// discarded. Vulkan takes bounds in [0, 1] (stored depths lie there too), so they are clamped;
/// a bound that is not a number leaves that side open.
struct DepthBounds {
    float min = 0.0f, max = 1.0f;
};
inline DepthBounds depth_bounds(float min, float max) {
    DepthBounds b;
    if (std::isfinite(min)) b.min = std::min(std::max(min, 0.0f), 1.0f);
    if (std::isfinite(max)) b.max = std::min(std::max(max, 0.0f), 1.0f);
    return b;
}

}  // namespace ps4::gnm
