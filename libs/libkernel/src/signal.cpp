// libkernel: signal masks (sigprocmask / _sigprocmask).
//
// No signal is ever delivered to a relinked title (there is no kill() or alarm, and host
// exceptions are handled by the runtime), so the only state is each thread's signal mask, kept
// the FreeBSD way: a 128-bit sigset_t, signal n is bit n - 1, SIG_BLOCK / SIG_UNBLOCK /
// SIG_SETMASK = 1 / 2 / 3 (FreeBSD sys/signal.h; Linux numbers them differently). SIGKILL (9)
// and SIGSTOP (17) cannot be blocked. The C library saves and restores the mask around
// setjmp / longjmp and critical sections.
//
// POSIX results: 0, or -1 with the thread's errno (__error) set.

#include "ps4/libkernel.h"

namespace ps4::libkernel {
namespace {

thread_local KernelSigset t_mask{};

constexpr uint32_t bit_of(int signo) { return 1u << ((signo - 1) % 32); }
constexpr int word_of(int signo) { return (signo - 1) / 32; }

}  // namespace

int32_t sigprocmask(int32_t how, const KernelSigset* set, KernelSigset* old) {
    const KernelSigset before = t_mask;
    if (set != nullptr) {
        KernelSigset next = before;
        for (int w = 0; w < 4; ++w) {
            switch (how) {
                case kSigBlock: next.bits[w] |= set->bits[w]; break;
                case kSigUnblock: next.bits[w] &= ~set->bits[w]; break;
                case kSigSetmask: next.bits[w] = set->bits[w]; break;
                default:
                    *errno_location() = kEINVAL;
                    return -1;
            }
        }
        next.bits[word_of(kSigKill)] &= ~bit_of(kSigKill);  // never blockable
        next.bits[word_of(kSigStop)] &= ~bit_of(kSigStop);
        t_mask = next;
    }
    if (old != nullptr) *old = before;
    return 0;
}

}  // namespace ps4::libkernel

// ---- Guest entry points -------------------------------------------------------
namespace k = ps4::libkernel;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI ps4_sigprocmask(int32_t how, const k::KernelSigset* set, k::KernelSigset* old) {
    return ps4::guest_call<&k::sigprocmask>("sigprocmask", how, set, old);
}
PS4_REGISTER_NID("aPcyptbOiZs", "sigprocmask", ps4_sigprocmask);

PS4_API int32_t PS4_SYSV_ABI ps4__sigprocmask(int32_t how, const k::KernelSigset* set, k::KernelSigset* old) {
    return ps4::guest_call<&k::sigprocmask>("_sigprocmask", how, set, old);
}
PS4_REGISTER_NID("6xVpy0Fdq+I", "_sigprocmask", ps4__sigprocmask);

}  // extern "C"
