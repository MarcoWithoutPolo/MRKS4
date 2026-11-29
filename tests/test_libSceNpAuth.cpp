// Tests for libSceNpAuth (AGENTS.md §4): native API ps4::libSceNpAuth::* and its NID table.

#include <cstring>

#include "ps4/libSceNpAuth.h"
#include "test_framework.hpp"

namespace auth = ps4::libSceNpAuth;

namespace {
bool implemented(const char* name) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpAuth_nid_table(&count);
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].name, name) == 0) return table[i].implemented;
    }
    return false;
}
}  // namespace

TEST_CASE(auth_requests_are_local) {
    const std::size_t before = auth::live_requests();
    const int32_t a = auth::sceNpAuthCreateRequest();
    const int32_t b = auth::sceNpAuthCreateRequest();
    CHECK(a > 0);
    CHECK(b > 0 && b != a);
    CHECK_EQ(auth::live_requests(), before + 2);

    CHECK_EQ(auth::sceNpAuthSetTimeout(a, 1, 2, 3, 4, 5), PS4_OK);
    auth::Timeouts t{};
    CHECK(auth::request_timeouts(a, &t));
    CHECK_EQ(t.resolve, 1);
    CHECK_EQ(t.resolve_retry, 2);
    CHECK_EQ(t.connect, 3);
    CHECK_EQ(t.send, 4);
    CHECK_EQ(t.receive, 5);

    CHECK_EQ(auth::sceNpAuthAbortRequest(b), PS4_OK);
    CHECK_EQ(auth::sceNpAuthDeleteRequest(a), PS4_OK);
    CHECK_EQ(auth::sceNpAuthDeleteRequest(b), PS4_OK);
    CHECK_EQ(auth::live_requests(), before);
    CHECK(!auth::request_timeouts(a, &t));
    CHECK_EQ(auth::sceNpAuthDeleteRequest(a), auth::kErrorRequestNotFound);
    CHECK_EQ(auth::sceNpAuthAbortRequest(a), auth::kErrorRequestNotFound);
    CHECK_EQ(auth::sceNpAuthSetTimeout(a, 0, 0, 0, 0, 0), auth::kErrorRequestNotFound);
    CHECK_EQ(auth::kErrorRequestNotFound, static_cast<int32_t>(0x80550306u));
    for (const char* n : {"sceNpAuthCreateRequest", "sceNpAuthDeleteRequest", "sceNpAuthAbortRequest",
                          "sceNpAuthSetTimeout"}) {
        CHECK(implemented(n));
    }
}

TEST_CASE(auth_codes_and_tokens_the_user_has_no_psn_account) {
    const int32_t req = auth::sceNpAuthCreateRequest();
    uint8_t out[0x200] = {};
    int32_t issuer = 0;

    // As God of War's NpToolkit2: size 0x20, the logged-in user.
    auth::GetAuthorizationCodeParameterA code{};
    code.size = sizeof code;
    code.user_id = 1;
    CHECK_EQ(auth::sceNpAuthGetAuthorizationCodeA(req, &code, out, &issuer), auth::kErrorNotSignedUp);
    CHECK_EQ(auth::kErrorNotSignedUp, static_cast<int32_t>(0x8055000Au));
    code.user_id = 7;
    CHECK_EQ(auth::sceNpAuthGetAuthorizationCodeA(req, &code, out, &issuer), auth::kErrorUserNotFound);
    code.size = 0x18;
    CHECK_EQ(auth::sceNpAuthGetAuthorizationCodeA(req, &code, out, &issuer), auth::kErrorInvalidSize);
    CHECK_EQ(auth::sceNpAuthGetAuthorizationCodeA(req, nullptr, out, &issuer), auth::kErrorInvalidArgument);
    CHECK_EQ(auth::kErrorInvalidArgument, static_cast<int32_t>(0x80550301u));
    CHECK_EQ(auth::kErrorInvalidSize, static_cast<int32_t>(0x80550302u));

    auth::GetIdTokenParameterA token{};
    token.size = sizeof token;
    token.user_id = 1;
    CHECK_EQ(auth::sceNpAuthGetIdTokenA(req, &token, out), auth::kErrorNotSignedUp);
    token.user_id = 7;
    CHECK_EQ(auth::sceNpAuthGetIdTokenA(req, &token, out), auth::kErrorUserNotFound);
    CHECK_EQ(auth::sceNpAuthGetIdTokenA(req, &token, nullptr), auth::kErrorInvalidArgument);

    const uint8_t np_id[36] = {};
    CHECK_EQ(auth::sceNpAuthGetAuthorizationCode(req, np_id), auth::kErrorNotSignedUp);
    CHECK_EQ(auth::sceNpAuthGetAuthorizationCode(req, nullptr), auth::kErrorInvalidArgument);
    for (uint8_t byte : out) CHECK_EQ(byte, uint8_t{0});  // nothing written
    CHECK_EQ(issuer, 0);

    CHECK_EQ(auth::sceNpAuthAbortRequest(req), PS4_OK);
    code.size = sizeof code;
    code.user_id = 1;
    CHECK_EQ(auth::sceNpAuthGetAuthorizationCodeA(req, &code, out, &issuer), auth::kErrorAborted);
    CHECK_EQ(auth::kErrorAborted, static_cast<int32_t>(0x80550304u));
    CHECK_EQ(auth::sceNpAuthDeleteRequest(req), PS4_OK);
    CHECK_EQ(auth::sceNpAuthGetIdTokenA(req, &token, out), auth::kErrorRequestNotFound);
    for (const char* n : {"sceNpAuthGetAuthorizationCodeA", "sceNpAuthGetIdTokenA", "sceNpAuthGetAuthorizationCode"}) {
        CHECK(implemented(n));
    }
}

TEST_CASE(auth_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpAuth_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{10});  // dynlib.xml (8) + docs/nids_extra.csv lines for libSceNpAuth (2)
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
