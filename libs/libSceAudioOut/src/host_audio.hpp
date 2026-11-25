#pragma once
// The host audio device: a stereo 48 kHz float stream that pulls mixed frames from a callback.
//
// On Windows it is a WASAPI shared-mode stream on the default output device (Windows converts
// to the device's own format). Without a device, or with PS4RL_HEADLESS=1, a clock consumes
// frames at the same rate so titles that pace themselves on audio keep running.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>

namespace ps4::audioout {

inline constexpr uint32_t kHostRate = 48000;
inline constexpr uint32_t kHostChannels = 2;

class HostAudio {
public:
    /// Fills `frames` interleaved stereo frames. Called on the audio thread.
    using Pull = std::function<void(float* out, uint32_t frames)>;

    explicit HostAudio(Pull pull);
    ~HostAudio();
    HostAudio(const HostAudio&) = delete;
    HostAudio& operator=(const HostAudio&) = delete;

    /// "WASAPI: <device>" or "clock (no audio device: <why>)" — what drives playback.
    std::string backend() const;

private:
    void run_clock();
    using Announce = std::function<void(std::string)>;
    void run_wasapi(const Announce& announce);

    Pull pull_;
    std::atomic<bool> stop_{false};
    std::string backend_;
    std::thread thread_;
};

}  // namespace ps4::audioout
