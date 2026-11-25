// Tests for libSceAudioOut (AGENTS.md §4): native API ps4::libSceAudioOut::*.

#include "ps4/libSceAudioOut.h"
#include "test_framework.hpp"

namespace ao = ps4::libSceAudioOut;

TEST_CASE(sceAudioOutInit_once) {
    CHECK(!ao::is_initialized());
    CHECK_EQ(ao::sceAudioOutInit(), PS4_OK);  // sceAudioOutInit
    CHECK(ao::is_initialized());
    CHECK_EQ(ao::sceAudioOutInit(), static_cast<int32_t>(0x8026000Eu));  // already initialized
}

int main() { return tf::run_all(); }
