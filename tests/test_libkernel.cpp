// Tests for libkernel. Every implemented function needs coverage here (AGENTS.md §4).
// Behaviour is tested through the native API (ps4::libkernel::*), which may throw;
// guest entry points (::sceKernel*) are only exercised on paths that succeed.

#include <chrono>
#include <cstring>
#include <string>

#include "ps4/libkernel.h"
#include "test_framework.hpp"

namespace kernel = ps4::libkernel;

namespace {

const ps4::NidEntry* find_entry(const char* name) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libkernel_nid_table(&count);
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].name, name) == 0) return &table[i];
    }
    return nullptr;
}

}  // namespace

TEST_CASE(sceKernelUsleep_sleeps_at_least_requested_time) {
    const auto start = std::chrono::steady_clock::now();
    CHECK_EQ(kernel::sceKernelUsleep(2000), PS4_OK);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed >= std::chrono::microseconds(2000));
}

TEST_CASE(sceKernelUsleep_zero_returns_immediately) {
    CHECK_EQ(kernel::sceKernelUsleep(0), PS4_OK);
}

TEST_CASE(sceKernelGetProcessTime_is_monotonic_microseconds) {
    const uint64_t t0 = kernel::sceKernelGetProcessTime();
    CHECK_EQ(kernel::sceKernelUsleep(3000), PS4_OK);
    const uint64_t t1 = kernel::sceKernelGetProcessTime();
    CHECK(t1 >= t0 + 3000);
    CHECK(t1 - t0 < 10'000'000);  // sanity: microseconds, not nanoseconds
}

TEST_CASE(guest_entry_points_forward_through_sysv_abi) {
    CHECK_EQ(::sceKernelUsleep(1000), PS4_OK);
    const uint64_t t0 = ::sceKernelGetProcessTime();
    CHECK(::sceKernelGetProcessTime() >= t0);
}

TEST_CASE(unimplemented_functions_fail_loudly) {
    int64_t phys = 0;
    CHECK_THROWS_WITH(kernel::sceKernelAllocateDirectMemory(0, 0, 0x10000, 0x10000, 0, &phys),
                      "UNIMPLEMENTED: libkernel::sceKernelAllocateDirectMemory (nid-pending)");
    void* addr = nullptr;
    CHECK_THROWS_WITH(kernel::sceKernelMapDirectMemory(&addr, 0x10000, 3, 0, 0, 0x10000),
                      "UNIMPLEMENTED: libkernel::sceKernelMapDirectMemory");
}

TEST_CASE(nid_table_lists_implemented_and_stubbed_functions) {
    std::size_t count = 0;
    CHECK(ps4_libkernel_nid_table(&count) != nullptr);
    CHECK(count >= 4);

    const auto* usleep = find_entry("sceKernelUsleep");
    CHECK(usleep != nullptr);
    CHECK(usleep->implemented);
    CHECK(usleep->address != nullptr);
    CHECK_EQ(std::string(usleep->export_name), std::string("sceKernelUsleep"));

    const auto* alloc = find_entry("sceKernelAllocateDirectMemory");
    CHECK(alloc != nullptr);
    CHECK(!alloc->implemented);
}

int main() { return tf::run_all(); }
