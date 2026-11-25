// ATRAC9 decoder, implemented from docs/audio/atrac9.md (the clean-room specification; section
// numbers in comments refer to it). No other decoder was consulted.
//
// Arithmetic: doubles without fused multiply-add (the library builds with -ffp-contract=off),
// in the order the specification gives, so output matches the reference to within its
// stated +-1 LSB.

#include "ps4/atrac9.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "atrac9_tables.hpp"

namespace ps4::atrac9 {
namespace {

[[noreturn]] void invalid(const std::string& what) { throw std::runtime_error("ATRAC9: " + what); }

// ---- Section 2 / 4 constants ------------------------------------------------------------
constexpr int kSampleRates[16] = {11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000,
                                  44100, 48000, 64000, 88200, 96000, 128000, 176400, 192000};
constexpr int kLog2N[16] = {6, 6, 7, 7, 7, 8, 8, 8, 6, 6, 7, 7, 7, 8, 8, 8};
constexpr int kMaxBands[16] = {8, 8, 12, 12, 12, 18, 18, 18, 8, 8, 12, 12, 12, 16, 16, 16};
enum class Kind { Mono, Stereo, Lfe };
const std::vector<Kind> kBlockLayouts[6] = {
    {Kind::Mono},
    {Kind::Mono, Kind::Mono},
    {Kind::Stereo},
    {Kind::Stereo, Kind::Mono, Kind::Lfe, Kind::Stereo},
    {Kind::Stereo, Kind::Mono, Kind::Lfe, Kind::Stereo, Kind::Stereo},
    {Kind::Stereo, Kind::Stereo},
};
constexpr int kQuStart[31] = {0,  2,  4,  6,  8,  10, 12, 14, 16,  20,  24,  28,  32,  40,  48, 56,
                              64, 72, 80, 88, 96, 112, 128, 144, 160, 176, 192, 208, 224, 240, 256};
constexpr int kBandToQu[19] = {0, 4, 8, 10, 12, 13, 14, 15, 16, 18, 20, 21, 22, 23, 24, 25, 26, 28, 30};

int qu_group(int u) { return u < 8 ? 0 : u < 12 ? 1 : u < 20 ? 2 : 3; }

// Section 9: band-extension group table, indexed by Q - 13 (Q = 13..20).
struct BexGroup {
    int b_start, c_start, nb;
};
constexpr BexGroup kBexGroups[8] = {{16, 21, 0}, {18, 22, 1}, {20, 22, 2}, {21, 22, 3},
                                    {21, 22, 3}, {23, 24, 4}, {23, 24, 4}, {24, 24, 5}};
// Value widths per (mode, nb); empty = none.
const std::vector<int>& bex_widths(int mode, int nb) {
    static const std::vector<int> none;
    static const std::vector<int> m0[6] = {{}, {}, {}, {5, 4, 3, 3}, {4, 4, 3, 4}, {4, 5}};
    static const std::vector<int> m2[6] = {{}, {}, {}, {6, 6}, {6, 6}, {6}};
    static const std::vector<int> m3[6] = {{}, {}, {}, {4, 4}, {4, 4}, {4, 4}};
    static const std::vector<int> m4 = {3};
    switch (mode) {
        case 0: return m0[nb];
        case 2: return m2[nb];
        case 3: return m3[nb];
        case 4: return nb <= 2 ? m4 : none;
        default: return none;
    }
}

// ---- Bit reader (section 0) ---------------------------------------------------------------
class Bits {
public:
    Bits(const uint8_t* data, size_t size) : data_(data), size_(size) {}
    uint32_t peek(int width) const {
        uint32_t v = 0;
        for (int i = 0; i < width; ++i) v = (v << 1) | bit(pos_ + static_cast<size_t>(i));
        return v;
    }
    uint32_t read(int width) {
        const uint32_t v = peek(width);
        pos_ += static_cast<size_t>(width);
        return v;
    }
    int32_t read_signed(int width) {
        const uint32_t u = read(width);
        return width == 0 ? 0 : (u < (1u << (width - 1)) ? static_cast<int32_t>(u) : static_cast<int32_t>(u) - (1 << width));
    }
    void skip(size_t n) { pos_ += n; }
    void align() { pos_ = (pos_ + 7) / 8 * 8; }
    size_t position() const { return pos_; }

private:
    uint32_t bit(size_t at) const {
        const size_t byte = at / 8;
        if (byte >= size_) return 0;  // past the end: zeros (section 3)
        return (data_[byte] >> (7 - at % 8)) & 1u;
    }
    const uint8_t* data_;
    size_t size_;
    size_t pos_ = 0;
};

// ---- Huffman (Appendix B) -------------------------------------------------------------------
struct Huffman {
    const CodebookData* data = nullptr;
    std::vector<int16_t> symbol;  // indexed by the next `longest` bits
    std::vector<uint8_t> length;
};

const CodebookData* find_book(const std::string& key) {
    for (int i = 0; i < kCodebookCount; ++i) {
        if (key == kCodebooks[i].key) return &kCodebooks[i];
    }
    return nullptr;
}

const Huffman& huffman(const std::string& key) {
    static std::map<std::string, Huffman> cache = [] {
        std::map<std::string, Huffman> m;
        for (int i = 0; i < kCodebookCount; ++i) {
            const CodebookData& b = kCodebooks[i];
            Huffman h;
            h.data = &b;
            h.symbol.assign(size_t{1} << b.longest, -1);
            h.length.assign(size_t{1} << b.longest, 0);
            for (int s = 0; s < b.symbols; ++s) {
                const Code c = b.codes[s];
                if (c.length == 0) continue;
                const int spare = b.longest - c.length;
                const uint32_t first = static_cast<uint32_t>(c.bits) << spare;
                for (uint32_t k = 0; k < (1u << spare); ++k) {
                    h.symbol[first + k] = static_cast<int16_t>(s);
                    h.length[first + k] = c.length;
                }
            }
            m.emplace(b.key, std::move(h));
        }
        return m;
    }();
    const auto it = cache.find(key);
    if (it == cache.end()) invalid("no codebook " + key);
    return it->second;
}

int read_symbol(Bits& bits, const Huffman& h) {
    const uint32_t next = bits.peek(h.data->longest);
    const int s = h.symbol[next];
    if (s < 0) invalid(std::string("invalid code in codebook ") + h.data->key);
    bits.skip(h.length[next]);
    return s;
}

int sign_extend(int value, int width) { return value >= (1 << (width - 1)) ? value - (1 << width) : value; }

// ---- Noise generator (12.4) -----------------------------------------------------------------
struct Noise {
    bool initialized = false;
    uint16_t a = 0, b = 0, c = 0, d = 0;
    void seed(const int* sf) {
        const uint32_t z = (543u * static_cast<uint32_t>(sf[8] + sf[12] + sf[15] + 1)) & 0xFFFFu;
        const uint32_t v = 0x4D93u * (z ^ (z >> 14));
        a = static_cast<uint16_t>(3u - v);
        b = static_cast<uint16_t>(2u - v);
        c = static_cast<uint16_t>(1u - v);
        d = static_cast<uint16_t>(0u - v);
        initialized = true;
    }
    uint16_t next() {
        const uint16_t tau = static_cast<uint16_t>(d ^ (d << 5));
        const uint16_t old_a = a;
        d = c;
        c = b;
        b = a;
        a = static_cast<uint16_t>(tau ^ old_a ^ ((tau ^ (old_a >> 5)) >> 4));
        return a;
    }
    double coefficient() { return ((next() / 65535.0) * 2.0) - 1.0; }
};

// ---- Transform (12.5) -----------------------------------------------------------------------
struct Transform {
    int n = 0, log2n = 0;
    std::vector<double> window;  // v, 2N entries
    std::vector<int> permutation;

