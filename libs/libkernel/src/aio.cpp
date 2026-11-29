// libkernel: asynchronous file I/O (sceKernelAio*), see the header. Requests are read when
// they are submitted, so an id is complete from the moment it exists; the table only keeps
// which ids are live.

#include <cstdint>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>

#include "ps4/libkernel.h"

namespace ps4::libkernel {
namespace {

int32_t sce(int32_t err) { return static_cast<int32_t>(kSceKernelErrorBase | static_cast<uint32_t>(err)); }

struct Request {
    int32_t priority = 0;
    int32_t count = 0;
};

std::mutex g_lock;
std::map<int32_t, Request> g_requests;
int32_t g_next_id = 1;

/// The state of a live request into *state; ESRCH otherwise. `erase`: forget it.
int32_t report(const char* fn, int32_t id, uint32_t* state, bool erase) {
    if (state == nullptr) throw std::invalid_argument(std::string(fn) + ": null state");
    const std::lock_guard<std::mutex> guard(g_lock);
    const auto it = g_requests.find(id);
    if (it == g_requests.end()) return sce(kESRCH);
    *state = kAioStateCompleted;
    if (erase) g_requests.erase(it);
    return PS4_OK;
}

}  // namespace

int32_t sceKernelAioSubmitReadCommands(KernelAioRWRequest* requests, int32_t count, int32_t priority, int32_t* id) {
    if (requests == nullptr || id == nullptr) {
        throw std::invalid_argument("sceKernelAioSubmitReadCommands: null argument");
    }
    if (count < 1) return sce(kEINVAL);
    for (int32_t i = 0; i < count; ++i) {
        if (requests[i].result == nullptr) {
            throw std::invalid_argument("sceKernelAioSubmitReadCommands: request " + std::to_string(i) +
                                        " has no result record");
        }
    }
    for (int32_t i = 0; i < count; ++i) {
        KernelAioRWRequest& r = requests[i];
        r.result->return_value = sceKernelPread(r.fd, r.buf, r.nbyte, r.offset);
        r.result->state = kAioStateCompleted;
    }
    const std::lock_guard<std::mutex> guard(g_lock);
    int32_t next = g_next_id;
    while (g_requests.count(next) != 0) next = next == INT32_MAX ? 1 : next + 1;  // never 0 or negative
    g_next_id = next == INT32_MAX ? 1 : next + 1;
    g_requests[next] = Request{priority, count};
    *id = next;
    return PS4_OK;
}

int32_t sceKernelAioPollRequest(int32_t id, uint32_t* state) {
    return report("sceKernelAioPollRequest", id, state, false);
}

int32_t sceKernelAioWaitRequest(int32_t id, uint32_t* state, uint32_t* /*timeout_us*/) {
    return report("sceKernelAioWaitRequest", id, state, false);
}

int32_t sceKernelAioCancelRequest(int32_t id, uint32_t* state) {
    return report("sceKernelAioCancelRequest", id, state, false);
}

int32_t sceKernelAioDeleteRequest(int32_t id, uint32_t* state) {
    return report("sceKernelAioDeleteRequest", id, state, true);
}

}  // namespace ps4::libkernel

// ---- Guest entry points -------------------------------------------------------
namespace lk = ps4::libkernel;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceKernelAioSubmitReadCommands(lk::KernelAioRWRequest* requests, int32_t count,
                                                            int32_t priority, int32_t* id) {
    return ps4::guest_call<&lk::sceKernelAioSubmitReadCommands>("sceKernelAioSubmitReadCommands", requests, count,
                                                                priority, id);
}
PS4_REGISTER_NID("HgX7+AORI58", "sceKernelAioSubmitReadCommands", sceKernelAioSubmitReadCommands);

PS4_API int32_t PS4_SYSV_ABI sceKernelAioPollRequest(int32_t id, uint32_t* state) {
    return ps4::guest_call<&lk::sceKernelAioPollRequest>("sceKernelAioPollRequest", id, state);
}
PS4_REGISTER_NID("2pOuoWoCxdk", "sceKernelAioPollRequest", sceKernelAioPollRequest);

PS4_API int32_t PS4_SYSV_ABI sceKernelAioWaitRequest(int32_t id, uint32_t* state, uint32_t* timeout_us) {
    return ps4::guest_call<&lk::sceKernelAioWaitRequest>("sceKernelAioWaitRequest", id, state, timeout_us);
}
PS4_REGISTER_NID("KOF-oJbQVvc", "sceKernelAioWaitRequest", sceKernelAioWaitRequest);

PS4_API int32_t PS4_SYSV_ABI sceKernelAioCancelRequest(int32_t id, uint32_t* state) {
    return ps4::guest_call<&lk::sceKernelAioCancelRequest>("sceKernelAioCancelRequest", id, state);
}
PS4_REGISTER_NID("fR521KIGgb8", "sceKernelAioCancelRequest", sceKernelAioCancelRequest);

PS4_API int32_t PS4_SYSV_ABI sceKernelAioDeleteRequest(int32_t id, uint32_t* state) {
    return ps4::guest_call<&lk::sceKernelAioDeleteRequest>("sceKernelAioDeleteRequest", id, state);
}
PS4_REGISTER_NID("5TgME6AYty4", "sceKernelAioDeleteRequest", sceKernelAioDeleteRequest);

}  // extern "C"
