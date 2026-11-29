// Tests for libSceNpWebApi (AGENTS.md §4): native API ps4::libSceNpWebApi::* and its NID table.

#include <cstring>
#include <stdexcept>
#include <string>

#include "ps4/libSceNpWebApi.h"
#include "test_framework.hpp"

namespace webapi = ps4::libSceNpWebApi;

namespace {
bool implemented(const char* name) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpWebApi_nid_table(&count);
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].name, name) == 0) return table[i].implemented;
    }
    return false;
}
}  // namespace

// God of War's NpToolkit2 at start-up: Initialize over its HTTP context, a handle, two extended
// push-event filters, the handle deleted; later a user context per user.
TEST_CASE(webapi_local_objects_work) {
    const int32_t lib = webapi::sceNpWebApiInitialize(3, 0x100000);
    CHECK(lib > 0);
    webapi::LibContextInfo info{};
    CHECK(webapi::lib_context_info(lib, &info));
    CHECK_EQ(info.http_context_id, 3);
    CHECK_EQ(info.pool_size, uint64_t{0x100000});

    const int32_t handle = webapi::sceNpWebApiCreateHandle(lib);
    CHECK(handle > 0);
    CHECK_EQ(webapi::sceNpWebApiAbortHandle(lib, handle), PS4_OK);
    const uint8_t params[64] = {};
    const std::size_t filters_before = webapi::live_filters();
    const int32_t filter = webapi::sceNpWebApiCreateExtdPushEventFilter(lib, handle, nullptr, 0, params, 2);
    CHECK(filter > 0);
    CHECK_EQ(webapi::live_filters(), filters_before + 1);
    CHECK_EQ(webapi::sceNpWebApiCreateExtdPushEventFilter(lib, handle, nullptr, 0, nullptr, 2),
             webapi::kErrorInvalidArgument);
    CHECK_EQ(webapi::kErrorInvalidArgument, static_cast<int32_t>(0x80552902u));
    CHECK_EQ(webapi::sceNpWebApiCreateExtdPushEventFilter(lib, handle + 100, nullptr, 0, params, 2),
             webapi::kErrorHandleNotFound);
    CHECK_EQ(webapi::sceNpWebApiDeleteHandle(lib, handle), PS4_OK);
    CHECK_EQ(webapi::sceNpWebApiDeleteHandle(lib, handle), webapi::kErrorHandleNotFound);
    CHECK_EQ(webapi::sceNpWebApiAbortHandle(lib, handle), webapi::kErrorHandleNotFound);
    CHECK_EQ(webapi::kErrorHandleNotFound, static_cast<int32_t>(0x8055290Du));

    CHECK_EQ(webapi::sceNpWebApiDeleteExtdPushEventFilter(lib, filter), PS4_OK);
    CHECK_EQ(webapi::sceNpWebApiDeleteExtdPushEventFilter(lib, filter), webapi::kErrorPushEventFilterNotFound);
    CHECK_EQ(webapi::kErrorPushEventFilterNotFound, static_cast<int32_t>(0x8055290Bu));

    // Pool statistics: the layout is not documented, so a live context fails loudly.
    uint8_t stats[0x20] = {};
    bool threw = false;
    try {
        webapi::sceNpWebApiGetMemoryPoolStats(lib, stats);
    } catch (const std::runtime_error& e) {
        threw = std::string(e.what()).find("UNIMPLEMENTED") != std::string::npos;
    }
    CHECK(threw);
    CHECK_EQ(webapi::sceNpWebApiGetMemoryPoolStats(lib, nullptr), webapi::kErrorInvalidArgument);

    CHECK_EQ(webapi::sceNpWebApiTerminate(lib), PS4_OK);
    CHECK(!webapi::lib_context_info(lib, &info));
    CHECK_EQ(webapi::sceNpWebApiTerminate(lib), webapi::kErrorLibContextNotFound);
    CHECK_EQ(webapi::kErrorLibContextNotFound, static_cast<int32_t>(0x80552904u));
    CHECK_EQ(webapi::sceNpWebApiCreateHandle(lib), webapi::kErrorLibContextNotFound);
    CHECK_EQ(webapi::sceNpWebApiDeleteHandle(lib, 1), webapi::kErrorLibContextNotFound);
    CHECK_EQ(webapi::sceNpWebApiAbortHandle(lib, 1), webapi::kErrorLibContextNotFound);
    CHECK_EQ(webapi::sceNpWebApiCreateExtdPushEventFilter(lib, 1, nullptr, 0, params, 2),
             webapi::kErrorLibContextNotFound);
    CHECK_EQ(webapi::sceNpWebApiDeleteExtdPushEventFilter(lib, 1), webapi::kErrorLibContextNotFound);
    CHECK_EQ(webapi::sceNpWebApiGetMemoryPoolStats(lib, stats), webapi::kErrorLibContextNotFound);
    for (const char* n : {"sceNpWebApiInitialize", "sceNpWebApiTerminate", "sceNpWebApiGetMemoryPoolStats",
                          "sceNpWebApiCreateHandle", "sceNpWebApiDeleteHandle", "sceNpWebApiAbortHandle",
                          "sceNpWebApiCreateExtdPushEventFilter", "sceNpWebApiDeleteExtdPushEventFilter"}) {
        CHECK(implemented(n));
    }
}

