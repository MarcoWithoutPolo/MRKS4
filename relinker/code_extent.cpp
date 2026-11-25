#include "code_extent.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ps4rl {
namespace {

// DWARF exception-header pointer encodings (LSB "Exception Frames", DW_EH_PE_*).
constexpr std::uint8_t kEhPeOmit = 0xFF;
constexpr std::uint8_t kEhPeIndirect = 0x80;
constexpr std::uint8_t kEhPeAbsptr = 0x00;
constexpr std::uint8_t kEhPeUleb128 = 0x01;
constexpr std::uint8_t kEhPeUdata2 = 0x02;
constexpr std::uint8_t kEhPeUdata4 = 0x03;
constexpr std::uint8_t kEhPeUdata8 = 0x04;
constexpr std::uint8_t kEhPeSleb128 = 0x09;
constexpr std::uint8_t kEhPeSdata2 = 0x0A;
constexpr std::uint8_t kEhPeSdata4 = 0x0B;
constexpr std::uint8_t kEhPeSdata8 = 0x0C;
constexpr std::uint8_t kEhPePcrel = 0x10;
constexpr std::uint8_t kEhPeDatarel = 0x30;
constexpr std::uint8_t kEhPeDatarelSdata4 = kEhPeDatarel | kEhPeSdata4;  // the search table's

constexpr std::uint64_t kPltStubSize = 16;   // jmp [rip+x]; push imm32; jmp rel32
constexpr std::uint64_t kPltPushOffset = 6;  // GOT slot's initial value points here

/// Bounds-checked reads of file-backed bytes by ELF virtual address.
class VaReader {
public:
    explicit VaReader(const ElfImage& image) : image_(image) {}

    std::optional<std::uint64_t> u(std::uint64_t va, unsigned n) const {
        for (const auto& ph : image_.program_headers()) {
            if (!ph.is_mapped() || va < ph.vaddr) continue;
            const std::uint64_t rel = va - ph.vaddr;
            if (rel >= ph.filesz || ph.filesz - rel < n) continue;
            const auto& bytes = image_.bytes();
            const std::uint64_t off = ph.offset + rel;
            if (off < ph.offset || off > bytes.size() || bytes.size() - off < n) return std::nullopt;
            std::uint64_t v = 0;
            for (unsigned i = 0; i < n; ++i) v |= static_cast<std::uint64_t>(bytes[off + i]) << (8 * i);
            return v;
        }
        return std::nullopt;
    }

    std::optional<std::uint64_t> uleb(std::uint64_t& va) const {
        std::uint64_t v = 0;
        for (unsigned shift = 0; shift < 64; shift += 7) {
            const auto b = u(va++, 1);
            if (!b) return std::nullopt;
            v |= (*b & 0x7F) << shift;
            if ((*b & 0x80) == 0) return v;
        }
        return std::nullopt;
    }

    std::optional<std::int64_t> sleb(std::uint64_t& va) const {
        std::uint64_t v = 0;
        for (unsigned shift = 0; shift < 64; shift += 7) {
            const auto b = u(va++, 1);
            if (!b) return std::nullopt;
            v |= (*b & 0x7F) << shift;
            if ((*b & 0x80) == 0) {
                if (shift + 7 < 64 && (*b & 0x40)) v |= ~std::uint64_t{0} << (shift + 7);
                return static_cast<std::int64_t>(v);
            }
        }
        return std::nullopt;
    }

