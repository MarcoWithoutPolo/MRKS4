// Every starter library must load, expose its NID table, and fail loudly on stubs.

#include <cstring>
#include <string>

#include "ps4/libSceAudioOut.h"
#include "ps4/libSceGnmDriver.h"
#include "ps4/libScePad.h"
#include "ps4/libSceVideoOut.h"
#include "test_framework.hpp"

namespace {

void check_all_stubs(const ps4::NidEntry* table, std::size_t count, std::size_t expected) {
    CHECK(table != nullptr);
    CHECK_EQ(count, expected);
    for (std::size_t i = 0; i < count; ++i) {
        CHECK(!table[i].implemented);
        CHECK(table[i].address != nullptr);
        CHECK(std::strlen(table[i].nid) > 0);
    }
}

}  // namespace

TEST_CASE(video_out_stubs_fail_loudly) {
    CHECK_THROWS_WITH(ps4::libSceVideoOut::sceVideoOutOpen(0, 0, 0, nullptr),
                      "UNIMPLEMENTED: libSceVideoOut::sceVideoOutOpen (nid-pending)");
    CHECK_THROWS_WITH(ps4::libSceVideoOut::sceVideoOutSubmitFlip(1, 0, 1, 0),
                      "libSceVideoOut::sceVideoOutSubmitFlip");
    std::size_t n = 0;
    const auto* t = ps4_libSceVideoOut_nid_table(&n);
    check_all_stubs(t, n, 4);
}

TEST_CASE(gnm_driver_stubs_fail_loudly) {
    CHECK_THROWS_WITH(ps4::libSceGnmDriver::sceGnmSubmitDone(),
                      "UNIMPLEMENTED: libSceGnmDriver::sceGnmSubmitDone");
    std::size_t n = 0;
    const auto* t = ps4_libSceGnmDriver_nid_table(&n);
    check_all_stubs(t, n, 3);
}

TEST_CASE(audio_out_stubs_fail_loudly) {
    CHECK_THROWS_WITH(ps4::libSceAudioOut::sceAudioOutInit(),
                      "UNIMPLEMENTED: libSceAudioOut::sceAudioOutInit");
    std::size_t n = 0;
    const auto* t = ps4_libSceAudioOut_nid_table(&n);
    check_all_stubs(t, n, 3);
}

TEST_CASE(pad_stubs_fail_loudly) {
    CHECK_THROWS_WITH(ps4::libScePad::scePadInit(), "UNIMPLEMENTED: libScePad::scePadInit");
    CHECK_THROWS_WITH(ps4::libScePad::scePadReadState(0, nullptr),
                      "UNIMPLEMENTED: libScePad::scePadReadState");
    std::size_t n = 0;
    const auto* t = ps4_libScePad_nid_table(&n);
    check_all_stubs(t, n, 3);
}

int main() { return tf::run_all(); }
