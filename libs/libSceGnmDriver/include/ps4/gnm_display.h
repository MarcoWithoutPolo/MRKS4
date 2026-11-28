#pragma once
// Display pixels from colour-target texels (the flip read-back, src/renderer.cpp).
//
// Render-target images hold memory component order: the pixel shader writes targets with
// CB_COLOR_INFO.COMP_SWAP = SWAP_ALT (1) swapped (see target_format in src/renderer.cpp). A
// texel read back is therefore the word as it lies in memory, and its channel order follows
// the swap the title programmed when it drew the target.
#include <cstdint>

namespace ps4::gnm {

/// The opaque RGBA8 display pixel (R in bits 7:0) of a 2_10_10_10 texel (CB format 9): bits 9:0,
/// 19:10 and 29:20 hold the colour channels, R first with SWAP_STD and B first with SWAP_ALT
/// (the order of a display buffer whose red lies in the high bits). Each 10-bit channel keeps
/// its 8 most significant bits; alpha (bits 31:30) is not shown.
inline uint32_t display_pixel_10(uint32_t texel, bool swap_alt) {
    const uint32_t c0 = (texel >> 2) & 0xFFu, c1 = (texel >> 12) & 0xFFu, c2 = (texel >> 22) & 0xFFu;
    const uint32_t r = swap_alt ? c2 : c0, b = swap_alt ? c0 : c2;
    return 0xFF000000u | (b << 16) | (c1 << 8) | r;
}

}  // namespace ps4::gnm
