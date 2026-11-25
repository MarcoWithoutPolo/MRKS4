// libSceSsl: hand-written functions. Generated stubs live in libSceSsl_stubs.gen.cpp.

#include "ps4/libSceSsl.h"

#include <mutex>
#include <set>
#include <stdexcept>
#include <string>

namespace {
std::mutex g_lock;
std::set<int32_t> g_contexts;
int32_t g_next = 1;
}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceSsl {

int32_t sceSslInit(uint64_t pool_size) {
    if (pool_size == 0) throw std::invalid_argument("sceSslInit: pool size 0");
    const std::lock_guard<std::mutex> guard(g_lock);
    const int32_t id = g_next++;
    g_contexts.insert(id);
    return id;
}

int32_t sceSslTerm(int32_t context) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (g_contexts.erase(context) == 0) {
        throw std::invalid_argument("sceSslTerm: context " + std::to_string(context) + " does not exist");
    }
    return PS4_OK;
}

bool is_context(int32_t context) {
    const std::lock_guard<std::mutex> guard(g_lock);
    return g_contexts.count(context) != 0;
}

}  // namespace ps4::libSceSsl

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceSslInit(uint64_t pool_size) {
    return ps4::guest_call<&ps4::libSceSsl::sceSslInit>("sceSslInit", pool_size);
}
PS4_REGISTER_NID("hdpVEUDFW3s", "sceSslInit", sceSslInit);

PS4_API int32_t PS4_SYSV_ABI sceSslTerm(int32_t context) {
    return ps4::guest_call<&ps4::libSceSsl::sceSslTerm>("sceSslTerm", context);
}
PS4_REGISTER_NID("0K1yQ6Lv-Yc", "sceSslTerm", sceSslTerm);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceSsl)
