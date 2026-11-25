// Tests for libSceVideoOut (AGENTS.md §4): native API ps4::libSceVideoOut::*.
//
// The API logic runs headless (PS4RL_HEADLESS=1, no window). One test then brings up the real
// presenter: a Win32 window drawn with Vulkan. It needs a Vulkan driver; on a machine without
// one it fails with the presenter's message rather than being skipped.

#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

#include "ps4/libSceVideoOut.h"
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

TEST_CASE(presenter_opens_a_vulkan_window_and_shows_frames) {
    set_headless(false);
    const int32_t h = vo::sceVideoOutOpen(vo::kUserMain, vo::kBusMain, 0, nullptr);
    CHECK_EQ(h, vo::kMainHandle);
    CHECK(vo::frames_presented(h) >= 1);  // the black frame shown at open reached the screen
    CHECK_EQ(vo::sceVideoOutClose(h), PS4_OK);
    set_headless(true);
}

int main() { return tf::run_all(); }
