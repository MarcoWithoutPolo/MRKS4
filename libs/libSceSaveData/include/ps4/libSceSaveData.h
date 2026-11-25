#pragma once
// libSceSaveData — clean-room native replacement for the save-data service.
//
// Functions are added as titles reach them; layouts come from the documented structures and
// from how titles call them. The save-data error codes are not in our references, so misuse
// whose PS4 error code we would have to guess fails loudly.

#include <cstddef>
#include <cstdint>
#include <filesystem>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceSaveData {

/// Starts the service (titles pass NULL params). A second call before Terminate throws.
PS4_API int32_t sceSaveDataInitialize3(const void* params);
/// Stops the service. Throws if it was not initialized.
PS4_API int32_t sceSaveDataTerminate();
PS4_API bool initialized();

/// Where saves live: a folder per save directory under `<root>/<user id>/`. The root is
/// `ps4fs/savedata` next to the running executable, like the other writable mounts; tests
/// may point it elsewhere.
PS4_API std::filesystem::path save_root();
PS4_API void set_save_root(const std::filesystem::path& root);

/// SceSaveDataDirName / SceSaveDataTitleId.
struct DirName {
    char data[32];
};
struct TitleId {
    char data[10];
    char padding[6];
};

// SCE_SAVE_DATA_SORT_KEY_* / SORT_ORDER_*.
inline constexpr uint32_t kSortKeyDirName = 0, kSortKeyMtime = 3;
inline constexpr uint32_t kSortOrderAscent = 0, kSortOrderDescent = 1;

/// SceSaveDataDirNameSearchCond (64 bytes).
struct DirNameSearchCond {
    int32_t user_id;
    int32_t padding0;
    const TitleId* title_id;  // NULL: this title
    const DirName* dir_name;  // NULL: every save; "%" at the end matches any suffix
    uint32_t key;
    uint32_t order;
    uint8_t reserved[32];
};
static_assert(sizeof(DirNameSearchCond) == 64);

/// SceSaveDataDirNameSearchResult (56 bytes).
struct DirNameSearchResult {
    uint32_t hit_num;   // every match
    int32_t padding0;
    DirName* dir_names;
    uint32_t dir_names_num;  // room in dir_names
    uint32_t set_num;        // names written
    void* params;
    void* infos;
    uint8_t reserved[12];
    int32_t padding1;
};
static_assert(sizeof(DirNameSearchResult) == 56);

/// Lists this title's save directories of the logged-in user that match the condition, sorted
/// by name or by modification time (the newest write of any file in the save, the folder's
/// own time when it is empty; ties by name).
/// Other titles' saves, other sort keys, a "%" anywhere but at the end, and requests
/// for parameters or block information throw (not modelled yet).
PS4_API int32_t sceSaveDataDirNameSearch(const DirNameSearchCond* cond, DirNameSearchResult* result);

}  // namespace ps4::libSceSaveData

PS4_DECLARE_NID_TABLE(libSceSaveData);
