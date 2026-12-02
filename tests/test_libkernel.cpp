// Tests for libkernel. Every implemented function needs coverage here (AGENTS.md §4).
// Behaviour is tested through the native API (ps4::libkernel::*), which may throw;
// guest entry points (::sceKernel*) are only exercised on paths that succeed.

#include <x86intrin.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#  include <process.h>
#  define getpid _getpid
#else
#  include <unistd.h>
#endif

#include "ps4/guest_watch.h"
#include "ps4/libkernel.h"
#include "ps4/libkernel_runtime.h"
#include "test_framework.hpp"

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>  // GetModuleHandleW: where the test executable's image starts
#endif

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

TEST_CASE(__stack_chk_guard_is_a_random_data_export) {
    const ps4::NidEntry* e = find_entry("__stack_chk_guard");
    CHECK(e != nullptr);
    CHECK(e->implemented);
    CHECK_EQ(std::string(e->nid), std::string("f7uOxY9mM1U"));
    // The registered address is the variable itself (data), not a function.
    CHECK(e->address == static_cast<void*>(&ps4___stack_chk_guard));
    CHECK(ps4___stack_chk_guard != 0);
    CHECK_EQ(ps4___stack_chk_guard & 0xFF, uint64_t{0});

    std::set<uint64_t> seen;
    for (int i = 0; i < 8; ++i) seen.insert(kernel::make_stack_guard());
    CHECK(seen.size() > 1);  // random, not a constant
    for (uint64_t g : seen) CHECK_EQ(g & 0xFF, uint64_t{0});
}

TEST_CASE(sceKernelGetTscFrequency_matches_rdtsc_against_wall_time) {
    const uint64_t hz = kernel::sceKernelGetTscFrequency();
    CHECK(hz > 100'000'000ull);         // > 100 MHz
    CHECK(hz < 10'000'000'000ull);      // < 10 GHz
    CHECK_EQ(kernel::sceKernelGetTscFrequency(), hz);  // calibrated once
    CHECK_EQ(hz % 1'000'000, uint64_t{0});

    const auto t0 = std::chrono::steady_clock::now();
    const uint64_t c0 = __rdtsc();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const uint64_t c1 = __rdtsc();
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const double tsc = static_cast<double>(c1 - c0) / static_cast<double>(hz);
    CHECK(tsc > wall * 0.9 && tsc < wall * 1.1);
}

TEST_CASE(sceKernelIsProspero_reports_a_ps4) {
    CHECK_EQ(kernel::sceKernelIsProspero(), 0);
    CHECK_EQ(::sceKernelIsProspero(), 0);  // guest entry
    const ps4::NidEntry* e = find_entry("sceKernelIsProspero");
    CHECK(e != nullptr && e->implemented);
    CHECK_EQ(std::string(e->nid), std::string("mpxAdqW7dKY"));
}

TEST_CASE(sceKernelIsNeoMode_reports_a_base_ps4) {
    CHECK_EQ(kernel::sceKernelIsNeoMode(), 0);
    const ps4::NidEntry* e = find_entry("sceKernelIsNeoMode");
    CHECK(e != nullptr && e->implemented);
    CHECK_EQ(std::string(e->nid), std::string("WslcK1FQcGI"));
}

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

TEST_CASE(sceKernelGetProcessTimeCounter_ticks_at_its_frequency) {
    const uint64_t hz = kernel::sceKernelGetProcessTimeCounterFrequency();
    CHECK_EQ(hz, kernel::sceKernelGetTscFrequency());
    CHECK_EQ(::sceKernelGetProcessTimeCounterFrequency(), hz);  // guest entry
    const uint64_t c0 = ::sceKernelGetProcessTimeCounter();
    const uint64_t us0 = kernel::sceKernelGetProcessTime();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const uint64_t c1 = kernel::sceKernelGetProcessTimeCounter();
    const uint64_t us1 = kernel::sceKernelGetProcessTime();
    CHECK(c1 > c0);
    // The counter and the microsecond process clock agree to within 10 %.
    const double counter_us = static_cast<double>(c1 - c0) * 1e6 / static_cast<double>(hz);
    const double clock_us = static_cast<double>(us1 - us0);
    CHECK(counter_us > clock_us * 0.9 && counter_us < clock_us * 1.1);
    // Counted from process start, like sceKernelGetProcessTime.
    const double since_start_us = static_cast<double>(c1) * 1e6 / static_cast<double>(hz);
    CHECK(since_start_us > static_cast<double>(us1) * 0.9 && since_start_us < static_cast<double>(us1) * 1.1 + 1000);
    for (const char* n : {"sceKernelGetProcessTimeCounter", "sceKernelGetProcessTimeCounterFrequency"}) {
        const ps4::NidEntry* e = find_entry(n);
        CHECK(e != nullptr && e->implemented);
    }
}

TEST_CASE(guest_entry_points_forward_through_sysv_abi) {
    CHECK_EQ(::sceKernelUsleep(1000), PS4_OK);
    const uint64_t t0 = ::sceKernelGetProcessTime();
    CHECK(::sceKernelGetProcessTime() >= t0);
}

TEST_CASE(unimplemented_functions_fail_loudly) {
    CHECK_THROWS_WITH(kernel::sceKernelReportUnpatchedFunctionCall(),
                      "UNIMPLEMENTED: libkernel::sceKernelReportUnpatchedFunctionCall (M0z6Dr6TNnM)");
}

TEST_CASE(nid_table_lists_implemented_and_stubbed_functions) {
    std::size_t count = 0;
    CHECK(ps4_libkernel_nid_table(&count) != nullptr);
    // libkernel + libScePosix NIDs in dynlib.xml (414) + libkernel lines in docs/nids_extra.csv (58)
    CHECK_EQ(count, std::size_t{472});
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
    CHECK(pthread_self->implemented);
    CHECK_EQ(std::string(pthread_self->export_name), std::string("ps4_pthread_self"));

    const auto* stub = find_entry("sceKernelReportUnpatchedFunctionCall");  // hand-written stub
    CHECK(stub != nullptr);
    CHECK(!stub->implemented);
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
        rtk::handle_fs_load(f, ps4::rt::encode_fs_address(3, 0x10));  // rbx = fs base + 0x10
        ok = ok && f.rbx == self + 0x10;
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

TEST_CASE(runtime_entry_block_has_the_freebsd_start_layout) {
    const char* argv0 = "eboot.bin";
    const char* argv1 = "-x";
    const char* env0 = "HOME=/";
    const auto b = rtk::build_entry_block(0x400123, {argv0, argv1}, {env0});
    const auto p = [](const char* s) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(s)); };
    const std::vector<std::uint64_t> expected = {
        2, p(argv0), p(argv1), 0,             // argc, argv[], NULL
        p(env0), 0,                           // envp[], NULL
        ps4::rt::kAtPageSize, 0x4000,         // auxv: AT_PAGESZ (16 KiB pages)
        ps4::rt::kAtEntry, 0x400123,          //       AT_ENTRY
        ps4::rt::kAtNull, 0,                  //       AT_NULL
    };
    CHECK(b == expected);
}

namespace {

std::uint64_t g_entry_rdi = 0, g_entry_rsi = 0, g_entry_rdx = 0;
std::uint64_t g_entry_argc = 0;

// Stands in for a guest `_start`: System V, (rdi = block, rsi = cleanup, rdx = cleanup).
int PS4_SYSV_ABI fake_guest_start(std::uint64_t* ap, std::uint64_t rsi, std::uint64_t rdx) {
    g_entry_rdi = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(ap));
    g_entry_rsi = rsi;
    g_entry_rdx = rdx;
    g_entry_argc = ap[0];
    reinterpret_cast<void(PS4_SYSV_ABI*)()>(static_cast<std::uintptr_t>(rsi))();  // atexit target
    return 42;
}

}  // namespace

TEST_CASE(runtime_calls_entry_with_sysv_start_registers) {
    auto block = rtk::build_entry_block(0, {"eboot.bin"}, {});
    const auto entry = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&fake_guest_start));
    CHECK_EQ(rtk::call_guest_entry(entry, block.data()), 42);
    CHECK_EQ(g_entry_rdi, static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(block.data())));
    CHECK_EQ(g_entry_argc, std::uint64_t{1});
    CHECK(g_entry_rsi != 0);
    CHECK_EQ(g_entry_rsi, rtk::guest_cleanup_address());
    CHECK_EQ(g_entry_rdx, g_entry_rsi);  // both conventions get the same cleanup function
}

TEST_CASE(runtime_static_tls_for_several_modules_and___tls_get_addr) {
    // Module 1 (the executable): 4 bytes of 16; module 2 (a bundled PRX): 8 bytes of 32.
    static const std::uint8_t image1[4] = {11, 0, 0, 0};
    static const std::uint8_t image2[8] = {22, 0, 0, 0, 0, 0, 0, 33};
    const std::uint64_t off1 = ps4::rt::static_tls_offset(16, 8);
    const std::uint64_t off2 = ps4::rt::next_static_tls_offset(off1, 32, 16);
    CHECK_EQ(off1, std::uint64_t{16});
    CHECK_EQ(off2, std::uint64_t{48});
    const ps4::rt::TlsModule mods[2] = {
        {static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(image1)), 4, 16, 8, off1},
        {static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(image2)), 8, 32, 16, off2},
    };
    rtk::set_tls_modules(mods, 2);
    bool ok = false;
    std::string error;
    std::thread([&] {
        std::uint8_t* tp = rtk::thread_pointer();
        ok = tp[-16] == 11 && tp[-48] == 22 && tp[-41] == 33 && tp[-40] == 0;  // bss part is zero
        const ps4::rt::TlsIndex m1{1, 0}, m2{2, 7};
        ok = ok && rtk::tls_get_addr(&m1) == tp - 16;  // __tls_get_addr
        ok = ok && rtk::tls_get_addr(&m2) == tp - 48 + 7;
        static_cast<std::uint8_t*>(rtk::tls_get_addr(&m2))[0] = 99;  // per-thread, writable
        ok = ok && tp[-41] == 99;
        ps4::rt::GuestFrame f{};
        rtk::handle_fs_load(f, ps4::rt::encode_fs_load(0, -48));  // the whole static area is visible
        ok = ok && (f.rax & 0xFF) == 22;
        try {
            const ps4::rt::TlsIndex bad{3, 0};
            rtk::tls_get_addr(&bad);
        } catch (const std::out_of_range& e) {
            error = e.what();
        }
    }).join();
    CHECK(ok);
    CHECK(error.find("unknown TLS module 3") != std::string::npos);
    const ps4::rt::TlsIndex past_end{2, 32};
    CHECK_THROWS_WITH(rtk::tls_get_addr(&past_end), "outside TLS module 2");

    // Offsets must grow in module order and fit each block.
    const ps4::rt::TlsModule bad_order[2] = {mods[1], mods[0]};
    CHECK_THROWS_WITH(rtk::set_tls_modules(bad_order, 2), "bad static offset");
    rtk::set_tls_template(nullptr, 0, 0, 1);  // leave a neutral layout for later tests
}

namespace {
std::string g_init_calls;
int PS4_SYSV_ABI module_init_a(std::uint64_t args, const void* argp, const void* start) {
    g_init_calls += (args == 0 && argp == nullptr && start == nullptr) ? "a" : "?";
    return 0;
}
int PS4_SYSV_ABI module_init_b(std::uint64_t, const void*, const void*) {
    g_init_calls += "b";
    return 0;
}
int PS4_SYSV_ABI module_init_fails(std::uint64_t, const void*, const void*) { return static_cast<int>(0x80020016u); }
}  // namespace

TEST_CASE(runtime_runs_module_inits_in_order_and_fails_loudly) {
    static const char name_a[] = "libSceFios2", name_b[] = "libc", name_bad[] = "dlcldr";
    auto addr = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
    const ps4::rt::ModuleInit inits[2] = {
        {addr(reinterpret_cast<const void*>(&module_init_a)), addr(name_a)},
        {addr(reinterpret_cast<const void*>(&module_init_b)), addr(name_b)},
    };
    g_init_calls.clear();
    rtk::run_module_inits(inits, 2);
    CHECK_EQ(g_init_calls, std::string("ab"));
    const ps4::rt::ModuleInit failing[1] = {{addr(reinterpret_cast<const void*>(&module_init_fails)), addr(name_bad)}};
    CHECK_THROWS_WITH(rtk::run_module_inits(failing, 1), "module dlcldr: initializer failed with 0x80020016");
}

TEST_CASE(sceKernelGetProcParam_returns_what_ps4_start_recorded) {
    CHECK(kernel::sceKernelGetProcParam() == nullptr);  // nothing linked in unit tests
    static std::uint8_t block[0x48] = {0x48};
    rtk::set_proc_param(block);
    CHECK(kernel::sceKernelGetProcParam() == block);
    rtk::set_proc_param(nullptr);
}

namespace {
void PS4_SYSV_ABI fake_malloc() {}
}  // namespace

TEST_CASE(_sceKernelRtldSetApplicationHeapAPI_records_the_table) {
    static const void* table[12] = {reinterpret_cast<const void*>(&fake_malloc)};
    CHECK_EQ(kernel::rtld_set_application_heap_api(table), PS4_OK);
    CHECK(kernel::application_heap_api() == table);
    CHECK_THROWS_WITH(kernel::rtld_set_application_heap_api(nullptr), "null table");
    const ps4::NidEntry* e = find_entry("_sceKernelRtldSetApplicationHeapAPI");
    CHECK(e != nullptr && e->implemented);
    CHECK_EQ(std::string(e->nid), std::string("p5EcQeEeJAE"));
}

TEST_CASE(sceKernelGetSanitizerNewReplaceExternal_has_no_table) {
    CHECK(kernel::sceKernelGetSanitizerNewReplaceExternal() == nullptr);
    CHECK(::sceKernelGetSanitizerNewReplaceExternal() == nullptr);  // guest entry, System V
    const ps4::NidEntry* e = find_entry("sceKernelGetSanitizerNewReplaceExternal");
    CHECK(e != nullptr && e->implemented);
    CHECK_EQ(std::string(e->nid), std::string("bnZxYgAFeA0"));
}

TEST_CASE(sceKernelGetSanitizerMallocReplaceExternal_has_no_table) {
    CHECK(kernel::sceKernelGetSanitizerMallocReplaceExternal() == nullptr);
    CHECK(::sceKernelGetSanitizerMallocReplaceExternal() == nullptr);  // guest entry, System V
    const ps4::NidEntry* e = find_entry("sceKernelGetSanitizerMallocReplaceExternal");
    CHECK(e != nullptr && e->implemented);
    CHECK_EQ(std::string(e->nid), std::string("py6L8jiVAN8"));
}

TEST_CASE(sceKernelIsAddressSanitizerEnabled_reports_off) {
    CHECK_EQ(kernel::sceKernelIsAddressSanitizerEnabled(), 0);
    CHECK_EQ(::sceKernelIsAddressSanitizerEnabled(), 0);  // guest entry, System V
    const ps4::NidEntry* e = find_entry("sceKernelIsAddressSanitizerEnabled");
    CHECK(e != nullptr && e->implemented);
    CHECK_EQ(std::string(e->nid), std::string("jh+8XiK4LeE"));
}

namespace {
int32_t PS4_SYSV_ABI fake_coredump_handler(void*) { return 0; }
}  // namespace

TEST_CASE(sceCoredumpRegisterCoredumpHandler_records_the_handler) {
    int tag = 0;
    CHECK_EQ(::sceCoredumpRegisterCoredumpHandler(&fake_coredump_handler, 0x10000, &tag), PS4_OK);  // as God of War
    const kernel::CoredumpHandler h = kernel::coredump_handler();
    CHECK(h.handler == &fake_coredump_handler);
    CHECK_EQ(h.stack_size, uint64_t{0x10000});
    CHECK(h.userdata == &tag);
    CHECK_EQ(kernel::sceCoredumpRegisterCoredumpHandler(nullptr, 0, nullptr), PS4_OK);  // replaced
    CHECK(kernel::coredump_handler().handler == nullptr);
    const ps4::NidEntry* e = find_entry("sceCoredumpRegisterCoredumpHandler");
    CHECK(e != nullptr && e->implemented);
    CHECK_EQ(std::string(e->nid), std::string("8zLSfEfW5AU"));
}

// ---- memory -----------------------------------------------------------------------------
namespace {
int32_t sce_err(int32_t err) { return static_cast<int32_t>(kernel::kSceKernelErrorBase | static_cast<uint32_t>(err)); }
constexpr int32_t kRW = kernel::kProtCpuRead | kernel::kProtCpuWrite;
}  // namespace

TEST_CASE(sceKernelGetDirectMemorySize_and_sceKernelAllocateDirectMemory) {
    CHECK_EQ(kernel::sceKernelGetDirectMemorySize(), std::uint64_t{0x180000000});
    const auto size = static_cast<int64_t>(kernel::sceKernelGetDirectMemorySize());
    int64_t a = -1, b = -1;
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0x4000, 0, 0, &a), PS4_OK);
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0x8000, 0x10000, 3, &b), PS4_OK);
    CHECK(a >= 0 && b >= 0 && a != b);
    CHECK_EQ(a % 0x10000, 0);  // host-view aligned, so each allocation is mappable on its own
    CHECK_EQ(b % 0x10000, 0);
    CHECK(b >= a + 0x4000 || a >= b + 0x8000);  // no overlap

    int64_t out = 0;
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0, 0, 0, &out), sce_err(kernel::kEINVAL));
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0x1000, 0, 0, &out), sce_err(kernel::kEINVAL));
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0x4000, 0x6000, 0, &out), sce_err(kernel::kEINVAL));
    // A window that holds one 64 KiB block: the second request does not fit.
    const int64_t win = 0x100000000;
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(win, win + 0x10000, 0x10000, 0, 0, &out), PS4_OK);
    CHECK_EQ(out, win);
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(win, win + 0x10000, 0x4000, 0, 0, &out), sce_err(kernel::kEAGAIN));
    CHECK_EQ(kernel::sceKernelReleaseDirectMemory(win, 0x10000), PS4_OK);
    CHECK_EQ(kernel::sceKernelReleaseDirectMemory(a, 0x4000), PS4_OK);
    CHECK_EQ(kernel::sceKernelReleaseDirectMemory(b, 0x8000), PS4_OK);
    CHECK_THROWS_WITH(kernel::sceKernelReleaseDirectMemory(b, 0x8000), "nothing is allocated");
}

TEST_CASE(sceKernelCheckedReleaseDirectMemory_needs_the_whole_range_allocated) {
    const auto size = static_cast<int64_t>(kernel::sceKernelGetDirectMemorySize());
    const int64_t win = 0x110000000;  // a window of our own
    int64_t a = -1, b = -1;
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(win, size, 0x10000, 0x10000, 0, &a), PS4_OK);
    CHECK_EQ(a, win);
    // A gap after the allocation: refused, and nothing is released.
    CHECK_THROWS_WITH(kernel::sceKernelCheckedReleaseDirectMemory(a, 0x20000), "is not allocated");
    int32_t type = -1;
    int64_t lo = 0, hi = 0;
    CHECK_EQ(kernel::sceKernelGetDirectMemoryType(a, &type, &lo, &hi), PS4_OK);  // still there
    // Two adjacent allocations covered exactly: released together, mappings with them.
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(win + 0x10000, size, 0x10000, 0x10000, 0, &b), PS4_OK);
    CHECK_EQ(b, win + 0x10000);
    void* v = nullptr;
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&v, 0x10000, kRW, 0, b, 0), PS4_OK);
    CHECK_EQ(kernel::sceKernelCheckedReleaseDirectMemory(a, 0x20000), PS4_OK);
    CHECK_THROWS_WITH(kernel::sceKernelGetDirectMemoryType(b, &type, &lo, &hi), "is not allocated");
    kernel::SceKernelVirtualQueryInfo info{};
    CHECK_EQ(kernel::sceKernelVirtualQuery(v, 0, &info, sizeof info), sce_err(kernel::kEACCES));  // unmapped
    CHECK_EQ(kernel::sceKernelCheckedReleaseDirectMemory(a, 0x1000), sce_err(kernel::kEINVAL));  // not a page
    const ps4::NidEntry* e = find_entry("sceKernelCheckedReleaseDirectMemory");
    CHECK(e != nullptr && e->implemented);
}

TEST_CASE(sceKernelGetPageTableStats_reports_no_limit) {
    int32_t ct = 0, ca = 0, gt = 0, ga = 0;
    CHECK_EQ(kernel::sceKernelGetPageTableStats(&ct, &ca, &gt, &ga), PS4_OK);
    CHECK(ct == kernel::kPageTablePoolUnlimited && ca == ct);
    CHECK(gt == kernel::kPageTablePoolUnlimited && ga == gt);
    CHECK_EQ(kernel::sceKernelGetPageTableStats(&ct, nullptr, &gt, &ga), sce_err(kernel::kEINVAL));
    const ps4::NidEntry* e = find_entry("sceKernelGetPageTableStats");
    CHECK(e != nullptr && e->implemented);
}

