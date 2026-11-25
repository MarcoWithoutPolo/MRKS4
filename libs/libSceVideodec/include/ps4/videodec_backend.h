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

}  // namespace ps4::videodec
