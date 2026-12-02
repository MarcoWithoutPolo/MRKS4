// libkernel: counting semaphores (sceKernelCreateSema / WaitSema / SignalSema ...).
//
// A semaphore holds a count between 0 and its maximum. Waiters take a number of units when
// the count allows it; signals add units. Waiters are woken through one condition variable,
// so the FIFO / priority attribute is accepted but not enforced. sce functions return
// 0x80020000 | errno.

#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

#include "ps4/libkernel.h"

struct KernelSema {
    std::string name;
    std::mutex lock;
    std::condition_variable changed;
    int32_t count = 0;
    int32_t max = 0;
    int waiters = 0;
};

namespace ps4::libkernel {
namespace {

int32_t sce(int32_t err) { return static_cast<int32_t>(kSceKernelErrorBase | static_cast<uint32_t>(err)); }

std::mutex g_semas_lock;
std::map<KernelSema*, std::shared_ptr<KernelSema>> g_semas;

std::shared_ptr<KernelSema> find_sema(KernelSema* s) {
    const std::lock_guard<std::mutex> guard(g_semas_lock);
    const auto it = g_semas.find(s);
    return it == g_semas.end() ? nullptr : it->second;
}

}  // namespace

int32_t sceKernelCreateSema(KernelSema** sem, const char* name, uint32_t attr, int32_t init_count, int32_t max_count,
                            const void* opt) {
    if (sem == nullptr || name == nullptr) throw std::invalid_argument("sceKernelCreateSema: null argument");
    if (opt != nullptr) throw std::runtime_error("sceKernelCreateSema: option parameters are not modelled yet");
    if ((attr & ~(kSemaAttrThFifo | kSemaAttrThPrio)) != 0 || max_count < 1 || init_count < 0 ||
        init_count > max_count) {
        return sce(kEINVAL);
    }
    auto s = std::make_shared<KernelSema>();
    s->name = name;
    s->count = init_count;
    s->max = max_count;
    const std::lock_guard<std::mutex> guard(g_semas_lock);
    g_semas.emplace(s.get(), s);
    *sem = s.get();
    return PS4_OK;
}

int32_t sceKernelDeleteSema(KernelSema* sem) {
    const std::lock_guard<std::mutex> guard(g_semas_lock);
    const auto it = g_semas.find(sem);
    if (it == g_semas.end()) return sce(kESRCH);
    {
        const std::lock_guard<std::mutex> sem_guard(it->second->lock);
        if (it->second->waiters != 0) {
            throw std::runtime_error("sceKernelDeleteSema: deleting '" + it->second->name +
                                     "' while threads wait on it is not modelled yet");
        }
    }
    g_semas.erase(it);
    return PS4_OK;
}

int32_t sceKernelSignalSema(KernelSema* sem, int32_t signal_count) {
    const auto s = find_sema(sem);
    if (s == nullptr) return sce(kESRCH);
    {
        const std::lock_guard<std::mutex> guard(s->lock);
        if (signal_count <= 0 || signal_count > s->max - s->count) return sce(kEINVAL);
        s->count += signal_count;
    }
    s->changed.notify_all();
    return PS4_OK;
}

int32_t sceKernelWaitSema(KernelSema* sem, int32_t need_count, uint32_t* timeout_us) {
    const auto s = find_sema(sem);
    if (s == nullptr) return sce(kESRCH);
    std::unique_lock<std::mutex> guard(s->lock);
    if (need_count <= 0 || need_count > s->max) return sce(kEINVAL);
    ++s->waiters;
    auto ready = [&] { return s->count >= need_count; };
    bool ok = true;
    if (!ready()) thread_may_block();
    if (timeout_us == nullptr) {
        s->changed.wait(guard, ready);
    } else {
        const auto start = std::chrono::steady_clock::now();
        ok = s->changed.wait_for(guard, std::chrono::microseconds(*timeout_us), ready);
        const auto used = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
        *timeout_us = ok && used.count() < *timeout_us ? *timeout_us - static_cast<uint32_t>(used.count()) : 0;
    }
    --s->waiters;
    if (!ok) return sce(kETIMEDOUT);
    s->count -= need_count;
    return PS4_OK;
}

int32_t sceKernelPollSema(KernelSema* sem, int32_t need_count) {
    const auto s = find_sema(sem);
    if (s == nullptr) return sce(kESRCH);
    const std::lock_guard<std::mutex> guard(s->lock);
    if (need_count <= 0 || need_count > s->max) return sce(kEINVAL);
    if (s->count < need_count) return sce(kEBUSY);
    s->count -= need_count;
    return PS4_OK;
}

}  // namespace ps4::libkernel

// ---- Guest entry points -------------------------------------------------------
namespace lk = ps4::libkernel;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceKernelCreateSema(KernelSema** sem, const char* name, uint32_t attr, int32_t init_count,
                                                 int32_t max_count, const void* opt) {
    return ps4::guest_call<&lk::sceKernelCreateSema>("sceKernelCreateSema", sem, name, attr, init_count, max_count, opt);
}
PS4_REGISTER_NID("188x57JYp0g", "sceKernelCreateSema", sceKernelCreateSema);

PS4_API int32_t PS4_SYSV_ABI sceKernelDeleteSema(KernelSema* sem) {
    return ps4::guest_call<&lk::sceKernelDeleteSema>("sceKernelDeleteSema", sem);
}
PS4_REGISTER_NID("R1Jvn8bSCW8", "sceKernelDeleteSema", sceKernelDeleteSema);

PS4_API int32_t PS4_SYSV_ABI sceKernelSignalSema(KernelSema* sem, int32_t signal_count) {
    return ps4::guest_call<&lk::sceKernelSignalSema>("sceKernelSignalSema", sem, signal_count);
}
PS4_REGISTER_NID("4czppHBiriw", "sceKernelSignalSema", sceKernelSignalSema);

PS4_API int32_t PS4_SYSV_ABI sceKernelWaitSema(KernelSema* sem, int32_t need_count, uint32_t* timeout_us) {
    return ps4::guest_call<&lk::sceKernelWaitSema>("sceKernelWaitSema", sem, need_count, timeout_us);
}
PS4_REGISTER_NID("Zxa0VhQVTsk", "sceKernelWaitSema", sceKernelWaitSema);

PS4_API int32_t PS4_SYSV_ABI sceKernelPollSema(KernelSema* sem, int32_t need_count) {
    return ps4::guest_call<&lk::sceKernelPollSema>("sceKernelPollSema", sem, need_count);
}
PS4_REGISTER_NID("12wOHk8ywb0", "sceKernelPollSema", sceKernelPollSema);

}  // extern "C"
