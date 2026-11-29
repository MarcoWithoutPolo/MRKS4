// libSceSysmodule: hand-written functions. Generated stubs live in libSceSysmodule_stubs.gen.cpp.

#include "ps4/libSceSysmodule.h"

#include <cstdio>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>

namespace {

struct Loaded {
    std::mutex lock;
    std::map<uint32_t, uint32_t> refs;  // module id -> references held by the title
};

Loaded& loaded() {
    static Loaded l;
    return l;
}

std::string id_text(uint32_t id) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "0x%04x", id);
    return buf;
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceSysmodule {

int32_t sceSysmoduleLoadModule(uint32_t id) {
    Loaded& l = loaded();
    const std::lock_guard<std::mutex> guard(l.lock);
    ++l.refs[id];
    return PS4_OK;
}

int32_t sceSysmoduleUnloadModule(uint32_t id) {
    Loaded& l = loaded();
    const std::lock_guard<std::mutex> guard(l.lock);
    const auto it = l.refs.find(id);
    if (it == l.refs.end() || it->second == 0) {
        throw std::runtime_error("sceSysmoduleUnloadModule: system module " + id_text(id) +
                                 " was never loaded");
    }
    if (--it->second == 0) l.refs.erase(it);
    return PS4_OK;
}

int32_t sceSysmoduleIsLoaded(uint32_t id) { return load_count(id) > 0 ? PS4_OK : kErrorUnloaded; }

uint32_t load_count(uint32_t id) {
    Loaded& l = loaded();
    const std::lock_guard<std::mutex> guard(l.lock);
    const auto it = l.refs.find(id);
    return it == l.refs.end() ? 0 : it->second;
}

}  // namespace ps4::libSceSysmodule

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceSysmoduleLoadModule(uint32_t id) {
    return ps4::guest_call<&ps4::libSceSysmodule::sceSysmoduleLoadModule>("sceSysmoduleLoadModule", id);
}
PS4_REGISTER_NID("g8cM39EUZ6o", "sceSysmoduleLoadModule", sceSysmoduleLoadModule);

PS4_API int32_t PS4_SYSV_ABI sceSysmoduleUnloadModule(uint32_t id) {
    return ps4::guest_call<&ps4::libSceSysmodule::sceSysmoduleUnloadModule>("sceSysmoduleUnloadModule", id);
}
PS4_REGISTER_NID("eR2bZFAAU0Q", "sceSysmoduleUnloadModule", sceSysmoduleUnloadModule);

PS4_API int32_t PS4_SYSV_ABI sceSysmoduleIsLoaded(uint32_t id) {
    return ps4::guest_call<&ps4::libSceSysmodule::sceSysmoduleIsLoaded>("sceSysmoduleIsLoaded", id);
}
PS4_REGISTER_NID("fMP5NHUOaMk", "sceSysmoduleIsLoaded", sceSysmoduleIsLoaded);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceSysmodule)