TEST_CASE(sceKernelGetDirectMemoryType_reports_the_allocation) {
    const auto size = static_cast<int64_t>(kernel::sceKernelGetDirectMemorySize());
    int64_t a = -1, b = -1;
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0x20000, 0x10000, 3, &a), PS4_OK);
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0x10000, 0x10000, 1, &b), PS4_OK);
    int32_t type = -1;
    int64_t lo = -1, hi = -1;
    CHECK_EQ(kernel::sceKernelGetDirectMemoryType(a + 0x14000, &type, &lo, &hi), PS4_OK);
    CHECK_EQ(type, 3);
    CHECK_EQ(lo, a);
    CHECK_EQ(hi, a + 0x20000);
    CHECK_EQ(kernel::sceKernelGetDirectMemoryType(b, &type, &lo, &hi), PS4_OK);
    CHECK_EQ(type, 1);
    CHECK(lo == b && hi == b + 0x10000);
    CHECK_EQ(kernel::sceKernelGetDirectMemoryType(a, nullptr, &lo, &hi), sce_err(kernel::kEINVAL));
    CHECK_EQ(kernel::sceKernelReleaseDirectMemory(a, 0x20000), PS4_OK);
    CHECK_THROWS_WITH(kernel::sceKernelGetDirectMemoryType(a, &type, &lo, &hi), "is not allocated");
    CHECK_THROWS_WITH(kernel::sceKernelGetDirectMemoryType(-1, &type, &lo, &hi), "is not allocated");
    CHECK_EQ(kernel::sceKernelReleaseDirectMemory(b, 0x10000), PS4_OK);
    const ps4::NidEntry* e = find_entry("sceKernelGetDirectMemoryType");
    CHECK(e != nullptr && e->implemented);
}

TEST_CASE(sceKernelMapDirectMemory_aliases_and_sceKernelQueryMemoryProtection) {
    const auto size = static_cast<int64_t>(kernel::sceKernelGetDirectMemorySize());
    int64_t phys = -1;
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0x20000, 0x10000, 0, &phys), PS4_OK);
    void* v1 = nullptr;
    void* v2 = nullptr;
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&v1, 0x20000, kRW | kernel::kProtGpuRead, 0, phys, 0x10000), PS4_OK);
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&v2, 0x20000, kRW, 0, phys, 0), PS4_OK);
    CHECK(v1 != nullptr && v2 != nullptr && v1 != v2);
    const auto a1 = reinterpret_cast<std::uintptr_t>(v1);
    CHECK(a1 >= 0x200000000ull && a1 < 0x10000000000ull);  // inside the guest arena (< 1 TiB)
    static_cast<volatile std::uint32_t*>(v1)[0x1000] = 0xC0FFEE;  // same physical bytes
    CHECK_EQ(static_cast<volatile std::uint32_t*>(v2)[0x1000], std::uint32_t{0xC0FFEE});

    void* start = nullptr;
    void* end = nullptr;
    int32_t prot = 0;
    CHECK_EQ(kernel::sceKernelQueryMemoryProtection(static_cast<char*>(v1) + 0x5000, &start, &end, &prot), PS4_OK);
    CHECK(start == v1);
    CHECK(end == static_cast<char*>(v1) + 0x20000 - 1);
    CHECK_EQ(prot, kRW | kernel::kProtGpuRead);

    // mprotect splits the range; the GPU-visible part stays host-accessible.
    CHECK_EQ(kernel::sceKernelMprotect(static_cast<char*>(v1) + 0x4000, 0x4000, kernel::kProtCpuRead), PS4_OK);
    CHECK_EQ(kernel::sceKernelQueryMemoryProtection(static_cast<char*>(v1) + 0x4000, &start, &end, &prot), PS4_OK);
    CHECK(start == static_cast<char*>(v1) + 0x4000);
    CHECK(end == static_cast<char*>(v1) + 0x8000 - 1);
    CHECK_EQ(prot, kernel::kProtCpuRead);
    CHECK_EQ(kernel::sceKernelQueryMemoryProtection(static_cast<char*>(v1) + 0x9000, &start, &end, &prot), PS4_OK);
    CHECK(start == static_cast<char*>(v1) + 0x8000);
    CHECK_EQ(prot, kRW | kernel::kProtGpuRead);

    // A fixed mapping that would overwrite another fails with NO_OVERWRITE.
    void* fixed = v1;
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&fixed, 0x10000, kRW, kernel::kMapFlagFixed | kernel::kMapFlagNoOverwrite,
                                              phys, 0),
             sce_err(kernel::kENOMEM));
    void* unmapped = nullptr;
    CHECK_THROWS_WITH(kernel::sceKernelMapDirectMemory(&unmapped, 0x10000, kRW, 0, 0x170000000, 0), "is not allocated");

    // Releasing the memory unmaps both views.
    CHECK_EQ(kernel::sceKernelReleaseDirectMemory(phys, 0x20000), PS4_OK);
    CHECK_THROWS_WITH(kernel::sceKernelQueryMemoryProtection(v1, &start, &end, &prot), "is not in a mapping");
    CHECK_THROWS_WITH(kernel::sceKernelQueryMemoryProtection(v2, &start, &end, &prot), "is not in a mapping");
}

TEST_CASE(sceKernelMapNamedDirectMemory_maps_like_sceKernelMapDirectMemory) {
    const auto size = static_cast<int64_t>(kernel::sceKernelGetDirectMemorySize());
    int64_t phys = -1;
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0x10000, 0x10000, 0, &phys), PS4_OK);
    void* named = nullptr;
    void* plain = nullptr;
    CHECK_EQ(kernel::sceKernelMapNamedDirectMemory(&named, 0x10000, kRW, 0, phys, 0x10000, "gow heap"), PS4_OK);
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&plain, 0x10000, kRW, 0, phys, 0), PS4_OK);
    CHECK(named != nullptr && named != plain);
    static_cast<volatile std::uint32_t*>(named)[4] = 0xFACE;  // aliases the same physical bytes
    CHECK_EQ(static_cast<volatile std::uint32_t*>(plain)[4], std::uint32_t{0xFACE});
    void* unnamed = nullptr;
    CHECK_EQ(kernel::sceKernelMapNamedDirectMemory(&unnamed, 0x10000, kRW, 0, phys, 0, nullptr), PS4_OK);
    CHECK_EQ(kernel::sceKernelMapNamedDirectMemory(&unnamed, 0, kRW, 0, phys, 0, "x"),
             kernel::sceKernelMapDirectMemory(&unnamed, 0, kRW, 0, phys, 0));  // same argument checks
    CHECK_EQ(kernel::sceKernelReleaseDirectMemory(phys, 0x10000), PS4_OK);
    const ps4::NidEntry* e = find_entry("sceKernelMapNamedDirectMemory");
    CHECK(e != nullptr && e->implemented);
}

TEST_CASE(sceKernelVirtualQuery_describes_direct_and_flexible_mappings) {
    const auto size = static_cast<int64_t>(kernel::sceKernelGetDirectMemorySize());
    int64_t phys = -1;
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0x20000, 0x10000, 3, &phys), PS4_OK);
    void* dm = nullptr;
    CHECK_EQ(kernel::sceKernelMapNamedDirectMemory(&dm, 0x20000, kRW, 0, phys, 0, "pool"), PS4_OK);
    char* base = static_cast<char*>(dm);
    CHECK_EQ(kernel::sceKernelMprotect(base + 0x10000, 0x10000, kernel::kProtCpuRead), PS4_OK);

    kernel::SceKernelVirtualQueryInfo info{};
    CHECK_EQ(kernel::sceKernelVirtualQuery(base + 0x14000, 0, &info, sizeof info), PS4_OK);
    CHECK(info.start == base + 0x10000);  // the read-only half
    CHECK(info.end == base + 0x20000);
    CHECK_EQ(info.offset, phys + 0x10000);
    CHECK_EQ(info.protection, kernel::kProtCpuRead);
    CHECK_EQ(info.memory_type, 3);
    CHECK(info.is_direct && !info.is_flexible && info.is_committed && !info.is_stack);
    CHECK_EQ(std::string(info.name), std::string("pool"));

    void* fm = nullptr;
    CHECK_EQ(kernel::sceKernelMapNamedFlexibleMemory(&fm, 0x10000, kRW, 0, "a_rather_long_name_of_more_than_31_chars"),
             PS4_OK);
    CHECK_EQ(kernel::sceKernelVirtualQuery(fm, 0, &info, sizeof info), PS4_OK);
    CHECK(info.start == fm && info.is_flexible && !info.is_direct);
    CHECK_EQ(info.offset, 0);
    CHECK_EQ(std::string(info.name), std::string("a_rather_long_name_of_more_than"));  // 31 kept

    // Unmapped: EACCES, or with FIND_NEXT the next mapping above.
    CHECK_EQ(kernel::sceKernelMunmap(fm, 0x10000), PS4_OK);
    CHECK_EQ(kernel::sceKernelVirtualQuery(fm, 0, &info, sizeof info), sce_err(kernel::kEACCES));
    void* below = reinterpret_cast<void*>(0x100000);  // under the arena: dm is above it
    CHECK_EQ(kernel::sceKernelVirtualQuery(below, kernel::kVirtualQueryFindNext, &info, sizeof info), PS4_OK);
    CHECK(reinterpret_cast<std::uintptr_t>(info.start) > 0x100000);
    CHECK_EQ(kernel::sceKernelVirtualQuery(base, 2, &info, sizeof info), sce_err(kernel::kEINVAL));
    CHECK_EQ(kernel::sceKernelVirtualQuery(base, 0, nullptr, sizeof info), sce_err(kernel::kEINVAL));
    kernel::SceKernelVirtualQueryInfo partial{};
    CHECK_EQ(kernel::sceKernelVirtualQuery(base, 0, &partial, 16), PS4_OK);  // only start/end copied
    CHECK(partial.start == base && partial.protection == 0);
    CHECK_EQ(kernel::sceKernelReleaseDirectMemory(phys, 0x20000), PS4_OK);
    const ps4::NidEntry* e = find_entry("sceKernelVirtualQuery");
    CHECK(e != nullptr && e->implemented);
}

TEST_CASE(sceKernelUuidCreate_makes_distinct_random_uuids) {
    kernel::KernelUuid a{}, b{};
    CHECK_EQ(kernel::sceKernelUuidCreate(&a), PS4_OK);  // sceKernelUuidCreate
    CHECK_EQ(kernel::sceKernelUuidCreate(&b), PS4_OK);
    CHECK(std::memcmp(&a, &b, sizeof a) != 0);
    for (const auto& u : {a, b}) {
        CHECK_EQ(u.time_hi_and_version >> 12, 4);            // version 4
        CHECK_EQ(u.clock_seq_hi_and_reserved & 0xC0, 0x80);  // RFC 4122 variant
    }
    CHECK_EQ(kernel::sceKernelUuidCreate(nullptr), sce_err(kernel::kEFAULT));
}

TEST_CASE(sceKernelGetGPI_reports_no_development_kit_switches) {
    CHECK_EQ(kernel::sceKernelGetGPI(), uint64_t{0});  // sceKernelGetGPI: a retail console
}

TEST_CASE(sceKernelMtypeprotect_sets_protection_and_memory_type) {
    const auto size = static_cast<int64_t>(kernel::sceKernelGetDirectMemorySize());
    int64_t phys = -1;
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0x40000, 0x10000, 10, &phys), PS4_OK);
    void* dm = nullptr;
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&dm, 0x40000, kernel::kProtCpuRead, 0, phys, 0), PS4_OK);
    char* base = static_cast<char*>(dm);
    // God of War's allocator: type 3 (WC_GARLIC) with CPU + GPU read/write, from a 16 KiB page.
    const int32_t rw_all = kernel::kProtCpuRead | kernel::kProtCpuWrite | kernel::kProtGpuRead | kernel::kProtGpuWrite;
    CHECK_EQ(kernel::sceKernelMtypeprotect(base + 0x10000, 0x10000, 3, rw_all), PS4_OK);  // sceKernelMtypeprotect
    base[0x10000] = 1;  // writable now
    base[0x1FFFF] = 2;
    kernel::SceKernelVirtualQueryInfo info{};
    CHECK_EQ(kernel::sceKernelVirtualQuery(base + 0x14000, 0, &info, sizeof info), PS4_OK);
    CHECK(info.start == base + 0x10000 && info.end == base + 0x20000);
    CHECK_EQ(info.memory_type, 3);
    CHECK_EQ(info.protection, rw_all);
    CHECK_EQ(info.offset, phys + 0x10000);
    // Around it: the allocation's own type and the old protection.
    CHECK_EQ(kernel::sceKernelVirtualQuery(base, 0, &info, sizeof info), PS4_OK);
    CHECK(info.start == base && info.end == base + 0x10000);
    CHECK_EQ(info.memory_type, 10);
    CHECK_EQ(kernel::sceKernelVirtualQuery(base + 0x30000, 0, &info, sizeof info), PS4_OK);
    CHECK(info.start == base + 0x20000 && info.end == base + 0x40000);
    CHECK_EQ(info.memory_type, 10);
    // A second type inside the first splits it; the same protection still splits by type.
    CHECK_EQ(kernel::sceKernelMtypeprotect(base + 0x18000, 0x4000, 0, rw_all), PS4_OK);
    CHECK_EQ(kernel::sceKernelVirtualQuery(base + 0x18000, 0, &info, sizeof info), PS4_OK);
    CHECK(info.start == base + 0x18000 && info.end == base + 0x1C000 && info.memory_type == 0);
    CHECK_EQ(kernel::sceKernelVirtualQuery(base + 0x1C000, 0, &info, sizeof info), PS4_OK);
    CHECK(info.start == base + 0x1C000 && info.end == base + 0x20000 && info.memory_type == 3);
    CHECK_EQ(kernel::sceKernelMtypeprotect(base, 0x4000, 11, rw_all), sce_err(kernel::kEINVAL));
    CHECK_EQ(kernel::sceKernelMtypeprotect(base + 1, 0x4000, 3, rw_all), sce_err(kernel::kEINVAL));
    CHECK_EQ(kernel::sceKernelMtypeprotect(base + 0x40000, 0x4000, 3, rw_all), sce_err(kernel::kENOMEM));
    CHECK_EQ(kernel::sceKernelReleaseDirectMemory(phys, 0x40000), PS4_OK);
}

namespace {
int g_static_buffer[64];  // a static buffer of the executable, like God of War's
int static_function() { return 1; }
}  // namespace

TEST_CASE(sceKernelVirtualQuery_reports_the_executables_own_segments) {
#if defined(_WIN32)
    // God of War queries the first and last byte of a static buffer and asserts on EACCES.
    kernel::SceKernelVirtualQueryInfo info{};
    std::memset(&info, 0xAB, sizeof info);
    const char* first = reinterpret_cast<const char*>(g_static_buffer);
    const char* last = first + sizeof g_static_buffer - 1;
    CHECK_EQ(kernel::sceKernelVirtualQuery(first, 0, &info, sizeof info), PS4_OK);
    CHECK(info.start <= first && last < info.end);
    CHECK_EQ(info.protection, kernel::kProtCpuRead | kernel::kProtCpuWrite);
    CHECK(info.is_committed && !info.is_direct && !info.is_flexible && !info.is_stack);
    CHECK_EQ(info.offset, 0);
    CHECK_EQ(info.name[0], '\0');
    CHECK_EQ(kernel::sceKernelVirtualQuery(last, 0, &info, sizeof info), PS4_OK);
    // Code is executable.
    const auto* code = reinterpret_cast<const char*>(&static_function);
    CHECK_EQ(kernel::sceKernelVirtualQuery(code, 0, &info, sizeof info), PS4_OK);
    CHECK((info.protection & kernel::kProtCpuExec) != 0);
    CHECK(info.start <= code && code < info.end);
    // FIND_NEXT from just below the image finds its first section; above every mapping, EACCES.
    const auto image = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    CHECK_EQ(kernel::sceKernelVirtualQuery(reinterpret_cast<void*>(image - 1), kernel::kVirtualQueryFindNext, &info,
                                           sizeof info),
             PS4_OK);
    CHECK(reinterpret_cast<std::uintptr_t>(info.start) > image);  // past the headers
    CHECK_EQ(kernel::sceKernelVirtualQuery(reinterpret_cast<void*>(image), 0, &info, sizeof info),
             sce_err(kernel::kEACCES));  // the PE headers are not a segment
#endif
    CHECK_EQ(static_function(), 1);
}

TEST_CASE(sceKernelBatchMap_maps_and_unmaps_slots_of_a_reserved_range) {
    // God of War's PRT streaming: 256 KiB slots in a reserved aperture, direct memory of type 3
    // with CPU + GPU read/write mapped in (operation 0) and unmapped (operation 1) in batches.
    void* r = nullptr;
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&r, 0x1000000, kernel::kMapFlagNoOverwrite, 0x4000), PS4_OK);
    char* base = static_cast<char*>(r);
    const auto size = static_cast<int64_t>(kernel::sceKernelGetDirectMemorySize());
    int64_t phys = -1;
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0x100000, 0x10000, 3, &phys), PS4_OK);
    const int32_t prot = kernel::kProtCpuRead | kernel::kProtCpuWrite | kernel::kProtGpuRead | kernel::kProtGpuWrite;
    kernel::KernelBatchMapEntry map[2]{};
    for (int i = 0; i < 2; ++i) {
        map[i].start = base + i * 0x40000;
        map[i].offset = phys + i * 0x40000;
        map[i].length = 0x40000;
        map[i].protection = static_cast<uint8_t>(prot);
        map[i].type = 3;
        map[i].operation = kernel::kBatchMapOpMapDirect;
    }
    CHECK_EQ(kernel::sceKernelBatchMap(map, 2, nullptr), PS4_OK);  // sceKernelBatchMap; God of War passes NULL
    base[0] = 7;
    base[0x7FFFF] = 9;
    kernel::SceKernelVirtualQueryInfo info{};
    CHECK_EQ(kernel::sceKernelVirtualQuery(base + 0x40000, 0, &info, sizeof info), PS4_OK);
    CHECK(info.is_direct && info.memory_type == 3 && info.protection == prot);
    CHECK_EQ(info.offset, phys + 0x40000);

    // Unmap the first slot (its protection / type bytes are left as garbage, as the title does).
    kernel::KernelBatchMapEntry unmap{};
    unmap.start = base;
    unmap.length = 0x40000;
    unmap.protection = 0xEE;
    unmap.type = 0xEE;
    unmap.operation = kernel::kBatchMapOpUnmap;
    int32_t done = -1;
    CHECK_EQ(kernel::sceKernelBatchMap(&unmap, 1, &done), PS4_OK);
    CHECK_EQ(done, 1);
    CHECK_EQ(kernel::sceKernelVirtualQuery(base + 0x40000, 0, &info, sizeof info), PS4_OK);  // the other stays
    // ... and map the slot again: the same physical memory still holds what was written.
    CHECK_EQ(kernel::sceKernelBatchMap(map, 1, &done), PS4_OK);
    CHECK_EQ(base[0], 7);
    CHECK_EQ(kernel::sceKernelBatchMap(nullptr, 0, &done), PS4_OK);  // an empty batch
    CHECK_EQ(done, 0);

    // The first failure stops the batch; *processed counts what was done before it.
    kernel::KernelBatchMapEntry bad[2] = {unmap, unmap};
    bad[1].start = base + 1;  // not page aligned
    CHECK_EQ(kernel::sceKernelBatchMap(bad, 2, &done), sce_err(kernel::kEINVAL));
    CHECK_EQ(done, 1);
    CHECK_EQ(kernel::sceKernelBatchMap(nullptr, 1, &done), sce_err(kernel::kEINVAL));
    CHECK_EQ(kernel::sceKernelBatchMap(map, -1, &done), sce_err(kernel::kEINVAL));
    kernel::KernelBatchMapEntry protect = unmap;
    protect.operation = 2;
    CHECK_THROWS_WITH(kernel::sceKernelBatchMap(&protect, 1, &done), "operation 2 is not modelled");
    unmap.start = base + 0x40000;
    CHECK_EQ(kernel::sceKernelBatchMap(&unmap, 1, nullptr), PS4_OK);
    CHECK_EQ(kernel::sceKernelReleaseDirectMemory(phys, 0x100000), PS4_OK);
}

TEST_CASE(direct_memory_maps_16k_aligned_pages_through_placeholder_views) {
#if defined(_WIN32)
    // God of War's PRT streaming: a reserved aperture, 256 KiB slots, physical pages that are
    // only 16 KiB aligned (0x18000 / 0x2c000 / 0x40000 long), type 3, CPU + GPU read/write.
    void* r = nullptr;
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&r, 0x1000000, kernel::kMapFlagNoOverwrite, 0x4000), PS4_OK);
    char* base = static_cast<char*>(r);
    const auto size = static_cast<int64_t>(kernel::sceKernelGetDirectMemorySize());
    int64_t phys = -1;
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0x100000, 0x10000, 3, &phys), PS4_OK);
    const int32_t prot = kernel::kProtCpuRead | kernel::kProtCpuWrite | kernel::kProtGpuRead | kernel::kProtGpuWrite;
    const int32_t fixed = kernel::kMapFlagFixed | kernel::kMapFlagNoOverwrite;

    // The whole allocation through an ordinary view, to see aliasing.
    void* whole = nullptr;
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&whole, 0x100000, prot, 0, phys, 0), PS4_OK);
    auto* w = static_cast<unsigned char*>(whole);
    for (int i = 0; i < 0x100000; i += 0x4000) w[i] = static_cast<unsigned char>(i >> 14);

    void* slot0 = base;
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&slot0, 0x18000, prot, fixed, phys + 0x8000, 0), PS4_OK);
    CHECK(slot0 == base);
    CHECK_EQ(int{static_cast<unsigned char>(base[0])}, 2);       // physical page 0x8000
    CHECK_EQ(int{static_cast<unsigned char>(base[0x4000])}, 3);  // 0xC000
    base[0x4001] = 0x77;
    CHECK_EQ(int{w[0xC001]}, 0x77);  // live aliasing: the same physical memory
    kernel::SceKernelVirtualQueryInfo info{};
    CHECK_EQ(kernel::sceKernelVirtualQuery(base + 0x4000, 0, &info, sizeof info), PS4_OK);
    CHECK(info.start == base && info.end == base + 0x18000 && info.is_direct);
    CHECK_EQ(info.offset, phys + 0x8000);
    CHECK_EQ(kernel::sceKernelVirtualQuery(base + 0x18000, 0, &info, sizeof info), PS4_OK);  // rest of the hull
    CHECK(!info.is_committed && info.start == base + 0x18000);

    // A second slot, and a 16 KiB-aligned fixed address.
    void* slot1 = base + 0x40000;
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&slot1, 0x2c000, prot, fixed, phys + 0x2c000, 0), PS4_OK);
    CHECK_EQ(int{static_cast<unsigned char>(base[0x40000])}, 0xB);
    void* odd = base + 0x84000;
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&odd, 0x4000, prot, fixed, phys + 0x40000, 0), PS4_OK);
    CHECK_EQ(int{static_cast<unsigned char>(base[0x84000])}, 0x10);
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&odd, 0x4000, prot, fixed, phys, 0), sce_err(kernel::kENOMEM));  // taken

    // Unmap slot 0, map another page there: the placeholder is reused.
    CHECK_EQ(kernel::sceKernelMunmap(base, 0x18000), PS4_OK);
    CHECK_EQ(kernel::sceKernelVirtualQuery(base, 0, &info, sizeof info), sce_err(kernel::kEACCES));
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&slot0, 0x18000, prot, fixed, phys + 0x4000, 0), PS4_OK);
    CHECK_EQ(int{static_cast<unsigned char>(base[0])}, 1);
    CHECK_EQ(int{static_cast<unsigned char>(base[0x8001])}, 0x77);  // 0x4000 + 0x8001 = 0xC001

    // Releasing the whole range leaves no host placeholders behind: it can be reserved again.
    CHECK_EQ(kernel::sceKernelMunmap(base, 0x1000000), PS4_OK);
    void* again = base;
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&again, 0x1000000, fixed, 0), PS4_OK);
    CHECK(again == base);
    CHECK_EQ(kernel::sceKernelMunmap(base, 0x1000000), PS4_OK);
    CHECK_EQ(kernel::sceKernelReleaseDirectMemory(phys, 0x100000), PS4_OK);
