// Tests for libSceVideoOut (AGENTS.md §4): native API ps4::libSceVideoOut::*.
//
// The API logic runs headless (PS4RL_HEADLESS=1, no window). One test then brings up the real
// presenter: a Win32 window drawn with Vulkan. It needs a Vulkan driver; on a machine without
// one it fails with the presenter's message rather than being skipped - except where the
// machine says it has no GPU (PS4RL_CI_NO_GPU=1: hosted CI runners), where it says it skipped.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

#include "ps4/libSceVideoOut.h"
#include "ps4/libkernel.h"
#include "test_framework.hpp"

namespace vo = ps4::libSceVideoOut;

namespace {
void set_headless(bool on) {
#if defined(_WIN32)
    _putenv_s("PS4RL_HEADLESS", on ? "1" : "0");
#else
    setenv("PS4RL_HEADLESS", on ? "1" : "0", 1);
#endif
}
}  // namespace

TEST_CASE(sceVideoOutOpen_and_sceVideoOutClose_headless) {
    set_headless(true);
    CHECK_EQ(vo::sceVideoOutOpen(1, vo::kBusMain, 0, nullptr), vo::kErrorInvalidValue);  // not the system user
    CHECK_EQ(vo::sceVideoOutOpen(vo::kUserMain, vo::kBusMain, 1, nullptr), vo::kErrorInvalidValue);
    CHECK_THROWS_WITH(vo::sceVideoOutOpen(vo::kUserMain, 5, 0, nullptr), "not modelled");  // social screen
    const int32_t h = vo::sceVideoOutOpen(vo::kUserMain, vo::kBusMain, 0, nullptr);  // sceVideoOutOpen
    CHECK_EQ(h, vo::kMainHandle);
    CHECK_EQ(vo::sceVideoOutOpen(vo::kUserMain, vo::kBusMain, 0, nullptr), vo::kErrorResourceBusy);
    CHECK_EQ(vo::frames_presented(h), uint64_t{0});  // headless: no window
    unsigned char caps[8];
    std::memset(caps, 0xFF, sizeof caps);
    CHECK_EQ(vo::sceVideoOutGetDeviceCapabilityInfo_(h, caps, sizeof caps), PS4_OK);  // sceVideoOutGetDeviceCapabilityInfo_
    for (unsigned char c : caps) CHECK_EQ(int{c}, 0);  // SDR window: no capability bits
    CHECK_EQ(vo::sceVideoOutGetDeviceCapabilityInfo_(h, caps, 4), vo::kErrorInvalidValue);
    CHECK_EQ(vo::sceVideoOutGetDeviceCapabilityInfo_(h, nullptr, 8), vo::kErrorInvalidAddress);
    CHECK_EQ(vo::sceVideoOutGetDeviceCapabilityInfo_(h + 1, caps, 8), vo::kErrorInvalidHandle);
    CHECK_EQ(vo::sceVideoOutClose(h + 1), vo::kErrorInvalidHandle);
    CHECK_EQ(vo::sceVideoOutClose(h), PS4_OK);  // sceVideoOutClose
    // Bloodborne opens the main output as user 0.
    const int32_t h0 = vo::sceVideoOutOpen(vo::kUserMainAlternate, vo::kBusMain, 0, nullptr);
    CHECK_EQ(h0, vo::kMainHandle);
    CHECK_EQ(vo::sceVideoOutClose(h0), PS4_OK);
    CHECK_EQ(vo::sceVideoOutClose(h), vo::kErrorInvalidHandle);

    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceVideoOut_nid_table(&count);
    int implemented = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (table[i].implemented && (std::strcmp(table[i].name, "sceVideoOutOpen") == 0 ||
                                     std::strcmp(table[i].name, "sceVideoOutClose") == 0)) {
            ++implemented;
        }
    }
    CHECK_EQ(implemented, 2);
    CHECK(vo::sceVideoOutGetDeviceCapabilityInfo_(h, caps, 8) == vo::kErrorInvalidHandle);  // closed
}

