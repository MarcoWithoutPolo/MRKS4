// libSceSaveData: hand-written functions. Generated stubs live in libSceSaveData_stubs.gen.cpp.

#include "ps4/libSceSaveData.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "ps4/libSceUserService.h"
#include "ps4/libSceAppContentUtil.h"
#include "ps4/libkernel.h"
#include "ps4/libkernel_runtime.h"

namespace {
std::atomic<bool> g_initialized{false};
std::mutex g_root_lock;
std::filesystem::path g_root;  // empty: next to the executable

std::mutex g_mounts_lock;
struct Mounted {
    std::string key;  // "<user>/<dir>"
    std::filesystem::path host;
    bool read_only;
};
std::map<int, Mounted> g_mounts;  // N of "/savedataN"

std::string mount_name(int slot) { return "/savedata" + std::to_string(slot); }
}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceSaveData {

int32_t sceSaveDataInitialize3(const void* /*params: titles pass NULL*/) {
    bool expected = false;
    if (!g_initialized.compare_exchange_strong(expected, true)) {
        throw std::runtime_error("sceSaveDataInitialize3 while already initialized (error code not modelled)");
    }
    return PS4_OK;
}

int32_t sceSaveDataInitialize(const void* params) { return sceSaveDataInitialize3(params); }

int32_t sceSaveDataTerminate() {
    bool expected = true;
    if (!g_initialized.compare_exchange_strong(expected, false)) return kErrorNotInitialized;
    return PS4_OK;
}

bool initialized() { return g_initialized.load(); }

std::filesystem::path save_root() {
    const std::lock_guard<std::mutex> guard(g_root_lock);
    return g_root.empty() ? libkernel::rt::host_executable_dir() / "ps4fs" / "savedata" : g_root;
}

void set_save_root(const std::filesystem::path& root) {
    const std::lock_guard<std::mutex> guard(g_root_lock);
    g_root = root;
}

int32_t sceSaveDataDirNameSearch(const DirNameSearchCond* cond, DirNameSearchResult* result) {
    if (cond == nullptr || result == nullptr) throw std::invalid_argument("sceSaveDataDirNameSearch: null argument");
    if (!g_initialized) throw std::runtime_error("sceSaveDataDirNameSearch: save data is not initialized");
    if (cond->user_id != libSceUserService::kUserId) {
        throw std::invalid_argument("sceSaveDataDirNameSearch: user " + std::to_string(cond->user_id) + " is not logged in");
    }
    if (cond->title_id != nullptr) throw std::runtime_error("sceSaveDataDirNameSearch: other titles' saves are not modelled yet");
    if (cond->key != kSortKeyDirName && cond->key != kSortKeyMtime) {
        throw std::runtime_error("sceSaveDataDirNameSearch: sort key " + std::to_string(cond->key) + " is not modelled yet");
    }
    if (cond->order != kSortOrderAscent && cond->order != kSortOrderDescent) {
        throw std::invalid_argument("sceSaveDataDirNameSearch: sort order " + std::to_string(cond->order));
    }
    if (result->params != nullptr || result->infos != nullptr) {
        throw std::runtime_error("sceSaveDataDirNameSearch: save parameters / block information are not modelled yet");
    }
    if (result->dir_names == nullptr && result->dir_names_num != 0) {
        throw std::invalid_argument("sceSaveDataDirNameSearch: room for names but no array");
    }
    std::string pattern;
    bool prefix = false;
    if (cond->dir_name != nullptr) {
        const char* end = static_cast<const char*>(std::memchr(cond->dir_name->data, '\0', sizeof cond->dir_name->data));
        if (end == nullptr) throw std::invalid_argument("sceSaveDataDirNameSearch: directory name is not terminated");
        pattern.assign(cond->dir_name->data, end);
        const auto wildcard = pattern.find('%');
        if (wildcard != std::string::npos) {
            if (wildcard != pattern.size() - 1) {
                throw std::runtime_error("sceSaveDataDirNameSearch: pattern '" + pattern + "' is not modelled yet");
            }
            pattern.pop_back();
            prefix = true;
        }
    }
    struct Hit {
        std::string name;
        std::filesystem::file_time_type mtime;
    };
    std::vector<Hit> hits;
    std::error_code ec;
    const auto dir = save_root() / std::to_string(cond->user_id);
    if (std::filesystem::is_directory(dir, ec)) {
        for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
            if (!e.is_directory()) continue;
            const std::string name = e.path().filename().string();
            if (name.size() >= sizeof(DirName::data)) continue;  // not a valid save directory name
            const bool match = cond->dir_name == nullptr || (prefix ? name.compare(0, pattern.size(), pattern) == 0
                                                                    : name == pattern);
            if (!match) continue;
            // The newest write of any file in the save; the folder's own time when it is empty.
            std::filesystem::file_time_type newest{};
            bool any = false;
            for (const auto& f : std::filesystem::recursive_directory_iterator(e.path(), ec)) {
                if (!f.is_regular_file()) continue;
                const auto t = f.last_write_time(ec);
                if (!ec && (!any || t > newest)) newest = t;
                any = true;
            }
            if (!any) newest = e.last_write_time(ec);
            hits.push_back({name, newest});
        }
    }
    std::sort(hits.begin(), hits.end(), [&](const Hit& a, const Hit& b) {
        if (cond->key == kSortKeyMtime && a.mtime != b.mtime) return a.mtime < b.mtime;
        return a.name < b.name;
    });
    if (cond->order == kSortOrderDescent) std::reverse(hits.begin(), hits.end());
    std::vector<std::string> names;
    for (const Hit& h : hits) names.push_back(h.name);
    result->hit_num = static_cast<uint32_t>(names.size());
    result->set_num = static_cast<uint32_t>(std::min<size_t>(names.size(), result->dir_names_num));
    for (uint32_t i = 0; i < result->set_num; ++i) {
        std::memset(result->dir_names[i].data, 0, sizeof result->dir_names[i].data);
        std::memcpy(result->dir_names[i].data, names[i].data(), names[i].size());
    }
    return PS4_OK;
}

