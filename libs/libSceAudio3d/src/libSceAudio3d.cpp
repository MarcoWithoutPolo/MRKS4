// libSceAudio3d: hand-written functions. Generated stubs live in libSceAudio3d_stubs.gen.cpp.
//
// Ports, objects and beds live here; each port plays through a libSceAudioOut port of its own
// (8-channel float, `granularity` samples), which does the pacing and the host output. What is
// derived from God of War's calls rather than from a reference is listed in the header.

#include "ps4/libSceAudio3d.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "ps4/libSceAudioOut.h"

namespace {

namespace a3 = ps4::libSceAudio3d;
namespace ao = ps4::libSceAudioOut;

constexpr float kPi = 3.14159265358979f;

struct Object {
    std::vector<float> pcm;  // this frame's samples (granularity), zero when none were set
    bool has_pcm = false;
    float position[3] = {0, 0, 0};
    float spread = 0;
    float gain = 1;
    int32_t priority = 0;   // recorded: every object is rendered, so none is ever dropped
    uint32_t passthrough = 0;  // bit 0 FL, bit 1 FR
    int32_t ambisonic = -1;    // FuMa channel, or -1
};

struct Port {
    a3::OpenParameters params{};
    uint32_t granularity = 0;
    int32_t audio_out = 0;              // the libSceAudioOut port frames are pushed to
    std::vector<float> bed;             // the current frame's bed (granularity * 8)
    std::map<uint32_t, Object> objects;
    uint32_t next_object = 1;
    std::deque<std::vector<float>> queue;  // advanced frames waiting for Push
    std::vector<int32_t> audio_outs;    // libSceAudioOut ports opened through this port
};

std::mutex g_lock;
bool g_initialized = false;
std::map<uint32_t, std::shared_ptr<Port>> g_ports;
uint32_t g_next_port = 1;

/// The port, or nullptr with *error set (kErrorNotReady before Initialize). g_lock held.
Port* find(uint32_t port_id, int32_t* error) {
    if (!g_initialized) {
        *error = a3::kErrorNotReady;
        return nullptr;
    }
    const auto it = g_ports.find(port_id);
    if (it == g_ports.end()) {
        *error = a3::kErrorInvalidPort;
        return nullptr;
    }
    return it->second.get();
}

/// The seven main speakers by azimuth (degrees, clockwise from the front), as a ring.
struct Speaker {
    float azimuth;
    uint32_t channel;
};
constexpr Speaker kRing[] = {{-150, a3::kBL}, {-90, a3::kSL}, {-30, a3::kFL}, {0, a3::kC},
                             {30, a3::kFR},   {90, a3::kSR},  {150, a3::kBR}};
constexpr uint32_t kRingSize = sizeof kRing / sizeof kRing[0];

bool finite(float v) { return std::isfinite(v); }

/// Renders the port's current bed and objects into a new frame and clears them. g_lock held.
std::vector<float> render(Port& port) {
    const uint32_t g = port.granularity;
    std::vector<float> frame = port.bed;
    std::fill(port.bed.begin(), port.bed.end(), 0.0f);
    for (auto& [id, obj] : port.objects) {
        if (!obj.has_pcm) continue;
        float gains[a3::kFrameChannels] = {};
        if (obj.passthrough != 0) {
            if ((obj.passthrough & 1u) != 0) gains[a3::kFL] = 1;
            if ((obj.passthrough & 2u) != 0) gains[a3::kFR] = 1;
        } else if (obj.ambisonic >= 0) {
            a3::ambisonic_gains(static_cast<uint32_t>(obj.ambisonic), gains);
        } else {
            a3::object_gains(obj.position, obj.spread, gains);
        }
        for (uint32_t c = 0; c < a3::kFrameChannels; ++c) {
            const float k = gains[c] * obj.gain;
            if (k == 0) continue;
            for (uint32_t s = 0; s < g; ++s) frame[static_cast<std::size_t>(s) * a3::kFrameChannels + c] += obj.pcm[s] * k;
        }
        std::fill(obj.pcm.begin(), obj.pcm.end(), 0.0f);
        obj.has_pcm = false;
    }
    return frame;
}

/// Applies one attribute. Returns 0 or kErrorInvalidParameter; throws for ids and values that
/// are not modelled. g_lock held.
int32_t apply(const Port& port, Object& obj, const a3::AttributeRecord& rec) {
    const auto need = [&](uint64_t size) { return rec.value != nullptr && rec.size == size; };
    switch (rec.id) {
        case a3::kAttrPcm: {
            if (!need(sizeof(a3::Pcm))) return a3::kErrorInvalidParameter;
            a3::Pcm pcm;
            std::memcpy(&pcm, rec.value, sizeof pcm);
            if (pcm.format != a3::kFormatFloat) {
                throw std::runtime_error("sceAudio3dObjectSetAttributes: PCM format " + std::to_string(pcm.format) +
                                         " is not modelled yet");
            }
            if (pcm.num_samples > port.granularity || (pcm.samples == nullptr && pcm.num_samples != 0)) {
                return a3::kErrorInvalidParameter;
            }
            std::fill(obj.pcm.begin(), obj.pcm.end(), 0.0f);
            if (pcm.num_samples != 0) std::memcpy(obj.pcm.data(), pcm.samples, pcm.num_samples * sizeof(float));
            obj.has_pcm = true;
            return PS4_OK;
        }
        case a3::kAttrPriority:
            if (!need(4)) return a3::kErrorInvalidParameter;
            std::memcpy(&obj.priority, rec.value, 4);
            return PS4_OK;
        case a3::kAttrPosition: {
            if (!need(12)) return a3::kErrorInvalidParameter;
            float p[3];
            std::memcpy(p, rec.value, sizeof p);
            if (!finite(p[0]) || !finite(p[1]) || !finite(p[2])) return a3::kErrorInvalidParameter;
            std::memcpy(obj.position, p, sizeof p);
            return PS4_OK;
        }
        case a3::kAttrSpread: {
            if (!need(4)) return a3::kErrorInvalidParameter;
            float v;
            std::memcpy(&v, rec.value, 4);
            if (!finite(v)) return a3::kErrorInvalidParameter;
            obj.spread = std::clamp(v, 0.0f, 2 * kPi);
            return PS4_OK;
        }
        case a3::kAttrGain: {
            if (!need(4)) return a3::kErrorInvalidParameter;
            float v;
            std::memcpy(&v, rec.value, 4);
            if (!finite(v)) return a3::kErrorInvalidParameter;
            obj.gain = v;
            return PS4_OK;
        }
        case a3::kAttrPassthrough: {
            if (!need(4)) return a3::kErrorInvalidParameter;
            uint32_t v;
            std::memcpy(&v, rec.value, 4);
            if ((v & ~3u) != 0) {
                throw std::runtime_error("sceAudio3dObjectSetAttributes: passthrough value " + std::to_string(v) +
                                         " is not modelled yet");
            }
            obj.passthrough = v;
            return PS4_OK;
        }
        case a3::kAttrAmbisonics: {
            if (!need(4)) return a3::kErrorInvalidParameter;
            uint32_t v;
            std::memcpy(&v, rec.value, 4);
            if (v >= 16) return a3::kErrorInvalidParameter;  // third order has 16 channels
            obj.ambisonic = static_cast<int32_t>(v);
            return PS4_OK;
        }
        default:
            throw std::runtime_error("sceAudio3dObjectSetAttributes: attribute " + std::to_string(rec.id) +
                                     " is not modelled yet");
    }
}

constexpr uint32_t kSupported[] = {a3::kAttrPcm,  a3::kAttrPriority,    a3::kAttrPosition,  a3::kAttrSpread,
                                   a3::kAttrGain, a3::kAttrPassthrough, a3::kAttrAmbisonics};

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceAudio3d {

void object_gains(const float position[3], float spread, float gains[kFrameChannels]) {
    std::fill(gains, gains + kFrameChannels, 0.0f);
    const float x = position[0], y = position[1], z = position[2];
    const float horizontal = std::sqrt(x * x + z * z);
    const float distance = std::sqrt(horizontal * horizontal + y * y);
    // How directional the object is: not at all at the listener or straight above / below it,
    // and less the wider it is spread.
    const float directional = distance < 1e-6f ? 0.0f : horizontal / distance;
    const float uniform = 1.0f - (1.0f - std::clamp(spread / (2 * kPi), 0.0f, 1.0f)) * directional;
    float power[kRingSize] = {};
    if (directional > 0) {
        float az = std::atan2(x, z) * 180.0f / kPi;  // clockwise from the front
        if (az < kRing[0].azimuth) az += 360.0f;
        uint32_t i = kRingSize - 1;  // the segment from the last speaker back to the first
        for (uint32_t k = 0; k + 1 < kRingSize; ++k) {
            if (az >= kRing[k].azimuth && az < kRing[k + 1].azimuth) i = k;
        }
        const uint32_t j = (i + 1) % kRingSize;
        const float span = (j == 0 ? kRing[0].azimuth + 360.0f : kRing[j].azimuth) - kRing[i].azimuth;
        const float t = std::clamp((az - kRing[i].azimuth) / span, 0.0f, 1.0f);
        power[i] = std::cos(t * kPi / 2) * std::cos(t * kPi / 2);
        power[j] = std::sin(t * kPi / 2) * std::sin(t * kPi / 2);
    }
    for (uint32_t k = 0; k < kRingSize; ++k) {
        gains[kRing[k].channel] = std::sqrt((1.0f - uniform) * power[k] + uniform / kRingSize);
    }
}

void ambisonic_gains(uint32_t fuma, float gains[kFrameChannels]) {
    std::fill(gains, gains + kFrameChannels, 0.0f);
    // In-phase first-order decoder: speaker k gets (sqrt(2) W + X cos(az) + Y sin(left az)) / N.
    // FuMa: W carries the signal at 1/sqrt(2), X points forward, Y left, Z up.
    for (uint32_t k = 0; k < kRingSize; ++k) {
        const float az = kRing[k].azimuth * kPi / 180.0f;
        float g = 0;
        if (fuma == 0) g = std::sqrt(2.0f);
        if (fuma == 1) g = std::cos(az);
        if (fuma == 2) g = -std::sin(az);  // azimuth is clockwise: left is negative
        gains[kRing[k].channel] = g / kRingSize;
    }
}

int32_t sceAudio3dInitialize(int64_t reserved) {
    if (reserved != 0) return kErrorInvalidParameter;
    const int32_t result = ao::sceAudioOutInit();  // 0, or kErrorAlreadyInit: usable either way
    const std::lock_guard<std::mutex> guard(g_lock);
    g_initialized = true;
    return result;
}

bool is_initialized() {
    const std::lock_guard<std::mutex> guard(g_lock);
    return g_initialized;
}

int32_t sceAudio3dTerminate() {
    std::vector<uint32_t> ids;
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        if (!g_initialized) return kErrorNotReady;
        for (const auto& [id, port] : g_ports) ids.push_back(id);
    }
    for (const uint32_t id : ids) sceAudio3dPortClose(id);
    const std::lock_guard<std::mutex> guard(g_lock);
    g_initialized = false;
    return PS4_OK;
}

int32_t sceAudio3dPortOpen(int32_t user_id, const OpenParameters* parameters, uint32_t* port_id) {
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        if (!g_initialized) return kErrorNotReady;
    }
    if (parameters == nullptr || port_id == nullptr) return kErrorInvalidParameter;
    const OpenParameters p = *parameters;
    if (p.size_this != sizeof(OpenParameters)) {
        throw std::runtime_error("sceAudio3dPortOpen: parameter block of " + std::to_string(p.size_this) +
                                 " bytes is not modelled yet");
    }
    if (p.rate != 0) throw std::runtime_error("sceAudio3dPortOpen: rate " + std::to_string(p.rate) + " is not modelled yet");
    if (p.buffer_mode != kBufferModeAdvanceAndPush) {
        throw std::runtime_error("sceAudio3dPortOpen: buffer mode " + std::to_string(p.buffer_mode) +
                                 " is not modelled yet");
    }
    if (p.granularity < 256 || p.granularity > 2048 || p.granularity % 256 != 0 || p.queue_depth == 0) {
        return kErrorInvalidParameter;
    }
    const int32_t handle =
        ao::sceAudioOutOpen(user_id, ao::kPortTypeMain, 0, p.granularity, 48000, ao::kFormatFloat8ch);
    if (handle < 0) return handle;
    auto port = std::make_shared<Port>();
    port->params = p;
    port->granularity = p.granularity;
    port->audio_out = handle;
    port->bed.assign(static_cast<std::size_t>(p.granularity) * kFrameChannels, 0.0f);
    const std::lock_guard<std::mutex> guard(g_lock);
    const uint32_t id = g_next_port++;
    g_ports.emplace(id, std::move(port));
    *port_id = id;
    return PS4_OK;
}

