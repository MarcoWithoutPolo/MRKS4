#pragma once
// libSceAudio3d — clean-room native replacement for 3D audio: a bed of speaker channels plus
// audio objects (mono PCM placed by attributes), rendered to the system's audio output.
//
// Each port renders frames of `granularity` samples into an 8-channel float frame (FL FR C LFE
// SL SR BL BR) and plays them through its own libSceAudioOut port, which mixes them to the
// host's stereo device. PortAdvance renders the current frame into the port's queue (at most
// `queue_depth` frames); PortPush hands the oldest queued frame to libSceAudioOut, blocking
// until the frame before it has played: so a title that renders one frame per push runs at the
// real rate.
//
// Sources. Error codes: psdevwiki's error-code table (SCE_AUDIO3D_ERROR_*, docs/np_offline.md
// names the dump). No reference documents the structures or attribute numbers, so the layouts
// and the meanings below are derived from how God of War (Wwise's Audio3d sink) calls the
// library; "inferred" marks a meaning read from its use rather than from a name in the title.
//   * Open parameters: the block's field names are in the title's own error message
//     (granularity, uiMaxObjects, uiQueueDepth, eBufferMode, uiNumBeds).
//   * Attribute 1 PCM, 2 priority ("SetAttribute(priority)" string), 3 position (float3),
//     4 spread (radians, 2*pi*x, clamped to [0, 2*pi]: inferred), 5 gain (float), 6 passthrough
//     (1 for the left object, 2 for the right one: inferred as a FL/FR bit mask), 9 ambisonic
//     channel. The title's ambisonic table maps ACN channel n to the value FuMa order gives it
//     (0,2,3,1,8,6,4,5,7,...) and scales W by 1/sqrt(2): so values are FuMa channel numbers.
//   * Position: listener-relative, x right, y up, z forward (Wwise's convention; the title
//     copies its emitter vector unchanged: inferred).
//   * Bed samples: interleaved float (format 1; the title's buffer is channels*4*granularity
//     bytes: interleaving inferred), 2 / 6 / 8 channels in the frame's channel order.
//   * Buffer mode 2 (the only one the title uses): Advance renders and Push outputs (inferred).
// Rendering: objects are panned with constant power between the two nearest of the seven
// main speakers, widened toward all of them by spread and by elevation; ambisonic objects are
// decoded to the same speakers at first order (in-phase decoder; higher orders add directional
// detail only and are not decoded). LFE is fed by the bed alone.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceAudio3d {

inline constexpr int32_t kErrorUnknown = static_cast<int32_t>(0x80EA0001u);
inline constexpr int32_t kErrorInvalidPort = static_cast<int32_t>(0x80EA0002u);
inline constexpr int32_t kErrorInvalidObject = static_cast<int32_t>(0x80EA0003u);
inline constexpr int32_t kErrorInvalidParameter = static_cast<int32_t>(0x80EA0004u);
inline constexpr int32_t kErrorOutOfMemory = static_cast<int32_t>(0x80EA0005u);
inline constexpr int32_t kErrorOutOfResources = static_cast<int32_t>(0x80EA0006u);
inline constexpr int32_t kErrorNotReady = static_cast<int32_t>(0x80EA0007u);
inline constexpr int32_t kErrorTooManyChannels = static_cast<int32_t>(0x80EA0008u);

/// Ids the title treats as "none": never handed out for a port or an object.
inline constexpr uint32_t kInvalidId = 0xFFFFFFFFu;

/// Channels of a rendered frame, in this order.
inline constexpr uint32_t kFrameChannels = 8;
enum Channel : uint32_t { kFL = 0, kFR, kC, kLFE, kSL, kSR, kBL, kBR };

/// Port open parameters (0x28 bytes; size_this = 0x28).
struct OpenParameters {
    uint64_t size_this;
    uint32_t granularity;  ///< samples per frame (256..2048, a multiple of 256)
    uint32_t rate;         ///< 0: 48 kHz (inferred; the only value modelled)
    uint32_t max_objects;
    uint32_t queue_depth;  ///< frames a port queues between Advance and Push
    uint32_t buffer_mode;  ///< 2: advance and push (the only value modelled)
    uint32_t reserved1c;
    uint32_t num_beds;     ///< recorded; one bed is mixed per frame whatever it says
    uint32_t reserved24;
};
static_assert(sizeof(OpenParameters) == 0x28);
inline constexpr uint32_t kBufferModeAdvanceAndPush = 2;

/// One attribute for ObjectSetAttributes (0x18 bytes).
struct AttributeRecord {
    uint32_t id;
    uint32_t reserved;
    const void* value;
    uint64_t size;
};
static_assert(sizeof(AttributeRecord) == 0x18);
inline constexpr uint32_t kAttrPcm = 1, kAttrPriority = 2, kAttrPosition = 3, kAttrSpread = 4, kAttrGain = 5,
                          kAttrPassthrough = 6, kAttrAmbisonics = 9;

/// Value of the PCM attribute (0x18 bytes): `num_samples` mono samples for this frame.
struct Pcm {
    uint32_t format;  ///< kFormatFloat
    uint32_t reserved;
    const void* samples;
    uint32_t num_samples;
    uint32_t reserved14;
};
static_assert(sizeof(Pcm) == 0x18);
/// Sample format of PCM attributes and of BedWrite: 32-bit float.
inline constexpr uint32_t kFormatFloat = 1;

