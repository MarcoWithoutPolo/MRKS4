// libSceAvPlayer: hand-written functions. Generated stubs live in libSceAvPlayer_stubs.gen.cpp.

#include "ps4/libSceAvPlayer.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "avplayer_media.h"
#include "ps4/libkernel.h"

namespace ps4::libSceAvPlayer {

namespace media = ps4::avplayer;
using Clock = std::chrono::steady_clock;

namespace {

constexpr size_t kVideoQueue = 6;    // decoded frames held ahead
constexpr size_t kAudioQueue = 96;   // audio frames held ahead (about 2 s of 48 kHz)
constexpr uint32_t kAudioFrameSamples = 1024;  // per channel: one AAC frame
constexpr uint64_t kAudioLeadMs = 250;          // audio handed out this far ahead of playback time
constexpr uint32_t kFileChunk = 1u << 20;       // reads through the title's file callbacks

uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

// PS4RL_AVPLAYER_STEREO=1: audio of more than two channels (5.1: L R C LFE Ls Rs) is mixed down
// to stereo before titles get it.
bool stereo_only() {
    static const bool on = [] {
        const char* v = std::getenv("PS4RL_AVPLAYER_STEREO");
        return v != nullptr && *v != 0 && *v != '0';
    }();
    return on;
}
uint32_t out_channels(uint32_t channels) { return stereo_only() && channels > 2 ? 2 : channels; }
std::vector<uint8_t> mix_down(const std::vector<uint8_t>& pcm, uint32_t channels) {
    const size_t frames = pcm.size() / (2 * channels);
    std::vector<uint8_t> out(frames * 4);
    const auto* in = reinterpret_cast<const int16_t*>(pcm.data());
    auto* o = reinterpret_cast<int16_t*>(out.data());
    for (size_t i = 0; i < frames; ++i) {
        const int16_t* f = in + i * channels;
        const float c = channels > 2 ? f[2] * 0.7071f : 0.0f;
        const float ls = channels > 4 ? f[4] * 0.7071f : 0.0f, rs = channels > 5 ? f[5] * 0.7071f : 0.0f;
        o[2 * i] = static_cast<int16_t>(std::clamp((f[0] + c + ls) * 0.5f, -32768.0f, 32767.0f));
        o[2 * i + 1] = static_cast<int16_t>(std::clamp((f[1] + c + rs) * 0.5f, -32768.0f, 32767.0f));
    }
    return out;
}

// PS4RL_TRACE_AVPLAYER=1: the title's calls and the events (frequent calls: their first 3).
bool tracing() {
    static const bool on = std::getenv("PS4RL_TRACE_AVPLAYER") != nullptr;
    return on;
}
void trace(const char* fn, const void* player, const char* extra = "") {
    if (!tracing()) return;
    static std::mutex g;
    static std::map<std::string, int> seen;
    static const Clock::time_point t0 = Clock::now();
    std::lock_guard<std::mutex> l(g);
    if (++seen[fn] > 3 && extra[0] == 0) return;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
    std::fprintf(stderr, "[ps4] AvPlayer trace %6lld ms thread %u: %s(%p)%s\n", static_cast<long long>(ms),
                 static_cast<unsigned>(std::hash<std::thread::id>{}(std::this_thread::get_id()) & 0xFFFF), fn, player, extra);
}

struct AudioFrame {
    uint64_t time_ms = 0;
    std::vector<uint8_t> bytes;
};

}  // namespace

struct Player {
    InitData init{};
    std::unique_ptr<media::Source> source;
    std::vector<media::MediaStream> streams;
    std::vector<bool> enabled;

    std::mutex lock;
    std::condition_variable wake;
    std::thread worker;
    bool quit = false;
    bool decoded_all = false;  // the worker reached the end (not looping)
    std::string failure;       // the worker's error, raised on the title's next call
    std::deque<media::Sample> video;
    std::deque<AudioFrame> audio;
    std::vector<uint8_t> pcm;     // decoded audio not yet a whole frame
    double pcm_time_ms = -1.0;    // time stamp of pcm's first sample
    bool looping = false;