int32_t sceAudio3dPortClose(uint32_t port_id) {
    std::shared_ptr<Port> port;
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        int32_t error = 0;
        if (find(port_id, &error) == nullptr) return error;
        port = g_ports[port_id];
        g_ports.erase(port_id);
    }
    // Outside g_lock: a Push blocked in libSceAudioOut wakes with an invalid port.
    for (const int32_t h : port->audio_outs) ao::sceAudioOutClose(h);
    ao::sceAudioOutClose(port->audio_out);
    return PS4_OK;
}

int32_t sceAudio3dPortGetQueueLevel(uint32_t port_id, uint32_t* queue_level, uint32_t* queue_available) {
    const std::lock_guard<std::mutex> guard(g_lock);
    int32_t error = 0;
    Port* port = find(port_id, &error);
    if (port == nullptr) return error;
    const auto level = static_cast<uint32_t>(port->queue.size());
    if (queue_level != nullptr) *queue_level = level;
    if (queue_available != nullptr) *queue_available = port->params.queue_depth - level;
    return PS4_OK;
}

int32_t sceAudio3dPortAdvance(uint32_t port_id) {
    const std::lock_guard<std::mutex> guard(g_lock);
    int32_t error = 0;
    Port* port = find(port_id, &error);
    if (port == nullptr) return error;
    if (port->queue.size() >= port->params.queue_depth) return kErrorNotReady;
    port->queue.push_back(render(*port));
    return PS4_OK;
}

