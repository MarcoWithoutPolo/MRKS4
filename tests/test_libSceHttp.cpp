// Tests for libSceHttp (AGENTS.md §4): native API ps4::libSceHttp::*.

#include <stdexcept>

#include "ps4/libSceHttp.h"
#include "ps4/libSceNet.h"
#include "ps4/libSceSsl.h"
#include "test_framework.hpp"

namespace http = ps4::libSceHttp;

TEST_CASE(sceHttpInit_and_sceHttpTerm) {
    // The test title's start-up: a 16 KiB net pool, a 256 KiB SSL pool, a 256 KiB HTTP pool.
    const int32_t pool = ps4::libSceNet::sceNetPoolCreate("net", 0x4000, 0);
    const int32_t ssl = ps4::libSceSsl::sceSslInit(0x40000);
    const int32_t h = http::sceHttpInit(pool, ssl, 0x40000);  // sceHttpInit
    CHECK(h > 0);
    CHECK_THROWS_WITH(http::sceHttpInit(pool + 100, ssl, 0x40000), "network pool");
    CHECK_THROWS_WITH(http::sceHttpInit(pool, ssl + 100, 0x40000), "SSL context");
    CHECK_EQ(http::sceHttpTerm(h), PS4_OK);  // sceHttpTerm
    CHECK_THROWS_WITH(http::sceHttpTerm(h), "does not exist");
    CHECK_EQ(ps4::libSceSsl::sceSslTerm(ssl), PS4_OK);
    CHECK_EQ(ps4::libSceNet::sceNetPoolDestroy(pool), PS4_OK);
}

int main() { return tf::run_all(); }
