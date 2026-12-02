// libkernel: clocks and sleeping (clock_gettime, gettimeofday, nanosleep, ...).
//
// Clock IDs are FreeBSD's. Wall-clock IDs read the host's real time; monotonic / uptime IDs
// read the host's steady clock (it does not jump and keeps counting across the process).
// CPU-time clocks are not modelled and fail loudly. POSIX-named functions return -1 and set
// errno; sce functions return 0x80020000 | errno.

#include <x86intrin.h>

#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>

#include "ps4/libkernel.h"

namespace ps4::libkernel {
namespace {

using namespace std::chrono;

int32_t sce(int32_t err) { return static_cast<int32_t>(kSceKernelErrorBase | static_cast<uint32_t>(err)); }

KernelTimespec to_timespec(nanoseconds ns) {
    const auto s = duration_cast<seconds>(ns);
    return {s.count(), (ns - s).count()};
}

/// 0 or a FreeBSD errno.
int32_t read_clock(int32_t id, KernelTimespec* ts) {
    if (ts == nullptr) return kEFAULT;
    switch (id) {
        case kClockRealtime:
        case kClockRealtimePrecise:
        case kClockRealtimeFast:
            *ts = to_timespec(duration_cast<nanoseconds>(system_clock::now().time_since_epoch()));
            return 0;
        case kClockSecond:
            *ts = {duration_cast<seconds>(system_clock::now().time_since_epoch()).count(), 0};
            return 0;
        case kClockMonotonic:
        case kClockMonotonicPrecise:
        case kClockMonotonicFast:
        case kClockUptime:
        case kClockUptimePrecise:
        case kClockUptimeFast:
            *ts = to_timespec(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()));
            return 0;
        case kClockVirtual:
        case kClockProf:
        case kClockThreadCputime:
        case kClockProctime:
            throw std::runtime_error("clock " + std::to_string(id) + " (CPU time) is not modelled yet");
        default:
            return kEINVAL;
    }
}

int32_t posix(int32_t err) {
    if (err == 0) return 0;
    *errno_location() = err;
    return -1;
}

int32_t sleep_for(const KernelTimespec* req) {
    if (req == nullptr) return kEFAULT;
    if (req->tv_sec < 0 || req->tv_nsec < 0 || req->tv_nsec >= 1000000000) return kEINVAL;
    thread_may_block();
    std::this_thread::sleep_for(seconds(req->tv_sec) + nanoseconds(req->tv_nsec));
    return 0;
}

}  // namespace

int32_t clock_gettime(int32_t clock_id, KernelTimespec* ts) { return posix(read_clock(clock_id, ts)); }
int32_t sceKernelClockGettime(int32_t clock_id, KernelTimespec* ts) {
    const int32_t err = read_clock(clock_id, ts);
    return err == 0 ? PS4_OK : sce(err);
}

namespace {
int32_t clock_resolution(int32_t clock_id, KernelTimespec* res) {
    KernelTimespec probe{};
    const int32_t err = read_clock(clock_id, &probe);  // validates the id
    if (err != 0) return err;
    if (res != nullptr) {
        const auto period = clock_id == kClockSecond ? nanoseconds(seconds(1))
                                                     : duration_cast<nanoseconds>(steady_clock::duration(1));
        *res = to_timespec(period.count() > 0 ? period : nanoseconds(1));
    }
    return 0;
}
}  // namespace

int32_t clock_getres(int32_t clock_id, KernelTimespec* res) { return posix(clock_resolution(clock_id, res)); }
int32_t sceKernelClockGetres(int32_t clock_id, KernelTimespec* res) {
    const int32_t err = clock_resolution(clock_id, res);
    return err == 0 ? PS4_OK : sce(err);
}

int32_t gettimeofday(KernelTimeval* tv, KernelTimezone* tz) {
    if (tv != nullptr) {
        const auto us = duration_cast<microseconds>(system_clock::now().time_since_epoch());
        const auto s = duration_cast<seconds>(us);
        *tv = {s.count(), (us - s).count()};
    }
    if (tz != nullptr) *tz = {0, 0};  // obsolete in FreeBSD: UTC, no DST rule
    return 0;
}
int32_t sceKernelGettimeofday(KernelTimeval* tv) {
    if (tv == nullptr) return sce(kEFAULT);
    gettimeofday(tv, nullptr);
    return PS4_OK;
}

int32_t nanosleep(const KernelTimespec* req, KernelTimespec* rem) {
    const int32_t err = sleep_for(req);
    if (err == 0 && rem != nullptr) *rem = {0, 0};  // never interrupted: no signals are delivered
    return posix(err);
}
int32_t sceKernelNanosleep(const KernelTimespec* req, KernelTimespec* rem) {
    const int32_t err = sleep_for(req);
    if (err == 0 && rem != nullptr) *rem = {0, 0};
    return err == 0 ? PS4_OK : sce(err);
}
int32_t usleep(uint32_t microseconds_) {
    thread_may_block();
    std::this_thread::sleep_for(microseconds(microseconds_));
    return 0;
}
int32_t sceKernelSleep(uint32_t seconds_) {
    thread_may_block();
    std::this_thread::sleep_for(seconds(seconds_));
    return PS4_OK;
}
uint64_t sceKernelReadTsc() { return __rdtsc(); }

namespace {
/// The console clock is UTC: no offset, no DST.
void utc_zone(KernelTimezoneInfo* tz, int32_t* dst_sec) {
    if (tz != nullptr) *tz = KernelTimezoneInfo{};
    if (dst_sec != nullptr) *dst_sec = 0;
}
}  // namespace

