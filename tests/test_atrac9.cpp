// Tests for the ATRAC9 decoder (libs/libSceAjm, docs/audio/atrac9.md). Frames are built bit by
// bit from the specification (section 13 suggests this); no game audio is used.

#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <vector>

#include "ps4/atrac9.h"
#include "test_framework.hpp"

namespace a9 = ps4::atrac9;

namespace {

struct BitWriter {
    std::vector<uint8_t> bytes;
    size_t pos = 0;
    void put(uint32_t v, int width) {
        for (int i = width - 1; i >= 0; --i) {
            if (pos / 8 >= bytes.size()) bytes.push_back(0);
            if ((v >> i) & 1u) bytes[pos / 8] |= static_cast<uint8_t>(0x80u >> (pos % 8));
            ++pos;
        }
    }
    void code(const char* book, int symbol) {
        uint16_t bits = 0;
        int length = 0;
        CHECK(a9::codebook_code(book, symbol, &bits, &length));
        CHECK(length > 0);
        put(bits, length);
    }
    void align() {
        pos = (pos + 7) / 8 * 8;
        while (bytes.size() < pos / 8) bytes.push_back(0);
    }
};

// Mono, 48 kHz (N = 256), 256-byte frames, one frame per superframe.
const uint8_t kMonoConfig[4] = {0xFE, 0x70, 0x1F, 0xE0};

/// Mono block, Q = 10 units (24 coefficients), gradient G = 0 with value `va` everywhere,
/// method B scale factors all `sf`.
void mono_header(BitWriter& w, int va, int sf) {
    w.put(0, 1);   // first in superframe
    w.put(0, 1);   // band parameters follow
    w.put(0, 4);   // B = 3 -> Q = 10
    w.put(0, 1);   // no band extension
    w.put(0, 2);   // G = 0
    w.put(0, 6);   // a = 0
    w.put(30, 6);  // e = 31
    w.put(static_cast<uint32_t>(va), 5);
    w.put(static_cast<uint32_t>(va), 5);
    w.put(0, 4);   // no boost
    w.put(0, 1);   // H = 0
    w.put(1, 2);   // method B
    w.put(3, 2);   // w = 5, no base
    for (int i = 0; i < 10; ++i) w.put(static_cast<uint32_t>(sf), 5);
}

/// The spec's synthesis (12.5) evaluated directly: DCT-IV as a sum, windows, unfolding.
std::vector<double> reference_frame(const std::vector<double>& x, std::vector<double>& overlap) {
    const int n = 256;
    const double pi = std::acos(-1.0);
    std::vector<double> y(n), z(2 * n), w(n), big(n), v(2 * n), pcm(n);
    for (int k = 0; k < n; ++k) {
        double s = 0;
        for (int i = 0; i < n; ++i) s += x[static_cast<size_t>(i)] * std::cos(pi / n * (i + 0.5) * (k + 0.5));
        y[static_cast<size_t>(k)] = s;
    }
    for (int i = 0; i < n; ++i) w[static_cast<size_t>(i)] = (std::sin(pi * ((i + 0.5) / n - 0.5)) + 1.0) * 0.5;
    for (int i = 0; i < n; ++i) {
        big[static_cast<size_t>(i)] = w[static_cast<size_t>(i)] / (w[static_cast<size_t>(n - 1 - i)] * w[static_cast<size_t>(n - 1 - i)] +
                                                              w[static_cast<size_t>(i)] * w[static_cast<size_t>(i)]);
    }
    for (int i = 0; i < 2 * n; ++i) v[static_cast<size_t>(i)] = i < n ? big[static_cast<size_t>(i)] : big[static_cast<size_t>(2 * n - 1 - i)];
    for (int i = 0; i < n / 2; ++i) z[static_cast<size_t>(i)] = y[static_cast<size_t>(n / 2 + i)];
    for (int i = n / 2; i < 3 * n / 2; ++i) z[static_cast<size_t>(i)] = -y[static_cast<size_t>(3 * n / 2 - 1 - i)];
    for (int i = 3 * n / 2; i < 2 * n; ++i) z[static_cast<size_t>(i)] = -y[static_cast<size_t>(i - 3 * n / 2)];
    for (int i = 0; i < n; ++i) {
        pcm[static_cast<size_t>(i)] = v[static_cast<size_t>(i)] * z[static_cast<size_t>(i)] + overlap[static_cast<size_t>(i)];
        overlap[static_cast<size_t>(i)] = v[static_cast<size_t>(n + i)] * z[static_cast<size_t>(n + i)];
    }
    return pcm;
}

}  // namespace

TEST_CASE(parse_config_reads_the_spec_example) {
    const uint8_t cfg[4] = {0xFE, 0x74, 0x1F, 0xF0};  // section 2 worked example
    const a9::Config c = a9::parse_config(cfg);
    CHECK_EQ(c.sample_rate_index, 7);
    CHECK_EQ(c.sample_rate, 48000);
    CHECK_EQ(c.channel_config, 2);
    CHECK_EQ(c.channels, 2);
    CHECK_EQ(c.frame_bytes, 256);
    CHECK_EQ(c.frames_per_superframe, 4);
    CHECK_EQ(c.superframe_bytes, 1024);
    CHECK_EQ(c.frame_samples, 256);
    const uint8_t bad_sync[4] = {0xFD, 0x74, 0x1F, 0xF0};
    CHECK_THROWS_WITH(a9::parse_config(bad_sync), "sync");
    const uint8_t bad_channels[4] = {0xFE, 0x7C, 0x1F, 0xF0};  // C = 6
    CHECK_THROWS_WITH(a9::parse_config(bad_channels), "channel configuration 6");
    const uint8_t check_bit[4] = {0xFE, 0x75, 0x1F, 0xF0};
    CHECK_THROWS_WITH(a9::parse_config(check_bit), "check bit");
}

