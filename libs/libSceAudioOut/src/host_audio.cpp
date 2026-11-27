// Host audio device (see host_audio.hpp).

#include "host_audio.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
// windows.h first
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#endif

namespace ps4::audioout {
namespace {

bool headless() {
    const char* v = std::getenv("PS4RL_HEADLESS");
    return v != nullptr && *v != '\0' && std::strcmp(v, "0") != 0;
}

// PS4RL_MUTE_AUDIO=1: the device plays silence (its timing unchanged), for unattended runs.
bool muted() {
    const char* v = std::getenv("PS4RL_MUTE_AUDIO");
    return v != nullptr && *v != '\0' && std::strcmp(v, "0") != 0;
}

// PS4RL_DUMP_AUDIO=<file>: the frames handed to the device, as they are before muting: raw
// 48 kHz stereo 32-bit floats, to look for gaps and clicks without listening.
std::FILE* dump_file() {
    static std::FILE* f = [] {
        const char* v = std::getenv("PS4RL_DUMP_AUDIO");
        return v != nullptr && *v != '\0' ? std::fopen(v, "wb") : nullptr;
    }();
    return f;
}

void played(float* data, uint32_t frames) {
    if (std::FILE* f = dump_file()) {
        std::fwrite(data, sizeof(float) * ps4::audioout::kHostChannels, frames, f);
        std::fflush(f);
    }
    if (muted()) std::memset(data, 0, sizeof(float) * ps4::audioout::kHostChannels * frames);
}

}  // namespace

HostAudio::HostAudio(Pull pull, Available available) : pull_(std::move(pull)), available_(std::move(available)) {
    std::mutex ready_lock;
    std::condition_variable ready_cv;
    bool ready = false;
    auto announce = [&](std::string backend) {
        const std::lock_guard<std::mutex> guard(ready_lock);
        backend_ = std::move(backend);
        ready = true;
        ready_cv.notify_all();
    };
    thread_ = std::thread([this, &announce] {
#if defined(_WIN32)
        if (!headless()) {
            try {
                run_wasapi(announce);
                if (!stop_) {
                    std::fprintf(stderr, "[ps4] audio: the output device went away; pacing audio with a clock\n");
                    run_clock();
                }
                return;
            } catch (const std::exception& e) {
                if (!stop_) {
                    std::fprintf(stderr, "[ps4] audio: no WASAPI output (%s); pacing audio with a clock\n", e.what());
                    announce(std::string("clock (no audio device: ") + e.what() + ")");
                    run_clock();
                }
                return;
            }
        }
#endif
        announce("clock (headless)");
        run_clock();
    });
    std::unique_lock<std::mutex> guard(ready_lock);
    ready_cv.wait(guard, [&] { return ready; });
}

HostAudio::~HostAudio() {
    stop_ = true;
    thread_.join();
}

std::string HostAudio::backend() const { return backend_; }

void HostAudio::wake() {
#if defined(_WIN32)
    const std::lock_guard<std::mutex> guard(wake_lock_);
    if (wake_event_ != nullptr) SetEvent(static_cast<HANDLE>(wake_event_));
#endif
}

void HostAudio::run_clock() {
    using clock = std::chrono::steady_clock;
    std::vector<float> buf;
    const auto start = clock::now();
    uint64_t played = 0;
    while (!stop_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(clock::now() - start).count();
        const uint64_t due = static_cast<uint64_t>(elapsed) * kHostRate / 1000000;
        if (due <= played) continue;
        const auto frames = static_cast<uint32_t>(due - played);
        buf.resize(static_cast<std::size_t>(frames) * kHostChannels);
        pull_(buf.data(), frames);
        played = due;
    }
}

#if defined(_WIN32)
namespace {
// KSDATAFORMAT_SUBTYPE_IEEE_FLOAT (Windows SDK constant; MinGW import libraries lack it).
constexpr GUID kSubtypeIeeeFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

template <typename T>
struct ComPtr {
    T* p = nullptr;
    ~ComPtr() {
        if (p != nullptr) p->Release();
    }
    T** out() { return &p; }
    T* operator->() const { return p; }
};
void check(HRESULT hr, const char* what) {
    if (FAILED(hr)) {
        char buf[96];
        std::snprintf(buf, sizeof buf, "%s failed (HRESULT 0x%08lx)", what, static_cast<unsigned long>(hr));
        throw std::runtime_error(buf);
    }
}
}  // namespace

void HostAudio::run_wasapi(const Announce& announce) {
    check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "CoInitializeEx");
    struct Uninit {
        ~Uninit() { CoUninitialize(); }
    } uninit;