int32_t sceAudio3dPortPush(uint32_t port_id, uint32_t blocking) {
    std::vector<float> frame;
    int32_t handle = 0;
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        int32_t error = 0;
        Port* port = find(port_id, &error);
        if (port == nullptr) return error;
        if (blocking != 1) {
            throw std::runtime_error("sceAudio3dPortPush: blocking mode " + std::to_string(blocking) +
                                     " is not modelled yet");
        }
        if (port->queue.empty()) return PS4_OK;
        frame = std::move(port->queue.front());
        port->queue.pop_front();
        handle = port->audio_out;
    }
    const int32_t result = ao::sceAudioOutOutput(handle, frame.data());  // blocks: the pacing
    return result == ao::kErrorInvalidPort ? kErrorInvalidPort : result;  // closed meanwhile
}

int32_t sceAudio3dPortGetAttributesSupported(uint32_t port_id, uint32_t* ids, uint32_t* count) {
    const std::lock_guard<std::mutex> guard(g_lock);
    int32_t error = 0;
    if (find(port_id, &error) == nullptr) return error;
    if (count == nullptr) return kErrorInvalidParameter;
    constexpr auto total = static_cast<uint32_t>(sizeof kSupported / sizeof kSupported[0]);
    if (ids == nullptr) {
        *count = total;
        return PS4_OK;
    }
    const uint32_t n = std::min(*count, total);
    std::copy(kSupported, kSupported + n, ids);
    *count = n;
    return PS4_OK;
}