#endif
}

TEST_CASE(sceKernelReserveVirtualRange_holds_space_for_fixed_mappings) {
    constexpr uint64_t kGiB = 0x40000000;
    void* r = nullptr;
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&r, kGiB, kernel::kMapFlagNoOverwrite, 0x4000), PS4_OK);
    char* base = static_cast<char*>(r);
    CHECK(reinterpret_cast<std::uintptr_t>(base) >= 0x200000000ull);
    kernel::SceKernelVirtualQueryInfo info{};
    CHECK_EQ(kernel::sceKernelVirtualQuery(base + 0x100000, 0, &info, sizeof info), PS4_OK);
    CHECK(info.start == base && info.end == base + kGiB);
    CHECK(!info.is_committed && !info.is_direct && !info.is_flexible);
    CHECK_EQ(info.protection, 0);

    // A non-fixed mapping lands outside the reserved range.
    void* other = nullptr;
    CHECK_EQ(kernel::sceKernelMapNamedFlexibleMemory(&other, 0x10000, kRW, 0, "outside"), PS4_OK);
    const auto o = reinterpret_cast<std::uintptr_t>(other), b = reinterpret_cast<std::uintptr_t>(base);
    CHECK(o + 0x10000 <= b || o >= b + kGiB);

    // Fixed direct memory in the middle, fixed flexible memory at the start.
    const auto size = static_cast<int64_t>(kernel::sceKernelGetDirectMemorySize());
    int64_t phys = -1;
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0x20000, 0x10000, 0, &phys), PS4_OK);
    void* dm = base + 0x200000;
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&dm, 0x20000, kRW, kernel::kMapFlagFixed | kernel::kMapFlagNoOverwrite,
                                              phys, 0),
             PS4_OK);
    CHECK(dm == base + 0x200000);
    static_cast<volatile std::uint32_t*>(dm)[0] = 0x600D;
    CHECK_EQ(static_cast<volatile std::uint32_t*>(dm)[0], std::uint32_t{0x600D});
    void* fm = base;
    CHECK_EQ(kernel::sceKernelMapNamedFlexibleMemory(&fm, 0x10000, kRW, kernel::kMapFlagFixed, "head"), PS4_OK);
    CHECK(fm == base);
    static_cast<volatile char*>(fm)[1] = 7;

    // What is left stays reserved, in pieces around the mappings.
    CHECK_EQ(kernel::sceKernelVirtualQuery(base + 0x100000, 0, &info, sizeof info), PS4_OK);
    CHECK(info.start == base + 0x10000 && info.end == base + 0x200000 && !info.is_committed);
    CHECK_EQ(kernel::sceKernelVirtualQuery(base + 0x300000, 0, &info, sizeof info), PS4_OK);
    CHECK(info.start == base + 0x220000 && info.end == base + kGiB && !info.is_committed);
    CHECK_EQ(kernel::sceKernelVirtualQuery(dm, 0, &info, sizeof info), PS4_OK);
    CHECK(info.is_direct && info.is_committed);

    // An existing mapping inside is not a reservation: NO_OVERWRITE refuses it.
    void* again = base + 0x200000;
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&again, 0x10000, kRW, kernel::kMapFlagFixed | kernel::kMapFlagNoOverwrite,
                                              phys, 0),
             sce_err(kernel::kENOMEM));
    // A fixed reservation over taken space: ENOMEM with NO_OVERWRITE.
    void* over = base;
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&over, 0x10000, kernel::kMapFlagFixed | kernel::kMapFlagNoOverwrite, 0),
             sce_err(kernel::kENOMEM));
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&over, 0x1000, 0, 0), sce_err(kernel::kEINVAL));  // not a page

    CHECK_EQ(kernel::sceKernelMunmap(fm, 0x10000), PS4_OK);
    CHECK_EQ(kernel::sceKernelMunmap(other, 0x10000), PS4_OK);
    CHECK_EQ(kernel::sceKernelReleaseDirectMemory(phys, 0x20000), PS4_OK);  // unmaps dm
    CHECK_EQ(kernel::sceKernelMunmap(base + 0x10000, 0x200000 - 0x10000), PS4_OK);
    CHECK_EQ(kernel::sceKernelMunmap(base + 0x220000, kGiB - 0x220000), PS4_OK);
    CHECK_EQ(kernel::sceKernelVirtualQuery(base + 0x300000, 0, &info, sizeof info), sce_err(kernel::kEACCES));
    // The space is free again: a fixed reservation there succeeds.
    void* back = base;
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&back, kGiB, kernel::kMapFlagFixed, 0), PS4_OK);
    CHECK_EQ(kernel::sceKernelMunmap(back, kGiB), PS4_OK);
    const ps4::NidEntry* e = find_entry("sceKernelReserveVirtualRange");
    CHECK(e != nullptr && e->implemented);
}

TEST_CASE(flexible_memory_commits_in_place_inside_a_reservation) {
    // God of War's guard-paged block: reserve 0x24000, name it, map 0x1C000 of flexible memory
    // at +0x4000 (16 KiB aligned, not 64 KiB), leaving guard pages on both sides.
    void* r = nullptr;
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&r, 0x24000, 0, 0x4000), PS4_OK);
    char* base = static_cast<char*>(r);
    CHECK_EQ(kernel::sceKernelSetVirtualRangeName(base, 0x4000, "guard"), PS4_OK);
    void* fm = base + 0x4000;
    CHECK_EQ(kernel::sceKernelMapNamedFlexibleMemory(&fm, 0x1C000, kRW, kernel::kMapFlagFixed, "stack"), PS4_OK);
    CHECK(fm == base + 0x4000);
    static_cast<volatile char*>(fm)[0] = 1;
    static_cast<volatile char*>(fm)[0x1C000 - 1] = 2;
    kernel::SceKernelVirtualQueryInfo info{};
    CHECK_EQ(kernel::sceKernelVirtualQuery(fm, 0, &info, sizeof info), PS4_OK);
    CHECK(info.start == base + 0x4000 && info.end == base + 0x20000);
    CHECK(info.is_flexible && info.is_committed);
    CHECK_EQ(std::string(info.name), std::string("stack"));
    CHECK_EQ(kernel::sceKernelVirtualQuery(base, 0, &info, sizeof info), PS4_OK);  // the leading guard
    CHECK(info.start == base && info.end == base + 0x4000 && !info.is_committed);
    CHECK_EQ(std::string(info.name), std::string("guard"));
    CHECK_EQ(kernel::sceKernelVirtualQuery(base + 0x20000, 0, &info, sizeof info), PS4_OK);  // the trailing one
    CHECK(info.start == base + 0x20000 && !info.is_committed);
    // mprotect works at page granularity inside it.
    CHECK_EQ(kernel::sceKernelMprotect(base + 0x4000, 0x4000, kernel::kProtCpuRead), PS4_OK);
    // Direct memory cannot be carved out of a region that already holds committed memory.
    void* dm = base;
    const auto size = static_cast<int64_t>(kernel::sceKernelGetDirectMemorySize());
    int64_t phys = -1;
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0x10000, 0x10000, 0, &phys), PS4_OK);
    void* r2 = nullptr;
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&r2, 0x40000, 0, 0), PS4_OK);
    void* f2 = static_cast<char*>(r2) + 0x4000;
    CHECK_EQ(kernel::sceKernelMapNamedFlexibleMemory(&f2, 0x4000, kRW, kernel::kMapFlagFixed, nullptr), PS4_OK);
    dm = static_cast<char*>(r2) + 0x20000;
    CHECK_THROWS_WITH(kernel::sceKernelMapDirectMemory(&dm, 0x10000, kRW, kernel::kMapFlagFixed, phys, 0),
                      "already holds flexible memory");
    // One munmap over all pieces releases the block; the host space is free again.
    CHECK_EQ(kernel::sceKernelMunmap(base, 0x24000), PS4_OK);
    CHECK_EQ(kernel::sceKernelVirtualQuery(fm, 0, &info, sizeof info), sce_err(kernel::kEACCES));
    void* again = base;
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&again, 0x24000, kernel::kMapFlagFixed, 0), PS4_OK);
    CHECK_EQ(kernel::sceKernelMunmap(again, 0x24000), PS4_OK);
    // Unmapping the flexible piece alone frees it; the reserved rest is released with the last piece.
    CHECK_EQ(kernel::sceKernelMunmap(f2, 0x4000), PS4_OK);
    CHECK_EQ(kernel::sceKernelVirtualQuery(f2, 0, &info, sizeof info), sce_err(kernel::kEACCES));
    CHECK_EQ(kernel::sceKernelMunmap(r2, 0x4000), PS4_OK);
    CHECK_EQ(kernel::sceKernelMunmap(static_cast<char*>(r2) + 0x8000, 0x38000), PS4_OK);
    void* again2 = r2;
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&again2, 0x40000, kernel::kMapFlagFixed, 0), PS4_OK);
    CHECK_EQ(kernel::sceKernelMunmap(again2, 0x40000), PS4_OK);
    CHECK_EQ(kernel::sceKernelReleaseDirectMemory(phys, 0x10000), PS4_OK);
}

TEST_CASE(sceKernelReserveVirtualRange_takes_a_free_hint) {
    // Two free spots, the lower first; with both free again, a hint at the upper one must win
    // over the first fit. (Fixed hints such as God of War's 0x1000000000 are not tested: host
    // ASLR may already hold part of a 472 GiB range.)
    constexpr uint64_t kGiB = 0x40000000;
    void* low = nullptr;
    void* high = nullptr;
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&low, kGiB, 0, 0), PS4_OK);
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&high, kGiB, 0, 0), PS4_OK);
    CHECK_EQ(kernel::sceKernelMunmap(low, kGiB), PS4_OK);
    CHECK_EQ(kernel::sceKernelMunmap(high, kGiB), PS4_OK);
    void* r = high;
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&r, kGiB, kernel::kMapFlagNoOverwrite, 0x4000), PS4_OK);
    CHECK(r == high);
    // The same hint again is taken: the second range goes elsewhere.
    void* r2 = high;
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&r2, 0x100000, 0, 0), PS4_OK);
    const auto a = reinterpret_cast<std::uintptr_t>(r2), h = reinterpret_cast<std::uintptr_t>(high);
    CHECK(a + 0x100000 <= h || a >= h + kGiB);
    // An unaligned hint is not taken.
    void* odd = static_cast<char*>(high) + 0x1000;
    CHECK_EQ(kernel::sceKernelMunmap(r, kGiB), PS4_OK);
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&odd, 0x100000, 0, 0x10000), PS4_OK);
    CHECK_EQ(reinterpret_cast<std::uintptr_t>(odd) % 0x10000, 0u);
    CHECK_EQ(kernel::sceKernelMunmap(odd, 0x100000), PS4_OK);
    CHECK_EQ(kernel::sceKernelMunmap(r2, 0x100000), PS4_OK);
}

TEST_CASE(sceKernelSetPrtAperture_and_sceKernelGetPrtAperture) {
    void* a = reinterpret_cast<void*>(1);
    size_t n = 1;
    CHECK_EQ(kernel::sceKernelGetPrtAperture(2, &a, &n), PS4_OK);  // initially empty
    CHECK(a == nullptr && n == 0);
    // God of War: aperture 0 over its 472 GiB reservation at 64 GiB.
    void* base = reinterpret_cast<void*>(0x1000000000ull);
    CHECK_EQ(kernel::sceKernelSetPrtAperture(0, base, 0x7600000000ull), PS4_OK);
    CHECK_EQ(kernel::sceKernelGetPrtAperture(0, &a, &n), PS4_OK);
    CHECK(a == base && n == 0x7600000000ull);
    CHECK_EQ(kernel::sceKernelSetPrtAperture(0, nullptr, 0), PS4_OK);  // cleared
    CHECK_EQ(kernel::sceKernelGetPrtAperture(0, &a, &n), PS4_OK);
    CHECK(a == nullptr && n == 0);
    CHECK_EQ(kernel::sceKernelGetPrtAperture(1, nullptr, &n), sce_err(kernel::kEINVAL));
    CHECK_THROWS_WITH(kernel::sceKernelSetPrtAperture(3, base, 0x10000), "aperture index 3");
    CHECK_THROWS_WITH(kernel::sceKernelGetPrtAperture(-1, &a, &n), "aperture index -1");
    for (const char* name : {"sceKernelSetPrtAperture", "sceKernelGetPrtAperture"}) {
        const ps4::NidEntry* e = find_entry(name);
        CHECK(e != nullptr && e->implemented);
    }
}

TEST_CASE(sceKernelSetVirtualRangeName_names_what_the_range_touches) {
    void* r = nullptr;
    CHECK_EQ(kernel::sceKernelReserveVirtualRange(&r, 0x100000, 0, 0), PS4_OK);
    CHECK_EQ(kernel::sceKernelSetVirtualRangeName(r, 0x100000, "Game heap"), PS4_OK);
    kernel::SceKernelVirtualQueryInfo info{};
    CHECK_EQ(kernel::sceKernelVirtualQuery(r, 0, &info, sizeof info), PS4_OK);
    CHECK_EQ(std::string(info.name), std::string("Game heap"));
    // Carving a mapping out keeps the name on the reserved pieces.
    void* fm = static_cast<char*>(r) + 0x40000;
    CHECK_EQ(kernel::sceKernelMapNamedFlexibleMemory(&fm, 0x10000, kRW, kernel::kMapFlagFixed, "inner"), PS4_OK);
    CHECK_EQ(kernel::sceKernelVirtualQuery(static_cast<char*>(r) + 0x80000, 0, &info, sizeof info), PS4_OK);
    CHECK_EQ(std::string(info.name), std::string("Game heap"));
    CHECK_EQ(kernel::sceKernelVirtualQuery(fm, 0, &info, sizeof info), PS4_OK);
    CHECK_EQ(std::string(info.name), std::string("inner"));
    // A range over all three renames each; part of a mapping renames all of it.
    CHECK_EQ(kernel::sceKernelSetVirtualRangeName(static_cast<char*>(r) + 0x3C000, 0x8000, "x"), PS4_OK);
    CHECK_EQ(kernel::sceKernelVirtualQuery(r, 0, &info, sizeof info), PS4_OK);
    CHECK_EQ(std::string(info.name), std::string("x"));
    CHECK_EQ(kernel::sceKernelVirtualQuery(fm, 0, &info, sizeof info), PS4_OK);
    CHECK_EQ(std::string(info.name), std::string("x"));
    CHECK_EQ(kernel::sceKernelVirtualQuery(static_cast<char*>(r) + 0x80000, 0, &info, sizeof info), PS4_OK);
    CHECK_EQ(std::string(info.name), std::string("Game heap"));  // not touched
    CHECK_EQ(kernel::sceKernelSetVirtualRangeName(r, 0, "x"), sce_err(kernel::kEINVAL));
    CHECK_EQ(kernel::sceKernelSetVirtualRangeName(r, 0x1000, nullptr), sce_err(kernel::kEINVAL));
    CHECK_EQ(kernel::sceKernelMunmap(fm, 0x10000), PS4_OK);
    CHECK_EQ(kernel::sceKernelMunmap(r, 0x40000), PS4_OK);
    CHECK_EQ(kernel::sceKernelMunmap(static_cast<char*>(r) + 0x50000, 0xB0000), PS4_OK);
    CHECK_THROWS_WITH(kernel::sceKernelSetVirtualRangeName(r, 0x100000, "gone"), "nothing is mapped or reserved");
    const ps4::NidEntry* e = find_entry("sceKernelSetVirtualRangeName");
    CHECK(e != nullptr && e->implemented);
}

TEST_CASE(sceKernelMapFlexibleMemory_and_sceKernelReleaseFlexibleMemory) {
    void* p = nullptr;
    // Bloodborne: CPU + GPU read/write (0x33), no flags.
    CHECK_EQ(kernel::sceKernelMapFlexibleMemory(&p, 0x20000, 0x33, 0), PS4_OK);
    CHECK(p != nullptr);
    static_cast<volatile char*>(p)[0x1FFFF] = 5;
    kernel::SceKernelVirtualQueryInfo info{};
    CHECK_EQ(kernel::sceKernelVirtualQuery(p, 0, &info, sizeof info), PS4_OK);
    CHECK(info.is_flexible && info.name[0] == '\0');  // no name
    CHECK_EQ(kernel::sceKernelReleaseFlexibleMemory(p, 0x20000), PS4_OK);
    CHECK_EQ(kernel::sceKernelVirtualQuery(p, 0, &info, sizeof info), sce_err(kernel::kEACCES));
    CHECK_EQ(kernel::sceKernelReleaseFlexibleMemory(p, 0x20000), PS4_OK);  // nothing there: fine
    CHECK_EQ(kernel::sceKernelReleaseFlexibleMemory(p, 0), sce_err(kernel::kEINVAL));
    // Direct memory is not released through it.
    const auto size = static_cast<int64_t>(kernel::sceKernelGetDirectMemorySize());
    int64_t phys = -1;
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0x10000, 0x10000, 0, &phys), PS4_OK);
    void* dm = nullptr;
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&dm, 0x10000, kRW, 0, phys, 0), PS4_OK);
    CHECK_THROWS_WITH(kernel::sceKernelReleaseFlexibleMemory(dm, 0x10000), "not flexible memory");
    CHECK_EQ(kernel::sceKernelReleaseDirectMemory(phys, 0x10000), PS4_OK);
    for (const char* n : {"sceKernelMapFlexibleMemory", "sceKernelReleaseFlexibleMemory"}) {
        const ps4::NidEntry* e = find_entry(n);
        CHECK(e != nullptr && e->implemented);
    }
}

TEST_CASE(sceKernelMapNamedFlexibleMemory_and_sceKernelMunmap) {
    void* p = nullptr;
    CHECK_EQ(kernel::sceKernelMapNamedFlexibleMemory(&p, 0x8000, kRW, 0, "heap"), PS4_OK);
    CHECK(p != nullptr);
    static_cast<volatile std::uint8_t*>(p)[0x7FFF] = 7;  // writable to the end
    CHECK_EQ(static_cast<volatile std::uint8_t*>(p)[0x7FFF], std::uint8_t{7});
    CHECK_THROWS_WITH(kernel::sceKernelMunmap(static_cast<char*>(p) + 0x4000, 0x4000), "part of the mapping");
    CHECK_EQ(kernel::sceKernelMunmap(p, 0x8000), PS4_OK);
    CHECK_EQ(kernel::sceKernelMunmap(p, 0x8000), PS4_OK);  // POSIX: nothing mapped is fine
    void* bad = nullptr;
    CHECK_EQ(kernel::sceKernelMapNamedFlexibleMemory(&bad, 0x1000, kRW, 0, "x"), sce_err(kernel::kEINVAL));

    for (const char* n : {"sceKernelGetDirectMemorySize", "sceKernelAllocateDirectMemory", "sceKernelMapDirectMemory",
                          "sceKernelReleaseDirectMemory", "sceKernelMapNamedFlexibleMemory", "sceKernelMunmap",
                          "sceKernelMprotect", "sceKernelQueryMemoryProtection"}) {
        const ps4::NidEntry* e = find_entry(n);
        CHECK(e != nullptr && e->implemented);
    }
}

// ---- threads ----------------------------------------------------------------------------
namespace {
int32_t sce_t(int32_t err) { return static_cast<int32_t>(kernel::kSceKernelErrorBase | static_cast<uint32_t>(err)); }

std::atomic<kernel::ScePthread> g_seen_self{nullptr};
std::atomic<std::uint8_t*> g_seen_tp{nullptr};

void* PS4_SYSV_ABI double_it(void* arg) {
    g_seen_self = kernel::scePthreadSelf();
    g_seen_tp = rtk::thread_pointer();  // every guest thread has its own TCB / TLS
    return reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(arg) * 2);
}