namespace {

void check_user(const char* fn, int32_t user_id) {
    if (!g_initialized) throw std::runtime_error(std::string(fn) + ": save data is not initialized");
    if (user_id != libSceUserService::kUserId) {
        throw std::invalid_argument(std::string(fn) + ": user " + std::to_string(user_id) + " is not logged in");
    }
}

std::string dir_name(const char* fn, const DirName* name) {
    if (name == nullptr) throw std::invalid_argument(std::string(fn) + ": no directory name");
    const char* end = static_cast<const char*>(std::memchr(name->data, '\0', sizeof name->data));
    if (end == nullptr || end == name->data) {
        throw std::invalid_argument(std::string(fn) + ": directory name is empty or not terminated");
    }
    std::string s(name->data, end);
    if (s.find_first_of("/\\:.") != std::string::npos) {
        throw std::invalid_argument(std::string(fn) + ": directory name '" + s + "' is not valid");
    }
    return s;
}

std::string point_name(const char* fn, const MountPoint* mount_point) {
    const char* end = static_cast<const char*>(std::memchr(mount_point->data, '\0', sizeof mount_point->data));
    if (end == nullptr) throw std::invalid_argument(std::string(fn) + ": mount point is not terminated");
    return {mount_point->data, end};
}

// Caller holds g_mounts_lock.
std::map<int, Mounted>::iterator find_mount(const char* fn, const std::string& point) {
    for (auto it = g_mounts.begin(); it != g_mounts.end(); ++it) {
        if (mount_name(it->first) == point) return it;
    }
    throw std::runtime_error(std::string(fn) + ": '" + point + "' is not mounted (error code not modelled)");
}

// The host folder of a mount point that may be written.
std::filesystem::path writable_mount(const char* fn, const MountPoint* mount_point) {
    const std::string point = point_name(fn, mount_point);
    const std::lock_guard<std::mutex> guard(g_mounts_lock);
    const auto it = find_mount(fn, point);
    if (it->second.read_only) throw std::runtime_error(std::string(fn) + ": save mounted read-only (error code not modelled)");
    return it->second.host;
}

}  // namespace

int32_t sceSaveDataMount(const Mount* mount, MountResult* result) {
    if (mount == nullptr || result == nullptr) throw std::invalid_argument("sceSaveDataMount: null argument");
    if (mount->title_id != nullptr) {
        const std::string asked(mount->title_id, strnlen(mount->title_id, 10));
        const auto sfo = libSceAppContentUtil::read_param_sfo(libkernel::translate_path("/app0/sce_sys/param.sfo"));
        const auto own = sfo.strings.find("TITLE_ID");
        if (own == sfo.strings.end() || own->second != asked) {
            throw std::runtime_error("sceSaveDataMount: saves of title '" + asked + "' (not this title's) are not modelled yet");
        }
    }
    Mount2 m2{};
    m2.user_id = mount->user_id;
    m2.dir_name = mount->dir_name;
    m2.blocks = mount->blocks;
    m2.mount_mode = mount->mount_mode;
    return sceSaveDataMount2(&m2, result);
}

