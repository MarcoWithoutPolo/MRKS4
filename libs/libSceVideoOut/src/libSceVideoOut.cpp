// libSceVideoOut: hand-written functions. Generated stubs live in libSceVideoOut_stubs.gen.cpp.

#include "ps4/libSceVideoOut.h"

#include <cstdlib>
#include <algorithm>
#include <array>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "presenter.hpp"
#include "ps4/libkernel.h"

namespace {

struct Slot {
    void* address = nullptr;  // null: free
    int32_t set = -1;
};

struct Port {
    bool open = false;
    std::unique_ptr<ps4::videoout::Presenter> presenter;  // null when headless
    std::array<Slot, ps4::libSceVideoOut::kBufferSlots> slots{};
    std::vector<ps4::libSceVideoOut::BufferAttribute> sets;  // indexed by buffer set
    float gamma = 1.0f;
    uint64_t flips = 0;
    int64_t last_flip_arg = 0;
    int32_t on_screen = -1;  // the display buffer shown now
    int32_t pending = 0;     // flips submitted and not shown yet
    int32_t flip_rate = 0;   // kFlipRate*: flip at most every flip_rate + 1 vertical blanks
    int64_t last_vblank = -1;  // vertical blank of the last flip
    uint64_t last_flip_time = 0;  // sceKernelGetProcessTime when the last flip was shown
    uint64_t last_flip_tsc = 0;   // ... and sceKernelGetProcessTimeCounter
    std::vector<KernelEqueue*> flip_event_queues;  // sceVideoOutAddFlipEvent
};

// The key the flip event is posted under in a queue. Never shown to a title (see
// sceVideoOutAddFlipEvent): the console's flip event id is not documented in our references.
constexpr uint64_t kFlipEventKey = 0;
constexpr const char* kFlipEventUnreportable =
    "a libSceVideoOut flip event fired; its event id and data layout are not documented in our "
    "references, so waiting for it is not modelled yet";

using VblankClock = std::chrono::steady_clock;
const VblankClock::time_point g_vblank_epoch = VblankClock::now();

/// Sleeps until the next vertical blank of a 60 Hz display that is at least `interval` blanks
/// after `last` (-1: none yet) and returns its number.
int64_t wait_for_vblank(int64_t last, int64_t interval) {
    const auto period = std::chrono::nanoseconds(1000000000 / ps4::libSceVideoOut::kRefreshRate);
    const int64_t now = (VblankClock::now() - g_vblank_epoch) / period;
    const int64_t target = std::max(now + 1, last < 0 ? 0 : last + interval);
    std::this_thread::sleep_until(g_vblank_epoch + target * period);
    return target;
}

// Flip-pending labels live outside Port so their addresses stay fixed for GPU waits.
volatile uint32_t g_flip_pending[ps4::libSceVideoOut::kBufferSlots] = {};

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
    const bool main_user = user_id == kUserMain || user_id == kUserMainAlternate;
    if (!main_user || index != 0 || param != nullptr) return kErrorInvalidValue;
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
    g_main = Port{};
    for (auto& label : g_flip_pending) label = 0;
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

int32_t sceVideoOutModeSetAny_(void* mode, uint64_t size) {
    if (mode == nullptr) return kErrorInvalidAddress;
    if (size != kModeSize) {
        throw std::runtime_error("sceVideoOutModeSetAny_: mode structure of " + std::to_string(size) +
                                 " bytes is not modelled yet");
    }
    std::memset(mode, kModeAny, kModeSize);
    return PS4_OK;
}

int32_t sceVideoOutConfigureOutputMode_(int32_t handle, uint32_t reserved, const void* mode, const void* options,
                                        uint64_t mode_size, uint64_t options_size) {
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        if (handle != kMainHandle || !g_main.open) return kErrorInvalidHandle;
    }
    if (reserved != 0) return kErrorInvalidValue;
    if (mode == nullptr) return kErrorInvalidAddress;
    if (mode_size != kModeSize) {
        throw std::runtime_error("sceVideoOutConfigureOutputMode_: mode structure of " + std::to_string(mode_size) +
                                 " bytes is not modelled yet");
    }
    if (options != nullptr) {
        throw std::runtime_error("sceVideoOutConfigureOutputMode_: an options structure (" +
                                 std::to_string(options_size) + " bytes) is not modelled yet");
    }
    const auto* bytes = static_cast<const uint8_t*>(mode);
    for (std::size_t i = 0; i < kModeSize; ++i) {
        if (bytes[i] != kModeAny) {
            throw std::runtime_error("sceVideoOutConfigureOutputMode_: a specific mode (byte " + std::to_string(i) +
                                     " = " + std::to_string(bytes[i]) + ") is not modelled yet");
        }
    }
    return PS4_OK;  // "any" mode: the window keeps its format
}

