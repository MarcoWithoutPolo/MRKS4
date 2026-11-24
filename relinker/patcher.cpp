#include "patcher.hpp"

#include <string>

#include "unimplemented.hpp"

namespace ps4rl {

std::vector<PatchSite> scan_code(std::span<const std::uint8_t> code, std::uint64_t vaddr,
                                 std::uint64_t file_offset) {
    std::vector<PatchSite> sites;
    const std::size_t n = code.size();
    std::size_t i = 0;
    while (i < n) {
        // syscall: 0F 05
        if (i + 1 < n && code[i] == 0x0F && code[i + 1] == 0x05) {
            sites.push_back({PatchKind::Syscall, vaddr + i, file_offset + i, 2, 0, 0});
            i += 2;
            continue;
        }

        // fs-segment load: 64 [REX.W 48-4F] 8B ModRM(mod=00, rm=100) SIB(0x25) disp32
        if (code[i] == 0x64) {
            std::size_t p = i + 1;
            std::uint8_t rex = 0;
            if (p < n && (code[p] & 0xF0) == 0x40) rex = code[p++];
            const bool rex_w = (rex & 0x08) != 0;
            // Need opcode, ModRM, SIB and a 4-byte displacement: p .. p+6 inclusive.
            if (rex_w && p + 7 <= n && code[p] == 0x8B) {
                const std::uint8_t modrm = code[p + 1];
                const std::uint8_t sib = code[p + 2];
                if ((modrm & 0xC7) == 0x04 && sib == 0x25) {
                    const std::uint32_t disp = static_cast<std::uint32_t>(code[p + 3]) |
                                               (static_cast<std::uint32_t>(code[p + 4]) << 8) |
                                               (static_cast<std::uint32_t>(code[p + 5]) << 16) |
                                               (static_cast<std::uint32_t>(code[p + 6]) << 24);
                    PatchSite s;
                    s.kind = PatchKind::FsTlsLoad;
                    s.vaddr = vaddr + i;
                    s.file_offset = file_offset + i;
                    s.length = static_cast<std::uint8_t>(p + 7 - i);
                    // REX.R (bit 2) extends ModRM.reg to r8-r15.
                    s.dest_reg = static_cast<std::uint8_t>(((modrm >> 3) & 7) | ((rex & 0x04) << 1));
                    s.displacement = static_cast<std::int32_t>(disp);
                    sites.push_back(s);
                    i += s.length;
                    continue;
                }
            }
        }
        ++i;
    }
    return sites;
}

std::vector<PatchSite> scan_image(const ElfImage& image) {
    std::vector<PatchSite> all;
    for (const auto& ph : image.program_headers()) {
        if (!ph.is_mapped() || !ph.is_executable() || ph.filesz == 0) continue;
        auto sites = scan_code(image.segment_data(ph), ph.vaddr, ph.offset);
        all.insert(all.end(), sites.begin(), sites.end());
    }
    return all;
}

std::string_view patch_kind_name(PatchKind kind) {
    switch (kind) {
        case PatchKind::Syscall: return "syscall";
        case PatchKind::FsTlsLoad: return "fs-tls-load";
    }
    return "unknown";
}

std::vector<std::uint8_t> rewrite_patch_sites(const ElfImage& /*image*/,
                                              std::span<const PatchSite> sites) {
    relinker_unimplemented("rewrite_patch_sites (" + std::to_string(sites.size()) +
                           " sites; needs disassembler-driven trampolines)");
}

}  // namespace ps4rl