    explicit Transform(int log2) : n(1 << log2), log2n(log2) {
        const double pi = std::acos(-1.0);
        std::vector<double> w(static_cast<size_t>(n)), big_w(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) w[static_cast<size_t>(i)] = (std::sin(pi * ((i + 0.5) / n - 0.5)) + 1.0) * 0.5;
        for (int i = 0; i < n; ++i) {
            const double a = w[static_cast<size_t>(n - 1 - i)] * w[static_cast<size_t>(n - 1 - i)];
            const double b = w[static_cast<size_t>(i)] * w[static_cast<size_t>(i)];
            big_w[static_cast<size_t>(i)] = w[static_cast<size_t>(i)] / (a + b);
        }
        window.resize(static_cast<size_t>(2 * n));
        for (int i = 0; i < n; ++i) window[static_cast<size_t>(i)] = big_w[static_cast<size_t>(i)];
        for (int i = n; i < 2 * n; ++i) window[static_cast<size_t>(i)] = big_w[static_cast<size_t>(2 * n - 1 - i)];
        permutation.resize(static_cast<size_t>(n));
        for (int k = 0; k < n; ++k) {
            const int g = k ^ (k >> 1);
            int r = 0;
            for (int bit = 0; bit < log2n; ++bit) r |= ((g >> bit) & 1) << (log2n - 1 - bit);
            permutation[static_cast<size_t>(k)] = r;
        }
    }