TEST_CASE(sceVideoOutAddFlipEvent_posts_a_display_event_per_flip) {
    namespace lk = ps4::libkernel;
    set_headless(true);
    const int32_t h = vo::sceVideoOutOpen(vo::kUserMain, vo::kBusMain, 0, nullptr);
    CHECK_EQ(h, vo::kMainHandle);
    KernelEqueue* eq = nullptr;
    CHECK_EQ(lk::sceKernelCreateEqueue(&eq, "flip"), PS4_OK);
    int tag = 0;
    CHECK_EQ(vo::sceVideoOutAddFlipEvent(eq, h, &tag), PS4_OK);  // sceVideoOutAddFlipEvent
    CHECK_EQ(vo::sceVideoOutAddFlipEvent(eq, h, &tag), PS4_OK);  // again: still one event
    CHECK_EQ(vo::sceVideoOutAddFlipEvent(eq, h + 1, &tag), vo::kErrorInvalidHandle);
    int not_a_queue = 0;
    CHECK_EQ(vo::sceVideoOutAddFlipEvent(&not_a_queue, h, &tag), vo::kErrorInvalidEventQueue);

    // No flip yet: nothing to report.
    lk::KernelEvent ev[2]{};
    int32_t n = -1;
    const uint32_t no_wait = 0;
    CHECK_EQ(lk::sceKernelWaitEqueue(eq, ev, 2, &n, &no_wait),
             static_cast<int32_t>(lk::kSceKernelErrorBase | lk::kETIMEDOUT));
    vo::FlipStatus st;
    std::memset(&st, 0xAB, sizeof st);
    CHECK_EQ(vo::sceVideoOutGetFlipStatus(h, &st), PS4_OK);  // sceVideoOutGetFlipStatus
    CHECK_EQ(st.count, uint64_t{0});
    CHECK_EQ(st.current_buffer, -1);
    CHECK_EQ(st.flip_pending, 0);
    CHECK(st.reserved[0] == 0 && st.reserved[1] == 0 && st.reserved1 == 0);
    // A flip triggers it: ident SCE_VIDEO_OUT_EVENT_FLIP (0), EVFILT_DISPLAY, the title's udata.
    vo::complete_flip(h, 0, 77);
    CHECK_EQ(vo::sceVideoOutGetFlipStatus(h, &st), PS4_OK);
    CHECK_EQ(st.count, uint64_t{1});
    CHECK_EQ(st.flip_arg, int64_t{77});  // what Bloodborne compares with the frame it waits for
    CHECK_EQ(st.current_buffer, 0);
    CHECK(st.process_time > 0 && st.tsc > 0);
    CHECK_EQ(vo::sceVideoOutGetFlipStatus(h, nullptr), vo::kErrorInvalidAddress);
    CHECK_EQ(vo::sceVideoOutGetFlipStatus(h + 1, &st), vo::kErrorInvalidHandle);
    CHECK_EQ(lk::sceKernelWaitEqueue(eq, ev, 2, &n, &no_wait), PS4_OK);  // Bloodborne waits for it
    CHECK_EQ(n, 1);
    CHECK_EQ(ev[0].ident, uint64_t{0});
    CHECK_EQ(int{ev[0].filter}, int{lk::kEvfiltDisplay});
    CHECK(ev[0].udata == &tag);
    CHECK_EQ(ev[0].data, int64_t{77});
    CHECK_EQ(lk::sceKernelWaitEqueue(eq, ev, 2, &n, &no_wait),
             static_cast<int32_t>(lk::kSceKernelErrorBase | lk::kETIMEDOUT));  // edge-triggered: reported once

    CHECK_EQ(vo::sceVideoOutDeleteFlipEvent(eq, h), PS4_OK);  // sceVideoOutDeleteFlipEvent
    CHECK_EQ(vo::sceVideoOutDeleteFlipEvent(eq, h), vo::kErrorInvalidEvent);
    vo::complete_flip(h, 1, 78);  // no event any more
    CHECK_EQ(lk::sceKernelWaitEqueue(eq, ev, 2, &n, &no_wait),
             static_cast<int32_t>(lk::kSceKernelErrorBase | lk::kETIMEDOUT));
    CHECK_EQ(lk::sceKernelDeleteEqueue(eq), PS4_OK);
    CHECK_EQ(vo::sceVideoOutClose(h), PS4_OK);
}

