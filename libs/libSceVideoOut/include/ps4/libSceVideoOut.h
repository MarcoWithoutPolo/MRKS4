#pragma once
// libSceVideoOut — clean-room native replacement (display output, flips, vblank).
//
// The title's main video output is a host window drawn with Vulkan (src/presenter.cpp): the
// Vulkan driver is loaded at run time. PS4RL_FULLSCREEN=1 starts the window full screen (without
// a frame, over its monitor; the picture is scaled to it) and F11 switches. With
// PS4RL_HEADLESS=1 in the environment no window is
// created (tests, machines without a GPU); the API still behaves the same.
// Constants, structures and error codes are SCE_VIDEO_OUT_* facts.

#include <cstddef>
#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceVideoOut {

inline constexpr int32_t kUserMain = 0xFF;  // SCE_VIDEO_OUT_USER_MAIN (the system user)
/// User id 0, which Bloodborne passes for the main output and whose failure it does not check:
/// so the main output accepts it too (derived from the title's call, not from a reference).
inline constexpr int32_t kUserMainAlternate = 0;
inline constexpr int32_t kBusMain = 0;      // SCE_VIDEO_OUT_BUS_TYPE_MAIN
inline constexpr int32_t kErrorInvalidValue = static_cast<int32_t>(0x80290001u);
inline constexpr int32_t kErrorInvalidAddress = static_cast<int32_t>(0x80290002u);
inline constexpr int32_t kErrorInvalidPixelFormat = static_cast<int32_t>(0x80290003u);
inline constexpr int32_t kErrorInvalidPitch = static_cast<int32_t>(0x80290004u);
inline constexpr int32_t kErrorInvalidResolution = static_cast<int32_t>(0x80290005u);
inline constexpr int32_t kErrorInvalidTilingMode = static_cast<int32_t>(0x80290007u);
inline constexpr int32_t kErrorInvalidAspectRatio = static_cast<int32_t>(0x80290008u);
inline constexpr int32_t kErrorResourceBusy = static_cast<int32_t>(0x80290009u);
inline constexpr int32_t kErrorInvalidIndex = static_cast<int32_t>(0x8029000Au);
inline constexpr int32_t kErrorSlotOccupied = static_cast<int32_t>(0x80290010u);
inline constexpr int32_t kErrorInvalidHandle = static_cast<int32_t>(0x8029000Bu);
inline constexpr int32_t kErrorInvalidEventQueue = static_cast<int32_t>(0x8029000Cu);
inline constexpr int32_t kErrorInvalidEvent = static_cast<int32_t>(0x8029000Du);
inline constexpr int32_t kMainHandle = 1;  // the one port a title can open
inline constexpr uint32_t kWindowWidth = 1280, kWindowHeight = 720;

/// PS4RL_MONITOR=<n>: the window opens on the n-th monitor (1 is the primary one, 2 and up the
/// others in the system's order; a number there is no monitor for is ignored) and does not take
/// the keyboard from the window in use - for test runs beside other work. There it is placed
/// as window_place says: in the middle of the monitor's work area [left, right) x [top, bottom),
/// made smaller in the same shape where its outer size would not fit.
struct WindowPlace {
    int32_t x = 0, y = 0, width = 0, height = 0;
};
inline constexpr WindowPlace window_place(int32_t left, int32_t top, int32_t right, int32_t bottom, int32_t width, int32_t height) {
    const int64_t room_w = right - left, room_h = bottom - top;
    if (room_w <= 0 || room_h <= 0 || width <= 0 || height <= 0) return {left, top, width, height};
    int64_t w = width, h = height;
    if (w > room_w) {
        h = h * room_w / w;
        w = room_w;
    }
    if (h > room_h) {
        w = w * room_h / h;
        h = room_h;
    }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    return {static_cast<int32_t>(left + (room_w - w) / 2), static_cast<int32_t>(top + (room_h - h) / 2), static_cast<int32_t>(w),
            static_cast<int32_t>(h)};
}

