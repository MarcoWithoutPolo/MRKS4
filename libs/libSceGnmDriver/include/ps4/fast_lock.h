#pragma once
// Locks for the paths every draw takes (the renderer, the shader tables): four or five a draw.
// The standard mutexes of this toolchain (winpthreads) cost several times a Windows slim
// reader/writer lock when nobody else holds them, which is the usual case here - together they
// were a few percent of recording. Elsewhere the standard ones serve.
//
// Both work with std::lock_guard. FastRecursiveMutex may be locked again by its holder.

#include <atomic>
#include <cstdint>
#include <mutex>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace ps4::gnm {

#if defined(_WIN32)
class FastMutex {
public:
    FastMutex() = default;
    FastMutex(const FastMutex&) = delete;
    FastMutex& operator=(const FastMutex&) = delete;
    void lock() { AcquireSRWLockExclusive(&lock_); }
    void unlock() { ReleaseSRWLockExclusive(&lock_); }

private:
    SRWLOCK lock_ = SRWLOCK_INIT;
};

class FastRecursiveMutex {
public:
    FastRecursiveMutex() = default;
    FastRecursiveMutex(const FastRecursiveMutex&) = delete;
    FastRecursiveMutex& operator=(const FastRecursiveMutex&) = delete;
    void lock() {
        const uint32_t self = GetCurrentThreadId();
        if (owner_.load(std::memory_order_relaxed) == self) {  // (only its holder can read its own id here)
            ++depth_;
            return;
        }
        AcquireSRWLockExclusive(&lock_);
        owner_.store(self, std::memory_order_relaxed);
        depth_ = 1;
    }
    bool try_lock() {
        const uint32_t self = GetCurrentThreadId();
        if (owner_.load(std::memory_order_relaxed) == self) {
            ++depth_;
            return true;
        }
        if (TryAcquireSRWLockExclusive(&lock_) == 0) return false;
        owner_.store(self, std::memory_order_relaxed);
        depth_ = 1;
        return true;
    }
    void unlock() {
        if (--depth_ != 0) return;
        owner_.store(0, std::memory_order_relaxed);
        ReleaseSRWLockExclusive(&lock_);
    }

private:
    SRWLOCK lock_ = SRWLOCK_INIT;
    std::atomic<uint32_t> owner_{0};  // thread id of the holder, 0 when free
    uint32_t depth_ = 0;              // the holder's locks (touched by the holder only)
};
#else
using FastMutex = std::mutex;
using FastRecursiveMutex = std::recursive_mutex;
#endif

}  // namespace ps4::gnm
