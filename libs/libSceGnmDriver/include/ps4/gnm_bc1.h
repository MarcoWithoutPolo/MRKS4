#pragma once
// BC1, BC4 and BC5 block decoding, for the shapes of block-compressed texture a host GPU has no
// image type for (1D: a 256 x 1 ramp is 64 blocks of which only the first row counts).
// The formats are the published ones.
//  * BC1 (DXT1): two RGB565 colours (little endian) and sixteen 2-bit selectors, row by row
//    from the least significant bits; colour 0 above colour 1 as integers gives two
//    interpolated colours at thirds, otherwise their middle and transparent black.
//  * BC4: two 8-bit end points and sixteen 3-bit selectors (48 bits, little endian); end point
//    0 above end point 1 gives six values between them, otherwise four and the range's two
//    ends (0 and 255; -127 and 127 signed). BC5 is two BC4 blocks, red then green.

#include <cstdint>

namespace ps4::gnm {

/// The four RGBA8 texels (bytes R, G, B, A) of row `y` (0..3) of the 8-byte BC1 block at `block`.
inline void bc1_decode_row(const uint8_t* block, uint32_t y, uint8_t out[16]) {
    const uint32_t c0 = static_cast<uint32_t>(block[0]) | (static_cast<uint32_t>(block[1]) << 8);
    const uint32_t c1 = static_cast<uint32_t>(block[2]) | (static_cast<uint32_t>(block[3]) << 8);
    auto expand = [](uint32_t c, uint8_t rgb[3]) {
        const uint32_t r = (c >> 11) & 31u, g = (c >> 5) & 63u, b = c & 31u;
        rgb[0] = static_cast<uint8_t>((r << 3) | (r >> 2));
        rgb[1] = static_cast<uint8_t>((g << 2) | (g >> 4));
        rgb[2] = static_cast<uint8_t>((b << 3) | (b >> 2));
    };
    uint8_t colours[4][4];
    expand(c0, colours[0]);
    expand(c1, colours[1]);
    colours[0][3] = colours[1][3] = 255;
    for (int k = 0; k < 3; ++k) {
        const uint32_t a = colours[0][k], b = colours[1][k];
        colours[2][k] = static_cast<uint8_t>(c0 > c1 ? (2 * a + b + 1) / 3 : (a + b) / 2);
        colours[3][k] = static_cast<uint8_t>(c0 > c1 ? (a + 2 * b + 1) / 3 : 0);
    }
    colours[2][3] = 255;
    colours[3][3] = c0 > c1 ? 255 : 0;
    const uint32_t selectors = block[4 + (y & 3u)];
    for (uint32_t x = 0; x < 4; ++x) {
        const uint8_t* c = colours[(selectors >> (2 * x)) & 3u];
        out[4 * x] = c[0];
        out[4 * x + 1] = c[1];
        out[4 * x + 2] = c[2];
        out[4 * x + 3] = c[3];
    }
}

/// The four one-byte texels of row `y` (0..3) of the 8-byte BC4 block at `block`: unsigned
/// (R8_UNORM), or with `is_signed` two's complement (R8_SNORM).
inline void bc4_decode_row(const uint8_t* block, uint32_t y, bool is_signed, uint8_t out[4]) {
    const int e0 = is_signed ? static_cast<int8_t>(block[0]) : block[0];
    const int e1 = is_signed ? static_cast<int8_t>(block[1]) : block[1];
    int values[8] = {e0, e1};
    if (e0 > e1) {
        for (int i = 1; i <= 6; ++i) values[1 + i] = ((7 - i) * e0 + i * e1) / 7;
    } else {
        for (int i = 1; i <= 4; ++i) values[1 + i] = ((5 - i) * e0 + i * e1) / 5;
        values[6] = is_signed ? -127 : 0;
        values[7] = is_signed ? 127 : 255;
    }
    uint64_t selectors = 0;
    for (int k = 0; k < 6; ++k) selectors |= static_cast<uint64_t>(block[2 + k]) << (8 * k);
    for (uint32_t x = 0; x < 4; ++x) {
        out[x] = static_cast<uint8_t>(values[(selectors >> (3 * (4 * (y & 3u) + x))) & 7u]);
    }
}

}  // namespace ps4::gnm