/// Opens the main output (user kUserMain or kUserMainAlternate, bus kBusMain, index 0, NULL
/// param): returns the
/// port handle, or kErrorResourceBusy if it is open, kErrorInvalidValue for other users /
/// indexes / params. Other buses (social / live streaming) throw: not modelled. Opens the
/// window and shows a black frame (unless headless).
PS4_API int32_t sceVideoOutOpen(int32_t user_id, int32_t bus_type, int32_t index, const void* param);
/// Closes the port (and its window). kErrorInvalidHandle for anything but an open port.
PS4_API int32_t sceVideoOutClose(int32_t handle);
/// Device capability flags (`size` bytes, at least 8; titles pass 8). The window is a plain
/// SDR display without the HDR / stereo-3D style features these flags announce: all zero.
PS4_API int32_t sceVideoOutGetDeviceCapabilityInfo_(int32_t handle, void* info, uint64_t size);
// SCE_VIDEO_OUT_PIXEL_FORMAT_* / TILING_MODE_* / ASPECT_RATIO_* values.
inline constexpr uint32_t kPixelFormatA8R8G8B8Srgb = 0x80000000u;
inline constexpr uint32_t kPixelFormatA8B8G8R8Srgb = 0x80002200u;
/// 10-bit 2:10:10:10 SDR display buffers (the format God of War registers on an SDR display;
/// the GPU library's flip read-back converts them).
inline constexpr uint32_t kPixelFormatA2R10G10B10 = 0x88000000u;
/// HDR (BT.2020 primaries, PQ transfer). Registering it fails loudly: the window is an SDR
/// display (the device reports no HDR) and the flip read-back does no PQ conversion.
inline constexpr uint32_t kPixelFormatA2R10G10B10Bt2020Pq = 0x88740000u;
inline constexpr uint32_t kTilingModeTile = 0, kTilingModeLinear = 1;
inline constexpr uint32_t kAspectRatio16x9 = 0;

/// SceVideoOutBufferAttribute (40 bytes). `option` is filled in by titles after
/// sceVideoOutSetBufferAttribute (seen at the call sites).
struct BufferAttribute {
    uint32_t pixel_format;
    uint32_t tiling_mode;
    uint32_t aspect_ratio;
    uint32_t width;
    uint32_t height;
    uint32_t pitch_in_pixels;
    uint32_t option;
    uint32_t reserved0;
    uint64_t reserved1;
};
static_assert(sizeof(BufferAttribute) == 40);

/// Fills `attr` from the arguments and zeroes `option` and the reserved fields. It only
/// builds the structure: the values are checked when the buffers are registered.
PS4_API void sceVideoOutSetBufferAttribute(BufferAttribute* attr, uint32_t pixel_format, uint32_t tiling_mode,
                                           uint32_t aspect_ratio, uint32_t width, uint32_t height,
                                           uint32_t pitch_in_pixels);
/// Display buffer slots per port (SCE_VIDEO_OUT_BUFFER_NUM_MAX).
inline constexpr int32_t kBufferSlots = 16;
/// Option the title sets on its attribute (a colorimetry hint; recorded, not acted on).
inline constexpr uint32_t kOptionStrictColorimetry = 8;

/// Registers `buffer_count` display buffers into slots start_index.. with one attribute and
/// returns the new buffer set's index (0, 1, ...). Errors: kErrorInvalidHandle,
/// kErrorInvalidAddress (NULL array / address / attribute), kErrorInvalidIndex (slots out of
/// range), kErrorSlotOccupied, kErrorInvalidTilingMode / AspectRatio / Resolution / Pitch.
/// Pixel formats and options other than the ones titles are known to use throw: not modelled.
PS4_API int32_t sceVideoOutRegisterBuffers(int32_t handle, int32_t start_index, void* const* addresses,
                                           int32_t buffer_count, const BufferAttribute* attribute);
