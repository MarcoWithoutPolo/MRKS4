// libSceNpTrophy: hand-written functions. Generated stubs live in libSceNpTrophy_stubs.gen.cpp.

#include "ps4/libSceNpTrophy.h"

#include <bitset>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "ps4/libSceUserService.h"
#include "ps4/libkernel.h"

namespace {

struct Context {
    int32_t user_id;
    uint32_t service_label;
    bool registered = false;
    std::bitset<ps4::libSceNpTrophy::kMaxTrophies> unlocked;
};

std::mutex g_lock;
std::set<int32_t> g_handles;
std::map<int32_t, Context> g_contexts;
int32_t g_next_handle = 1;
int32_t g_next_context = 1;

/// Throws unless `context` and `handle` both exist.
void require_known(const char* fn, int32_t context, int32_t handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (g_contexts.count(context) == 0) {
        throw std::invalid_argument(std::string(fn) + ": context " + std::to_string(context) + " does not exist");
    }
    if (g_handles.count(handle) == 0) {
        throw std::invalid_argument(std::string(fn) + ": handle " + std::to_string(handle) + " does not exist");
    }
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceNpTrophy {

int32_t sceNpTrophyCreateHandle(int32_t* handle) {
    if (handle == nullptr) throw std::invalid_argument("sceNpTrophyCreateHandle: null handle");
    const std::lock_guard<std::mutex> guard(g_lock);
    *handle = g_next_handle++;
    g_handles.insert(*handle);
    return PS4_OK;
}

int32_t sceNpTrophyDestroyHandle(int32_t handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (g_handles.erase(handle) == 0) {
        throw std::invalid_argument("sceNpTrophyDestroyHandle: handle " + std::to_string(handle) + " does not exist");
    }
    return PS4_OK;
}

int32_t sceNpTrophyCreateContext(int32_t* context, int32_t user_id, uint32_t service_label, uint64_t options) {
    if (context == nullptr) throw std::invalid_argument("sceNpTrophyCreateContext: null context");
    if (user_id != libSceUserService::kUserId) {
        throw std::invalid_argument("sceNpTrophyCreateContext: user " + std::to_string(user_id) + " is not logged in");
    }
    if (options != 0) throw std::runtime_error("sceNpTrophyCreateContext: options are not modelled yet");
    const std::lock_guard<std::mutex> guard(g_lock);
    for (const auto& [id, c] : g_contexts) {
        if (c.user_id == user_id && c.service_label == service_label) {
            throw std::runtime_error("sceNpTrophyCreateContext: user " + std::to_string(user_id) +
                                     " already has a context for service label " + std::to_string(service_label));
        }
    }
    *context = g_next_context++;
    g_contexts.emplace(*context, Context{user_id, service_label, false, {}});
    return PS4_OK;
}

int32_t sceNpTrophyDestroyContext(int32_t context) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (g_contexts.erase(context) == 0) {
        throw std::invalid_argument("sceNpTrophyDestroyContext: context " + std::to_string(context) + " does not exist");
    }
    return PS4_OK;
}

std::filesystem::path trophy_store_file(int32_t user_id, uint32_t service_label) {
    // Beside the writable mounts (ps4fs/data -> ps4fs/trophy), so no title path reaches it.
    return libkernel::translate_path("/data").parent_path() / "trophy" /
           ("user" + std::to_string(user_id) + "_label" + std::to_string(service_label) + ".txt");
}

namespace {
/// Reads the unlocked ids (one decimal id per line); a missing file is an empty store.
std::bitset<kMaxTrophies> load_store(const std::filesystem::path& file) {
    std::bitset<kMaxTrophies> unlocked;
    std::ifstream in(file);
    int32_t id = 0;
    while (in >> id) {
        if (id >= 0 && id < kMaxTrophies) unlocked.set(static_cast<size_t>(id));
    }
    return unlocked;
}

void save_store(const std::filesystem::path& file, const std::bitset<kMaxTrophies>& unlocked) {
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    const std::filesystem::path tmp = file.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        for (int32_t id = 0; id < kMaxTrophies; ++id) {
            if (unlocked.test(static_cast<size_t>(id))) out << id << '\n';
        }
        if (!out) throw std::runtime_error("trophy store: cannot write " + tmp.string());
    }
    // Replace atomically: a crash never leaves half a file. On Windows another process (a virus
    // scanner, the indexer) may briefly hold the new file open, so a failed rename is retried
    // for up to about half a second before it fails loudly.
    std::error_code rename_error;
    for (int attempt = 0; attempt < 50; ++attempt) {
        std::filesystem::rename(tmp, file, rename_error);
        if (!rename_error) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    throw std::runtime_error("trophy store: cannot replace " + file.string() + ": " + rename_error.message());
}
}  // namespace

int32_t sceNpTrophyRegisterContext(int32_t context, int32_t handle, uint64_t options) {
    require_known("sceNpTrophyRegisterContext", context, handle);
    if (options != 0) throw std::runtime_error("sceNpTrophyRegisterContext: options are not modelled yet");
    std::error_code ec;
    if (!std::filesystem::exists(libkernel::translate_path(kTrophyPackPath), ec)) return kErrorConfNotInstalled;
    int32_t user = 0;
    uint32_t label = 0;
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        const Context& c = g_contexts.at(context);
        if (c.registered) return kErrorAlreadyRegistered;
        user = c.user_id;
        label = c.service_label;
    }
    const auto unlocked = load_store(trophy_store_file(user, label));  // the pack itself is never read
    const std::lock_guard<std::mutex> guard(g_lock);
    Context& c = g_contexts.at(context);
    c.unlocked = unlocked;
    c.registered = true;
    return PS4_OK;
}

int32_t sceNpTrophyGetTrophyUnlockState(int32_t context, int32_t handle, TrophyFlagArray* flags, uint32_t* count) {
    require_known("sceNpTrophyGetTrophyUnlockState", context, handle);
    if (flags == nullptr || count == nullptr) {
        throw std::invalid_argument("sceNpTrophyGetTrophyUnlockState: null argument");
    }
    const std::lock_guard<std::mutex> guard(g_lock);
    const Context& c = g_contexts.at(context);
    if (!c.registered) return kErrorNotRegistered;
    *flags = TrophyFlagArray{};
    uint32_t known = 0;
    for (int32_t id = 0; id < kMaxTrophies; ++id) {
        if (!c.unlocked.test(static_cast<size_t>(id))) continue;
        flags->bits[id / 32] |= 1u << (id % 32);
        known = static_cast<uint32_t>(id) + 1;
    }
    *count = known;
    return PS4_OK;
}

int32_t sceNpTrophyUnlockTrophy(int32_t context, int32_t handle, int32_t trophy_id, int32_t* platinum_id) {
    require_known("sceNpTrophyUnlockTrophy", context, handle);
    if (platinum_id == nullptr) throw std::invalid_argument("sceNpTrophyUnlockTrophy: null platinum id");
    std::bitset<kMaxTrophies> unlocked;
    std::filesystem::path file;
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        Context& c = g_contexts.at(context);
        if (!c.registered) return kErrorNotRegistered;
        if (trophy_id < 0 || trophy_id >= kMaxTrophies) return kErrorInvalidTrophyId;
        if (c.unlocked.test(static_cast<size_t>(trophy_id))) return kErrorTrophyAlreadyUnlocked;
        c.unlocked.set(static_cast<size_t>(trophy_id));
        unlocked = c.unlocked;
        file = trophy_store_file(c.user_id, c.service_label);
    }
    save_store(file, unlocked);
    return PS4_OK;  // *platinum_id untouched: no platinum is known to unlock
}

}  // namespace ps4::libSceNpTrophy

