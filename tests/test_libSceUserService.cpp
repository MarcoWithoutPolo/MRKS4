// Tests for libSceUserService (AGENTS.md §4): native API ps4::libSceUserService::*.

#include <cstring>
#include <string>

#include "ps4/libSceUserService.h"
#include "test_framework.hpp"

namespace us = ps4::libSceUserService;

TEST_CASE(one_user_is_logged_in_from_the_start) {
    int32_t uid = 0;
    CHECK_EQ(us::sceUserServiceGetInitialUser(&uid), us::kErrorNotInitialized);  // before Initialize
    const us::InitializeParams params{0x2ff};
    CHECK_EQ(us::sceUserServiceInitialize(&params), PS4_OK);  // sceUserServiceInitialize
    CHECK_EQ(us::sceUserServiceInitialize(&params), us::kErrorAlreadyInitialized);

    CHECK_EQ(us::sceUserServiceGetInitialUser(&uid), PS4_OK);  // sceUserServiceGetInitialUser
    CHECK_EQ(uid, us::kUserId);
    CHECK(uid != -1 && uid != 0xFF);  // neither invalid nor the system user
    CHECK_EQ(us::sceUserServiceGetInitialUser(nullptr), us::kErrorInvalidArgument);

    us::LoginUserIdList list{};
    CHECK_EQ(us::sceUserServiceGetLoginUserIdList(&list), PS4_OK);  // sceUserServiceGetLoginUserIdList
    CHECK_EQ(list.user_id[0], us::kUserId);
    for (int i = 1; i < us::kMaxLoginUsers; ++i) CHECK_EQ(list.user_id[i], -1);

    us::Event ev{-5, -5};
    CHECK_EQ(us::sceUserServiceGetEvent(&ev), us::kErrorNoEvent);  // sceUserServiceGetEvent: nothing new

    char name[us::kMaxUserNameLength + 1];
    std::memset(name, 'x', sizeof name);
    CHECK_EQ(us::sceUserServiceGetUserName(us::kUserId, name, sizeof name), PS4_OK);  // sceUserServiceGetUserName
    CHECK_EQ(std::string(name), std::string(us::kUserName));
    CHECK_EQ(us::sceUserServiceGetUserName(us::kUserId, name, 6), us::kErrorBufferTooShort);  // no room for NUL
    CHECK_EQ(us::sceUserServiceGetUserName(us::kUserId, name, 7), PS4_OK);
    CHECK_EQ(us::sceUserServiceGetUserName(2, name, sizeof name), us::kErrorNotLoggedIn);
    CHECK_EQ(us::sceUserServiceGetUserName(-1, name, sizeof name), us::kErrorInvalidArgument);
    CHECK_EQ(us::sceUserServiceGetUserName(us::kUserId, nullptr, 17), us::kErrorInvalidArgument);
    CHECK_EQ(us::sceUserServiceTerminate(), PS4_OK);  // sceUserServiceTerminate
    CHECK_EQ(us::sceUserServiceTerminate(), us::kErrorNotInitialized);
    CHECK_EQ(us::sceUserServiceGetEvent(&ev), us::kErrorNotInitialized);
    CHECK_EQ(us::sceUserServiceGetUserName(us::kUserId, name, sizeof name), us::kErrorNotInitialized);

    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceUserService_nid_table(&count);
    int implemented = 0;
    for (std::size_t i = 0; i < count; ++i) implemented += table[i].implemented ? 1 : 0;
    CHECK(implemented >= 6);
}

int main() { return tf::run_all(); }