TEST_CASE(sceVideoOutSetBufferAttribute_fills_the_structure) {
    vo::BufferAttribute attr;
    std::memset(&attr, 0xAB, sizeof attr);
    vo::sceVideoOutSetBufferAttribute(&attr, vo::kPixelFormatA8R8G8B8Srgb, vo::kTilingModeTile,
                                      vo::kAspectRatio16x9, 1920, 1080, 1920);
    CHECK_EQ(attr.pixel_format, 0x80000000u);
    CHECK_EQ(attr.tiling_mode, 0u);
    CHECK_EQ(attr.aspect_ratio, 0u);
    CHECK_EQ(attr.width, 1920u);
    CHECK_EQ(attr.height, 1080u);
    CHECK_EQ(attr.pitch_in_pixels, 1920u);
    CHECK_EQ(attr.option, 0u);  // titles set the option themselves afterwards
    CHECK_EQ(attr.reserved0, 0u);
    CHECK_EQ(attr.reserved1, uint64_t{0});
    CHECK_THROWS_WITH(vo::sceVideoOutSetBufferAttribute(nullptr, 0, 0, 0, 1, 1, 1), "null attribute");
}

TEST_CASE(sceVideoOutRegisterBuffers_fills_slots_and_returns_set_indexes) {
    set_headless(true);
    alignas(64) static unsigned char frames[4][64];
    void* const pair_a[2] = {frames[0], frames[1]};
    void* const pair_b[2] = {frames[2], frames[3]};
    vo::BufferAttribute attr{};
    vo::sceVideoOutSetBufferAttribute(&attr, vo::kPixelFormatA8R8G8B8Srgb, vo::kTilingModeTile,
                                      vo::kAspectRatio16x9, 1920, 1080, 1920);
    attr.option = vo::kOptionStrictColorimetry;
    CHECK_EQ(vo::sceVideoOutRegisterBuffers(vo::kMainHandle, 0, pair_a, 2, &attr), vo::kErrorInvalidHandle);

    const int32_t h = vo::sceVideoOutOpen(vo::kUserMain, vo::kBusMain, 0, nullptr);
    CHECK_EQ(vo::sceVideoOutRegisterBuffers(h, 0, pair_a, 2, &attr), 0);  // sceVideoOutRegisterBuffers
    CHECK_EQ(vo::sceVideoOutRegisterBuffers(h, 2, pair_b, 2, &attr), 1);  // a second set, as the title does
    CHECK_EQ(vo::sceVideoOutRegisterBuffers(h, 1, pair_b, 2, &attr), vo::kErrorSlotOccupied);
    void* addr = nullptr;
    vo::BufferAttribute got{};
    CHECK(vo::registered_buffer(h, 3, &addr, &got));
    CHECK(addr == frames[3]);
    CHECK_EQ(got.width, 1920u);
    CHECK(!vo::registered_buffer(h, 4, &addr, &got));

    CHECK_EQ(vo::sceVideoOutRegisterBuffers(h, 15, pair_a, 2, &attr), vo::kErrorInvalidIndex);
    CHECK_EQ(vo::sceVideoOutRegisterBuffers(h, -1, pair_a, 1, &attr), vo::kErrorInvalidIndex);
    CHECK_EQ(vo::sceVideoOutRegisterBuffers(h, 4, nullptr, 1, &attr), vo::kErrorInvalidAddress);
    CHECK_EQ(vo::sceVideoOutRegisterBuffers(h, 4, pair_a, 1, nullptr), vo::kErrorInvalidAddress);
    vo::BufferAttribute bad = attr;
    bad.tiling_mode = 2;
    CHECK_EQ(vo::sceVideoOutRegisterBuffers(h, 4, pair_a, 1, &bad), vo::kErrorInvalidTilingMode);
    bad = attr;
    bad.aspect_ratio = 1;
    CHECK_EQ(vo::sceVideoOutRegisterBuffers(h, 4, pair_a, 1, &bad), vo::kErrorInvalidAspectRatio);
    bad = attr;
    bad.pitch_in_pixels = 1000;
    CHECK_EQ(vo::sceVideoOutRegisterBuffers(h, 4, pair_a, 1, &bad), vo::kErrorInvalidPitch);
    bad = attr;
    bad.height = 0;
    CHECK_EQ(vo::sceVideoOutRegisterBuffers(h, 4, pair_a, 1, &bad), vo::kErrorInvalidResolution);
    bad = attr;
    bad.pixel_format = 0x12345678u;
    CHECK_THROWS_WITH(vo::sceVideoOutRegisterBuffers(h, 4, pair_a, 1, &bad), "not modelled");
    bad = attr;
    bad.pixel_format = vo::kPixelFormatA2R10G10B10Bt2020Pq;  // HDR: refused loudly
    CHECK_THROWS_WITH(vo::sceVideoOutRegisterBuffers(h, 4, pair_a, 1, &bad), "SDR display");
    vo::BufferAttribute ten_bit = attr;  // God of War's SDR 10-bit buffers
    ten_bit.pixel_format = vo::kPixelFormatA2R10G10B10;
    CHECK_EQ(vo::sceVideoOutRegisterBuffers(h, 4, pair_a, 2, &ten_bit), 2);
    CHECK(vo::registered_buffer(h, 5, &addr, &got));
    CHECK_EQ(got.pixel_format, vo::kPixelFormatA2R10G10B10);
    bad = attr;
    bad.option = 1;
    CHECK_THROWS_WITH(vo::sceVideoOutRegisterBuffers(h, 4, pair_a, 1, &bad), "not modelled");

    CHECK_EQ(vo::sceVideoOutClose(h), PS4_OK);  // closing frees every slot
    const int32_t h2 = vo::sceVideoOutOpen(vo::kUserMain, vo::kBusMain, 0, nullptr);
    CHECK(!vo::registered_buffer(h2, 0, &addr, &got));
    CHECK_EQ(vo::sceVideoOutRegisterBuffers(h2, 0, pair_a, 2, &attr), 0);
    CHECK_EQ(vo::sceVideoOutClose(h2), PS4_OK);
}

