#pragma once
// GFX7 surface tiling: the byte offset of an element of a tiled surface.
//
// Implemented from the clean-room specification docs/gpu/tiling.md only (section numbers below
// refer to it). The PS4's hardware configuration (GB_ADDR_CONFIG, the tile mode table and the
// macro tile mode table) is an input: the spec leaves it open (its 15.9).

#include <cstdint>
#include <vector>

#include "ps4/common.hpp"

namespace ps4::gcn::tiling {

// MICRO_TILE_MODE_NEW (table 5.1).
enum class Micro : uint8_t { Display = 0, Thin = 1, Depth = 2, Rotated = 3, Thick = 4 };

/// Everything the address function needs for one surface (sections 3, 4, 8).
struct Params {
    uint32_t array_mode = 0;  // table 4.1
    Micro micro = Micro::Thin;
    uint32_t element_bytes = 4;  // E
    uint32_t samples = 1;        // S
    uint32_t pitch = 0, height = 0;  // padded, in elements (section 11)
    uint32_t slices = 1;             // linear modes only
    // Macro-tiled modes only:
    uint32_t pipe_interleave = 256;  // I
    uint32_t pipe_config = 0;        // table 6.1
    uint32_t banks = 2, bank_width = 1, bank_height = 1, aspect = 1;  // B, BW, BH, MA
    uint32_t tile_split = 256;       // TS in bytes (8.1)
    uint32_t pipe_swizzle = 0, bank_swizzle = 0;  // section 10
};

/// Micro tile thickness Th of an ARRAY_MODE (table 4.1).
PS4_API uint32_t thickness(uint32_t array_mode);
/// Pipes P of a PIPE_CONFIG (table 6.1); throws for unused values.
PS4_API uint32_t pipes(uint32_t pipe_config);
/// Byte offset of element (x, y, slice, sample) from the surface base (sections 8 and 9).
/// Throws std::invalid_argument for unsupported combinations (e.g. rotated with E = 16).
PS4_API uint64_t offset(const Params& p, uint32_t x, uint32_t y, uint32_t slice = 0, uint32_t sample = 0);

/// The PS4's tiling configuration: decoded GB_ADDR_CONFIG, GB_TILE_MODE0..31 and
/// GB_MACROTILE_MODE0..15 (sections 3.1-3.3).
struct TileEntry {
    uint32_t array_mode = 0, pipe_config = 0, tile_split = 0;  // tile_split: depth entries, the 2^n field
    Micro micro = Micro::Thin;
    uint32_t sample_split = 0;  // non-depth entries, the 2^n field
};
struct MacroEntry {
    uint32_t bank_width = 1, bank_height = 1, aspect = 1, banks = 2;  // actual values, not fields
};
struct Config {
    uint32_t pipe_interleave = 256;  // I
    uint32_t row_size = 2048;        // R
    TileEntry tiles[32];
    MacroEntry macros[16];
};

/// Params of a single-sample, single-slice surface addressed by tile index (section 8.1 picks
/// the tile split and the macro entry). `base` is the surface's byte address (its low bits give
/// the swizzle, section 10).
PS4_API Params surface(const Config& c, uint32_t tile_index, uint32_t element_bytes, uint32_t pitch, uint32_t height,
                       uint64_t base);

/// Copies a tiled 2D surface (slice 0, sample 0) into rows of `width` elements. `src` holds the
/// tiled bytes starting at the surface base; reads past `src_bytes` throw.
PS4_API void detile(const Params& p, const uint8_t* src, uint64_t src_bytes, uint32_t width, uint32_t height,
                    std::vector<uint8_t>& out);
/// Bytes a tiled 2D surface (one slice, one sample) spans from its base.
PS4_API uint64_t surface_bytes(const Params& p);

/// One level of a mip chain: where its surface starts (bytes from the texture's base), its
/// extent in elements (texels, or 4 x 4 blocks) and the padded pitch and rows it is stored with.
struct MipLevel {
    uint64_t offset = 0;
    uint32_t width = 0, height = 0;
    uint32_t pitch = 0, rows = 0;
};
/// The levels of a 1D-tiled (ARRAY_MODE 2) mip chain of a 2D texture whose sides are powers of
/// two: each level is a 1D-tiled surface of its own, padded to whole 8 x 8 micro tiles, and the
/// levels follow one another without gaps. `width`, `height` and `pitch` are level 0's, in
/// texels; `block` is 4 for block-compressed formats and 1 otherwise.
///
/// Not from the specification (its 15.7 leaves mip placement open) but from the test title's
/// textures: for BC1 and BC3 chains the placement that matches a box-filtered copy of the
/// level above is exactly this one for every level large enough to tell (down to 4 x 4
/// blocks), and the total - 28672 bytes for a 256 x 64 BC3 texture with levels 0..8 - is the
/// spacing of the title's own texture allocations.
PS4_API std::vector<MipLevel> mip_chain_1d(uint32_t width, uint32_t height, uint32_t pitch, uint32_t block, uint32_t element_bytes,
                                           uint32_t levels);

/// Whether `bytes` of memory hold one element of `element_bytes` repeated. Tiling only moves
/// elements, so such a surface is that element everywhere in any tile mode: it can be read
/// without knowing its layout (a zeroed surface a title samples without filling it).
PS4_API bool uniform(const uint8_t* src, uint64_t bytes, uint32_t element_bytes);

}  // namespace ps4::gcn::tiling