    bool started = false, paused = false, stopped = false, said_stop = false;
    Clock::time_point start_at{}, paused_at{};
    Clock::duration paused_for{};

    std::vector<void*> video_buffers;  // from the title's texture allocator
    size_t video_buffer_bytes = 0;
    size_t next_video_buffer = 0;
    std::deque<std::vector<uint8_t>> audio_out;  // the frames handed out (the title reads them until its next call)

    uint64_t now_ms() const {
        if (!started) return 0;
        const Clock::time_point t = paused ? paused_at : Clock::now();
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(t - start_at - paused_for).count());
    }

    // Events reach the title from the player's own thread, after the call that caused them has
    // returned, as the console's player does (Bloodborne sets up the lock its callback takes
    // only once sceAvPlayerAddSource returns). A libkernel thread, so guest code may run on it.
    std::mutex event_lock;
    std::condition_variable event_wake;
    std::deque<int32_t> events;
    bool events_quit = false;
    ps4::libkernel::ScePthread event_thread = nullptr;

    void event(int32_t id) {
        if (init.events.callback == nullptr) return;
        {
            std::lock_guard<std::mutex> g(event_lock);
            events.push_back(id);
        }
        event_wake.notify_all();
        if (event_thread == nullptr) {
            const int32_t r = ps4::libkernel::scePthreadCreate(&event_thread, nullptr, &Player::event_main, this, "SceAvPlayerEvents");
            if (r != PS4_OK) throw std::runtime_error("sceAvPlayer: creating the event thread failed (" + std::to_string(r) + ")");
        }
    }
    // The thread's System V entry forwards through guest_call like every guest-facing function
    // (no exception may reach guest frames).
    static void* PS4_SYSV_ABI event_main(void* self) {
        return ps4::guest_call<&Player::deliver_events>("SceAvPlayerEvents", self);
    }
    static void* deliver_events(void* self) {
        Player& p = *static_cast<Player*>(self);
        for (;;) {
            int32_t id;
            {
                std::unique_lock<std::mutex> g(p.event_lock);
                p.event_wake.wait(g, [&] { return p.events_quit || !p.events.empty(); });
                if (p.events.empty()) return nullptr;  // (quit, all delivered)
                id = p.events.front();
                p.events.pop_front();
            }
            trace("event", &p, (" " + std::to_string(id) + " delivered").c_str());
            p.init.events.callback(p.init.events.object, id, 0, nullptr);
            trace("event", &p, (" " + std::to_string(id) + " returned").c_str());
        }
    }
    void stop_events() {
        if (event_thread == nullptr) return;
        {
            std::lock_guard<std::mutex> g(event_lock);
            events_quit = true;
        }
        event_wake.notify_all();
        ps4::libkernel::scePthreadJoin(event_thread, nullptr);
        event_thread = nullptr;
    }

    void raise_failure() {
        if (!failure.empty()) throw std::runtime_error("sceAvPlayer: decoding failed: " + failure);
    }

    // Worker side (no guest code here): decodes ahead until the queues are full.
    void run() {
        try {
            uint64_t loop_offset = 0;
            const uint64_t duration = streams.empty() ? 0 : streams[0].duration_ms;
            for (;;) {
                {
                    std::unique_lock<std::mutex> g(lock);
                    wake.wait(g, [&] { return quit || (video.size() < kVideoQueue && audio.size() < kAudioQueue); });
                    if (quit) return;
                }
                media::Sample s;
                if (!source->read(&s)) {
                    std::lock_guard<std::mutex> g(lock);
                    if (looping && duration > 0) {
                        source->rewind();
                        loop_offset += duration;
                        continue;
                    }
                    flush_pcm(true);
                    decoded_all = true;
                    return;
                }
                s.time_ms += loop_offset;
                std::lock_guard<std::mutex> g(lock);
                if (streams[s.stream].video) {
                    video.push_back(std::move(s));
                } else {
                    add_pcm(s);
                }
            }
        } catch (const std::exception& e) {
            std::lock_guard<std::mutex> g(lock);
            failure = e.what();
            decoded_all = true;
        }
    }