void* PS4_SYSV_ABI exits_early(void* arg) {
    kernel::scePthreadExit(arg);  // scePthreadExit: never returns
    return nullptr;
}

std::atomic<int> g_dtor_calls{0};
kernel::ScePthreadKey g_key = 0;
void PS4_SYSV_ABI key_dtor(void* v) {
    if (v == reinterpret_cast<void*>(0x1234)) ++g_dtor_calls;
}
void* PS4_SYSV_ABI sets_specific(void*) {
    kernel::scePthreadSetspecific(g_key, reinterpret_cast<void*>(0x1234));
    return kernel::scePthreadGetspecific(g_key);
}

std::atomic<int> g_once_runs{0};
kernel::ScePthreadOnce g_once{0, 0, nullptr};
void PS4_SYSV_ABI once_routine() {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ++g_once_runs;
}
void* PS4_SYSV_ABI calls_once(void*) {
    kernel::scePthreadOnce(&g_once, &once_routine);
    return reinterpret_cast<void*>(static_cast<std::uintptr_t>(g_once_runs.load()));
}

kernel::ScePthreadMutex g_cv_mutex = nullptr;
kernel::ScePthreadCond g_cv = nullptr;  // static initializer: created on first use
int g_cv_value = 0;
void* PS4_SYSV_ABI producer(void*) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    kernel::scePthreadMutexLock(&g_cv_mutex);
    g_cv_value = 42;
    kernel::scePthreadCondSignal(&g_cv);
    kernel::scePthreadMutexUnlock(&g_cv_mutex);
    return nullptr;
}
}  // namespace

namespace {
// A frame like God of War's main loop: 80 KiB below the stack pointer in one step, with no
// probe in between (written through the stack pointer, so the compiler adds no probes either).
void* PS4_SYSV_ABI touches_far_below_its_stack_pointer(void*) {
    char* sp = nullptr;
    asm volatile("mov %%rsp, %0" : "=r"(sp));
    volatile char* far_below = sp - 0x14068;
    *far_below = 1;
    return reinterpret_cast<void*>(static_cast<std::uintptr_t>(*far_below + 1));
}
}  // namespace

TEST_CASE(guest_thread_stacks_take_big_frames_without_probes) {
    kernel::ScePthread t = nullptr;
    CHECK_EQ(kernel::scePthreadCreate(&t, nullptr, &touches_far_below_its_stack_pointer, nullptr, "big-frame"), PS4_OK);
    void* result = nullptr;
    CHECK_EQ(kernel::scePthreadJoin(t, &result), PS4_OK);
    CHECK_EQ(reinterpret_cast<std::uintptr_t>(result), std::uintptr_t{2});
}

namespace {
// God of War's first constructor starts a thread on a static object that a later constructor
// zeroes: the thread has to read it before pthread_create returns, as on the console.
struct StartArgs {
    std::uintptr_t a;
    std::uintptr_t b;
};
StartArgs g_start_args{};
std::atomic<std::uintptr_t> g_start_seen{0};
void* PS4_SYSV_ABI reads_its_arguments(void* arg) {
    const auto* args = static_cast<const StartArgs*>(arg);
    g_start_seen = args->a + args->b;
    for (volatile int spin = 0; spin < 1000000; ++spin) {
    }  // stays busy (never blocks) for a while after reading
    return nullptr;
}

kernel::ScePthreadMutex g_start_mutex = nullptr;
std::atomic<bool> g_start_reached_lock{false};
void* PS4_SYSV_ABI locks_the_creators_mutex(void*) {
    g_start_reached_lock = true;
    kernel::scePthreadMutexLock(&g_start_mutex);  // the creator holds it: blocks here
    kernel::scePthreadMutexUnlock(&g_start_mutex);
    return nullptr;
}
}  // namespace

TEST_CASE(scePthreadCreate_runs_the_new_thread_until_it_first_blocks) {
    // (i) The creator destroys the thread's arguments as soon as create returns.
    g_start_args = {40, 2};
    kernel::ScePthread t = nullptr;
    CHECK_EQ(kernel::scePthreadCreate(&t, nullptr, &reads_its_arguments, &g_start_args, "reads-args"), PS4_OK);
    g_start_args = {0, 0};
    CHECK_EQ(kernel::scePthreadJoin(t, nullptr), PS4_OK);
    CHECK_EQ(g_start_seen.load(), std::uintptr_t{42});

    // (ii) The new thread blocks on a mutex its creator holds: create must return as soon as the
    // thread blocks (well before the 100 ms cap), not deadlock waiting for it to run on.
    CHECK_EQ(kernel::scePthreadMutexInit(&g_start_mutex, nullptr, "start"), PS4_OK);
    CHECK_EQ(kernel::scePthreadMutexLock(&g_start_mutex), PS4_OK);
    const auto start = std::chrono::steady_clock::now();
    CHECK_EQ(kernel::scePthreadCreate(&t, nullptr, &locks_the_creators_mutex, nullptr, "locks"), PS4_OK);
    const auto waited = std::chrono::steady_clock::now() - start;
    CHECK(g_start_reached_lock.load());
    CHECK(waited < std::chrono::milliseconds(100));
    CHECK_EQ(kernel::scePthreadMutexUnlock(&g_start_mutex), PS4_OK);
    CHECK_EQ(kernel::scePthreadJoin(t, nullptr), PS4_OK);
    CHECK_EQ(kernel::scePthreadMutexDestroy(&g_start_mutex), PS4_OK);
}

TEST_CASE(scePthreadCreate_scePthreadJoin_and_scePthreadSelf) {
    kernel::ScePthread t = nullptr;
    CHECK_EQ(kernel::scePthreadCreate(&t, nullptr, &double_it, reinterpret_cast<void*>(21), "worker"), PS4_OK);
    CHECK(t != nullptr);
    void* result = nullptr;
    CHECK_EQ(kernel::scePthreadJoin(t, &result), PS4_OK);
    CHECK_EQ(reinterpret_cast<std::uintptr_t>(result), std::uintptr_t{42});
    CHECK(g_seen_self.load() == t);  // the thread saw its own handle
    CHECK(g_seen_tp.load() != nullptr && g_seen_tp.load() != rtk::thread_pointer());
    CHECK_EQ(kernel::scePthreadEqual(kernel::scePthreadSelf(), kernel::scePthreadSelf()), 1);
    CHECK_EQ(kernel::scePthreadEqual(kernel::scePthreadSelf(), t), 0);
    CHECK_EQ(kernel::scePthreadJoin(kernel::scePthreadSelf(), nullptr), sce_t(kernel::kEDEADLK));

    // POSIX names: pthread_create_name_np / pthread_join / pthread_self, errno results.
    kernel::ScePthread p = nullptr;
    CHECK_EQ(kernel::pthread_create(&p, nullptr, &double_it, reinterpret_cast<void*>(5), "posix"), 0);
    CHECK_EQ(kernel::pthread_join(p, &result), 0);
    CHECK_EQ(reinterpret_cast<std::uintptr_t>(result), std::uintptr_t{10});
    CHECK(kernel::pthread_self() == kernel::scePthreadSelf());
    CHECK(kernel::pthread_name(kernel::pthread_self()) != nullptr);  // pthread_name
    CHECK_EQ(kernel::sched_yield(), 0);
    kernel::scePthreadYield();
}

