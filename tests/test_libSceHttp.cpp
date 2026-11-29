// Tests for libSceHttp (AGENTS.md §4): native API ps4::libSceHttp::*.

#include <stdexcept>
#include <string>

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
    // Epoll handles (Bloodborne creates one per context and destroys it at shutdown).
    http::EpollHandle e1 = nullptr, e2 = nullptr;
    CHECK_EQ(http::sceHttpCreateEpoll(h, &e1), PS4_OK);  // sceHttpCreateEpoll
    CHECK_EQ(http::sceHttpCreateEpoll(h, &e2), PS4_OK);
    CHECK(e1 != nullptr && e2 != nullptr && e1 != e2);
    CHECK_EQ(http::epoll_handles(h), std::size_t{2});
    CHECK_EQ(http::sceHttpDestroyEpoll(h, e1), PS4_OK);  // sceHttpDestroyEpoll
    CHECK_THROWS_WITH(http::sceHttpDestroyEpoll(h, e1), "not an epoll handle");
    CHECK_THROWS_WITH(http::sceHttpDestroyEpoll(h + 99, e2), "not an epoll handle");
    CHECK_THROWS_WITH(http::sceHttpCreateEpoll(h + 99, &e1), "does not exist");
    CHECK_THROWS_WITH(http::sceHttpCreateEpoll(h, nullptr), "null handle output");
    CHECK_EQ(http::epoll_handles(h), std::size_t{1});

    CHECK_EQ(http::sceHttpTerm(h), PS4_OK);  // sceHttpTerm
    CHECK_EQ(http::epoll_handles(h), std::size_t{0});  // the context's handles went with it
    CHECK_THROWS_WITH(http::sceHttpTerm(h), "does not exist");
    CHECK_EQ(ps4::libSceSsl::sceSslTerm(ssl), PS4_OK);
    CHECK_EQ(ps4::libSceNet::sceNetPoolDestroy(pool), PS4_OK);
}

TEST_CASE(templates_timeouts_and_certificates) {
    const int32_t pool = ps4::libSceNet::sceNetPoolCreate("net", 0x4000, 0);
    const int32_t ssl = ps4::libSceSsl::sceSslInit(0x40000);
    const int32_t ctx = http::sceHttpInit(pool, ssl, 0x40000);
    // The test title's set-up: a template with its user agent, HTTP/1.1, auto proxy, 30 s timeouts.
    const int32_t t = http::sceHttpCreateTemplate(ctx, "agent/1.0", http::kVersion1_1, 1);  // sceHttpCreateTemplate
    CHECK(t > 0);
    CHECK_EQ(http::sceHttpSetConnectTimeOut(t, 30000000), PS4_OK);  // sceHttpSetConnectTimeOut
    CHECK_EQ(http::sceHttpSetRecvTimeOut(t, 30000000), PS4_OK);     // sceHttpSetRecvTimeOut
    CHECK_EQ(http::sceHttpSetSendTimeOut(t, 20000000), PS4_OK);     // sceHttpSetSendTimeOut
    CHECK_EQ(http::sceHttpSetResolveTimeOut(t, 5000000), PS4_OK);   // sceHttpSetResolveTimeOut
    CHECK_EQ(http::sceHttpSetResolveRetry(t, 2), PS4_OK);           // sceHttpSetResolveRetry
    const http::TemplateInfo info = http::template_info(t);
    CHECK_EQ(info.user_agent, std::string("agent/1.0"));
    CHECK_EQ(info.version, 2);
    CHECK(info.auto_proxy);
    CHECK_EQ(info.connect_timeout_us, 30000000u);
    CHECK_EQ(info.send_timeout_us, 20000000u);
    CHECK_EQ(info.resolve_timeout_us, 5000000u);
    CHECK_EQ(info.resolve_retry, 2);
    CHECK(!info.nonblocking);
    CHECK_EQ(http::sceHttpSetNonblock(t, 1), PS4_OK);  // sceHttpSetNonblock, as Bloodborne does
    CHECK(http::template_info(t).nonblocking);
    CHECK_EQ(http::sceHttpSetNonblock(t, 0), PS4_OK);
    CHECK(!http::template_info(t).nonblocking);
    CHECK_THROWS_WITH(http::sceHttpSetNonblock(ctx, 1), "not a template");
    // sceHttpAddRequestHeader: recorded as given (Bloodborne passes mode 0).
    CHECK_EQ(http::sceHttpAddRequestHeader(t, "Content-Type", "application/json", 0), PS4_OK);
    CHECK_EQ(http::sceHttpAddRequestHeader(t, "X-Id", "7", 1), PS4_OK);
    const auto headers = http::request_headers(t);
    CHECK_EQ(headers.size(), std::size_t{2});
    CHECK(headers[0].name == "Content-Type" && headers[0].value == "application/json" && headers[0].mode == 0);
    CHECK(headers[1].name == "X-Id" && headers[1].mode == 1u);
    CHECK_THROWS_WITH(http::sceHttpAddRequestHeader(t, nullptr, "v", 0), "null name or value");
    CHECK_THROWS_WITH(http::sceHttpAddRequestHeader(ctx, "a", "b", 0), "not a template");
    CHECK_THROWS_WITH(http::sceHttpSetResolveTimeOut(ctx, 1), "not a template");
    CHECK_THROWS_WITH(http::sceHttpSetResolveRetry(t, -1), "negative retry");
    CHECK_THROWS_WITH(http::sceHttpSetConnectTimeOut(ctx, 1), "not a template");
    CHECK_THROWS_WITH(http::sceHttpCreateTemplate(ctx, "a", 3, 0), "HTTP version 3");

    const unsigned char der[4] = {0x30, 0x82, 0x01, 0x00};
    const http::SslData a{der, sizeof der}, b{der, 2};
    const http::SslData* list[2] = {&a, &b};
    CHECK_EQ(http::sceHttpsLoadCert(ctx, 2, list, nullptr, nullptr), PS4_OK);  // sceHttpsLoadCert
    CHECK_EQ(http::ca_certificates(ctx), 2);
    CHECK_THROWS_WITH(http::sceHttpsLoadCert(ctx, 1, list, &a, nullptr), "client certificates");
    const http::SslData empty{nullptr, 0};
    const http::SslData* bad[1] = {&empty};
    CHECK_THROWS_WITH(http::sceHttpsLoadCert(ctx, 1, bad, nullptr, nullptr), "is empty");

    CHECK_EQ(http::sceHttpDeleteTemplate(t), PS4_OK);  // sceHttpDeleteTemplate
    CHECK_THROWS_WITH(http::sceHttpDeleteTemplate(t), "not a template");
    CHECK_EQ(http::sceHttpTerm(ctx), PS4_OK);
    CHECK_EQ(ps4::libSceSsl::sceSslTerm(ssl), PS4_OK);
    CHECK_EQ(ps4::libSceNet::sceNetPoolDestroy(pool), PS4_OK);
}

int main() { return tf::run_all(); }