    // Audio arrives in decoder-sized pieces; titles get whole AAC-sized frames.
    void add_pcm(const media::Sample& s) {
        if (pcm.empty()) pcm_time_ms = static_cast<double>(s.time_ms);
        const uint32_t channels = streams[s.stream].channels;
        if (out_channels(channels) != channels) {
            const std::vector<uint8_t> two = mix_down(s.bytes, channels);
            pcm.insert(pcm.end(), two.begin(), two.end());
        } else {
            pcm.insert(pcm.end(), s.bytes.begin(), s.bytes.end());
        }
        flush_pcm(false);
    }
    void flush_pcm(bool all) {
        const media::MediaStream* a = audio_stream();
        if (a == nullptr) return;
        const size_t frame = static_cast<size_t>(kAudioFrameSamples) * out_channels(a->channels) * 2;
        while (pcm.size() >= frame || (all && !pcm.empty())) {
            AudioFrame f;
            f.time_ms = static_cast<uint64_t>(pcm_time_ms < 0 ? 0 : pcm_time_ms);
            const size_t n = std::min(frame, pcm.size());
            f.bytes.assign(pcm.begin(), pcm.begin() + static_cast<std::ptrdiff_t>(n));
            f.bytes.resize(frame, 0);  // (the last one padded with silence)
            pcm.erase(pcm.begin(), pcm.begin() + static_cast<std::ptrdiff_t>(n));
            pcm_time_ms += 1000.0 * kAudioFrameSamples / a->sample_rate;
            audio.push_back(std::move(f));
        }
    }
    const media::MediaStream* audio_stream() const {
        for (size_t i = 0; i < streams.size(); ++i) {
            if (!streams[i].video && enabled[i]) return &streams[i];
        }
        return nullptr;
    }

    void stop_worker() {
        {
            std::lock_guard<std::mutex> g(lock);
            quit = true;
        }
        wake.notify_all();
        if (worker.joinable()) worker.join();
    }
};

namespace {

Player& player_of(const char* fn, Player* p) {
    if (p == nullptr) throw std::invalid_argument(std::string(fn) + ": null player");
    return *p;
}

Player& with_source(const char* fn, Player* p) {
    Player& pl = player_of(fn, p);
    if (pl.source == nullptr) throw std::runtime_error(std::string(fn) + ": no source added yet");
    return pl;
}

// Reads the whole movie through the title's own file callbacks.
std::vector<uint8_t> read_through_callbacks(const FileReplacement& f, const char* path) {
    if (f.size == nullptr || f.read_offset == nullptr || f.close == nullptr) {
        throw std::invalid_argument("sceAvPlayerAddSource: file callbacks without size / readOffset / close");
    }
    const int32_t opened = f.open(f.object, path);
    if (opened < 0) {
        throw std::runtime_error("sceAvPlayerAddSource: the title's open callback refused '" + std::string(path) + "' (" +
                                 std::to_string(opened) + ")");
    }
    const uint64_t size = f.size(f.object);
    if (size == 0 || size > (1ull << 32)) throw std::runtime_error("sceAvPlayerAddSource: a movie of " + std::to_string(size) + " bytes");
    std::vector<uint8_t> bytes(size);
    for (uint64_t at = 0; at < size;) {
        const uint32_t want = static_cast<uint32_t>(std::min<uint64_t>(kFileChunk, size - at));
        const int32_t got = f.read_offset(f.object, bytes.data() + at, at, want);
        if (got <= 0) throw std::runtime_error("sceAvPlayerAddSource: the title's read callback returned " + std::to_string(got));
        at += static_cast<uint64_t>(got);
    }
    f.close(f.object);
    return bytes;
}

}  // namespace

