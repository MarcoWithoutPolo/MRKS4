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

}  // namespace ps4::libSceDiscMap

PS4_DECLARE_NID_TABLE(libSceDiscMap);
