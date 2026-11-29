// libSceNpCommerce: hand-written functions. Generated stubs live in libSceNpCommerce_stubs.gen.cpp.

#include "ps4/libSceNpCommerce.h"

#include <mutex>
#include <stdexcept>

namespace {

struct State {
    std::mutex lock;
    bool initialized = false;
    ps4::libSceNpCommerce::StoreIcon icon{false, 0};
};

State& state() {
    static State s;
    return s;
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceNpCommerce {

int32_t sceNpCommerceDialogInitialize() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    if (s.initialized) throw std::runtime_error("sceNpCommerceDialogInitialize called twice (error code not modelled)");
    s.initialized = true;
    return PS4_OK;
}

int32_t sceNpCommerceDialogTerminate() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    if (!s.initialized) throw std::runtime_error("sceNpCommerceDialogTerminate without Initialize (error code not modelled)");
    s.initialized = false;
    return PS4_OK;
}

bool dialog_initialized() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.initialized;
}

int32_t sceNpCommerceShowPsStoreIcon(int32_t position) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    s.icon = {true, position};
    return PS4_OK;
}

int32_t sceNpCommerceHidePsStoreIcon() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    s.icon.shown = false;
    return PS4_OK;
}

StoreIcon store_icon() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.icon;
}

}  // namespace ps4::libSceNpCommerce

// ---- Guest entry points -------------------------------------------------------
namespace commerce = ps4::libSceNpCommerce;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceNpCommerceDialogInitialize() {
    return ps4::guest_call<&commerce::sceNpCommerceDialogInitialize>("sceNpCommerceDialogInitialize");
}
PS4_REGISTER_NID("0aR2aWmQal4", "sceNpCommerceDialogInitialize", sceNpCommerceDialogInitialize);

PS4_API int32_t PS4_SYSV_ABI sceNpCommerceDialogTerminate() {
    return ps4::guest_call<&commerce::sceNpCommerceDialogTerminate>("sceNpCommerceDialogTerminate");
}
PS4_REGISTER_NID("m-I92Ab50W8", "sceNpCommerceDialogTerminate", sceNpCommerceDialogTerminate);

PS4_API int32_t PS4_SYSV_ABI sceNpCommerceShowPsStoreIcon(int32_t position) {
    return ps4::guest_call<&commerce::sceNpCommerceShowPsStoreIcon>("sceNpCommerceShowPsStoreIcon", position);
}
PS4_REGISTER_NID("DHmwsa6S8Tc", "sceNpCommerceShowPsStoreIcon", sceNpCommerceShowPsStoreIcon);

PS4_API int32_t PS4_SYSV_ABI sceNpCommerceHidePsStoreIcon() {
    return ps4::guest_call<&commerce::sceNpCommerceHidePsStoreIcon>("sceNpCommerceHidePsStoreIcon");
}
PS4_REGISTER_NID("dsqCVsNM0Zg", "sceNpCommerceHidePsStoreIcon", sceNpCommerceHidePsStoreIcon);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNpCommerce)