int32_t sceKernelConvertUtcToLocaltime(int64_t utc, int64_t* local, KernelTimezoneInfo* tz, int32_t* dst_sec) {
    if (local == nullptr) return sce(kEINVAL);
    *local = utc;
    utc_zone(tz, dst_sec);
    return PS4_OK;
}

int32_t sceKernelConvertLocaltimeToUtc(int64_t local, int32_t /*is_dst*/, int64_t* utc, KernelTimezoneInfo* tz,
                                       int32_t* dst_sec) {
    if (utc == nullptr) return sce(kEINVAL);
    *utc = local;
    utc_zone(tz, dst_sec);
    return PS4_OK;
}

}  // namespace ps4::libkernel

// ---- Guest entry points -------------------------------------------------------------------------
namespace k = ps4::libkernel;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI ps4_clock_gettime(int32_t id, k::KernelTimespec* ts) {
    return ps4::guest_call<&k::clock_gettime>("clock_gettime", id, ts);
}
PS4_REGISTER_NID("lLMT9vJAck0", "clock_gettime", ps4_clock_gettime);

PS4_API int32_t PS4_SYSV_ABI sceKernelClockGettime(int32_t id, k::KernelTimespec* ts) {
    return ps4::guest_call<&k::sceKernelClockGettime>("sceKernelClockGettime", id, ts);
}
PS4_REGISTER_NID("QBi7HCK03hw", "sceKernelClockGettime", sceKernelClockGettime);

PS4_API int32_t PS4_SYSV_ABI ps4_clock_getres(int32_t id, k::KernelTimespec* res) {
    return ps4::guest_call<&k::clock_getres>("clock_getres", id, res);
}
PS4_REGISTER_NID("smIj7eqzZE8", "clock_getres", ps4_clock_getres);

PS4_API int32_t PS4_SYSV_ABI sceKernelClockGetres(int32_t id, k::KernelTimespec* res) {
    return ps4::guest_call<&k::sceKernelClockGetres>("sceKernelClockGetres", id, res);
}
PS4_REGISTER_NID("wRYVA5Zolso", "sceKernelClockGetres", sceKernelClockGetres);

PS4_API int32_t PS4_SYSV_ABI ps4_gettimeofday(k::KernelTimeval* tv, k::KernelTimezone* tz) {
    return ps4::guest_call<&k::gettimeofday>("gettimeofday", tv, tz);
}
PS4_REGISTER_NID("n88vx3C5nW8", "gettimeofday", ps4_gettimeofday);

PS4_API int32_t PS4_SYSV_ABI sceKernelConvertUtcToLocaltime(int64_t utc, int64_t* local, k::KernelTimezoneInfo* tz,
                                                            int32_t* dst_sec) {
    return ps4::guest_call<&k::sceKernelConvertUtcToLocaltime>("sceKernelConvertUtcToLocaltime", utc, local, tz,
                                                               dst_sec);
}
PS4_REGISTER_NID("-o5uEDpN+oY", "sceKernelConvertUtcToLocaltime", sceKernelConvertUtcToLocaltime);

PS4_API int32_t PS4_SYSV_ABI sceKernelConvertLocaltimeToUtc(int64_t local, int32_t is_dst, int64_t* utc,
                                                            k::KernelTimezoneInfo* tz, int32_t* dst_sec) {
    return ps4::guest_call<&k::sceKernelConvertLocaltimeToUtc>("sceKernelConvertLocaltimeToUtc", local, is_dst, utc,
                                                               tz, dst_sec);
}
PS4_REGISTER_NID("0NTHN1NKONI", "sceKernelConvertLocaltimeToUtc", sceKernelConvertLocaltimeToUtc);

PS4_API int32_t PS4_SYSV_ABI sceKernelGettimeofday(k::KernelTimeval* tv) {
    return ps4::guest_call<&k::sceKernelGettimeofday>("sceKernelGettimeofday", tv);
}
PS4_REGISTER_NID("ejekcaNQNq0", "sceKernelGettimeofday", sceKernelGettimeofday);

PS4_API int32_t PS4_SYSV_ABI ps4_nanosleep(const k::KernelTimespec* req, k::KernelTimespec* rem) {
    return ps4::guest_call<&k::nanosleep>("nanosleep", req, rem);
}
PS4_REGISTER_NID("yS8U2TGCe1A", "nanosleep", ps4_nanosleep);

PS4_API int32_t PS4_SYSV_ABI sceKernelNanosleep(const k::KernelTimespec* req, k::KernelTimespec* rem) {
    return ps4::guest_call<&k::sceKernelNanosleep>("sceKernelNanosleep", req, rem);
}
PS4_REGISTER_NID("QvsZxomvUHs", "sceKernelNanosleep", sceKernelNanosleep);

PS4_API int32_t PS4_SYSV_ABI ps4_usleep(uint32_t us) { return ps4::guest_call<&k::usleep>("usleep", us); }
PS4_REGISTER_NID("QcteRwbsnV0", "usleep", ps4_usleep);

PS4_API int32_t PS4_SYSV_ABI sceKernelSleep(uint32_t s) { return ps4::guest_call<&k::sceKernelSleep>("sceKernelSleep", s); }
PS4_REGISTER_NID("-ZR+hG7aDHw", "sceKernelSleep", sceKernelSleep);

PS4_API uint64_t PS4_SYSV_ABI sceKernelReadTsc(void) { return ps4::guest_call<&k::sceKernelReadTsc>("sceKernelReadTsc"); }
PS4_REGISTER_NID("-2IRUCO--PM", "sceKernelReadTsc", sceKernelReadTsc);

}  // extern "C"
