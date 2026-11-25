#pragma once
// ATRAC9 decoder, written from the clean-room specification docs/audio/atrac9.md (section
// numbers below refer to it). Used by libSceAjm for codec 1.

#include <cstddef>
#include <cstdint>
#include <memory>

#include "ps4/common.hpp"

namespace ps4::atrac9 {

/// The 4-byte config word (spec section 2), decoded.
struct Config {
    int sample_rate_index = 0;   // R
    int channel_config = 0;      // C
    int frame_bytes = 0;         // F + 1
    int frames_per_superframe = 0;
    int sample_rate = 0;
    int frame_samples = 0;       // N
    int channels = 0;
    bool high_rate = false;
    int superframe_bytes = 0;
};

/// Parses a config word. Throws std::invalid_argument for a bad sync byte, channel
/// configuration 6/7 or a set check bit.
PS4_API Config parse_config(const uint8_t config[4]);

class DecoderImpl;

class PS4_API Decoder {
public:
    explicit Decoder(const uint8_t config[4]);
    ~Decoder();
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    const Config& config() const;
    /// Decodes one frame from `data` (`size` readable bytes; reads past the end see zeros)
    /// into frame_samples x channels interleaved samples. Returns the frame's length in bytes.
    /// Invalid frames throw std::runtime_error ("ATRAC9: ...").
    size_t decode_frame(const uint8_t* data, size_t size, int16_t* out);
    size_t decode_frame(const uint8_t* data, size_t size, float* out);  // pcm / 32768
    /// Decodes a whole superframe (superframe_bytes) into frames_per_superframe frames.
    void decode_superframe(const uint8_t* data, size_t size, int16_t* out);
    /// Section 14 reset: overlap buffers, previous scale factors, band parameters, position.
    void reset();
    /// The coarse quantized coefficients of the last frame (diagnostics and tests).
    const int32_t* last_coarse(int block, int channel) const;

private:
    std::unique_ptr<DecoderImpl> impl_;
};

/// One code of a Huffman codebook from the spec's Appendix B ("U1".."U6", "S2".."S5",
/// "spectrum_<set>_<P>_<group>"): its bits (first transmitted bit most significant) and length
/// (0 = the symbol has no code). False for an unknown codebook or symbol. For tests that
/// build frames.
PS4_API bool codebook_code(const char* key, int symbol, uint16_t* bits, int* length);

}  // namespace ps4::atrac9
