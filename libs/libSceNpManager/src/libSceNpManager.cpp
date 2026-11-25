// libSceNpManager: hand-written functions. Generated stubs live in libSceNpManager_stubs.gen.cpp.

#include "ps4/libSceNpManager.h"

#include <cstring>
#include <mutex>
#include <stdexcept>

namespace {

struct State {
    std::mutex lock;
    std::string title_id;
};

State& state() {
    static State s;
    return s;
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceNpManager {

int32_t sceNpSetNpTitleId(const NpTitleId* title_id, const NpTitleSecret* secret) {
    if (title_id == nullptr || secret == nullptr) {
        throw std::invalid_argument("sceNpSetNpTitleId: null title id or secret");
    }
    const void* nul = std::memchr(title_id->id, '\0', sizeof title_id->id);
    if (nul == nullptr) throw std::invalid_argument("sceNpSetNpTitleId: title id is not NUL-terminated");
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    s.title_id.assign(title_id->id, static_cast<const char*>(nul));
    return PS4_OK;
}

std::string np_title_id() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.title_id;
}

}  // namespace ps4::libSceNpManager

// ---- Guest entry points -------------------------------------------------------
namespace np = ps4::libSceNpManager;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceNpSetNpTitleId(const np::NpTitleId* title_id, const np::NpTitleSecret* secret) {
    return ps4::guest_call<&np::sceNpSetNpTitleId>("sceNpSetNpTitleId", title_id, secret);
}
PS4_REGISTER_NID("Ec63y59l9tw", "sceNpSetNpTitleId", sceNpSetNpTitleId);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNpManager)
