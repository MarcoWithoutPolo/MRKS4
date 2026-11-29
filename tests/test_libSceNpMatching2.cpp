// Tests for libSceNpMatching2 (AGENTS.md §4): native API ps4::libSceNpMatching2::* and its NID table.

#include <cstring>
#include <stdexcept>
#include <string>

#include "ps4/libSceNpMatching2.h"
#include "test_framework.hpp"

namespace m2 = ps4::libSceNpMatching2;

namespace {
bool implemented(const char* name) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpMatching2_nid_table(&count);
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].name, name) == 0) return table[i].implemented;
    }
    return false;
}

struct Fn {
    const char* name;
    int32_t (*fn)(uint16_t);
};
const Fn kContextFns[] = {
    {"sceNpMatching2AbortContextStart", &m2::sceNpMatching2AbortContextStart},
    {"sceNpMatching2ContextStart", &m2::sceNpMatching2ContextStart},
    {"sceNpMatching2ContextStop", &m2::sceNpMatching2ContextStop},
    {"sceNpMatching2CreateJoinRoom", &m2::sceNpMatching2CreateJoinRoom},
    {"sceNpMatching2CreateJoinRoomA", &m2::sceNpMatching2CreateJoinRoomA},
    {"sceNpMatching2DestroyContext", &m2::sceNpMatching2DestroyContext},
    {"sceNpMatching2GetLobbyInfoList", &m2::sceNpMatching2GetLobbyInfoList},
    {"sceNpMatching2GetRoomDataExternalList", &m2::sceNpMatching2GetRoomDataExternalList},
    {"sceNpMatching2GetRoomDataInternal", &m2::sceNpMatching2GetRoomDataInternal},
    {"sceNpMatching2GetRoomMemberDataExternalList", &m2::sceNpMatching2GetRoomMemberDataExternalList},
    {"sceNpMatching2GetRoomMemberDataInternal", &m2::sceNpMatching2GetRoomMemberDataInternal},
    {"sceNpMatching2GetRoomMemberIdListLocal", &m2::sceNpMatching2GetRoomMemberIdListLocal},
    {"sceNpMatching2GetRoomPasswordLocal", &m2::sceNpMatching2GetRoomPasswordLocal},
    {"sceNpMatching2GetServerId", &m2::sceNpMatching2GetServerId},
    {"sceNpMatching2GetSignalingOptParamLocal", &m2::sceNpMatching2GetSignalingOptParamLocal},
    {"sceNpMatching2GetUserInfoList", &m2::sceNpMatching2GetUserInfoList},
    {"sceNpMatching2GetUserInfoListA", &m2::sceNpMatching2GetUserInfoListA},
    {"sceNpMatching2GetWorldInfoList", &m2::sceNpMatching2GetWorldInfoList},
    {"sceNpMatching2GrantRoomOwner", &m2::sceNpMatching2GrantRoomOwner},
    {"sceNpMatching2JoinLobby", &m2::sceNpMatching2JoinLobby},
    {"sceNpMatching2JoinRoom", &m2::sceNpMatching2JoinRoom},
    {"sceNpMatching2JoinRoomA", &m2::sceNpMatching2JoinRoomA},
    {"sceNpMatching2KickoutRoomMember", &m2::sceNpMatching2KickoutRoomMember},
    {"sceNpMatching2LeaveLobby", &m2::sceNpMatching2LeaveLobby},
    {"sceNpMatching2LeaveRoom", &m2::sceNpMatching2LeaveRoom},
    {"sceNpMatching2RegisterContextCallback", &m2::sceNpMatching2RegisterContextCallback},
    {"sceNpMatching2RegisterLobbyEventCallback", &m2::sceNpMatching2RegisterLobbyEventCallback},
    {"sceNpMatching2RegisterLobbyMessageCallback", &m2::sceNpMatching2RegisterLobbyMessageCallback},
    {"sceNpMatching2RegisterRoomEventCallback", &m2::sceNpMatching2RegisterRoomEventCallback},
    {"sceNpMatching2RegisterRoomMessageCallback", &m2::sceNpMatching2RegisterRoomMessageCallback},
    {"sceNpMatching2RegisterSignalingCallback", &m2::sceNpMatching2RegisterSignalingCallback},
    {"sceNpMatching2SearchRoom", &m2::sceNpMatching2SearchRoom},
    {"sceNpMatching2SendLobbyChatMessage", &m2::sceNpMatching2SendLobbyChatMessage},
    {"sceNpMatching2SendRoomChatMessage", &m2::sceNpMatching2SendRoomChatMessage},
    {"sceNpMatching2SendRoomMessage", &m2::sceNpMatching2SendRoomMessage},
    {"sceNpMatching2SetDefaultRequestOptParam", &m2::sceNpMatching2SetDefaultRequestOptParam},
    {"sceNpMatching2SetRoomDataExternal", &m2::sceNpMatching2SetRoomDataExternal},
    {"sceNpMatching2SetRoomDataInternal", &m2::sceNpMatching2SetRoomDataInternal},
    {"sceNpMatching2SetRoomMemberDataInternal", &m2::sceNpMatching2SetRoomMemberDataInternal},
    {"sceNpMatching2SetSignalingOptParam", &m2::sceNpMatching2SetSignalingOptParam},
    {"sceNpMatching2SetUserInfo", &m2::sceNpMatching2SetUserInfo},
    {"sceNpMatching2SignalingCancelPeerNetInfo", &m2::sceNpMatching2SignalingCancelPeerNetInfo},
    {"sceNpMatching2SignalingGetConnectionInfo", &m2::sceNpMatching2SignalingGetConnectionInfo},
    {"sceNpMatching2SignalingGetConnectionInfoA", &m2::sceNpMatching2SignalingGetConnectionInfoA},
    {"sceNpMatching2SignalingGetConnectionStatus", &m2::sceNpMatching2SignalingGetConnectionStatus},
    {"sceNpMatching2SignalingGetPeerNetInfo", &m2::sceNpMatching2SignalingGetPeerNetInfo},
    {"sceNpMatching2SignalingGetPeerNetInfoResult", &m2::sceNpMatching2SignalingGetPeerNetInfoResult},
    {"sceNpMatching2SignalingGetPingInfo", &m2::sceNpMatching2SignalingGetPingInfo},
};

