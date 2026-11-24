// Tests for libkernel. Every implemented function needs coverage here (AGENTS.md §4).
// Behaviour is tested through the native API (ps4::libkernel::*), which may throw;
// guest entry points (::sceKernel*) are only exercised on paths that succeed.

#include <chrono>
#include <cstring>
#include <set>
#include <string>
#include <thread>

#include "ps4/libkernel.h"
#include "ps4/libkernel_runtime.h"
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
                      "UNIMPLEMENTED: libkernel::sceKernelAllocateDirectMemory (rTXw65xmLIA)");
    void* addr = nullptr;
    CHECK_THROWS_WITH(kernel::sceKernelMapDirectMemory(&addr, 0x10000, 3, 0, 0, 0x10000),
                      "UNIMPLEMENTED: libkernel::sceKernelMapDirectMemory");
}

TEST_CASE(nid_table_lists_implemented_and_stubbed_functions) {
    std::size_t count = 0;
    CHECK(ps4_libkernel_nid_table(&count) != nullptr);
    CHECK_EQ(count, std::size_t{414});  // libkernel + libScePosix NIDs in dynlib.xml
    const ps4::NidEntry* table = ps4_libkernel_nid_table(nullptr);
    std::set<std::string> nids;
    for (std::size_t i = 0; i < count; ++i) {
        CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});  // no PS4_NID_PENDING left
        nids.insert(table[i].nid);
    }
    CHECK_EQ(nids.size(), count);  // every NID is registered exactly once

    const auto* usleep = find_entry("sceKernelUsleep");
    CHECK(usleep != nullptr);
    CHECK(usleep->implemented);
    CHECK(usleep->address != nullptr);
    CHECK_EQ(std::string(usleep->export_name), std::string("sceKernelUsleep"));
    CHECK_EQ(std::string(usleep->nid), std::string("1jfXLRVzisc"));
    CHECK_EQ(std::string(find_entry("sceKernelGetProcessTime")->nid), std::string("4J2sUJmuHZQ"));

    // libScePosix functions live in libkernel and are exported with a ps4_ prefix.
    const auto* pthread_self = find_entry("pthread_self");
    CHECK(pthread_self != nullptr);
    CHECK(!pthread_self->implemented);
    CHECK_EQ(std::string(pthread_self->export_name), std::string("ps4_pthread_self"));

    const auto* alloc = find_entry("sceKernelAllocateDirectMemory");
    CHECK(alloc != nullptr);
    CHECK(!alloc->implemented);
}

// ---------------------------------------------------------------------------
// Runtime hooks used by relinker output (ps4/runtime_abi.hpp)
// ---------------------------------------------------------------------------
namespace rtk = ps4::libkernel::rt;

TEST_CASE(runtime_applies_import_fixups) {
    std::uint64_t iat[2] = {0x1000, 0x2000};
    std::uint64_t got[2] = {0, 0};
    const ps4::rt::ImportFixup fixups[2] = {
        {reinterpret_cast<std::uintptr_t>(&got[0]), reinterpret_cast<std::uintptr_t>(&iat[1]), 0},
        {reinterpret_cast<std::uintptr_t>(&got[1]), reinterpret_cast<std::uintptr_t>(&iat[0]), 0x10},
    };
    rtk::apply_fixups(fixups, 2);
    CHECK_EQ(got[0], std::uint64_t{0x2000});
    CHECK_EQ(got[1], std::uint64_t{0x1010});
}

TEST_CASE(runtime_thread_pointer_and_static_tls) {
    // TLS image: 4 initialised bytes, 16 bytes total, 8-byte aligned.
    static const std::uint8_t image[4] = {42, 0, 0, 0};
    rtk::set_tls_template(image, sizeof image, 16, 8);
    bool ok = false;
    std::thread([&] {  // a fresh thread gets a fresh TCB from the template
        std::uint8_t* tp = rtk::thread_pointer();
        std::uint64_t self = 0;
        std::memcpy(&self, tp, 8);
        const std::uint64_t offset = ps4::rt::static_tls_offset(16, 8);
        ok = self == reinterpret_cast<std::uintptr_t>(tp) && tp[-static_cast<std::ptrdiff_t>(offset)] == 42 &&
             rtk::thread_pointer() == tp;

        ps4::rt::GuestFrame f{};
        rtk::handle_fs_load(f, ps4::rt::encode_fs_load(11, 0));  // mov r11, fs:[0]
        ok = ok && f.r11 == self;
        rtk::handle_fs_load(f, ps4::rt::encode_fs_load(0, -16));  // mov rax, fs:[-16]
        ok = ok && f.rax == 42;
    }).join();
    CHECK(ok);
}

TEST_CASE(runtime_fs_load_rejects_unmodelled_offsets) {
    ps4::rt::GuestFrame f{};
    CHECK_THROWS_WITH(rtk::handle_fs_load(f, ps4::rt::encode_fs_load(4, 0)), "rsp");
    CHECK_THROWS_WITH(rtk::handle_fs_load(f, ps4::rt::encode_fs_load(0, 0x10000)), "outside the modelled");
}

TEST_CASE(runtime_syscalls) {
    ps4::rt::GuestFrame f{};
    f.rax = 20;  // getpid
    f.rflags = ps4::rt::kFlagCarry;
    rtk::handle_syscall(f, 0);
    CHECK(f.rax != 0);
    CHECK_EQ(f.rflags & ps4::rt::kFlagCarry, std::uint64_t{0});

    f.rax = 9999;
    CHECK_THROWS_WITH(rtk::handle_syscall(f, 0), "UNIMPLEMENTED: libkernel::syscall_9999 (syscall)");
}

TEST_CASE(runtime_start_rejects_foreign_start_info) {
    ps4::rt::StartInfo info{};
    CHECK_THROWS_WITH(rtk::run(&info), "bad StartInfo");
    info.magic = ps4::rt::kStartInfoMagic;
    info.version = ps4::rt::kStartInfoVersion + 1;
    CHECK_THROWS_WITH(rtk::run(&info), "relink the title");
}

int main() { return tf::run_all(); }
