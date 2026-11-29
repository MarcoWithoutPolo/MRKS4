#pragma once
// A host H.264 decoder behind libSceVideodec. Windows: Media Foundation (videodec_mf.cpp).

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ps4/common.hpp"

namespace ps4::videodec {

/// One decoded picture in NV12: a luma plane then interleaved chroma, `pitch` bytes per row.
struct Frame {
    int width = 0, height = 0, pitch = 0;
    int64_t pts = 0;
    std::vector<uint8_t> nv12;
};

class PS4_API Backend {
public:
    virtual ~Backend() = default;
    virtual std::string name() const = 0;
    /// Feeds one access unit (Annex B byte stream); appends the pictures that came out.
    virtual void decode(const uint8_t* data, size_t size, int64_t pts, std::vector<Frame>& out) = 0;
    /// End of stream: appends the pictures still held back.
    virtual void flush(std::vector<Frame>& out) = 0;
    /// Drops everything held back (a seek).
    virtual void reset() = 0;
};

/// The host's H.264 decoder for streams up to `max_width` x `max_height`. Throws
/// std::runtime_error naming what failed when none is available.
PS4_API std::unique_ptr<Backend> make_backend(int max_width, int max_height);

/// The `width` x `height` picture at (`x`, `y`) of an NV12 surface of `rows` luma rows of
/// `pitch` bytes (chroma after them, `rows` / 2 rows): its luma rows, then its chroma rows,
/// each `pitch` bytes. Decoders pad pictures to whole macroblocks (1080 rows decode as 1088),
/// and the padding rows are not picture (zeros: a green band when shown). `x` and `y` even.
/// Throws std::invalid_argument when the area is not inside the surface.
PS4_API std::vector<uint8_t> crop_nv12(const uint8_t* surface, size_t bytes, int pitch, int rows, int x, int y, int width,
                                       int height);

}  // namespace ps4::videodec