TEST_CASE(webapi_user_contexts_the_user_has_no_psn_account) {
    const int32_t lib = webapi::sceNpWebApiInitialize(3, 0x100000);
    CHECK_EQ(webapi::sceNpWebApiCreateContextA(lib, 1), webapi::kErrorNotSignedIn);
    CHECK_EQ(webapi::kErrorNotSignedIn, static_cast<int32_t>(0x80552907u));
    CHECK_EQ(webapi::sceNpWebApiCreateContextA(lib, 7), webapi::kErrorUserNotFound);
    CHECK_EQ(webapi::kErrorUserNotFound, static_cast<int32_t>(0x80550007u));
    const char online_id[20] = "someone";
    CHECK_EQ(webapi::sceNpWebApiCreateContext(lib, online_id), webapi::kErrorNotSignedIn);
    CHECK_EQ(webapi::sceNpWebApiCreateContext(lib, nullptr), webapi::kErrorInvalidArgument);
    CHECK_EQ(webapi::sceNpWebApiTerminate(lib), PS4_OK);
    CHECK_EQ(webapi::sceNpWebApiCreateContextA(lib, 1), webapi::kErrorLibContextNotFound);
    CHECK_EQ(webapi::sceNpWebApiCreateContext(lib, online_id), webapi::kErrorLibContextNotFound);
    CHECK(implemented("sceNpWebApiCreateContextA"));
    CHECK(implemented("sceNpWebApiCreateContext"));

    struct UserFn {
        const char* name;
        int32_t (*fn)(int32_t);
    };
    const UserFn user_fns[] = {
        {"sceNpWebApiDeleteContext", &webapi::sceNpWebApiDeleteContext},
        {"sceNpWebApiCreateRequest", &webapi::sceNpWebApiCreateRequest},
        {"sceNpWebApiRegisterExtdPushEventCallbackA", &webapi::sceNpWebApiRegisterExtdPushEventCallbackA},
        {"sceNpWebApiUnregisterExtdPushEventCallback", &webapi::sceNpWebApiUnregisterExtdPushEventCallback},
        {"sceNpWebApiRegisterPushEventCallback", &webapi::sceNpWebApiRegisterPushEventCallback},
        {"sceNpWebApiUnregisterPushEventCallback", &webapi::sceNpWebApiUnregisterPushEventCallback},
        {"sceNpWebApiRegisterServicePushEventCallback", &webapi::sceNpWebApiRegisterServicePushEventCallback},
        {"sceNpWebApiUnregisterServicePushEventCallback", &webapi::sceNpWebApiUnregisterServicePushEventCallback},
        {"sceNpWebApiRegisterNotificationCallback", &webapi::sceNpWebApiRegisterNotificationCallback},
        {"sceNpWebApiUnregisterNotificationCallback", &webapi::sceNpWebApiUnregisterNotificationCallback},
    };
    CHECK_EQ(webapi::kErrorUserContextNotFound, static_cast<int32_t>(0x80552905u));
    for (const UserFn& f : user_fns) {
        for (int32_t id : {0, 1, 7}) CHECK_EQ(f.fn(id), webapi::kErrorUserContextNotFound);
        CHECK(implemented(f.name));
    }

    struct RequestFn {
        const char* name;
        int32_t (*fn)(int64_t);
    };
    const RequestFn request_fns[] = {
        {"sceNpWebApiSendRequest", &webapi::sceNpWebApiSendRequest},
        {"sceNpWebApiSendRequest2", &webapi::sceNpWebApiSendRequest2},
        {"sceNpWebApiReadData", &webapi::sceNpWebApiReadData},
        {"sceNpWebApiAddHttpRequestHeader", &webapi::sceNpWebApiAddHttpRequestHeader},
        {"sceNpWebApiGetHttpResponseHeaderValue", &webapi::sceNpWebApiGetHttpResponseHeaderValue},
        {"sceNpWebApiGetHttpResponseHeaderValueLength", &webapi::sceNpWebApiGetHttpResponseHeaderValueLength},
        {"sceNpWebApiGetHttpStatusCode", &webapi::sceNpWebApiGetHttpStatusCode},
        {"sceNpWebApiAbortRequest", &webapi::sceNpWebApiAbortRequest},
        {"sceNpWebApiDeleteRequest", &webapi::sceNpWebApiDeleteRequest},
    };
    CHECK_EQ(webapi::kErrorRequestNotFound, static_cast<int32_t>(0x80552906u));
    for (const RequestFn& f : request_fns) {
        for (int64_t id : {int64_t{0}, int64_t{1}, int64_t{0x100000001}}) CHECK_EQ(f.fn(id), webapi::kErrorRequestNotFound);
        CHECK(implemented(f.name));
    }
    CHECK(!implemented("sceNpWebApiUtilityParseNpId"));  // stays loud: the npId text format is not documented
}

TEST_CASE(webapi_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpWebApi_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{35});  // dynlib.xml (29) + docs/nids_extra.csv lines for libSceNpWebApi (6)
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