int32_t sceAudio3dObjectReserve(uint32_t port_id, uint32_t* object_id) {
    const std::lock_guard<std::mutex> guard(g_lock);
    int32_t error = 0;
    Port* port = find(port_id, &error);
    if (port == nullptr) return error;
    if (object_id == nullptr) return kErrorInvalidParameter;
    if (port->objects.size() >= port->params.max_objects) return kErrorOutOfResources;
    uint32_t id = port->next_object++;
    if (id == kInvalidId) id = port->next_object++;
    Object& obj = port->objects[id];
    obj.pcm.assign(port->granularity, 0.0f);
    *object_id = id;
    return PS4_OK;
}

int32_t sceAudio3dObjectUnreserve(uint32_t port_id, uint32_t object_id) {
    const std::lock_guard<std::mutex> guard(g_lock);
    int32_t error = 0;
    Port* port = find(port_id, &error);
    if (port == nullptr) return error;
    return port->objects.erase(object_id) == 0 ? kErrorInvalidObject : PS4_OK;
}

int32_t sceAudio3dObjectSetAttributes(uint32_t port_id, uint32_t object_id, uint32_t count,
                                      const AttributeRecord* attributes) {
    const std::lock_guard<std::mutex> guard(g_lock);
    int32_t error = 0;
    Port* port = find(port_id, &error);
    if (port == nullptr) return error;
    const auto it = port->objects.find(object_id);
    if (it == port->objects.end()) return kErrorInvalidObject;
    if (count != 0 && attributes == nullptr) return kErrorInvalidParameter;
    for (uint32_t i = 0; i < count; ++i) {
        const int32_t r = apply(*port, it->second, attributes[i]);
        if (r != PS4_OK) return r;
    }
    return PS4_OK;
}

