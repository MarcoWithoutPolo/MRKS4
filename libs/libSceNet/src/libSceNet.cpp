// libSceNet: hand-written functions. Generated stubs live in libSceNet_stubs.gen.cpp.

#include "ps4/libSceNet.h"

#include <atomic>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>

namespace {
std::atomic<bool> g_initialized{false};
std::mutex g_lock;
std::map<int32_t, std::string> g_pools;  // id -> name
int32_t g_next_pool = 1;
}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceNet {

int32_t sceNetInit() {
    if (g_initialized.exchange(true)) throw std::runtime_error("sceNetInit: the network library is already running");
    return PS4_OK;
}

int32_t sceNetTerm() {
    if (!g_initialized.exchange(false)) throw std::runtime_error("sceNetTerm: the network library is not running");
    return PS4_OK;
}

int32_t sceNetPoolCreate(const char* name, int32_t size, int32_t flags) {
    if (name == nullptr) throw std::invalid_argument("sceNetPoolCreate: null name");
    if (size <= 0) throw std::invalid_argument("sceNetPoolCreate: pool size " + std::to_string(size));
    if (flags != 0) throw std::runtime_error("sceNetPoolCreate: flags " + std::to_string(flags) + " are not modelled yet");
    const std::lock_guard<std::mutex> guard(g_lock);
    const int32_t id = g_next_pool++;
    g_pools.emplace(id, name);
    return id;
}

int32_t sceNetPoolDestroy(int32_t pool) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (g_pools.erase(pool) == 0) {
        throw std::invalid_argument("sceNetPoolDestroy: pool " + std::to_string(pool) + " does not exist");
    }
    return PS4_OK;
}

bool pool_exists(int32_t pool) {
    const std::lock_guard<std::mutex> guard(g_lock);
    return g_pools.count(pool) != 0;
}

bool is_initialized() { return g_initialized; }

}  // namespace ps4::libSceNet

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceNetInit(void) {
    return ps4::guest_call<&ps4::libSceNet::sceNetInit>("sceNetInit");
}
PS4_REGISTER_NID("Nlev7Lg8k3A", "sceNetInit", sceNetInit);

PS4_API int32_t PS4_SYSV_ABI sceNetTerm(void) {
    return ps4::guest_call<&ps4::libSceNet::sceNetTerm>("sceNetTerm");
}
PS4_REGISTER_NID("cTGkc6-TBlI", "sceNetTerm", sceNetTerm);

PS4_API int32_t PS4_SYSV_ABI sceNetPoolCreate(const char* name, int32_t size, int32_t flags) {
    return ps4::guest_call<&ps4::libSceNet::sceNetPoolCreate>("sceNetPoolCreate", name, size, flags);
}
PS4_REGISTER_NID("dgJBaeJnGpo", "sceNetPoolCreate", sceNetPoolCreate);

PS4_API int32_t PS4_SYSV_ABI sceNetPoolDestroy(int32_t pool) {
    return ps4::guest_call<&ps4::libSceNet::sceNetPoolDestroy>("sceNetPoolDestroy", pool);
}
PS4_REGISTER_NID("K7RlrTkI-mw", "sceNetPoolDestroy", sceNetPoolDestroy);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNet)
