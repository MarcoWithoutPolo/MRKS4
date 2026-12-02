// libkernel: event flags (sceKernelCreateEventFlag / Wait / Set ...).
//
// An event flag is a 64-bit pattern threads wait on: a waiter names bits and whether it needs
// all of them (AND) or any (OR), and may clear bits once satisfied. Attribute and wait-mode
// bits are the SCE_KERNEL_EVF_* values titles pass (for example attribute 0x20 "multiple
// waiters" and wait mode 0x12 "OR, clear all" in the test title). sce functions return
// 0x80020000 | errno.

#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

#include "ps4/libkernel.h"

struct KernelEventFlag {
    std::string name;
    uint32_t attr = 0;
    std::mutex lock;
    std::condition_variable changed;
    uint64_t bits = 0;
    int waiters = 0;
};

namespace ps4::libkernel {
namespace {

int32_t sce(int32_t err) { return static_cast<int32_t>(kSceKernelErrorBase | static_cast<uint32_t>(err)); }

std::mutex g_flags_lock;
std::map<KernelEventFlag*, std::shared_ptr<KernelEventFlag>> g_flags;

std::shared_ptr<KernelEventFlag> find_flag(KernelEventFlag* ef) {
    const std::lock_guard<std::mutex> guard(g_flags_lock);
    const auto it = g_flags.find(ef);
    return it == g_flags.end() ? nullptr : it->second;
}

/// EINVAL for a wait mode that does not name exactly one of AND / OR, or both clear modes.
bool valid_mode(uint32_t mode) {
    if ((mode & ~(kEvfWaitAnd | kEvfWaitOr | kEvfClearAll | kEvfClearPat)) != 0) return false;
    const bool and_mode = (mode & kEvfWaitAnd) != 0, or_mode = (mode & kEvfWaitOr) != 0;
    if (and_mode == or_mode) return false;
    return !((mode & kEvfClearAll) != 0 && (mode & kEvfClearPat) != 0);
}

bool satisfied(uint64_t bits, uint64_t pattern, uint32_t mode) {
    return (mode & kEvfWaitAnd) != 0 ? (bits & pattern) == pattern : (bits & pattern) != 0;
}

void consume(KernelEventFlag& f, uint64_t pattern, uint32_t mode) {
    if ((mode & kEvfClearAll) != 0) f.bits = 0;
    if ((mode & kEvfClearPat) != 0) f.bits &= ~pattern;
}

}  // namespace

int32_t sceKernelCreateEventFlag(KernelEventFlag** ef, const char* name, uint32_t attr, uint64_t init_pattern,
                                 const void* opt) {
    if (ef == nullptr || name == nullptr) throw std::invalid_argument("sceKernelCreateEventFlag: null argument");
    if (opt != nullptr) throw std::runtime_error("sceKernelCreateEventFlag: option parameters are not modelled yet");
    if ((attr & ~(kEvfAttrThFifo | kEvfAttrThPrio | kEvfAttrSingle | kEvfAttrMulti)) != 0 ||
        ((attr & kEvfAttrSingle) != 0 && (attr & kEvfAttrMulti) != 0) ||
        ((attr & kEvfAttrThFifo) != 0 && (attr & kEvfAttrThPrio) != 0)) {
        return sce(kEINVAL);
    }
    auto flag = std::make_shared<KernelEventFlag>();
    flag->name = name;
    flag->attr = attr;
    flag->bits = init_pattern;
    const std::lock_guard<std::mutex> guard(g_flags_lock);
    g_flags.emplace(flag.get(), flag);
    *ef = flag.get();
    return PS4_OK;
}

int32_t sceKernelDeleteEventFlag(KernelEventFlag* ef) {
    const std::lock_guard<std::mutex> guard(g_flags_lock);
    const auto it = g_flags.find(ef);
    if (it == g_flags.end()) return sce(kESRCH);
    {
        const std::lock_guard<std::mutex> flag_guard(it->second->lock);
        if (it->second->waiters != 0) {
            throw std::runtime_error("sceKernelDeleteEventFlag: deleting '" + it->second->name +
                                     "' while threads wait on it is not modelled yet");
        }
    }
    g_flags.erase(it);
    return PS4_OK;
}

int32_t sceKernelSetEventFlag(KernelEventFlag* ef, uint64_t bits) {
    const auto f = find_flag(ef);
    if (f == nullptr) return sce(kESRCH);
    {
        const std::lock_guard<std::mutex> guard(f->lock);
        f->bits |= bits;
    }
    f->changed.notify_all();
    return PS4_OK;
}

int32_t sceKernelClearEventFlag(KernelEventFlag* ef, uint64_t bits) {
    const auto f = find_flag(ef);
    if (f == nullptr) return sce(kESRCH);
    const std::lock_guard<std::mutex> guard(f->lock);
    f->bits &= bits;  // the argument is the pattern of bits to keep
    return PS4_OK;
}

int32_t sceKernelWaitEventFlag(KernelEventFlag* ef, uint64_t pattern, uint32_t mode, uint64_t* result,
                               uint32_t* timeout_us) {
    const auto f = find_flag(ef);
    if (f == nullptr) return sce(kESRCH);
    if (pattern == 0 || !valid_mode(mode)) return sce(kEINVAL);
    std::unique_lock<std::mutex> guard(f->lock);
    if ((f->attr & kEvfAttrMulti) == 0 && f->waiters != 0) return sce(kEPERM);  // single-waiter flag
    ++f->waiters;
    auto ready = [&] { return satisfied(f->bits, pattern, mode); };
    bool ok = true;
    if (!ready()) thread_may_block();
    if (timeout_us == nullptr) {
        f->changed.wait(guard, ready);
    } else {
        const auto start = std::chrono::steady_clock::now();
        ok = f->changed.wait_for(guard, std::chrono::microseconds(*timeout_us), ready);
        const auto used = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
        *timeout_us = ok && used.count() < *timeout_us ? *timeout_us - static_cast<uint32_t>(used.count()) : 0;
    }
    --f->waiters;
    if (result != nullptr) *result = f->bits;
    if (!ok) return sce(kETIMEDOUT);
    consume(*f, pattern, mode);
    return PS4_OK;
}

int32_t sceKernelPollEventFlag(KernelEventFlag* ef, uint64_t pattern, uint32_t mode, uint64_t* result) {
    const auto f = find_flag(ef);
    if (f == nullptr) return sce(kESRCH);
    if (pattern == 0 || !valid_mode(mode)) return sce(kEINVAL);
    const std::lock_guard<std::mutex> guard(f->lock);
    if (result != nullptr) *result = f->bits;
    if (!satisfied(f->bits, pattern, mode)) return sce(kEBUSY);
    consume(*f, pattern, mode);
    return PS4_OK;
}

}  // namespace ps4::libkernel