    /// Unnormalized DCT-IV in the reference evaluation order (12.5).
    void dct4(const double* x, double* y) const {
        const double pi = std::acos(-1.0);
        std::vector<double> t(static_cast<size_t>(n));
        for (int i = 0; i < n / 2; ++i) {
            const double alpha = x[2 * i], beta = x[n - 1 - 2 * i];
            const double theta = pi * (4 * i + 1) / (4.0 * n);
            const double c = std::cos(theta), s = std::sin(theta);
            const double p0 = alpha * c, p1 = beta * s, p2 = alpha * s, p3 = beta * c;
            t[static_cast<size_t>(2 * i)] = p0 + p1;
            t[static_cast<size_t>(2 * i + 1)] = p2 - p3;
        }
        for (int stage = 0; stage <= log2n - 2; ++stage) {
            const int pairs = 1 << (log2n - 1 - stage);  // G
            const int h = pairs / 2;
            const int groups = 1 << stage;
            for (int g = 0; g < groups; ++g) {
                const int g0 = g * pairs;
                for (int i = 0; i < h; ++i) {
                    const auto f = static_cast<size_t>(g0 + i), k = static_cast<size_t>(g0 + i + h);
                    const double p = t[2 * f], q = t[2 * f + 1], r = t[2 * k], u = t[2 * k + 1];
                    const double alpha = p - r, beta = q - u;
                    const double theta = pi * (4 * i + 1) / (4.0 * h);
                    const double c = std::cos(theta), s = std::sin(theta);
                    t[2 * f] = p + r;
                    t[2 * f + 1] = q + u;
                    const double p0 = alpha * c, p1 = beta * s, p2 = alpha * s, p3 = beta * c;
                    t[2 * k] = p0 + p1;
                    t[2 * k + 1] = p2 - p3;
                }
            }
        }
        for (int k = 0; k < n; ++k) y[k] = t[static_cast<size_t>(permutation[static_cast<size_t>(k)])];
    }

    /// Transform, unfold, window and overlap-add: N samples into `pcm`.
    void synthesize(const double* x, double* overlap, double* pcm) const {
        std::vector<double> y(static_cast<size_t>(n)), z(static_cast<size_t>(2 * n));
        dct4(x, y.data());
        for (int i = 0; i < n / 2; ++i) z[static_cast<size_t>(i)] = y[static_cast<size_t>(n / 2 + i)];
        for (int i = n / 2; i < 3 * n / 2; ++i) z[static_cast<size_t>(i)] = -y[static_cast<size_t>(3 * n / 2 - 1 - i)];
        for (int i = 3 * n / 2; i < 2 * n; ++i) z[static_cast<size_t>(i)] = -y[static_cast<size_t>(i - 3 * n / 2)];
        for (int i = 0; i < n; ++i) {
            const double current = window[static_cast<size_t>(i)] * z[static_cast<size_t>(i)];
            pcm[i] = current + overlap[i];
            overlap[i] = window[static_cast<size_t>(n + i)] * z[static_cast<size_t>(n + i)];
        }
    }
};

// ---- Decoder state (section 14) -------------------------------------------------------------
struct Channel {
    int prev_sf[31] = {};
    int bex_values[4] = {};
    int bex_mode = 0;
    Noise noise;
    double overlap[256] = {};
    // Per frame:
    int sf[31] = {};
    int p[30] = {}, pf[30] = {};
    int32_t coarse[256] = {}, fine[256] = {};
    double x[256] = {};
};

struct Block {
    explicit Block(Kind k) : kind(k) {}
    Kind kind;
    bool params = false;  // band parameters received since the reset
    int B = 0, Bs = 0, X = 0, Be = 0, Q = 0, Qs = 0, E = 0, Ep = 0;
    Channel ch[2];
};

}  // namespace

class DecoderImpl {
public:
    explicit DecoderImpl(const uint8_t config[4]) : config_(parse_config(config)), transform_(kLog2N[config_.sample_rate_index]) {
        for (Kind k : kBlockLayouts[config_.channel_config]) blocks_.emplace_back(k);
    }

    void reset() {
        for (Block& b : blocks_) b = Block(b.kind);
        position_ = 0;
    }