Player* sceAvPlayerInit(const InitData* init) {
    if (init == nullptr) throw std::invalid_argument("sceAvPlayerInit: null init data");
    if (init->memory.allocate_texture == nullptr && init->memory.allocate == nullptr) {
        throw std::invalid_argument("sceAvPlayerInit: no memory allocator");
    }
    auto p = std::make_unique<Player>();
    p->init = *init;
    trace("sceAvPlayerInit", p.get(), (" auto_start " + std::to_string(init->auto_start) + " buffers " + std::to_string(init->video_frame_buffers) + (init->file.open ? " file callbacks" : "") + (init->events.callback ? " events" : "")).c_str());
    return p.release();
}

int32_t sceAvPlayerPostInit(Player* player, const PostInitData* data) {
    trace("sceAvPlayerPostInit", player);
    player_of("sceAvPlayerPostInit", player);
    if (data == nullptr) throw std::invalid_argument("sceAvPlayerPostInit: null data");
    return PS4_OK;  // the host decoder needs none of its settings
}

int32_t sceAvPlayerAddSource(Player* player, const char* path) {
    trace("sceAvPlayerAddSource", player);
    Player& p = player_of("sceAvPlayerAddSource", player);
    if (path == nullptr) throw std::invalid_argument("sceAvPlayerAddSource: null path");
    if (p.source != nullptr) throw std::runtime_error("sceAvPlayerAddSource: a second source (play lists) is not modelled yet");
    if (p.init.file.open != nullptr) {
        p.source = media::open_memory(read_through_callbacks(p.init.file, path));
    } else {
        p.source = media::open_file(ps4::libkernel::translate_path(path));
    }
    p.streams = p.source->streams();
    p.enabled.assign(p.streams.size(), false);
    std::string kinds;
    for (const media::MediaStream& s : p.streams) {
        kinds += s.video ? " video " + std::to_string(s.width) + "x" + std::to_string(s.height)
                         : " audio " + std::to_string(s.channels) + "ch " + std::to_string(s.sample_rate) + "Hz";
        kinds += ";";
    }
    std::fprintf(stderr, "[ps4] AvPlayer: %s: %zu streams, %llu ms:%s\n", path, p.streams.size(),
                 static_cast<unsigned long long>(p.streams.empty() ? 0 : p.streams[0].duration_ms), kinds.c_str());
    p.event(kStateReady);
    if (p.init.auto_start) sceAvPlayerStart(player);
    return PS4_OK;
}

int32_t sceAvPlayerStreamCount(Player* player) {
    trace("sceAvPlayerStreamCount", player);
    return static_cast<int32_t>(with_source("sceAvPlayerStreamCount", player).streams.size());
}

int32_t sceAvPlayerGetStreamInfo(Player* player, uint32_t stream, StreamInfo* info) {
    trace("sceAvPlayerGetStreamInfo", player);
    Player& p = with_source("sceAvPlayerGetStreamInfo", player);
    if (info == nullptr) throw std::invalid_argument("sceAvPlayerGetStreamInfo: null info");
    if (stream >= p.streams.size()) throw std::invalid_argument("sceAvPlayerGetStreamInfo: no stream " + std::to_string(stream));
    const media::MediaStream& s = p.streams[stream];
    *info = StreamInfo{};
    info->type = s.video ? kStreamVideo : kStreamAudio;
    if (s.video) {
        info->details.video.width = s.width;
        info->details.video.height = s.height;
        info->details.video.aspect_ratio = s.aspect_ratio;
    } else {
        info->details.audio.channels = static_cast<uint16_t>(out_channels(s.channels));
        info->details.audio.sample_rate = s.sample_rate;
        info->details.audio.size = kAudioFrameSamples * out_channels(s.channels) * 2;
    }
    info->duration_ms = s.duration_ms;
    return PS4_OK;
}

