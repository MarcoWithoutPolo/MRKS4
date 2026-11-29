#pragma once
// libSceNetCtl — clean-room native replacement for network connection control.
//
// A relinked title sees a network adapter that is not connected: it has a fixed,
// locally-administered MAC address and the standard Ethernet MTU, but no IP configuration
// (addresses "0.0.0.0", empty host name). Info IDs and the info union layout are
// SCE_NET_CTL_INFO_* facts; IDs whose values we cannot ground fail loudly.

#include <cstddef>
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
/// Starts / stops the network-control library. Init while running and Term while stopped
/// throw (their error codes are not in our references). GetInfo does not depend on it: titles
/// query it before Init during start-up.
PS4_API int32_t sceNetCtlInit();
/// SCE_NET_CTL_STATE_*: titles test for kStateIpObtained (3) to decide they are online.
inline constexpr int32_t kStateDisconnected = 0;
inline constexpr int32_t kStateIpObtained = 3;
/// Connection state: always kStateDisconnected (the adapter a title sees is not connected).
/// Throws for a NULL output.
PS4_API int32_t sceNetCtlGetState(int32_t* state);

/// SCE_NET_CTL_ERROR_* (psdevwiki's error-code table, docs/np_offline.md names it).
inline constexpr int32_t kErrorInvalidAddr = static_cast<int32_t>(0x80412107u);
inline constexpr int32_t kErrorNotConnected = static_cast<int32_t>(0x80412108u);
/// NAT information (STUN status, NAT type, mapped address) of the connection: there is none,
/// so kErrorNotConnected ("Network not connected"); kErrorInvalidAddr for a NULL record. The
/// record is not touched, so its layout does not matter here.
PS4_API int32_t sceNetCtlGetNatInfo(void* nat_info);

/// State-change callback: (event, arg), called from sceNetCtlCheckCallback. Guest code: System V.
using NetCtlCallback = void(PS4_SYSV_ABI*)(int32_t event, void* arg);
/// Registers a callback and writes its id (1, 2, ...). Throws for NULL arguments.
PS4_API int32_t sceNetCtlRegisterCallback(NetCtlCallback func, void* arg, int32_t* cid);
/// Removes a callback. Throws for an id that is not registered.
PS4_API int32_t sceNetCtlUnregisterCallback(int32_t cid);
/// Delivers pending state-change events to the callbacks. The connection state never changes
/// (always disconnected), so there is never an event to deliver.
PS4_API int32_t sceNetCtlCheckCallback();
/// Registered callbacks (for tests).
PS4_API std::size_t callback_count();
PS4_API int32_t sceNetCtlTerm();

}  // namespace ps4::libSceNetCtl

PS4_DECLARE_NID_TABLE(libSceNetCtl);