TEST_CASE(scePthreadExit_and_detached_threads) {
    kernel::ScePthread t = nullptr;
    void* result = nullptr;
    CHECK_EQ(kernel::scePthreadCreate(&t, nullptr, &exits_early, reinterpret_cast<void*>(7), nullptr), PS4_OK);
    CHECK_EQ(kernel::scePthreadJoin(t, &result), PS4_OK);
    CHECK_EQ(reinterpret_cast<std::uintptr_t>(result), std::uintptr_t{7});
    CHECK_THROWS_WITH(kernel::scePthreadExit(nullptr), "main thread");

    kernel::ScePthreadAttr attr = nullptr;
    CHECK_EQ(kernel::scePthreadAttrInit(&attr), PS4_OK);
    CHECK_EQ(kernel::scePthreadAttrSetdetachstate(&attr, kernel::kThreadDetached), PS4_OK);
    CHECK_EQ(kernel::scePthreadAttrSetdetachstate(&attr, 9), sce_t(kernel::kEINVAL));
    kernel::ScePthread d = nullptr;
    CHECK_EQ(kernel::scePthreadCreate(&d, &attr, &double_it, nullptr, "detached"), PS4_OK);
    CHECK_EQ(kernel::scePthreadAttrDestroy(&attr), PS4_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));  // it frees itself when done

    // Detach after start: joining is then invalid.
    CHECK_EQ(kernel::scePthreadCreate(&t, nullptr, &double_it, nullptr, nullptr), PS4_OK);
    CHECK_EQ(kernel::scePthreadDetach(t), PS4_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

namespace {
std::atomic<int> g_dtor_runs{0};
void PS4_SYSV_ABI count_thread_dtors() { ++g_dtor_runs; }
}  // namespace

TEST_CASE(_sceKernelSetThreadDtors_runs_when_a_guest_thread_ends) {
    kernel::set_thread_dtors(&count_thread_dtors);
    CHECK(kernel::thread_dtors() == &count_thread_dtors);
    kernel::ScePthread t = nullptr;
    void* result = nullptr;
    CHECK_EQ(kernel::scePthreadCreate(&t, nullptr, &double_it, reinterpret_cast<void*>(3), nullptr), PS4_OK);
    CHECK_EQ(kernel::scePthreadJoin(t, &result), PS4_OK);
    CHECK_EQ(g_dtor_runs.load(), 1);  // returned from its entry
    CHECK_EQ(kernel::scePthreadCreate(&t, nullptr, &exits_early, reinterpret_cast<void*>(7), nullptr), PS4_OK);
    CHECK_EQ(kernel::scePthreadJoin(t, &result), PS4_OK);
    CHECK_EQ(g_dtor_runs.load(), 2);  // scePthreadExit
    kernel::set_thread_dtors(nullptr);
    CHECK_EQ(kernel::scePthreadCreate(&t, nullptr, &double_it, nullptr, nullptr), PS4_OK);
    CHECK_EQ(kernel::scePthreadJoin(t, &result), PS4_OK);
    CHECK_EQ(g_dtor_runs.load(), 2);  // unregistered
    const ps4::NidEntry* e = find_entry("_sceKernelSetThreadDtors");
    CHECK(e != nullptr && e->implemented);
    CHECK_EQ(std::string(e->nid), std::string("rNhWz+lvOMU"));
}

TEST_CASE(scePthreadAttr_priority_and_affinity_are_recorded) {
    kernel::ScePthreadAttr attr = nullptr;
    CHECK_EQ(kernel::scePthreadAttrInit(&attr), PS4_OK);
    const kernel::SceSchedParam param{512};
    kernel::SceSchedParam out{0};
    CHECK_EQ(kernel::scePthreadAttrSetschedparam(&attr, &param), PS4_OK);
    CHECK_EQ(kernel::scePthreadAttrGetschedparam(&attr, &out), PS4_OK);
    CHECK_EQ(out.sched_priority, 512);
    CHECK_EQ(kernel::scePthreadAttrSetschedpolicy(&attr, kernel::kSchedRr), PS4_OK);
    CHECK_EQ(kernel::scePthreadAttrSetschedpolicy(&attr, 0), sce_t(kernel::kEINVAL));
    CHECK_EQ(kernel::scePthreadAttrSetinheritsched(&attr, kernel::kExplicitSched), PS4_OK);
    CHECK_EQ(kernel::scePthreadAttrSetstacksize(&attr, 0x4000), PS4_OK);
    CHECK_EQ(kernel::scePthreadAttrSetaffinity(&attr, 0x3), PS4_OK);
    std::uint64_t mask = 0;
    CHECK_EQ(kernel::scePthreadAttrGetaffinity(&attr, &mask), PS4_OK);
    CHECK_EQ(mask, std::uint64_t{0x3});

    kernel::ScePthread t = nullptr;
    CHECK_EQ(kernel::scePthreadCreate(&t, &attr, &double_it, nullptr, "prio"), PS4_OK);
    int32_t prio = 0;
    CHECK_EQ(kernel::scePthreadGetprio(t, &prio), PS4_OK);
    CHECK_EQ(prio, 512);  // explicit scheduling: the attribute's priority
    CHECK_EQ(kernel::scePthreadSetprio(t, 600), PS4_OK);
    CHECK_EQ(kernel::scePthreadGetprio(t, &prio), PS4_OK);
    CHECK_EQ(prio, 600);
    CHECK_EQ(kernel::scePthreadGetaffinity(t, &mask), PS4_OK);
    CHECK_EQ(mask, std::uint64_t{0x3});
    CHECK_EQ(kernel::scePthreadSetaffinity(t, 0x10), PS4_OK);
    kernel::ScePthreadAttr got = nullptr;
    CHECK_EQ(kernel::scePthreadAttrInit(&got), PS4_OK);
    CHECK_EQ(kernel::scePthreadAttrGet(t, &got), PS4_OK);  // scePthreadAttrGet reads the thread
    CHECK_EQ(kernel::scePthreadAttrGetaffinity(&got, &mask), PS4_OK);
    CHECK_EQ(mask, std::uint64_t{0x10});
    CHECK_EQ(kernel::scePthreadAttrGetschedparam(&got, &out), PS4_OK);
    CHECK_EQ(out.sched_priority, 600);
    CHECK_EQ(kernel::scePthreadJoin(t, nullptr), PS4_OK);
    CHECK_EQ(kernel::scePthreadAttrDestroy(&got), PS4_OK);
    CHECK_EQ(kernel::scePthreadAttrDestroy(&attr), PS4_OK);

    // The main thread has the PS4 defaults.
    CHECK_EQ(kernel::scePthreadGetprio(kernel::scePthreadSelf(), &prio), PS4_OK);
    CHECK_EQ(prio, kernel::kDefaultThreadPriority);
}

TEST_CASE(scePthreadKeyCreate_specific_values_and_destructors) {
    CHECK_EQ(kernel::scePthreadKeyCreate(&g_key, &key_dtor), PS4_OK);
    CHECK(g_key >= 1);  // 0 never names a key
    CHECK(kernel::scePthreadGetspecific(g_key) == nullptr);
    CHECK_EQ(kernel::scePthreadSetspecific(g_key, reinterpret_cast<void*>(0x99)), PS4_OK);
    CHECK(kernel::scePthreadGetspecific(g_key) == reinterpret_cast<void*>(0x99));  // per thread
    g_dtor_calls = 0;
    kernel::ScePthread t = nullptr;
    void* seen = nullptr;
    CHECK_EQ(kernel::scePthreadCreate(&t, nullptr, &sets_specific, nullptr, nullptr), PS4_OK);
    CHECK_EQ(kernel::scePthreadJoin(t, &seen), PS4_OK);
    CHECK(seen == reinterpret_cast<void*>(0x1234));
    CHECK_EQ(g_dtor_calls.load(), 1);  // ran at thread exit
    CHECK(kernel::scePthreadGetspecific(g_key) == reinterpret_cast<void*>(0x99));  // ours untouched
    CHECK_EQ(kernel::scePthreadKeyDelete(g_key), PS4_OK);
    CHECK_EQ(kernel::scePthreadKeyDelete(g_key), sce_t(kernel::kEINVAL));
    CHECK_EQ(kernel::scePthreadSetspecific(g_key, nullptr), sce_t(kernel::kEINVAL));
}

TEST_CASE(scePthreadOnce_runs_the_routine_once) {
    std::vector<kernel::ScePthread> threads(8, nullptr);
    for (auto& t : threads) CHECK_EQ(kernel::scePthreadCreate(&t, nullptr, &calls_once, nullptr, nullptr), PS4_OK);
    for (auto& t : threads) {
        void* runs_seen = nullptr;
        CHECK_EQ(kernel::scePthreadJoin(t, &runs_seen), PS4_OK);
        CHECK_EQ(reinterpret_cast<std::uintptr_t>(runs_seen), std::uintptr_t{1});  // nobody returned early
    }
    CHECK_EQ(g_once_runs.load(), 1);
    CHECK_EQ(g_once.state, 1);
}

TEST_CASE(scePthreadCondattr_clock_and_pshared_reach_the_condition_variable) {
    kernel::ScePthreadCondattr attr = nullptr;
    CHECK_EQ(kernel::scePthreadCondattrInit(&attr), PS4_OK);  // scePthreadCondattrInit
    int32_t v = -1;
    CHECK_EQ(kernel::scePthreadCondattrGetclock(&attr, &v), PS4_OK);  // scePthreadCondattrGetclock
    CHECK_EQ(v, kernel::kClockRealtime);
    CHECK_EQ(kernel::scePthreadCondattrGetpshared(&attr, &v), PS4_OK);  // scePthreadCondattrGetpshared
    CHECK_EQ(v, kernel::kProcessPrivate);
    CHECK_EQ(kernel::scePthreadCondattrSetclock(&attr, kernel::kClockMonotonic), PS4_OK);  // scePthreadCondattrSetclock
    CHECK_EQ(kernel::scePthreadCondattrSetclock(&attr, kernel::kClockUptime), sce_err(kernel::kEINVAL));
    CHECK_EQ(kernel::scePthreadCondattrSetpshared(&attr, kernel::kProcessShared), PS4_OK);  // scePthreadCondattrSetpshared
    CHECK_EQ(kernel::scePthreadCondattrSetpshared(&attr, 2), sce_err(kernel::kEINVAL));
    CHECK_EQ(kernel::scePthreadCondattrGetpshared(&attr, &v), PS4_OK);
    CHECK_EQ(v, kernel::kProcessShared);

    kernel::ScePthreadCond cond = nullptr;
    CHECK_EQ(kernel::scePthreadCondInit(&cond, &attr, "timed"), PS4_OK);
    CHECK_EQ(kernel::cond_clock(&cond), kernel::kClockMonotonic);
    CHECK_EQ(kernel::scePthreadCondDestroy(&cond), PS4_OK);
    CHECK_EQ(kernel::scePthreadCondattrDestroy(&attr), PS4_OK);  // scePthreadCondattrDestroy
    CHECK(attr == nullptr);
    CHECK_EQ(kernel::scePthreadCondattrDestroy(&attr), sce_err(kernel::kEINVAL));
    CHECK_EQ(kernel::scePthreadCondattrGetclock(&attr, &v), sce_err(kernel::kEINVAL));
    CHECK_EQ(kernel::scePthreadCondInit(&cond, &attr, "x"), sce_err(kernel::kEINVAL));  // destroyed attribute
    CHECK_EQ(kernel::scePthreadCondInit(&cond, nullptr, "defaults"), PS4_OK);
    CHECK_EQ(kernel::cond_clock(&cond), kernel::kClockRealtime);
    CHECK_EQ(kernel::scePthreadCondDestroy(&cond), PS4_OK);

    // POSIX forms return the errno itself.
    kernel::ScePthreadCondattr p = nullptr;
    CHECK_EQ(kernel::pthread_condattr_init(&p), 0);  // pthread_condattr_init
    CHECK_EQ(kernel::pthread_condattr_setclock(&p, kernel::kClockMonotonic), 0);  // pthread_condattr_setclock
    CHECK_EQ(kernel::pthread_condattr_getclock(&p, &v), 0);  // pthread_condattr_getclock
    CHECK_EQ(v, kernel::kClockMonotonic);
    CHECK_EQ(kernel::pthread_condattr_setpshared(&p, 7), kernel::kEINVAL);  // pthread_condattr_setpshared
    CHECK_EQ(kernel::pthread_condattr_getpshared(&p, &v), 0);  // pthread_condattr_getpshared
    CHECK_EQ(v, kernel::kProcessPrivate);
    CHECK_EQ(kernel::pthread_condattr_getpshared(&p, nullptr), kernel::kEINVAL);
    CHECK_EQ(kernel::pthread_condattr_destroy(&p), 0);  // pthread_condattr_destroy
    CHECK_EQ(kernel::pthread_condattr_init(nullptr), kernel::kEINVAL);
}

TEST_CASE(scePthreadCond_wait_signal_and_timeout) {
    CHECK_EQ(kernel::scePthreadMutexInit(&g_cv_mutex, nullptr, "cv"), PS4_OK);
    kernel::ScePthread t = nullptr;
    CHECK_EQ(kernel::scePthreadMutexLock(&g_cv_mutex), PS4_OK);
    CHECK_EQ(kernel::scePthreadCreate(&t, nullptr, &producer, nullptr, nullptr), PS4_OK);
    while (g_cv_value != 42) CHECK_EQ(kernel::scePthreadCondWait(&g_cv, &g_cv_mutex), PS4_OK);
    CHECK_EQ(kernel::scePthreadCondTimedwait(&g_cv, &g_cv_mutex, 20000), sce_t(kernel::kETIMEDOUT));
    CHECK_EQ(kernel::scePthreadMutexUnlock(&g_cv_mutex), PS4_OK);
    CHECK_EQ(kernel::scePthreadJoin(t, nullptr), PS4_OK);
    // Waiting without holding the mutex is refused.
    CHECK_EQ(kernel::scePthreadCondWait(&g_cv, &g_cv_mutex), sce_t(kernel::kEPERM));
    CHECK_EQ(kernel::scePthreadCondBroadcast(&g_cv), PS4_OK);
    CHECK_EQ(kernel::scePthreadCondDestroy(&g_cv), PS4_OK);
    kernel::ScePthreadCond named = nullptr;
    CHECK_EQ(kernel::scePthreadCondInit(&named, nullptr, "named"), PS4_OK);
    CHECK_EQ(kernel::scePthreadCondDestroy(&named), PS4_OK);
    CHECK_EQ(kernel::scePthreadMutexDestroy(&g_cv_mutex), PS4_OK);
}

TEST_CASE(scePthreadRwlockattrInit_Settype_Destroy) {
    kernel::ScePthreadRwlockattr attr = nullptr;
    CHECK_EQ(kernel::scePthreadRwlockattrInit(&attr), PS4_OK);
    CHECK(attr != nullptr);
    CHECK_EQ(kernel::scePthreadRwlockattrSettype(&attr, 1), PS4_OK);  // as God of War does
    int32_t type = -1;
    CHECK_EQ(kernel::pthread_rwlockattr_gettype_np(&attr, &type), 0);
    CHECK_EQ(type, 1);
    kernel::ScePthreadRwlock rw = nullptr;
    CHECK_EQ(kernel::scePthreadRwlockInit(&rw, &attr, "typed"), PS4_OK);
    CHECK_EQ(kernel::scePthreadRwlockWrlock(&rw), PS4_OK);
    CHECK_EQ(kernel::scePthreadRwlockUnlock(&rw), PS4_OK);
    CHECK_EQ(kernel::scePthreadRwlockDestroy(&rw), PS4_OK);
    CHECK_EQ(kernel::scePthreadRwlockattrDestroy(&attr), PS4_OK);
    CHECK(attr == nullptr);
    CHECK_EQ(kernel::scePthreadRwlockattrDestroy(&attr), sce_t(kernel::kEINVAL));
    CHECK_EQ(kernel::scePthreadRwlockattrSettype(&attr, 1), sce_t(kernel::kEINVAL));
    CHECK_EQ(kernel::scePthreadRwlockattrInit(nullptr), sce_t(kernel::kEINVAL));
    for (const char* name : {"scePthreadRwlockattrInit", "scePthreadRwlockattrSettype", "scePthreadRwlockattrDestroy"}) {
        const ps4::NidEntry* e = find_entry(name);
        CHECK(e != nullptr && e->implemented);
    }
}

TEST_CASE(scePthreadRwlock_readers_share_writers_exclude) {
    kernel::ScePthreadRwlock rw = nullptr;
    CHECK_EQ(kernel::scePthreadRwlockInit(&rw, nullptr, "rw"), PS4_OK);
    CHECK_EQ(kernel::scePthreadRwlockRdlock(&rw), PS4_OK);
    CHECK_EQ(kernel::scePthreadRwlockTryrdlock(&rw), PS4_OK);  // a second reader
    CHECK_EQ(kernel::scePthreadRwlockTrywrlock(&rw), sce_t(kernel::kEBUSY));
    CHECK_EQ(kernel::scePthreadRwlockUnlock(&rw), PS4_OK);
    CHECK_EQ(kernel::scePthreadRwlockUnlock(&rw), PS4_OK);
    CHECK_EQ(kernel::scePthreadRwlockWrlock(&rw), PS4_OK);
    CHECK_EQ(kernel::scePthreadRwlockWrlock(&rw), sce_t(kernel::kEDEADLK));
    int32_t other = -1;
    std::thread([&] { other = kernel::scePthreadRwlockTryrdlock(&rw); }).join();
    CHECK_EQ(other, sce_t(kernel::kEBUSY));
    CHECK_EQ(kernel::scePthreadRwlockUnlock(&rw), PS4_OK);
    CHECK_EQ(kernel::scePthreadRwlockDestroy(&rw), PS4_OK);
    kernel::ScePthreadRwlock lazy = nullptr;  // static initializer
    CHECK_EQ(kernel::scePthreadRwlockWrlock(&lazy), PS4_OK);
    CHECK_EQ(kernel::scePthreadRwlockUnlock(&lazy), PS4_OK);
    CHECK_EQ(kernel::scePthreadRwlockDestroy(&lazy), PS4_OK);
}

namespace {
kernel::ScePthreadMutex g_posix_mutex = nullptr;
kernel::ScePthreadCond g_posix_cond = nullptr;
bool g_posix_ready = false;
void* PS4_SYSV_ABI posix_waiter(void*) {
    kernel::pthread_mutex_lock(&g_posix_mutex);
    while (!g_posix_ready) kernel::pthread_cond_wait(&g_posix_cond, &g_posix_mutex);
    kernel::pthread_mutex_unlock(&g_posix_mutex);
    return reinterpret_cast<void*>(1);
}
}  // namespace

TEST_CASE(posix_pthread_cond_and_rwlock_entries_return_errno) {
    // pthread_cond_wait / pthread_cond_broadcast: two waiters both wake on one broadcast.
    kernel::ScePthread a = nullptr, b = nullptr;
    CHECK_EQ(kernel::pthread_create(&a, nullptr, &posix_waiter, nullptr, "wa"), 0);
    CHECK_EQ(kernel::pthread_create(&b, nullptr, &posix_waiter, nullptr, "wb"), 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_EQ(kernel::pthread_mutex_lock(&g_posix_mutex), 0);
    g_posix_ready = true;
    CHECK_EQ(kernel::pthread_cond_broadcast(&g_posix_cond), 0);
    CHECK_EQ(kernel::pthread_mutex_unlock(&g_posix_mutex), 0);
    void* ra = nullptr;
    void* rb = nullptr;
    CHECK_EQ(kernel::pthread_join(a, &ra), 0);
    CHECK_EQ(kernel::pthread_join(b, &rb), 0);
    CHECK(ra == reinterpret_cast<void*>(1) && rb == reinterpret_cast<void*>(1));
    CHECK_EQ(kernel::pthread_cond_broadcast(nullptr), kernel::kEINVAL);  // errno, not 0x8002xxxx

    // pthread_rwlock_rdlock / pthread_rwlock_wrlock / pthread_rwlock_unlock (static initializer).
    kernel::ScePthreadRwlock rw = nullptr;
    CHECK_EQ(kernel::pthread_rwlock_rdlock(&rw), 0);
    CHECK_EQ(kernel::pthread_rwlock_rdlock(&rw), 0);
    CHECK_EQ(kernel::pthread_rwlock_unlock(&rw), 0);
    CHECK_EQ(kernel::pthread_rwlock_unlock(&rw), 0);
    CHECK_EQ(kernel::pthread_rwlock_wrlock(&rw), 0);
    CHECK_EQ(kernel::pthread_rwlock_wrlock(&rw), kernel::kEDEADLK);
    CHECK_EQ(kernel::pthread_rwlock_unlock(&rw), 0);
    CHECK_EQ(kernel::pthread_rwlock_destroy(&rw), 0);
    for (const char* n : {"pthread_cond_broadcast", "pthread_cond_wait", "pthread_rwlock_rdlock",
                          "pthread_rwlock_wrlock", "pthread_rwlock_unlock"}) {
        const ps4::NidEntry* e = find_entry(n);
        CHECK(e != nullptr && e->implemented);
    }
}

namespace {
std::atomic<int> g_posix_create_ran{0};
void* PS4_SYSV_ABI posix_created(void* arg) {
    ++g_posix_create_ran;
    if (arg == reinterpret_cast<void*>(2)) kernel::pthread_exit(reinterpret_cast<void*>(42));
    return arg;
}
}  // namespace

TEST_CASE(posix_pthread_create_attr_cond_entries) {
    // pthread_attr_destroy / pthread_attr_setschedparam / pthread_attr_setstacksize: errno results.
    kernel::ScePthreadAttr attr = nullptr;
    CHECK_EQ(kernel::pthread_attr_init(&attr), 0);
    const kernel::SceSchedParam prio{700};
    CHECK_EQ(kernel::pthread_attr_setschedparam(&attr, &prio), 0);
    CHECK_EQ(kernel::pthread_attr_setstacksize(&attr, 0x40000), 0);
    CHECK_EQ(kernel::pthread_attr_setstacksize(&attr, 0), kernel::kEINVAL);
    // pthread_create (no name) and pthread_exit.
    kernel::ScePthread t = nullptr;
    void* result = nullptr;
    CHECK_EQ(kernel::pthread_create(&t, &attr, &posix_created, reinterpret_cast<void*>(1), nullptr), 0);
    CHECK_EQ(kernel::pthread_join(t, &result), 0);
    CHECK(result == reinterpret_cast<void*>(1));
    CHECK_EQ(kernel::pthread_create(&t, nullptr, &posix_created, reinterpret_cast<void*>(2), nullptr), 0);
    CHECK_EQ(kernel::pthread_join(t, &result), 0);
    CHECK(result == reinterpret_cast<void*>(42));  // ended by pthread_exit
    CHECK_EQ(g_posix_create_ran.load(), 2);
    CHECK_EQ(kernel::pthread_attr_destroy(&attr), 0);
    CHECK_EQ(kernel::pthread_attr_destroy(&attr), kernel::kEINVAL);
    // pthread_cond_init / pthread_cond_signal / pthread_cond_destroy.
    kernel::ScePthreadCond cond = nullptr;
    CHECK_EQ(kernel::pthread_cond_init(&cond, nullptr, nullptr), 0);
    CHECK_EQ(kernel::pthread_cond_signal(&cond), 0);  // nobody waiting: fine
    CHECK_EQ(kernel::pthread_cond_destroy(&cond), 0);
    for (const char* n : {"pthread_attr_destroy", "pthread_attr_setschedparam", "pthread_attr_setstacksize",
                          "pthread_cond_destroy", "pthread_cond_init", "pthread_cond_signal", "pthread_create",
                          "pthread_exit"}) {
        const ps4::NidEntry* e = find_entry(n);
        CHECK(e != nullptr && e->implemented);
    }
}

TEST_CASE(thread_functions_are_registered_as_implemented) {
    for (const char* n :
         {"scePthreadAttrInit", "scePthreadAttrDestroy", "scePthreadAttrSetdetachstate", "scePthreadAttrSetstacksize",
          "scePthreadAttrSetschedparam", "scePthreadAttrGetschedparam", "scePthreadAttrSetschedpolicy",
          "scePthreadAttrSetinheritsched", "scePthreadAttrSetaffinity", "scePthreadAttrGetaffinity",
          "scePthreadAttrGet", "scePthreadCreate", "scePthreadJoin", "scePthreadDetach", "scePthreadSelf",
          "scePthreadEqual", "scePthreadExit", "scePthreadYield", "sched_yield", "scePthreadGetprio",
          "scePthreadSetprio", "scePthreadGetaffinity", "scePthreadSetaffinity", "scePthreadCondInit",
          "scePthreadCondDestroy", "scePthreadCondSignal", "scePthreadCondBroadcast", "scePthreadCondWait",
          "scePthreadCondTimedwait", "scePthreadKeyCreate", "scePthreadKeyDelete", "scePthreadGetspecific",
          "scePthreadSetspecific", "scePthreadOnce", "scePthreadRwlockInit", "scePthreadRwlockDestroy",
          "scePthreadRwlockRdlock", "scePthreadRwlockTryrdlock", "scePthreadRwlockWrlock",
          "scePthreadRwlockTrywrlock", "scePthreadRwlockUnlock", "pthread_attr_init", "pthread_attr_setdetachstate",
          "pthread_create_name_np", "pthread_join", "pthread_self", "scePthreadMutexattrSetprotocol",
          "scePthreadMutexTrylock"}) {
        const ps4::NidEntry* e = find_entry(n);
        CHECK(e != nullptr);
        if (e != nullptr) CHECK(e->implemented);
    }
    kernel::ScePthreadMutexattr ma = nullptr;
    CHECK_EQ(kernel::scePthreadMutexattrInit(&ma), PS4_OK);
    CHECK_EQ(kernel::scePthreadMutexattrSetprotocol(&ma, kernel::kPrioNone), PS4_OK);
    CHECK_EQ(kernel::scePthreadMutexattrSetprotocol(&ma, 7), sce_t(kernel::kEINVAL));
    CHECK_EQ(kernel::scePthreadMutexattrDestroy(&ma), PS4_OK);
}

// ---- files ------------------------------------------------------------------------------
namespace {
namespace stdfs = std::filesystem;

struct TempTree {
    stdfs::path root = stdfs::temp_directory_path() / ("ps4rl_fs_test_" + std::to_string(::getpid()));
    TempTree() {
        stdfs::remove_all(root);
        stdfs::create_directories(root / "app0" / "sub");
        stdfs::create_directories(root / "temp0");
        std::FILE* f = std::fopen((root / "app0" / "a.txt").string().c_str(), "wb");
        std::fputs("hello, ps4", f);
        std::fclose(f);
        kernel::unmount_all();
        kernel::mount("/app0", root / "app0", true);
        kernel::mount("/temp0", root / "temp0", false);
    }
    ~TempTree() {
        kernel::unmount_all();
        std::error_code ec;
        stdfs::remove_all(root, ec);
    }
};
int32_t fs_err(int32_t err) { return static_cast<int32_t>(kernel::kSceKernelErrorBase | static_cast<uint32_t>(err)); }
}  // namespace

TEST_CASE(sceKernelAioSubmitReadCommands_reads_a_batch_like_god_of_war) {
    TempTree tree;
    const int32_t fd = kernel::sceKernelOpen("/app0/a.txt", kernel::kOpenReadOnly, 0);
    CHECK(fd >= 3);
    // God of War's batch: 40-byte requests, and 40-byte result records whose first 16 bytes
    // are the kernel's; the rest is the title's own data, which must stay untouched.
    struct GameResult {
        kernel::KernelAioResult kernel;
        unsigned char title_data[24];
    };
    char a[8] = {}, b[8] = {}, c[8] = {};
    GameResult results[3];
    std::memset(results, 0x5A, sizeof results);
    for (auto& r : results) r.kernel.state = 0;  // what the title writes before submitting
    kernel::KernelAioRWRequest reqs[3] = {
        {0, 5, a, &results[0].kernel, fd, 0xDEADBEEF},  // "hello"; padding left as garbage
        {7, 8, b, &results[1].kernel, fd, 0},           // "ps4": a short read
        {0, 4, c, &results[2].kernel, 999, 0},          // a bad fd
    };
    int32_t id = -1;
    CHECK_EQ(kernel::sceKernelAioSubmitReadCommands(reqs, 3, 0, &id), PS4_OK);  // sceKernelAioSubmitReadCommands
    CHECK(id > 0);
    CHECK_EQ(std::string(a, 5), std::string("hello"));
    CHECK_EQ(std::string(b, 3), std::string("ps4"));
    CHECK_EQ(results[0].kernel.return_value, int64_t{5});
    CHECK_EQ(results[1].kernel.return_value, int64_t{3});  // the title compares with nbyte
    CHECK_EQ(results[2].kernel.return_value, int64_t{fs_err(kernel::kEBADF)});
    for (const auto& r : results) {
        CHECK_EQ(r.kernel.state, kernel::kAioStateCompleted);
        for (const unsigned char x : r.title_data) CHECK_EQ(x, 0x5A);
    }
    CHECK_EQ(kernel::sceKernelLseek(fd, 0, 1), int64_t{0});  // positioned reads

    // Poll reports it done; Wait returns at once; Delete forgets the id. The state outputs are
    // 4-byte locals in the title, next to its stack canary.
    struct {
        uint32_t state;
        uint32_t canary;
    } local{0, 0xC0FFEEu};
    CHECK_EQ(kernel::sceKernelAioPollRequest(id, &local.state), PS4_OK);  // sceKernelAioPollRequest
    CHECK_EQ(local.state, kernel::kAioStateCompleted);
    CHECK_EQ(local.canary, 0xC0FFEEu);
    local.state = 0;
    CHECK_EQ(kernel::sceKernelAioWaitRequest(id, &local.state, nullptr), PS4_OK);  // sceKernelAioWaitRequest
    CHECK_EQ(local.state, kernel::kAioStateCompleted);
    CHECK_EQ(kernel::sceKernelAioCancelRequest(id, &local.state), PS4_OK);  // sceKernelAioCancelRequest
    CHECK_EQ(kernel::sceKernelAioDeleteRequest(id, &local.state), PS4_OK);  // sceKernelAioDeleteRequest
    CHECK_EQ(local.canary, 0xC0FFEEu);
    CHECK_EQ(results[0].kernel.state, kernel::kAioStateCompleted);  // results stay
    CHECK_EQ(kernel::sceKernelAioPollRequest(id, &local.state), fs_err(kernel::kESRCH));
    CHECK_EQ(kernel::sceKernelAioWaitRequest(id, &local.state, nullptr), fs_err(kernel::kESRCH));
    CHECK_EQ(kernel::sceKernelAioCancelRequest(id, &local.state), fs_err(kernel::kESRCH));
    CHECK_EQ(kernel::sceKernelAioDeleteRequest(id, &local.state), fs_err(kernel::kESRCH));

    // Ids are distinct while live; errors.
    int32_t id2 = -1, id3 = -1;
    CHECK_EQ(kernel::sceKernelAioSubmitReadCommands(reqs, 1, 0, &id2), PS4_OK);
    CHECK_EQ(kernel::sceKernelAioSubmitReadCommands(reqs, 1, 0, &id3), PS4_OK);
    CHECK(id2 > 0 && id3 > 0 && id2 != id3);
    CHECK_EQ(kernel::sceKernelAioDeleteRequest(id2, &local.state), PS4_OK);
    CHECK_EQ(kernel::sceKernelAioDeleteRequest(id3, &local.state), PS4_OK);
    CHECK_EQ(kernel::sceKernelAioSubmitReadCommands(reqs, 0, 0, &id2), fs_err(kernel::kEINVAL));
    CHECK_THROWS_WITH(kernel::sceKernelAioSubmitReadCommands(nullptr, 1, 0, &id2), "null argument");
    CHECK_THROWS_WITH(kernel::sceKernelAioPollRequest(id, nullptr), "null state");
    kernel::KernelAioRWRequest orphan{0, 1, a, nullptr, fd, 0};
    CHECK_THROWS_WITH(kernel::sceKernelAioSubmitReadCommands(&orphan, 1, 0, &id2), "no result record");
    CHECK_EQ(kernel::sceKernelClose(fd), PS4_OK);
}

TEST_CASE(sceKernelOpen_read_lseek_pread_on_the_read_only_app0) {
    TempTree tree;
    const int32_t fd = kernel::sceKernelOpen("/app0/a.txt", kernel::kOpenReadOnly, 0);
    CHECK(fd >= 3);
    char buf[16] = {};
    CHECK_EQ(kernel::sceKernelRead(fd, buf, 5), int64_t{5});
    CHECK_EQ(std::string(buf, 5), std::string("hello"));
    CHECK_EQ(kernel::sceKernelPread(fd, buf, 3, 7), int64_t{3});  // pread does not move the position
    CHECK_EQ(std::string(buf, 3), std::string("ps4"));
    CHECK_EQ(kernel::sceKernelLseek(fd, 0, 1), int64_t{5});
    CHECK_EQ(kernel::sceKernelLseek(fd, -3, 2), int64_t{7});
    kernel::KernelStat st{};
    CHECK_EQ(kernel::sceKernelFstat(fd, &st), PS4_OK);
    CHECK_EQ(st.st_size, int64_t{10});
    CHECK_EQ(st.st_mode & 0170000, int{kernel::kStatModeReg});
    CHECK_EQ(st.st_mode & 0777, 0444);  // read-only mount
    CHECK_EQ(kernel::sceKernelWrite(fd, "x", 1) < 0, true);  // opened read-only
    CHECK_EQ(kernel::sceKernelClose(fd), PS4_OK);
    CHECK_EQ(kernel::sceKernelClose(fd), fs_err(9));  // EBADF

    CHECK_EQ(kernel::sceKernelOpen("/app0/a.txt", kernel::kOpenWriteOnly, 0), fs_err(30));  // EROFS
    CHECK_EQ(kernel::sceKernelOpen("/app0/new", kernel::kOpenCreate | kernel::kOpenReadWrite, 0666), fs_err(30));
    CHECK_EQ(kernel::sceKernelOpen("/app0/missing", kernel::kOpenReadOnly, 0), fs_err(2));  // ENOENT
    CHECK_EQ(kernel::sceKernelMkdir("/app0/d", 0777), fs_err(30));
    CHECK_EQ(kernel::sceKernelUnlink("/app0/a.txt"), fs_err(30));

    // ".." never leaves the mount; unknown or unset mounts fail loudly.
    CHECK(kernel::translate_path("/app0/sub/../../../a.txt") == tree.root / "app0" / "a.txt");
    CHECK_THROWS_WITH(kernel::sceKernelOpen("/hostapp/x", 0, 0), "mount /hostapp is not modelled");
    CHECK_THROWS_WITH(kernel::sceKernelOpen("relative.txt", 0, 0), "relative path");
    CHECK(kernel::unmount("/app0"));  // unmount: one mount at a time
    CHECK(!kernel::unmount("/app0"));
    CHECK_THROWS_WITH(kernel::sceKernelStat("/app0/a.txt", &st), "relink with --app0");
    kernel::unmount_all();
}

TEST_CASE(sceKernelWrite_and_friends_on_a_writable_mount) {
    TempTree tree;
    const int32_t fd = kernel::sceKernelOpen("/temp0/save.bin", kernel::kOpenCreate | kernel::kOpenReadWrite, 0666);
    CHECK(fd >= 3);
    CHECK_EQ(kernel::sceKernelWrite(fd, "abcdef", 6), int64_t{6});
    CHECK_EQ(kernel::sceKernelPwrite(fd, "XY", 2, 1), int64_t{2});
    CHECK_EQ(kernel::sceKernelLseek(fd, 0, 1), int64_t{6});  // pwrite keeps the position
    CHECK_EQ(kernel::sceKernelFsync(fd), PS4_OK);
    CHECK_EQ(kernel::sceKernelFtruncate(fd, 4), PS4_OK);
    kernel::KernelStat st{};
    CHECK_EQ(kernel::sceKernelFstat(fd, &st), PS4_OK);
    CHECK_EQ(st.st_size, int64_t{4});
    CHECK_EQ(kernel::sceKernelClose(fd), PS4_OK);
    char buf[8] = {};
    const int32_t rd = kernel::sceKernelOpen("/temp0/save.bin", kernel::kOpenReadOnly, 0);
    CHECK_EQ(kernel::sceKernelRead(rd, buf, 8), int64_t{4});
    CHECK_EQ(std::string(buf, 4), std::string("aXYd"));
    CHECK_EQ(kernel::sceKernelClose(rd), PS4_OK);
    CHECK_EQ(kernel::sceKernelOpen("/temp0/save.bin", kernel::kOpenCreate | kernel::kOpenExclusive | kernel::kOpenWriteOnly, 0),
             fs_err(17));  // EEXIST

    CHECK_EQ(kernel::sceKernelTruncate("/temp0/save.bin", 2), PS4_OK);
    CHECK_EQ(kernel::sceKernelStat("/temp0/save.bin", &st), PS4_OK);
    CHECK_EQ(st.st_size, int64_t{2});
    CHECK_EQ(kernel::sceKernelRename("/temp0/save.bin", "/temp0/renamed.bin"), PS4_OK);
    CHECK_EQ(kernel::sceKernelStat("/temp0/save.bin", &st), fs_err(2));
    CHECK_EQ(kernel::sceKernelMkdir("/temp0/dir", 0777), PS4_OK);
    CHECK_EQ(kernel::sceKernelMkdir("/temp0/dir", 0777), fs_err(17));
    CHECK_EQ(kernel::sceKernelMkdir("/temp0/no/such", 0777), fs_err(2));
    CHECK_EQ(kernel::sceKernelRename("/temp0/renamed.bin", "/temp0/dir/f"), PS4_OK);
    CHECK_EQ(kernel::sceKernelRmdir("/temp0/dir"), fs_err(66));  // ENOTEMPTY (FreeBSD)
    CHECK_EQ(kernel::sceKernelUnlink("/temp0/dir"), fs_err(1));  // EPERM: unlink of a directory
    CHECK_EQ(kernel::sceKernelUnlink("/temp0/dir/f"), PS4_OK);
    CHECK_EQ(kernel::sceKernelRmdir("/temp0/dir"), PS4_OK);
    CHECK_EQ(kernel::sceKernelStat("/temp0/dir", &st), fs_err(2));
}

TEST_CASE(sceKernelGetdirentries_returns_freebsd_dirents) {
    TempTree tree;
    const int32_t fd = kernel::sceKernelOpen("/app0", kernel::kOpenReadOnly | kernel::kOpenDirectory, 0);
    CHECK(fd >= 3);
    CHECK_EQ(kernel::sceKernelRead(fd, nullptr, 0), int64_t{fs_err(21)});  // EISDIR
    char buf[512];
    int64_t base = -1;
    std::map<std::string, int> types;
    for (;;) {
        const int32_t n = kernel::sceKernelGetdirentries(fd, buf, 40, &base);  // small buffer: several calls
        CHECK(n >= 0);
        if (n <= 0) break;
        for (int32_t at = 0; at < n;) {
            std::uint16_t reclen = 0;
            std::memcpy(&reclen, buf + at + 4, 2);
            const auto namlen = static_cast<std::uint8_t>(buf[at + 7]);
            CHECK_EQ(reclen % 4, 0);
            CHECK_EQ(buf[at + 8 + namlen], '\0');
            types[std::string(buf + at + 8, namlen)] = static_cast<std::uint8_t>(buf[at + 6]);
            at += reclen;
        }
    }
    CHECK_EQ(types.size(), std::size_t{4});
    CHECK_EQ(types["."], int{kernel::kDirentDir});
    CHECK_EQ(types[".."], int{kernel::kDirentDir});
    CHECK_EQ(types["sub"], int{kernel::kDirentDir});
    CHECK_EQ(types["a.txt"], int{kernel::kDirentReg});
    CHECK_EQ(kernel::sceKernelLseek(fd, 0, 0), int64_t{0});  // rewind
    CHECK(kernel::sceKernelGetdirentries(fd, buf, sizeof buf, &base) > 0);
    CHECK_EQ(base, int64_t{0});
    CHECK_EQ(kernel::sceKernelClose(fd), PS4_OK);
    kernel::KernelStat st{};
    CHECK_EQ(kernel::sceKernelStat("/app0/sub", &st), PS4_OK);
    CHECK_EQ(st.st_mode & 0170000, int{kernel::kStatModeDir});
    CHECK_EQ(kernel::sceKernelOpen("/app0/a.txt", kernel::kOpenDirectory, 0), fs_err(20));  // ENOTDIR

    for (const char* n : {"sceKernelOpen", "sceKernelClose", "sceKernelRead", "sceKernelWrite", "sceKernelPread",
                          "sceKernelPwrite", "sceKernelLseek", "sceKernelFsync", "sceKernelFtruncate", "sceKernelFstat",
                          "sceKernelGetdirentries", "sceKernelStat", "sceKernelMkdir", "sceKernelRmdir",
                          "sceKernelUnlink", "sceKernelRename", "sceKernelTruncate"}) {
        const ps4::NidEntry* e = find_entry(n);
        CHECK(e != nullptr && e->implemented);
    }
}

TEST_CASE(_write_and__read_set_errno_and_reach_the_std_streams) {
    TempTree tree;
    CHECK_EQ(kernel::posix_write(1, "[test] _write to stdout\n", 24), int64_t{24});  // _write
    CHECK_EQ(kernel::sceKernelWrite(2, "", 0), int64_t{0});
    *kernel::errno_location() = 0;  // __error
    char buf[4];
    CHECK_EQ(kernel::posix_read(77, buf, 4), int64_t{-1});  // _read on a bad descriptor
    CHECK_EQ(*kernel::errno_location(), 9);                  // EBADF
    const int32_t fd = kernel::sceKernelOpen("/app0/a.txt", kernel::kOpenReadOnly, 0);
    CHECK_EQ(kernel::posix_read(fd, buf, 4), int64_t{4});
    CHECK_EQ(std::string(buf, 4), std::string("hell"));
    CHECK_EQ(kernel::posix_write(fd, "x", 1), int64_t{-1});  // opened read-only
    CHECK(*kernel::errno_location() != 0);
    CHECK_EQ(kernel::sceKernelClose(fd), PS4_OK);
    // stat: the POSIX form of sceKernelStat.
    kernel::KernelStat st{};
    CHECK_EQ(kernel::posix_stat("/app0/a.txt", &st), 0);  // stat
    CHECK_EQ(st.st_size, int64_t{10});                    // "hello, ps4"
    *kernel::errno_location() = 0;
    CHECK_EQ(kernel::posix_stat("/app0/missing.txt", &st), -1);
    CHECK_EQ(*kernel::errno_location(), 2);  // ENOENT
    CHECK_THROWS_WITH(kernel::sceKernelRead(0, buf, 1), "standard input");
    int32_t other_thread_errno = -1;
    std::thread([&] { other_thread_errno = *kernel::errno_location(); }).join();
    CHECK_EQ(other_thread_errno, 0);  // errno is per thread
    for (const char* n : {"__error", "_read", "_write", "stat"}) {
        const ps4::NidEntry* e = find_entry(n);
        CHECK(e != nullptr && e->implemented);
    }
}

TEST_CASE(sceKernelConvertUtcToLocaltime_and_back_in_utc) {
    kernel::KernelTimezoneInfo tz;
    std::memset(&tz, 0xAB, sizeof tz);
    int64_t local = 0;
    int32_t dst = -1;
    CHECK_EQ(kernel::sceKernelConvertUtcToLocaltime(1700000000, &local, &tz, &dst), PS4_OK);
    CHECK_EQ(local, int64_t{1700000000});
    CHECK_EQ(dst, 0);
    for (uint8_t b : tz.bytes) CHECK_EQ(b, uint8_t{0});  // no offset, no DST
    int64_t utc = 0;
    std::memset(&tz, 0xAB, sizeof tz);
    dst = -1;
    CHECK_EQ(kernel::sceKernelConvertLocaltimeToUtc(local, 1, &utc, &tz, &dst), PS4_OK);
    CHECK_EQ(utc, int64_t{1700000000});
    CHECK_EQ(dst, 0);
    for (uint8_t b : tz.bytes) CHECK_EQ(b, uint8_t{0});
    CHECK_EQ(kernel::sceKernelConvertUtcToLocaltime(5, &local, nullptr, nullptr), PS4_OK);  // optional outputs
    CHECK_EQ(local, int64_t{5});
    const int32_t einval = static_cast<int32_t>(kernel::kSceKernelErrorBase | kernel::kEINVAL);
    CHECK_EQ(kernel::sceKernelConvertUtcToLocaltime(5, nullptr, &tz, &dst), einval);
    CHECK_EQ(kernel::sceKernelConvertLocaltimeToUtc(5, 0, nullptr, &tz, &dst), einval);
    for (const char* n : {"sceKernelConvertUtcToLocaltime", "sceKernelConvertLocaltimeToUtc"}) {
        const ps4::NidEntry* e = find_entry(n);
        CHECK(e != nullptr && e->implemented);
    }
}

TEST_CASE(sigprocmask_keeps_a_per_thread_mask) {
    kernel::KernelSigset set{}, old{};
    set.bits[0] = (1u << 1) | (1u << 8) | (1u << 16);  // SIGINT (2), SIGKILL (9), SIGSTOP (17)
    CHECK_EQ(kernel::sigprocmask(kernel::kSigBlock, &set, &old), 0);  // sigprocmask / _sigprocmask
    CHECK_EQ(old.bits[0], 0u);
    // As libc's setjmp asks: SIG_BLOCK with no set only reads the mask.
    CHECK_EQ(kernel::sigprocmask(kernel::kSigBlock, nullptr, &old), 0);
    CHECK_EQ(old.bits[0], 1u << 1);  // SIGKILL / SIGSTOP were not blocked
    set = {};
    set.bits[3] = 0x80000000u;  // signal 128
    CHECK_EQ(kernel::sigprocmask(kernel::kSigSetmask, &set, nullptr), 0);
    CHECK_EQ(kernel::sigprocmask(kernel::kSigUnblock, &set, &old), 0);
    CHECK(old.bits[3] == 0x80000000u && old.bits[0] == 0u);
    CHECK_EQ(kernel::sigprocmask(kernel::kSigBlock, nullptr, &old), 0);
    CHECK_EQ(old.bits[3], 0u);
    // Unknown `how`: -1 and errno EINVAL.
    CHECK_EQ(kernel::sigprocmask(0, &set, nullptr), -1);
    CHECK_EQ(*kernel::errno_location(), kernel::kEINVAL);
    // Each thread has its own mask.
    set = {};
    set.bits[0] = 1u << 4;
    CHECK_EQ(kernel::sigprocmask(kernel::kSigSetmask, &set, nullptr), 0);
    uint32_t other = 99;
    std::thread([&] {
        kernel::KernelSigset o{};
        kernel::sigprocmask(kernel::kSigBlock, nullptr, &o);
        other = o.bits[0];
    }).join();
    CHECK_EQ(other, 0u);
    CHECK_EQ(kernel::sigprocmask(kernel::kSigSetmask, &old, nullptr), 0);  // restore (empty)
    for (const char* n : {"sigprocmask", "_sigprocmask"}) {
        const ps4::NidEntry* e = find_entry(n);
        CHECK(e != nullptr && e->implemented);
    }
}

TEST_CASE(clock_gettime_gettimeofday_and_sleeping) {
    kernel::KernelTimespec a{}, b{};
    CHECK_EQ(kernel::sceKernelClockGettime(kernel::kClockMonotonic, &a), PS4_OK);  // sceKernelClockGettime
    const kernel::KernelTimespec twenty_ms{0, 20000000};
    CHECK_EQ(kernel::sceKernelNanosleep(&twenty_ms, nullptr), PS4_OK);
    CHECK_EQ(kernel::clock_gettime(kernel::kClockUptime, &b), 0);  // clock_gettime: same steady clock
    const double dt = static_cast<double>(b.tv_sec - a.tv_sec) + static_cast<double>(b.tv_nsec - a.tv_nsec) * 1e-9;
    CHECK(dt >= 0.019 && dt < 1.0);
    CHECK(a.tv_nsec >= 0 && a.tv_nsec < 1000000000);

    kernel::KernelTimespec rt{};
    CHECK_EQ(kernel::clock_gettime(kernel::kClockRealtime, &rt), 0);
    CHECK(rt.tv_sec > 1700000000);  // after Nov 2023: really wall-clock time
    kernel::KernelTimeval tv{};
    kernel::KernelTimezone tz{5, 5};
    CHECK_EQ(kernel::gettimeofday(&tv, &tz), 0);  // gettimeofday
    CHECK(tv.tv_sec >= rt.tv_sec && tv.tv_usec >= 0 && tv.tv_usec < 1000000);
    CHECK_EQ(tz.tz_minuteswest, 0);
    CHECK_EQ(kernel::sceKernelGettimeofday(&tv), PS4_OK);  // sceKernelGettimeofday
    kernel::KernelTimespec sec{};
    CHECK_EQ(kernel::sceKernelClockGettime(kernel::kClockSecond, &sec), PS4_OK);
    CHECK_EQ(sec.tv_nsec, int64_t{0});

    kernel::KernelTimespec res{};
    CHECK_EQ(kernel::clock_getres(kernel::kClockMonotonic, &res), 0);  // clock_getres
    CHECK(res.tv_sec == 0 && res.tv_nsec > 0);
    CHECK_EQ(kernel::sceKernelClockGetres(kernel::kClockSecond, &res), PS4_OK);  // sceKernelClockGetres
    CHECK_EQ(res.tv_sec, int64_t{1});

    *kernel::errno_location() = 0;
    CHECK_EQ(kernel::clock_gettime(99, &a), -1);
    CHECK_EQ(*kernel::errno_location(), kernel::kEINVAL);
    CHECK_EQ(kernel::sceKernelClockGettime(99, &a), static_cast<int32_t>(kernel::kSceKernelErrorBase | 22));
    CHECK_THROWS_WITH(kernel::clock_gettime(kernel::kClockThreadCputime, &a), "CPU time");
    const kernel::KernelTimespec bad_nsec{0, 2000000000};
    CHECK_EQ(kernel::nanosleep(&bad_nsec, nullptr), -1);  // nanosleep
    CHECK_EQ(kernel::usleep(1000), 0);  // usleep
    CHECK_EQ(kernel::sceKernelSleep(0), PS4_OK);  // sceKernelSleep
    const std::uint64_t t0 = kernel::sceKernelReadTsc();  // sceKernelReadTsc
    CHECK(kernel::sceKernelReadTsc() > t0);
    for (const char* n : {"clock_gettime", "sceKernelClockGettime", "clock_getres", "sceKernelClockGetres",
                          "gettimeofday", "sceKernelGettimeofday", "nanosleep", "sceKernelNanosleep", "usleep",
                          "sceKernelSleep", "sceKernelReadTsc"}) {
        const ps4::NidEntry* e = find_entry(n);
        CHECK(e != nullptr && e->implemented);
    }
}

TEST_CASE(runtime_mounts_app0_and_writable_folders_next_to_the_exe) {
    rtk::mount_title_filesystem("C:/some/dump/uroot");
    CHECK(kernel::translate_path("/app0/eboot.bin") == stdfs::path(u8"C:/some/dump/uroot") / "eboot.bin");
    const auto temp = kernel::translate_path("/temp0/x");
    CHECK(temp.parent_path() == rtk::host_executable_dir() / "ps4fs" / "temp0");
    CHECK(stdfs::is_directory(temp.parent_path()));
    CHECK(kernel::translate_path("/download0/x").parent_path() == rtk::host_executable_dir() / "ps4fs" / "download0");
    kernel::unmount_all();
}

TEST_CASE(runtime_start_rejects_foreign_start_info) {
    ps4::rt::StartInfo info{};
    CHECK_THROWS_WITH(rtk::run(&info), "bad StartInfo");
    info.magic = ps4::rt::kStartInfoMagic;
    info.version = ps4::rt::kStartInfoVersion + 1;
    CHECK_THROWS_WITH(rtk::run(&info), "relink the title");
}

// ---- pthread mutexes ------------------------------------------------------------------
namespace {
int32_t sce(int32_t err) { return static_cast<int32_t>(kernel::kSceKernelErrorBase | err); }

template <typename F>
int32_t on_other_thread(F f) {
    int32_t r = -1;
    std::thread t([&] { r = f(); });
    t.join();
    return r;
}
}  // namespace

TEST_CASE(scePthreadMutexattr_init_settype_destroy) {
    kernel::ScePthreadMutexattr attr = nullptr;
    CHECK_EQ(kernel::scePthreadMutexattrInit(&attr), PS4_OK);
    CHECK(attr != nullptr);
    CHECK_EQ(kernel::scePthreadMutexattrSettype(&attr, kernel::kMutexRecursive), PS4_OK);
    CHECK_EQ(kernel::scePthreadMutexattrSettype(&attr, 99), sce(kernel::kEINVAL));
    CHECK_EQ(kernel::scePthreadMutexattrDestroy(&attr), PS4_OK);
    CHECK(attr == nullptr);
    CHECK_EQ(kernel::scePthreadMutexattrInit(nullptr), sce(kernel::kEINVAL));
    // POSIX layer: same objects, plain errno results.
    CHECK_EQ(kernel::pthread_mutexattr_init(&attr), 0);
    CHECK_EQ(kernel::pthread_mutexattr_settype(&attr, 0), kernel::kEINVAL);
    CHECK_EQ(kernel::pthread_mutexattr_settype(&attr, kernel::kMutexNormal), 0);
    CHECK_EQ(kernel::pthread_mutexattr_destroy(&attr), 0);
    CHECK_EQ(kernel::pthread_mutexattr_destroy(&attr), kernel::kEINVAL);  // already destroyed
}

TEST_CASE(scePthreadMutex_errorcheck_is_the_default) {
    kernel::ScePthreadMutex m = nullptr;
    CHECK_EQ(kernel::scePthreadMutexInit(&m, nullptr, "test"), PS4_OK);
    CHECK_EQ(kernel::scePthreadMutexLock(&m), PS4_OK);
    CHECK_EQ(kernel::scePthreadMutexLock(&m), sce(kernel::kEDEADLK));  // relock by owner
    CHECK_EQ(on_other_thread([&] { return kernel::scePthreadMutexUnlock(&m); }), sce(kernel::kEPERM));
    CHECK_EQ(kernel::scePthreadMutexDestroy(&m), sce(kernel::kEBUSY));
    CHECK_EQ(kernel::scePthreadMutexUnlock(&m), PS4_OK);
    CHECK_EQ(kernel::scePthreadMutexUnlock(&m), sce(kernel::kEPERM));  // not locked
    CHECK_EQ(kernel::scePthreadMutexDestroy(&m), PS4_OK);
    CHECK(m == nullptr);
}

TEST_CASE(pthread_mutex_recursive_and_trylock) {
    kernel::ScePthreadMutexattr attr = nullptr;
    CHECK_EQ(kernel::pthread_mutexattr_init(&attr), 0);
    CHECK_EQ(kernel::pthread_mutexattr_settype(&attr, kernel::kMutexRecursive), 0);
    kernel::ScePthreadMutex m = nullptr;
    CHECK_EQ(kernel::pthread_mutex_init(&m, &attr), 0);
    CHECK_EQ(kernel::pthread_mutexattr_destroy(&attr), 0);  // the mutex keeps its type

    CHECK_EQ(kernel::pthread_mutex_lock(&m), 0);
    CHECK_EQ(kernel::pthread_mutex_lock(&m), 0);
    CHECK_EQ(kernel::pthread_mutex_trylock(&m), 0);
    CHECK_EQ(on_other_thread([&] { return kernel::pthread_mutex_trylock(&m); }), kernel::kEBUSY);
    CHECK_EQ(kernel::pthread_mutex_unlock(&m), 0);
    CHECK_EQ(kernel::pthread_mutex_unlock(&m), 0);
    CHECK_EQ(on_other_thread([&] { return kernel::pthread_mutex_trylock(&m); }), kernel::kEBUSY);
    CHECK_EQ(kernel::pthread_mutex_unlock(&m), 0);  // third unlock releases it
    CHECK_EQ(on_other_thread([&] {
                 const int32_t r = kernel::pthread_mutex_trylock(&m);
                 if (r == 0) kernel::pthread_mutex_unlock(&m);
                 return r;
             }),
             0);
    CHECK_EQ(kernel::pthread_mutex_destroy(&m), 0);
}

TEST_CASE(pthread_mutex_static_initializers_work_without_init) {
    kernel::ScePthreadMutex plain = nullptr;  // PTHREAD_MUTEX_INITIALIZER
    CHECK_EQ(kernel::pthread_mutex_lock(&plain), 0);
    CHECK(plain != nullptr);
    CHECK_EQ(kernel::pthread_mutex_lock(&plain), kernel::kEDEADLK);  // default: errorcheck
    CHECK_EQ(kernel::pthread_mutex_unlock(&plain), 0);
    CHECK_EQ(kernel::pthread_mutex_destroy(&plain), 0);

    auto adaptive = reinterpret_cast<kernel::ScePthreadMutex>(uintptr_t{1});  // ADAPTIVE_INITIALIZER
    CHECK_EQ(kernel::pthread_mutex_trylock(&adaptive), 0);
    CHECK(adaptive != reinterpret_cast<kernel::ScePthreadMutex>(uintptr_t{1}));
    CHECK_EQ(kernel::pthread_mutex_unlock(&adaptive), 0);
    CHECK_EQ(kernel::pthread_mutex_destroy(&adaptive), 0);

    kernel::ScePthreadMutex unused = nullptr;  // destroying an untouched initializer is fine
    CHECK_EQ(kernel::pthread_mutex_destroy(&unused), 0);
    CHECK_EQ(kernel::pthread_mutex_lock(nullptr), kernel::kEINVAL);
}

TEST_CASE(pthread_mutex_normal_relock_fails_loudly_instead_of_hanging) {
    kernel::ScePthreadMutexattr attr = nullptr;
    kernel::ScePthreadMutex m = nullptr;
    CHECK_EQ(kernel::pthread_mutexattr_init(&attr), 0);
    CHECK_EQ(kernel::pthread_mutexattr_settype(&attr, kernel::kMutexNormal), 0);
    CHECK_EQ(kernel::pthread_mutex_init(&m, &attr), 0);
    CHECK_EQ(kernel::pthread_mutex_lock(&m), 0);
    bool threw = false;
    try {
        kernel::pthread_mutex_lock(&m);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    CHECK_EQ(kernel::pthread_mutex_unlock(&m), 0);
    CHECK_EQ(kernel::pthread_mutex_destroy(&m), 0);
    CHECK_EQ(kernel::pthread_mutexattr_destroy(&attr), 0);
}

TEST_CASE(pthread_mutex_excludes_concurrent_threads) {
    kernel::ScePthreadMutex m = nullptr;
    CHECK_EQ(kernel::scePthreadMutexInit(&m, nullptr, nullptr), PS4_OK);
    long counter = 0;
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < 2000; ++i) {
                kernel::scePthreadMutexLock(&m);
                const long v = counter;
                std::this_thread::yield();
                counter = v + 1;
                kernel::scePthreadMutexUnlock(&m);
            }
        });
    }
    for (auto& t : threads) t.join();
    CHECK_EQ(counter, 8000L);
    CHECK_EQ(kernel::scePthreadMutexDestroy(&m), PS4_OK);
}

