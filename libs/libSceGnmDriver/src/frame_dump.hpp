#pragma once
// Writes presented frames to disk for inspection (PS4RL_DUMP_FRAMES=<dir>): every 60th flip as
// frame_<n>.png, RGBA8, uncompressed (stored deflate blocks), so no image library is needed.

#include <cstdint>
#include <string>
#include <vector>

namespace ps4::gnm {

/// Encodes RGBA8 pixels (rows of `width`) as a PNG file. Returns false when it cannot write.
bool write_png(const std::string& path, const std::vector<uint32_t>& rgba, uint32_t width, uint32_t height);
/// Called for every presented frame; writes one per 60 when PS4RL_DUMP_FRAMES is set, and the
/// 60 that follow a press of F9 in the title's window (into captures/<date>_<time>).
void maybe_dump_frame(const std::vector<uint32_t>& rgba, uint32_t width, uint32_t height);

}  // namespace ps4::gnm