int32_t sceVideoOutColorSettingsSetGamma_(ColorSettings* settings, float gamma, uint64_t size) {
    if (settings == nullptr) throw std::invalid_argument("sceVideoOutColorSettingsSetGamma_: null settings");
    if (size != sizeof(ColorSettings)) {
        throw std::invalid_argument("sceVideoOutColorSettingsSetGamma_: settings size " + std::to_string(size));
    }
    if (!(gamma > 0.0f) || !std::isfinite(gamma)) {
        throw std::invalid_argument("sceVideoOutColorSettingsSetGamma_: gamma " + std::to_string(gamma));
    }
    *settings = ColorSettings{{gamma, gamma, gamma}, 0};
    return PS4_OK;
}

int32_t sceVideoOutAdjustColor_(int32_t handle, const ColorSettings* settings, uint64_t size) {
    if (settings == nullptr) throw std::invalid_argument("sceVideoOutAdjustColor_: null settings");
    if (size != sizeof(ColorSettings)) {
        throw std::invalid_argument("sceVideoOutAdjustColor_: settings size " + std::to_string(size));
    }
    if (settings->gamma[0] != settings->gamma[1] || settings->gamma[0] != settings->gamma[2]) {
        throw std::runtime_error("sceVideoOutAdjustColor_: per-channel gamma is not modelled yet");
    }
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainHandle || !g_main.open) return kErrorInvalidHandle;
    g_main.gamma = settings->gamma[0];
    return PS4_OK;
}

int32_t queue_flip(int32_t handle, int32_t slot, uint32_t flip_mode, int64_t /*flip_arg*/) {
    if (flip_mode != kFlipModeVsync) {
        throw std::runtime_error("flip mode " + std::to_string(flip_mode) + " is not modelled yet");
    }
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainHandle || !g_main.open) return kErrorInvalidHandle;
    if (slot < 0 || slot >= kBufferSlots || g_main.slots[static_cast<std::size_t>(slot)].address == nullptr) {
        return kErrorInvalidIndex;
    }
    ++g_main.pending;
    return PS4_OK;
}

int32_t sceVideoOutSetFlipRate(int32_t handle, int32_t rate) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainHandle || !g_main.open) return kErrorInvalidHandle;
    if (rate < kFlipRate60Hz || rate > kFlipRate20Hz) return kErrorInvalidValue;
    g_main.flip_rate = rate;
    return PS4_OK;
}

int32_t sceVideoOutAddFlipEvent(void* equeue, int32_t handle, void* udata) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainHandle || !g_main.open) return kErrorInvalidHandle;
    auto* eq = static_cast<KernelEqueue*>(equeue);
    if (libkernel::equeue_add_event(eq, libkernel::kEvfiltDisplay, kFlipEventKey, udata, kFlipEventUnreportable) !=
        PS4_OK) {
        return kErrorInvalidEventQueue;
    }
    auto& queues = g_main.flip_event_queues;
    if (std::find(queues.begin(), queues.end(), eq) == queues.end()) queues.push_back(eq);
    return PS4_OK;
}

int32_t sceVideoOutDeleteFlipEvent(void* equeue, int32_t handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainHandle || !g_main.open) return kErrorInvalidHandle;
    auto* eq = static_cast<KernelEqueue*>(equeue);
    auto& queues = g_main.flip_event_queues;
    const auto it = std::find(queues.begin(), queues.end(), eq);
    const int32_t rc = libkernel::equeue_delete_event(eq, libkernel::kEvfiltDisplay, kFlipEventKey);
    if (it != queues.end()) queues.erase(it);
    if (rc == PS4_OK) return PS4_OK;
    const int32_t enoent = static_cast<int32_t>(libkernel::kSceKernelErrorBase | libkernel::kENOENT);
    return rc == enoent ? kErrorInvalidEvent : kErrorInvalidEventQueue;
}

int32_t sceVideoOutIsFlipPending(int32_t handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainHandle || !g_main.open) return kErrorInvalidHandle;
    return g_main.pending;
}

