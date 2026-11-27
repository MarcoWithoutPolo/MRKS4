// GFX7 surface tiling (see include/ps4/gcn_tiling.h), from docs/gpu/tiling.md.

#include "ps4/gcn_tiling.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>

namespace ps4::gcn::tiling {
namespace {

uint32_t bit(uint32_t v, uint32_t i) { return (v >> i) & 1u; }

uint32_t log2u(uint32_t v) {
    uint32_t r = 0;
    while ((1u << r) < v) ++r;
    return r;
}

bool is_prt_no_rotation(uint32_t m) { return m == 5 || m == 9; }
bool is_3d(uint32_t m) { return m == 12 || m == 13 || m == 14; }
bool is_2d_rotating(uint32_t m) { return m == 4 || m == 7 || m == 8; }

// Section 5: the pixel index of (x, y, slice) inside a micro tile, bit by bit from p0 upward.
uint32_t pixel_index(Micro micro, uint32_t E, uint32_t th, uint32_t x, uint32_t y, uint32_t z) {
    const uint32_t x0 = bit(x, 0), x1 = bit(x, 1), x2 = bit(x, 2), y0 = bit(y, 0), y1 = bit(y, 1), y2 = bit(y, 2);
    const uint32_t z0 = bit(z, 0), z1 = bit(z, 1), z2 = bit(z, 2);
    uint32_t b[9] = {};
    uint32_t n = 6;
    auto set = [&](std::initializer_list<uint32_t> v) {
        uint32_t i = 0;
        for (uint32_t bitv : v) b[i++] = bitv;
        n = i;
    };
    switch (micro) {
        case Micro::Display:  // table 5.2
            if (E == 1) set({x0, x1, x2, y1, y0, y2});
            else if (E == 2) set({x0, x1, x2, y0, y1, y2});
            else if (E == 4) set({x0, x1, y0, x2, y1, y2});
            else if (E == 8) set({x0, y0, x1, x2, y1, y2});
            else set({y0, x0, x1, x2, y1, y2});
            break;
        case Micro::Thin:
        case Micro::Depth:  // table 5.3
            set({x0, y0, x1, y1, x2, y2});
            break;
        case Micro::Rotated:  // table 5.4
            if (th != 1) throw std::invalid_argument("rotated micro tiles are thin only");
            if (E == 1) set({y0, y1, y2, x1, x0, x2});
            else if (E == 2) set({y0, y1, y2, x0, x1, x2});
            else if (E == 4) set({y0, y1, x0, y2, x1, x2});
            else if (E == 8) set({y0, x0, y1, x1, x2, y2});
            else throw std::invalid_argument("rotated micro tiles have no 16-byte elements");
            break;
        case Micro::Thick:  // table 5.5
            if (th == 1) throw std::invalid_argument("thick micro tiles need a thick array mode");
            if (E <= 2) set({x0, y0, x1, y1, z0, z1, x2, y2});
            else if (E == 4) set({x0, y0, x1, z0, y1, z1, x2, y2});
            else set({x0, y0, z0, x1, y1, z1, x2, y2});
            break;
    }
    // Section 5.6: slice bits of thick modes.
    if (th > 1 && micro != Micro::Thick) {
        b[n++] = z0;
        b[n++] = z1;
    }
    if (th == 8) b[n++] = z2;
    uint32_t p = 0;
    for (uint32_t i = 0; i < n; ++i) p |= b[i] << i;
    return p;
}

// Table 6.1: the pipe of the micro tile holding element (x, y).
uint32_t pipe_equation(uint32_t cfg, uint32_t x, uint32_t y) {
    const uint32_t x3 = bit(x, 3), x4 = bit(x, 4), x5 = bit(x, 5), x6 = bit(x, 6);
    const uint32_t y3 = bit(y, 3), y4 = bit(y, 4), y5 = bit(y, 5), y6 = bit(y, 6);
    uint32_t b0 = 0, b1 = 0, b2 = 0, b3 = 0;
    switch (cfg) {
        case 0: b0 = x3 ^ y3; break;
        case 4: b0 = x4 ^ y3, b1 = x3 ^ y4; break;
        case 5: b0 = x3 ^ y3 ^ x4, b1 = x4 ^ y4; break;
        case 6: b0 = x3 ^ y3 ^ x4, b1 = x4 ^ y5; break;
        case 7: b0 = x3 ^ y3 ^ x5, b1 = x5 ^ y5; break;
        case 8: b0 = x4 ^ y3 ^ x5, b1 = x3 ^ y5; break;  // bit 2 is 0 (spec 15.2)
        case 9: b0 = x4 ^ y3 ^ x5, b1 = x3 ^ y4, b2 = x4 ^ y5; break;
        case 10: b0 = x4 ^ y3 ^ x5, b1 = x3 ^ y4, b2 = x5 ^ y5; break;
        case 11: b0 = x3 ^ y3 ^ x4, b1 = x5 ^ y4, b2 = x4 ^ y5; break;
        case 12: b0 = x3 ^ y3 ^ x4, b1 = x4 ^ y4, b2 = x5 ^ y5; break;
        case 13: b0 = x3 ^ y3 ^ x4, b1 = x4 ^ y6, b2 = x5 ^ y5; break;
        case 14: b0 = x3 ^ y3 ^ x5, b1 = x6 ^ y5, b2 = x5 ^ y6; break;
        case 16: b0 = x4 ^ y3, b1 = x3 ^ y4, b2 = x5 ^ y6, b3 = x6 ^ y5; break;
        case 17: b0 = x3 ^ y3 ^ x4, b1 = x4 ^ y4, b2 = x5 ^ y6, b3 = x6 ^ y5; break;
        default: throw std::invalid_argument("PIPE_CONFIG " + std::to_string(cfg) + " is unused");
    }
    return b0 | (b1 << 1) | (b2 << 2) | (b3 << 3);
}

// Table 8.1: the bank of bank tile (bx, by).
uint32_t bank_equation(uint32_t banks, uint32_t bx, uint32_t by) {
    const uint32_t x3 = bit(bx, 0), x4 = bit(bx, 1), x5 = bit(bx, 2), x6 = bit(bx, 3);
    const uint32_t y3 = bit(by, 0), y4 = bit(by, 1), y5 = bit(by, 2), y6 = bit(by, 3);
    switch (banks) {
        case 2: return x3 ^ y3;
        case 4: return (x3 ^ y4) | ((x4 ^ y3) << 1);
        case 8: return (x3 ^ y5) | ((x4 ^ y4 ^ y5) << 1) | ((x5 ^ y3) << 2);
        case 16: return (x3 ^ y6) | ((x4 ^ y5 ^ y6) << 1) | ((x5 ^ y4) << 2) | ((x6 ^ y3) << 3);
        default: throw std::invalid_argument("bank count " + std::to_string(banks));
    }
}

}  // namespace

uint32_t thickness(uint32_t m) {
    switch (m) {
        case 3: case 7: case 9: case 10: case 13: case 15: return 4;
        case 8: case 14: return 8;
        default: return 1;
    }
}

uint32_t pipes(uint32_t cfg) {
    if (cfg == 0) return 2;
    if (cfg >= 4 && cfg <= 7) return 4;
    if (cfg >= 8 && cfg <= 14) return 8;
    if (cfg == 16 || cfg == 17) return 16;
    throw std::invalid_argument("PIPE_CONFIG " + std::to_string(cfg) + " is unused");
}

uint64_t offset(const Params& p, uint32_t x, uint32_t y, uint32_t slice, uint32_t sample) {
    const uint64_t E = p.element_bytes, S = p.samples;
    const uint32_t m = p.array_mode;
    if (m > 15) throw std::invalid_argument("ARRAY_MODE " + std::to_string(m));
    if (m <= 1) {  // 9.3 linear
        return ((uint64_t{slice} + uint64_t{sample} * p.slices) * p.pitch * p.height + uint64_t{y} * p.pitch + x) * E;
    }
    const uint32_t th = thickness(m);
    const uint32_t pix = pixel_index(p.micro, p.element_bytes, th, x, y, slice);
    // 8.3 step 2: per-sample planes, or interleaved samples for depth.
    uint64_t eo = p.micro == Micro::Depth ? pix * E * S + sample * E : sample * (64 * th * E) + pix * E;
    const uint64_t mtb = 64 * th * E * S;
    if (m <= 3) {  // 9.1 1D
        const uint64_t sb1 = uint64_t{p.pitch} * p.height * th * E * S;
        return (slice / th) * sb1 + ((uint64_t{y} / 8) * (p.pitch / 8) + x / 8) * mtb + eo;
    }
    // 8.2 derived sizes.
    const uint32_t P = pipes(p.pipe_config), B = p.banks, BW = p.bank_width, BH = p.bank_height, MA = p.aspect;
    const uint64_t TS = p.tile_split;
    uint64_t spt = 1, mtbp = mtb;
    if (mtb > TS && th == 1) {
        spt = mtb / TS;
        mtbp = TS;
    }
    const uint64_t mtw = 8ull * BW * P * MA, mth = 8ull * BH * B / MA;
    const uint64_t mcb = mtbp * BW * BH;
    const uint64_t mpr = p.pitch / mtw;
    const uint64_t sb = mpr * (p.height / mth) * mcb;
    // 8.3 step 3: tile split.
    uint64_t tss = 0;
    if (spt > 1) {
        tss = eo / TS;
        eo %= TS;
    }
    // 8.4.
    const uint64_t mo = ((y / mth) * mpr + x / mtw) * mcb;
    const uint64_t so = sb * (tss + spt * (slice / th));
    const uint64_t tr = (y / 8) % BH, tc = ((x / 8) / P) % BW;
    const uint64_t L = so + mo + (tr * BW + tc) * mtbp + eo;
    // 8.5 pipe, with wrapped coordinates for the non-rotating PRT modes.
    const uint32_t xw = is_prt_no_rotation(m) ? static_cast<uint32_t>(x % mtw) : x;
    const uint32_t yw = is_prt_no_rotation(m) ? static_cast<uint32_t>(y % mth) : y;
    const uint32_t pr = is_3d(m) ? std::max(1u, P / 2 - 1) * (slice / th) : 0;
    const uint32_t pipe = pipe_equation(p.pipe_config, xw, yw) ^ ((p.pipe_swizzle + pr) % P);
    // 8.6 bank.
    const uint32_t bx = xw / (8 * BW * P), by = yw / (8 * BH);
    uint32_t bank_eq = bank_equation(B, bx, by);
    if ((p.pipe_config == 7 || p.pipe_config == 14) && BW == 1) {
        const uint32_t t = xw / 8;
        bank_eq = (bank_eq & ~1u) | ((bank_eq & 1u) ^ bit(t, 1) ^ bit(t, 2));
    }
    uint32_t sr = 0;
    if (is_2d_rotating(m)) sr = (B / 2 - 1) * (slice / th);
    else if (is_3d(m)) sr = (std::max(1u, P / 2 - 1) * (slice / th)) / P;
    const uint32_t tr2 = (m == 4 || m == 12 || m == 6 || m == 11) ? static_cast<uint32_t>((B / 2 + 1) * tss) : 0;
    const uint32_t bank = ((bank_eq ^ (p.bank_swizzle + sr)) ^ tr2) % B;
    // 8.7.
    const uint64_t I = p.pipe_interleave;
    return (L % I) + uint64_t{pipe} * I + uint64_t{bank} * I * P + (L / I) * I * P * B;
}

Params surface(const Config& c, uint32_t tile_index, uint32_t E, uint32_t pitch, uint32_t height, uint64_t base) {
    if (tile_index > 31) throw std::invalid_argument("tile index " + std::to_string(tile_index));
    const TileEntry& t = c.tiles[tile_index];
    Params p;
    p.array_mode = t.array_mode;
    p.micro = t.micro;
    p.element_bytes = E;
    p.pitch = pitch;
    p.height = height;
    p.pipe_interleave = c.pipe_interleave;
    p.pipe_config = t.pipe_config;
    if (t.array_mode >= 4) {
        // 8.1: tile split and macro entry (single sample).
        const uint32_t th = thickness(t.array_mode);
        const uint32_t t1 = 64 * th * E;
        uint32_t ts = t.micro == Micro::Depth ? 64u << t.tile_split : std::max(256u, (1u << t.sample_split) * t1);
        ts = std::min(ts, c.row_size);
        const uint32_t tb = std::max(64u, std::min(ts, t1));
        uint32_t entry = log2u(tb / 64);
        if (t.array_mode == 5 || t.array_mode == 6 || t.array_mode == 9 || t.array_mode == 10 || t.array_mode == 11 ||
            t.array_mode == 15) {
            entry += 8;
        }
        const MacroEntry& me = c.macros[entry];
        p.tile_split = ts;
        p.banks = me.banks;
        p.bank_width = me.bank_width;
        p.bank_height = me.bank_height;
        p.aspect = me.aspect;
        // Section 10: swizzle from the base address.
        const uint32_t P = pipes(t.pipe_config);
        p.pipe_swizzle = static_cast<uint32_t>((base / c.pipe_interleave) % P);
        p.bank_swizzle = static_cast<uint32_t>((base / (uint64_t{c.pipe_interleave} * P)) % me.banks);
    }
    return p;
}

uint64_t surface_bytes(const Params& p) {
    const uint64_t E = p.element_bytes;
    return uint64_t{p.pitch} * p.height * E * p.samples * thickness(p.array_mode);
}

std::vector<MipLevel> mip_chain_1d(uint32_t width, uint32_t height, uint32_t pitch, uint32_t block, uint32_t element_bytes,
                                   uint32_t levels) {
    if (width == 0 || height == 0 || block == 0 || element_bytes == 0) throw std::invalid_argument("tiling: an empty mip chain");
    std::vector<MipLevel> out;
    uint64_t offset = 0;
    for (uint32_t l = 0; l < levels; ++l) {
        const uint32_t w = std::max(1u, width >> l), h = std::max(1u, height >> l);
        MipLevel level;
        level.offset = offset;
        level.width = (w + block - 1) / block;
        level.height = (h + block - 1) / block;
        // Level 0 keeps the pitch the texture was given; the others are as wide as they are.
        const uint32_t across = l == 0 ? (std::max(pitch, width) + block - 1) / block : level.width;
        level.pitch = (across + 7) & ~7u;
        level.rows = (level.height + 7) & ~7u;
        offset += uint64_t{level.pitch} * level.rows * element_bytes;
        out.push_back(level);
    }
    return out;
}

bool uniform(const uint8_t* src, uint64_t bytes, uint32_t element_bytes) {
    if (element_bytes == 0) throw std::invalid_argument("tiling: elements of 0 bytes");
    // Equal to itself one element on: every element equals the one before it.
    return bytes <= element_bytes || std::memcmp(src, src + element_bytes, bytes - element_bytes) == 0;
}

void detile(const Params& p, const uint8_t* src, uint64_t src_bytes, uint32_t width, uint32_t height, std::vector<uint8_t>& out) {
    const uint32_t E = p.element_bytes;
    out.resize(std::size_t{width} * height * E);
    // The pipe/bank swizzle is relative to the base with its swizzle bits cleared (section 10),
    // which is where `src` points when the caller strips them.
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const uint64_t o = offset(p, x, y);
            if (o + E > src_bytes) throw std::out_of_range("tiled element outside the surface");
            std::memcpy(out.data() + (std::size_t{y} * width + x) * E, src + o, E);
        }
    }
}

}  // namespace ps4::gcn::tiling
