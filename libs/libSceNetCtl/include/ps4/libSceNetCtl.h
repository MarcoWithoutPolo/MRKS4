#pragma once
// libSceNetCtl — clean-room native replacement for network connection control.
//
// A relinked title sees a network adapter that is not connected: it has a fixed,
// locally-administered MAC address and the standard Ethernet MTU, but no IP configuration
// (addresses "0.0.0.0", empty host name). Info IDs and the info union layout are
// SCE_NET_CTL_INFO_* facts; IDs whose values we cannot ground fail loudly.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNetCtl {

inline constexpr int32_t kInfoEtherAddr = 2;
inline constexpr int32_t kInfoMtu = 3;
inline constexpr int32_t kInfoDhcpHostname = 12;
inline constexpr int32_t kInfoIpAddress = 14;
inline constexpr int32_t kInfoNetmask = 15;
inline constexpr int32_t kInfoDefaultRoute = 16;
inline constexpr int32_t kInfoPrimaryDns = 17;
inline constexpr int32_t kInfoSecondaryDns = 18;
inline constexpr uint8_t kEtherAddr[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};  // locally administered
inline constexpr uint32_t kMtu = 1500;

/// SceNetCtlInfo: a union whose largest member is 256 bytes.
union NetCtlInfo {
    uint32_t mtu;
    uint8_t ether_addr[6];
    char text[256];  // host name, dotted addresses
};
static_assert(sizeof(NetCtlInfo) == 256);

/// Fills `info` for `code` (the union is zeroed first). Throws for IDs not modelled.
PS4_API int32_t sceNetCtlGetInfo(int32_t code, NetCtlInfo* info);

}  // namespace ps4::libSceNetCtl

PS4_DECLARE_NID_TABLE(libSceNetCtl);
