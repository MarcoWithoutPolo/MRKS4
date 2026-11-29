// param.sfo reader: the title's metadata file (/app0/sce_sys/param.sfo).
//
// Layout (the public PSF format): a 20-byte header ("\0PSF", version, key-table offset,
// data-table offset, entry count) followed by 16-byte index entries (key offset u16,
// format u16, used length u32, maximum length u32, data offset u32). Format 0x0404 is a u32,
// 0x0204 a NUL-terminated UTF-8 string, 0x0004 raw bytes. The file comes from the title dump,
// so every offset and length is checked before it is read.

#include "ps4/libSceAppContentUtil.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace ps4::libSceAppContentUtil {
namespace {

uint32_t le32(const std::vector<uint8_t>& d, size_t at) {
    return static_cast<uint32_t>(d[at]) | static_cast<uint32_t>(d[at + 1]) << 8 |
           static_cast<uint32_t>(d[at + 2]) << 16 | static_cast<uint32_t>(d[at + 3]) << 24;
}
uint16_t le16(const std::vector<uint8_t>& d, size_t at) {
    return static_cast<uint16_t>(d[at] | d[at + 1] << 8);
}

}  // namespace

ParamSfo parse_param_sfo(const std::vector<uint8_t>& d) {
    constexpr size_t kHeader = 20, kEntry = 16;
    if (d.size() < kHeader || std::memcmp(d.data(), "\0PSF", 4) != 0) {
        throw std::runtime_error("param.sfo: not a PSF file");
    }
    const uint32_t key_table = le32(d, 8), data_table = le32(d, 12), count = le32(d, 16);
    if (count > (d.size() - kHeader) / kEntry || key_table > d.size() || data_table > d.size()) {
        throw std::runtime_error("param.sfo: header points outside the file");
    }
    ParamSfo out;
    for (uint32_t i = 0; i < count; ++i) {
        const size_t e = kHeader + i * kEntry;
        const size_t key_at = static_cast<size_t>(key_table) + le16(d, e);
        const uint16_t format = le16(d, e + 2);
        const uint32_t used = le32(d, e + 4);
        const size_t data_at = static_cast<size_t>(data_table) + le32(d, e + 12);
        if (key_at >= d.size() || data_at > d.size() || used > d.size() - data_at) {
            throw std::runtime_error("param.sfo: entry " + std::to_string(i) + " points outside the file");
        }
        const auto key_end = std::find(d.begin() + static_cast<std::ptrdiff_t>(key_at), d.end(), uint8_t{0});
        if (key_end == d.end()) throw std::runtime_error("param.sfo: unterminated key");
        const std::string key(d.begin() + static_cast<std::ptrdiff_t>(key_at), key_end);
        if (format == kSfoInteger) {
            if (used != 4) throw std::runtime_error("param.sfo: integer " + key + " is not 4 bytes");
            out.integers[key] = le32(d, data_at);
        } else if (format == kSfoString) {
            const auto begin = d.begin() + static_cast<std::ptrdiff_t>(data_at);
            const auto end = std::find(begin, begin + static_cast<std::ptrdiff_t>(used), uint8_t{0});
            out.strings[key] = std::string(begin, end);
        }  // raw byte entries (kSfoBytes) are not needed by any caller yet
    }
    return out;
}

ParamSfo read_param_sfo(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) throw std::runtime_error("param.sfo: cannot open " + file.string());
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return parse_param_sfo(bytes);
}

}  // namespace ps4::libSceAppContentUtil
