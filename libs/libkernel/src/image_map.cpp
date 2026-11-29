// libkernel: the running executable's sections, for sceKernelVirtualQuery (image_map.hpp).

#include "image_map.hpp"

#include <cstring>
#include <vector>

#include "ps4/libkernel.h"

#if defined(_WIN32)
#  include <windows.h>
#endif

namespace ps4::libkernel::image_map {
namespace {

/// The sections, in address order; read once from the executable's PE headers in memory.
const std::vector<Section>& sections() {
    static const std::vector<Section> list = [] {
        std::vector<Section> out;
#if defined(_WIN32)
        const auto* base = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
        if (base == nullptr) return out;
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return out;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
            return out;
        }
        const uint64_t align = nt->OptionalHeader.SectionAlignment;
        const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
        for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++s) {
            char name[IMAGE_SIZEOF_SHORT_NAME + 1] = {};
            std::memcpy(name, s->Name, IMAGE_SIZEOF_SHORT_NAME);
            if (std::strcmp(name, ".gap") == 0) continue;  // a hole between segments
            const uint64_t size = s->Misc.VirtualSize != 0 ? s->Misc.VirtualSize : s->SizeOfRawData;
            if (size == 0) continue;
            Section sec{};
            sec.start = reinterpret_cast<uint64_t>(base) + s->VirtualAddress;
            sec.end = sec.start + (align > 1 ? (size + align - 1) / align * align : size);
            if ((s->Characteristics & IMAGE_SCN_MEM_READ) != 0) sec.protection |= kProtCpuRead;
            if ((s->Characteristics & IMAGE_SCN_MEM_WRITE) != 0) sec.protection |= kProtCpuWrite;
            if ((s->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0) sec.protection |= kProtCpuExec;
            out.push_back(sec);
        }
#endif
        // (Other hosts: not read yet, so the executable's memory stays unreported there.)
        return out;
    }();
    return list;
}

}  // namespace

std::optional<Section> section_at(uint64_t address, bool find_next) {
    for (const Section& s : sections()) {
        if (address < s.start) return find_next ? std::optional<Section>(s) : std::nullopt;
        if (address < s.end) return s;
    }
    return std::nullopt;
}

}  // namespace ps4::libkernel::image_map