    template <typename Out>
    size_t decode_frame(const uint8_t* data, size_t size, Out* out) {
        Bits bits(data, size);
        const int n = config_.frame_samples;
        std::vector<double> pcm;
        pcm.reserve(static_cast<size_t>(n * config_.channels));
        std::vector<std::vector<double>> channel_pcm;
        for (Block& b : blocks_) {
            if (b.kind == Kind::Lfe) {
                decode_lfe(bits, b);
            } else {
                decode_block(bits, b);
            }
            bits.align();
            const int channels = b.kind == Kind::Stereo ? 2 : 1;
            for (int c = 0; c < channels; ++c) {
                std::vector<double> samples(static_cast<size_t>(n));
                transform_.synthesize(b.ch[c].x, b.ch[c].overlap, samples.data());
                channel_pcm.push_back(std::move(samples));
            }
        }
        const size_t frame_bytes = bits.position() / 8;
        if (frame_bytes > size) invalid("frame runs past the end of its data");
        position_ = (position_ + 1) % config_.frames_per_superframe;
        for (int i = 0; i < n; ++i) {
            for (size_t c = 0; c < channel_pcm.size(); ++c) {
                *out++ = convert<Out>(channel_pcm[c][static_cast<size_t>(i)]);
            }
        }
        return frame_bytes;
    }

    const Config& config() const { return config_; }
    const int32_t* last_coarse(int block, int channel) const {
        if (block < 0 || block >= static_cast<int>(blocks_.size()) || channel < 0 || channel > 1) return nullptr;
        return blocks_[static_cast<size_t>(block)].ch[channel].coarse;
    }

private:
    template <typename Out>
    static Out convert(double pcm) {
        if constexpr (std::is_same_v<Out, int16_t>) {
            const double r = std::floor(pcm + 0.5);
            return static_cast<int16_t>(std::clamp(r, -32768.0, 32767.0));
        } else {
            return static_cast<float>(pcm / 32768.0);
        }
    }

    void check_header(bool first_in_superframe) const {
        if (first_in_superframe && position_ != 0) invalid("first-in-superframe block in the middle of a superframe");
    }

    // Section 11.4.
    void decode_lfe(Bits& bits, Block& b) {
        const bool first = bits.read(1) == 0;
        const bool reuse = bits.read(1) == 1;
        check_header(first);
        Channel& ch = b.ch[0];
        std::fill(std::begin(ch.sf), std::end(ch.sf), 0);
        ch.sf[0] = static_cast<int>(bits.read(5));
        ch.sf[1] = static_cast<int>(bits.read(5));
        const int p = reuse ? 8 : 4;
        std::fill(std::begin(ch.coarse), std::end(ch.coarse), 0);
        for (int j = 0; j < 4; ++j) ch.coarse[j] = bits.read_signed(p + 1);
        std::fill(std::begin(ch.x), std::end(ch.x), 0.0);
        for (int j = 0; j < 4; ++j) ch.x[j] = ch.coarse[j] * kStep[p];
        for (int u = 0; u < 2; ++u) {
            for (int j = kQuStart[u]; j < kQuStart[u + 1]; ++j) ch.x[j] = ch.x[j] * std::ldexp(1.0, ch.sf[u] - 15);
        }
    }