TEST_CASE(pthread_mutex_functions_are_registered_as_implemented) {
    for (const char* name : {"scePthreadMutexattrInit", "scePthreadMutexattrDestroy", "scePthreadMutexattrSettype",
                             "scePthreadMutexInit", "scePthreadMutexDestroy", "scePthreadMutexLock",
                             "scePthreadMutexUnlock", "pthread_mutexattr_init", "pthread_mutexattr_destroy",
                             "pthread_mutexattr_settype", "pthread_mutex_init", "pthread_mutex_destroy",
                             "pthread_mutex_lock", "pthread_mutex_trylock", "pthread_mutex_unlock"}) {
        const ps4::NidEntry* e = find_entry(name);
        CHECK(e != nullptr);
        if (e != nullptr) CHECK(e->implemented);
    }
}

TEST_CASE(sceKernelAddHRTimerEvent_fires_once_after_its_time) {
    using clock = std::chrono::steady_clock;
    KernelEqueue* eq = nullptr;
    CHECK_EQ(kernel::sceKernelCreateEqueue(&eq, "timer"), PS4_OK);
    const kernel::KernelTimespec us100{0, 100000};  // God of War's timer
    int payload = 0;
    CHECK_EQ(kernel::sceKernelAddHRTimerEvent(reinterpret_cast<KernelEqueue*>(&payload), 0, &us100, nullptr),
             static_cast<int32_t>(0x80020009u));  // EBADF
    CHECK_EQ(kernel::sceKernelAddHRTimerEvent(eq, 0, nullptr, nullptr), static_cast<int32_t>(0x80020016u));  // EINVAL
    const kernel::KernelTimespec bad_ns{0, 1000000000};
    const kernel::KernelTimespec negative{-1, 0};
    CHECK_EQ(kernel::sceKernelAddHRTimerEvent(eq, 0, &bad_ns, nullptr), static_cast<int32_t>(0x80020016u));
    CHECK_EQ(kernel::sceKernelAddHRTimerEvent(eq, 0, &negative, nullptr), static_cast<int32_t>(0x80020016u));

    // God of War's use: add the timer, wait forever for it.
    kernel::KernelEvent ev[2]{};
    int32_t out = -1;
    auto start = clock::now();
    CHECK_EQ(kernel::sceKernelAddHRTimerEvent(eq, 5, &us100, &payload), PS4_OK);  // sceKernelAddHRTimerEvent
    CHECK_EQ(kernel::sceKernelWaitEqueue(eq, ev, 2, &out, nullptr), PS4_OK);
    CHECK(clock::now() - start >= std::chrono::microseconds(100));
    CHECK_EQ(out, 1);
    CHECK_EQ(ev[0].ident, uint64_t{5});
    CHECK_EQ(int{ev[0].filter}, -15);  // EVFILT_HRTIMER
    CHECK_EQ(ev[0].data, int64_t{1});
    CHECK(ev[0].udata == &payload);
    const uint32_t no_wait = 0;
    CHECK_EQ(kernel::sceKernelWaitEqueue(eq, ev, 2, &out, &no_wait), static_cast<int32_t>(0x8002003Cu));  // one-shot

    // A wait shorter than the timer times out; a longer one gets it, not before its time.
    const kernel::KernelTimespec ms50{0, 50000000};
    start = clock::now();
    CHECK_EQ(kernel::sceKernelAddHRTimerEvent(eq, 5, &ms50, nullptr), PS4_OK);
    const uint32_t ms5 = 5000;
    CHECK_EQ(kernel::sceKernelWaitEqueue(eq, ev, 2, &out, &ms5), static_cast<int32_t>(0x8002003Cu));
    CHECK_EQ(out, 0);
    const uint32_t s2 = 2000000;
    CHECK_EQ(kernel::sceKernelWaitEqueue(eq, ev, 2, &out, &s2), PS4_OK);
    CHECK(clock::now() - start >= std::chrono::milliseconds(50));
    CHECK_EQ(out, 1);

    // Adding it again re-arms it with the new time, also while a thread already waits.
    const kernel::KernelTimespec s10{10, 0};
    const kernel::KernelTimespec ms1{0, 1000000};
    CHECK_EQ(kernel::sceKernelAddHRTimerEvent(eq, 9, &s10, nullptr), PS4_OK);
    start = clock::now();
    std::thread rearm([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CHECK_EQ(kernel::sceKernelAddHRTimerEvent(eq, 9, &ms1, nullptr), PS4_OK);
    });
    CHECK_EQ(kernel::sceKernelWaitEqueue(eq, ev, 2, &out, nullptr), PS4_OK);
    rearm.join();
    CHECK(clock::now() - start < std::chrono::seconds(5));
    CHECK_EQ(out, 1);
    CHECK_EQ(ev[0].ident, uint64_t{9});
    CHECK_EQ(kernel::sceKernelDeleteEqueue(eq), PS4_OK);
}

