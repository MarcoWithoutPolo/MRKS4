// libSceVideodec: hand-written functions. Generated stubs live in libSceVideodec_stubs.gen.cpp.

#include "ps4/libSceVideodec.h"

#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

#include "ps4/videodec_backend.h"

namespace {

namespace vd = ps4::libSceVideodec;

constexpr uint64_t kWorkingMemory = 64 * 1024;  // reported, unused: the backend has its own
constexpr uint32_t kFrameAlignment = 256;

struct Decoder {
    vd::ConfigInfo config;
    std::unique_ptr<ps4::videodec::Backend> backend;
};

std::mutex g_lock;
std::map<uint64_t, std::unique_ptr<Decoder>> g_decoders;
uint64_t g_next_handle = 1;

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

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceVideodec)