int32_t sceSaveDataMount2(const Mount2* mount, MountResult* result) {
    if (mount == nullptr || result == nullptr) throw std::invalid_argument("sceSaveDataMount2: null argument");
    check_user("sceSaveDataMount2", mount->user_id);
    const std::string name = dir_name("sceSaveDataMount2", mount->dir_name);
    const uint32_t mode = mount->mount_mode;
    if ((mode & kMountModeCopyIcon) != 0) {
        throw std::runtime_error("sceSaveDataMount2: mount mode " + std::to_string(mode) + " is not modelled yet");
    }
    // DESTRUCT_OFF: the console otherwise marks a save mounted for writing as broken until it is
    // unmounted (a crash leaves it so); the flag turns that off. Saves here are never marked, so
    // the flag changes nothing (Bloodborne mounts with read-write | destruct-off).
    if ((mode & ~(kMountModeReadOnly | kMountModeReadWrite | kMountModeCreate | kMountModeCreate2 | kMountModeDestructOff)) != 0 ||
        ((mode & kMountModeReadOnly) != 0) == ((mode & kMountModeReadWrite) != 0) ||
        ((mode & kMountModeCreate) != 0 && (mode & kMountModeCreate2) != 0)) {
        throw std::invalid_argument("sceSaveDataMount2: mount mode " + std::to_string(mode));
    }
    const std::string key = std::to_string(mount->user_id) + "/" + name;
    const std::filesystem::path host = save_root() / std::to_string(mount->user_id) / name;
    const std::lock_guard<std::mutex> guard(g_mounts_lock);
    for (const auto& [slot, m] : g_mounts) {
        if (m.key == key) throw std::runtime_error("sceSaveDataMount2: '" + name + "' is already mounted (error code not modelled)");
    }
    int slot = 0;
    while (g_mounts.count(slot) != 0) ++slot;
    if (slot >= kMaxMounts) return kErrorMountFull;
    std::error_code ec;
    const bool exists = std::filesystem::is_directory(host, ec);
    if (exists && (mode & kMountModeCreate) != 0) return kErrorExists;
    if (!exists) {
        // God of War mounts its preferences read-only first and creates them on NOT_FOUND.
        if ((mode & (kMountModeCreate | kMountModeCreate2)) == 0) return kErrorNotFound;
        std::filesystem::create_directories(host, ec);
        if (ec) throw std::runtime_error("sceSaveDataMount2: cannot create " + host.string() + ": " + ec.message());
    }
    const std::string point = mount_name(slot);
    libkernel::mount(point, host, (mode & kMountModeReadOnly) != 0);
    g_mounts.emplace(slot, Mounted{key, host, (mode & kMountModeReadOnly) != 0});
    std::memset(result, 0, sizeof *result);
    std::memcpy(result->mount_point.data, point.data(), point.size());
    return PS4_OK;
}

int32_t sceSaveDataUmount(const MountPoint* mount_point) {
    if (mount_point == nullptr) throw std::invalid_argument("sceSaveDataUmount: null argument");
    const std::string point = point_name("sceSaveDataUmount", mount_point);
    const std::lock_guard<std::mutex> guard(g_mounts_lock);
    const auto it = find_mount("sceSaveDataUmount", point);
    libkernel::unmount(point);
    g_mounts.erase(it);
    return PS4_OK;
}

int32_t sceSaveDataSaveIcon(const MountPoint* mount_point, const Icon* icon) {
    if (mount_point == nullptr || icon == nullptr || icon->buf == nullptr) {
        throw std::invalid_argument("sceSaveDataSaveIcon: null argument");
    }
    if (icon->data_size == 0 || icon->data_size > icon->buf_size || icon->data_size > kIconFileMaxSize) {
        throw std::invalid_argument("sceSaveDataSaveIcon: icon of " + std::to_string(icon->data_size) + " bytes in a " +
                                    std::to_string(icon->buf_size) + "-byte buffer");
    }
    const auto path = icon_path(writable_mount("sceSaveDataSaveIcon", mount_point));
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(static_cast<const char*>(icon->buf), static_cast<std::streamsize>(icon->data_size));
    if (ec || !out) throw std::runtime_error("sceSaveDataSaveIcon: cannot write " + path.string());
    return PS4_OK;
}

