// Every starter library must load, expose its NID table, and fail loudly on stubs.

#include <cstring>
#include <set>
#include <string>

#include "ps4/libSceAudioOut.h"
#include "ps4/libSceGnmDriver.h"
#include "ps4/libScePad.h"
#include "ps4/libSceVideoOut.h"
#include "test_framework.hpp"

namespace {

// Every NID from the database is registered exactly once, none is implemented except the
// `implemented` names, and `name` (hand-written) carries its real NID instead of
// PS4_NID_PENDING.
void check_all_stubs(const ps4::NidEntry* table, std::size_t count, std::size_t expected,
                     const char* name, const char* nid, std::set<std::string> implemented = {}) {
    CHECK(table != nullptr);
    CHECK_EQ(count, expected);
    std::set<std::string> nids;
    bool found = false;
    for (std::size_t i = 0; i < count; ++i) {
        CHECK_EQ(table[i].implemented, implemented.count(table[i].name) != 0);
        CHECK(table[i].address != nullptr);
        CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
        nids.insert(table[i].nid);
        if (std::strcmp(table[i].name, name) == 0) {
            found = true;
            CHECK_EQ(std::string(table[i].nid), std::string(nid));
        }
    }
    CHECK_EQ(nids.size(), count);
    CHECK(found);
}

}  // namespace

TEST_CASE(video_out_stubs_fail_loudly) {
    CHECK_THROWS_WITH(ps4::libSceVideoOut::sceVideoOutSubmitFlip(1, 0, 1, 0),
                      "UNIMPLEMENTED: libSceVideoOut::sceVideoOutSubmitFlip (U46NwOiJpys)");
    std::size_t n = 0;
    const auto* t = ps4_libSceVideoOut_nid_table(&n);
    check_all_stubs(t, n, 36, "sceVideoOutSubmitFlip", "U46NwOiJpys", {"sceVideoOutOpen", "sceVideoOutClose", "sceVideoOutGetDeviceCapabilityInfo_",
                                                                     "sceVideoOutSetBufferAttribute",
                                                                     "sceVideoOutRegisterBuffers", "sceVideoOutModeSetAny_",
                                                                     "sceVideoOutColorSettingsSetGamma_", "sceVideoOutAdjustColor_",
                                                                     "sceVideoOutIsFlipPending", "sceVideoOutGetFlipStatus", "sceVideoOutSetFlipRate",
                                                                     "sceVideoOutConfigureOutputMode_",
                                                                     "sceVideoOutAddFlipEvent", "sceVideoOutDeleteFlipEvent"});
}

TEST_CASE(gnm_driver_stubs_fail_loudly) {
    std::size_t n = 0;
    const auto* t = ps4_libSceGnmDriver_nid_table(&n);
    // 41 NIDs from the reference database plus 61 named in docs/nids_extra.csv (confirmed with tools/nid.py).
    check_all_stubs(t, n, 102, "sceGnmSubmitCommandBuffers", "zwY0YV91TTI",
                    {"sceGnmSubmitDone", "sceGnmSubmitCommandBuffers", "sceGnmSubmitAndFlipCommandBuffers", "sceGnmMapComputeQueue", "sceGnmDingDong", "sceGnmUnmapComputeQueue",
                     "sceGnmDispatchInitDefaultHardwareState", "sceGnmDrawInitDefaultHardwareState350",
                     "sceGnmDrawInitToDefaultContextState400", "sceGnmSetVsShader", "sceGnmSetLsShader", "sceGnmGetGpuCoreClockFrequency", "sceGnmSetHsShader", "sceGnmSetEsShader", "sceGnmSetGsShader", "sceGnmSetPsShader350",
                     "sceGnmDrawIndexAuto", "sceGnmInsertWaitFlipDone",
                     "sceGnmUpdateVsShader", "sceGnmUpdatePsShader350",
                     "sceGnmSetCsShaderWithModifier", "sceGnmDispatchDirect",
                     "sceGnmDrawIndirect", "sceGnmDrawIndex", "sceGnmDrawIndexOffset", "sceGnmDrawIndexIndirect",
                     "sceGnmGetTheTessellationFactorRingBufferBaseAddress", "sceGnmValidateCommandBuffers",
                     "sceGnmDrawInitDefaultHardwareState200", "sceGnmSetCsShader",
                     "sceGnmInsertPushMarker", "sceGnmInsertSetMarker", "sceGnmInsertPopMarker",
                     "sceGnmIsUserPaEnabled", "sceGnmComputeWaitOnAddress", "sceGnmSetPsShader",
                     "sceGnmDispatchIndirect", "sceGnmSetVgtControl", "sceGnmUpdatePsShader",
                     "sceGnmDispatchIndirectOnMec"});
}

TEST_CASE(audio_out_stubs_fail_loudly) {
    std::size_t n = 0;
    const auto* t = ps4_libSceAudioOut_nid_table(&n);
    check_all_stubs(t, n, 9, "sceAudioOutOutput", "QOQtbeDqsT4",
                    {"sceAudioOutInit", "sceAudioOutOpen", "sceAudioOutSetVolume", "sceAudioOutOutput",
                     "sceAudioOutOutputs", "sceAudioOutClose", "sceAudioOutGetPortState"});
}

TEST_CASE(pad_nid_table_lists_implemented_and_stubbed_functions) {
    std::size_t n = 0;
    const auto* t = ps4_libScePad_nid_table(&n);
    // 13 NIDs from the reference database plus scePadGetHandle from docs/nids_extra.csv.
    check_all_stubs(t, n, 14, "scePadReadState", "YndgXqQVV7c",
                    {"scePadInit", "scePadOpen", "scePadGetHandle", "scePadClose", "scePadSetLightBar", "scePadReadState", "scePadSetVibration",
                     "scePadGetControllerInformation", "scePadRead", "scePadResetLightBar", "scePadResetOrientation",
                     "scePadSetAngularVelocityDeadbandState", "scePadSetMotionSensorState", "scePadSetTiltCorrectionState"});
}

int main() { return tf::run_all(); }
