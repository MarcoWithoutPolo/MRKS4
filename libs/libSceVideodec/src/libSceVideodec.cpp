// libSceVideodec: hand-written functions. Generated stubs live in libSceVideodec_stubs.gen.cpp.

#include "ps4/libSceVideodec.h"

#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "ps4/videodec_backend.h"

namespace {

namespace vd = ps4::libSceVideodec;

constexpr uint64_t kWorkingMemory = 64 * 1024;  // reported, unused: the backend has its own
constexpr uint32_t kFrameAlignment = 256;

struct Decoder {
    vd::ConfigInfo config;
    std::unique_ptr<ps4::videodec::Backend> backend;
    std::deque<ps4::videodec::Frame> ready;   // decoded, not handed out yet
    std::map<int64_t, uint64_t> attached;     // pts -> the access unit's attached data
    bool flushed = false;                     // the backend was drained for end of stream
};

std::mutex g_lock;
// Never destroyed: releasing a Media Foundation decoder while the DLL unloads (under the
// loader lock) hangs. The process exit reclaims decoders still open.
std::map<uint64_t, std::unique_ptr<Decoder>>& g_decoders = *new std::map<uint64_t, std::unique_ptr<Decoder>>;
uint64_t g_next_handle = 1;

Decoder& decoder_of(const char* fn, const vd::Ctrl* ctrl) {
    if (ctrl == nullptr || ctrl->this_size != sizeof(vd::Ctrl)) {
        throw std::invalid_argument(std::string(fn) + ": control block missing or of the wrong size");
    }
    const auto it = g_decoders.find(ctrl->handle);
    if (it == g_decoders.end()) {
        throw std::invalid_argument(std::string(fn) + ": decoder " + std::to_string(ctrl->handle) + " does not exist");
    }
    return *it->second;
}

void check_out(const char* fn, const vd::FrameBuffer* frame, const vd::PictureInfo* picture) {
    if (frame == nullptr || frame->this_size != sizeof(vd::FrameBuffer)) {
        throw std::invalid_argument(std::string(fn) + ": frame buffer missing or of the wrong size");
    }
    if (picture == nullptr || picture->this_size != sizeof(vd::PictureInfo)) {
        throw std::invalid_argument(std::string(fn) + ": picture info missing or of the wrong size");
    }
}

/// Hands out the oldest ready picture, if any.
void hand_out(const char* fn, Decoder& d, vd::FrameBuffer* frame, vd::PictureInfo* picture) {
    const uint64_t size = picture->this_size;
    *picture = vd::PictureInfo{};
    picture->this_size = size;
    if (d.ready.empty()) return;
    const ps4::videodec::Frame f = std::move(d.ready.front());
    d.ready.pop_front();
    const auto rows = static_cast<size_t>(f.height);
    const auto pitch = static_cast<size_t>(f.pitch);
    const size_t needed = pitch * rows * 3 / 2;
    if (frame->data == nullptr || frame->size < needed || f.nv12.size() < needed) {
        throw std::runtime_error(std::string(fn) + ": a " + std::to_string(f.width) + "x" + std::to_string(f.height) +
                                 " picture needs " + std::to_string(needed) + " bytes, the frame buffer has " +
                                 std::to_string(frame->size));
    }
    std::memcpy(frame->data, f.nv12.data(), needed);
    picture->is_valid = 1;
    picture->codec_type = vd::kCodecH264;
    picture->frame_width = static_cast<uint32_t>(f.width);
    picture->frame_pitch = static_cast<uint32_t>(f.pitch);
    picture->frame_height = static_cast<uint32_t>(f.height);
    picture->pts = static_cast<uint64_t>(f.pts);
    const auto a = d.attached.find(f.pts);
    if (a != d.attached.end()) {
        picture->attached_data = a->second;
        d.attached.erase(a);
    }
}


void check_config(const char* fn, const vd::ConfigInfo* config) {
    if (config == nullptr) throw std::invalid_argument(std::string(fn) + ": null config");
    if (config->this_size != sizeof(vd::ConfigInfo)) {
        throw std::invalid_argument(std::string(fn) + ": config size " + std::to_string(config->this_size));
    }
    if (config->codec_type != vd::kCodecH264) {
        throw std::runtime_error(std::string(fn) + ": codec " + std::to_string(config->codec_type) + " is not modelled yet");
    }
    if (config->max_frame_width <= 0 || config->max_frame_height <= 0) {
        throw std::invalid_argument(std::string(fn) + ": frame size " + std::to_string(config->max_frame_width) + "x" +
                                    std::to_string(config->max_frame_height));
    }
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceVideodec {

int32_t sceVideodecQueryResourceInfo(const ConfigInfo* config, ResourceInfo* resource) {
    check_config("sceVideodecQueryResourceInfo", config);
    if (resource == nullptr || resource->this_size != sizeof(ResourceInfo)) {
        throw std::invalid_argument("sceVideodecQueryResourceInfo: resource info missing or of the wrong size");
    }
    const auto w = static_cast<uint64_t>(config->max_frame_width), h = static_cast<uint64_t>(config->max_frame_height);
    resource->cpu_memory_size = kWorkingMemory;
    resource->cpu_memory = nullptr;
    resource->cpu_gpu_memory_size = kWorkingMemory;
    resource->cpu_gpu_memory = nullptr;
    resource->max_frame_buffer_size = (w * h * 3 / 2 + kFrameAlignment - 1) / kFrameAlignment * kFrameAlignment;
    resource->frame_buffer_alignment = kFrameAlignment;
    resource->reserved = 0;
    return PS4_OK;
}

int32_t sceVideodecCreateDecoder(const ConfigInfo* config, const ResourceInfo* resource, Ctrl* ctrl) {
    check_config("sceVideodecCreateDecoder", config);
    if (resource == nullptr || resource->this_size != sizeof(ResourceInfo)) {
        throw std::invalid_argument("sceVideodecCreateDecoder: resource info missing or of the wrong size");
    }
    if ((resource->cpu_memory_size != 0 && resource->cpu_memory == nullptr) ||
        (resource->cpu_gpu_memory_size != 0 && resource->cpu_gpu_memory == nullptr)) {
        throw std::invalid_argument("sceVideodecCreateDecoder: the title did not allocate the decoder memory");
    }
    if (ctrl == nullptr || ctrl->this_size != sizeof(Ctrl)) {
        throw std::invalid_argument("sceVideodecCreateDecoder: control block missing or of the wrong size");
    }
    auto d = std::make_unique<Decoder>();
    d->config = *config;
    d->backend = videodec::make_backend(config->max_frame_width, config->max_frame_height);
    const std::lock_guard<std::mutex> guard(g_lock);
    ctrl->handle = g_next_handle++;
    ctrl->version = 0;
    g_decoders.emplace(ctrl->handle, std::move(d));
    return PS4_OK;
}

int32_t sceVideodecDeleteDecoder(Ctrl* ctrl) {
    if (ctrl == nullptr) throw std::invalid_argument("sceVideodecDeleteDecoder: null control block");
    const std::lock_guard<std::mutex> guard(g_lock);
    if (g_decoders.erase(ctrl->handle) == 0) {
        throw std::invalid_argument("sceVideodecDeleteDecoder: decoder " + std::to_string(ctrl->handle) + " does not exist");
    }
    return PS4_OK;
}

int32_t sceVideodecReset(Ctrl* ctrl) {
    const std::lock_guard<std::mutex> guard(g_lock);
    Decoder& d = decoder_of("sceVideodecReset", ctrl);
    d.backend->reset();
    d.ready.clear();
    d.attached.clear();
    d.flushed = false;
    return PS4_OK;
}

int32_t sceVideodecDecode(Ctrl* ctrl, const InputData* input, FrameBuffer* frame, PictureInfo* picture) {
    const std::lock_guard<std::mutex> guard(g_lock);
    Decoder& d = decoder_of("sceVideodecDecode", ctrl);
    if (input == nullptr || input->this_size != sizeof(InputData)) {
        throw std::invalid_argument("sceVideodecDecode: input data missing or of the wrong size");
    }
    check_out("sceVideodecDecode", frame, picture);
    if (input->au_data == nullptr || input->au_size == 0) throw std::invalid_argument("sceVideodecDecode: empty access unit");
    d.flushed = false;
    const auto pts = static_cast<int64_t>(input->pts);
    d.attached[pts] = input->attached_data;
    std::vector<videodec::Frame> out;
    d.backend->decode(static_cast<const uint8_t*>(input->au_data), static_cast<size_t>(input->au_size), pts, out);
    for (auto& f : out) d.ready.push_back(std::move(f));
    hand_out("sceVideodecDecode", d, frame, picture);
    return PS4_OK;
}

int32_t sceVideodecFlush(Ctrl* ctrl, FrameBuffer* frame, PictureInfo* picture) {
    const std::lock_guard<std::mutex> guard(g_lock);
    Decoder& d = decoder_of("sceVideodecFlush", ctrl);
    check_out("sceVideodecFlush", frame, picture);
    if (d.ready.empty() && !d.flushed) {
        std::vector<videodec::Frame> out;
        d.backend->flush(out);
        for (auto& f : out) d.ready.push_back(std::move(f));
        d.flushed = true;
    }
    hand_out("sceVideodecFlush", d, frame, picture);
    return PS4_OK;
}

std::string decoder_backend(uint64_t handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    const auto it = g_decoders.find(handle);
    return it == g_decoders.end() ? std::string() : it->second->backend->name();
}

}  // namespace ps4::libSceVideodec

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceVideodecQueryResourceInfo(const vd::ConfigInfo* config, vd::ResourceInfo* resource) {
    return ps4::guest_call<&vd::sceVideodecQueryResourceInfo>("sceVideodecQueryResourceInfo", config, resource);
}
PS4_REGISTER_NID("leCAscipfFY", "sceVideodecQueryResourceInfo", sceVideodecQueryResourceInfo);

PS4_API int32_t PS4_SYSV_ABI sceVideodecCreateDecoder(const vd::ConfigInfo* config, const vd::ResourceInfo* resource,
                                                      vd::Ctrl* ctrl) {
    return ps4::guest_call<&vd::sceVideodecCreateDecoder>("sceVideodecCreateDecoder", config, resource, ctrl);
}
PS4_REGISTER_NID("qkgRiwHyheU", "sceVideodecCreateDecoder", sceVideodecCreateDecoder);

PS4_API int32_t PS4_SYSV_ABI sceVideodecDeleteDecoder(vd::Ctrl* ctrl) {
    return ps4::guest_call<&vd::sceVideodecDeleteDecoder>("sceVideodecDeleteDecoder", ctrl);
}
PS4_REGISTER_NID("U0kpGF1cl90", "sceVideodecDeleteDecoder", sceVideodecDeleteDecoder);

PS4_API int32_t PS4_SYSV_ABI sceVideodecReset(vd::Ctrl* ctrl) {
    return ps4::guest_call<&vd::sceVideodecReset>("sceVideodecReset", ctrl);
}
PS4_REGISTER_NID("f8AgDv-1X8A", "sceVideodecReset", sceVideodecReset);

PS4_API int32_t PS4_SYSV_ABI sceVideodecDecode(vd::Ctrl* ctrl, const vd::InputData* input, vd::FrameBuffer* frame,
                                               vd::PictureInfo* picture) {
    return ps4::guest_call<&vd::sceVideodecDecode>("sceVideodecDecode", ctrl, input, frame, picture);
}
PS4_REGISTER_NID("q0W5GJMovMs", "sceVideodecDecode", sceVideodecDecode);

PS4_API int32_t PS4_SYSV_ABI sceVideodecFlush(vd::Ctrl* ctrl, vd::FrameBuffer* frame, vd::PictureInfo* picture) {
    return ps4::guest_call<&vd::sceVideodecFlush>("sceVideodecFlush", ctrl, frame, picture);
}
PS4_REGISTER_NID("jeigLlKdp5I", "sceVideodecFlush", sceVideodecFlush);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceVideodec)