void complete_flip(int32_t handle, int32_t slot, int64_t flip_arg, const uint32_t* rgba, uint32_t width, uint32_t height) {
    if (slot < 0 || slot >= kBufferSlots) return;
    g_flip_pending[slot] = 1;  // about to be on screen
    int64_t last = -1, interval = 1;
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        last = g_main.last_vblank;
        interval = g_main.flip_rate + 1;
    }
    const int64_t shown_at = wait_for_vblank(last, interval);
    videoout::Presenter* presenter = nullptr;
    int32_t replaced = -1;
    std::vector<KernelEqueue*> flip_event_queues;
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        if (handle != kMainHandle || !g_main.open) return;  // closed meanwhile: nothing to show
        presenter = g_main.presenter.get();
        ++g_main.flips;
        if (g_main.pending > 0) --g_main.pending;
        g_main.last_flip_arg = flip_arg;
        replaced = g_main.on_screen;
        g_main.on_screen = slot;
        g_main.last_vblank = shown_at;
        g_main.last_flip_time = libkernel::sceKernelGetProcessTime();
        g_main.last_flip_tsc = libkernel::sceKernelGetProcessTimeCounter();
        flip_event_queues = g_main.flip_event_queues;
    }
    for (KernelEqueue* eq : flip_event_queues) {  // a queue deleted meanwhile is skipped (EBADF)
        libkernel::equeue_trigger_event(eq, libkernel::kEvfiltDisplay, kFlipEventKey, flip_arg);
    }
    // The rendered frame (stage G3), or black when nothing was drawn into the display buffer.
    if (presenter != nullptr) presenter->present(rgba, rgba != nullptr ? width : 0, rgba != nullptr ? height : 0, width);
    if (replaced >= 0 && replaced != slot) g_flip_pending[replaced] = 0;  // no longer shown: free
}

int32_t sceVideoOutGetFlipStatus(int32_t handle, FlipStatus* status) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainHandle || !g_main.open) return kErrorInvalidHandle;
    if (status == nullptr) return kErrorInvalidAddress;
    FlipStatus s{};
    s.count = g_main.flips;
    s.process_time = g_main.last_flip_time;
    s.tsc = g_main.last_flip_tsc;
    s.flip_arg = g_main.last_flip_arg;
    s.gpu_flip_pending = g_main.pending;
    s.flip_pending = g_main.pending;
    s.current_buffer = g_main.on_screen;
    *status = s;
    return PS4_OK;
}

uint64_t flip_count(int32_t handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    return handle == kMainHandle && g_main.open ? g_main.flips : 0;
}

int64_t last_flip_arg(int32_t handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    return handle == kMainHandle && g_main.open ? g_main.last_flip_arg : 0;
}

volatile uint32_t* flip_pending_label(int32_t handle, int32_t slot) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainHandle || !g_main.open || slot < 0 || slot >= kBufferSlots) return nullptr;
    return &g_flip_pending[slot];
}

float port_gamma(int32_t handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    return handle == kMainHandle && g_main.open ? g_main.gamma : 1.0f;
}

int32_t sceVideoOutRegisterBuffers(int32_t handle, int32_t start_index, void* const* addresses,
                                   int32_t buffer_count, const BufferAttribute* attribute) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainHandle || !g_main.open) return kErrorInvalidHandle;
    if (addresses == nullptr || attribute == nullptr) return kErrorInvalidAddress;
    if (start_index < 0 || buffer_count < 1 || start_index > kBufferSlots - buffer_count) return kErrorInvalidIndex;
    const BufferAttribute& a = *attribute;
    switch (a.pixel_format) {
        case kPixelFormatA8R8G8B8Srgb:
        case kPixelFormatA8B8G8R8Srgb:
        case kPixelFormatA2R10G10B10: break;
        case kPixelFormatA2R10G10B10Bt2020Pq:
            throw std::runtime_error("sceVideoOutRegisterBuffers: HDR (BT.2020 PQ) display buffers are not modelled: "
                                     "the window is an SDR display");
        default:
            throw std::runtime_error("sceVideoOutRegisterBuffers: pixel format " + std::to_string(a.pixel_format) +
                                     " is not modelled yet");
    }
    if (a.tiling_mode != kTilingModeTile && a.tiling_mode != kTilingModeLinear) return kErrorInvalidTilingMode;
    if (a.aspect_ratio != kAspectRatio16x9) return kErrorInvalidAspectRatio;
    if (a.width == 0 || a.height == 0) return kErrorInvalidResolution;
    if (a.pitch_in_pixels < a.width) return kErrorInvalidPitch;
    if (a.option != 0 && a.option != kOptionStrictColorimetry) {
        throw std::runtime_error("sceVideoOutRegisterBuffers: attribute option " + std::to_string(a.option) +
                                 " is not modelled yet");
    }
    for (int32_t i = 0; i < buffer_count; ++i) {
        if (addresses[i] == nullptr) return kErrorInvalidAddress;
        if (g_main.slots[static_cast<std::size_t>(start_index + i)].address != nullptr) return kErrorSlotOccupied;
    }
    const auto set = static_cast<int32_t>(g_main.sets.size());
    g_main.sets.push_back(a);
    for (int32_t i = 0; i < buffer_count; ++i) {
        g_main.slots[static_cast<std::size_t>(start_index + i)] = Slot{addresses[i], set};
    }
    return set;
}