    ComPtr<IMMDeviceEnumerator> enumerator;
    check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                           reinterpret_cast<void**>(enumerator.out())),
          "creating the device enumerator");
    ComPtr<IMMDevice> device;
    check(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.out()), "finding the default output device");
    ComPtr<IAudioClient> client;
    check(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.out())),
          "activating the audio client");

    WAVEFORMATEXTENSIBLE fmt{};
    fmt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    fmt.Format.nChannels = kHostChannels;
    fmt.Format.nSamplesPerSec = kHostRate;
    fmt.Format.wBitsPerSample = 32;
    fmt.Format.nBlockAlign = kHostChannels * 4;
    fmt.Format.nAvgBytesPerSec = kHostRate * fmt.Format.nBlockAlign;
    fmt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    fmt.Samples.wValidBitsPerSample = 32;
    fmt.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    fmt.SubFormat = kSubtypeIeeeFloat;
    constexpr REFERENCE_TIME kBuffer100ns = 600000;  // 60 ms device buffer: the cushion (see the header)
    check(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                             AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                 AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                             kBuffer100ns, 0, &fmt.Format, nullptr),
          "opening a 48 kHz stereo float stream");
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (event == nullptr) throw std::runtime_error("CreateEvent failed");
    struct CloseEvent {
        HANDLE h;
        ~CloseEvent() { CloseHandle(h); }
    } close_event{event};
    check(client->SetEventHandle(event), "SetEventHandle");
    UINT32 buffer_frames = 0;
    check(client->GetBufferSize(&buffer_frames), "GetBufferSize");
    ComPtr<IAudioRenderClient> render;
    check(client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(render.out())), "GetService");
    check(client->Start(), "starting the stream");

    // Frames arriving wake the loop as well as the device's own period.
    HANDLE queued = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (queued == nullptr) throw std::runtime_error("CreateEvent failed");
    {
        const std::lock_guard<std::mutex> guard(wake_lock_);
        wake_event_ = queued;
    }
    struct CloseQueued {
        HostAudio* self;
        HANDLE h;
        ~CloseQueued() {
            const std::lock_guard<std::mutex> guard(self->wake_lock_);
            self->wake_event_ = nullptr;
            CloseHandle(h);
        }
    } close_queued{this, queued};

    announce("WASAPI: default output device");
    bool playing = false;  // frames were written since the buffer last ran dry
    while (!stop_) {
        const HANDLE events[2] = {event, queued};
        WaitForMultipleObjects(2, events, FALSE, 100);
        UINT32 padding = 0;
        if (FAILED(client->GetCurrentPadding(&padding))) break;  // device removed: stop playing
        const UINT32 frames = std::min<UINT32>(buffer_frames - padding, available_());
        if (frames == 0) {
            if (padding == 0 && playing) {  // the device has nothing left: it plays silence
                playing = false;
                const uint64_t n = ++dry_runs_;
                if ((n & (n - 1)) == 0) {  // 1, 2, 4, ...: said, but not for every one
                    std::fprintf(stderr, "[ps4] audio: the output ran dry %llu time(s) (the title fell behind or stopped)\n",
                                 static_cast<unsigned long long>(n));
                }
            }
            continue;
        }
        BYTE* data = nullptr;
        if (FAILED(render->GetBuffer(frames, &data))) break;
        pull_(reinterpret_cast<float*>(data), frames);
        played(reinterpret_cast<float*>(data), frames);
        render->ReleaseBuffer(frames, 0);
        playing = true;
    }
    client->Stop();
}
#else
void HostAudio::run_wasapi(const Announce&) { throw std::runtime_error("WASAPI is Windows-only"); }
#endif

}  // namespace ps4::audioout
