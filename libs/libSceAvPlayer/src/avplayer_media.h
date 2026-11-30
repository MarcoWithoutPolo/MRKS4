#pragma once
// The media back end of libSceAvPlayer: opens a movie, lists its streams and decodes the
// selected ones in order. Video comes out as NV12, audio as interleaved signed 16-bit PCM.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace ps4::avplayer {

struct MediaStream {
    bool video = false;  ///< else audio (other streams are not listed)
    uint32_t width = 0, height = 0;  ///< video: the picture shown (without the decoder's padding)
    float aspect_ratio = 0.0f;
    uint32_t frame_rate = 0;  ///< video, frames per second (rounded)
    uint32_t channels = 0, sample_rate = 0;  ///< audio
    uint64_t duration_ms = 0;
};

struct Sample {
    uint32_t stream = 0;  ///< index into streams()
    uint64_t time_ms = 0;
    std::vector<uint8_t> bytes;
    // Video: an NV12 surface, `pitch` bytes a row, `rows` luma rows then rows / 2 chroma rows;
    // the picture is its top-left width x height.
    uint32_t pitch = 0, rows = 0, width = 0, height = 0;
};

class Source {
public:
    virtual ~Source() = default;
    virtual const std::vector<MediaStream>& streams() const = 0;
    /// Chooses whether a stream is decoded (all start off).
    virtual void select(uint32_t stream, bool on) = 0;
    /// The next decoded sample of a selected stream; false at the end of the movie.
    virtual bool read(Sample* out) = 0;
    /// Back to the start (looping).
    virtual void rewind() = 0;
};

/// A movie file on the host. Throws std::runtime_error when it cannot be opened or decoded.
std::unique_ptr<Source> open_file(const std::filesystem::path& path);
/// A movie the title handed over in memory (its own file callbacks).
std::unique_ptr<Source> open_memory(std::vector<uint8_t> bytes);

}  // namespace ps4::avplayer
