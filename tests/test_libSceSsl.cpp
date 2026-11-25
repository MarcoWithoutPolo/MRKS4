// Tests for libSceSsl (AGENTS.md §4): native API ps4::libSceSsl::*.

#include <stdexcept>

#include "ps4/libSceSsl.h"
#include "test_framework.hpp"

namespace ssl = ps4::libSceSsl;

TEST_CASE(sceSslInit_and_sceSslTerm) {
    const int32_t a = ssl::sceSslInit(0x40000);  // sceSslInit
    CHECK(a > 0);
    CHECK(ssl::is_context(a));
    CHECK_EQ(ssl::sceSslTerm(a), PS4_OK);  // sceSslTerm
    CHECK(!ssl::is_context(a));
    CHECK_THROWS_WITH(ssl::sceSslTerm(a), "does not exist");
    CHECK_THROWS_WITH(ssl::sceSslInit(0), "pool size 0");
}

int main() { return tf::run_all(); }
