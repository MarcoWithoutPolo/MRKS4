// Tests for libSceNet (AGENTS.md §4): native API ps4::libSceNet::*.

#include <stdexcept>

#include "ps4/libSceNet.h"
#include "test_framework.hpp"

namespace net = ps4::libSceNet;

TEST_CASE(sceNetInit_and_sceNetTerm) {
    CHECK(!net::is_initialized());
    CHECK_EQ(net::sceNetInit(), PS4_OK);  // sceNetInit
    CHECK(net::is_initialized());
    CHECK_THROWS_WITH(net::sceNetInit(), "already running");
    CHECK_EQ(net::sceNetTerm(), PS4_OK);  // sceNetTerm
    CHECK(!net::is_initialized());
    CHECK_THROWS_WITH(net::sceNetTerm(), "not running");
    CHECK_EQ(net::sceNetInit(), PS4_OK);  // can start again
    CHECK_EQ(net::sceNetTerm(), PS4_OK);
}

int main() { return tf::run_all(); }
