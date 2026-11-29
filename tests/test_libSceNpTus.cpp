// Tests for libSceNpTus (AGENTS.md §4): native API ps4::libSceNpTus::* and its NID table.

#include <cstring>
#include <string>

#include "ps4/libSceNpTus.h"
#include "test_framework.hpp"

namespace tus = ps4::libSceNpTus;

namespace {
const ps4::NidEntry* find_entry(const char* name) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpTus_nid_table(&count);
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].name, name) == 0) return &table[i];
    }
    return nullptr;
}
}  // namespace

TEST_CASE(sceNpTusSetThreadParam_is_recorded) {
    CHECK_EQ(tus::sceNpTusSetThreadParam(0x2BC, 0x60), PS4_OK);  // as God of War
    const tus::ThreadParam p = tus::thread_param();
    CHECK_EQ(p.priority, 0x2BC);
    CHECK_EQ(p.cpu_affinity_mask, uint64_t{0x60});
    const ps4::NidEntry* e = find_entry("sceNpTusSetThreadParam");
    CHECK(e != nullptr && e->implemented);
}

TEST_CASE(sceNpTssCreateNpTitleCtxA_the_user_has_no_psn_account) {
    CHECK_EQ(tus::sceNpTssCreateNpTitleCtxA(0, 1), tus::kErrorNotSignedUp);  // what God of War checks for
    CHECK_EQ(tus::kErrorNotSignedUp, static_cast<int32_t>(0x8055000Au));
    CHECK_EQ(tus::sceNpTssCreateNpTitleCtxA(0, 7), tus::kErrorUserNotFound);
    const ps4::NidEntry* e = find_entry("sceNpTssCreateNpTitleCtxA");
    CHECK(e != nullptr && e->implemented);
}

TEST_CASE(sceNpTusCreateNpTitleCtxA_the_user_has_no_psn_account) {
    CHECK_EQ(tus::sceNpTusCreateNpTitleCtxA(0, 1), tus::kErrorNotSignedUp);
    CHECK_EQ(tus::sceNpTusCreateNpTitleCtxA(0, 7), tus::kErrorUserNotFound);
    const uint8_t np_id[36] = {};
    CHECK_EQ(tus::sceNpTusCreateNpTitleCtx(0, np_id), tus::kErrorNotSignedUp);
    CHECK_EQ(tus::sceNpTssCreateNpTitleCtx(0, np_id), tus::kErrorNotSignedUp);
    CHECK_EQ(tus::sceNpTusCreateNpTitleCtx(0, nullptr), tus::kErrorInvalidArgument);
    CHECK_EQ(tus::sceNpTssCreateNpTitleCtx(0, nullptr), tus::kErrorInvalidArgument);
    CHECK_EQ(tus::kErrorInvalidArgument, static_cast<int32_t>(0x80550704u));
    CHECK_EQ(tus::sceNpTusCreateTitleCtx(), tus::kErrorNotSignedUp);
    for (const char* name : {"sceNpTusCreateNpTitleCtxA", "sceNpTusCreateNpTitleCtx", "sceNpTssCreateNpTitleCtx",
                             "sceNpTusCreateTitleCtx"}) {
        const ps4::NidEntry* e = find_entry(name);
        CHECK(e != nullptr && e->implemented);
    }
}