TEST_CASE(sceKernelCreateEqueue_user_events_reach_a_waiting_thread) {
    KernelEqueue* eq = nullptr;
    CHECK_EQ(kernel::sceKernelCreateEqueue(&eq, "trophy"), PS4_OK);  // sceKernelCreateEqueue
    CHECK(eq != nullptr);
    const uint32_t no_wait = 0;
    kernel::KernelEvent ev[4]{};
    int32_t out = -1;
    CHECK_EQ(kernel::sceKernelWaitEqueue(eq, ev, 4, &out, &no_wait), static_cast<int32_t>(0x8002003Cu));  // ETIMEDOUT
    CHECK_EQ(out, 0);

    CHECK_EQ(kernel::sceKernelTriggerUserEvent(eq, 7, nullptr), static_cast<int32_t>(0x80020002u));  // ENOENT
    CHECK_EQ(kernel::sceKernelAddUserEvent(eq, 7), PS4_OK);  // sceKernelAddUserEvent
    CHECK_EQ(kernel::sceKernelAddUserEvent(eq, 3), PS4_OK);

    // A thread blocked in sceKernelWaitEqueue wakes up when another thread triggers.
    int payload = 0;
    std::thread producer([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CHECK_EQ(kernel::sceKernelTriggerUserEvent(eq, 7, &payload), PS4_OK);  // sceKernelTriggerUserEvent
    });
    CHECK_EQ(kernel::sceKernelWaitEqueue(eq, ev, 4, &out, nullptr), PS4_OK);  // sceKernelWaitEqueue
    producer.join();
    CHECK_EQ(out, 1);
    CHECK_EQ(ev[0].ident, uint64_t{7});
    CHECK_EQ(int{ev[0].filter}, -11);
    CHECK(ev[0].udata == &payload);

    // Level-triggered: still reported until deleted; several come back in trigger order.
    CHECK_EQ(kernel::sceKernelTriggerUserEvent(eq, 3, nullptr), PS4_OK);
    CHECK_EQ(kernel::sceKernelWaitEqueue(eq, ev, 4, &out, &no_wait), PS4_OK);
    CHECK_EQ(out, 2);
    CHECK_EQ(ev[0].ident, uint64_t{7});
    CHECK_EQ(ev[1].ident, uint64_t{3});
    CHECK_EQ(kernel::sceKernelWaitEqueue(eq, ev, 1, &out, &no_wait), PS4_OK);
    CHECK_EQ(out, 1);
    CHECK_EQ(kernel::sceKernelDeleteUserEvent(eq, 7), PS4_OK);  // sceKernelDeleteUserEvent
    CHECK_EQ(kernel::sceKernelDeleteUserEvent(eq, 7), static_cast<int32_t>(0x80020002u));
    CHECK_EQ(kernel::sceKernelDeleteUserEvent(eq, 3), PS4_OK);
    CHECK_EQ(kernel::sceKernelWaitEqueue(eq, ev, 4, &out, &no_wait), static_cast<int32_t>(0x8002003Cu));

    CHECK_THROWS_WITH(kernel::sceKernelWaitEqueue(eq, ev, 0, &out, &no_wait), "not modelled");
    CHECK_THROWS_WITH(kernel::sceKernelWaitEqueue(eq, nullptr, 1, &out, &no_wait), "null argument");

    // Deleting the queue wakes a waiter with EBADF; the handle is dead afterwards.
    std::thread waiter([&] {
        int32_t n = -1;
        kernel::KernelEvent e{};
        CHECK_EQ(kernel::sceKernelWaitEqueue(eq, &e, 1, &n, nullptr), static_cast<int32_t>(0x80020009u));
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_EQ(kernel::sceKernelDeleteEqueue(eq), PS4_OK);  // sceKernelDeleteEqueue
    waiter.join();
    CHECK_EQ(kernel::sceKernelDeleteEqueue(eq), static_cast<int32_t>(0x80020009u));  // EBADF
    CHECK_EQ(kernel::sceKernelAddUserEvent(eq, 1), static_cast<int32_t>(0x80020009u));
    CHECK_THROWS_WITH(kernel::sceKernelCreateEqueue(nullptr, "x"), "null argument");
}

TEST_CASE(equeue_posted_events_are_edge_triggered) {
    KernelEqueue* eq = nullptr;
    CHECK_EQ(kernel::sceKernelCreateEqueue(&eq, "posted"), PS4_OK);
    int tag = 0;
    CHECK_EQ(kernel::equeue_add_event(eq, kernel::kEvfiltDisplay, 5, &tag, nullptr), PS4_OK);  // equeue_add_event
    CHECK_EQ(kernel::equeue_trigger_event(eq, kernel::kEvfiltDisplay, 5, 1234), PS4_OK);      // equeue_trigger_event
    CHECK_EQ(kernel::sceKernelAddUserEvent(eq, 9), PS4_OK);
    CHECK_EQ(kernel::sceKernelTriggerUserEvent(eq, 9, nullptr), PS4_OK);
    kernel::KernelEvent ev[4]{};
    int32_t n = 0;
    CHECK_EQ(kernel::sceKernelWaitEqueue(eq, ev, 4, &n, nullptr), PS4_OK);
    CHECK_EQ(n, 2);  // trigger order: the posted event first
    CHECK_EQ(ev[0].filter, kernel::kEvfiltDisplay);
    CHECK_EQ(ev[0].ident, uint64_t{5});
    CHECK_EQ(ev[0].data, int64_t{1234});
    CHECK(ev[0].udata == &tag);
    CHECK_EQ(ev[1].filter, kernel::kEvfiltUser);
    // Reported once (EV_CLEAR); the user event stays triggered.
    CHECK_EQ(kernel::sceKernelWaitEqueue(eq, ev, 4, &n, nullptr), PS4_OK);
    CHECK_EQ(n, 1);
    CHECK_EQ(ev[0].filter, kernel::kEvfiltUser);
    CHECK_EQ(kernel::sceKernelDeleteUserEvent(eq, 9), PS4_OK);
    // An unreportable event fails the wait loudly.
    CHECK_EQ(kernel::equeue_add_event(eq, kernel::kEvfiltDisplay, 6, nullptr, "id not documented"), PS4_OK);
    CHECK_EQ(kernel::equeue_trigger_event(eq, kernel::kEvfiltDisplay, 6, 0), PS4_OK);
    CHECK_THROWS_WITH(kernel::sceKernelWaitEqueue(eq, ev, 4, &n, nullptr), "id not documented");
    const int32_t enoent = static_cast<int32_t>(kernel::kSceKernelErrorBase | kernel::kENOENT);
    CHECK_EQ(kernel::equeue_delete_event(eq, kernel::kEvfiltDisplay, 6), PS4_OK);  // equeue_delete_event
    CHECK_EQ(kernel::equeue_delete_event(eq, kernel::kEvfiltDisplay, 6), enoent);
    CHECK_EQ(kernel::equeue_trigger_event(eq, kernel::kEvfiltDisplay, 6, 0), enoent);
    CHECK_EQ(kernel::sceKernelDeleteEqueue(eq), PS4_OK);
    const int32_t ebadf = static_cast<int32_t>(kernel::kSceKernelErrorBase | kernel::kEBADF);
    CHECK_EQ(kernel::equeue_add_event(eq, kernel::kEvfiltDisplay, 5, nullptr, nullptr), ebadf);
}

TEST_CASE(sceKernelCreateEventFlag_wait_set_clear_poll) {
    const int32_t esrch = static_cast<int32_t>(0x80020003u), ebusy = static_cast<int32_t>(0x80020010u),
                  einval = static_cast<int32_t>(0x80020016u), etimedout = static_cast<int32_t>(0x8002003Cu),
                  eperm = static_cast<int32_t>(0x80020001u);
    KernelEventFlag* ef = nullptr;
    CHECK_EQ(kernel::sceKernelCreateEventFlag(&ef, "evf", kernel::kEvfAttrMulti, 0, nullptr), PS4_OK);  // sceKernelCreateEventFlag
    // The test title's wait: bit 0, OR | CLEAR_ALL, from another thread's set.
    std::thread setter([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CHECK_EQ(kernel::sceKernelSetEventFlag(ef, 0x5), PS4_OK);  // sceKernelSetEventFlag
    });
    uint64_t result = 0;
    CHECK_EQ(kernel::sceKernelWaitEventFlag(ef, 1, kernel::kEvfWaitOr | kernel::kEvfClearAll, &result, nullptr), PS4_OK);  // sceKernelWaitEventFlag
    setter.join();
    CHECK_EQ(result, uint64_t{0x5});
    CHECK_EQ(kernel::sceKernelPollEventFlag(ef, 1, kernel::kEvfWaitOr, &result), ebusy);  // cleared; sceKernelPollEventFlag
    CHECK_EQ(result, uint64_t{0});

    CHECK_EQ(kernel::sceKernelSetEventFlag(ef, 0x6), PS4_OK);
    CHECK_EQ(kernel::sceKernelPollEventFlag(ef, 0x3, kernel::kEvfWaitAnd, &result), ebusy);  // bit 0 missing
    CHECK_EQ(kernel::sceKernelPollEventFlag(ef, 0x6, kernel::kEvfWaitAnd | kernel::kEvfClearPat, &result), PS4_OK);
    CHECK_EQ(result, uint64_t{0x6});
    CHECK_EQ(kernel::sceKernelSetEventFlag(ef, 0xF0), PS4_OK);
    CHECK_EQ(kernel::sceKernelClearEventFlag(ef, 0x30), PS4_OK);  // keeps 0x30; sceKernelClearEventFlag
    CHECK_EQ(kernel::sceKernelPollEventFlag(ef, 0xFF, kernel::kEvfWaitOr, &result), PS4_OK);
    CHECK_EQ(result, uint64_t{0x30});

    uint32_t timeout = 1000;
    CHECK_EQ(kernel::sceKernelWaitEventFlag(ef, 0x1, kernel::kEvfWaitOr, &result, &timeout), etimedout);
    CHECK_EQ(timeout, 0u);
    CHECK_EQ(kernel::sceKernelWaitEventFlag(ef, 0, kernel::kEvfWaitOr, &result, nullptr), einval);
    CHECK_EQ(kernel::sceKernelWaitEventFlag(ef, 1, kernel::kEvfWaitOr | kernel::kEvfWaitAnd, &result, nullptr), einval);
    CHECK_EQ(kernel::sceKernelDeleteEventFlag(ef), PS4_OK);  // sceKernelDeleteEventFlag
    CHECK_EQ(kernel::sceKernelSetEventFlag(ef, 1), esrch);
    CHECK_EQ(kernel::sceKernelDeleteEventFlag(ef), esrch);

    // A single-waiter flag refuses a second waiter.
    KernelEventFlag* single = nullptr;
    CHECK_EQ(kernel::sceKernelCreateEventFlag(&single, "one", kernel::kEvfAttrSingle, 0, nullptr), PS4_OK);
    std::thread first([&] {
        uint64_t r = 0;
        CHECK_EQ(kernel::sceKernelWaitEventFlag(single, 1, kernel::kEvfWaitOr, &r, nullptr), PS4_OK);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    uint32_t t = 0;
    CHECK_EQ(kernel::sceKernelWaitEventFlag(single, 1, kernel::kEvfWaitOr, &result, &t), eperm);
    CHECK_EQ(kernel::sceKernelSetEventFlag(single, 1), PS4_OK);
    first.join();
    CHECK_EQ(kernel::sceKernelDeleteEventFlag(single), PS4_OK);
    CHECK_EQ(kernel::sceKernelCreateEventFlag(&single, "bad", kernel::kEvfAttrSingle | kernel::kEvfAttrMulti, 0, nullptr),
             einval);
    CHECK_THROWS_WITH(kernel::sceKernelCreateEventFlag(&single, "opt", 0, 0, &t), "not modelled");
}

TEST_CASE(sceKernelLoadStartModule_returns_the_linked_copy) {
    const char* libc_name = "libc";
    const char* libc_file = "libc.prx";
    const char* dlc_name = "dlcldr";
    ps4::rt::LinkedModule mods[2] = {
        {reinterpret_cast<std::uintptr_t>(libc_name), reinterpret_cast<std::uintptr_t>(libc_file)},
        {reinterpret_cast<std::uintptr_t>(dlc_name), 0},  // no DT_SONAME: matched by module name
    };
    rtk::set_linked_modules(mods, 2);
    CHECK_EQ(kernel::sceKernelLoadStartModule("/app0/sce_module/libc.prx", 0, nullptr, 0, nullptr, nullptr), 2);  // sceKernelLoadStartModule
    CHECK_EQ(kernel::sceKernelLoadStartModule("/app0/dlcldr.prx", 0, nullptr, 0, nullptr, nullptr), 3);
    CHECK_THROWS_WITH(kernel::sceKernelLoadStartModule("/app0/other.prx", 0, nullptr, 0, nullptr, nullptr),
                      "relink with --module");
    int32_t res = 0;
    CHECK_THROWS_WITH(kernel::sceKernelLoadStartModule("/app0/dlcldr.prx", 0, nullptr, 0, nullptr, &res),
                      "not modelled");
    rtk::set_linked_modules(nullptr, 0);
}

namespace {
int32_t PS4_SYSV_ABI fake_atexit_count(int32_t module_handle) { return module_handle * 10; }
}  // namespace

TEST_CASE(_sceKernelSetThreadAtexitCount_records_the_count_routine) {
    CHECK_EQ(kernel::pending_thread_atexits(2), 0);  // nothing registered
    kernel::set_thread_atexit_count(&fake_atexit_count);
    CHECK_EQ(kernel::pending_thread_atexits(3), 30);
    kernel::set_thread_atexit_count(nullptr);
    CHECK_EQ(kernel::pending_thread_atexits(3), 0);
    const ps4::NidEntry* e = find_entry("_sceKernelSetThreadAtexitCount");
    CHECK(e != nullptr && e->implemented);
    CHECK_EQ(std::string(e->nid), std::string("pB-yGZ2nQ9o"));
}

namespace {
std::atomic<int32_t> g_reported_module{0};
void PS4_SYSV_ABI fake_atexit_report(int32_t module_handle) { g_reported_module = module_handle; }
}  // namespace

TEST_CASE(_sceKernelSetThreadAtexitReport_records_the_report_routine) {
    kernel::report_thread_atexits(4);  // nothing registered: no call
    CHECK_EQ(g_reported_module.load(), 0);
    kernel::set_thread_atexit_report(&fake_atexit_report);
    kernel::report_thread_atexits(5);
    CHECK_EQ(g_reported_module.load(), 5);
    kernel::set_thread_atexit_report(nullptr);
    kernel::report_thread_atexits(6);
    CHECK_EQ(g_reported_module.load(), 5);
    const ps4::NidEntry* e = find_entry("_sceKernelSetThreadAtexitReport");
    CHECK(e != nullptr && e->implemented);
    CHECK_EQ(std::string(e->nid), std::string("WhCc1w3EhSI"));
}

TEST_CASE(sceKernelCreateSema_wait_signal_poll) {
    const int32_t esrch = static_cast<int32_t>(0x80020003u), ebusy = static_cast<int32_t>(0x80020010u),
                  einval = static_cast<int32_t>(0x80020016u), etimedout = static_cast<int32_t>(0x8002003Cu);
    KernelSema* sem = nullptr;
    CHECK_EQ(kernel::sceKernelCreateSema(&sem, "sema", kernel::kSemaAttrThFifo, 0, 2, nullptr), PS4_OK);  // sceKernelCreateSema
    std::thread signaller([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CHECK_EQ(kernel::sceKernelSignalSema(sem, 1), PS4_OK);  // sceKernelSignalSema
    });
    CHECK_EQ(kernel::sceKernelWaitSema(sem, 1, nullptr), PS4_OK);  // sceKernelWaitSema: woken by the signal
    signaller.join();
    CHECK_EQ(kernel::sceKernelPollSema(sem, 1), ebusy);  // sceKernelPollSema: the unit was taken
    CHECK_EQ(kernel::sceKernelSignalSema(sem, 2), PS4_OK);
    CHECK_EQ(kernel::sceKernelSignalSema(sem, 1), einval);  // past the maximum
    CHECK_EQ(kernel::sceKernelPollSema(sem, 2), PS4_OK);
    uint32_t timeout = 1000;
    CHECK_EQ(kernel::sceKernelWaitSema(sem, 1, &timeout), etimedout);
    CHECK_EQ(timeout, 0u);
    CHECK_EQ(kernel::sceKernelWaitSema(sem, 3, nullptr), einval);  // more than the maximum
    CHECK_EQ(kernel::sceKernelSignalSema(sem, 0), einval);
    CHECK_EQ(kernel::sceKernelDeleteSema(sem), PS4_OK);  // sceKernelDeleteSema
    CHECK_EQ(kernel::sceKernelSignalSema(sem, 1), esrch);
    CHECK_EQ(kernel::sceKernelCreateSema(&sem, "bad", 0, 3, 2, nullptr), einval);
    CHECK_THROWS_WITH(kernel::sceKernelCreateSema(&sem, "opt", 0, 0, 1, &timeout), "not modelled");
}

TEST_CASE(guest_watch_records_cpu_writes_to_watched_memory) {
    namespace gw = ps4::libkernel::guest_watch;
    void* p = nullptr;
    CHECK_EQ(kernel::sceKernelMapNamedFlexibleMemory(&p, 0x40000, kRW, 0, "watched"), PS4_OK);
    auto* bytes = static_cast<volatile std::uint8_t*>(p);
    const auto a = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(p));
    uint64_t g = 0;
#if defined(_WIN32)
    CHECK(gw::watch(a + 0x100, a + 0x200, &g));  // watch
    CHECK(!gw::written_since(a + 0x100, a + 0x200, g));  // written_since
    bytes[0x150] = 7;  // faults once, is recorded and goes through
    CHECK_EQ(bytes[0x150], std::uint8_t{7});
    CHECK(gw::written_since(a + 0x100, a + 0x200, g));
    // Watched again: clean until the next write; other units are not affected.
    CHECK(gw::watch(a + 0x100, a + 0x200, &g));
    uint64_t g2 = 0;
    CHECK(gw::watch(a + 0x10000, a + 0x10010, &g2));
    bytes[0x180] = 8;
    CHECK(gw::written_since(a + 0x100, a + 0x200, g));
    CHECK(!gw::written_since(a + 0x10000, a + 0x10010, g2));
    // A write the OS will make is noted first (note_write); a file read into a watched buffer works.
    gw::note_write(a + 0x10000, a + 0x10004);
    CHECK(gw::written_since(a + 0x10000, a + 0x10010, g2));
    {
        TempTree tree;
        CHECK(gw::watch(a + 0x10000, a + 0x10010, &g2));
        const int32_t fd = kernel::sceKernelOpen("/app0/a.txt", kernel::kOpenReadOnly, 0);
        CHECK_EQ(kernel::sceKernelRead(fd, reinterpret_cast<void*>(a + 0x10000), 5), int64_t{5});
        CHECK_EQ(bytes[0x10000], std::uint8_t{'h'});
        CHECK(gw::written_since(a + 0x10000, a + 0x10010, g2));
        kernel::sceKernelClose(fd);
    }
    // While the OS writes a range (begin_write .. end_write: a file read under way), its units
    // cannot be watched - a kernel-mode write to a read-only page would fail the read.
    CHECK(gw::watch(a + 0x10000, a + 0x10010, &g2));
    gw::begin_write(a + 0x10008, a + 0x10100);  // begin_write
    CHECK(gw::written_since(a + 0x10000, a + 0x10010, g2));  // (noted, and writable again)
    const uint64_t refused_writing = gw::stats().refused_writing;
    CHECK(!gw::watch(a + 0x10000, a + 0x10010, &g2));
    CHECK_EQ(gw::stats().refused_writing, refused_writing + 1);
    bytes[0x10008] = 9;  // (no fault: not protected)
    gw::end_write(a + 0x10008, a + 0x10100);  // end_write
    CHECK(gw::watch(a + 0x10000, a + 0x10010, &g2));
    CHECK(!gw::written_since(a + 0x10000, a + 0x10010, g2));
    // A unit written again and again is given up on (hot): it cannot be watched any more.
    uint64_t g3 = 0;
    bool watched = true;
    for (int i = 0; i < 16 && watched; ++i) {
        watched = gw::watch(a + 0x20000, a + 0x20010, &g3);
        bytes[0x20000] = static_cast<std::uint8_t>(i);
    }
    CHECK(!watched);
    const uint64_t refused_hot = gw::stats().refused_hot;
    CHECK(!gw::watch(a + 0x20000, a + 0x20010, &g3));
    CHECK_EQ(gw::stats().refused_hot, refused_hot + 1);  // (the reason is counted)
    // Unmapping forgets: the range counts as written.
    uint64_t g4 = 0;
    CHECK(gw::watch(a + 0x30000, a + 0x30010, &g4));
    CHECK_EQ(kernel::sceKernelMunmap(p, 0x40000), PS4_OK);
    CHECK(gw::written_since(a + 0x30000, a + 0x30010, g4));
    // Direct memory seen through two addresses cannot be watched (a write through the other one
    // would not fault); seen through one, it can.
    const auto size = static_cast<int64_t>(kernel::sceKernelGetDirectMemorySize());
    int64_t phys = -1;
    CHECK_EQ(kernel::sceKernelAllocateDirectMemory(0, size, 0x20000, 0x10000, 0, &phys), PS4_OK);
    void* v1 = nullptr;
    void* v2 = nullptr;
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&v1, 0x20000, kRW | kernel::kProtGpuRead, 0, phys, 0x10000), PS4_OK);
    const auto d1 = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(v1));
    CHECK(gw::watch(d1, d1 + 0x100, &g));
    CHECK_EQ(kernel::sceKernelMapDirectMemory(&v2, 0x20000, kRW, 0, phys, 0), PS4_OK);
    const uint64_t refused_view = gw::stats().refused_view;
    CHECK(!gw::watch(d1 + 0x10000, d1 + 0x10100, &g));
    CHECK_EQ(gw::stats().refused_view, refused_view + 1);
    CHECK(gw::stats().faults >= 3);
    CHECK(gw::stats().refused >= 2);
    CHECK_EQ(kernel::sceKernelMunmap(v1, 0x20000), PS4_OK);
    CHECK_EQ(kernel::sceKernelMunmap(v2, 0x20000), PS4_OK);
#else
    CHECK(!gw::watch(a, a + 0x100, &g));  // nothing can be watched here yet
    CHECK(gw::written_since(a, a + 0x100, g));
    CHECK_EQ(kernel::sceKernelMunmap(p, 0x40000), PS4_OK);
#endif
}

