// Tests for libSceNet (AGENTS.md §4): native API ps4::libSceNet::*.

#include <chrono>
#include <stdexcept>
#include <string>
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

TEST_CASE(byte_order_and_address_text) {
    CHECK_EQ(net::sceNetHtons(0x1234), uint16_t{0x3412});
    CHECK_EQ(net::sceNetNtohs(0x3412), uint16_t{0x1234});
    CHECK_EQ(net::sceNetHtonl(0x11223344u), 0x44332211u);
    CHECK_EQ(net::sceNetNtohl(0x44332211u), 0x11223344u);

    uint32_t a = 0;
    CHECK_EQ(net::sceNetInetPton(net::kAfInet, "192.168.1.20", &a), 1);
    const uint8_t* b = reinterpret_cast<const uint8_t*>(&a);
    CHECK(b[0] == 192 && b[1] == 168 && b[2] == 1 && b[3] == 20);  // network order in memory
    CHECK_EQ(net::sceNetInetPton(net::kAfInet, "256.1.1.1", &a), 0);
    CHECK_EQ(net::sceNetInetPton(net::kAfInet, "1.2.3", &a), 0);
    CHECK_EQ(net::sceNetInetPton(net::kAfInet, "1.2.3.4x", &a), 0);
    CHECK_EQ(net::sceNetInetPton(99, "1.2.3.4", &a), static_cast<int32_t>(0x8041012Fu));  // EAFNOSUPPORT
    CHECK_THROWS_WITH(net::sceNetInetPton(net::kAfInet6, "::1", &a), "not modelled");

    char text[16];
    CHECK_EQ(net::sceNetInetPton(net::kAfInet, "10.0.0.255", &a), 1);
    CHECK(net::sceNetInetNtop(net::kAfInet, &a, text, sizeof text) == text);
    CHECK_EQ(std::string(text), std::string("10.0.0.255"));
    *net::sceNetErrnoLoc() = 0;
    CHECK(net::sceNetInetNtop(net::kAfInet, &a, text, 10) == nullptr);  // needs 11 bytes
    CHECK_EQ(*net::sceNetErrnoLoc(), net::kENOSPC);
}