int32_t sceAudio3dBedWrite(uint32_t port_id, uint32_t channels, uint32_t format, const void* buffer,
                           uint32_t samples) {
    const std::lock_guard<std::mutex> guard(g_lock);
    int32_t error = 0;
    Port* port = find(port_id, &error);
    if (port == nullptr) return error;
    if (channels != 2 && channels != 6 && channels != 8) return kErrorTooManyChannels;
    if (format != kFormatFloat || buffer == nullptr || samples > port->granularity) return kErrorInvalidParameter;
    const auto* in = static_cast<const float*>(buffer);
    for (uint32_t s = 0; s < samples; ++s) {
        for (uint32_t c = 0; c < channels; ++c) {
            port->bed[static_cast<std::size_t>(s) * kFrameChannels + c] += in[static_cast<std::size_t>(s) * channels + c];
        }
    }
    return PS4_OK;
}

int32_t sceAudio3dAudioOutOpen(uint32_t port_id, int32_t user_id, int32_t type, int32_t index, uint32_t length,
                               uint32_t frequency, uint32_t param) {
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        int32_t error = 0;
        if (find(port_id, &error) == nullptr) return error;
    }
    const int32_t handle = ao::sceAudioOutOpen(user_id, type, index, length, frequency, param);
    if (handle <= 0) return handle;
    const std::lock_guard<std::mutex> guard(g_lock);
    const auto it = g_ports.find(port_id);
    if (it != g_ports.end()) it->second->audio_outs.push_back(handle);
    return handle;
}