m2::InitializeParameter gow_parameter() {  // as God of War's NpToolkit2
    m2::InitializeParameter p{};
    p.pool_size = 0x20000;
    p.size = sizeof p;
    p.ssl_pool_size = 0x40000;
    return p;
}
}  // namespace

// One test case, in order: the library state is process-wide.
TEST_CASE(matching2_starts_but_no_context_without_psn) {
    // Not started: everything answers NOT_INITIALIZED (the memory queries too, as God of War expects).
    CHECK(!m2::initialized());
    CHECK_EQ(m2::sceNpMatching2Terminate(), m2::kErrorNotInitialized);
    CHECK_EQ(m2::kErrorNotInitialized, static_cast<int32_t>(0x80550C03u));
    uint8_t info[0x20] = {};
    CHECK_EQ(m2::sceNpMatching2GetMemoryInfo(info), m2::kErrorNotInitialized);
    CHECK_EQ(m2::sceNpMatching2GetSslMemoryInfo(info), m2::kErrorNotInitialized);
    m2::CreateContextParamA cp{1, 0, sizeof(m2::CreateContextParamA)};
    uint16_t ctx = 0xBEEF;
    CHECK_EQ(m2::sceNpMatching2CreateContextA(&cp, &ctx), m2::kErrorNotInitialized);
    CHECK_EQ(m2::sceNpMatching2CreateContext(), m2::kErrorNotInitialized);
    for (const Fn& f : kContextFns) CHECK_EQ(f.fn(1), m2::kErrorNotInitialized);

    // Start.
    CHECK_EQ(m2::sceNpMatching2Initialize(nullptr), m2::kErrorInvalidArgument);
    CHECK_EQ(m2::kErrorInvalidArgument, static_cast<int32_t>(0x80550C0Au));
    const m2::InitializeParameter p = gow_parameter();
    CHECK_EQ(m2::sceNpMatching2Initialize(&p), PS4_OK);
    CHECK(m2::initialized());
    CHECK_EQ(m2::initialize_parameter().pool_size, uint64_t{0x20000});
    CHECK_EQ(m2::initialize_parameter().ssl_pool_size, uint64_t{0x40000});
    CHECK_EQ(m2::sceNpMatching2Initialize(&p), m2::kErrorAlreadyInitialized);
    CHECK_EQ(m2::kErrorAlreadyInitialized, static_cast<int32_t>(0x80550C02u));

    // Started, but the memory statistics layout is not documented: loud.
    for (auto* fn : {&m2::sceNpMatching2GetMemoryInfo, &m2::sceNpMatching2GetSslMemoryInfo}) {
        bool threw = false;
        try {
            fn(info);
        } catch (const std::runtime_error& e) {
            threw = std::string(e.what()).find("UNIMPLEMENTED") != std::string::npos;
        }
        CHECK(threw);
    }

    // No context for a user without a PSN account.
    CHECK_EQ(m2::sceNpMatching2CreateContextA(&cp, &ctx), m2::kErrorNotNpSignIn);
    CHECK_EQ(m2::kErrorNotNpSignIn, static_cast<int32_t>(0x80550C2Fu));
    CHECK_EQ(ctx, uint16_t{0xBEEF});  // never written
    cp.user_id = 7;
    CHECK_EQ(m2::sceNpMatching2CreateContextA(&cp, &ctx), m2::kErrorUserNotFound);
    cp.size = 8;
    CHECK_EQ(m2::sceNpMatching2CreateContextA(&cp, &ctx), m2::kErrorInvalidArgument);
    CHECK_EQ(m2::sceNpMatching2CreateContextA(nullptr, &ctx), m2::kErrorInvalidArgument);
    CHECK_EQ(m2::sceNpMatching2CreateContext(), m2::kErrorNotNpSignIn);
    CHECK_EQ(m2::kErrorContextNotFound, static_cast<int32_t>(0x80550C06u));
    for (const Fn& f : kContextFns) {
        for (uint16_t id : {uint16_t{0}, uint16_t{1}, uint16_t{0xFFFF}}) CHECK_EQ(f.fn(id), m2::kErrorContextNotFound);
        CHECK(implemented(f.name));
    }

    // Stop.
    CHECK_EQ(m2::sceNpMatching2Terminate(), PS4_OK);
    CHECK(!m2::initialized());
    CHECK_EQ(m2::sceNpMatching2Terminate(), m2::kErrorNotInitialized);
    for (const char* n : {"sceNpMatching2Initialize", "sceNpMatching2Terminate", "sceNpMatching2GetMemoryInfo",
                          "sceNpMatching2GetSslMemoryInfo", "sceNpMatching2CreateContextA",
                          "sceNpMatching2CreateContext"}) {
        CHECK(implemented(n));
    }
    CHECK(!implemented("sceNpMatching2SignalingGetLocalNetInfo"));
}

TEST_CASE(matching2_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpMatching2_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{55});  // dynlib.xml (49) + docs/nids_extra.csv lines for libSceNpMatching2 (6)
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
