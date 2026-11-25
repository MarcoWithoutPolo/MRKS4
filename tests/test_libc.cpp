// Tests for libc. Every implemented function needs coverage here (AGENTS.md §4).
// Behaviour is tested through the native API (ps4::libc::*).

#include <atomic>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "ps4/libc.h"
#include "test_framework.hpp"

namespace libc = ps4::libc;

namespace {

const ps4::NidEntry* find_entry(const char* name) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libc_nid_table(&count);
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].name, name) == 0) return &table[i];
    }
    return nullptr;
}

}  // namespace

TEST_CASE(_init_env_leaves_an_empty_null_terminated_environment) {
    libc::_init_env();
    char** env = libc::environment();
    CHECK(env != nullptr);
    CHECK(env[0] == nullptr);
    libc::_init_env();  // idempotent: crt0 may run it again after a re-exec
    CHECK(libc::environment()[0] == nullptr);

    const ps4::NidEntry* e = find_entry("_init_env");
    CHECK(e != nullptr);
    CHECK(e->implemented);
    CHECK_EQ(std::string(e->nid), std::string("bzQExy189ZI"));
}

namespace {
std::string g_calls;
void PS4_SYSV_ABI handler_a() { g_calls += 'a'; }
void PS4_SYSV_ABI handler_b() { g_calls += 'b'; }
void PS4_SYSV_ABI handler_registers_c();
void PS4_SYSV_ABI handler_c() { g_calls += 'c'; }
void PS4_SYSV_ABI handler_registers_c() {
    g_calls += 'r';
    libc::atexit(&handler_c);  // registered during exit processing: still runs
}
}  // namespace

TEST_CASE(atexit_handlers_run_last_registered_first) {
    g_calls.clear();
    CHECK_EQ(libc::atexit(&handler_a), 0);
    CHECK_EQ(libc::atexit(&handler_registers_c), 0);
    CHECK_EQ(libc::atexit(&handler_b), 0);
    CHECK_EQ(libc::atexit(nullptr), -1);
    libc::run_atexit_handlers();
    CHECK_EQ(g_calls, std::string("brca"));
    libc::run_atexit_handlers();  // the list is consumed
    CHECK_EQ(g_calls, std::string("brca"));
    CHECK(find_entry("atexit")->implemented);
}

namespace {
void PS4_SYSV_ABI dtor(void* arg) { g_calls += *static_cast<const char*>(arg); }
}  // namespace

TEST_CASE(__cxa_atexit_shares_one_lifo_order_with_atexit) {
    g_calls.clear();
    static const char x = 'x', y = 'y';
    int dso = 0;
    CHECK_EQ(libc::cxa_atexit(&dtor, const_cast<char*>(&x), &dso), 0);
    CHECK_EQ(libc::atexit(&handler_a), 0);
    CHECK_EQ(libc::cxa_atexit(&dtor, const_cast<char*>(&y), nullptr), 0);
    CHECK_EQ(libc::cxa_atexit(nullptr, nullptr, nullptr), -1);
    libc::run_atexit_handlers();
    CHECK_EQ(g_calls, std::string("yax"));
    CHECK(find_entry("__cxa_atexit")->implemented);
}

TEST_CASE(_Flt_and_Dbl_tables_hold_float_h_characteristics) {
    // Byte offsets the guest reads directly.
    const auto* f = reinterpret_cast<const unsigned char*>(&ps4__Flt);
    float f_eps = 0, f_max = 0, f_min = 0;
    std::memcpy(&f_eps, f + 0x20, 4);
    std::memcpy(&f_max, f + 0x30, 4);
    std::memcpy(&f_min, f + 0x40, 4);
    CHECK(f_eps == 1.1920929e-07f);
    CHECK(f_max == 3.40282347e+38f);
    CHECK(f_min == 1.17549435e-38f);
    int32_t f_ints[6] = {};
    std::memcpy(f_ints, f, sizeof f_ints);
    CHECK_EQ(f_ints[0], 6);
    CHECK_EQ(f_ints[1], 24);
    CHECK_EQ(f_ints[4], -37);
    CHECK_EQ(f_ints[5], -125);

    const auto* d = reinterpret_cast<const unsigned char*>(&ps4__Dbl);
    double d_eps = 0, d_min = 0;
    std::memcpy(&d_eps, d + 0x20, 8);
    std::memcpy(&d_min, d + 0x40, 8);
    CHECK(d_eps == 2.220446049250313e-16);
    CHECK(d_min == 2.2250738585072014e-308);
    CHECK_EQ(ps4__Dbl.mant_dig, 53);
    CHECK_EQ(ps4__Dbl.max_exp, 1024);

    const ps4::NidEntry* fe = find_entry("_Flt");
    const ps4::NidEntry* de = find_entry("_Dbl");
    CHECK(fe != nullptr && fe->implemented && fe->address == static_cast<void*>(&ps4__Flt));
    CHECK(de != nullptr && de->implemented && de->address == static_cast<void*>(&ps4__Dbl));
}

TEST_CASE(__cxa_guard_acquire_lets_exactly_one_thread_initialize) {
    uint64_t guard = 0;
    std::atomic<int> initializers{0};
    std::atomic<int> saw_done{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&] {
            if (libc::cxa_guard_acquire(&guard) == 1) {
                ++initializers;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));  // others must wait
                libc::cxa_guard_release(&guard);  // __cxa_guard_release
            } else if (reinterpret_cast<uint8_t*>(&guard)[0] != 0) {
                ++saw_done;
            }
        });
    }
    for (auto& th : threads) th.join();
    CHECK_EQ(initializers.load(), 1);
    CHECK_EQ(saw_done.load(), 7);  // nobody returned before the initializer finished
    CHECK_EQ(libc::cxa_guard_acquire(&guard), 0);
    for (const char* n : {"__cxa_guard_acquire", "__cxa_guard_release", "__cxa_guard_abort"}) {
        CHECK(find_entry(n) != nullptr && find_entry(n)->implemented);
    }
}

TEST_CASE(__cxa_guard_abort_lets_another_attempt_run) {
    uint64_t guard = 0;
    CHECK_EQ(libc::cxa_guard_acquire(&guard), 1);
    bool threw = false;
    try {
        libc::cxa_guard_acquire(&guard);  // same thread, initializer still running
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    libc::cxa_guard_abort(&guard);  // the initializer threw
    CHECK_EQ(guard, uint64_t{0});
    CHECK_EQ(libc::cxa_guard_acquire(&guard), 1);  // retry
    libc::cxa_guard_release(&guard);
    CHECK_EQ(libc::cxa_guard_acquire(&guard), 0);
}

TEST_CASE(unimplemented_libc_functions_are_registered_as_stubs) {
    const ps4::NidEntry* e = find_entry("_Stdout");
    CHECK(e != nullptr);
    CHECK(!e->implemented);
}

int main() { return tf::run_all(); }