/// The buffer in `slot` and the attribute of its set (for tests and the flip path); false
/// when the slot is empty or the port is not open.
PS4_API bool registered_buffer(int32_t handle, int32_t slot, void** address, BufferAttribute* attribute);
/// Output-mode requests (sceVideoOutModeSetAny_ / sceVideoOutConfigureOutputMode_). Titles
/// pass a 32-byte mode structure that they first fill with ModeSetAny_ and then change only
/// byte 6 (the dynamic-range request): 0xFF on SDR displays, 0x0C when the device reports
/// HDR. The rest of the layout is opaque to titles, so this library defines it: every byte
/// 0xFF means "any".
inline constexpr uint64_t kModeSize = 32;
inline constexpr uint8_t kModeAny = 0xFF;
inline constexpr std::size_t kModeDynamicRangeOffset = 6;

/// Fills `mode` (`size` bytes, 32) with the "any" request. kErrorInvalidAddress for NULL;
/// other sizes throw: not modelled.
PS4_API int32_t sceVideoOutModeSetAny_(void* mode, uint64_t size);
/// Asks the port's display for `mode`. The window is the display and keeps its format, so a
/// request for "any" mode succeeds and changes nothing. Any specific request (a byte that
/// is not 0xFF, such as HDR at byte 6) or option structure throws: not modelled. Errors:
/// kErrorInvalidHandle, kErrorInvalidAddress (NULL mode), kErrorInvalidValue (reserved != 0).
PS4_API int32_t sceVideoOutConfigureOutputMode_(int32_t handle, uint32_t reserved, const void* mode,
                                                const void* options, uint64_t mode_size, uint64_t options_size);
/// Colour adjustment (the title's brightness setting): a 16-byte settings structure that
/// titles fill with sceVideoOutColorSettingsSetGamma_ and apply with sceVideoOutAdjustColor_.
/// Only these two functions read it, so its layout is ours: one gamma per RGB channel.
struct ColorSettings {
    float gamma[3];
    uint32_t reserved;
};
static_assert(sizeof(ColorSettings) == 16);
/// Sets all three gammas (a positive, finite value). Throws for NULL, size != 16 or a bad gamma.
PS4_API int32_t sceVideoOutColorSettingsSetGamma_(ColorSettings* settings, float gamma, uint64_t size);
/// Applies colour settings to the port: the gamma is kept with the port and applied to frames
/// once they are presented (GPU stage G2, docs/gpu.md). kErrorInvalidHandle; NULL / size throw.
PS4_API int32_t sceVideoOutAdjustColor_(int32_t handle, const ColorSettings* settings, uint64_t size);
/// The busy label of display buffer `slot`: a word in memory the GPU can wait on. It is 1
/// from the moment the GPU reaches a flip to that buffer while the buffer is (about to be)
/// on screen, and turns 0 when a later flip of another buffer replaces it (the display
/// engine clears it, as on the console). NULL for a closed port or a bad slot.
PS4_API volatile uint32_t* flip_pending_label(int32_t handle, int32_t slot);
/// SCE_VIDEO_OUT_FLIP_MODE_VSYNC: flip at the next vertical blank.
inline constexpr uint32_t kFlipModeVsync = 1;
/// Vertical blanks per second of the window (the PS4's 60 Hz output).
inline constexpr uint32_t kRefreshRate = 60;

/// SCE_VIDEO_OUT_FLIP_RATE_*: flips at most every 1, 2 or 3 vertical blanks (60 / 30 / 20 Hz).
inline constexpr int32_t kFlipRate60Hz = 0, kFlipRate30Hz = 1, kFlipRate20Hz = 2;
/// Sets the port's flip rate: each flip waits for the vertical blank at least rate + 1 blanks
/// after the previous flip. kErrorInvalidHandle; other rates return kErrorInvalidValue.
PS4_API int32_t sceVideoOutSetFlipRate(int32_t handle, int32_t rate);

/// Flip events: every completed flip on the port triggers the event in each queue it was
/// added to (filter EVFILT_DISPLAY, edge-triggered): ident SCE_VIDEO_OUT_EVENT_FLIP (0, number
/// from GPCS4's headers), the title's udata, and data = the flip argument. How the console packs
/// that data is not documented in our references: Bloodborne waits for the event and ignores
/// its contents, and sceVideoOutGetEventData (which decodes it) stays a loud stub.
/// Adding it to the same queue again keeps one event (new udata). Errors: kErrorInvalidHandle,
/// kErrorInvalidEventQueue (not a live queue), kErrorInvalidEvent (delete: not added).
PS4_API int32_t sceVideoOutAddFlipEvent(void* equeue, int32_t handle, void* udata);
PS4_API int32_t sceVideoOutDeleteFlipEvent(void* equeue, int32_t handle);

