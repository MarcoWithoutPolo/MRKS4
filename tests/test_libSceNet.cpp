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

TEST_CASE(sceNetPoolCreate_and_sceNetPoolDestroy) {
    const int32_t a = net::sceNetPoolCreate("pool", 0x4000, 0);  // sceNetPoolCreate
    const int32_t b = net::sceNetPoolCreate("other", 0x4000, 0);
    CHECK(a > 0);
    CHECK(b != a);
    CHECK_EQ(net::sceNetPoolDestroy(a), PS4_OK);  // sceNetPoolDestroy
    CHECK_THROWS_WITH(net::sceNetPoolDestroy(a), "does not exist");
    CHECK_EQ(net::sceNetPoolDestroy(b), PS4_OK);
    CHECK_THROWS_WITH(net::sceNetPoolCreate(nullptr, 16, 0), "null name");
    CHECK_THROWS_WITH(net::sceNetPoolCreate("p", 16, 1), "not modelled");
}

int main() { return tf::run_all(); }
