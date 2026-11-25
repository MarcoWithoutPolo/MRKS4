// ps4rl_at9_wav: finds ATRAC9 streams (RIFF/WAVE .at9 images) inside a file and decodes each
// to a 16-bit PCM .wav with the libSceAjm decoder. A local check against a title's own audio;
// its output belongs in a scratch or build folder, never in the repository.
//
//   ps4rl_at9_wav <file> <out_dir> [max_streams]
//
// Prints one line per stream (offset, format, superframes decoded) and a summary. Exit code 0
// when every ATRAC9 stream decoded without error, 1 otherwise.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "ps4/atrac9.h"

namespace {

uint32_t u32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t{p[3]} << 24); }
uint16_t u16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

void put32(std::ofstream& f, uint32_t v) {
    const char b[4] = {static_cast<char>(v), static_cast<char>(v >> 8), static_cast<char>(v >> 16), static_cast<char>(v >> 24)};
    f.write(b, 4);
}
void put16(std::ofstream& f, uint16_t v) {
    const char b[2] = {static_cast<char>(v), static_cast<char>(v >> 8)};
    f.write(b, 2);
}

void write_wav(const std::filesystem::path& path, const std::vector<int16_t>& pcm, int channels, int rate) {
    std::ofstream f(path, std::ios::binary);
    const auto bytes = static_cast<uint32_t>(pcm.size() * 2);
    f.write("RIFF", 4);
    put32(f, 36 + bytes);
    f.write("WAVEfmt ", 8);
    put32(f, 16);
    put16(f, 1);
    put16(f, static_cast<uint16_t>(channels));
    put32(f, static_cast<uint32_t>(rate));
    put32(f, static_cast<uint32_t>(rate * channels * 2));
    put16(f, static_cast<uint16_t>(channels * 2));
    put16(f, 16);
    f.write("data", 4);
    put32(f, bytes);
    f.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(bytes));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <file> <out_dir> [max_streams]\n", argv[0]);
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    const std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::filesystem::path out_dir = argv[2];
    std::filesystem::create_directories(out_dir);
    const size_t max_streams = argc > 3 ? std::stoul(argv[3]) : static_cast<size_t>(-1);

    size_t found = 0, decoded = 0, failed = 0, other = 0;
    for (size_t at = 0; at + 12 <= data.size() && found < max_streams; ++at) {
        if (std::memcmp(&data[at], "RIFF", 4) != 0 || std::memcmp(&data[at + 8], "WAVE", 4) != 0) continue;
        const size_t riff_end = std::min(data.size(), at + 8 + u32(&data[at + 4]));
        // Walk the chunks: fmt (config inside the extension), data.
        const uint8_t* config = nullptr;
        size_t data_off = 0, data_len = 0;
        for (size_t c = at + 12; c + 8 <= riff_end;) {
            const uint32_t len = u32(&data[c + 4]);
            if (std::memcmp(&data[c], "fmt ", 4) == 0 && len >= 40 && u16(&data[c + 8]) == 0xFFFE) {
                // WAVEFORMATEXTENSIBLE (40 bytes) then the codec's extension: find the config word.
                for (size_t k = c + 8 + 40; k + 4 <= c + 8 + len; ++k) {
                    if (data[k] != 0xFE) continue;
                    try {
                        (void)ps4::atrac9::parse_config(&data[k]);
                        config = &data[k];
                        break;
                    } catch (const std::exception&) {
                    }
                }
            } else if (std::memcmp(&data[c], "data", 4) == 0) {
                data_off = c + 8;
                data_len = std::min<size_t>(len, riff_end - data_off);
            }
            c += 8 + len + (len & 1);
        }
        ++found;
        if (config == nullptr || data_len == 0) {
            ++other;
            continue;
        }
        try {
            ps4::atrac9::Decoder d(config);
            const auto& c = d.config();
            const size_t superframes = data_len / static_cast<size_t>(c.superframe_bytes);
            std::vector<int16_t> pcm(superframes * static_cast<size_t>(c.frame_samples * c.frames_per_superframe * c.channels));
            std::vector<uint8_t> padded(static_cast<size_t>(c.superframe_bytes) + 8, 0);
            for (size_t s = 0; s < superframes; ++s) {
                std::memcpy(padded.data(), &data[data_off + s * static_cast<size_t>(c.superframe_bytes)],
                            static_cast<size_t>(c.superframe_bytes));
                d.decode_superframe(padded.data(), padded.size(),
                                    pcm.data() + s * static_cast<size_t>(c.frame_samples * c.frames_per_superframe * c.channels));
            }
            const auto name = out_dir / ("stream_" + std::to_string(found) + ".wav");
            write_wav(name, pcm, c.channels, c.sample_rate);
            std::printf("0x%08zx  %d Hz x%d, %zu superframes -> %s\n", at, c.sample_rate, c.channels, superframes,
                        name.filename().string().c_str());
            ++decoded;
        } catch (const std::exception& e) {
            std::printf("0x%08zx  FAILED: %s\n", at, e.what());
            ++failed;
        }
        at = riff_end - 1;
    }
    std::printf("%zu RIFF/WAVE streams: %zu ATRAC9 decoded, %zu failed, %zu other formats\n", found, decoded, failed, other);
    return failed == 0 ? 0 : 1;
}