/// The GPU side of a flip (libSceGnmDriver's SubmitAndFlip). queue_flip runs when the title
/// submits and checks the request: kErrorInvalidHandle; a slot without a registered buffer
/// returns kErrorInvalidIndex; flip modes other than VSYNC throw (not modelled).
PS4_API int32_t queue_flip(int32_t handle, int32_t slot, uint32_t flip_mode, int64_t flip_arg);
/// Runs once the GPU finished the frame's commands: marks the buffer busy, waits for the next
/// vertical blank, shows it and releases the buffer it replaced. Until GPU stage G2 renders,
/// the frame shown is black.
PS4_API void complete_flip(int32_t handle, int32_t slot, int64_t flip_arg, const uint32_t* rgba = nullptr,
                           uint32_t width = 0, uint32_t height = 0);
/// Flips submitted on the port and not shown yet (titles poll it to stay a few frames ahead
/// of the display). kErrorInvalidHandle.
PS4_API int32_t sceVideoOutIsFlipPending(int32_t handle);
/// SceVideoOutFlipStatus (64 bytes; layout from the reference headers, whose field names are
/// terse: the meanings of the two times are inferred).
struct FlipStatus {
    uint64_t count;          ///< flips completed
    uint64_t process_time;   ///< when the last one was shown: sceKernelGetProcessTime (us)
    uint64_t tsc;            ///< the same moment on sceKernelGetProcessTimeCounter
    int64_t flip_arg;        ///< the last flip's argument (Bloodborne waits on it)
    uint64_t reserved[2];
    int32_t gpu_flip_pending;  ///< flips submitted and not shown yet (all go through the GPU here)
    int32_t flip_pending;
    int32_t current_buffer;  ///< the display buffer on screen, -1 before the first flip
    uint32_t reserved1;
};
static_assert(sizeof(FlipStatus) == 64);
/// The port's flip state. kErrorInvalidHandle, kErrorInvalidAddress for a NULL status.
PS4_API int32_t sceVideoOutGetFlipStatus(int32_t handle, FlipStatus* status);
/// Flips completed on the port and the argument of the last one.
PS4_API uint64_t flip_count(int32_t handle);
PS4_API int64_t last_flip_arg(int32_t handle);
/// The port's current gamma (1.0 until adjusted).
PS4_API float port_gamma(int32_t handle);
/// Frames the port's window has shown so far (0 when headless or not open).
PS4_API uint64_t frames_presented(int32_t handle);

PS4_API int32_t sceVideoOutOpen(int32_t user_id, int32_t bus_type, int32_t index, const void* param);
PS4_API int32_t sceVideoOutClose(int32_t handle);
PS4_API int32_t sceVideoOutSubmitFlip(int32_t handle, int32_t buffer_index, uint32_t flip_mode,
                                      int64_t flip_arg);

}  // namespace ps4::libSceVideoOut

// ---- Guest entry points (System V ABI). Never throw: failures abort via guest_call. ----
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceVideoOutOpen(int32_t user_id, int32_t bus_type, int32_t index,
                                             const void* param);
PS4_API int32_t PS4_SYSV_ABI sceVideoOutClose(int32_t handle);
PS4_API int32_t PS4_SYSV_ABI sceVideoOutRegisterBuffers(int32_t handle, int32_t start_index,
                                                        void* const* addresses, int32_t buffer_count,
                                                        const ps4::libSceVideoOut::BufferAttribute* attribute);
PS4_API int32_t PS4_SYSV_ABI sceVideoOutSubmitFlip(int32_t handle, int32_t buffer_index,
                                                   uint32_t flip_mode, int64_t flip_arg);

}  // extern "C"

PS4_DECLARE_NID_TABLE(libSceVideoOut);
