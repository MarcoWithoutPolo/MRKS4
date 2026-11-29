#pragma once
// libSceVideodec — clean-room native replacement (H.264 video decoding, for movies).
//
// Decoding runs on a host backend: Windows Media Foundation's built-in H.264 decoder
// (src/videodec_mf.cpp); an optional cross-platform backend can be added behind the same
// interface (src/videodec_backend.hpp). Structure layouts are the ones titles fill (each
// starts with its own size); the library's error codes are not in our references, so misuse
// fails loudly.

#include <cstddef>
#include <cstdint>
#include <string>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceVideodec {

inline constexpr uint32_t kCodecH264 = 0;  // SCE_VIDEODEC_CODEC_TYPE_AVC

/// SceVideodecConfigInfo (40 bytes).
struct ConfigInfo {
    uint64_t this_size;
    uint32_t codec_type;
    uint32_t profile;    // H.264 profile_idc (the test title: 100, High)
    uint32_t max_level;  // level_idc (42 = 4.2)
    int32_t max_frame_width;
    int32_t max_frame_height;   // a multiple of 16
    int32_t max_dpb_frame_count;  // -1: as the level allows
    uint64_t flags;
};
static_assert(sizeof(ConfigInfo) == 40);

/// SceVideodecResourceInfo (56 bytes): the memory a decoder needs, which the title allocates.
struct ResourceInfo {
    uint64_t this_size;
    uint64_t cpu_memory_size;
    void* cpu_memory;
    uint64_t cpu_gpu_memory_size;
    void* cpu_gpu_memory;
    uint64_t max_frame_buffer_size;  // one decoded frame (NV12)
    uint32_t frame_buffer_alignment;
    uint32_t reserved;
};
static_assert(sizeof(ResourceInfo) == 56);

/// SceVideodecCtrl (24 bytes): the decoder handle.
struct Ctrl {
    uint64_t this_size;
    uint64_t handle;
    uint64_t version;
};
static_assert(sizeof(Ctrl) == 24);

/// SceVideodecInputData (48 bytes): one access unit (Annex B).
struct InputData {
    uint64_t this_size;
    const void* au_data;
    uint64_t au_size;
    uint64_t pts;
    uint64_t dts;
    uint64_t attached_data;
};
static_assert(sizeof(InputData) == 48);

/// SceVideodecFrameBuffer (24 bytes): where a decoded picture goes.
struct FrameBuffer {
    uint64_t this_size;
    void* data;
    uint64_t size;
};
static_assert(sizeof(FrameBuffer) == 24);

/// SceVideodecPictureInfo (112 bytes; the codec-specific tail is left zero).
struct PictureInfo {
    uint64_t this_size;
    uint32_t is_valid;
    uint32_t codec_type;
    uint32_t frame_width;
    uint32_t frame_pitch;
    uint32_t frame_height;
    uint32_t is_error_pic;
    uint64_t pts;
    uint64_t attached_data;
    uint8_t codec_specific[64];
};
static_assert(sizeof(PictureInfo) == 112);

/// Sizes the memory for `config`: small working areas (the host backend manages its own
/// memory) and the NV12 frame size of the maximum resolution. Throws for wrong structure
/// sizes, codecs other than H.264 and non-positive dimensions.
PS4_API int32_t sceVideodecQueryResourceInfo(const ConfigInfo* config, ResourceInfo* resource);
/// Creates a decoder on the host backend and writes its handle into `ctrl`. The resource must
/// carry the memory the title allocated for the sizes QueryResourceInfo reported. Throws when
/// the backend cannot start (no Media Foundation H.264 decoder on the machine).
PS4_API int32_t sceVideodecCreateDecoder(const ConfigInfo* config, const ResourceInfo* resource, Ctrl* ctrl);
/// Destroys a decoder. Throws for an unknown handle.
PS4_API int32_t sceVideodecDeleteDecoder(Ctrl* ctrl);
/// Drops every picture held back (a seek) and restarts the stream.
PS4_API int32_t sceVideodecReset(Ctrl* ctrl);
/// Feeds one access unit. If a picture is ready, writes it to `frame` as linear NV12 (a luma
/// plane of frame_height rows of frame_pitch bytes, then the interleaved chroma; the picture
/// only - a 1080-row stream decodes as 1088, and the padding rows are not handed out) and fills
/// `picture` (is_valid 1, size, PTS and attached data of the access unit it came from);
/// otherwise picture->is_valid is 0. At most one picture per call; the rest wait in order.
/// Throws for unknown handles, wrong structure sizes and a frame buffer that is too small.
PS4_API int32_t sceVideodecDecode(Ctrl* ctrl, const InputData* input, FrameBuffer* frame, PictureInfo* picture);
/// End of stream: returns the pictures still held back one per call, then is_valid 0.
PS4_API int32_t sceVideodecFlush(Ctrl* ctrl, FrameBuffer* frame, PictureInfo* picture);
/// The backend a decoder runs on (for tests and diagnostics); "" for an unknown handle.
PS4_API std::string decoder_backend(uint64_t handle);

}  // namespace ps4::libSceVideodec

PS4_DECLARE_NID_TABLE(libSceVideodec);