    // Sections 5..12 for a mono or stereo block.
    void decode_block(Bits& bits, Block& b) {
        const bool stereo = b.kind == Kind::Stereo;
        const bool first = bits.read(1) == 0;
        const bool reuse = bits.read(1) == 1;
        check_header(first);
        if (first && reuse) invalid("first-in-superframe block reuses band parameters");
        const int min_band = config_.high_rate ? 1 : 3;
        const int max_ext = config_.high_rate ? 16 : 18;
        const int prev_e = b.E;  // Ep: the previous frame's E

        // Section 6.
        if (!reuse) {
            b.B = static_cast<int>(bits.read(4)) + min_band;
            b.Bs = stereo ? static_cast<int>(bits.read(4)) + min_band : b.B;
            b.X = static_cast<int>(bits.read(1));
            b.Be = b.X ? static_cast<int>(bits.read(4)) + min_band : 0;
            if (b.B > kMaxBands[config_.sample_rate_index]) invalid("band count " + std::to_string(b.B) + " too large");
            if (b.Bs > b.B) invalid("stereo band count above band count");
            b.Q = kBandToQu[b.B];
            b.Qs = kBandToQu[b.Bs];
            if (b.X) {
                if (b.Be < b.B || b.Be > max_ext) invalid("extension band out of range");
                if (b.Q < 13 || b.Q > 20) invalid("band extension with " + std::to_string(b.Q) + " units");
            }
            b.E = b.X ? kBandToQu[b.Be] : b.Q;
            b.params = true;
        } else if (!b.params) {
            invalid("block reuses band parameters that were never sent");
        }
        b.Ep = prev_e;
        const int Q = b.Q, Qs = b.Qs;

        // Section 7.1.
        const int G = static_cast<int>(bits.read(2));
        int a, e, va, ve;
        if (G != 0) {
            a = static_cast<int>(bits.read(5));
            va = static_cast<int>(bits.read(5));
            e = 31;
            ve = 31;
        } else {
            a = static_cast<int>(bits.read(6));
            e = static_cast<int>(bits.read(6)) + 1;
            va = static_cast<int>(bits.read(5));
            ve = static_cast<int>(bits.read(5));
        }
        const int k = static_cast<int>(bits.read(4));
        if (k > Q || a > e || e > 31) invalid("gradient parameters out of range");
        int g[48];
        for (int i = 0; i < 48; ++i) g[i] = i < e ? va : ve;
        const int L = e - a, D = ve - va;
        if (L > 0 && D != 0) {
            for (int j = 0; j < L; ++j) {
                const int c = kAllocCurve[(j * 48) / L];
                g[a + j] = D > 0 ? va + 1 + (c * (D - 1)) / 31 : va - 1 - (c * (-D - 1)) / 31;
            }
        }

        // Section 8.
        int primary = 0;
        bool signs[30] = {};
        if (stereo) {
            primary = static_cast<int>(bits.read(1));
            const bool present = bits.read(1) == 1;
            if (present) {
                for (int i = Qs; i < Q; ++i) signs[i] = bits.read(1) == 1;
            }
        }

        // Section 9.
        bool bex_apply = false;
        if (b.X) {
            const BexGroup& grp = kBexGroups[Q - 13];
            auto mode_of = [&](uint32_t field) { return grp.nb > 2 ? static_cast<int>(field) : 4; };
            if (stereo) {
                b.ch[1].bex_mode = mode_of(bits.read(2));
            } else {
                bits.skip(1);
            }
            const bool present = bits.read(1) == 1;
            if (present) {
                b.ch[0].bex_mode = mode_of(bits.read(2));
                const int length = static_cast<int>(bits.read(5));
                const int channels = stereo ? 2 : 1;
                if (length > 0) {
                    const size_t start = bits.position();
                    for (int c = 0; c < channels; ++c) {
                        const auto& widths = bex_widths(b.ch[c].bex_mode, grp.nb);
                        for (size_t v = 0; v < widths.size(); ++v) {
                            b.ch[c].bex_values[v] = static_cast<int>(bits.read(widths[v]));
                        }
                    }
                    if (bits.position() - start > static_cast<size_t>(length)) {
                        invalid("band-extension values longer than their length field");
                    }
                } else {
                    for (int c = 0; c < channels; ++c) {
                        const auto& widths = bex_widths(b.ch[c].bex_mode, grp.nb);
                        for (size_t v = 0; v < widths.size(); ++v) {
                            const int max = (1 << widths[v]) - 1;
                            if (b.ch[c].bex_values[v] > max) {
                                std::fprintf(stderr, "[ps4] ATRAC9: reused band-extension value %d clamped to %d\n",
                                             b.ch[c].bex_values[v], max);
                                b.ch[c].bex_values[v] = max;
                            }
                        }
                    }
                }
                bex_apply = true;
            }
        } else {
            if (bits.read(1) == 1) {
                bits.skip(2);
                bits.skip(bits.read(5));
            }
        }

        // Sections 10, 7.2, 11 per channel.
        const int channels = stereo ? 2 : 1;
        for (int c = 0; c < channels; ++c) {
            Channel& ch = b.ch[c];
            read_scale_factors(bits, b, c, first);
            precisions(ch, Q, g, G, k);
            const int coded = !stereo ? Q : (c == primary ? Q : Qs);
            int set[30] = {};
            choose_sets(ch, coded, set);
            std::fill(std::begin(ch.coarse), std::end(ch.coarse), 0);
            std::fill(std::begin(ch.fine), std::end(ch.fine), 0);
            for (int u = 0; u < coded; ++u) read_coarse(bits, ch, u, set[u]);
            for (int u = 0; u < coded; ++u) {
                if (ch.pf[u] == 0) continue;
                for (int j = kQuStart[u]; j < kQuStart[u + 1]; ++j) ch.fine[j] = bits.read_signed(ch.pf[u] + 1);
            }
            // 12.1
            std::fill(std::begin(ch.x), std::end(ch.x), 0.0);
            for (int u = 0; u < coded; ++u) {
                for (int j = kQuStart[u]; j < kQuStart[u + 1]; ++j) {
                    const double coarse = ch.coarse[j] * kStep[ch.p[u]];
                    const double fine = ch.fine[j] * kFineStep[ch.pf[u]];
                    ch.x[j] = coarse + fine;
                }
            }
        }

        // 12.2
        if (stereo && Qs < Q) {
            const double* src = b.ch[primary].x;
            double* dst = b.ch[1 - primary].x;
            for (int u = Qs; u < Q; ++u) {
                for (int j = kQuStart[u]; j < kQuStart[u + 1]; ++j) dst[j] = signs[u] ? -src[j] : src[j];
            }
        }
        // 12.3
        for (int c = 0; c < channels; ++c) {
            Channel& ch = b.ch[c];
            for (int u = 0; u < Q; ++u) {
                const double gain = std::ldexp(1.0, ch.sf[u] - 15);
                for (int j = kQuStart[u]; j < kQuStart[u + 1]; ++j) ch.x[j] = ch.x[j] * gain;
            }
        }
        // 12.4
        if (b.X && bex_apply) {
            for (int c = 0; c < channels; ++c) band_extension(b.ch[c], Q);
        }
    }