TEST_CASE(sockets_exist_offline_but_reach_nothing) {
    const int32_t tcp = net::sceNetSocket("FsnioTCPSocket", net::kAfInet, net::kSockStream, 0);
    const int32_t udp = net::sceNetSocket("extnetwork2_udp", net::kAfInet, net::kSockDgram, 0);
    CHECK(tcp > 0 && udp > 0 && tcp != udp);
    CHECK_EQ(net::sceNetSocket("x", 99, net::kSockStream, 0), static_cast<int32_t>(0x8041012Fu));  // EAFNOSUPPORT
    CHECK_EQ(net::sceNetSocket("x", net::kAfInet, 42, 0), static_cast<int32_t>(0x80410129u));     // EPROTOTYPE

    net::SockaddrIn remote{16, net::kAfInet, net::sceNetHtons(443), 0, {}};
    CHECK_EQ(net::sceNetInetPton(net::kAfInet, "203.0.113.5", &remote.sin_addr), 1);
    CHECK_EQ(net::sceNetConnect(tcp, &remote, sizeof remote), static_cast<int32_t>(0x80410133u));  // ENETUNREACH
    CHECK_EQ(*net::sceNetErrnoLoc(), net::kENETUNREACH);
    net::SockaddrIn local = remote;
    CHECK_EQ(net::sceNetInetPton(net::kAfInet, "127.0.0.1", &local.sin_addr), 1);
    CHECK_EQ(net::sceNetConnect(tcp, &local, sizeof local), static_cast<int32_t>(0x8041013Du));  // ECONNREFUSED
    CHECK_EQ(net::sceNetConnect(udp, &local, sizeof local), PS4_OK);  // datagram: default peer only
    CHECK_EQ(net::sceNetConnect(udp, &remote, sizeof remote), static_cast<int32_t>(0x80410133u));
    CHECK_EQ(net::sceNetConnect(tcp, &remote, 8), static_cast<int32_t>(0x80410116u));   // EINVAL
    CHECK_EQ(net::sceNetConnect(tcp, nullptr, 16), static_cast<int32_t>(0x8041010Eu));  // EFAULT

    char buf[64];
    CHECK_EQ(net::sceNetRecv(tcp, buf, sizeof buf, 0), static_cast<int32_t>(0x80410139u));  // ENOTCONN
    CHECK_EQ(net::sceNetRecv(udp, buf, sizeof buf, net::kMsgDontwait), static_cast<int32_t>(0x80410123u));  // EAGAIN
    CHECK_THROWS_WITH(net::sceNetRecv(udp, buf, sizeof buf, 0), "would wait forever offline");

    // An epoll can hold a socket; it never becomes ready.
    const int32_t ep = net::sceNetEpollCreate("sockets", 0);
    net::EpollEvent in{net::kEpollIn, 0, 0, 7};
    CHECK_EQ(net::sceNetEpollControl(ep, net::kEpollCtlAdd, udp, &in), PS4_OK);
    CHECK_EQ(net::sceNetEpollControl(ep, net::kEpollCtlAdd, udp, &in), static_cast<int32_t>(0x80410111u));  // EEXIST
    CHECK_EQ(net::sceNetEpollControl(ep, net::kEpollCtlMod, udp, &in), PS4_OK);
    CHECK_EQ(net::sceNetEpollControl(ep, net::kEpollCtlDel, tcp, nullptr), static_cast<int32_t>(0x80410102u));  // ENOENT
    net::EpollEvent ev[2]{};
    CHECK_EQ(net::sceNetEpollWait(ep, ev, 2, 0), 0);
    CHECK_EQ(net::sceNetEpollControl(ep, net::kEpollCtlDel, udp, nullptr), PS4_OK);
    CHECK_EQ(net::sceNetEpollDestroy(ep), PS4_OK);

    CHECK_EQ(net::sceNetSocketClose(tcp), PS4_OK);
    CHECK_EQ(net::sceNetSocketClose(tcp), static_cast<int32_t>(0x80410109u));  // EBADF
    CHECK_EQ(net::sceNetConnect(tcp, &remote, sizeof remote), static_cast<int32_t>(0x80410109u));
    CHECK_EQ(net::sceNetSocketClose(udp), PS4_OK);
}

TEST_CASE(resolver_converts_numeric_names_and_has_no_dns) {
    const int32_t r = net::sceNetResolverCreate("resolver", 1, 0);
    CHECK(r > 0);
    CHECK_THROWS_WITH(net::sceNetResolverCreate("r", 1, 4), "not modelled");
    uint32_t a = 0;
    CHECK_EQ(net::sceNetResolverStartNtoa(r, "192.0.2.7", &a, 0, 0, 0), PS4_OK);
    CHECK_EQ(a, net::sceNetHtonl(0xC0000207u));
    CHECK_EQ(net::sceNetResolverStartNtoa(r, "example.com", &a, 1000000, 3, 0), static_cast<int32_t>(0x804101E1u));
    CHECK_EQ(*net::sceNetErrnoLoc(), net::kResolverENodns);
    CHECK_EQ(net::sceNetResolverStartNtoa(r, nullptr, &a, 0, 0, 0), static_cast<int32_t>(0x80410116u));
    CHECK_EQ(net::sceNetResolverDestroy(r), PS4_OK);
    CHECK_EQ(net::sceNetResolverDestroy(r), static_cast<int32_t>(0x80410109u));
    CHECK_EQ(net::sceNetResolverStartNtoa(r, "192.0.2.7", &a, 0, 0, 0), static_cast<int32_t>(0x80410109u));
}

int main() { return tf::run_all(); }
