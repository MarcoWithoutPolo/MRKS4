// libSceNetCtl: hand-written functions. Generated stubs live in libSceNetCtl_stubs.gen.cpp.

#include "ps4/libSceNetCtl.h"

#include <cstring>
#include <stdexcept>
#include <string>

// ---- Native implementations -------------------------------------------------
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

}  // namespace ps4::libSceNetCtl

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceNetCtlGetInfo(int32_t code, ps4::libSceNetCtl::NetCtlInfo* info) {
    return ps4::guest_call<&ps4::libSceNetCtl::sceNetCtlGetInfo>("sceNetCtlGetInfo", code, info);
}
PS4_REGISTER_NID("obuxdTiwkF8", "sceNetCtlGetInfo", sceNetCtlGetInfo);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNetCtl)