int32_t sceAvPlayerEnableStream(Player* player, uint32_t stream) {
    trace("sceAvPlayerEnableStream", player, (" stream " + std::to_string(stream)).c_str());
    Player& p = with_source("sceAvPlayerEnableStream", player);
    if (stream >= p.streams.size()) throw std::invalid_argument("sceAvPlayerEnableStream: no stream " + std::to_string(stream));
    if (p.started) throw std::runtime_error("sceAvPlayerEnableStream: enabling a stream while playing is not modelled yet");
    p.source->select(stream, true);
    p.enabled[stream] = true;
    return PS4_OK;
}

int32_t sceAvPlayerStart(Player* player) {
    trace("sceAvPlayerStart", player);
    Player& p = with_source("sceAvPlayerStart", player);
    if (p.started) return PS4_OK;
    if (std::find(p.enabled.begin(), p.enabled.end(), true) == p.enabled.end()) {
        // Nothing chosen: the first video and the first audio stream.
        bool video = false, audio = false;
        for (size_t i = 0; i < p.streams.size(); ++i) {
            bool& taken = p.streams[i].video ? video : audio;
            if (taken) continue;
            taken = true;
            p.source->select(static_cast<uint32_t>(i), true);
            p.enabled[i] = true;
        }
    }
    p.started = true;
    p.start_at = Clock::now();
    p.worker = std::thread([&p] { p.run(); });
    p.event(kStatePlay);
    return PS4_OK;
}

int32_t sceAvPlayerStop(Player* player) {
    trace("sceAvPlayerStop", player);
    Player& p = player_of("sceAvPlayerStop", player);
    if (p.stopped) return PS4_OK;
    p.stop_worker();
    p.stopped = true;
    p.said_stop = true;
    p.event(kStateStop);
    return PS4_OK;
}

int32_t sceAvPlayerPause(Player* player) {
    trace("sceAvPlayerPause", player);
    Player& p = with_source("sceAvPlayerPause", player);
    if (!p.started || p.paused) return PS4_OK;
    p.paused = true;
    p.paused_at = Clock::now();
    p.event(kStatePause);
    return PS4_OK;
}

int32_t sceAvPlayerResume(Player* player) {
    trace("sceAvPlayerResume", player);
    Player& p = with_source("sceAvPlayerResume", player);
    if (!p.paused) return PS4_OK;
    p.paused_for += Clock::now() - p.paused_at;
    p.paused = false;
    p.event(kStatePlay);
    return PS4_OK;
}

int32_t sceAvPlayerSetLooping(Player* player, bool loop) {
    trace("sceAvPlayerSetLooping", player);
    Player& p = player_of("sceAvPlayerSetLooping", player);
    std::lock_guard<std::mutex> g(p.lock);
    p.looping = loop;
    return PS4_OK;
}

bool sceAvPlayerIsActive(Player* player) {
    trace("sceAvPlayerIsActive", player);
    Player& p = player_of("sceAvPlayerIsActive", player);
    if (p.source == nullptr || p.stopped) return false;
    bool done;
    {
        std::lock_guard<std::mutex> g(p.lock);
        p.raise_failure();
        done = p.decoded_all && p.video.empty() && p.audio.empty();
    }
    if (!done) return true;
    if (!p.said_stop) {  // the end: once, from the title's own thread
        p.said_stop = true;
        p.event(kStateStop);
    }
    return false;
}

uint64_t sceAvPlayerCurrentTime(Player* player) { return player_of("sceAvPlayerCurrentTime", player).now_ms(); }

