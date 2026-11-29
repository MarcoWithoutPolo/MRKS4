// libSceAudioOut: hand-written functions. Generated stubs live in libSceAudioOut_stubs.gen.cpp.
//
// Ports queue PCM from the title; one mixer pulls every port, mixes them down to stereo and
// feeds the host device (host_audio.cpp). sceAudioOutOutput blocks until the buffer passed
// before it has gone to the device, whose buffer fills up when the title runs ahead: so a
// title pacing itself on audio runs at the real rate. The device takes frames as they are
// queued and only what is queued (mixable_frames), never padding a late buffer with silence.

#include "ps4/libSceAudioOut.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "host_audio.hpp"
#include "ps4/libSceUserService.h"

namespace {

namespace ao = ps4::libSceAudioOut;

struct Port {
    int32_t type = 0;
    uint32_t length = 0;  // samples per channel in one output
    uint32_t format = 0;
    uint32_t channels = 0;
    std::array<float, 8> gain{1, 1, 1, 1, 1, 1, 1, 1};
    std::deque<float> queue;  // interleaved stereo frames waiting to be played
    uint64_t played_frames = 0;
    bool streamed = false;  // has queued frames
    std::chrono::steady_clock::time_point last_queued;
};

std::atomic<bool> g_initialized{false};
std::mutex g_lock;
std::condition_variable g_played;  // a port's queue shrank
std::map<int32_t, std::unique_ptr<Port>> g_ports;
int32_t g_next_handle = 1;
std::unique_ptr<ps4::audioout::HostAudio> g_device;  // exists while a port is open

uint32_t channels_of(uint32_t format) {
    switch (format) {
        case ao::kFormatS16Mono:
        case ao::kFormatFloatMono: return 1;
        case ao::kFormatS16Stereo:
        case ao::kFormatFloatStereo: return 2;
        case ao::kFormatS16_8ch:
        case ao::kFormatFloat8ch:
        case ao::kFormatS16_8chStd:
        case ao::kFormatFloat8chStd: return 8;
        default: return 0;
    }
}

bool is_float(uint32_t format) {
    return format == ao::kFormatFloatMono || format == ao::kFormatFloatStereo || format == ao::kFormatFloat8ch ||
           format == ao::kFormatFloat8chStd;
}

/// Converts one output of `port` to stereo frames and queues them. Called with g_lock held.
void queue_samples(Port& port, const void* samples) {
    const uint32_t ch = port.channels;
    float in[8];
    constexpr float kHalfPower = 0.70710678f;
    for (uint32_t i = 0; i < port.length; ++i) {
        for (uint32_t c = 0; c < ch; ++c) {
            const std::size_t k = static_cast<std::size_t>(i) * ch + c;
            const float v = is_float(port.format) ? static_cast<const float*>(samples)[k]
                                                  : static_cast<const int16_t*>(samples)[k] / 32768.0f;
            in[c] = v * port.gain[c];
        }
        float l = 0, r = 0;
        if (ch == 1) {
            l = r = in[0];
        } else if (ch == 2) {
            l = in[0];
            r = in[1];
        } else {
            // 8 channels: FL FR C LFE, then the side and back pairs (their order differs between
            // the _STD and plain layouts, but both pairs fold into the same side). LFE is dropped.
            l = in[0] + kHalfPower * (in[2] + in[4] + in[6]);
            r = in[1] + kHalfPower * (in[2] + in[5] + in[7]);
        }
        port.queue.push_back(l);
        port.queue.push_back(r);
    }
    port.streamed = true;
    port.last_queued = std::chrono::steady_clock::now();
}

/// What the device may take now (mixable_frames of the ports). Runs on the device thread.
uint32_t available() {
    const std::lock_guard<std::mutex> guard(g_lock);
    const auto now = std::chrono::steady_clock::now();
    std::vector<ao::PortFill> fills;
    fills.reserve(g_ports.size());
    for (const auto& [handle, port] : g_ports) {
        const int64_t idle = port->streamed ? std::chrono::duration_cast<std::chrono::milliseconds>(now - port->last_queued).count()
                                            : int64_t{1} << 40;
        fills.push_back({static_cast<uint32_t>(port->queue.size() / 2), idle});
    }
    return ao::mixable_frames(fills.data(), fills.size());
}

/// Mixer: sums every port into `out` (frames of stereo), clamped. Runs on the device thread.
void pull(float* out, uint32_t frames) {
    std::fill(out, out + static_cast<std::size_t>(frames) * 2, 0.0f);
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        for (auto& [handle, port] : g_ports) {
            const std::size_t n = std::min<std::size_t>(port->queue.size(), static_cast<std::size_t>(frames) * 2);
            for (std::size_t k = 0; k < n; ++k) out[k] += port->queue[k];
            port->queue.erase(port->queue.begin(), port->queue.begin() + static_cast<std::ptrdiff_t>(n));
            port->played_frames += n / 2;  // underflow plays silence
        }
    }
    for (std::size_t k = 0; k < static_cast<std::size_t>(frames) * 2; ++k) out[k] = std::clamp(out[k], -1.0f, 1.0f);
    g_played.notify_all();
}