TEST_CASE(sceVideoOutModeSetAny_and_sceVideoOutConfigureOutputMode_accept_any_mode) {
    set_headless(true);
    unsigned char mode[32];
    std::memset(mode, 0, sizeof mode);
    CHECK_EQ(vo::sceVideoOutModeSetAny_(mode, sizeof mode), PS4_OK);  // sceVideoOutModeSetAny_
    for (unsigned char b : mode) CHECK_EQ(int{b}, 0xFF);
    CHECK_EQ(vo::sceVideoOutModeSetAny_(nullptr, 32), vo::kErrorInvalidAddress);
    CHECK_THROWS_WITH(vo::sceVideoOutModeSetAny_(mode, 24), "not modelled");

    CHECK_EQ(vo::sceVideoOutConfigureOutputMode_(vo::kMainHandle, 0, mode, nullptr, 32, 16), vo::kErrorInvalidHandle);
    const int32_t h = vo::sceVideoOutOpen(vo::kUserMain, vo::kBusMain, 0, nullptr);
    // What the title does on an SDR display: byte 6 stays (is set to) "any".
    mode[vo::kModeDynamicRangeOffset] = 0xFF;
    CHECK_EQ(vo::sceVideoOutConfigureOutputMode_(h, 0, mode, nullptr, 32, 16), PS4_OK);  // sceVideoOutConfigureOutputMode_
    CHECK_EQ(vo::sceVideoOutConfigureOutputMode_(h, 1, mode, nullptr, 32, 16), vo::kErrorInvalidValue);
    CHECK_EQ(vo::sceVideoOutConfigureOutputMode_(h, 0, nullptr, nullptr, 32, 16), vo::kErrorInvalidAddress);
    CHECK_THROWS_WITH(vo::sceVideoOutConfigureOutputMode_(h, 0, mode, nullptr, 40, 16), "not modelled");
    CHECK_THROWS_WITH(vo::sceVideoOutConfigureOutputMode_(h, 0, mode, mode, 32, 16), "options structure");
    mode[vo::kModeDynamicRangeOffset] = 0x0C;  // the HDR request
    CHECK_THROWS_WITH(vo::sceVideoOutConfigureOutputMode_(h, 0, mode, nullptr, 32, 16), "byte 6 = 12");
    CHECK_EQ(vo::sceVideoOutClose(h), PS4_OK);
}