namespace {
int g_fetches = 0;
ps4::libkernel::guest_watch::Fetched fill_with_0xab(uint64_t begin, uint64_t end, void* out) {
    ++g_fetches;
    std::memset(out, 0xAB, end - begin);
    return ps4::libkernel::guest_watch::Fetched::Bytes;
}
// The owner's writes still on their way: the first fetch gives the bytes so far (0xCD) and
// keeps the unit; the next gives the final bytes (0xEF).
ps4::libkernel::guest_watch::Fetched so_far_then_final(uint64_t begin, uint64_t end, void* out) {
    ++g_fetches;
    std::memset(out, g_fetches == 1 ? 0xCD : 0xEF, end - begin);
    return g_fetches == 1 ? ps4::libkernel::guest_watch::Fetched::BytesSoFar : ps4::libkernel::guest_watch::Fetched::Bytes;
}
}  // namespace

TEST_CASE(guest_watch_gives_owned_memory_back_on_cpu_access) {
    namespace gw = ps4::libkernel::guest_watch;
    void* p = nullptr;
    CHECK_EQ(kernel::sceKernelMapNamedFlexibleMemory(&p, 0x40000, kRW, 0, "owned"), PS4_OK);
    auto* bytes = static_cast<volatile std::uint8_t*>(p);
    const auto a = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(p));
    uint64_t g = 0;
#if defined(_WIN32)
    gw::set_owner(&fill_with_0xab);  // set_owner
    bytes[0x10] = 1;
    CHECK(gw::own(a, a + 0x100, &g));  // own
    CHECK(gw::owned_since(a, a + 0x100, g));  // owned_since
    // A read fetches the owner's bytes (the whole unit), then reads them.
    CHECK_EQ(bytes[0x10], std::uint8_t{0xAB});
    CHECK_EQ(bytes[0xFFFF], std::uint8_t{0xAB});
    CHECK_EQ(g_fetches, 1);
    CHECK(!gw::owned_since(a, a + 0x100, g));
    // A write to an owned unit fetches first, then writes.
    CHECK(gw::own(a + 0x10000, a + 0x10100, &g));
    bytes[0x10001] = 5;
    CHECK_EQ(bytes[0x10000], std::uint8_t{0xAB});
    CHECK_EQ(bytes[0x10001], std::uint8_t{5});
    CHECK_EQ(g_fetches, 2);
    // A file read into an owned unit fetches it before the OS writes part of it.
    {
        TempTree tree;
        CHECK(gw::own(a + 0x20000, a + 0x20100, &g));
        const int32_t fd = kernel::sceKernelOpen("/app0/a.txt", kernel::kOpenReadOnly, 0);
        CHECK_EQ(kernel::sceKernelRead(fd, reinterpret_cast<void*>(a + 0x20000), 5), int64_t{5});
        CHECK_EQ(bytes[0x20000], std::uint8_t{'h'});
        CHECK_EQ(bytes[0x20005], std::uint8_t{0xAB});
        CHECK_EQ(g_fetches, 3);
        kernel::sceKernelClose(fd);
    }
    // Unmapping forgets owned units without fetching them.
    CHECK(gw::own(a + 0x30000, a + 0x30100, &g));
    CHECK_EQ(kernel::sceKernelMunmap(p, 0x40000), PS4_OK);
    CHECK(!gw::owned_since(a + 0x30000, a + 0x30100, g));
    CHECK_EQ(g_fetches, 3);
    CHECK(gw::stats().fetched >= 3);
    gw::set_owner(nullptr);
#else
    CHECK(!gw::own(a, a + 0x100, &g));
    CHECK_EQ(kernel::sceKernelMunmap(p, 0x40000), PS4_OK);
#endif
}

TEST_CASE(guest_watch_keeps_a_unit_fetched_so_far_until_a_write) {
    namespace gw = ps4::libkernel::guest_watch;
    void* p = nullptr;
    CHECK_EQ(kernel::sceKernelMapNamedFlexibleMemory(&p, 0x20000, kRW, 0, "so far"), PS4_OK);
    auto* bytes = static_cast<volatile std::uint8_t*>(p);
    const auto a = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(p));
    uint64_t g = 0;
#if defined(_WIN32)
    g_fetches = 0;
    gw::set_owner(&so_far_then_final);
    CHECK(gw::own(a, a + 0x100, &g));
    const auto before = gw::stats();
    // A read gets the bytes so far; reads after it do not fault, and the unit stays owned.
    CHECK_EQ(bytes[0x20], std::uint8_t{0xCD});
    CHECK_EQ(bytes[0x8000], std::uint8_t{0xCD});
    CHECK_EQ(g_fetches, 1);
    CHECK_EQ(gw::stats().read_only, before.read_only + 1);
    // A write fetches again (the final bytes), then goes through.
    bytes[0x21] = 7;
    CHECK_EQ(g_fetches, 2);
    CHECK_EQ(bytes[0x20], std::uint8_t{0xEF});
    CHECK_EQ(bytes[0x21], std::uint8_t{7});
    CHECK_EQ(gw::stats().fetched, before.fetched + 1);
    // Owning a readable unit again makes reads fault again.
    g_fetches = 0;
    CHECK(gw::own(a, a + 0x100, &g));
    CHECK_EQ(bytes[0x22], std::uint8_t{0xCD});
    CHECK_EQ(g_fetches, 1);
    CHECK(gw::own(a, a + 0x100, &g));
    CHECK_EQ(bytes[0x22], std::uint8_t{0xEF});
    CHECK_EQ(g_fetches, 2);
    gw::set_owner(nullptr);
    CHECK_EQ(kernel::sceKernelMunmap(p, 0x20000), PS4_OK);
#else
    CHECK(!gw::own(a, a + 0x100, &g));
    CHECK_EQ(kernel::sceKernelMunmap(p, 0x20000), PS4_OK);
#endif
}

// ---- The process (src/process.cpp) and signal() ----------------------------------------------
TEST_CASE(__progname_is_the_program_name_data_export) {
    const ps4::NidEntry* e = find_entry("__progname");
    CHECK(e != nullptr);
    if (e == nullptr) return;
    CHECK(e->implemented);
    CHECK_EQ(std::string(e->nid), std::string("djxxOmW6-aw"));
    CHECK(e->address == static_cast<void*>(&ps4___progname));
    CHECK_EQ(std::string(ps4___progname), std::string("eboot.bin"));
}

TEST_CASE(stack_chk_fail_and_debug_exceptions_stop_the_title_loudly) {
    CHECK_THROWS_WITH(kernel::stack_chk_fail(), "smashed stack frame");
    CHECK_THROWS_WITH(kernel::sceKernelDebugRaiseException(0x80020016u, 7), "sceKernelDebugRaiseException(0x80020016, 0x00000007)");
    CHECK_THROWS_WITH(kernel::sceKernelDebugRaiseExceptionOnReleaseMode(1, 2),
                      "sceKernelDebugRaiseExceptionOnReleaseMode(0x00000001, 0x00000002)");
    for (const char* name : {"_exit", "__stack_chk_fail", "sceKernelDebugRaiseException",
                             "sceKernelDebugRaiseExceptionOnReleaseMode", "getrusage", "signal", "sceKernelMlock",
                             "sceKernelPrintBacktraceWithModuleInfo"}) {
        const ps4::NidEntry* e = find_entry(name);
        CHECK(e != nullptr && e->implemented);
    }
}

TEST_CASE(getrusage_reports_cpu_time_and_peak_size) {
    // Burn a little CPU so user time is not zero.
    volatile uint64_t x = 0;
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(60);
    while (std::chrono::steady_clock::now() < until) x = x + 1;

    kernel::KernelRusage self{};
    CHECK_EQ(kernel::getrusage(kernel::kRusageSelf, &self), 0);
    CHECK(self.ru_utime.tv_sec > 0 || self.ru_utime.tv_usec > 0);
    CHECK(self.ru_utime.tv_usec >= 0 && self.ru_utime.tv_usec < 1000000);
    CHECK(self.ru_maxrss > 0);  // KiB
    kernel::KernelRusage thread{};
    CHECK_EQ(kernel::getrusage(kernel::kRusageThread, &thread), 0);
    CHECK(thread.ru_utime.tv_sec > 0 || thread.ru_utime.tv_usec > 0);
    kernel::KernelRusage children{};
    children.ru_maxrss = 99;
    CHECK_EQ(kernel::getrusage(kernel::kRusageChildren, &children), 0);
    CHECK_EQ(children.ru_maxrss, int64_t{0});
    CHECK_EQ(children.ru_utime.tv_sec, int64_t{0});

    *kernel::errno_location() = 0;
    CHECK_EQ(kernel::getrusage(5, &self), -1);
    CHECK_EQ(*kernel::errno_location(), kernel::kEINVAL);
    CHECK_EQ(kernel::getrusage(kernel::kRusageSelf, nullptr), -1);
    CHECK_EQ(*kernel::errno_location(), kernel::kEFAULT);
}

TEST_CASE(signal_records_handlers_and_returns_the_previous_one) {
    const auto h1 = reinterpret_cast<kernel::GuestSignalHandler>(std::uintptr_t{0x1000});
    const auto h2 = reinterpret_cast<kernel::GuestSignalHandler>(std::uintptr_t{0x2000});
    constexpr int32_t kSigUsr1 = 30;  // FreeBSD
    CHECK(kernel::signal(kSigUsr1, h1) == kernel::kSigDfl);
    CHECK(kernel::signal(kSigUsr1, h2) == h1);
    CHECK(kernel::signal(kSigUsr1, kernel::kSigIgn) == h2);
    CHECK(kernel::signal(kSigUsr1, kernel::kSigDfl) == kernel::kSigIgn);
    *kernel::errno_location() = 0;
    CHECK(kernel::signal(kernel::kSigKill, h1) == kernel::kSigErr);
    CHECK_EQ(*kernel::errno_location(), kernel::kEINVAL);
    CHECK(kernel::signal(kernel::kSigStop, h1) == kernel::kSigErr);
    CHECK(kernel::signal(0, h1) == kernel::kSigErr);
    CHECK(kernel::signal(kernel::kSigMax + 1, h1) == kernel::kSigErr);
    CHECK(kernel::signal(kernel::kSigMax, h1) == kernel::kSigDfl);
    CHECK(kernel::signal(kernel::kSigMax, kernel::kSigDfl) == h1);
}

TEST_CASE(sceKernelMlock_checks_the_range_only) {
    int local = 0;
    CHECK_EQ(kernel::sceKernelMlock(&local, sizeof local), PS4_OK);
    CHECK_EQ(kernel::sceKernelMlock(nullptr, 0), PS4_OK);
    CHECK_EQ(static_cast<uint32_t>(kernel::sceKernelMlock(reinterpret_cast<void*>(~std::uintptr_t{0} - 15), 64)),
             kernel::kSceKernelErrorBase | static_cast<uint32_t>(kernel::kEINVAL));
}

namespace {
__attribute__((noinline)) int backtrace_probe_function(int v) { return v * 3 + 1; }
}  // namespace

TEST_CASE(code_addresses_on_stack_finds_values_pointing_into_code) {
    // A fake stack: one address inside this executable's code, among data values.
    const auto code = reinterpret_cast<uint64_t>(reinterpret_cast<void*>(&backtrace_probe_function));
    int data = 0;
    const uint64_t stack[6] = {0, 0x1234, reinterpret_cast<uint64_t>(&data), code + 4, 42, code + 8};
    const auto found = kernel::code_addresses_on_stack(stack, sizeof stack, 16);
    CHECK_EQ(found.size(), std::size_t{2});
    if (found.size() == 2) {
        CHECK_EQ(found[0], code + 4);
        CHECK_EQ(found[1], code + 8);
    }
    CHECK_EQ(kernel::code_addresses_on_stack(stack, sizeof stack, 1).size(), std::size_t{1});
    CHECK_EQ(backtrace_probe_function(1), 4);
    kernel::sceKernelPrintBacktraceWithModuleInfo();  // prints to stderr and returns
}

TEST_CASE(elf_phdr_match_addr_finds_executable_load_segments) {
    kernel::ElfPhdr ph[3]{};
    ph[0] = {kernel::kPtLoad, 5 /* R+X */, 0, 0x0, 0, 0x1000, 0x1800, 0x4000};
    ph[1] = {kernel::kPtLoad, 6 /* R+W */, 0, 0x4000, 0, 0x100, 0x2000, 0x4000};
    ph[2] = {2 /* PT_DYNAMIC */, 5, 0, 0x8000, 0, 0x100, 0x100, 8};
    const kernel::DlPhdrInfo info{0x800000, "libc.prx", ph, 3};
    CHECK_EQ(kernel::elf_phdr_match_addr(&info, 0x800000), 1);       // __elf_phdr_match_addr
    CHECK_EQ(kernel::elf_phdr_match_addr(&info, 0x8017FF), 1);
    CHECK_EQ(kernel::elf_phdr_match_addr(&info, 0x801800), 0);       // past p_memsz
    CHECK_EQ(kernel::elf_phdr_match_addr(&info, 0x804010), 0);       // data segment: not code
    CHECK_EQ(kernel::elf_phdr_match_addr(&info, 0x808010), 0);       // not PT_LOAD
    CHECK_EQ(kernel::elf_phdr_match_addr(&info, 0x7FFFFF), 0);
    CHECK_EQ(kernel::elf_phdr_match_addr(nullptr, 0x800000), 0);
    kernel::pthread_cxa_finalize(&info);  // __pthread_cxa_finalize: no fork handlers to drop
    CHECK_EQ(kernel::is_signal_return(0x800010), 0);  // _is_signal_return
    for (const char* name : {"__elf_phdr_match_addr", "__pthread_cxa_finalize", "_is_signal_return"}) {
        const ps4::NidEntry* e = find_entry(name);
        CHECK(e != nullptr && e->implemented);
    }
}

int main() {
    // Death test (tests/CMakeLists.txt): _exit ends the process at once with its status.
    if (const char* code = std::getenv("TEST_LIBKERNEL_EXIT"); code != nullptr && *code != '\0') {
        kernel::posix__exit(std::atoi(code));
        std::printf("NOT_EXITED\n");
        return 0;
    }
    return tf::run_all();
}