Port* find(int32_t handle) {
    const auto it = g_ports.find(handle);
    return it == g_ports.end() ? nullptr : it->second.get();
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceAudioOut {

int32_t sceAudioOutInit() {
    if (g_initialized.exchange(true)) return kErrorAlreadyInit;
    return PS4_OK;
}

bool is_initialized() { return g_initialized; }

uint32_t mixable_frames(const PortFill* ports, std::size_t count) {
    uint32_t streaming = UINT32_MAX, most = 0;
    for (std::size_t i = 0; i < count; ++i) {
        most = std::max(most, ports[i].queued_frames);
        if (ports[i].idle_ms < kActiveMs) streaming = std::min(streaming, ports[i].queued_frames);
    }
    return streaming != UINT32_MAX ? streaming : most;
}

int32_t sceAudioOutOpen(int32_t user_id, int32_t type, int32_t index, uint32_t length, uint32_t frequency,
                        uint32_t param) {
    if (!g_initialized) return kErrorNotInit;
    if (type != kPortTypeMain && type != kPortTypeBgm && type != kPortTypePadSpeaker) {
        throw std::runtime_error("sceAudioOutOpen: port type " + std::to_string(type) + " is not modelled yet");
    }
    const bool user_ok = type == kPortTypePadSpeaker
                             ? user_id == libSceUserService::kUserId  // a controller belongs to a user
                             : user_id == kUserIdSystem || user_id == libSceUserService::kUserId;
    if (!user_ok) {
        throw std::invalid_argument("sceAudioOutOpen: user " + std::to_string(user_id) + " cannot open port type " +
                                    std::to_string(type));
    }
    if (index != 0) throw std::runtime_error("sceAudioOutOpen: port index " + std::to_string(index) + " is not modelled yet");
    if (length < 256 || length > 2048 || length % 256 != 0) return kErrorInvalidSize;
    if (frequency != 48000) return kErrorInvalidSampleFreq;
    const uint32_t format = param & 0xFFu;
    if ((param & ~0xFFu) != 0) {
        throw std::runtime_error("sceAudioOutOpen: parameter bits " + std::to_string(param & ~0xFFu) +
                                 " are not modelled yet");
    }
    const uint32_t ch = channels_of(format);
    if (ch == 0) return kErrorInvalidFormat;

    auto port = std::make_unique<Port>();
    port->type = type;
    port->length = length;
    port->format = format;
    port->channels = ch;
    std::unique_lock<std::mutex> guard(g_lock);
    const int32_t handle = g_next_handle++;
    g_ports.emplace(handle, std::move(port));
    if (g_device == nullptr) {
        guard.unlock();  // the device thread takes g_lock to pull
        auto device = std::make_unique<audioout::HostAudio>(&pull, &available);
        guard.lock();
        if (g_device == nullptr) g_device = std::move(device);
    }
    return handle;
}

int32_t sceAudioOutSetVolume(int32_t handle, int32_t flag, const int32_t* volumes) {
    const std::lock_guard<std::mutex> guard(g_lock);
    Port* port = find(handle);
    if (port == nullptr) return kErrorInvalidPort;
    if (volumes == nullptr) return kErrorInvalidPointer;
    for (uint32_t c = 0; c < 8; ++c) {
        if ((flag & (1 << c)) == 0) continue;
        if (volumes[c] < 0 || volumes[c] > kVolume0dB) return kErrorInvalidVolume;
    }
    for (uint32_t c = 0; c < 8; ++c) {
        if ((flag & (1 << c)) != 0) port->gain[c] = static_cast<float>(volumes[c]) / kVolume0dB;
    }
    return PS4_OK;
}

int32_t sceAudioOutOutputs(const OutputParam* params, uint32_t count) {
    if (params == nullptr) return kErrorInvalidPointer;
    std::unique_lock<std::mutex> guard(g_lock);
    for (uint32_t i = 0; i < count; ++i) {
        if (find(params[i].handle) == nullptr) return kErrorInvalidPort;
    }
    // Wait until the buffers passed last time have been played: one buffer per port queued.
    for (uint32_t i = 0; i < count; ++i) {
        g_played.wait(guard, [&] {
            Port* p = find(params[i].handle);
            return p == nullptr || p->queue.empty();
        });
    }
    for (uint32_t i = 0; i < count; ++i) {
        Port* p = find(params[i].handle);
        if (p == nullptr) return kErrorInvalidPort;  // closed while waiting
        if (params[i].samples != nullptr) queue_samples(*p, params[i].samples);
    }
    if (g_device != nullptr) g_device->wake();
    return PS4_OK;
}

int32_t sceAudioOutOutput(int32_t handle, const void* samples) {
    const OutputParam param{handle, samples};
    return sceAudioOutOutputs(&param, 1);
}

int32_t sceAudioOutGetPortState(int32_t handle, PortState* state) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (find(handle) == nullptr) return kErrorInvalidPort;
    if (state == nullptr) return kErrorInvalidPointer;
    *state = PortState{};
    state->output = kStateOutputConnectedPrimary;  // the host's default device
    state->channel = kStateChannel2;               // mixed as stereo
    return PS4_OK;
}

int32_t sceAudioOutClose(int32_t handle) {
    std::unique_ptr<audioout::HostAudio> device;
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        if (g_ports.erase(handle) == 0) return kErrorInvalidPort;
        if (g_ports.empty()) device = std::move(g_device);
    }
    g_played.notify_all();
    device.reset();  // last port closed: stop the device (outside g_lock: its thread pulls)
    return PS4_OK;
}

