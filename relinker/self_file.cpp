#include "self_file.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "elf_parser.hpp"

namespace ps4rl {
namespace {

constexpr std::uint8_t kSelfMagic[4] = {0x4F, 0x15, 0x3D, 0x1D};
constexpr std::uint8_t kElfMagic[4] = {0x7F, 'E', 'L', 'F'};
constexpr std::size_t kHeaderSize = 0x20;
constexpr std::size_t kEntrySize = 0x20;
constexpr std::uint64_t kMaxElfSize = std::uint64_t{4} << 30;  // sanity limit: 4 GiB

std::string hex(std::uint64_t v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
    return buf;
}

std::uint64_t read_le(std::span<const std::uint8_t> b, std::uint64_t at, std::size_t n, const char* what) {
    if (at > b.size() || n > b.size() - at) {
        throw ElfError(std::string("SELF: truncated ") + what + " at " + hex(at));
    }
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < n; ++i) v |= std::uint64_t{b[at + i]} << (8 * i);
    return v;
}

bool needed_to_run(std::uint32_t type) {
    return type == elf::PT_LOAD || type == elf::PT_SCE_RELRO || type == elf::PT_DYNAMIC ||
           type == elf::PT_SCE_DYNLIBDATA;
}

}  // namespace

bool is_self(std::span<const std::uint8_t> bytes) {
    return bytes.size() >= 4 && std::memcmp(bytes.data(), kSelfMagic, 4) == 0;
}

SelfInfo parse_self(std::span<const std::uint8_t> bytes) {
    if (!is_self(bytes)) throw ElfError("not a SELF file (bad magic)");
    if (bytes.size() < kHeaderSize) throw ElfError("SELF: truncated header");
    SelfInfo info;
    const auto count = static_cast<std::size_t>(read_le(bytes, 0x18, 2, "entry count"));
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint64_t at = kHeaderSize + i * kEntrySize;
        SelfEntry e;
        e.props = read_le(bytes, at + 0, 8, "entry");
        e.offset = read_le(bytes, at + 8, 8, "entry");
        e.filesz = read_le(bytes, at + 16, 8, "entry");
        e.memsz = read_le(bytes, at + 24, 8, "entry");
        info.entries.push_back(e);
    }
    info.elf_offset = kHeaderSize + count * kEntrySize;
    if (info.elf_offset + 4 > bytes.size() ||
        std::memcmp(bytes.data() + info.elf_offset, kElfMagic, 4) != 0) {
        throw ElfError("SELF: no embedded ELF header after the " + std::to_string(count) +
                       " entries (expected at " + hex(info.elf_offset) + ")");
    }
    return info;
}