/// Starts the library (and libSceAudioOut under it). `reserved` must be 0. Returns 0, or
/// libSceAudioOut's kErrorAlreadyInit (0x8026000E, which titles accept) when libSceAudioOut was
/// initialized already; the library is usable after either.
PS4_API int32_t sceAudio3dInitialize(int64_t reserved);
/// Closes every port and stops the library. kErrorNotReady if it was not started.
PS4_API int32_t sceAudio3dTerminate();
PS4_API bool is_initialized();

/// Opens a port for `user_id` (libSceAudioOut's rules: the system user or the logged-in user)
/// and writes its id; on failure *port_id is left unchanged. kErrorNotReady before Initialize,
/// kErrorInvalidParameter for NULL pointers, a granularity libSceAudioOut cannot play, a queue
/// depth of 0. Other sizes, rates and buffer modes throw: not modelled.
PS4_API int32_t sceAudio3dPortOpen(int32_t user_id, const OpenParameters* parameters, uint32_t* port_id);
/// Closes a port, its objects and the libSceAudioOut ports opened through it. kErrorInvalidPort.
PS4_API int32_t sceAudio3dPortClose(uint32_t port_id);
/// Frames queued (advanced, not pushed yet) and frames that can still be advanced. Either
/// pointer may be NULL. kErrorInvalidPort.
PS4_API int32_t sceAudio3dPortGetQueueLevel(uint32_t port_id, uint32_t* queue_level, uint32_t* queue_available);
/// Renders the bed and objects written since the last Advance into a queued frame, and clears
/// them (object attributes other than PCM persist). kErrorNotReady when the queue is full.
PS4_API int32_t sceAudio3dPortAdvance(uint32_t port_id);
/// Outputs the oldest queued frame, blocking until the frame output before it has played
/// (`blocking` = 1, what titles pass; other values throw). Nothing queued: returns at once.
PS4_API int32_t sceAudio3dPortPush(uint32_t port_id, uint32_t blocking);
/// The object attributes this library renders. NULL `ids`: only the count. Otherwise writes at
/// most *count ids and sets *count to how many were written. kErrorInvalidParameter for a NULL count.
PS4_API int32_t sceAudio3dPortGetAttributesSupported(uint32_t port_id, uint32_t* ids, uint32_t* count);

/// Reserves an object (never kInvalidId). kErrorOutOfResources past the port's max_objects.
PS4_API int32_t sceAudio3dObjectReserve(uint32_t port_id, uint32_t* object_id);
PS4_API int32_t sceAudio3dObjectUnreserve(uint32_t port_id, uint32_t object_id);
/// Sets `count` attributes of an object; PCM is copied (the title may reuse its buffer). An
/// attribute of the wrong size or a bad value gives kErrorInvalidParameter (the records before
/// it stay applied); an id this library does not render throws.
PS4_API int32_t sceAudio3dObjectSetAttributes(uint32_t port_id, uint32_t object_id, uint32_t count,
                                              const AttributeRecord* attributes);
/// Adds `samples` interleaved float frames of `channels` (2, 6 or 8) bed channels to the
/// current frame. kErrorInvalidParameter for a NULL buffer, a sample count above the
/// granularity, a format other than kFormatFloat; kErrorTooManyChannels for other counts.
PS4_API int32_t sceAudio3dBedWrite(uint32_t port_id, uint32_t channels, uint32_t format, const void* buffer,
                                   uint32_t samples);

/// libSceAudioOut ports opened through an Audio3d port: the handle is a plain libSceAudioOut
/// handle (titles also pass it to sceAudioOutSetVolume / GetPortState). kErrorInvalidPort for an
/// unknown Audio3d port; otherwise sceAudioOutOpen's result.
PS4_API int32_t sceAudio3dAudioOutOpen(uint32_t port_id, int32_t user_id, int32_t type, int32_t index,
                                       uint32_t length, uint32_t frequency, uint32_t param);
PS4_API int32_t sceAudio3dAudioOutOutput(int32_t handle, const void* samples);
PS4_API int32_t sceAudio3dAudioOutClose(int32_t handle);

// ---- Inspection (tests and diagnostics) ----
/// Queued frame `index` (0 = oldest) of a port, kFrameChannels interleaved floats per sample;
/// empty if there is none.
PS4_API std::vector<float> queued_frame(uint32_t port_id, uint32_t index);
/// The libSceAudioOut port a port plays through (0 if the port does not exist).
PS4_API int32_t audioout_handle(uint32_t port_id);
/// Speaker gains of a positioned object (position x right, y up, z forward; spread in radians).
PS4_API void object_gains(const float position[3], float spread, float gains[kFrameChannels]);
/// Speaker gains of first-order ambisonic channel `fuma` (0 W, 1 X, 2 Y, 3 Z; higher: zeros).
PS4_API void ambisonic_gains(uint32_t fuma, float gains[kFrameChannels]);

}  // namespace ps4::libSceAudio3d

PS4_DECLARE_NID_TABLE(libSceAudio3d);