int32_t sceAudio3dAudioOutOutput(int32_t handle, const void* samples) { return ao::sceAudioOutOutput(handle, samples); }

int32_t sceAudio3dAudioOutClose(int32_t handle) {
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        for (auto& [id, port] : g_ports) {
            auto& outs = port->audio_outs;
            outs.erase(std::remove(outs.begin(), outs.end(), handle), outs.end());
        }
    }
    return ao::sceAudioOutClose(handle);
}

std::vector<float> queued_frame(uint32_t port_id, uint32_t index) {
    const std::lock_guard<std::mutex> guard(g_lock);
    const auto it = g_ports.find(port_id);
    if (it == g_ports.end() || index >= it->second->queue.size()) return {};
    return it->second->queue[index];
}

int32_t audioout_handle(uint32_t port_id) {
    const std::lock_guard<std::mutex> guard(g_lock);
    const auto it = g_ports.find(port_id);
    return it == g_ports.end() ? 0 : it->second->audio_out;
}

}  // namespace ps4::libSceAudio3d

// ---- Guest entry points -------------------------------------------------------
namespace a3l = ps4::libSceAudio3d;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceAudio3dInitialize(int64_t reserved) {
    return ps4::guest_call<&a3l::sceAudio3dInitialize>("sceAudio3dInitialize", reserved);
}
PS4_REGISTER_NID("UmCvjSmuZIw", "sceAudio3dInitialize", sceAudio3dInitialize);

PS4_API int32_t PS4_SYSV_ABI sceAudio3dTerminate(void) {
    return ps4::guest_call<&a3l::sceAudio3dTerminate>("sceAudio3dTerminate");
}
PS4_REGISTER_NID("WW1TS2iz5yc", "sceAudio3dTerminate", sceAudio3dTerminate);

PS4_API int32_t PS4_SYSV_ABI sceAudio3dPortOpen(int32_t user_id, const a3l::OpenParameters* parameters,
                                                uint32_t* port_id) {
    return ps4::guest_call<&a3l::sceAudio3dPortOpen>("sceAudio3dPortOpen", user_id, parameters, port_id);
}
PS4_REGISTER_NID("XeDDK0xJWQA", "sceAudio3dPortOpen", sceAudio3dPortOpen);

PS4_API int32_t PS4_SYSV_ABI sceAudio3dPortClose(uint32_t port_id) {
    return ps4::guest_call<&a3l::sceAudio3dPortClose>("sceAudio3dPortClose", port_id);
}
PS4_REGISTER_NID("OyVqOeVNtSk", "sceAudio3dPortClose", sceAudio3dPortClose);

PS4_API int32_t PS4_SYSV_ABI sceAudio3dPortGetQueueLevel(uint32_t port_id, uint32_t* queue_level,
                                                         uint32_t* queue_available) {
    return ps4::guest_call<&a3l::sceAudio3dPortGetQueueLevel>("sceAudio3dPortGetQueueLevel", port_id, queue_level,
                                                              queue_available);
}
PS4_REGISTER_NID("YaaDbDwKpFM", "sceAudio3dPortGetQueueLevel", sceAudio3dPortGetQueueLevel);

PS4_API int32_t PS4_SYSV_ABI sceAudio3dPortAdvance(uint32_t port_id) {
    return ps4::guest_call<&a3l::sceAudio3dPortAdvance>("sceAudio3dPortAdvance", port_id);
}
PS4_REGISTER_NID("lw0qrdSjZt8", "sceAudio3dPortAdvance", sceAudio3dPortAdvance);

PS4_API int32_t PS4_SYSV_ABI sceAudio3dPortPush(uint32_t port_id, uint32_t blocking) {
    return ps4::guest_call<&a3l::sceAudio3dPortPush>("sceAudio3dPortPush", port_id, blocking);
}
PS4_REGISTER_NID("VEVhZ9qd4ZY", "sceAudio3dPortPush", sceAudio3dPortPush);