TEST_CASE(fixed_width_mono_frames_match_the_spec_synthesis) {
    // va = 10, sf = 25: precision 15 everywhere, so 16-bit fixed-width coefficients.
    BitWriter w;
    mono_header(w, 10, 25);
    for (int j = 0; j < 24; ++j) w.put(j == 0 ? 16000u : j == 5 ? static_cast<uint32_t>(-7000) & 0xFFFFu : 0u, 16);
    w.align();
    a9::Decoder d(kMonoConfig);
    std::vector<int16_t> pcm(256);
    const size_t used = d.decode_frame(w.bytes.data(), w.bytes.size(), pcm.data());
    CHECK_EQ(used, w.bytes.size());
    CHECK_EQ(d.last_coarse(0, 0)[0], 16000);
    CHECK_EQ(d.last_coarse(0, 0)[5], -7000);

    std::vector<double> x(256, 0.0), overlap(256, 0.0);
    const double step = 3.0518043793392844e-05, gain = 1024.0;  // step[15], 2^(25-15)
    x[0] = 16000 * step * gain;
    x[5] = -7000 * step * gain;
    for (int frame = 0; frame < 2; ++frame) {
        if (frame == 1) {
            CHECK_EQ(d.decode_frame(w.bytes.data(), w.bytes.size(), pcm.data()), used);  // overlap with frame 0
        }
        const std::vector<double> ref = reference_frame(x, overlap);
        int worst = 0, nonzero = 0;
        for (int i = 0; i < 256; ++i) {
            const double r = std::floor(ref[static_cast<size_t>(i)] + 0.5);
            const int expect = static_cast<int>(r < -32768 ? -32768 : r > 32767 ? 32767 : r);
            worst = std::max(worst, std::abs(expect - pcm[static_cast<size_t>(i)]));
            if (expect != 0) ++nonzero;
        }
        CHECK(worst <= 1);  // section 13: +-1 LSB is conformant
        CHECK(nonzero > 100);
    }
}

TEST_CASE(huffman_spectrum_mono_frame) {
    // va = 0, sf = 3: precision 3 (P = 4), Huffman codebooks set 0, groups 0 and 1, 2 values
    // per symbol. Unit 0 carries a symbol with two non-zero values, the rest symbol 0 (zeros).
    int chosen = -1, v0 = 0, v1 = 0;
    for (int s = 1; s < 256 && chosen < 0; ++s) {
        int length = 0;
        if (!a9::codebook_code("spectrum_0_4_0", s, nullptr, &length) || length == 0) continue;
        const int a = (s & 15) >= 8 ? (s & 15) - 16 : (s & 15);
        const int b = ((s >> 4) & 15) >= 8 ? ((s >> 4) & 15) - 16 : ((s >> 4) & 15);
        if (a != 0 && b != 0) {
            chosen = s;
            v0 = a;
            v1 = b;
        }
    }
    CHECK(chosen > 0);
    // Group 0 at P = 4 has no code for the all-zero pair: units 0..7 all carry `chosen`.
    BitWriter w;
    mono_header(w, 0, 3);
    for (int u = 0; u < 8; ++u) w.code("spectrum_0_4_0", chosen);  // units 0..7: 2 coefficients each
    for (int u = 8; u < 10; ++u) {                                  // units 8, 9: 4 coefficients, 2 symbols
        w.code("spectrum_0_4_1", 0);                                // (0, 0)
        w.code("spectrum_0_4_1", 0);
    }
    w.align();
    a9::Decoder d(kMonoConfig);
    std::vector<int16_t> pcm(256);
    CHECK_EQ(d.decode_frame(w.bytes.data(), w.bytes.size(), pcm.data()), w.bytes.size());
    for (int j = 0; j < 16; j += 2) {
        CHECK_EQ(d.last_coarse(0, 0)[j], v0);  // lowest bits are the first coefficient
        CHECK_EQ(d.last_coarse(0, 0)[j + 1], v1);
    }
    for (int j = 16; j < 24; ++j) CHECK_EQ(d.last_coarse(0, 0)[j], 0);
}

TEST_CASE(invalid_frames_fail_loudly) {
    a9::Decoder d(kMonoConfig);
    std::vector<int16_t> pcm(256);
    BitWriter reuse;
    reuse.put(1, 1);  // not first in superframe ...
    reuse.put(1, 1);  // ... and reusing band parameters never sent
    reuse.align();
    CHECK_THROWS_WITH(d.decode_frame(reuse.bytes.data(), reuse.bytes.size(), pcm.data()), "never sent");
    BitWriter first_reuse;
    first_reuse.put(0, 1);  // first in superframe ...
    first_reuse.put(1, 1);  // ... reusing band parameters
    first_reuse.align();
    CHECK_THROWS_WITH(d.decode_frame(first_reuse.bytes.data(), first_reuse.bytes.size(), pcm.data()),
                      "first-in-superframe block reuses");
    // A band count above the maximum: high-rate 48 kHz (R = 9, N = 64) allows 8 bands.
    const uint8_t high_rate[4] = {0xFE, 0x90, 0x1F, 0xE0};  // R = 9 (48 kHz, N = 64), max 8 bands
    a9::Decoder hr(high_rate);
    BitWriter too_many;
    too_many.put(0, 2);
    too_many.put(15, 4);  // B = 16 > 8
    too_many.align();
    std::vector<int16_t> pcm64(64);
    CHECK_THROWS_WITH(hr.decode_frame(too_many.bytes.data(), too_many.bytes.size(), pcm64.data()), "band count");
}

int main() { return tf::run_all(); }
