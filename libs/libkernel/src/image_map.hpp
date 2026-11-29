#pragma once
// The executable's own memory as sceKernelVirtualQuery reports it (libkernel internal).
//
// A relinked title is one host image: the executable's segments and those of every bundled
// module are sections of it (relinker/pe_emitter.cpp). On a PS4 those segments are mappings
// like any other, and titles query them: God of War checks that a static buffer of its own
// is mapped before using it. The relinker fills holes between segments with ".gap" sections,
// which are not mapped memory and are left out.

#include <cstdint>
#include <optional>

namespace ps4::libkernel::image_map {

/// One section of the running executable: [start, end), SCE protection bits (kProtCpu*).
struct Section {
    uint64_t start;
    uint64_t end;
    int32_t protection;
};

/// The section containing `address`; with `find_next`, else the first one above it.
std::optional<Section> section_at(uint64_t address, bool find_next);

}  // namespace ps4::libkernel::image_map