    /// Reads a DW_EH_PE-encoded value at `va` and advances `va` past it. `datarel_base`
    /// is the base for DW_EH_PE_datarel (only meaningful inside .eh_frame_hdr).
    std::optional<std::uint64_t> encoded(std::uint64_t& va, std::uint8_t enc,
                                         std::optional<std::uint64_t> datarel_base = std::nullopt) const {
        if (enc == kEhPeOmit || (enc & kEhPeIndirect)) return std::nullopt;
        const std::uint64_t field = va;
        auto fixed = [&](unsigned n, bool is_signed) -> std::optional<std::uint64_t> {
            auto v = u(va, n);
            if (!v) return std::nullopt;
            va += n;
            if (is_signed && n < 8 && (*v >> (8 * n - 1)) & 1) *v |= ~std::uint64_t{0} << (8 * n);
            return v;
        };
        std::optional<std::uint64_t> v;
        switch (enc & 0x0F) {
            case kEhPeAbsptr:
            case kEhPeUdata8:
            case kEhPeSdata8: v = fixed(8, false); break;
            case kEhPeUdata2: v = fixed(2, false); break;
            case kEhPeUdata4: v = fixed(4, false); break;
            case kEhPeSdata2: v = fixed(2, true); break;
            case kEhPeSdata4: v = fixed(4, true); break;
            case kEhPeUleb128: v = uleb(va); break;
            case kEhPeSleb128: {
                const auto s = sleb(va);
                if (s) v = static_cast<std::uint64_t>(*s);
                break;
            }
            default: return std::nullopt;
        }
        if (!v) return std::nullopt;
        switch (enc & 0x70) {
            case 0x00: return v;
            case kEhPePcrel: return *v + field;
            case kEhPeDatarel:
                if (!datarel_base) return std::nullopt;
                return *v + *datarel_base;
            default: return std::nullopt;
        }
    }

private:
    const ElfImage& image_;
};

/// Pointer encoding of the FDEs that use the CIE at `cie` ('R' augmentation).
std::optional<std::uint8_t> cie_fde_encoding(const VaReader& r, std::uint64_t cie) {
    const auto length = r.u(cie, 4);
    const auto id = r.u(cie + 4, 4);
    if (!length || *length == 0 || *length == 0xFFFFFFFFu || !id || *id != 0) return std::nullopt;
    std::uint64_t va = cie + 8;
    const auto version = r.u(va++, 1);
    if (!version || (*version != 1 && *version != 3)) return std::nullopt;
    std::string aug;
    for (;;) {
        const auto c = r.u(va++, 1);
        if (!c) return std::nullopt;
        if (*c == 0) break;
        if (aug.size() >= 16) return std::nullopt;
        aug.push_back(static_cast<char>(*c));
    }
    if (!r.uleb(va) || !r.sleb(va)) return std::nullopt;  // code / data alignment factors
    if (*version == 1 ? !r.u(va++, 1) : !r.uleb(va)) return std::nullopt;  // return register
    if (aug.empty()) return kEhPeAbsptr;
    if (aug[0] != 'z' || !r.uleb(va)) return std::nullopt;  // augmentation data length
    for (std::size_t i = 1; i < aug.size(); ++i) {
        switch (aug[i]) {
            case 'R': {
                const auto enc = r.u(va, 1);
                if (!enc) return std::nullopt;
                return static_cast<std::uint8_t>(*enc);
            }
            case 'P': {
                const auto penc = r.u(va++, 1);
                if (!penc || !r.encoded(va, static_cast<std::uint8_t>(*penc & ~kEhPeIndirect))) {
                    return std::nullopt;
                }
                break;
            }
            case 'L': ++va; break;
            case 'S':
            case 'B': break;
            default: return std::nullopt;
        }
    }
    return kEhPeAbsptr;
}

using Range = std::pair<std::uint64_t, std::uint64_t>;

/// [pc_begin, pc_begin + pc_range) of the FDE at `fde`.
std::optional<Range> fde_range(const VaReader& r, std::uint64_t fde,
                               std::map<std::uint64_t, std::optional<std::uint8_t>>& cie_cache) {
    const auto length = r.u(fde, 4);
    const auto cie_ptr = r.u(fde + 4, 4);
    if (!length || *length == 0 || *length == 0xFFFFFFFFu || !cie_ptr || *cie_ptr == 0) return std::nullopt;
    if (*cie_ptr > fde + 4) return std::nullopt;
    const std::uint64_t cie = fde + 4 - *cie_ptr;
    auto it = cie_cache.find(cie);
    if (it == cie_cache.end()) it = cie_cache.emplace(cie, cie_fde_encoding(r, cie)).first;
    if (!it->second) return std::nullopt;
    std::uint64_t va = fde + 8;
    const auto begin = r.encoded(va, *it->second);
    const auto size = r.encoded(va, static_cast<std::uint8_t>(*it->second & 0x0F));
    if (!begin || !size || *begin + *size < *begin) return std::nullopt;
    return Range{*begin, *begin + *size};
}

/// Function ranges listed by .eh_frame_hdr. Empty without PT_GNU_EH_FRAME; nullopt when the
/// table cannot be trusted.
std::optional<std::vector<Range>> unwind_ranges(const ElfImage& image, const VaReader& r) {
    const ProgramHeader* ph = image.find_segment(elf::PT_GNU_EH_FRAME);
    if (ph == nullptr) return std::vector<Range>{};
    const std::uint64_t hdr = ph->vaddr;
    const auto version = r.u(hdr, 1);
    const auto ptr_enc = r.u(hdr + 1, 1);
    const auto count_enc = r.u(hdr + 2, 1);
    const auto table_enc = r.u(hdr + 3, 1);
    if (!version || *version != 1 || !ptr_enc || !count_enc || !table_enc) return std::nullopt;
    if (*table_enc != kEhPeDatarelSdata4) return std::nullopt;
    std::uint64_t va = hdr + 4;
    if (!r.encoded(va, static_cast<std::uint8_t>(*ptr_enc), hdr)) return std::nullopt;
    const auto count = r.encoded(va, static_cast<std::uint8_t>(*count_enc), hdr);
    if (!count || *count > ph->filesz / 8) return std::nullopt;

    std::vector<Range> ranges;
    ranges.reserve(static_cast<std::size_t>(*count));
    std::map<std::uint64_t, std::optional<std::uint8_t>> cie_cache;
    for (std::uint64_t i = 0; i < *count; ++i) {
        const auto loc = r.encoded(va, kEhPeDatarelSdata4, hdr);
        const auto fde = r.encoded(va, kEhPeDatarelSdata4, hdr);
        if (!loc || !fde) return std::nullopt;
        const auto range = fde_range(r, *fde, cie_cache);
        if (!range || range->first != *loc) return std::nullopt;
        ranges.push_back(*range);
    }
    return ranges;
}

}  // namespace

CodeExtent code_extent(const ElfImage& image, const ProgramHeader& segment) {
    const std::uint64_t seg_begin = segment.vaddr;
    const std::uint64_t seg_end = segment.vaddr + segment.filesz;
    const CodeExtent whole{seg_begin, seg_end, false};
    auto inside = [&](std::uint64_t a) { return a >= seg_begin && a < seg_end; };

    const VaReader r(image);
    const auto ranges = unwind_ranges(image, r);
    if (!ranges) return whole;

    std::uint64_t end = 0;
    bool evidence = false;
    for (const auto& [b, e] : *ranges) {
        if (!inside(b)) continue;
        end = std::max(end, e);
        evidence = true;
    }
    for (const auto& rel : image.relocations()) {
        if (rel.type != elf::R_X86_64_JUMP_SLOT) continue;
        const auto push = r.u(rel.offset, 8);
        if (!push || *push < kPltPushOffset || !inside(*push - kPltPushOffset)) continue;
        end = std::max(end, *push - kPltPushOffset + kPltStubSize);
        evidence = true;
    }
    if (!evidence) return whole;
    if (inside(image.header().entry)) end = std::max(end, image.header().entry + 1);
    return {seg_begin, std::min(end, seg_end), true};
}

}  // namespace ps4rl