TEST_CASE(color_settings_gamma_is_kept_with_the_port) {
    set_headless(true);
    vo::ColorSettings cs{};
    CHECK_EQ(vo::sceVideoOutColorSettingsSetGamma_(&cs, 0.9166667f, sizeof cs), PS4_OK);  // sceVideoOutColorSettingsSetGamma_
    CHECK(cs.gamma[0] == 0.9166667f && cs.gamma[2] == 0.9166667f);
    CHECK_THROWS_WITH(vo::sceVideoOutColorSettingsSetGamma_(&cs, -1.0f, sizeof cs), "gamma");
    CHECK_THROWS_WITH(vo::sceVideoOutColorSettingsSetGamma_(&cs, 1.0f, 12), "settings size 12");
    CHECK_EQ(vo::sceVideoOutAdjustColor_(vo::kMainHandle, &cs, sizeof cs), vo::kErrorInvalidHandle);  // not open
    const int32_t h = vo::sceVideoOutOpen(vo::kUserMain, vo::kBusMain, 0, nullptr);
    CHECK(vo::port_gamma(h) == 1.0f);
    CHECK_EQ(vo::sceVideoOutAdjustColor_(h, &cs, sizeof cs), PS4_OK);  // sceVideoOutAdjustColor_
    CHECK(vo::port_gamma(h) == 0.9166667f);
    vo::ColorSettings mixed = cs;
    mixed.gamma[1] = 2.0f;
    CHECK_THROWS_WITH(vo::sceVideoOutAdjustColor_(h, &mixed, sizeof mixed), "per-channel");
    CHECK_EQ(vo::sceVideoOutClose(h), PS4_OK);
}

TEST_CASE(window_place_centres_a_window_on_a_monitor) {
    // A 1296 x 759 window on a second monitor left of the primary one (work area 1920 x 1040).
    const vo::WindowPlace a = vo::window_place(-1920, -107, 0, 933, 1296, 759);
    CHECK_EQ(a.x, -1920 + (1920 - 1296) / 2);
    CHECK_EQ(a.y, -107 + (1040 - 759) / 2);
    CHECK_EQ(a.width, 1296);
    CHECK_EQ(a.height, 759);
    // Too large for the monitor: made smaller in the same shape, and inside it.
    const vo::WindowPlace b = vo::window_place(0, 0, 1280, 1000, 2560, 1440);
    CHECK_EQ(b.width, 1280);
    CHECK_EQ(b.height, 720);
    CHECK_EQ(b.x, 0);
    CHECK_EQ(b.y, 140);
    const vo::WindowPlace c = vo::window_place(100, 50, 1100, 350, 800, 600);  // too tall
    CHECK_EQ(c.height, 300);
    CHECK_EQ(c.width, 400);
    CHECK_EQ(c.x, 400);
    CHECK_EQ(c.y, 50);
    // No room at all (a monitor reported empty): the size is kept, at the corner given.
    const vo::WindowPlace d = vo::window_place(5, 6, 5, 6, 640, 480);
    CHECK_EQ(d.x, 5);
    CHECK_EQ(d.y, 6);
    CHECK_EQ(d.width, 640);
    CHECK_EQ(d.height, 480);
}

TEST_CASE(presenter_opens_a_vulkan_window_and_shows_frames) {
    if (const char* e = std::getenv("PS4RL_CI_NO_GPU"); e != nullptr && std::string(e) == "1") {
        std::fprintf(stderr, "[videoout] PS4RL_CI_NO_GPU=1: no Vulkan driver here, the presenter test is skipped\n");
        return;
    }
    set_headless(false);
    const int32_t h = vo::sceVideoOutOpen(vo::kUserMain, vo::kBusMain, 0, nullptr);
    CHECK_EQ(h, vo::kMainHandle);
    CHECK(vo::frames_presented(h) >= 1);  // the black frame shown at open reached the screen
    CHECK_EQ(vo::sceVideoOutClose(h), PS4_OK);
    set_headless(true);
}

int main() { return tf::run_all(); }