uint64_t played_frames(int32_t handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    const Port* port = find(handle);
    return port == nullptr ? 0 : port->played_frames;
}

std::string backend() {
    const std::lock_guard<std::mutex> guard(g_lock);
    return g_device == nullptr ? std::string() : g_device->backend();
}

}  // namespace ps4::libSceAudioOut

// ---- Guest entry points -------------------------------------------------------
namespace aol = ps4::libSceAudioOut;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceAudioOutInit(void) {
    return ps4::guest_call<&aol::sceAudioOutInit>("sceAudioOutInit");
}
PS4_REGISTER_NID("JfEPXVxhFqA", "sceAudioOutInit", sceAudioOutInit);

PS4_API int32_t PS4_SYSV_ABI sceAudioOutOpen(int32_t user_id, int32_t type, int32_t index, uint32_t length,
                                             uint32_t frequency, uint32_t param) {
    return ps4::guest_call<&aol::sceAudioOutOpen>("sceAudioOutOpen", user_id, type, index, length, frequency, param);
}
PS4_REGISTER_NID("ekNvsT22rsY", "sceAudioOutOpen", sceAudioOutOpen);

PS4_API int32_t PS4_SYSV_ABI sceAudioOutSetVolume(int32_t handle, int32_t flag, const int32_t* volumes) {
    return ps4::guest_call<&aol::sceAudioOutSetVolume>("sceAudioOutSetVolume", handle, flag, volumes);
}
PS4_REGISTER_NID("b+uAV89IlxE", "sceAudioOutSetVolume", sceAudioOutSetVolume);

PS4_API int32_t PS4_SYSV_ABI sceAudioOutOutput(int32_t handle, const void* samples) {
    return ps4::guest_call<&aol::sceAudioOutOutput>("sceAudioOutOutput", handle, samples);
}
PS4_REGISTER_NID("QOQtbeDqsT4", "sceAudioOutOutput", sceAudioOutOutput);

PS4_API int32_t PS4_SYSV_ABI sceAudioOutOutputs(const aol::OutputParam* params, uint32_t count) {
    return ps4::guest_call<&aol::sceAudioOutOutputs>("sceAudioOutOutputs", params, count);
}
PS4_REGISTER_NID("w3PdaSTSwGE", "sceAudioOutOutputs", sceAudioOutOutputs);

PS4_API int32_t PS4_SYSV_ABI sceAudioOutGetPortState(int32_t handle, ps4::libSceAudioOut::PortState* state) {
    return ps4::guest_call<&ps4::libSceAudioOut::sceAudioOutGetPortState>("sceAudioOutGetPortState", handle, state);
}
PS4_REGISTER_NID("GrQ9s4IrNaQ", "sceAudioOutGetPortState", sceAudioOutGetPortState);

PS4_API int32_t PS4_SYSV_ABI sceAudioOutClose(int32_t handle) {
    return ps4::guest_call<&aol::sceAudioOutClose>("sceAudioOutClose", handle);
}
PS4_REGISTER_NID("s1--uE9mBFw", "sceAudioOutClose", sceAudioOutClose);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceAudioOut)
