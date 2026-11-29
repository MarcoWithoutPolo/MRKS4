// libSceNpUtility: hand-written functions. Generated stubs live in libSceNpUtility_stubs.gen.cpp.

#include "ps4/libSceNpUtility.h"

#include "ps4/libSceUserService.h"

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceNpUtility {

int32_t sceNpWordFilterCreateTitleCtxA(int32_t user_id) {
    if (user_id != libSceUserService::kUserId) return kErrorUserNotFound;
    return kErrorNotSignedUp;  // no PSN account
}

int32_t sceNpWordFilterCreateTitleCtx() { return kErrorNotSignedUp; }

int32_t sceNpLookupCreateTitleCtx() { return kErrorNotSignedUp; }

}  // namespace ps4::libSceNpUtility

// ---- Guest entry points -------------------------------------------------------
namespace util = ps4::libSceNpUtility;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceNpWordFilterCreateTitleCtxA(int32_t user_id) {
    return ps4::guest_call<&util::sceNpWordFilterCreateTitleCtxA>("sceNpWordFilterCreateTitleCtxA", user_id);
}
PS4_REGISTER_NID("6p9jvljuvsw", "sceNpWordFilterCreateTitleCtxA", sceNpWordFilterCreateTitleCtxA);

PS4_API int32_t PS4_SYSV_ABI sceNpWordFilterCreateTitleCtx() {
    return ps4::guest_call<&util::sceNpWordFilterCreateTitleCtx>("sceNpWordFilterCreateTitleCtx");
}
PS4_REGISTER_NID("r9BgI0PfJZg", "sceNpWordFilterCreateTitleCtx", sceNpWordFilterCreateTitleCtx);

PS4_API int32_t PS4_SYSV_ABI sceNpLookupCreateTitleCtx() {
    return ps4::guest_call<&util::sceNpLookupCreateTitleCtx>("sceNpLookupCreateTitleCtx");
}
PS4_REGISTER_NID("8533Q+LU7EQ", "sceNpLookupCreateTitleCtx", sceNpLookupCreateTitleCtx);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNpUtility)
