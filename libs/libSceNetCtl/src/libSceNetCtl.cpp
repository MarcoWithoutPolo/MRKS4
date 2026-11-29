// libSceNetCtl: hand-written functions. Generated stubs live in libSceNetCtl_stubs.gen.cpp.

#include "ps4/libSceNetCtl.h"

#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>

// ---- Native implementations -------------------------------------------------
namespace {
std::atomic<bool> g_running{false};

struct Callback {
    ps4::libSceNetCtl::NetCtlCallback func;
    void* arg;
};
std::mutex g_callbacks_lock;
std::map<int32_t, Callback> g_callbacks;
int32_t g_next_cid = 1;
}  // namespace

namespace ps4::libSceNetCtl {

int32_t sceNetCtlGetInfo(int32_t code, NetCtlInfo* info) {
    if (info == nullptr) throw std::invalid_argument("sceNetCtlGetInfo: null info");
    std::memset(info, 0, sizeof *info);
    switch (code) {
        case kInfoEtherAddr: std::memcpy(info->ether_addr, kEtherAddr, sizeof kEtherAddr); return PS4_OK;
        case kInfoMtu: info->mtu = kMtu; return PS4_OK;
        case kInfoDhcpHostname: return PS4_OK;  // not connected: no host name
        case kInfoIpAddress:
        case kInfoNetmask:
        case kInfoDefaultRoute:
        case kInfoPrimaryDns:
        case kInfoSecondaryDns:
            std::strcpy(info->text, "0.0.0.0");  // not connected: no address
            return PS4_OK;
        default:
            throw std::runtime_error("sceNetCtlGetInfo: info " + std::to_string(code) + " is not modelled yet");
    }
}

int32_t sceNetCtlGetState(int32_t* state) {
    if (state == nullptr) throw std::invalid_argument("sceNetCtlGetState: null state");
    *state = kStateDisconnected;
    return PS4_OK;
}

int32_t sceNetCtlGetNatInfo(void* nat_info) {
    if (nat_info == nullptr) return kErrorInvalidAddr;
    return kErrorNotConnected;  // the adapter a title sees is not connected
}

int32_t sceNetCtlRegisterCallback(NetCtlCallback func, void* arg, int32_t* cid) {
    if (func == nullptr || cid == nullptr) throw std::invalid_argument("sceNetCtlRegisterCallback: null argument");
    const std::lock_guard<std::mutex> guard(g_callbacks_lock);
    *cid = g_next_cid++;
    g_callbacks.emplace(*cid, Callback{func, arg});
    return PS4_OK;
}

int32_t sceNetCtlUnregisterCallback(int32_t cid) {
    const std::lock_guard<std::mutex> guard(g_callbacks_lock);
    if (g_callbacks.erase(cid) == 0) {
        throw std::invalid_argument("sceNetCtlUnregisterCallback: callback " + std::to_string(cid) +
                                    " is not registered");
    }
    return PS4_OK;
}

int32_t sceNetCtlCheckCallback() { return PS4_OK; }  // the state never changes: no events

std::size_t callback_count() {
    const std::lock_guard<std::mutex> guard(g_callbacks_lock);
    return g_callbacks.size();
}

int32_t sceNetCtlInit() {
    if (g_running.exchange(true)) throw std::runtime_error("sceNetCtlInit: the library is already running");
    return PS4_OK;
}

int32_t sceNetCtlTerm() {
    if (!g_running.exchange(false)) throw std::runtime_error("sceNetCtlTerm: the library is not running");
    return PS4_OK;
}

}  // namespace ps4::libSceNetCtl

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceNetCtlGetInfo(int32_t code, ps4::libSceNetCtl::NetCtlInfo* info) {
    return ps4::guest_call<&ps4::libSceNetCtl::sceNetCtlGetInfo>("sceNetCtlGetInfo", code, info);
}
PS4_REGISTER_NID("obuxdTiwkF8", "sceNetCtlGetInfo", sceNetCtlGetInfo);

PS4_API int32_t PS4_SYSV_ABI sceNetCtlGetNatInfo(void* nat_info) {
    return ps4::guest_call<&ps4::libSceNetCtl::sceNetCtlGetNatInfo>("sceNetCtlGetNatInfo", nat_info);
}
PS4_REGISTER_NID("JO4yuTuMoKI", "sceNetCtlGetNatInfo", sceNetCtlGetNatInfo);

PS4_API int32_t PS4_SYSV_ABI sceNetCtlInit(void) {
    return ps4::guest_call<&ps4::libSceNetCtl::sceNetCtlInit>("sceNetCtlInit");
}
PS4_REGISTER_NID("gky0+oaNM4k", "sceNetCtlInit", sceNetCtlInit);

PS4_API int32_t PS4_SYSV_ABI sceNetCtlTerm(void) {
    return ps4::guest_call<&ps4::libSceNetCtl::sceNetCtlTerm>("sceNetCtlTerm");
}
PS4_REGISTER_NID("Z4wwCFiBELQ", "sceNetCtlTerm", sceNetCtlTerm);

PS4_API int32_t PS4_SYSV_ABI sceNetCtlGetState(int32_t* state) {
    return ps4::guest_call<&ps4::libSceNetCtl::sceNetCtlGetState>("sceNetCtlGetState", state);
}
PS4_REGISTER_NID("uBPlr0lbuiI", "sceNetCtlGetState", sceNetCtlGetState);

PS4_API int32_t PS4_SYSV_ABI sceNetCtlRegisterCallback(ps4::libSceNetCtl::NetCtlCallback func, void* arg,
                                                       int32_t* cid) {
    return ps4::guest_call<&ps4::libSceNetCtl::sceNetCtlRegisterCallback>("sceNetCtlRegisterCallback", func, arg, cid);
}
PS4_REGISTER_NID("UJ+Z7Q+4ck0", "sceNetCtlRegisterCallback", sceNetCtlRegisterCallback);

PS4_API int32_t PS4_SYSV_ABI sceNetCtlUnregisterCallback(int32_t cid) {
    return ps4::guest_call<&ps4::libSceNetCtl::sceNetCtlUnregisterCallback>("sceNetCtlUnregisterCallback", cid);
}
PS4_REGISTER_NID("Rqm2OnZMCz0", "sceNetCtlUnregisterCallback", sceNetCtlUnregisterCallback);

PS4_API int32_t PS4_SYSV_ABI sceNetCtlCheckCallback(void) {
    return ps4::guest_call<&ps4::libSceNetCtl::sceNetCtlCheckCallback>("sceNetCtlCheckCallback");
}
PS4_REGISTER_NID("iQw3iQPhvUQ", "sceNetCtlCheckCallback", sceNetCtlCheckCallback);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNetCtl)
