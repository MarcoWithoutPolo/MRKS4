#pragma once
// libSceAudioOut — clean-room native replacement (PCM output ports).
//
// Ports are mixed down to stereo and played on the host's default output device (WASAPI on
// Windows). With no device, or PS4RL_HEADLESS=1, a clock consumes the audio at the same rate.
// Constants and error codes are SCE_AUDIO_OUT_* facts; 8-channel format values are the ones
// titles pass.

#include <cstddef>
#include <cstdint>
#include <string>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceAudioOut {

inline constexpr int32_t kErrorInvalidPort = static_cast<int32_t>(0x80260003u);
inline constexpr int32_t kErrorInvalidPointer = static_cast<int32_t>(0x80260004u);
inline constexpr int32_t kErrorInvalidSize = static_cast<int32_t>(0x80260006u);
inline constexpr int32_t kErrorInvalidFormat = static_cast<int32_t>(0x80260007u);
inline constexpr int32_t kErrorInvalidSampleFreq = static_cast<int32_t>(0x80260008u);
inline constexpr int32_t kErrorInvalidVolume = static_cast<int32_t>(0x80260009u);
inline constexpr int32_t kErrorAlreadyInit = static_cast<int32_t>(0x8026000Eu);
inline constexpr int32_t kErrorNotInit = static_cast<int32_t>(0x8026000Fu);

inline constexpr int32_t kPortTypeMain = 0, kPortTypeBgm = 1, kPortTypePadSpeaker = 4;
inline constexpr int32_t kUserIdSystem = 0xFF;  // SCE_USER_SERVICE_USER_ID_SYSTEM
inline constexpr int32_t kVolume0dB = 32768;    // SCE_AUDIO_VOLUME_0DB
// SCE_AUDIO_OUT_PARAM_FORMAT_* (bits 7:0 of the open parameter).
inline constexpr uint32_t kFormatS16Mono = 0, kFormatS16Stereo = 1, kFormatS16_8ch = 2, kFormatFloatMono = 3,
                          kFormatFloatStereo = 4, kFormatFloat8ch = 5, kFormatS16_8chStd = 6, kFormatFloat8chStd = 7;

/// SceAudioOutOutputParam.
struct OutputParam {
    int32_t handle;
    const void* samples;
};

/// Initializes the library once; a second call returns kErrorAlreadyInit.
PS4_API int32_t sceAudioOutInit();
PS4_API bool is_initialized();
/// Opens a main / BGM port (system or logged-in user) or the controller-speaker port (the
/// logged-in user) of `length` (256..2048, a multiple of 256) samples per output at 48 kHz.
/// A PC has no controller speaker, so that port is mixed into the main output like the
/// others. Returns the handle (> 0) or kErrorNotInit / InvalidSize / InvalidSampleFreq /
/// InvalidFormat. Other port types, indexes, users and parameter bits throw: not modelled.
PS4_API int32_t sceAudioOutOpen(int32_t user_id, int32_t type, int32_t index, uint32_t length,
                                uint32_t frequency, uint32_t param);
/// Per-channel volume (0..kVolume0dB) for the channels whose bit is set in `flag`.
PS4_API int32_t sceAudioOutSetVolume(int32_t handle, int32_t flag, const int32_t* volumes);
/// Queues one buffer per port after the buffers queued last time have played (blocks until
/// then). A NULL buffer only waits. kErrorInvalidPort / kErrorInvalidPointer.
PS4_API int32_t sceAudioOutOutputs(const OutputParam* params, uint32_t count);
PS4_API int32_t sceAudioOutOutput(int32_t handle, const void* samples);
/// Closes a port; closing the last one stops the device. kErrorInvalidPort.
PS4_API int32_t sceAudioOutClose(int32_t handle);

/// SceAudioOutPortState (32 bytes) and its output / channel values. Not in our references:
/// layout and numbers from the open-source GPCS4 project's sce_audioout_types.h (owner rule:
/// numbers only, cited).
struct PortState {
    uint16_t output;  // kStateOutput* bits
    uint8_t channel;  // kStateChannel*
    uint8_t reserved8;
    int16_t volume;
    uint16_t reroute_counter;
    uint64_t flag;
    uint64_t reserved64[2];
};
static_assert(sizeof(PortState) == 32);
inline constexpr uint16_t kStateOutputUnknown = 0, kStateOutputConnectedPrimary = 1u << 0;
inline constexpr uint8_t kStateChannel2 = 2;
/// Where a port plays: the host's default audio device, mixed as stereo, so the primary
/// output is connected with 2 channels; nothing is ever rerouted and no state flag is set.
/// The system output volume is not modelled (0). kErrorInvalidPort / kErrorInvalidPointer.
PS4_API int32_t sceAudioOutGetPortState(int32_t handle, PortState* state);

/// A port as the mixer sees it: the frames it has queued and how long ago it last queued any
/// (a large value if never).
struct PortFill {
    uint32_t queued_frames;
    int64_t idle_ms;
};
/// A port counts as streaming this long after it last queued frames.
inline constexpr int64_t kActiveMs = 250;
/// The frames the mixer can hand to the device without a gap: what every streaming port has
/// queued, so ports stay aligned and one that is merely late is waited for (the device's
/// buffer covers it) instead of being mixed as silence. Ports that stopped do not hold the
/// others back; their remaining frames go out with the rest. 0 without ports.
PS4_API uint32_t mixable_frames(const PortFill* ports, std::size_t count);

/// Frames of `handle` played so far, and what drives playback (for tests and diagnostics).
PS4_API uint64_t played_frames(int32_t handle);
PS4_API std::string backend();

}  // namespace ps4::libSceAudioOut

PS4_DECLARE_NID_TABLE(libSceAudioOut);