    void read_scale_factors(Bits& bits, Block& b, int c, bool first) {
        Channel& ch = b.ch[c];
        const int E = b.E;
        int sf[31] = {};
        const int field = static_cast<int>(bits.read(2));
        enum { A, B, C, D } method;
        const int* ref = nullptr;
        int ref_len = 0;
        bool own_previous = false;
        if (c == 0) {
            static const decltype(A) methods[4] = {A, B, C, D};
            method = methods[field];
            if (field >= 2) {
                ref = ch.prev_sf;
                ref_len = b.Ep;
                own_previous = true;
            }
        } else {
            static const decltype(A) methods[4] = {A, C, D, C};
            method = methods[field];
            if (field == 1 || field == 2) {
                ref = b.ch[0].sf;
                ref_len = E;
            } else if (field == 3) {
                ref = ch.prev_sf;
                ref_len = b.Ep;
                own_previous = true;
            }
        }
        if (own_previous && first) invalid("scale factors reference the previous frame in a first-in-superframe block");
        switch (method) {
            case A: {
                const int wi = static_cast<int>(bits.read(3));
                const int beta = static_cast<int>(bits.read(5));
                const int w = static_cast<int>(bits.read(2)) + 3;
                const std::string book = "U" + std::to_string(w);
                const Huffman& h = huffman(book);
                if (E > 0) sf[0] = static_cast<int>(bits.read(w));
                for (int i = 1; i < E; ++i) sf[i] = (sf[i - 1] + read_symbol(bits, h)) & ((1 << w) - 1);
                for (int i = 0; i < E; ++i) sf[i] = sf[i] + beta - kWeightCurves[wi][i];
                break;
            }
            case B: {
                const int w = static_cast<int>(bits.read(2)) + 2;
                const int beta = w < 5 ? static_cast<int>(bits.read(5)) : 0;
                for (int i = 0; i < E; ++i) sf[i] = beta + static_cast<int>(bits.read(w));
                break;
            }
            case C: {
                const int w = static_cast<int>(bits.read(2)) + 2;
                const std::string book = "S" + std::to_string(w);
                const Huffman& h = huffman(book);
                const int n = std::min(E, ref_len);
                for (int i = 0; i < n; ++i) {
                    const int delta = sign_extend(read_symbol(bits, h), w);
                    sf[i] = ((ref[i] + delta) % 32 + 32) % 32;
                }
                for (int i = n; i < E; ++i) sf[i] = static_cast<int>(bits.read(5));
                break;
            }
            case D: {
                const int beta = static_cast<int>(bits.read(5)) - 16;
                const int w = static_cast<int>(bits.read(2)) + 1;
                const std::string book = "U" + std::to_string(w);
                const Huffman& h = huffman(book);
                const int n = std::min(E, ref_len);
                int t[31] = {};
                t[0] = static_cast<int>(bits.read(w));  // always read
                for (int i = 1; i < n; ++i) t[i] = (t[i - 1] + read_symbol(bits, h)) & ((1 << w) - 1);
                for (int i = n; i < E; ++i) sf[i] = static_cast<int>(bits.read(5));
                for (int i = 0; i < n; ++i) sf[i] = t[i] + beta + ref[i];
                break;
            }
        }
        for (int i = 0; i < E; ++i) {
            if (sf[i] < 0 || sf[i] > 31) invalid("scale factor " + std::to_string(sf[i]) + " out of range");
        }
        std::copy(std::begin(sf), std::end(sf), ch.sf);
        std::copy(std::begin(sf), std::end(sf), ch.prev_sf);
    }

