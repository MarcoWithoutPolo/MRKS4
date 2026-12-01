// Tests for libSceAvPlayer (AGENTS.md §4): native API ps4::libSceAvPlayer::* and its NID table.
//
// The movie is made here: Media Foundation's own encoders write a short MP4 (H.264 video whose
// frames go from bright to dark, AAC audio) into a temporary folder, nothing is committed.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "ps4/libSceAvPlayer.h"
#include "ps4/libkernel.h"
#include "test_framework.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
// windows.h first
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#endif

namespace av = ps4::libSceAvPlayer;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t kWidth = 128, kHeight = 96, kFrames = 12, kFps = 24;
constexpr uint32_t kRate = 48000, kChannels = 2;

#if defined(_WIN32)
bool ok(HRESULT hr) { return SUCCEEDED(hr); }

// Writes kFrames frames (luma 200 for the first half, then 40) and 0.5 s of a tone. False
// when this host's Media Foundation lacks the encoders (the test then says so and skips).
bool write_movie(const fs::path& path) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // (already initialized is fine)
    if (!ok(MFStartup(MF_VERSION))) return false;
    IMFSinkWriter* w = nullptr;
    if (!ok(MFCreateSinkWriterFromURL(path.wstring().c_str(), nullptr, nullptr, &w))) return false;
    IMFMediaType *vout = nullptr, *vin = nullptr, *aout = nullptr, *ain = nullptr;
    DWORD vs = 0, as = 0;
    bool good = ok(MFCreateMediaType(&vout)) && ok(vout->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) &&
                ok(vout->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264)) && ok(vout->SetUINT32(MF_MT_AVG_BITRATE, 400000)) &&
                ok(vout->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive)) &&
                ok(MFSetAttributeSize(vout, MF_MT_FRAME_SIZE, kWidth, kHeight)) && ok(MFSetAttributeRatio(vout, MF_MT_FRAME_RATE, kFps, 1)) &&
                ok(MFSetAttributeRatio(vout, MF_MT_PIXEL_ASPECT_RATIO, 1, 1)) && ok(w->AddStream(vout, &vs)) &&
                ok(MFCreateMediaType(&vin)) && ok(vin->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) &&
                ok(vin->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12)) && ok(vin->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive)) &&
                ok(MFSetAttributeSize(vin, MF_MT_FRAME_SIZE, kWidth, kHeight)) && ok(MFSetAttributeRatio(vin, MF_MT_FRAME_RATE, kFps, 1)) &&
                ok(MFSetAttributeRatio(vin, MF_MT_PIXEL_ASPECT_RATIO, 1, 1)) && ok(w->SetInputMediaType(vs, vin, nullptr)) &&
                ok(MFCreateMediaType(&aout)) && ok(aout->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)) &&
                ok(aout->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC)) && ok(aout->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16)) &&
                ok(aout->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate)) && ok(aout->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, kChannels)) &&
                ok(aout->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16000)) && ok(w->AddStream(aout, &as)) &&
                ok(MFCreateMediaType(&ain)) && ok(ain->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)) &&
                ok(ain->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM)) && ok(ain->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16)) &&
                ok(ain->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate)) && ok(ain->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, kChannels)) &&
                ok(ain->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, kChannels * 2)) &&
                ok(ain->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kRate * kChannels * 2)) && ok(w->SetInputMediaType(as, ain, nullptr)) &&
                ok(w->BeginWriting());
    const LONGLONG frame_time = 10'000'000 / kFps;
    for (uint32_t f = 0; good && f < kFrames; ++f) {
        const DWORD bytes = kWidth * kHeight * 3 / 2;
        IMFMediaBuffer* b = nullptr;
        IMFSample* s = nullptr;
        BYTE* data = nullptr;
        good = ok(MFCreateMemoryBuffer(bytes, &b)) && ok(b->Lock(&data, nullptr, nullptr));
        if (good) {
            std::memset(data, f < kFrames / 2 ? 200 : 40, kWidth * kHeight);
            std::memset(data + kWidth * kHeight, 128, kWidth * kHeight / 2);
            b->Unlock();
            good = ok(b->SetCurrentLength(bytes)) && ok(MFCreateSample(&s)) && ok(s->AddBuffer(b)) && ok(s->SetSampleTime(f * frame_time)) &&
                   ok(s->SetSampleDuration(frame_time)) && ok(w->WriteSample(vs, s));
        }
        if (s != nullptr) s->Release();
        if (b != nullptr) b->Release();
    }
    const uint32_t pieces = 10, samples = kRate / 2 / pieces;  // 0.5 s in 10 pieces
    for (uint32_t p = 0; good && p < pieces; ++p) {
        const DWORD bytes = samples * kChannels * 2;
        IMFMediaBuffer* b = nullptr;
        IMFSample* s = nullptr;
        BYTE* data = nullptr;
        good = ok(MFCreateMemoryBuffer(bytes, &b)) && ok(b->Lock(&data, nullptr, nullptr));
        if (good) {
            auto* pcm = reinterpret_cast<int16_t*>(data);
            for (uint32_t i = 0; i < samples; ++i) {
                const int16_t v = ((p * samples + i) / 40) % 2 ? 6000 : -6000;  // a 600 Hz square
                pcm[i * 2] = pcm[i * 2 + 1] = v;
            }
            b->Unlock();
            good = ok(b->SetCurrentLength(bytes)) && ok(MFCreateSample(&s)) && ok(s->AddBuffer(b)) &&
                   ok(s->SetSampleTime(static_cast<LONGLONG>(p) * samples * 10'000'000 / kRate)) &&
                   ok(s->SetSampleDuration(static_cast<LONGLONG>(samples) * 10'000'000 / kRate)) && ok(w->WriteSample(as, s));
        }
        if (s != nullptr) s->Release();
        if (b != nullptr) b->Release();
    }
    good = good && ok(w->Finalize());
    for (IUnknown* u : {static_cast<IUnknown*>(vout), static_cast<IUnknown*>(vin), static_cast<IUnknown*>(aout), static_cast<IUnknown*>(ain)}) {
        if (u != nullptr) u->Release();
    }
    w->Release();
    return good && fs::exists(path);
}
#else
bool write_movie(const fs::path&) { return false; }
#endif

