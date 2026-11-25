// libSceVideoOut: hand-written functions. Generated stubs live in libSceVideoOut_stubs.gen.cpp.

#include "ps4/libSceVideoOut.h"

#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

#include "presenter.hpp"

namespace {

struct Port {
    bool open = false;
    std::unique_ptr<ps4::videoout::Presenter> presenter;  // null when headless
};

std::mutex g_lock;
Port g_main;

bool headless() {
    const char* v = std::getenv("PS4RL_HEADLESS");
    return v != nullptr && std::strcmp(v, "0") != 0 && *v != '\0';
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceVideoOut {

int32_t sceVideoOutOpen(int32_t user_id, int32_t bus_type, int32_t index, const void* param) {
    if (bus_type != kBusMain) {
        throw std::runtime_error("sceVideoOutOpen: bus " + std::to_string(bus_type) +
                                 " (social screen / live streaming) is not modelled yet");
    }
    if (user_id != kUserMain || index != 0 || param != nullptr) return kErrorInvalidValue;
    const std::lock_guard<std::mutex> guard(g_lock);
    if (g_main.open) return kErrorResourceBusy;
    if (!headless()) {
        g_main.presenter = videoout::Presenter::create(kWindowWidth, kWindowHeight, "ps4-relinker");
        g_main.presenter->present(nullptr, 0, 0, 0);  // the window shows black until the title flips
    }
    g_main.open = true;
    return kMainHandle;
}

int32_t sceVideoOutClose(int32_t handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainHandle || !g_main.open) return kErrorInvalidHandle;
    g_main.presenter.reset();  // closes the window
    g_main.open = false;
    return PS4_OK;
}

int32_t sceVideoOutGetDeviceCapabilityInfo_(int32_t handle, void* info, uint64_t size) {
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        if (handle != kMainHandle || !g_main.open) return kErrorInvalidHandle;
    }
    if (info == nullptr) return kErrorInvalidAddress;
    if (size < 8) return kErrorInvalidValue;
    std::memset(info, 0, static_cast<std::size_t>(size));  // no special display capabilities
    return PS4_OK;
}

uint64_t frames_presented(int32_t handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainHandle || !g_main.open || g_main.presenter == nullptr) return 0;
    return g_main.presenter->wait_idle();
}

void sceVideoOutSetBufferAttribute(BufferAttribute* attr, uint32_t pixel_format, uint32_t tiling_mode,
                                   uint32_t aspect_ratio, uint32_t width, uint32_t height, uint32_t pitch_in_pixels) {
    // The real function returns nothing, so a NULL structure has no error code to report.
    if (attr == nullptr) throw std::invalid_argument("sceVideoOutSetBufferAttribute: null attribute");
    *attr = BufferAttribute{};
    attr->pixel_format = pixel_format;
    attr->tiling_mode = tiling_mode;
    attr->aspect_ratio = aspect_ratio;
    attr->width = width;
    attr->height = height;
    attr->pitch_in_pixels = pitch_in_pixels;
}

int32_t sceVideoOutRegisterBuffers(int32_t, int32_t, void* const*, int32_t, const void*) {
    PS4_UNIMPLEMENTED("libSceVideoOut", "sceVideoOutRegisterBuffers", "w3BY+tAEiQY");
}

int32_t sceVideoOutSubmitFlip(int32_t, int32_t, uint32_t, int64_t) {
    PS4_UNIMPLEMENTED("libSceVideoOut", "sceVideoOutSubmitFlip", "U46NwOiJpys");
}

}  // namespace ps4::libSceVideoOut

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceVideoOutOpen(int32_t user_id, int32_t bus_type, int32_t index,
                                             const void* param) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutOpen>("sceVideoOutOpen", user_id, bus_type,
                                                                  index, param);
}
PS4_REGISTER_NID("Up36PTk687E", "sceVideoOutOpen", sceVideoOutOpen);

PS4_API int32_t PS4_SYSV_ABI sceVideoOutClose(int32_t handle) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutClose>("sceVideoOutClose", handle);
}
PS4_REGISTER_NID("uquVH4-Du78", "sceVideoOutClose", sceVideoOutClose);

PS4_API int32_t PS4_SYSV_ABI sceVideoOutRegisterBuffers(int32_t handle, int32_t start_index,
                                                        void* const* addresses, int32_t buffer_count,
                                                        const void* attribute) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutRegisterBuffers>(
        "sceVideoOutRegisterBuffers", handle, start_index, addresses, buffer_count, attribute);
}
PS4_REGISTER_STUB("w3BY+tAEiQY", "sceVideoOutRegisterBuffers", sceVideoOutRegisterBuffers);

PS4_API int32_t PS4_SYSV_ABI sceVideoOutSubmitFlip(int32_t handle, int32_t buffer_index,
                                                   uint32_t flip_mode, int64_t flip_arg) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutSubmitFlip>(
        "sceVideoOutSubmitFlip", handle, buffer_index, flip_mode, flip_arg);
}
PS4_REGISTER_STUB("U46NwOiJpys", "sceVideoOutSubmitFlip", sceVideoOutSubmitFlip);

}  // extern "C"

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceVideoOutGetDeviceCapabilityInfo_(int32_t handle, void* info, uint64_t size) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutGetDeviceCapabilityInfo_>(
        "sceVideoOutGetDeviceCapabilityInfo_", handle, info, size);
}
PS4_REGISTER_NID("kGVLc3htQE8", "sceVideoOutGetDeviceCapabilityInfo_", sceVideoOutGetDeviceCapabilityInfo_);

PS4_API void PS4_SYSV_ABI sceVideoOutSetBufferAttribute(ps4::libSceVideoOut::BufferAttribute* attr,
                                                        uint32_t pixel_format, uint32_t tiling_mode,
                                                        uint32_t aspect_ratio, uint32_t width, uint32_t height,
                                                        uint32_t pitch_in_pixels) {
    ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutSetBufferAttribute>(
        "sceVideoOutSetBufferAttribute", attr, pixel_format, tiling_mode, aspect_ratio, width, height,
        pitch_in_pixels);
}
PS4_REGISTER_NID("i6-sR91Wt-4", "sceVideoOutSetBufferAttribute", sceVideoOutSetBufferAttribute);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceVideoOut)
