// libSceNpTrophy: hand-written functions. Generated stubs live in libSceNpTrophy_stubs.gen.cpp.

#include "ps4/libSceNpTrophy.h"

#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

#include "ps4/libSceUserService.h"

namespace {

struct Context {
    int32_t user_id;
    uint32_t service_label;
};

std::mutex g_lock;
std::set<int32_t> g_handles;
std::map<int32_t, Context> g_contexts;
int32_t g_next_handle = 1;
int32_t g_next_context = 1;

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
    g_contexts.emplace(*context, Context{user_id, service_label});
    return PS4_OK;
}

int32_t sceNpTrophyDestroyContext(int32_t context) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (g_contexts.erase(context) == 0) {
        throw std::invalid_argument("sceNpTrophyDestroyContext: context " + std::to_string(context) + " does not exist");
    }
    return PS4_OK;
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

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNpTrophy)
