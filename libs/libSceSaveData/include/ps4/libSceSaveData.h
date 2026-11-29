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
/// The older form (Bloodborne): the same service and state as sceSaveDataInitialize3.
PS4_API int32_t sceSaveDataInitialize(const void* params);
/// Stops the service. kErrorNotInitialized if it was not initialized.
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

// SCE_SAVE_DATA_MOUNT_MODE_*.
inline constexpr uint32_t kMountModeReadOnly = 1, kMountModeReadWrite = 2, kMountModeCreate = 4,
                          kMountModeDestructOff = 8, kMountModeCopyIcon = 16, kMountModeCreate2 = 32;
inline constexpr int kMaxMounts = 16;  // SCE_SAVE_DATA_MOUNT_MAX_COUNT
// SCE_SAVE_DATA_ERROR_* (psdevwiki's error-code table, docs/np_offline.md names it).
inline constexpr int32_t kErrorNotInitialized = static_cast<int32_t>(0x809F0001u);
inline constexpr int32_t kErrorExists = static_cast<int32_t>(0x809F0007u);
inline constexpr int32_t kErrorNotFound = static_cast<int32_t>(0x809F0008u);
inline constexpr int32_t kErrorMountFull = static_cast<int32_t>(0x809F000Cu);

/// SceSaveDataMountPoint: "/savedata0" .. "/savedata15".
struct MountPoint {
    char data[16];
};

/// SceSaveDataMount2 (64 bytes).
struct Mount2 {
    int32_t user_id;
    uint32_t padding0;
    const DirName* dir_name;
    uint64_t blocks;  // size to reserve when creating, in 32 KiB blocks
    uint32_t mount_mode;
    uint8_t reserved[32];
    uint32_t padding1;
};
static_assert(sizeof(Mount2) == 64);

#pragma pack(push, 1)
/// SceSaveDataMountResult (60 bytes, packed).
struct MountResult {
    MountPoint mount_point;
    uint64_t required_blocks;  // blocks missing when there is no room
    uint32_t progress;
    uint8_t reserved[32];
};
#pragma pack(pop)
static_assert(sizeof(MountResult) == 60);

/// SceSaveDataDelete (64 bytes).
struct Delete {
    int32_t user_id;
    int32_t padding0;
    const TitleId* title_id;  // NULL: this title
    const DirName* dir_name;
    uint32_t unused;
    uint8_t reserved[32];
    int32_t padding1;
};
static_assert(sizeof(Delete) == 64);

/// Mounts save directory `dir_name` of the logged-in user at the first free "/savedataN".
/// Exactly one of READ_ONLY / READ_WRITE; CREATE makes a new save, CREATE2 makes one or
/// mounts the one there. The host has room, so required_blocks is 0 and `blocks` is not
/// reserved. kErrorExists for CREATE on an existing save, kErrorNotFound for a missing save
/// without CREATE/CREATE2, kErrorMountFull for a 17th mount. Cases whose PS4 error code we
/// do not know throw: a save mounted twice, and the DESTRUCT_OFF / COPY_ICON modes (not
/// modelled yet).
PS4_API int32_t sceSaveDataMount2(const Mount2* mount, MountResult* result);

/// SceSaveDataMount, the older record (80 bytes; layout read from Bloodborne's call, which
/// copies a 10-byte title id, a 32-byte directory name and a 65-byte fingerprint into it).
struct Mount {
    int32_t user_id;
    uint32_t padding0;
    const char* title_id;     ///< NULL or the running title's own TITLE_ID
    const DirName* dir_name;
    const char* fingerprint;  ///< the title's save-data passcode: not checked (saves are plain host files)
    uint64_t blocks;
    uint32_t mount_mode;
    uint8_t reserved[32];
    uint32_t padding1;
};
static_assert(sizeof(Mount) == 80);
/// The older form: sceSaveDataMount2 with the same user, directory, blocks and mode. Another
/// title's saves (a title id other than param.sfo's TITLE_ID) throw: not modelled yet.
PS4_API int32_t sceSaveDataMount(const Mount* mount, MountResult* result);
/// Unmounts a mount point returned by sceSaveDataMount2; unknown mount points throw.
PS4_API int32_t sceSaveDataUmount(const MountPoint* mount_point);
/// Deletes a save directory of this title. kErrorNotFound for a missing save; a mounted one
/// throws (code not known).
PS4_API int32_t sceSaveDataDelete(const Delete* del);
/// SceSaveDataIcon (56 bytes): a PNG of 228x128 pixels.
struct Icon {
    void* buf;
    size_t buf_size;
    size_t data_size;
    uint8_t reserved[32];
};
static_assert(sizeof(Icon) == 56);
inline constexpr size_t kIconFileMaxSize = 116736;  // SCE_SAVE_DATA_ICON_FILE_MAXSIZE

/// Writes the icon's PNG bytes to the mounted save's sce_sys/icon0.png. The image is not
/// decoded. Unknown or read-only mount points throw (error codes not modelled).
PS4_API int32_t sceSaveDataSaveIcon(const MountPoint* mount_point, const Icon* icon);
/// Where a save directory keeps its icon.
PS4_API std::filesystem::path icon_path(const std::filesystem::path& save_dir);

// SCE_SAVE_DATA_PARAM_TYPE_*.
inline constexpr uint32_t kParamTypeAll = 0, kParamTypeTitle = 1, kParamTypeSubTitle = 2, kParamTypeDetail = 3,
                          kParamTypeUserParam = 4;

#pragma pack(push, 1)
/// SceSaveDataParam (1328 bytes, packed). Strings are NUL-terminated UTF-8.
struct Param {
    char title[128];
    char sub_title[128];
    char detail[1024];
    uint32_t user_param;
    uint32_t padding0;
    int64_t mtime;  // filled in when read back
    uint8_t reserved[32];
};
#pragma pack(pop)
static_assert(sizeof(Param) == 1328);

/// Sets one parameter (`type` 1-4: a string or the u32 user parameter) or all of them (0: a
/// Param) of a mounted save. They are kept in the save's sce_sys/param.bin as a Param (our
/// own format; the console's layout is not in our references). Unknown or read-only mount
/// points throw (error codes not modelled).
PS4_API int32_t sceSaveDataSetParam(const MountPoint* mount_point, uint32_t type, const void* buffer, size_t size);
/// Where a save directory keeps its parameters.
PS4_API std::filesystem::path param_path(const std::filesystem::path& save_dir);

/// Mount points in use (tests).
PS4_API int mounted_count();

}  // namespace ps4::libSceSaveData

PS4_DECLARE_NID_TABLE(libSceSaveData);
