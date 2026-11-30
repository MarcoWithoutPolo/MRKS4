#pragma once
// libSceAvPlayer — clean-room native replacement for the PS4 media player: a title hands it a
// movie file (MP4: H.264 video, AAC audio) and pulls decoded frames as playback time passes.
//
// Demuxing and decoding use the host's media framework (Windows Media Foundation's source
// reader: an operating-system component, nothing shipped). A worker thread decodes ahead into
// small queues. The title's memory and file callbacks run on the title's own threads, inside
// its calls; its event callback runs on the player's event thread (a libkernel thread), after
// the call that caused the event has returned.
//
// Output, as titles read it:
//   * Video: NV12 (8-bit luma plane, then interleaved U/V at half resolution) in buffers from
//     the title's texture allocator (the GPU samples them). `pitch` bytes per row; the chroma
//     plane starts `pitch * height` bytes in; `height` is the decoded height rounded up to 16,
//     the rows below the picture reported as the bottom crop.
//   * Audio: interleaved signed 16-bit PCM, 1024 samples per channel per frame (an AAC frame).
//   * Time stamps and durations in milliseconds; a frame is handed out once playback time
//     reaches it (playback time runs from sceAvPlayerStart, stopping while paused).
//
// Sources (facts only, nothing copied):
//   * Function names and NIDs: the NID database (reference/dynlib). The reference headers name
//     the functions without parameters.
//   * Structure layouts (SceAvPlayerInitData 120 bytes, FrameInfo 40, FrameInfoEx 104,
//     StreamInfo 40, the callback signatures) and the event ids: the SDK's public description of
//     the player as homebrew documentation repeats it, checked against Bloodborne's use.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceAvPlayer {

// Callbacks the title passes (guest code, System V ABI).
using Allocate = void*(PS4_SYSV_ABI*)(void* object, uint32_t alignment, uint32_t size);
using Deallocate = void(PS4_SYSV_ABI*)(void* object, void* memory);
using OpenFile = int32_t(PS4_SYSV_ABI*)(void* object, const char* name);
using CloseFile = int32_t(PS4_SYSV_ABI*)(void* object);
using ReadOffsetFile = int32_t(PS4_SYSV_ABI*)(void* object, uint8_t* buffer, uint64_t position, uint32_t length);
using SizeFile = uint64_t(PS4_SYSV_ABI*)(void* object);
using EventCallback = void(PS4_SYSV_ABI*)(void* object, int32_t event, int32_t source, void* data);

struct MemoryReplacement {
    void* object;
    Allocate allocate;
    Deallocate deallocate;
    Allocate allocate_texture;  ///< video frame buffers (GPU-visible memory)
    Deallocate deallocate_texture;
};
struct FileReplacement {
    void* object;
    OpenFile open;  ///< null: the player opens the file by path itself
    CloseFile close;
    ReadOffsetFile read_offset;
    SizeFile size;
};
struct EventReplacement {
    void* object;
    EventCallback callback;  ///< may be null
};
struct InitData {
    MemoryReplacement memory;
    FileReplacement file;
    EventReplacement events;
    int32_t debug_level;
    uint32_t base_priority;
    int32_t video_frame_buffers;  ///< output video buffers (0: the default, 2)
    bool auto_start;              ///< start playing once a source is added
    uint8_t reserved[3];
    const char* default_language;
};
static_assert(sizeof(InitData) == 120);

struct PostInitData {  ///< decoder settings; read for nothing (the host decoder chooses)
    uint8_t opaque[64];
};

inline constexpr uint32_t kStreamVideo = 0, kStreamAudio = 1, kStreamTimedText = 2, kStreamUnknown = 3;

struct AudioDetails {
    uint16_t channels;
    uint8_t reserved[2];
    uint32_t sample_rate;
    uint32_t size;  ///< bytes in this frame
    uint8_t language[4];
};
struct VideoDetails {
    uint32_t width;
    uint32_t height;
    float aspect_ratio;
    uint8_t language[4];
};
union StreamDetails {
    uint8_t reserved[16];
    AudioDetails audio;
    VideoDetails video;
};
static_assert(sizeof(StreamDetails) == 16);

struct StreamInfo {
    uint32_t type;  ///< kStream*
    uint8_t reserved[4];
    StreamDetails details;
    uint64_t duration_ms;
    uint64_t start_time_ms;
};
static_assert(sizeof(StreamInfo) == 40);

struct FrameInfo {
    uint8_t* data;
    uint8_t reserved[4];
    uint64_t time_stamp_ms;
    StreamDetails details;
};
static_assert(sizeof(FrameInfo) == 40);

struct VideoDetailsEx {
    uint32_t width;
    uint32_t height;
    float aspect_ratio;
    uint8_t language[4];
    uint32_t frame_rate;
    uint32_t crop_left;
    uint32_t crop_right;
    uint32_t crop_top;
    uint32_t crop_bottom;
    uint32_t pitch;
    uint8_t luma_bit_depth;
    uint8_t chroma_bit_depth;
    bool full_range;
    uint8_t reserved[37];
};
static_assert(sizeof(VideoDetailsEx) == 80);
union StreamDetailsEx {
    uint8_t reserved[80];
    AudioDetails audio;
    VideoDetailsEx video;
};
struct FrameInfoEx {
    void* data;
    uint8_t reserved[4];
    uint64_t time_stamp_ms;
    StreamDetailsEx details;
};
static_assert(sizeof(FrameInfoEx) == 104);

/// Events passed to the title's callback (source id 0; no event data).
inline constexpr int32_t kStateStop = 0x01, kStateReady = 0x02, kStatePlay = 0x03, kStatePause = 0x04;

/// The player handle is an opaque pointer.
struct Player;

PS4_API Player* sceAvPlayerInit(const InitData* init);
PS4_API int32_t sceAvPlayerPostInit(Player* player, const PostInitData* data);
PS4_API int32_t sceAvPlayerAddSource(Player* player, const char* path);
PS4_API int32_t sceAvPlayerStreamCount(Player* player);
PS4_API int32_t sceAvPlayerGetStreamInfo(Player* player, uint32_t stream, StreamInfo* info);
PS4_API int32_t sceAvPlayerEnableStream(Player* player, uint32_t stream);
PS4_API int32_t sceAvPlayerStart(Player* player);
PS4_API int32_t sceAvPlayerStop(Player* player);
PS4_API int32_t sceAvPlayerPause(Player* player);
PS4_API int32_t sceAvPlayerResume(Player* player);
PS4_API int32_t sceAvPlayerSetLooping(Player* player, bool loop);
/// True while a source plays or has frames left to hand out.
PS4_API bool sceAvPlayerIsActive(Player* player);
/// Playback time in milliseconds.
PS4_API uint64_t sceAvPlayerCurrentTime(Player* player);
/// The next video frame whose time has come (true), or none yet (false).
PS4_API bool sceAvPlayerGetVideoDataEx(Player* player, FrameInfoEx* frame);
/// The next audio frame whose time has come (true), or none yet (false).
PS4_API bool sceAvPlayerGetAudioData(Player* player, FrameInfo* frame);
PS4_API int32_t sceAvPlayerClose(Player* player);

}  // namespace ps4::libSceAvPlayer

PS4_DECLARE_NID_TABLE(libSceAvPlayer);
