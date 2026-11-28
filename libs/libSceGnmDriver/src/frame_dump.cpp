// Frame dumps (see frame_dump.hpp). PNG layout per the PNG specification: signature, IHDR,
// IDAT (a zlib stream of stored deflate blocks), IEND; CRC-32 per chunk, Adler-32 per stream.

#include "frame_dump.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace ps4::gnm {
namespace {

uint32_t crc32(const uint8_t* data, std::size_t n, uint32_t crc = 0) {
    crc = ~crc;
    for (std::size_t i = 0; i < n; ++i) {
        crc ^= data[i];
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

void put32(std::vector<uint8_t>& v, uint32_t x) {
    for (int s = 24; s >= 0; s -= 8) v.push_back(static_cast<uint8_t>(x >> s));
}

void chunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& data) {
    put32(out, static_cast<uint32_t>(data.size()));
    std::vector<uint8_t> body(type, type + 4);
    body.insert(body.end(), data.begin(), data.end());
    out.insert(out.end(), body.begin(), body.end());
    put32(out, crc32(body.data(), body.size()));
}

}  // namespace

bool write_png(const std::string& path, const std::vector<uint32_t>& rgba, uint32_t width, uint32_t height) {
    if (rgba.size() < std::size_t{width} * height) return false;
    // Raw scanlines: filter byte 0, then R G B A per pixel.
    std::vector<uint8_t> raw;
    raw.reserve(std::size_t{height} * (1 + std::size_t{width} * 4));
    for (uint32_t y = 0; y < height; ++y) {
        raw.push_back(0);
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t p = rgba[std::size_t{y} * width + x];
            raw.push_back(static_cast<uint8_t>(p));
            raw.push_back(static_cast<uint8_t>(p >> 8));
            raw.push_back(static_cast<uint8_t>(p >> 16));
            raw.push_back(static_cast<uint8_t>(p >> 24));
        }
    }
    std::vector<uint8_t> z{0x78, 0x01};  // zlib header: deflate, 32K window, no preset dictionary
    uint32_t a = 1, b = 0;
    for (std::size_t at = 0; at < raw.size() || at == 0;) {
        const std::size_t n = std::min<std::size_t>(65535, raw.size() - at);
        const bool last = at + n >= raw.size();
        z.push_back(last ? 1 : 0);  // BFINAL, BTYPE 00 (stored)
        z.push_back(static_cast<uint8_t>(n));
        z.push_back(static_cast<uint8_t>(n >> 8));
        z.push_back(static_cast<uint8_t>(~n));
        z.push_back(static_cast<uint8_t>(~n >> 8));
        for (std::size_t i = 0; i < n; ++i) {
            const uint8_t c = raw[at + i];
            z.push_back(c);
            a = (a + c) % 65521;
            b = (b + a) % 65521;
        }
        at += n;
        if (last) break;
    }
    put32(z, (b << 16) | a);
    std::vector<uint8_t> out{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<uint8_t> ihdr;
    put32(ihdr, width);
    put32(ihdr, height);
    ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});  // 8 bits, RGBA, deflate, filter 0, no interlace
    chunk(out, "IHDR", ihdr);
    chunk(out, "IDAT", z);
    chunk(out, "IEND", {});
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return static_cast<bool>(f);
}

namespace {
// F9 with the title's window in front: the next kCaptureFrames frames, one after the other, as
// captures/<date>_<time>/frame_<n>.png under the working directory - what a flicker looks like,
// from where it is seen. (Uncompressed: about 8 MiB a frame at 1080p.)
constexpr uint32_t kCaptureFrames = 60;
void capture_on_key(const std::vector<uint32_t>& rgba, uint32_t width, uint32_t height) {
#if defined(_WIN32)
    static uint32_t left = 0;
    static bool was_down = false;
    static std::filesystem::path dir;
    bool down = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
    if (down) {  // (the key's state is the whole desktop's)
        DWORD owner = 0;
        const HWND front = GetForegroundWindow();
        down = front != nullptr && GetWindowThreadProcessId(front, &owner) != 0 && owner == GetCurrentProcessId();
    }
    if (down && !was_down && left == 0) {
        char stamp[32] = "capture";
        const std::time_t now = std::time(nullptr);
        if (const std::tm* tm = std::localtime(&now); tm != nullptr) std::strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", tm);
        std::error_code ec;
        dir = std::filesystem::current_path(ec) / "captures" / stamp;
        std::filesystem::create_directories(dir, ec);
        left = kCaptureFrames;
        std::fprintf(stderr, "[ps4] capturing %u frames into %s\n", kCaptureFrames, dir.string().c_str());
    }
    was_down = down;
    if (left == 0) return;
    char name[64];
    std::snprintf(name, sizeof name, "frame_%02u.png", kCaptureFrames - left);
    if (!write_png((dir / name).string(), rgba, width, height)) {
        std::fprintf(stderr, "[ps4] GPU: cannot write %s\n", (dir / name).string().c_str());
        left = 0;
        return;
    }
    if (--left == 0) std::fprintf(stderr, "[ps4] captured %u frames into %s\n", kCaptureFrames, dir.string().c_str());
#else
    (void)rgba;
    (void)width;
    (void)height;
#endif
}
}  // namespace

void maybe_dump_frame(const std::vector<uint32_t>& rgba, uint32_t width, uint32_t height) {
    capture_on_key(rgba, width, height);
    static const char* dir = std::getenv("PS4RL_DUMP_FRAMES");
    if (dir == nullptr || *dir == '\0') return;
    // PS4RL_DUMP_FRAMES_EVERY=<n>: every n-th frame (60 by default).
    static const uint64_t every = [] {
        const char* v = std::getenv("PS4RL_DUMP_FRAMES_EVERY");
        const long long n = v != nullptr ? std::atoll(v) : 0;
        return n > 0 ? static_cast<uint64_t>(n) : uint64_t{60};
    }();
    // PS4RL_DUMP_FRAMES_FROM=<n>: none before frame n (with EVERY=1, consecutive frames of
    // gameplay, to study flicker).
    static const uint64_t from = [] {
        const char* v = std::getenv("PS4RL_DUMP_FRAMES_FROM");
        const long long n = v != nullptr ? std::atoll(v) : 0;
        return n > 0 ? static_cast<uint64_t>(n) : uint64_t{0};
    }();
    static std::atomic<uint64_t> frames{0};
    const uint64_t n = frames++;
    if (n < from || n % every != 0) return;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    char name[64];
    std::snprintf(name, sizeof name, "frame_%05llu.png", static_cast<unsigned long long>(n));
    if (!write_png((std::filesystem::path(dir) / name).string(), rgba, width, height)) {
        std::fprintf(stderr, "[ps4] GPU: cannot write frame dump %s\n", name);
    }
}

}  // namespace ps4::gnm
