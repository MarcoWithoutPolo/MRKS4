// libSceSaveData: hand-written functions. Generated stubs live in libSceSaveData_stubs.gen.cpp.

#include "ps4/libSceSaveData.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "ps4/libSceUserService.h"
#include "ps4/libkernel_runtime.h"

namespace {
std::atomic<bool> g_initialized{false};
std::mutex g_root_lock;
std::filesystem::path g_root;  // empty: next to the executable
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

int32_t sceSaveDataTerminate() {
    bool expected = true;
    if (!g_initialized.compare_exchange_strong(expected, false)) {
        throw std::runtime_error("sceSaveDataTerminate without initialization (error code not modelled)");
    }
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

}  // namespace ps4::libSceSaveData

// ---- Guest entry points -------------------------------------------------------
namespace sd = ps4::libSceSaveData;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceSaveDataInitialize3(const void* params) {
    return ps4::guest_call<&sd::sceSaveDataInitialize3>("sceSaveDataInitialize3", params);
}
PS4_REGISTER_NID("TywrFKCoLGY", "sceSaveDataInitialize3", sceSaveDataInitialize3);

PS4_API int32_t PS4_SYSV_ABI sceSaveDataTerminate(void) {
    return ps4::guest_call<&sd::sceSaveDataTerminate>("sceSaveDataTerminate");
}
PS4_REGISTER_NID("yKDy8S5yLA0", "sceSaveDataTerminate", sceSaveDataTerminate);

PS4_API int32_t PS4_SYSV_ABI sceSaveDataDirNameSearch(const ps4::libSceSaveData::DirNameSearchCond* cond,
                                                      ps4::libSceSaveData::DirNameSearchResult* result) {
    return ps4::guest_call<&ps4::libSceSaveData::sceSaveDataDirNameSearch>("sceSaveDataDirNameSearch", cond, result);
}
PS4_REGISTER_NID("dyIhnXq-0SM", "sceSaveDataDirNameSearch", sceSaveDataDirNameSearch);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceSaveData)
