// libSceAjm: hand-written functions. Generated stubs live in libSceAjm_stubs.gen.cpp.

#include "ps4/libSceAjm.h"

#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>

namespace {

struct Instance {
    uint32_t codec;
    uint64_t flags;
};

struct Context {
    std::set<uint32_t> codecs;
    std::map<uint32_t, Instance> instances;
    uint32_t next_instance = 1;
};

std::mutex g_lock;
std::map<uint32_t, Context> g_contexts;
uint32_t g_next_context = 1;

Context& context_of(const char* fn, uint32_t id) {
    const auto it = g_contexts.find(id);
    if (it == g_contexts.end()) {
        throw std::invalid_argument(std::string(fn) + ": context " + std::to_string(id) + " does not exist");
    }
    return it->second;
}

void check_codec(const char* fn, uint32_t codec) {
    if (codec >= ps4::libSceAjm::kCodecCount) {
        throw std::invalid_argument(std::string(fn) + ": codec " + std::to_string(codec) + " does not exist");
    }
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceAjm {

int32_t sceAjmInitialize(int64_t reserved, uint32_t* context) {
    if (context == nullptr) throw std::invalid_argument("sceAjmInitialize: null context");
    if (reserved != 0) throw std::invalid_argument("sceAjmInitialize: reserved must be 0");
    const std::lock_guard<std::mutex> guard(g_lock);
    *context = g_next_context++;
    g_contexts.emplace(*context, Context{});
    return PS4_OK;
}

int32_t sceAjmFinalize(uint32_t context) {
    const std::lock_guard<std::mutex> guard(g_lock);
    context_of("sceAjmFinalize", context);
    g_contexts.erase(context);
    return PS4_OK;
}

int32_t sceAjmModuleRegister(uint32_t context, uint32_t codec, int64_t reserved) {
    check_codec("sceAjmModuleRegister", codec);
    if (reserved != 0) throw std::invalid_argument("sceAjmModuleRegister: reserved must be 0");
    const std::lock_guard<std::mutex> guard(g_lock);
    if (!context_of("sceAjmModuleRegister", context).codecs.insert(codec).second) {
        throw std::runtime_error("sceAjmModuleRegister: codec " + std::to_string(codec) + " is already registered");
    }
    return PS4_OK;
}

int32_t sceAjmModuleUnregister(uint32_t context, uint32_t codec) {
    check_codec("sceAjmModuleUnregister", codec);
    const std::lock_guard<std::mutex> guard(g_lock);
    if (context_of("sceAjmModuleUnregister", context).codecs.erase(codec) == 0) {
        throw std::runtime_error("sceAjmModuleUnregister: codec " + std::to_string(codec) + " is not registered");
    }
    return PS4_OK;
}

int32_t sceAjmInstanceCreate(uint32_t context, uint32_t codec, uint64_t flags, uint32_t* instance) {
    check_codec("sceAjmInstanceCreate", codec);
    if (instance == nullptr) throw std::invalid_argument("sceAjmInstanceCreate: null instance");
    const std::lock_guard<std::mutex> guard(g_lock);
    Context& c = context_of("sceAjmInstanceCreate", context);
    if (c.codecs.count(codec) == 0) {
        throw std::runtime_error("sceAjmInstanceCreate: codec " + std::to_string(codec) + " is not registered");
    }
    *instance = c.next_instance++;
    c.instances.emplace(*instance, Instance{codec, flags});
    return PS4_OK;
}

int32_t sceAjmInstanceDestroy(uint32_t context, uint32_t instance) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (context_of("sceAjmInstanceDestroy", context).instances.erase(instance) == 0) {
        throw std::invalid_argument("sceAjmInstanceDestroy: instance " + std::to_string(instance) +
                                    " does not exist");
    }
    return PS4_OK;
}

}  // namespace ps4::libSceAjm

// ---- Guest entry points -------------------------------------------------------
namespace aj = ps4::libSceAjm;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceAjmInitialize(int64_t reserved, uint32_t* context) {
    return ps4::guest_call<&aj::sceAjmInitialize>("sceAjmInitialize", reserved, context);
}
PS4_REGISTER_NID("dl+4eHSzUu4", "sceAjmInitialize", sceAjmInitialize);

PS4_API int32_t PS4_SYSV_ABI sceAjmFinalize(uint32_t context) {
    return ps4::guest_call<&aj::sceAjmFinalize>("sceAjmFinalize", context);
}
PS4_REGISTER_NID("MHur6qCsUus", "sceAjmFinalize", sceAjmFinalize);

PS4_API int32_t PS4_SYSV_ABI sceAjmModuleRegister(uint32_t context, uint32_t codec, int64_t reserved) {
    return ps4::guest_call<&aj::sceAjmModuleRegister>("sceAjmModuleRegister", context, codec, reserved);
}
PS4_REGISTER_NID("Q3dyFuwGn64", "sceAjmModuleRegister", sceAjmModuleRegister);

PS4_API int32_t PS4_SYSV_ABI sceAjmModuleUnregister(uint32_t context, uint32_t codec) {
    return ps4::guest_call<&aj::sceAjmModuleUnregister>("sceAjmModuleUnregister", context, codec);
}
PS4_REGISTER_NID("Wi7DtlLV+KI", "sceAjmModuleUnregister", sceAjmModuleUnregister);

PS4_API int32_t PS4_SYSV_ABI sceAjmInstanceCreate(uint32_t context, uint32_t codec, uint64_t flags,
                                                  uint32_t* instance) {
    return ps4::guest_call<&aj::sceAjmInstanceCreate>("sceAjmInstanceCreate", context, codec, flags, instance);
}
PS4_REGISTER_NID("AxoDrINp4J8", "sceAjmInstanceCreate", sceAjmInstanceCreate);

PS4_API int32_t PS4_SYSV_ABI sceAjmInstanceDestroy(uint32_t context, uint32_t instance) {
    return ps4::guest_call<&aj::sceAjmInstanceDestroy>("sceAjmInstanceDestroy", context, instance);
}
PS4_REGISTER_NID("RbLbuKv8zho", "sceAjmInstanceDestroy", sceAjmInstanceDestroy);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceAjm)
