#pragma once
// Wraps a synthetic ELF into a SELF container with plain segments (the shape a console dump
// produces for a decrypted executable), for tests. Self-contained: no relinker headers.

#include <cstdint>
#include <vector>

namespace synth_self {

struct Options {
    bool encrypt_first = false;      ///< mark the first data entry encrypted
    bool compress_first = false;     ///< mark the first data entry compressed
    std::uint32_t drop_type = 0;     ///< omit data for program headers of this type (0 = none)
    bool wrong_size_first = false;   ///< first data entry's filesz disagrees with p_filesz
};

inline std::uint64_t rd(const std::vector<std::uint8_t>& b, std::size_t at, std::size_t n) {
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < n; ++i) v |= std::uint64_t{b.at(at + i)} << (8 * i);
    return v;
}

inline void wr(std::vector<std::uint8_t>& b, std::size_t at, std::uint64_t v, std::size_t n) {
    if (b.size() < at + n) b.resize(at + n, 0);
    for (std::size_t i = 0; i < n; ++i) b[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
}

inline std::vector<std::uint8_t> wrap(const std::vector<std::uint8_t>& elf, const Options& o = {}) {
    const std::size_t phoff = static_cast<std::size_t>(rd(elf, 32, 8));
    const std::size_t phnum = static_cast<std::size_t>(rd(elf, 56, 2));
    struct Seg { std::size_t index; std::uint64_t offset, filesz; };
    std::vector<Seg> data;
    for (std::size_t i = 0; i < phnum; ++i) {
        const std::size_t at = phoff + 56 * i;
        const auto type = static_cast<std::uint32_t>(rd(elf, at, 4));
        const std::uint64_t filesz = rd(elf, at + 32, 8);
        if (filesz == 0 || (o.drop_type != 0 && type == o.drop_type)) continue;
        data.push_back({i, rd(elf, at + 8, 8), filesz});
    }

    const std::size_t count = data.size() + 1;  // + one metadata entry (no segment data)
    const std::size_t elf_off = 0x20 + 0x20 * count;
    std::vector<std::uint8_t> s;
    wr(s, 0x00, 0x1D3D154F, 4);  // magic 4F 15 3D 1D
    wr(s, 0x04, 0x00, 1);        // version
    wr(s, 0x05, 0x01, 1);        // mode
    wr(s, 0x06, 0x01, 1);        // endian
    wr(s, 0x07, 0x12, 1);        // attributes
    wr(s, 0x18, count, 2);
    // Embedded ELF header + program headers, contiguous after the entries.
    for (std::size_t i = 0; i < 64; ++i) wr(s, elf_off + i, elf[i], 1);
    for (std::size_t i = 0; i < 56 * phnum; ++i) wr(s, elf_off + phoff + i, elf[phoff + i], 1);

    std::size_t cursor = (elf_off + phoff + 56 * phnum + 15) & ~std::size_t{15};
    auto entry = [&](std::size_t n, std::uint64_t props, std::uint64_t off, std::uint64_t size) {
        wr(s, 0x20 + 0x20 * n + 0, props, 8);
        wr(s, 0x20 + 0x20 * n + 8, off, 8);
        wr(s, 0x20 + 0x20 * n + 16, size, 8);
        wr(s, 0x20 + 0x20 * n + 24, size, 8);
    };
    entry(0, 0x0, cursor, 0x40);  // metadata blob (e.g. digests): ignored when unwrapping
    for (std::size_t i = 0; i < 0x40; ++i) wr(s, cursor + i, 0xA5, 1);
    cursor += 0x40;
    for (std::size_t k = 0; k < data.size(); ++k) {
        std::uint64_t props = (std::uint64_t{data[k].index} << 20) | 0x800 | 0x4 | 0x1;  // blocked|signed|ordered
        if (k == 0 && o.encrypt_first) props |= 0x2;
        if (k == 0 && o.compress_first) props |= 0x8;
        const std::uint64_t size = data[k].filesz + ((k == 0 && o.wrong_size_first) ? 1 : 0);
        entry(k + 1, props, cursor, size);
        for (std::uint64_t i = 0; i < data[k].filesz; ++i) {
            wr(s, cursor + i, elf[static_cast<std::size_t>(data[k].offset + i)], 1);
        }
        cursor = (cursor + static_cast<std::size_t>(size) + 15) & ~std::size_t{15};
        if (s.size() < cursor) s.resize(cursor, 0);
    }
    wr(s, 0x10, s.size(), 8);  // file size
    return s;
}

}  // namespace synth_self