std::filesystem::path icon_path(const std::filesystem::path& save_dir) { return save_dir / "sce_sys" / "icon0.png"; }

std::filesystem::path param_path(const std::filesystem::path& save_dir) { return save_dir / "sce_sys" / "param.bin"; }

int32_t sceSaveDataSetParam(const MountPoint* mount_point, uint32_t type, const void* buffer, size_t size) {
    if (mount_point == nullptr || buffer == nullptr) throw std::invalid_argument("sceSaveDataSetParam: null argument");
    const std::filesystem::path host = writable_mount("sceSaveDataSetParam", mount_point);
    const auto path = param_path(host);
    Param param{};
    {
        std::ifstream in(path, std::ios::binary);
        if (in) in.read(reinterpret_cast<char*>(&param), sizeof param);
    }
    const auto set_string = [&](char* field, size_t room) {
        const auto* s = static_cast<const char*>(buffer);
        const void* end = std::memchr(s, '\0', std::min(size, room));
        if (end == nullptr) {
            throw std::invalid_argument("sceSaveDataSetParam: string of type " + std::to_string(type) +
                                        " is not terminated within " + std::to_string(std::min(size, room)) + " bytes");
        }
        std::memset(field, 0, room);
        std::memcpy(field, s, static_cast<size_t>(static_cast<const char*>(end) - s));
    };
    switch (type) {
    case kParamTypeAll: {
        if (size < sizeof(Param)) throw std::invalid_argument("sceSaveDataSetParam: buffer smaller than SceSaveDataParam");
        const auto* p = static_cast<const Param*>(buffer);
        if (std::memchr(p->title, '\0', sizeof p->title) == nullptr ||
            std::memchr(p->sub_title, '\0', sizeof p->sub_title) == nullptr ||
            std::memchr(p->detail, '\0', sizeof p->detail) == nullptr) {
            throw std::invalid_argument("sceSaveDataSetParam: a string of the parameters is not terminated");
        }
        std::memcpy(param.title, p->title, sizeof param.title);
        std::memcpy(param.sub_title, p->sub_title, sizeof param.sub_title);
        std::memcpy(param.detail, p->detail, sizeof param.detail);
        param.user_param = p->user_param;
        break;
    }
    case kParamTypeTitle: set_string(param.title, sizeof param.title); break;
    case kParamTypeSubTitle: set_string(param.sub_title, sizeof param.sub_title); break;
    case kParamTypeDetail: set_string(param.detail, sizeof param.detail); break;
    case kParamTypeUserParam:
        if (size < sizeof(uint32_t)) throw std::invalid_argument("sceSaveDataSetParam: user parameter needs 4 bytes");
        std::memcpy(&param.user_param, buffer, sizeof(uint32_t));
        break;
    default: throw std::invalid_argument("sceSaveDataSetParam: parameter type " + std::to_string(type));
    }
    param.mtime = 0;
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(&param), sizeof param);
    if (ec || !out) throw std::runtime_error("sceSaveDataSetParam: cannot write " + path.string());
    return PS4_OK;
}

int32_t sceSaveDataDelete(const Delete* del) {
    if (del == nullptr) throw std::invalid_argument("sceSaveDataDelete: null argument");
    check_user("sceSaveDataDelete", del->user_id);
    if (del->title_id != nullptr) throw std::runtime_error("sceSaveDataDelete: other titles' saves are not modelled yet");
    const std::string name = dir_name("sceSaveDataDelete", del->dir_name);
    const std::string key = std::to_string(del->user_id) + "/" + name;
    const std::lock_guard<std::mutex> guard(g_mounts_lock);
    for (const auto& [slot, m] : g_mounts) {
        if (m.key == key) throw std::runtime_error("sceSaveDataDelete: '" + name + "' is mounted (error code not modelled)");
    }
    const std::filesystem::path host = save_root() / std::to_string(del->user_id) / name;
    std::error_code ec;
    if (!std::filesystem::is_directory(host, ec)) return kErrorNotFound;
    std::filesystem::remove_all(host, ec);
    if (ec) throw std::runtime_error("sceSaveDataDelete: cannot remove " + host.string() + ": " + ec.message());
    return PS4_OK;
}