bool registered_buffer(int32_t handle, int32_t slot, void** address, BufferAttribute* attribute) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainHandle || !g_main.open || slot < 0 || slot >= kBufferSlots) return false;
    const Slot& s = g_main.slots[static_cast<std::size_t>(slot)];
    if (s.address == nullptr) return false;
    if (address != nullptr) *address = s.address;
    if (attribute != nullptr) *attribute = g_main.sets[static_cast<std::size_t>(s.set)];
    return true;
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
                                                        const ps4::libSceVideoOut::BufferAttribute* attribute) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutRegisterBuffers>(
        "sceVideoOutRegisterBuffers", handle, start_index, addresses, buffer_count, attribute);
}
PS4_REGISTER_NID("w3BY+tAEiQY", "sceVideoOutRegisterBuffers", sceVideoOutRegisterBuffers);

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

PS4_API int32_t PS4_SYSV_ABI sceVideoOutModeSetAny_(void* mode, uint64_t size) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutModeSetAny_>("sceVideoOutModeSetAny_", mode, size);
}
PS4_REGISTER_NID("pjkDsgxli6c", "sceVideoOutModeSetAny_", sceVideoOutModeSetAny_);

PS4_API int32_t PS4_SYSV_ABI sceVideoOutConfigureOutputMode_(int32_t handle, uint32_t reserved, const void* mode,
                                                             const void* options, uint64_t mode_size,
                                                             uint64_t options_size) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutConfigureOutputMode_>(
        "sceVideoOutConfigureOutputMode_", handle, reserved, mode, options, mode_size, options_size);
}
PS4_REGISTER_NID("N1bEoJ4SRw4", "sceVideoOutConfigureOutputMode_", sceVideoOutConfigureOutputMode_);

PS4_API int32_t PS4_SYSV_ABI sceVideoOutColorSettingsSetGamma_(ps4::libSceVideoOut::ColorSettings* settings,
                                                               float gamma, uint64_t size) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutColorSettingsSetGamma_>(
        "sceVideoOutColorSettingsSetGamma_", settings, gamma, size);
}
PS4_REGISTER_NID("DYhhWbJSeRg", "sceVideoOutColorSettingsSetGamma_", sceVideoOutColorSettingsSetGamma_);

PS4_API int32_t PS4_SYSV_ABI sceVideoOutAdjustColor_(int32_t handle, const ps4::libSceVideoOut::ColorSettings* settings,
                                                     uint64_t size) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutAdjustColor_>("sceVideoOutAdjustColor_", handle,
                                                                          settings, size);
}
PS4_REGISTER_NID("pv9CI5VC+R0", "sceVideoOutAdjustColor_", sceVideoOutAdjustColor_);

PS4_API int32_t PS4_SYSV_ABI sceVideoOutAddFlipEvent(void* equeue, int32_t handle, void* udata) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutAddFlipEvent>("sceVideoOutAddFlipEvent", equeue, handle,
                                                                          udata);
}
PS4_REGISTER_NID("HXzjK9yI30k", "sceVideoOutAddFlipEvent", sceVideoOutAddFlipEvent);

PS4_API int32_t PS4_SYSV_ABI sceVideoOutDeleteFlipEvent(void* equeue, int32_t handle) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutDeleteFlipEvent>("sceVideoOutDeleteFlipEvent", equeue,
                                                                             handle);
}
PS4_REGISTER_NID("-Ozn0F1AFRg", "sceVideoOutDeleteFlipEvent", sceVideoOutDeleteFlipEvent);

PS4_API int32_t PS4_SYSV_ABI sceVideoOutIsFlipPending(int32_t handle) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutIsFlipPending>("sceVideoOutIsFlipPending", handle);
}
PS4_REGISTER_NID("zgXifHT9ErY", "sceVideoOutIsFlipPending", sceVideoOutIsFlipPending);

PS4_API int32_t PS4_SYSV_ABI sceVideoOutGetFlipStatus(int32_t handle, ps4::libSceVideoOut::FlipStatus* status) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutGetFlipStatus>("sceVideoOutGetFlipStatus", handle, status);
}
PS4_REGISTER_NID("SbU3dwp80lQ", "sceVideoOutGetFlipStatus", sceVideoOutGetFlipStatus);

PS4_API int32_t PS4_SYSV_ABI sceVideoOutSetFlipRate(int32_t handle, int32_t rate) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutSetFlipRate>("sceVideoOutSetFlipRate", handle, rate);
}
PS4_REGISTER_NID("CBiu4mCE1DA", "sceVideoOutSetFlipRate", sceVideoOutSetFlipRate);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceVideoOut)
