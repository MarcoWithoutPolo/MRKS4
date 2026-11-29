// Tests for libSceFiber (AGENTS.md §4): native API ps4::libSceFiber::* and its NID table.

#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "ps4/libSceFiber.h"
#include "test_framework.hpp"

namespace fb = ps4::libSceFiber;

namespace {

struct FakeSceFiber {
    unsigned char bytes[256];
};

// ---- a counter fiber: returns (argument + 1) to the thread each time it is run -----------
std::vector<uint64_t> g_seen;
void PS4_SYSV_ABI counter_entry(uint64_t arg_on_initialize, uint64_t arg_on_run) {
    g_seen.push_back(arg_on_initialize);
    uint64_t arg = arg_on_run;
    for (;;) {
        g_seen.push_back(arg);
        fb::sceFiberReturnToThread(arg + 1, &arg);
    }
}

// ---- ping-pong: A switches to B, B returns to the thread, A is resumed by sceFiberRun -----
FakeSceFiber g_a, g_b;
uint64_t g_a_resumed_with = 0;
uint64_t g_b_got = 0;
void* g_self_seen = nullptr;
void PS4_SYSV_ABI a_entry(uint64_t, uint64_t arg_on_run) {
    fb::sceFiberGetSelf(&g_self_seen);
    uint64_t back = 0;
    fb::sceFiberSwitch(&g_b, arg_on_run * 10, &back);  // B gets 10 * run argument
    g_a_resumed_with = back;
    fb::sceFiberReturnToThread(back + 1000, nullptr);
    for (;;) fb::sceFiberReturnToThread(0, nullptr);
}
void PS4_SYSV_ABI b_entry(uint64_t, uint64_t arg_on_run) {
    g_b_got = arg_on_run;
    for (;;) fb::sceFiberReturnToThread(arg_on_run + 1, nullptr);
}

// ---- misuse inside a fiber (caught in host-ABI helpers, never through a System V frame) --
std::string g_inner_error;
FakeSceFiber g_m;
// (noinline: inlined into the System V entry below, the try/catch would put an exception
// handler in that frame, which MinGW GCC cannot describe - the optimised build fails to assemble.)
__attribute__((noinline)) std::string run_from_fiber() {
    try {
        fb::sceFiberRun(&g_m, 0, nullptr);
    } catch (const std::exception& e) {
        return e.what();
    }
    return "no error";
}
void PS4_SYSV_ABI misuse_entry(uint64_t, uint64_t) {
    g_inner_error = run_from_fiber();
    for (;;) fb::sceFiberReturnToThread(0, nullptr);
}

}  // namespace

TEST_CASE(sceFiberRun_and_sceFiberReturnToThread_pass_arguments) {
    FakeSceFiber f{};
    std::memset(f.bytes, 0x5A, sizeof f.bytes);
    char stack[0x4000];
    CHECK_EQ(fb::_sceFiberInitializeImpl(&f, "counter", &counter_entry, 7, stack, sizeof stack, nullptr, 0x09500000),
             PS4_OK);
    uint64_t ret = 0;
    CHECK_EQ(fb::sceFiberRun(&f, 5, &ret), PS4_OK);  // first run: entry(7, 5)
    CHECK_EQ(ret, uint64_t{6});
    CHECK_EQ(fb::sceFiberRun(&f, 20, &ret), PS4_OK);  // resumed: ReturnToThread hands back 20
    CHECK_EQ(ret, uint64_t{21});
    CHECK_EQ(fb::sceFiberRun(&f, 30, nullptr), PS4_OK);  // a null arg_on_return is fine
    CHECK(g_seen == (std::vector<uint64_t>{7, 5, 20, 30}));
    // A suspended fiber can be resumed from another thread.
    std::thread([&] { CHECK_EQ(fb::sceFiberRun(&f, 40, &ret), PS4_OK); }).join();
    CHECK_EQ(ret, uint64_t{41});
    for (unsigned char b : f.bytes) CHECK_EQ(b, 0x5A);  // the guest object is only a handle
    CHECK_EQ(fb::sceFiberFinalize(&f), PS4_OK);
    CHECK_THROWS_WITH(fb::sceFiberRun(&f, 0, nullptr), "is not initialized");
    CHECK_THROWS_WITH(fb::sceFiberFinalize(&f), "is not initialized");
}

TEST_CASE(sceFiberSwitch_between_fibers_and_sceFiberGetSelf) {
    CHECK_EQ(fb::_sceFiberInitializeImpl(&g_a, "a", &a_entry, 0, nullptr, 0x8000, nullptr, 0), PS4_OK);
    CHECK_EQ(fb::_sceFiberInitializeImpl(&g_b, "b", &b_entry, 0, nullptr, 0x8000, nullptr, 0), PS4_OK);
    uint64_t ret = 0;
    CHECK_EQ(fb::sceFiberRun(&g_a, 3, &ret), PS4_OK);  // A -> B (30) -> thread (31)
    CHECK(g_self_seen == &g_a);
    CHECK_EQ(g_b_got, uint64_t{30});
    CHECK_EQ(ret, uint64_t{31});
    CHECK_EQ(fb::sceFiberRun(&g_a, 9, &ret), PS4_OK);  // A resumes in its Switch with 9
    CHECK_EQ(g_a_resumed_with, uint64_t{9});
    CHECK_EQ(ret, uint64_t{1009});
    CHECK_EQ(fb::sceFiberFinalize(&g_a), PS4_OK);
    CHECK_EQ(fb::sceFiberFinalize(&g_b), PS4_OK);
}

TEST_CASE(fiber_misuse_fails_loudly) {
    void* self = nullptr;
    CHECK_THROWS_WITH(fb::sceFiberGetSelf(&self), "not called from a fiber");
    CHECK_THROWS_WITH(fb::sceFiberSwitch(&g_m, 0, nullptr), "not called from a fiber");
    CHECK_THROWS_WITH(fb::sceFiberReturnToThread(0, nullptr), "not called from a fiber");
    CHECK_THROWS_WITH(fb::_sceFiberInitializeImpl(&g_m, "m", nullptr, 0, nullptr, 0, nullptr, 0), "null fiber or entry");
    CHECK_EQ(fb::_sceFiberInitializeImpl(&g_m, "m", &misuse_entry, 0, nullptr, 0x4000, nullptr, 0), PS4_OK);
    CHECK_THROWS_WITH(fb::_sceFiberInitializeImpl(&g_m, "m", &misuse_entry, 0, nullptr, 0x4000, nullptr, 0),
                      "already initialized");
    CHECK_EQ(fb::sceFiberRun(&g_m, 0, nullptr), PS4_OK);
    CHECK(g_inner_error.find("called from fiber 'm'") != std::string::npos);
    CHECK_EQ(fb::sceFiberFinalize(&g_m), PS4_OK);
}

TEST_CASE(fiber_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceFiber_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{15});  // libSceFiber NIDs in dynlib.xml
    int implemented = 0;
    for (std::size_t i = 0; i < count; ++i) {
        CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
        if (table[i].implemented) ++implemented;
    }
    CHECK_EQ(implemented, 6);
}

int main() { return tf::run_all(); }