int mounted_count() {
    const std::lock_guard<std::mutex> guard(g_mounts_lock);
    return static_cast<int>(g_mounts.size());
}

}  // namespace ps4::libSceSaveData

// ---- Guest entry points -------------------------------------------------------
namespace sd = ps4::libSceSaveData;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceSaveDataInitialize3(const void* params) {
    return ps4::guest_call<&sd::sceSaveDataInitialize3>("sceSaveDataInitialize3", params);
}
PS4_REGISTER_NID("TywrFKCoLGY", "sceSaveDataInitialize3", sceSaveDataInitialize3);

PS4_API int32_t PS4_SYSV_ABI sceSaveDataInitialize(const void* params) {
    return ps4::guest_call<&sd::sceSaveDataInitialize>("sceSaveDataInitialize", params);
}
PS4_REGISTER_NID("ZkZhskCPXFw", "sceSaveDataInitialize", sceSaveDataInitialize);

PS4_API int32_t PS4_SYSV_ABI sceSaveDataTerminate(void) {
    return ps4::guest_call<&sd::sceSaveDataTerminate>("sceSaveDataTerminate");
}
PS4_REGISTER_NID("yKDy8S5yLA0", "sceSaveDataTerminate", sceSaveDataTerminate);

PS4_API int32_t PS4_SYSV_ABI sceSaveDataDirNameSearch(const ps4::libSceSaveData::DirNameSearchCond* cond,
                                                      ps4::libSceSaveData::DirNameSearchResult* result) {
    return ps4::guest_call<&ps4::libSceSaveData::sceSaveDataDirNameSearch>("sceSaveDataDirNameSearch", cond, result);
}
PS4_REGISTER_NID("dyIhnXq-0SM", "sceSaveDataDirNameSearch", sceSaveDataDirNameSearch);

PS4_API int32_t PS4_SYSV_ABI sceSaveDataMount2(const sd::Mount2* mount, sd::MountResult* result) {
    return ps4::guest_call<&sd::sceSaveDataMount2>("sceSaveDataMount2", mount, result);
}
PS4_REGISTER_NID("0z45PIH+SNI", "sceSaveDataMount2", sceSaveDataMount2);

PS4_API int32_t PS4_SYSV_ABI sceSaveDataMount(const sd::Mount* mount, sd::MountResult* result) {
    return ps4::guest_call<&sd::sceSaveDataMount>("sceSaveDataMount", mount, result);
}
PS4_REGISTER_NID("32HQAQdwM2o", "sceSaveDataMount", sceSaveDataMount);

PS4_API int32_t PS4_SYSV_ABI sceSaveDataUmount(const sd::MountPoint* mount_point) {
    return ps4::guest_call<&sd::sceSaveDataUmount>("sceSaveDataUmount", mount_point);
}
PS4_REGISTER_NID("BMR4F-Uek3E", "sceSaveDataUmount", sceSaveDataUmount);

PS4_API int32_t PS4_SYSV_ABI sceSaveDataDelete(const sd::Delete* del) {
    return ps4::guest_call<&sd::sceSaveDataDelete>("sceSaveDataDelete", del);
}
PS4_REGISTER_NID("S1GkePI17zQ", "sceSaveDataDelete", sceSaveDataDelete);

PS4_API int32_t PS4_SYSV_ABI sceSaveDataSaveIcon(const sd::MountPoint* mount_point, const sd::Icon* icon) {
    return ps4::guest_call<&sd::sceSaveDataSaveIcon>("sceSaveDataSaveIcon", mount_point, icon);
}
PS4_REGISTER_NID("c88Yy54Mx0w", "sceSaveDataSaveIcon", sceSaveDataSaveIcon);

PS4_API int32_t PS4_SYSV_ABI sceSaveDataSetParam(const sd::MountPoint* mount_point, uint32_t type, const void* buffer,
                                                 size_t size) {
    return ps4::guest_call<&sd::sceSaveDataSetParam>("sceSaveDataSetParam", mount_point, type, buffer, size);
}
PS4_REGISTER_NID("85zul--eGXs", "sceSaveDataSetParam", sceSaveDataSetParam);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceSaveData)