bool sceAvPlayerGetVideoDataEx(Player* player, FrameInfoEx* frame) {
    trace("sceAvPlayerGetVideoDataEx", player);
    Player& p = player_of("sceAvPlayerGetVideoDataEx", player);
    if (frame == nullptr) throw std::invalid_argument("sceAvPlayerGetVideoDataEx: null frame");
    if (!p.started || p.paused || p.stopped) return false;
    media::Sample s;
    {
        std::lock_guard<std::mutex> g(p.lock);
        p.raise_failure();
        const uint64_t now = p.now_ms();
        if (p.video.empty() || p.video.front().time_ms > now) return false;
        // Behind: the latest frame that is due; the older ones are dropped.
        while (p.video.size() > 1 && p.video[1].time_ms <= now) p.video.pop_front();
        s = std::move(p.video.front());
        p.video.pop_front();
    }
    p.wake.notify_all();
    const uint32_t pitch = align_up(s.width, 64), height = align_up(s.height, 16);
    const size_t bytes = static_cast<size_t>(pitch) * height * 3 / 2;
    if (bytes != p.video_buffer_bytes) {
        const Deallocate release = p.init.memory.allocate_texture != nullptr ? p.init.memory.deallocate_texture : p.init.memory.deallocate;
        for (void* b : p.video_buffers) {
            if (release != nullptr) release(p.init.memory.object, b);
        }
        p.video_buffers.clear();
        const Allocate get = p.init.memory.allocate_texture != nullptr ? p.init.memory.allocate_texture : p.init.memory.allocate;
        const int32_t n = std::max(p.init.video_frame_buffers, 2);
        for (int32_t i = 0; i < n; ++i) {
            void* b = get(p.init.memory.object, 256, static_cast<uint32_t>(bytes));
            if (b == nullptr) throw std::runtime_error("sceAvPlayerGetVideoDataEx: the title's allocator gave no memory for a frame");
            p.video_buffers.push_back(b);
            char where[96];
            std::snprintf(where, sizeof where, " frame buffer %p .. +0x%zx", b, bytes);
            trace("allocate", player, where);
        }
        p.video_buffer_bytes = bytes;
    }
    uint8_t* out = static_cast<uint8_t*>(p.video_buffers[p.next_video_buffer]);
    p.next_video_buffer = (p.next_video_buffer + 1) % p.video_buffers.size();
    // Luma rows, then the chroma rows; rows below the picture repeat its last row.
    const uint32_t copy = std::min(pitch, s.pitch);
    for (uint32_t r = 0; r < height; ++r) {
        const uint32_t from = std::min(r, s.height - 1);
        std::memcpy(out + static_cast<size_t>(r) * pitch, s.bytes.data() + static_cast<size_t>(from) * s.pitch, copy);
    }
    const uint8_t* chroma = s.bytes.data() + static_cast<size_t>(s.pitch) * s.rows;
    uint8_t* chroma_out = out + static_cast<size_t>(pitch) * height;
    for (uint32_t r = 0; r < height / 2; ++r) {
        const uint32_t from = std::min(r, s.height / 2 - 1);
        std::memcpy(chroma_out + static_cast<size_t>(r) * pitch, chroma + static_cast<size_t>(from) * s.pitch, copy);
    }
    const media::MediaStream& m = p.streams[s.stream];
    *frame = FrameInfoEx{};
    frame->data = out;
    frame->time_stamp_ms = s.time_ms;
    VideoDetailsEx& v = frame->details.video;
    v.width = s.width;
    v.height = height;
    v.aspect_ratio = m.aspect_ratio;
    v.frame_rate = m.frame_rate;
    v.crop_bottom = height - s.height;
    v.pitch = pitch;
    v.luma_bit_depth = 8;
    v.chroma_bit_depth = 8;
    return true;
}