    // Section 7.2.
    static void precisions(Channel& ch, int Q, const int* g, int G, int k) {
        int mask[30] = {};
        for (int i = 1; i < Q; ++i) {
            const int d = ch.sf[i] - ch.sf[i - 1];
            if (d > 1) mask[i] += std::min(d - 1, 5);
            if (d < -1) mask[i - 1] += std::min(-d - 1, 5);
        }
        for (int i = 0; i < 30; ++i) {
            ch.p[i] = 0;
            ch.pf[i] = 0;
        }
        for (int i = 0; i < Q; ++i) {
            int p;
            if (G == 0) {
                p = ch.sf[i] - g[i];
            } else {
                p = ch.sf[i] + mask[i] - g[i];
                if (p > 0) p = G == 1 ? p / 2 : G == 2 ? (3 * p) / 8 : p / 4;
            }
            if (p < 1) p = 1;
            if (i < k) p += 1;
            if (p > 15) {
                int pf = p - 15;
                if (pf > 15) {
                    std::fprintf(stderr, "[ps4] ATRAC9: fine precision %d capped at 15\n", pf);
                    pf = 15;
                }
                ch.pf[i] = pf;
                p = 15;
            }
            ch.p[i] = p;
        }
    }

    // Section 11.1.
    void choose_sets(const Channel& ch, int n, int* set) const {
        if (n <= 1 || config_.high_rate) return;
        int sf[32];
        std::copy(std::begin(ch.sf), std::end(ch.sf), sf);
        sf[n] = sf[n - 1];
        int avg = 0;
        if (n > 12) {
            int sum = 0;
            for (int i = 0; i < 12; ++i) sum += sf[i];
            avg = (sum + 6) / 12;
        }
        for (int i = 8; i < n; ++i) {
            const int prev = sf[i - 1], next = sf[i + 1], cur = sf[i];
            if (cur - std::min(prev, next) >= 3 || 2 * cur - prev - next >= 3) set[i] = 1;
        }
        for (int i = 12; i < n; ++i) {
            if (set[i] != 0) continue;
            const int prev = sf[i - 1], next = sf[i + 1], cur = sf[i];
            const int sixteen = (kQuStart[i + 1] - kQuStart[i]) == 16 ? 1 : 0;
            if (cur - std::min(prev, next) >= 2 && cur >= avg - sixteen) set[i] = 1;
        }
    }

    // Section 11.2.
    void read_coarse(Bits& bits, Channel& ch, int u, int set) {
        const int P = ch.p[u] + 1;
        const int huffman_limit = config_.high_rate ? 1 : 7;
        const int count = kQuStart[u + 1] - kQuStart[u];
        if (P <= huffman_limit) {
            const std::string key = "spectrum_" + std::to_string(set) + "_" + std::to_string(P) + "_" +
                                    std::to_string(qu_group(u));
            const Huffman& h = huffman(key);
            const int vc = h.data->values_per_symbol;
            int j = kQuStart[u];
            for (int s = 0; s < count / vc; ++s) {
                const int symbol = read_symbol(bits, h);
                for (int v = 0; v < vc; ++v) ch.coarse[j++] = sign_extend((symbol >> (v * P)) & ((1 << P) - 1), P);
            }
        } else {
            for (int j = kQuStart[u]; j < kQuStart[u + 1]; ++j) ch.coarse[j] = bits.read_signed(P);
        }
    }

    // Section 12.4.
    void band_extension(Channel& ch, int Q) {
        const BexGroup& grp = kBexGroups[Q - 13];
        const int A = Q, Bu = grp.b_start, Cu = grp.c_start, T = std::max(Cu, 22);
        const int a = kQuStart[A], b = kQuStart[Bu], c = kQuStart[Cu], t = kQuStart[T];
        double* x = ch.x;
        for (int i = 0; i < b - a; ++i) x[a + i] = x[a - 1 - i];
        for (int i = 0; i < c - b; ++i) x[b + i] = x[b - 1 - i];
        for (int i = 0; i < t - c; ++i) x[c + i] = x[c - 1 - i];
        const int* V = ch.bex_values;
        auto noise = [&](int from, int to) {
            if (!ch.noise.initialized) ch.noise.seed(ch.sf);
            for (int j = from; j < to; ++j) x[j] = ch.noise.coefficient();
        };
        auto apply_gains = [&](const double* gamma) {
            for (int i = 0; i < T - A; ++i) {
                for (int j = kQuStart[A + i]; j < kQuStart[A + i + 1]; ++j) x[j] = x[j] * gamma[i];
            }
        };
        switch (ch.bex_mode) {
            case 0: {
                double gamma[8] = {};
                if (grp.nb == 3 || grp.nb == 4) {
                    const TableRow* rows = grp.nb == 3 ? kBex3 : kBex4;
                    gamma[0] = rows[0].values[V[0]];
                    gamma[1] = rows[1].values[V[0]];
                    gamma[2] = rows[2].values[V[1]];
                    gamma[3] = rows[3].values[V[2]];
                    gamma[4] = rows[4].values[V[3]];
                } else {
                    gamma[0] = kBex5[0].values[V[0]];
                    gamma[1] = kBex5[1].values[V[1]];
                    gamma[2] = kBex5[2].values[V[1]];
                }
                gamma[T - A - 1] = std::ldexp(1.0, ch.sf[A] - 15);
                noise(kQuStart[T - 1], kQuStart[T]);
                apply_gains(gamma);
                break;
            }
            case 1: {
                double gamma[8] = {};
                for (int i = 0; i < T - A; ++i) gamma[i] = std::ldexp(1.0, ch.sf[A + i] - 15);
                noise(a, t);
                apply_gains(gamma);
                break;
            }
            case 2:
                for (int j = a; j < b; ++j) x[j] = x[j] * kBexMode2Scale[V[0]];
                for (int j = b; j < c; ++j) x[j] = x[j] * kBexMode2Scale[V[1]];
                break;
            case 3: {
                const double rho = std::pow(2.0, kBexMode3Rate[V[1]]);
                double sigma = kBexMode3Initial[V[0]];
                for (int j = a; j < t; ++j) {
                    sigma = sigma * rho;
                    x[j] = x[j] * sigma;
                }
                break;
            }
            case 4: {
                const double mu = kBexMode4Multiplier[V[0]];
                const double ga = 0.7079468 * mu, gb = 0.5011902 * mu, gc = 0.3548279 * mu;
                for (int j = a; j < b; ++j) x[j] = x[j] * ga;
                for (int j = b; j < c; ++j) x[j] = x[j] * gb;
                for (int j = c; j < t; ++j) x[j] = x[j] * gc;
                break;
            }
            default: invalid("band-extension mode " + std::to_string(ch.bex_mode));
        }
    }

