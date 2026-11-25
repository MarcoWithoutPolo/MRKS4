// Tests for libScePad (AGENTS.md §4): native API ps4::libScePad::*.

#include <stdexcept>

#include "ps4/libScePad.h"
#include "test_framework.hpp"

namespace pad = ps4::libScePad;

TEST_CASE(scePadInit_scePadOpen_and_scePadClose) {
    CHECK_EQ(pad::scePadOpen(1, pad::kPortTypeStandard, 0, nullptr), pad::kErrorNotInitialized);
    CHECK_EQ(pad::scePadInit(), PS4_OK);  // scePadInit
    CHECK_EQ(pad::scePadInit(), PS4_OK);  // again: harmless
    const int32_t h = pad::scePadOpen(1, pad::kPortTypeStandard, 0, nullptr);  // scePadOpen
    CHECK(h > 0);
    CHECK_EQ(pad::scePadOpen(1, pad::kPortTypeStandard, 0, nullptr), pad::kErrorAlreadyOpened);
    CHECK_THROWS_WITH(pad::scePadOpen(2, pad::kPortTypeStandard, 0, nullptr), "not logged in");
    CHECK_THROWS_WITH(pad::scePadOpen(1, 2, 0, nullptr), "not modelled");
    CHECK_EQ(pad::scePadClose(h + 1), pad::kErrorInvalidHandle);
    CHECK_EQ(pad::scePadClose(h), PS4_OK);  // scePadClose
    CHECK_EQ(pad::scePadClose(h), pad::kErrorInvalidHandle);
    CHECK_EQ(pad::scePadOpen(1, pad::kPortTypeStandard, 0, nullptr), h);  // reopens
    CHECK_EQ(pad::scePadClose(h), PS4_OK);
}

int main() { return tf::run_all(); }
