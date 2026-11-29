// Tests for libSceNet (AGENTS.md §4): native API ps4::libSceNet::*.

#include <chrono>
#include <stdexcept>
#include <thread>

#include "ps4/libSceNet.h"
#include "test_framework.hpp"

namespace net = ps4::libSceNet;

TEST_CASE(sceNetInit_and_sceNetTerm) {
    CHECK(!net::is_initialized());
    CHECK_EQ(net::sceNetInit(), PS4_OK);  // sceNetInit
    CHECK(net::is_initialized());
    CHECK_THROWS_WITH(net::sceNetInit(), "already running");
    CHECK_EQ(net::sceNetTerm(), PS4_OK);  // sceNetTerm
    CHECK(!net::is_initialized());
    CHECK_THROWS_WITH(net::sceNetTerm(), "not running");
    CHECK_EQ(net::sceNetInit(), PS4_OK);  // can start again
    CHECK_EQ(net::sceNetTerm(), PS4_OK);
}

TEST_CASE(sceNetPoolCreate_and_sceNetPoolDestroy) {
    const int32_t a = net::sceNetPoolCreate("pool", 0x4000, 0);  // sceNetPoolCreate
    const int32_t b = net::sceNetPoolCreate("other", 0x4000, 0);
    CHECK(a > 0);
    CHECK(b != a);
    CHECK_EQ(net::sceNetPoolDestroy(a), PS4_OK);  // sceNetPoolDestroy
    CHECK_THROWS_WITH(net::sceNetPoolDestroy(a), "does not exist");
    CHECK_EQ(net::sceNetPoolDestroy(b), PS4_OK);
    CHECK_THROWS_WITH(net::sceNetPoolCreate(nullptr, 16, 0), "null name");
    CHECK_THROWS_WITH(net::sceNetPoolCreate("p", 16, 1), "not modelled");
}

TEST_CASE(sceNetEpoll_objects_wait_out_their_timeout_offline) {
    using clock = std::chrono::steady_clock;
    // Bloodborne's subsystems name their epolls ("extnetwork2_udp", "FsnioTCPSocket", ...).
    const int32_t a = net::sceNetEpollCreate("extnetwork2_udp", 0);  // sceNetEpollCreate
    const int32_t b = net::sceNetEpollCreate("FsnioTCPSocket", 0);
    CHECK(a > 0 && b > 0 && a != b);
    CHECK_THROWS_WITH(net::sceNetEpollCreate("x", 1), "not modelled");

    net::EpollEvent ev[4]{};
    CHECK_EQ(net::sceNetEpollWait(a, ev, 4, 0), 0);  // sceNetEpollWait: a poll (Havok, Fsnio)
    auto start = clock::now();
    CHECK_EQ(net::sceNetEpollWait(a, ev, 4, 20 * 1000), 0);  // ExtNetwork2: ms * 1000
    CHECK(clock::now() - start >= std::chrono::milliseconds(15));

    // Errors set the thread's errno and return 0x80410100 | errno.
    *net::sceNetErrnoLoc() = 0;  // sceNetErrnoLoc
    CHECK_EQ(net::sceNetEpollWait(a, ev, 0, 0), static_cast<int32_t>(0x80410116u));  // EINVAL
    CHECK_EQ(*net::sceNetErrnoLoc(), net::kEINVAL);
    CHECK_EQ(net::sceNetEpollWait(a, nullptr, 4, 0), static_cast<int32_t>(0x8041010Eu));  // EFAULT
    CHECK_EQ(net::sceNetEpollWait(a + 100, ev, 4, 0), static_cast<int32_t>(0x80410109u));  // EBADF
    CHECK_EQ(*net::sceNetErrnoLoc(), net::kEBADF);
    net::EpollEvent in{net::kEpollIn | net::kEpollOut, 0, 0, 0x1234};
    CHECK_EQ(net::sceNetEpollControl(a, net::kEpollCtlAdd, 77, &in), static_cast<int32_t>(0x80410109u));  // sceNetEpollControl: no such socket
    CHECK_EQ(net::sceNetEpollControl(a, net::kEpollCtlAdd, 77, nullptr), static_cast<int32_t>(0x8041010Eu));
    CHECK_EQ(net::sceNetEpollControl(a, 9, 77, &in), static_cast<int32_t>(0x80410116u));
    int32_t other_errno = -1;
    std::thread([&] { other_errno = *net::sceNetErrnoLoc(); }).join();
    CHECK_EQ(other_errno, 0);  // errno is per thread

    // Abort wakes a blocked wait with EINTR (ExtNetwork2 ignores errno 4); later waits are normal.
    int32_t woken = 0, woken_errno = 0;
    std::thread waiter([&] {
        woken = net::sceNetEpollWait(a, ev, 4, -1);
        woken_errno = *net::sceNetErrnoLoc();
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_EQ(net::sceNetEpollAbort(a, 1), PS4_OK);  // sceNetEpollAbort
    waiter.join();
    CHECK_EQ(woken, static_cast<int32_t>(0x80410104u));
    CHECK_EQ(woken_errno, net::kEINTR);
    CHECK_EQ(net::sceNetEpollWait(a, ev, 4, 0), 0);

    // Destroying wakes a waiter with EBADF and frees the id.
    std::thread waiter2([&] { woken = net::sceNetEpollWait(b, ev, 1, -1); });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_EQ(net::sceNetEpollDestroy(b), PS4_OK);  // sceNetEpollDestroy
    waiter2.join();
    CHECK_EQ(woken, static_cast<int32_t>(0x80410109u));
    CHECK_EQ(net::sceNetEpollDestroy(b), static_cast<int32_t>(0x80410109u));
    CHECK_EQ(net::sceNetEpollAbort(b, 0), static_cast<int32_t>(0x80410109u));
    CHECK_EQ(net::sceNetEpollDestroy(a), PS4_OK);
}

int main() { return tf::run_all(); }