    Config config_;
    Transform transform_;
    std::vector<Block> blocks_;
    int position_ = 0;
};

Config parse_config(const uint8_t cfg[4]) {
    if (cfg[0] != 0xFE) throw std::invalid_argument("ATRAC9: config sync byte is not 0xFE");
    const uint32_t bits = (uint32_t{cfg[1]} << 16) | (uint32_t{cfg[2]} << 8) | cfg[3];
    Config c;
    c.sample_rate_index = static_cast<int>((bits >> 20) & 0xF);
    c.channel_config = static_cast<int>((bits >> 17) & 0x7);
    if ((bits >> 16) & 1u) throw std::invalid_argument("ATRAC9: config check bit is set");
    if (c.channel_config > 5) throw std::invalid_argument("ATRAC9: channel configuration " + std::to_string(c.channel_config));
    c.frame_bytes = static_cast<int>((bits >> 5) & 0x7FF) + 1;
    c.frames_per_superframe = 1 << ((bits >> 3) & 3);
    c.sample_rate = kSampleRates[c.sample_rate_index];
    c.frame_samples = 1 << kLog2N[c.sample_rate_index];
    c.high_rate = c.sample_rate_index >= 8;
    c.superframe_bytes = c.frame_bytes * c.frames_per_superframe;
    c.channels = 0;
    for (Kind k : kBlockLayouts[c.channel_config]) c.channels += k == Kind::Stereo ? 2 : 1;
    return c;
}

Decoder::Decoder(const uint8_t config[4]) : impl_(std::make_unique<DecoderImpl>(config)) {}
Decoder::~Decoder() = default;
const Config& Decoder::config() const { return impl_->config(); }
size_t Decoder::decode_frame(const uint8_t* data, size_t size, int16_t* out) { return impl_->decode_frame(data, size, out); }
size_t Decoder::decode_frame(const uint8_t* data, size_t size, float* out) { return impl_->decode_frame(data, size, out); }
void Decoder::reset() { impl_->reset(); }
const int32_t* Decoder::last_coarse(int block, int channel) const { return impl_->last_coarse(block, channel); }

void Decoder::decode_superframe(const uint8_t* data, size_t size, int16_t* out) {
    const Config& c = config();
    if (size < static_cast<size_t>(c.superframe_bytes)) invalid("superframe shorter than " + std::to_string(c.superframe_bytes) + " bytes");
    size_t offset = 0;
    for (int f = 0; f < c.frames_per_superframe; ++f) {
        offset += decode_frame(data + offset, static_cast<size_t>(c.superframe_bytes) - offset, out);
        out += static_cast<size_t>(c.frame_samples) * static_cast<size_t>(c.channels);
    }
}

bool codebook_code(const char* key, int symbol, uint16_t* bits, int* length) {
    const CodebookData* b = key != nullptr ? find_book(key) : nullptr;
    if (b == nullptr || symbol < 0 || symbol >= b->symbols) return false;
    if (bits != nullptr) *bits = b->codes[symbol].bits;
    if (length != nullptr) *length = b->codes[symbol].length;
    return true;
}

}  // namespace ps4::atrac9
