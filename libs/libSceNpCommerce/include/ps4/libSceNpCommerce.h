#pragma once
// libSceNpCommerce — clean-room native replacement for NP commerce (the PlayStation Store dialog
// and store icon).
//
// The dialog library starts and stops, and the store icon's visibility and position are
// recorded (nothing is drawn: there is no system overlay). Opening the store needs a PSN account,
// which the local user does not have (docs/np_offline.md), but how the dialog then ends (its
// status and result values) is not in our references, so Open / UpdateStatus / GetResult stay
// loud stubs.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpCommerce {

/// Starts the commerce dialog library. A second call fails loudly (its common-dialog error
/// code is not in the NP table we use).
PS4_API int32_t sceNpCommerceDialogInitialize();
/// Stops it; fails loudly if it was not started.
PS4_API int32_t sceNpCommerceDialogTerminate();
PS4_API bool dialog_initialized();

/// Shows the PlayStation Store icon at a position (SceNpCommercePsStoreIconPos, recorded as
/// given) / hides it.
PS4_API int32_t sceNpCommerceShowPsStoreIcon(int32_t position);
PS4_API int32_t sceNpCommerceHidePsStoreIcon();
struct StoreIcon {
    bool shown;
    int32_t position;
};
PS4_API StoreIcon store_icon();

}  // namespace ps4::libSceNpCommerce

PS4_DECLARE_NID_TABLE(libSceNpCommerce);
