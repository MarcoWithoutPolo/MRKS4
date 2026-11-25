// libSceHttp: hand-written functions. Generated stubs live in libSceHttp_stubs.gen.cpp.

#include "ps4/libSceHttp.h"

#include <mutex>
#include <set>
#include <stdexcept>
#include <string>

#include "ps4/libSceNet.h"
#include "ps4/libSceSsl.h"

namespace {
std::mutex g_lock;
std::set<int32_t> g_contexts;
int32_t g_next = 1;
}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceHttp {

int32_t sceHttpInit(int32_t net_pool, int32_t ssl_context, uint64_t pool_size) {
    if (!libSceNet::pool_exists(net_pool)) {
        throw std::invalid_argument("sceHttpInit: network pool " + std::to_string(net_pool) + " does not exist");
    }
    if (!libSceSsl::is_context(ssl_context)) {
        throw std::invalid_argument("sceHttpInit: SSL context " + std::to_string(ssl_context) + " does not exist");
    }
    if (pool_size == 0) throw std::invalid_argument("sceHttpInit: pool size 0");
    const std::lock_guard<std::mutex> guard(g_lock);
    const int32_t id = g_next++;
    g_contexts.insert(id);
    return id;
}

int32_t sceHttpTerm(int32_t context) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (g_contexts.erase(context) == 0) {
        throw std::invalid_argument("sceHttpTerm: context " + std::to_string(context) + " does not exist");
    }
    return PS4_OK;
}

}  // namespace ps4::libSceHttp

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceHttpInit(int32_t net_pool, int32_t ssl_context, uint64_t pool_size) {
    return ps4::guest_call<&ps4::libSceHttp::sceHttpInit>("sceHttpInit", net_pool, ssl_context, pool_size);
}
PS4_REGISTER_NID("A9cVMUtEp4Y", "sceHttpInit", sceHttpInit);

PS4_API int32_t PS4_SYSV_ABI sceHttpTerm(int32_t context) {
    return ps4::guest_call<&ps4::libSceHttp::sceHttpTerm>("sceHttpTerm", context);
}
PS4_REGISTER_NID("Ik-KpLTlf7Q", "sceHttpTerm", sceHttpTerm);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceHttp)