TEST_CASE(tus_ids_never_exist) {
    struct Fn {
        const char* name;
        int32_t (*fn)(int32_t);
    };
    const Fn fns[] = {
        {"sceNpTssGetData", &tus::sceNpTssGetData},
        {"sceNpTssGetDataAsync", &tus::sceNpTssGetDataAsync},
        {"sceNpTssGetSmallStorage", &tus::sceNpTssGetSmallStorage},
        {"sceNpTssGetSmallStorageAsync", &tus::sceNpTssGetSmallStorageAsync},
        {"sceNpTssGetStorage", &tus::sceNpTssGetStorage},
        {"sceNpTssGetStorageAsync", &tus::sceNpTssGetStorageAsync},
        {"sceNpTusAbortRequest", &tus::sceNpTusAbortRequest},
        {"sceNpTusAddAndGetVariable", &tus::sceNpTusAddAndGetVariable},
        {"sceNpTusAddAndGetVariableA", &tus::sceNpTusAddAndGetVariableA},
        {"sceNpTusAddAndGetVariableAsync", &tus::sceNpTusAddAndGetVariableAsync},
        {"sceNpTusAddAndGetVariableAVUser", &tus::sceNpTusAddAndGetVariableAVUser},
        {"sceNpTusAddAndGetVariableForCrossSave", &tus::sceNpTusAddAndGetVariableForCrossSave},
        {"sceNpTusAddAndGetVariableForCrossSaveVUser", &tus::sceNpTusAddAndGetVariableForCrossSaveVUser},
        {"sceNpTusAddAndGetVariableVUser", &tus::sceNpTusAddAndGetVariableVUser},
        {"sceNpTusAddAndGetVariableVUserAsync", &tus::sceNpTusAddAndGetVariableVUserAsync},
        {"sceNpTusCreateRequest", &tus::sceNpTusCreateRequest},
        {"sceNpTusDeleteMultiSlotData", &tus::sceNpTusDeleteMultiSlotData},
        {"sceNpTusDeleteMultiSlotDataA", &tus::sceNpTusDeleteMultiSlotDataA},
        {"sceNpTusDeleteMultiSlotDataAsync", &tus::sceNpTusDeleteMultiSlotDataAsync},
        {"sceNpTusDeleteMultiSlotDataVUser", &tus::sceNpTusDeleteMultiSlotDataVUser},
        {"sceNpTusDeleteMultiSlotDataVUserAsync", &tus::sceNpTusDeleteMultiSlotDataVUserAsync},
        {"sceNpTusDeleteMultiSlotVariable", &tus::sceNpTusDeleteMultiSlotVariable},
        {"sceNpTusDeleteMultiSlotVariableAsync", &tus::sceNpTusDeleteMultiSlotVariableAsync},
        {"sceNpTusDeleteMultiSlotVariableVUser", &tus::sceNpTusDeleteMultiSlotVariableVUser},
        {"sceNpTusDeleteMultiSlotVariableVUserAsync", &tus::sceNpTusDeleteMultiSlotVariableVUserAsync},
        {"sceNpTusDeleteNpTitleCtx", &tus::sceNpTusDeleteNpTitleCtx},
        {"sceNpTusDeleteRequest", &tus::sceNpTusDeleteRequest},
        {"sceNpTusGetData", &tus::sceNpTusGetData},
        {"sceNpTusGetDataA", &tus::sceNpTusGetDataA},
        {"sceNpTusGetDataAsync", &tus::sceNpTusGetDataAsync},
        {"sceNpTusGetDataAVUser", &tus::sceNpTusGetDataAVUser},
        {"sceNpTusGetDataForCrossSave", &tus::sceNpTusGetDataForCrossSave},
        {"sceNpTusGetDataForCrossSaveVUser", &tus::sceNpTusGetDataForCrossSaveVUser},
        {"sceNpTusGetDataVUser", &tus::sceNpTusGetDataVUser},
        {"sceNpTusGetDataVUserAsync", &tus::sceNpTusGetDataVUserAsync},
        {"sceNpTusGetFriendsDataStatusA", &tus::sceNpTusGetFriendsDataStatusA},
        {"sceNpTusGetFriendsDataStatusForCrossSave", &tus::sceNpTusGetFriendsDataStatusForCrossSave},
        {"sceNpTusGetFriendsVariableA", &tus::sceNpTusGetFriendsVariableA},
        {"sceNpTusGetFriendsVariableForCrossSave", &tus::sceNpTusGetFriendsVariableForCrossSave},
        {"sceNpTusGetMultiSlotDataStatus", &tus::sceNpTusGetMultiSlotDataStatus},
        {"sceNpTusGetMultiSlotDataStatusAsync", &tus::sceNpTusGetMultiSlotDataStatusAsync},
        {"sceNpTusGetMultiSlotDataStatusVUser", &tus::sceNpTusGetMultiSlotDataStatusVUser},
        {"sceNpTusGetMultiSlotDataStatusVUserAsync", &tus::sceNpTusGetMultiSlotDataStatusVUserAsync},
        {"sceNpTusGetMultiSlotVariable", &tus::sceNpTusGetMultiSlotVariable},
        {"sceNpTusGetMultiSlotVariableA", &tus::sceNpTusGetMultiSlotVariableA},
        {"sceNpTusGetMultiSlotVariableAsync", &tus::sceNpTusGetMultiSlotVariableAsync},
        {"sceNpTusGetMultiSlotVariableAVUser", &tus::sceNpTusGetMultiSlotVariableAVUser},
        {"sceNpTusGetMultiSlotVariableForCrossSave", &tus::sceNpTusGetMultiSlotVariableForCrossSave},
        {"sceNpTusGetMultiSlotVariableForCrossSaveVUser", &tus::sceNpTusGetMultiSlotVariableForCrossSaveVUser},
        {"sceNpTusGetMultiSlotVariableVUser", &tus::sceNpTusGetMultiSlotVariableVUser},
        {"sceNpTusGetMultiSlotVariableVUserAsync", &tus::sceNpTusGetMultiSlotVariableVUserAsync},
        {"sceNpTusGetMultiUserDataStatus", &tus::sceNpTusGetMultiUserDataStatus},
        {"sceNpTusGetMultiUserDataStatusA", &tus::sceNpTusGetMultiUserDataStatusA},
        {"sceNpTusGetMultiUserDataStatusAsync", &tus::sceNpTusGetMultiUserDataStatusAsync},
        {"sceNpTusGetMultiUserDataStatusAVUser", &tus::sceNpTusGetMultiUserDataStatusAVUser},
        {"sceNpTusGetMultiUserDataStatusForCrossSave", &tus::sceNpTusGetMultiUserDataStatusForCrossSave},
        {"sceNpTusGetMultiUserDataStatusForCrossSaveVUser", &tus::sceNpTusGetMultiUserDataStatusForCrossSaveVUser},
        {"sceNpTusGetMultiUserDataStatusVUser", &tus::sceNpTusGetMultiUserDataStatusVUser},
        {"sceNpTusGetMultiUserDataStatusVUserAsync", &tus::sceNpTusGetMultiUserDataStatusVUserAsync},
        {"sceNpTusGetMultiUserVariable", &tus::sceNpTusGetMultiUserVariable},
        {"sceNpTusGetMultiUserVariableA", &tus::sceNpTusGetMultiUserVariableA},
        {"sceNpTusGetMultiUserVariableAsync", &tus::sceNpTusGetMultiUserVariableAsync},
        {"sceNpTusGetMultiUserVariableAVUser", &tus::sceNpTusGetMultiUserVariableAVUser},
        {"sceNpTusGetMultiUserVariableForCrossSave", &tus::sceNpTusGetMultiUserVariableForCrossSave},
        {"sceNpTusGetMultiUserVariableForCrossSaveVUser", &tus::sceNpTusGetMultiUserVariableForCrossSaveVUser},
        {"sceNpTusGetMultiUserVariableVUser", &tus::sceNpTusGetMultiUserVariableVUser},
        {"sceNpTusGetMultiUserVariableVUserAsync", &tus::sceNpTusGetMultiUserVariableVUserAsync},
        {"sceNpTusPollAsync", &tus::sceNpTusPollAsync},
        {"sceNpTusSetData", &tus::sceNpTusSetData},
        {"sceNpTusSetDataA", &tus::sceNpTusSetDataA},
        {"sceNpTusSetDataAsync", &tus::sceNpTusSetDataAsync},
        {"sceNpTusSetDataAVUser", &tus::sceNpTusSetDataAVUser},
        {"sceNpTusSetDataVUser", &tus::sceNpTusSetDataVUser},
        {"sceNpTusSetDataVUserAsync", &tus::sceNpTusSetDataVUserAsync},
        {"sceNpTusSetMultiSlotVariable", &tus::sceNpTusSetMultiSlotVariable},
        {"sceNpTusSetMultiSlotVariableA", &tus::sceNpTusSetMultiSlotVariableA},
        {"sceNpTusSetMultiSlotVariableAsync", &tus::sceNpTusSetMultiSlotVariableAsync},
        {"sceNpTusSetMultiSlotVariableVUser", &tus::sceNpTusSetMultiSlotVariableVUser},
        {"sceNpTusSetMultiSlotVariableVUserAsync", &tus::sceNpTusSetMultiSlotVariableVUserAsync},
        {"sceNpTusSetTimeout", &tus::sceNpTusSetTimeout},
        {"sceNpTusTryAndSetVariable", &tus::sceNpTusTryAndSetVariable},
        {"sceNpTusTryAndSetVariableA", &tus::sceNpTusTryAndSetVariableA},
        {"sceNpTusTryAndSetVariableAsync", &tus::sceNpTusTryAndSetVariableAsync},
        {"sceNpTusTryAndSetVariableAVUser", &tus::sceNpTusTryAndSetVariableAVUser},
        {"sceNpTusTryAndSetVariableForCrossSave", &tus::sceNpTusTryAndSetVariableForCrossSave},
        {"sceNpTusTryAndSetVariableForCrossSaveVUser", &tus::sceNpTusTryAndSetVariableForCrossSaveVUser},
        {"sceNpTusTryAndSetVariableVUser", &tus::sceNpTusTryAndSetVariableVUser},
        {"sceNpTusTryAndSetVariableVUserAsync", &tus::sceNpTusTryAndSetVariableVUserAsync},
        {"sceNpTusWaitAsync", &tus::sceNpTusWaitAsync},
    };
    CHECK_EQ(tus::kErrorInvalidId, static_cast<int32_t>(0x8055070Eu));
    for (const Fn& f : fns) {
        for (int32_t id : {0, 1, 7, -1}) CHECK_EQ(f.fn(id), tus::kErrorInvalidId);
        const ps4::NidEntry* e = find_entry(f.name);
        CHECK(e != nullptr && e->implemented);
    }
}

TEST_CASE(tus_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpTus_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{95});  // dynlib.xml (60) + docs/nids_extra.csv lines for libSceNpTus (35)
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