std::vector<std::uint8_t> unwrap_self(std::span<const std::uint8_t> bytes, SelfInfo* info_out) {
    SelfInfo info = parse_self(bytes);
    const std::uint64_t eo = info.elf_offset;

    const std::uint64_t phoff = read_le(bytes, eo + 32, 8, "e_phoff");
    const auto phentsize = static_cast<std::size_t>(read_le(bytes, eo + 54, 2, "e_phentsize"));
    const auto phnum = static_cast<std::size_t>(read_le(bytes, eo + 56, 2, "e_phnum"));
    if (phnum == 0 || phentsize != elf::PHDR_SIZE) {
        throw ElfError("SELF: embedded ELF has unexpected program headers (phnum " +
                       std::to_string(phnum) + ", phentsize " + std::to_string(phentsize) + ")");
    }
    const std::uint64_t phdr_end = phoff + std::uint64_t{phnum} * elf::PHDR_SIZE;
    if (phoff < elf::EHDR_SIZE || phdr_end > kMaxElfSize) throw ElfError("SELF: implausible e_phoff");
    // The ELF header and program headers are stored contiguously after the entries.
    read_le(bytes, eo + phdr_end - 1, 1, "program headers");

    struct Seg {
        std::uint32_t type;
        std::uint64_t offset, filesz;
    };
    std::vector<Seg> segs;
    std::uint64_t out_size = phdr_end;
    for (std::size_t i = 0; i < phnum; ++i) {
        const std::uint64_t at = eo + phoff + i * elf::PHDR_SIZE;
        Seg s{static_cast<std::uint32_t>(read_le(bytes, at, 4, "p_type")), read_le(bytes, at + 8, 8, "p_offset"),
              read_le(bytes, at + 32, 8, "p_filesz")};
        if (s.offset > kMaxElfSize || s.filesz > kMaxElfSize - s.offset) {
            throw ElfError("SELF: segment " + std::to_string(i) + " has an implausible file range");
        }
        out_size = std::max(out_size, s.offset + s.filesz);
        segs.push_back(s);
    }

    std::vector<std::uint8_t> out(static_cast<std::size_t>(out_size), 0);
    std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(eo), elf::EHDR_SIZE, out.begin());
    std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(eo + phoff), phnum * elf::PHDR_SIZE,
                out.begin() + static_cast<std::ptrdiff_t>(phoff));
    // A SELF carries no section headers: clear e_shoff / e_shnum / e_shstrndx.
    std::fill_n(out.begin() + 40, 8, 0);
    std::fill_n(out.begin() + 60, 4, 0);

    std::vector<std::pair<std::uint64_t, std::uint64_t>> filled;  // [begin, end) in the ELF
    for (std::size_t i = 0; i < info.entries.size(); ++i) {
        const SelfEntry& e = info.entries[i];
        if (!e.has_segment_data()) continue;  // signatures, digests, metadata
        const unsigned idx = e.segment_index();
        if (idx >= phnum) {
            throw ElfError("SELF entry " + std::to_string(i) + " refers to program header " +
                           std::to_string(idx) + " of " + std::to_string(phnum));
        }
        if (e.encrypted()) {
            throw ElfError("SELF segment " + std::to_string(idx) +
                           " is encrypted; ps4-relinker does not decrypt. Use the decrypted "
                           "executable from your own console dump");
        }
        if (e.compressed()) {
            throw ElfError("SELF segment " + std::to_string(idx) +
                           " is compressed; compressed SELF segments are not supported yet");
        }
        const Seg& s = segs[idx];
        if (e.filesz != s.filesz) {
            throw ElfError("SELF entry " + std::to_string(i) + " holds " + hex(e.filesz) +
                           " bytes but program header " + std::to_string(idx) + " has p_filesz " +
                           hex(s.filesz));
        }
        read_le(bytes, e.offset, 0, "segment data");
        if (e.filesz > bytes.size() - e.offset) {
            throw ElfError("SELF entry " + std::to_string(i) + " data runs past the end of the file");
        }
        std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(e.offset), e.filesz,
                    out.begin() + static_cast<std::ptrdiff_t>(s.offset));
        filled.emplace_back(s.offset, s.offset + s.filesz);
    }

    auto covered = [&](const Seg& s) {
        return std::any_of(filled.begin(), filled.end(), [&](const auto& f) {
            return s.offset >= f.first && s.offset + s.filesz <= f.second;
        });
    };
    std::string missing;
    for (std::size_t i = 0; i < segs.size(); ++i) {
        const Seg& s = segs[i];
        if (s.filesz == 0 || covered(s)) continue;
        const std::string what = std::string(program_header_type_name(s.type)) + " (program header " +
                                 std::to_string(i) + ")";
        if (needed_to_run(s.type)) {
            missing += (missing.empty() ? "" : ", ") + what;
        } else {
            info.warnings.push_back(what + " has no data in the SELF; left zero-filled");
        }
    }
    if (!missing.empty()) throw ElfError("SELF has no data for " + missing);

    if (info_out != nullptr) *info_out = std::move(info);
    return out;
}

}  // namespace ps4rl