// ---- Guest entry points -------------------------------------------------------
namespace lk = ps4::libkernel;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceKernelCreateEventFlag(KernelEventFlag** ef, const char* name, uint32_t attr,
                                                      uint64_t init_pattern, const void* opt) {
    return ps4::guest_call<&lk::sceKernelCreateEventFlag>("sceKernelCreateEventFlag", ef, name, attr, init_pattern,
                                                          opt);
}
PS4_REGISTER_NID("BpFoboUJoZU", "sceKernelCreateEventFlag", sceKernelCreateEventFlag);

PS4_API int32_t PS4_SYSV_ABI sceKernelDeleteEventFlag(KernelEventFlag* ef) {
    return ps4::guest_call<&lk::sceKernelDeleteEventFlag>("sceKernelDeleteEventFlag", ef);
}
PS4_REGISTER_NID("8mql9OcQnd4", "sceKernelDeleteEventFlag", sceKernelDeleteEventFlag);

PS4_API int32_t PS4_SYSV_ABI sceKernelSetEventFlag(KernelEventFlag* ef, uint64_t bits) {
    return ps4::guest_call<&lk::sceKernelSetEventFlag>("sceKernelSetEventFlag", ef, bits);
}
PS4_REGISTER_NID("IOnSvHzqu6A", "sceKernelSetEventFlag", sceKernelSetEventFlag);

PS4_API int32_t PS4_SYSV_ABI sceKernelClearEventFlag(KernelEventFlag* ef, uint64_t bits) {
    return ps4::guest_call<&lk::sceKernelClearEventFlag>("sceKernelClearEventFlag", ef, bits);
}
PS4_REGISTER_NID("7uhBFWRAS60", "sceKernelClearEventFlag", sceKernelClearEventFlag);

PS4_API int32_t PS4_SYSV_ABI sceKernelWaitEventFlag(KernelEventFlag* ef, uint64_t pattern, uint32_t mode,
                                                    uint64_t* result, uint32_t* timeout_us) {
    return ps4::guest_call<&lk::sceKernelWaitEventFlag>("sceKernelWaitEventFlag", ef, pattern, mode, result,
                                                        timeout_us);
}
PS4_REGISTER_NID("JTvBflhYazQ", "sceKernelWaitEventFlag", sceKernelWaitEventFlag);

PS4_API int32_t PS4_SYSV_ABI sceKernelPollEventFlag(KernelEventFlag* ef, uint64_t pattern, uint32_t mode,
                                                    uint64_t* result) {
    return ps4::guest_call<&lk::sceKernelPollEventFlag>("sceKernelPollEventFlag", ef, pattern, mode, result);
}
PS4_REGISTER_NID("9lvj5DjHZiA", "sceKernelPollEventFlag", sceKernelPollEventFlag);

}  // extern "C"
