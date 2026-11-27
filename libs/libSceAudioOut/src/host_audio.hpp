#pragma once
// The host audio device: a stereo 48 kHz float stream that pulls mixed frames from a callback.
//
// On Windows it is a WASAPI shared-mode stream on the default output device (Windows converts
// to the device's own format). Without a device, or with PS4RL_HEADLESS=1, a clock consumes
// frames at the same rate so titles that pace themselves on audio keep running.
//
// The device's buffer is the cushion between the title and the hardware: frames move into it
// as soon as the title queues them (wake), and only as many as are queued - it is never padded
// with silence while the title is merely a little late. The title is held back once the buffer
// is full, which paces it at the real rate.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace ps4::audioout {

inline constexpr uint32_t kHostRate = 48000;
inline constexpr uint32_t kHostChannels = 2;

class HostAudio {
public:
    /// Fills `frames` interleaved stereo frames. Called on the audio thread.
    using Pull = std::function<void(float* out, uint32_t frames)>;
    /// Frames that can be pulled now without a gap in them. Called on the audio thread.
    using Available = std::function<uint32_t()>;

    HostAudio(Pull pull, Available available);
    ~HostAudio();
    HostAudio(const HostAudio&) = delete;
    HostAudio& operator=(const HostAudio&) = delete;

    /// "WASAPI: <device>" or "clock (no audio device: <why>)" — what drives playback.
    std::string backend() const;
    /// Frames were queued: the device takes them now instead of at its next period.
    void wake();
    /// Times the device ran out of frames while playing (the title fell behind, or stopped).
    uint64_t dry_runs() const { return dry_runs_; }

private:
    void run_clock();
    using Announce = std::function<void(std::string)>;
    void run_wasapi(const Announce& announce);

    Pull pull_;
    Available available_;
    std::mutex wake_lock_;
    void* wake_event_ = nullptr;  // (a HANDLE while the WASAPI stream runs)
    std::atomic<uint64_t> dry_runs_{0};
    std::atomic<bool> stop_{false};
    std::string backend_;
    std::thread thread_;
};

}  // namespace ps4::audioout
