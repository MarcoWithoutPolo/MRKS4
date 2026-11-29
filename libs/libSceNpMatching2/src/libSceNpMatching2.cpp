// libSceNpMatching2: hand-written functions. Generated stubs live in libSceNpMatching2_stubs.gen.cpp.

#include "ps4/libSceNpMatching2.h"

#include <mutex>

#include "ps4/libSceUserService.h"

namespace {

namespace m2 = ps4::libSceNpMatching2;

struct State {
    std::mutex lock;
    bool initialized = false;
    m2::InitializeParameter param{};
};

State& state() {
    static State s;
    return s;
}

bool is_initialized() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.initialized;
}

// No context is ever created (the user has no PSN account).
int32_t no_such_context(uint16_t /*context_id*/) {
    return is_initialized() ? m2::kErrorContextNotFound : m2::kErrorNotInitialized;
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceNpMatching2 {

int32_t sceNpMatching2Initialize(const InitializeParameter* param) {
    if (param == nullptr) return kErrorInvalidArgument;
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    if (s.initialized) return kErrorAlreadyInitialized;
    s.param = InitializeParameter{};
    s.param.pool_size = param->pool_size;
    for (int i = 0; i < 3; ++i) s.param.thread_settings[i] = param->thread_settings[i];
    s.param.size = param->size;
    if (param->size >= sizeof(InitializeParameter)) s.param.ssl_pool_size = param->ssl_pool_size;
    s.initialized = true;
    return PS4_OK;
}

int32_t sceNpMatching2Terminate() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    if (!s.initialized) return kErrorNotInitialized;
    s.initialized = false;
    return PS4_OK;
}

bool initialized() { return is_initialized(); }

InitializeParameter initialize_parameter() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.param;
}

int32_t sceNpMatching2GetMemoryInfo(void* /*info*/) {
    if (!is_initialized()) return kErrorNotInitialized;
    PS4_UNIMPLEMENTED("libSceNpMatching2", "sceNpMatching2GetMemoryInfo (started: statistics layout)", "gpSAvdheZ0Q");
}

int32_t sceNpMatching2GetSslMemoryInfo(void* /*info*/) {
    if (!is_initialized()) return kErrorNotInitialized;
    PS4_UNIMPLEMENTED("libSceNpMatching2", "sceNpMatching2GetSslMemoryInfo (started: statistics layout)", "8btynvj0KNA");
}

int32_t sceNpMatching2CreateContextA(const CreateContextParamA* param, uint16_t* context_id) {
    if (!is_initialized()) return kErrorNotInitialized;
    if (param == nullptr || context_id == nullptr || param->size != sizeof(CreateContextParamA)) {
        return kErrorInvalidArgument;
    }
    if (param->user_id != libSceUserService::kUserId) return kErrorUserNotFound;
    return kErrorNotNpSignIn;  // no PSN account
}

int32_t sceNpMatching2CreateContext() { return is_initialized() ? kErrorNotNpSignIn : kErrorNotInitialized; }

