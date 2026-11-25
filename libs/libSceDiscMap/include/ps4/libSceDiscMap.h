#pragma once
// libSceDiscMap — clean-room native replacement for the disc map (whether a title's file data
// is read from the Blu-ray disc or the hard drive). A relinked title runs from a fully
// installed dump with no disc: every request is on the hard drive.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceDiscMap {

/// *on_hdd = 1 for every request (no disc). Throws on a null path or output.
PS4_API int32_t sceDiscMapIsRequestOnHDD(const char* path, uint64_t offset, uint64_t size, int32_t* on_hdd);

/// SCE_KERNEL_ERROR_EOPNOTSUPP: what package_location answers.
inline constexpr int32_t kErrorNotSupported = static_cast<int32_t>(0x8002002Du);

/// NID fJgP+wqifno (name unknown; not in the NID database, no match among ~640k candidate
/// names). Callers pass (path, 0, file size, &location, &lba, &blocks) and expect the
/// package location (0 or 1), the start block and a block count of the file's data on the
/// physical medium. Files of a relinked title are plain host files with no package or block
/// layout, so the answer is "not supported" and the outputs are left untouched: Fios2
/// pre-fills them with its "unknown" marker (0x7FFF'FFFF'FFFF'FFFF) and keeps that on failure.
/// Throws on null arguments.
PS4_API int32_t package_location(const char* path, uint32_t flags, uint64_t size, uint64_t* location, uint64_t* lba,
                                 uint64_t* blocks);

}  // namespace ps4::libSceDiscMap

PS4_DECLARE_NID_TABLE(libSceDiscMap);