PS4_API int32_t PS4_SYSV_ABI sceAudio3dPortGetAttributesSupported(uint32_t port_id, uint32_t* ids, uint32_t* count) {
    return ps4::guest_call<&a3l::sceAudio3dPortGetAttributesSupported>("sceAudio3dPortGetAttributesSupported", port_id,
                                                                       ids, count);
}
PS4_REGISTER_NID("9ZA23Ia46Po", "sceAudio3dPortGetAttributesSupported", sceAudio3dPortGetAttributesSupported);

PS4_API int32_t PS4_SYSV_ABI sceAudio3dObjectReserve(uint32_t port_id, uint32_t* object_id) {
    return ps4::guest_call<&a3l::sceAudio3dObjectReserve>("sceAudio3dObjectReserve", port_id, object_id);
}
PS4_REGISTER_NID("jO2tec4dJ2M", "sceAudio3dObjectReserve", sceAudio3dObjectReserve);

PS4_API int32_t PS4_SYSV_ABI sceAudio3dObjectUnreserve(uint32_t port_id, uint32_t object_id) {
    return ps4::guest_call<&a3l::sceAudio3dObjectUnreserve>("sceAudio3dObjectUnreserve", port_id, object_id);
}
PS4_REGISTER_NID("1HXxo-+1qCw", "sceAudio3dObjectUnreserve", sceAudio3dObjectUnreserve);

PS4_API int32_t PS4_SYSV_ABI sceAudio3dObjectSetAttributes(uint32_t port_id, uint32_t object_id, uint32_t count,
                                                           const a3l::AttributeRecord* attributes) {
    return ps4::guest_call<&a3l::sceAudio3dObjectSetAttributes>("sceAudio3dObjectSetAttributes", port_id, object_id,
                                                                count, attributes);
}
PS4_REGISTER_NID("4uyHN9q4ZeU", "sceAudio3dObjectSetAttributes", sceAudio3dObjectSetAttributes);

PS4_API int32_t PS4_SYSV_ABI sceAudio3dBedWrite(uint32_t port_id, uint32_t channels, uint32_t format,
                                                const void* buffer, uint32_t samples) {
    return ps4::guest_call<&a3l::sceAudio3dBedWrite>("sceAudio3dBedWrite", port_id, channels, format, buffer, samples);
}
PS4_REGISTER_NID("9tEwE0GV0qo", "sceAudio3dBedWrite", sceAudio3dBedWrite);

PS4_API int32_t PS4_SYSV_ABI sceAudio3dAudioOutOpen(uint32_t port_id, int32_t user_id, int32_t type, int32_t index,
                                                    uint32_t length, uint32_t frequency, uint32_t param) {
    return ps4::guest_call<&a3l::sceAudio3dAudioOutOpen>("sceAudio3dAudioOutOpen", port_id, user_id, type, index,
                                                         length, frequency, param);
}
PS4_REGISTER_NID("ucEsi62soTo", "sceAudio3dAudioOutOpen", sceAudio3dAudioOutOpen);

PS4_API int32_t PS4_SYSV_ABI sceAudio3dAudioOutOutput(int32_t handle, const void* samples) {
    return ps4::guest_call<&a3l::sceAudio3dAudioOutOutput>("sceAudio3dAudioOutOutput", handle, samples);
}
PS4_REGISTER_NID("7NYEzJ9SJbM", "sceAudio3dAudioOutOutput", sceAudio3dAudioOutOutput);

PS4_API int32_t PS4_SYSV_ABI sceAudio3dAudioOutClose(int32_t handle) {
    return ps4::guest_call<&a3l::sceAudio3dAudioOutClose>("sceAudio3dAudioOutClose", handle);
}
PS4_REGISTER_NID("pZlOm1aF3aA", "sceAudio3dAudioOutClose", sceAudio3dAudioOutClose);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceAudio3d)