bool sceAvPlayerGetAudioData(Player* player, FrameInfo* frame) {
    trace("sceAvPlayerGetAudioData", player);
    Player& p = player_of("sceAvPlayerGetAudioData", player);
    if (frame == nullptr) throw std::invalid_argument("sceAvPlayerGetAudioData: null frame");
    if (!p.started || p.paused || p.stopped) return false;
    AudioFrame f;
    {
        std::lock_guard<std::mutex> g(p.lock);
        p.raise_failure();
        if (p.audio.empty() || p.audio.front().time_ms > p.now_ms() + kAudioLeadMs) return false;
        f = std::move(p.audio.front());
        p.audio.pop_front();
    }
    p.wake.notify_all();
    const media::MediaStream* a = p.audio_stream();
    p.audio_out.push_back(std::move(f.bytes));
    if (p.audio_out.size() > 4) p.audio_out.pop_front();
    *frame = FrameInfo{};
    frame->data = p.audio_out.back().data();
    frame->time_stamp_ms = f.time_ms;
    frame->details.audio.channels = static_cast<uint16_t>(out_channels(a->channels));
    frame->details.audio.sample_rate = a->sample_rate;
    frame->details.audio.size = static_cast<uint32_t>(p.audio_out.back().size());
    return true;
}

int32_t sceAvPlayerClose(Player* player) {
    trace("sceAvPlayerClose", player);
    Player& p = player_of("sceAvPlayerClose", player);
    p.stop_worker();
    p.stop_events();  // (delivers what is queued first)
    const Deallocate release = p.init.memory.allocate_texture != nullptr ? p.init.memory.deallocate_texture : p.init.memory.deallocate;
    for (void* b : p.video_buffers) {
        if (release != nullptr) release(p.init.memory.object, b);
    }
    delete player;
    return PS4_OK;
}

}  // namespace ps4::libSceAvPlayer

// ---- Guest entry points -------------------------------------------------------
namespace av = ps4::libSceAvPlayer;