// ---- Guest entry points -------------------------------------------------------
namespace tr = ps4::libSceNpTrophy;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceNpTrophyCreateHandle(int32_t* handle) {
    return ps4::guest_call<&tr::sceNpTrophyCreateHandle>("sceNpTrophyCreateHandle", handle);
}
PS4_REGISTER_NID("q7U6tEAQf7c", "sceNpTrophyCreateHandle", sceNpTrophyCreateHandle);

PS4_API int32_t PS4_SYSV_ABI sceNpTrophyDestroyHandle(int32_t handle) {
    return ps4::guest_call<&tr::sceNpTrophyDestroyHandle>("sceNpTrophyDestroyHandle", handle);
}
PS4_REGISTER_NID("GNcF4oidY0Y", "sceNpTrophyDestroyHandle", sceNpTrophyDestroyHandle);

PS4_API int32_t PS4_SYSV_ABI sceNpTrophyCreateContext(int32_t* context, int32_t user_id, uint32_t service_label,
                                                      uint64_t options) {
    return ps4::guest_call<&tr::sceNpTrophyCreateContext>("sceNpTrophyCreateContext", context, user_id,
                                                          service_label, options);
}
PS4_REGISTER_NID("XbkjbobZlCY", "sceNpTrophyCreateContext", sceNpTrophyCreateContext);

PS4_API int32_t PS4_SYSV_ABI sceNpTrophyDestroyContext(int32_t context) {
    return ps4::guest_call<&tr::sceNpTrophyDestroyContext>("sceNpTrophyDestroyContext", context);
}
PS4_REGISTER_NID("E1Wrwd07Lr8", "sceNpTrophyDestroyContext", sceNpTrophyDestroyContext);

PS4_API int32_t PS4_SYSV_ABI sceNpTrophyRegisterContext(int32_t context, int32_t handle, uint64_t options) {
    return ps4::guest_call<&tr::sceNpTrophyRegisterContext>("sceNpTrophyRegisterContext", context, handle, options);
}
PS4_REGISTER_NID("TJCAxto9SEU", "sceNpTrophyRegisterContext", sceNpTrophyRegisterContext);

PS4_API int32_t PS4_SYSV_ABI sceNpTrophyGetTrophyUnlockState(int32_t context, int32_t handle,
                                                             tr::TrophyFlagArray* flags, uint32_t* count) {
    return ps4::guest_call<&tr::sceNpTrophyGetTrophyUnlockState>("sceNpTrophyGetTrophyUnlockState", context, handle,
                                                                 flags, count);
}
PS4_REGISTER_NID("LHuSmO3SLd8", "sceNpTrophyGetTrophyUnlockState", sceNpTrophyGetTrophyUnlockState);

PS4_API int32_t PS4_SYSV_ABI sceNpTrophyUnlockTrophy(int32_t context, int32_t handle, int32_t trophy_id,
                                                     int32_t* platinum_id) {
    return ps4::guest_call<&tr::sceNpTrophyUnlockTrophy>("sceNpTrophyUnlockTrophy", context, handle, trophy_id,
                                                         platinum_id);
}
PS4_REGISTER_NID("28xmRUFao68", "sceNpTrophyUnlockTrophy", sceNpTrophyUnlockTrophy);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNpTrophy)