int32_t sceNpMatching2AbortContextStart(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2ContextStart(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2ContextStop(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2CreateJoinRoom(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2CreateJoinRoomA(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2DestroyContext(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2GetLobbyInfoList(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2GetRoomDataExternalList(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2GetRoomDataInternal(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2GetRoomMemberDataExternalList(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2GetRoomMemberDataInternal(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2GetRoomMemberIdListLocal(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2GetRoomPasswordLocal(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2GetServerId(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2GetSignalingOptParamLocal(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2GetUserInfoList(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2GetUserInfoListA(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2GetWorldInfoList(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2GrantRoomOwner(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2JoinLobby(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2JoinRoom(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2JoinRoomA(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2KickoutRoomMember(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2LeaveLobby(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2LeaveRoom(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2RegisterContextCallback(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2RegisterLobbyEventCallback(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2RegisterLobbyMessageCallback(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2RegisterRoomEventCallback(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2RegisterRoomMessageCallback(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2RegisterSignalingCallback(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SearchRoom(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SendLobbyChatMessage(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SendRoomChatMessage(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SendRoomMessage(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SetDefaultRequestOptParam(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SetRoomDataExternal(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SetRoomDataInternal(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SetRoomMemberDataInternal(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SetSignalingOptParam(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SetUserInfo(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SignalingCancelPeerNetInfo(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SignalingGetConnectionInfo(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SignalingGetConnectionInfoA(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SignalingGetConnectionStatus(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SignalingGetPeerNetInfo(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SignalingGetPeerNetInfoResult(uint16_t context_id) { return no_such_context(context_id); }
int32_t sceNpMatching2SignalingGetPingInfo(uint16_t context_id) { return no_such_context(context_id); }

}  // namespace ps4::libSceNpMatching2

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceNpMatching2Initialize(const m2::InitializeParameter* param) {
    return ps4::guest_call<&m2::sceNpMatching2Initialize>("sceNpMatching2Initialize", param);
}
PS4_REGISTER_NID("10t3e5+JPnU", "sceNpMatching2Initialize", sceNpMatching2Initialize);

PS4_API int32_t PS4_SYSV_ABI sceNpMatching2Terminate() {
    return ps4::guest_call<&m2::sceNpMatching2Terminate>("sceNpMatching2Terminate");
}
PS4_REGISTER_NID("Mqp3lJ+sjy4", "sceNpMatching2Terminate", sceNpMatching2Terminate);

PS4_API int32_t PS4_SYSV_ABI sceNpMatching2GetMemoryInfo(void* info) {
    return ps4::guest_call<&m2::sceNpMatching2GetMemoryInfo>("sceNpMatching2GetMemoryInfo", info);
}
PS4_REGISTER_NID("gpSAvdheZ0Q", "sceNpMatching2GetMemoryInfo", sceNpMatching2GetMemoryInfo);

PS4_API int32_t PS4_SYSV_ABI sceNpMatching2GetSslMemoryInfo(void* info) {
    return ps4::guest_call<&m2::sceNpMatching2GetSslMemoryInfo>("sceNpMatching2GetSslMemoryInfo", info);
}
PS4_REGISTER_NID("8btynvj0KNA", "sceNpMatching2GetSslMemoryInfo", sceNpMatching2GetSslMemoryInfo);

PS4_API int32_t PS4_SYSV_ABI sceNpMatching2CreateContextA(const m2::CreateContextParamA* param,
                                                          uint16_t* context_id) {
    return ps4::guest_call<&m2::sceNpMatching2CreateContextA>("sceNpMatching2CreateContextA", param, context_id);
}
PS4_REGISTER_NID("ajvzc8e2upo", "sceNpMatching2CreateContextA", sceNpMatching2CreateContextA);

PS4_API int32_t PS4_SYSV_ABI sceNpMatching2CreateContext() {
    return ps4::guest_call<&m2::sceNpMatching2CreateContext>("sceNpMatching2CreateContext");
}
PS4_REGISTER_NID("YfmpW719rMo", "sceNpMatching2CreateContext", sceNpMatching2CreateContext);

PS4_API int32_t PS4_SYSV_ABI sceNpMatching2AbortContextStart(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2AbortContextStart>("sceNpMatching2AbortContextStart", context_id); }
PS4_REGISTER_NID("pFzhpCMlJXQ", "sceNpMatching2AbortContextStart", sceNpMatching2AbortContextStart);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2ContextStart(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2ContextStart>("sceNpMatching2ContextStart", context_id); }
PS4_REGISTER_NID("7vjNQ6Z1op0", "sceNpMatching2ContextStart", sceNpMatching2ContextStart);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2ContextStop(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2ContextStop>("sceNpMatching2ContextStop", context_id); }
PS4_REGISTER_NID("-f6M4caNe8k", "sceNpMatching2ContextStop", sceNpMatching2ContextStop);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2CreateJoinRoom(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2CreateJoinRoom>("sceNpMatching2CreateJoinRoom", context_id); }
PS4_REGISTER_NID("zCWZmXXN600", "sceNpMatching2CreateJoinRoom", sceNpMatching2CreateJoinRoom);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2CreateJoinRoomA(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2CreateJoinRoomA>("sceNpMatching2CreateJoinRoomA", context_id); }
PS4_REGISTER_NID("V6KSpKv9XJE", "sceNpMatching2CreateJoinRoomA", sceNpMatching2CreateJoinRoomA);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2DestroyContext(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2DestroyContext>("sceNpMatching2DestroyContext", context_id); }
PS4_REGISTER_NID("Nz-ZE7ur32I", "sceNpMatching2DestroyContext", sceNpMatching2DestroyContext);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2GetLobbyInfoList(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2GetLobbyInfoList>("sceNpMatching2GetLobbyInfoList", context_id); }
PS4_REGISTER_NID("wyvlEgZ-55w", "sceNpMatching2GetLobbyInfoList", sceNpMatching2GetLobbyInfoList);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2GetRoomDataExternalList(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2GetRoomDataExternalList>("sceNpMatching2GetRoomDataExternalList", context_id); }
PS4_REGISTER_NID("26vWrPAWJfM", "sceNpMatching2GetRoomDataExternalList", sceNpMatching2GetRoomDataExternalList);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2GetRoomDataInternal(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2GetRoomDataInternal>("sceNpMatching2GetRoomDataInternal", context_id); }
PS4_REGISTER_NID("Jraxifmoet4", "sceNpMatching2GetRoomDataInternal", sceNpMatching2GetRoomDataInternal);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2GetRoomMemberDataExternalList(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2GetRoomMemberDataExternalList>("sceNpMatching2GetRoomMemberDataExternalList", context_id); }
PS4_REGISTER_NID("dMQ+xGvTdqM", "sceNpMatching2GetRoomMemberDataExternalList", sceNpMatching2GetRoomMemberDataExternalList);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2GetRoomMemberDataInternal(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2GetRoomMemberDataInternal>("sceNpMatching2GetRoomMemberDataInternal", context_id); }
PS4_REGISTER_NID("5lhvOqheFBA", "sceNpMatching2GetRoomMemberDataInternal", sceNpMatching2GetRoomMemberDataInternal);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2GetRoomMemberIdListLocal(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2GetRoomMemberIdListLocal>("sceNpMatching2GetRoomMemberIdListLocal", context_id); }
PS4_REGISTER_NID("KC+GnHzrK2o", "sceNpMatching2GetRoomMemberIdListLocal", sceNpMatching2GetRoomMemberIdListLocal);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2GetRoomPasswordLocal(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2GetRoomPasswordLocal>("sceNpMatching2GetRoomPasswordLocal", context_id); }
PS4_REGISTER_NID("vbtWT3lZBOM", "sceNpMatching2GetRoomPasswordLocal", sceNpMatching2GetRoomPasswordLocal);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2GetServerId(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2GetServerId>("sceNpMatching2GetServerId", context_id); }
PS4_REGISTER_NID("LhCPctIICxQ", "sceNpMatching2GetServerId", sceNpMatching2GetServerId);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2GetSignalingOptParamLocal(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2GetSignalingOptParamLocal>("sceNpMatching2GetSignalingOptParamLocal", context_id); }
PS4_REGISTER_NID("cgQhq3E0eGo", "sceNpMatching2GetSignalingOptParamLocal", sceNpMatching2GetSignalingOptParamLocal);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2GetUserInfoList(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2GetUserInfoList>("sceNpMatching2GetUserInfoList", context_id); }
PS4_REGISTER_NID("qeF-q5KDtAc", "sceNpMatching2GetUserInfoList", sceNpMatching2GetUserInfoList);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2GetUserInfoListA(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2GetUserInfoListA>("sceNpMatching2GetUserInfoListA", context_id); }
PS4_REGISTER_NID("GyI2f9yDUXM", "sceNpMatching2GetUserInfoListA", sceNpMatching2GetUserInfoListA);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2GetWorldInfoList(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2GetWorldInfoList>("sceNpMatching2GetWorldInfoList", context_id); }
PS4_REGISTER_NID("rJNPJqDCpiI", "sceNpMatching2GetWorldInfoList", sceNpMatching2GetWorldInfoList);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2GrantRoomOwner(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2GrantRoomOwner>("sceNpMatching2GrantRoomOwner", context_id); }
PS4_REGISTER_NID("NCP3bLGPt+o", "sceNpMatching2GrantRoomOwner", sceNpMatching2GrantRoomOwner);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2JoinLobby(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2JoinLobby>("sceNpMatching2JoinLobby", context_id); }
PS4_REGISTER_NID("n5JmImxTiZU", "sceNpMatching2JoinLobby", sceNpMatching2JoinLobby);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2JoinRoom(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2JoinRoom>("sceNpMatching2JoinRoom", context_id); }
PS4_REGISTER_NID("CSIMDsVjs-g", "sceNpMatching2JoinRoom", sceNpMatching2JoinRoom);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2JoinRoomA(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2JoinRoomA>("sceNpMatching2JoinRoomA", context_id); }
PS4_REGISTER_NID("gQ6cUriNpgs", "sceNpMatching2JoinRoomA", sceNpMatching2JoinRoomA);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2KickoutRoomMember(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2KickoutRoomMember>("sceNpMatching2KickoutRoomMember", context_id); }
PS4_REGISTER_NID("AUVfU6byg3c", "sceNpMatching2KickoutRoomMember", sceNpMatching2KickoutRoomMember);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2LeaveLobby(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2LeaveLobby>("sceNpMatching2LeaveLobby", context_id); }
PS4_REGISTER_NID("BBbJ92uUdCg", "sceNpMatching2LeaveLobby", sceNpMatching2LeaveLobby);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2LeaveRoom(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2LeaveRoom>("sceNpMatching2LeaveRoom", context_id); }
PS4_REGISTER_NID("BD6kfx442Do", "sceNpMatching2LeaveRoom", sceNpMatching2LeaveRoom);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2RegisterContextCallback(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2RegisterContextCallback>("sceNpMatching2RegisterContextCallback", context_id); }
PS4_REGISTER_NID("fQQfP87I7hs", "sceNpMatching2RegisterContextCallback", sceNpMatching2RegisterContextCallback);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2RegisterLobbyEventCallback(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2RegisterLobbyEventCallback>("sceNpMatching2RegisterLobbyEventCallback", context_id); }
PS4_REGISTER_NID("4Nj7u5B5yCA", "sceNpMatching2RegisterLobbyEventCallback", sceNpMatching2RegisterLobbyEventCallback);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2RegisterLobbyMessageCallback(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2RegisterLobbyMessageCallback>("sceNpMatching2RegisterLobbyMessageCallback", context_id); }
PS4_REGISTER_NID("DnPUsBAe8oI", "sceNpMatching2RegisterLobbyMessageCallback", sceNpMatching2RegisterLobbyMessageCallback);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2RegisterRoomEventCallback(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2RegisterRoomEventCallback>("sceNpMatching2RegisterRoomEventCallback", context_id); }
PS4_REGISTER_NID("p+2EnxmaAMM", "sceNpMatching2RegisterRoomEventCallback", sceNpMatching2RegisterRoomEventCallback);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2RegisterRoomMessageCallback(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2RegisterRoomMessageCallback>("sceNpMatching2RegisterRoomMessageCallback", context_id); }
PS4_REGISTER_NID("uBESzz4CQws", "sceNpMatching2RegisterRoomMessageCallback", sceNpMatching2RegisterRoomMessageCallback);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2RegisterSignalingCallback(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2RegisterSignalingCallback>("sceNpMatching2RegisterSignalingCallback", context_id); }
PS4_REGISTER_NID("0UMeWRGnZKA", "sceNpMatching2RegisterSignalingCallback", sceNpMatching2RegisterSignalingCallback);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SearchRoom(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SearchRoom>("sceNpMatching2SearchRoom", context_id); }
PS4_REGISTER_NID("VqZX7POg2Mk", "sceNpMatching2SearchRoom", sceNpMatching2SearchRoom);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SendLobbyChatMessage(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SendLobbyChatMessage>("sceNpMatching2SendLobbyChatMessage", context_id); }
PS4_REGISTER_NID("K+KtxhPsMZ4", "sceNpMatching2SendLobbyChatMessage", sceNpMatching2SendLobbyChatMessage);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SendRoomChatMessage(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SendRoomChatMessage>("sceNpMatching2SendRoomChatMessage", context_id); }
PS4_REGISTER_NID("opDpl74pi2E", "sceNpMatching2SendRoomChatMessage", sceNpMatching2SendRoomChatMessage);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SendRoomMessage(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SendRoomMessage>("sceNpMatching2SendRoomMessage", context_id); }
PS4_REGISTER_NID("Iw2h0Jrrb5U", "sceNpMatching2SendRoomMessage", sceNpMatching2SendRoomMessage);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SetDefaultRequestOptParam(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SetDefaultRequestOptParam>("sceNpMatching2SetDefaultRequestOptParam", context_id); }
PS4_REGISTER_NID("+8e7wXLmjds", "sceNpMatching2SetDefaultRequestOptParam", sceNpMatching2SetDefaultRequestOptParam);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SetRoomDataExternal(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SetRoomDataExternal>("sceNpMatching2SetRoomDataExternal", context_id); }
PS4_REGISTER_NID("q7GK98-nYSE", "sceNpMatching2SetRoomDataExternal", sceNpMatching2SetRoomDataExternal);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SetRoomDataInternal(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SetRoomDataInternal>("sceNpMatching2SetRoomDataInternal", context_id); }
PS4_REGISTER_NID("S9D8JSYIrjE", "sceNpMatching2SetRoomDataInternal", sceNpMatching2SetRoomDataInternal);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SetRoomMemberDataInternal(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SetRoomMemberDataInternal>("sceNpMatching2SetRoomMemberDataInternal", context_id); }
PS4_REGISTER_NID("HoqTrkS9c5Q", "sceNpMatching2SetRoomMemberDataInternal", sceNpMatching2SetRoomMemberDataInternal);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SetSignalingOptParam(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SetSignalingOptParam>("sceNpMatching2SetSignalingOptParam", context_id); }
PS4_REGISTER_NID("ES3UMUWWj9U", "sceNpMatching2SetSignalingOptParam", sceNpMatching2SetSignalingOptParam);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SetUserInfo(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SetUserInfo>("sceNpMatching2SetUserInfo", context_id); }
PS4_REGISTER_NID("meEjIdbjAA0", "sceNpMatching2SetUserInfo", sceNpMatching2SetUserInfo);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SignalingCancelPeerNetInfo(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SignalingCancelPeerNetInfo>("sceNpMatching2SignalingCancelPeerNetInfo", context_id); }
PS4_REGISTER_NID("GNSN5849fjU", "sceNpMatching2SignalingCancelPeerNetInfo", sceNpMatching2SignalingCancelPeerNetInfo);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SignalingGetConnectionInfo(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SignalingGetConnectionInfo>("sceNpMatching2SignalingGetConnectionInfo", context_id); }
PS4_REGISTER_NID("twVupeaYYrk", "sceNpMatching2SignalingGetConnectionInfo", sceNpMatching2SignalingGetConnectionInfo);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SignalingGetConnectionInfoA(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SignalingGetConnectionInfoA>("sceNpMatching2SignalingGetConnectionInfoA", context_id); }
PS4_REGISTER_NID("nNeC3F8-g+4", "sceNpMatching2SignalingGetConnectionInfoA", sceNpMatching2SignalingGetConnectionInfoA);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SignalingGetConnectionStatus(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SignalingGetConnectionStatus>("sceNpMatching2SignalingGetConnectionStatus", context_id); }
PS4_REGISTER_NID("tHD5FPFXtu4", "sceNpMatching2SignalingGetConnectionStatus", sceNpMatching2SignalingGetConnectionStatus);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SignalingGetPeerNetInfo(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SignalingGetPeerNetInfo>("sceNpMatching2SignalingGetPeerNetInfo", context_id); }
PS4_REGISTER_NID("8CqniKDzjvg", "sceNpMatching2SignalingGetPeerNetInfo", sceNpMatching2SignalingGetPeerNetInfo);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SignalingGetPeerNetInfoResult(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SignalingGetPeerNetInfoResult>("sceNpMatching2SignalingGetPeerNetInfoResult", context_id); }
PS4_REGISTER_NID("CTy4PBhpWDw", "sceNpMatching2SignalingGetPeerNetInfoResult", sceNpMatching2SignalingGetPeerNetInfoResult);
PS4_API int32_t PS4_SYSV_ABI sceNpMatching2SignalingGetPingInfo(uint16_t context_id) { return ps4::guest_call<&m2::sceNpMatching2SignalingGetPingInfo>("sceNpMatching2SignalingGetPingInfo", context_id); }
PS4_REGISTER_NID("wUmwXZHaX1w", "sceNpMatching2SignalingGetPingInfo", sceNpMatching2SignalingGetPingInfo);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNpMatching2)