extern "C" {

PS4_API av::Player* PS4_SYSV_ABI sceAvPlayerInit(const av::InitData* init) {
    return ps4::guest_call<&av::sceAvPlayerInit>("sceAvPlayerInit", init);
}
PS4_API int32_t PS4_SYSV_ABI sceAvPlayerPostInit(av::Player* player, const av::PostInitData* data) {
    return ps4::guest_call<&av::sceAvPlayerPostInit>("sceAvPlayerPostInit", player, data);
}
PS4_API int32_t PS4_SYSV_ABI sceAvPlayerAddSource(av::Player* player, const char* path) {
    return ps4::guest_call<&av::sceAvPlayerAddSource>("sceAvPlayerAddSource", player, path);
}
PS4_API int32_t PS4_SYSV_ABI sceAvPlayerStreamCount(av::Player* player) {
    return ps4::guest_call<&av::sceAvPlayerStreamCount>("sceAvPlayerStreamCount", player);
}
PS4_API int32_t PS4_SYSV_ABI sceAvPlayerGetStreamInfo(av::Player* player, uint32_t stream, av::StreamInfo* info) {
    return ps4::guest_call<&av::sceAvPlayerGetStreamInfo>("sceAvPlayerGetStreamInfo", player, stream, info);
}
PS4_API int32_t PS4_SYSV_ABI sceAvPlayerEnableStream(av::Player* player, uint32_t stream) {
    return ps4::guest_call<&av::sceAvPlayerEnableStream>("sceAvPlayerEnableStream", player, stream);
}
PS4_API int32_t PS4_SYSV_ABI sceAvPlayerStart(av::Player* player) {
    return ps4::guest_call<&av::sceAvPlayerStart>("sceAvPlayerStart", player);
}
PS4_API int32_t PS4_SYSV_ABI sceAvPlayerStop(av::Player* player) {
    return ps4::guest_call<&av::sceAvPlayerStop>("sceAvPlayerStop", player);
}
PS4_API int32_t PS4_SYSV_ABI sceAvPlayerPause(av::Player* player) {
    return ps4::guest_call<&av::sceAvPlayerPause>("sceAvPlayerPause", player);
}
PS4_API int32_t PS4_SYSV_ABI sceAvPlayerResume(av::Player* player) {
    return ps4::guest_call<&av::sceAvPlayerResume>("sceAvPlayerResume", player);
}
PS4_API int32_t PS4_SYSV_ABI sceAvPlayerSetLooping(av::Player* player, bool loop) {
    return ps4::guest_call<&av::sceAvPlayerSetLooping>("sceAvPlayerSetLooping", player, loop);
}
PS4_API bool PS4_SYSV_ABI sceAvPlayerIsActive(av::Player* player) {
    return ps4::guest_call<&av::sceAvPlayerIsActive>("sceAvPlayerIsActive", player);
}
PS4_API uint64_t PS4_SYSV_ABI sceAvPlayerCurrentTime(av::Player* player) {
    return ps4::guest_call<&av::sceAvPlayerCurrentTime>("sceAvPlayerCurrentTime", player);
}
PS4_API bool PS4_SYSV_ABI sceAvPlayerGetVideoDataEx(av::Player* player, av::FrameInfoEx* frame) {
    return ps4::guest_call<&av::sceAvPlayerGetVideoDataEx>("sceAvPlayerGetVideoDataEx", player, frame);
}
PS4_API bool PS4_SYSV_ABI sceAvPlayerGetAudioData(av::Player* player, av::FrameInfo* frame) {
    return ps4::guest_call<&av::sceAvPlayerGetAudioData>("sceAvPlayerGetAudioData", player, frame);
}
PS4_API int32_t PS4_SYSV_ABI sceAvPlayerClose(av::Player* player) {
    return ps4::guest_call<&av::sceAvPlayerClose>("sceAvPlayerClose", player);
}

PS4_REGISTER_NID("aS66RI0gGgo", "sceAvPlayerInit", sceAvPlayerInit);
PS4_REGISTER_NID("HD1YKVU26-M", "sceAvPlayerPostInit", sceAvPlayerPostInit);
PS4_REGISTER_NID("KMcEa+rHsIo", "sceAvPlayerAddSource", sceAvPlayerAddSource);
PS4_REGISTER_NID("hdTyRzCXQeQ", "sceAvPlayerStreamCount", sceAvPlayerStreamCount);
PS4_REGISTER_NID("d8FcbzfAdQw", "sceAvPlayerGetStreamInfo", sceAvPlayerGetStreamInfo);
PS4_REGISTER_NID("ODJK2sn9w4A", "sceAvPlayerEnableStream", sceAvPlayerEnableStream);
PS4_REGISTER_NID("ET4Gr-Uu07s", "sceAvPlayerStart", sceAvPlayerStart);
PS4_REGISTER_NID("ZC17w3vB5Lo", "sceAvPlayerStop", sceAvPlayerStop);
PS4_REGISTER_NID("9y5v+fGN4Wk", "sceAvPlayerPause", sceAvPlayerPause);
PS4_REGISTER_NID("w5moABNwnRY", "sceAvPlayerResume", sceAvPlayerResume);
PS4_REGISTER_NID("OVths0xGfho", "sceAvPlayerSetLooping", sceAvPlayerSetLooping);
PS4_REGISTER_NID("UbQoYawOsfY", "sceAvPlayerIsActive", sceAvPlayerIsActive);
PS4_REGISTER_NID("wwM99gjFf1Y", "sceAvPlayerCurrentTime", sceAvPlayerCurrentTime);
PS4_REGISTER_NID("JdksQu8pNdQ", "sceAvPlayerGetVideoDataEx", sceAvPlayerGetVideoDataEx);
PS4_REGISTER_NID("Wnp1OVcrZgk", "sceAvPlayerGetAudioData", sceAvPlayerGetAudioData);
PS4_REGISTER_NID("NkJwDzKmIlw", "sceAvPlayerClose", sceAvPlayerClose);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceAvPlayer)