// The title's side: allocators, events and file callbacks (System V ABI, as guest code).
struct Title {
    int allocations = 0, frees = 0;
    std::mutex lock;  // (events arrive on the player's event thread)
    std::vector<int32_t> events;
    std::thread::id event_thread;
    std::vector<int32_t> seen() {
        std::lock_guard<std::mutex> g(lock);
        return events;
    }
    // Waits up to 2 s for the latest event to be `id`.
    bool latest_is(int32_t id) {
        for (int i = 0; i < 400; ++i) {
            const auto e = seen();
            if (!e.empty() && e.back() == id) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }
    std::vector<uint8_t> file;
    bool opened = false;
};
void* PS4_SYSV_ABI title_alloc(void* object, uint32_t alignment, uint32_t size) {
    ++static_cast<Title*>(object)->allocations;
    return ::operator new(size, std::align_val_t{alignment});
}
void PS4_SYSV_ABI title_free(void* object, void* memory) {
    ++static_cast<Title*>(object)->frees;
    ::operator delete(memory, std::align_val_t{256});
}
__attribute__((noinline)) void record_event(Title& t, int32_t event) {
    std::lock_guard<std::mutex> g(t.lock);
    t.events.push_back(event);
    t.event_thread = std::this_thread::get_id();
}
void PS4_SYSV_ABI title_event(void* object, int32_t event, int32_t, void*) { record_event(*static_cast<Title*>(object), event); }
int32_t PS4_SYSV_ABI title_open(void* object, const char*) {
    static_cast<Title*>(object)->opened = true;
    return 0;
}
int32_t PS4_SYSV_ABI title_close(void* object) {
    static_cast<Title*>(object)->opened = false;
    return 0;
}
int32_t PS4_SYSV_ABI title_read(void* object, uint8_t* buffer, uint64_t position, uint32_t length) {
    const auto& f = static_cast<Title*>(object)->file;
    const uint64_t n = std::min<uint64_t>(length, f.size() - position);
    std::memcpy(buffer, f.data() + position, n);
    return static_cast<int32_t>(n);
}
uint64_t PS4_SYSV_ABI title_size(void* object) { return static_cast<Title*>(object)->file.size(); }

av::InitData init_for(Title& t, bool own_files) {
    av::InitData in{};
    in.memory = {&t, title_alloc, title_free, title_alloc, title_free};
    if (own_files) in.file = {&t, title_open, title_close, title_read, title_size};
    in.events = {&t, title_event};
    in.video_frame_buffers = 2;
    return in;
}

// Plays the whole movie; returns the luma of the first and last frames handed out.
void play(av::Player* p, Title& t, int* first_luma, int* last_luma, uint32_t* audio_frames) {
    CHECK_EQ(av::sceAvPlayerStreamCount(p), 2);
    int video = -1, audio = -1;
    for (uint32_t i = 0; i < 2; ++i) {
        av::StreamInfo info{};
        CHECK_EQ(av::sceAvPlayerGetStreamInfo(p, i, &info), PS4_OK);  // sceAvPlayerGetStreamInfo
        CHECK(info.duration_ms >= 400 && info.duration_ms <= 700);
        if (info.type == av::kStreamVideo) {
            video = static_cast<int>(i);
            CHECK_EQ(info.details.video.width, kWidth);
            CHECK_EQ(info.details.video.height, kHeight);
        } else {
            audio = static_cast<int>(i);
            CHECK_EQ(info.details.audio.channels, kChannels);
            CHECK_EQ(info.details.audio.sample_rate, kRate);
        }
    }
    CHECK(video >= 0 && audio >= 0);
    CHECK_EQ(av::sceAvPlayerEnableStream(p, static_cast<uint32_t>(video)), PS4_OK);  // sceAvPlayerEnableStream
    CHECK_EQ(av::sceAvPlayerEnableStream(p, static_cast<uint32_t>(audio)), PS4_OK);
    CHECK_EQ(av::sceAvPlayerStart(p), PS4_OK);  // sceAvPlayerStart
    CHECK_THROWS_WITH(av::sceAvPlayerEnableStream(p, 0), "while playing");
    *first_luma = *last_luma = -1;
    *audio_frames = 0;
    uint64_t last_time = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (av::sceAvPlayerIsActive(p) && std::chrono::steady_clock::now() < deadline) {  // sceAvPlayerIsActive
        av::FrameInfoEx v{};
        if (av::sceAvPlayerGetVideoDataEx(p, &v)) {  // sceAvPlayerGetVideoDataEx
            CHECK(v.time_stamp_ms <= av::sceAvPlayerCurrentTime(p));  // sceAvPlayerCurrentTime
            CHECK(v.time_stamp_ms >= last_time);
            last_time = v.time_stamp_ms;
            CHECK_EQ(v.details.video.width, kWidth);
            CHECK_EQ(v.details.video.height, kHeight);  // (96: already a multiple of 16)
            CHECK_EQ(v.details.video.pitch, kWidth);
            const auto* y = static_cast<const uint8_t*>(v.data);
            const int luma = y[kWidth * (kHeight / 2) + kWidth / 2];
            if (*first_luma < 0) *first_luma = luma;
            *last_luma = luma;
            const uint8_t u = y[kWidth * kHeight + kWidth * (kHeight / 4) + kWidth / 2];
            CHECK(u > 110 && u < 146);  // grey: chroma near 128
        }
        av::FrameInfo a{};
        while (av::sceAvPlayerGetAudioData(p, &a)) {  // sceAvPlayerGetAudioData
            CHECK_EQ(a.details.audio.size, 1024u * kChannels * 2);
            ++*audio_frames;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(!av::sceAvPlayerIsActive(p));
    CHECK(t.latest_is(av::kStateStop));
}

}  // namespace

TEST_CASE(avplayer_plays_a_movie_by_path_and_through_title_callbacks) {
    const fs::path root = fs::temp_directory_path() / "ps4rl_avplayer";
    fs::remove_all(root);
    fs::create_directories(root / "app0" / "movie");
    const fs::path movie = root / "app0" / "movie" / "intro.mp4";
    if (!write_movie(movie)) {
        std::fprintf(stderr, "[avplayer] no H.264/AAC encoder on this host: playback not tested\n");
        CHECK_THROWS_WITH(av::sceAvPlayerInit(nullptr), "null init data");
        return;
    }
    ps4::libkernel::mount("/app0", root / "app0", true);

    {  // By path.
        Title t;
        const av::InitData in = init_for(t, false);
        av::Player* p = av::sceAvPlayerInit(&in);  // sceAvPlayerInit
        CHECK(p != nullptr);
        av::PostInitData post{};
        CHECK_EQ(av::sceAvPlayerPostInit(p, &post), PS4_OK);  // sceAvPlayerPostInit
        CHECK_EQ(av::sceAvPlayerSetLooping(p, false), PS4_OK);  // sceAvPlayerSetLooping
        CHECK_EQ(av::sceAvPlayerAddSource(p, "/app0/movie/intro.mp4"), PS4_OK);  // sceAvPlayerAddSource
        CHECK(t.latest_is(av::kStateReady));  // after the call, from the player's own thread
        CHECK(t.event_thread != std::this_thread::get_id());
        int first = 0, last = 0;
        uint32_t audio = 0;
        play(p, t, &first, &last, &audio);
        CHECK(first > 170 && first < 230);  // the bright half
        CHECK(last > 20 && last < 70);      // the dark half
        CHECK(audio >= 20 && audio <= 26);  // 0.5 s of 48 kHz in 1024-sample frames (with the encoder's priming)
        CHECK_EQ(t.allocations, 2);         // the two output frame buffers
        CHECK_EQ(av::sceAvPlayerClose(p), PS4_OK);  // sceAvPlayerClose
        CHECK_EQ(t.frees, 2);
    }
    {  // Through the title's file callbacks; paused playback hands nothing out.
        Title t;
        std::ifstream in_file(movie, std::ios::binary);
        t.file.assign(std::istreambuf_iterator<char>(in_file), std::istreambuf_iterator<char>());
        const av::InitData in = init_for(t, true);
        av::Player* p = av::sceAvPlayerInit(&in);
        CHECK_EQ(av::sceAvPlayerAddSource(p, "intro.mp4"), PS4_OK);
        CHECK(!t.opened);  // closed again once read
        CHECK_EQ(av::sceAvPlayerStart(p), PS4_OK);  // (no stream enabled: the first video and audio)
        CHECK_EQ(av::sceAvPlayerPause(p), PS4_OK);  // sceAvPlayerPause
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        av::FrameInfoEx v{};
        CHECK(!av::sceAvPlayerGetVideoDataEx(p, &v));
        CHECK_EQ(av::sceAvPlayerCurrentTime(p) < 20, true);
        CHECK_EQ(av::sceAvPlayerResume(p), PS4_OK);  // sceAvPlayerResume
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        bool got = false;
        while (!got && std::chrono::steady_clock::now() < deadline) got = av::sceAvPlayerGetVideoDataEx(p, &v);
        CHECK(got);
        CHECK_EQ(av::sceAvPlayerStop(p), PS4_OK);  // sceAvPlayerStop
        CHECK(!av::sceAvPlayerIsActive(p));
        CHECK(t.latest_is(av::kStateStop));
        CHECK_EQ(av::sceAvPlayerClose(p), PS4_OK);
    }
    CHECK_THROWS_WITH(av::sceAvPlayerAddSource(nullptr, "x"), "null player");
    fs::remove_all(root);
}

TEST_CASE(avplayer_nid_table) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceAvPlayer_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{20});  // libSceAvPlayer NIDs in dynlib.xml
}

int main() { return tf::run_all(); }
