// Tests for libSceAudioOut (AGENTS.md §4): native API ps4::libSceAudioOut::*.
//
// Ports run headless (PS4RL_HEADLESS=1: a clock consumes audio at 48 kHz). One test then opens
// the real device; on a machine without one the library falls back to the clock by design.

#include <cstring>
#include <chrono>
#include <cstdlib>
#include <string>
#include <vector>

#include "ps4/libSceAudioOut.h"
#include "test_framework.hpp"

namespace ao = ps4::libSceAudioOut;

namespace {
void set_headless(bool on) {
#if defined(_WIN32)
    _putenv_s("PS4RL_HEADLESS", on ? "1" : "0");
#else
    setenv("PS4RL_HEADLESS", on ? "1" : "0", 1);
#endif
}
}  // namespace

TEST_CASE(sceAudioOutInit_once) {
    CHECK(!ao::is_initialized());
    CHECK_EQ(ao::sceAudioOutOpen(ao::kUserIdSystem, ao::kPortTypeMain, 0, 256, 48000, ao::kFormatFloat8ch),
             ao::kErrorNotInit);
    CHECK_EQ(ao::sceAudioOutInit(), PS4_OK);  // sceAudioOutInit
    CHECK(ao::is_initialized());
    CHECK_EQ(ao::sceAudioOutInit(), ao::kErrorAlreadyInit);
}

TEST_CASE(sceAudioOutOpen_validates_its_arguments) {
    set_headless(true);
    CHECK_EQ(ao::sceAudioOutOpen(ao::kUserIdSystem, ao::kPortTypeMain, 0, 1000, 48000, ao::kFormatFloat8ch),
             ao::kErrorInvalidSize);
    CHECK_EQ(ao::sceAudioOutOpen(ao::kUserIdSystem, ao::kPortTypeMain, 0, 1024, 44100, ao::kFormatFloat8ch),
             ao::kErrorInvalidSampleFreq);
    CHECK_EQ(ao::sceAudioOutOpen(ao::kUserIdSystem, ao::kPortTypeMain, 0, 1024, 48000, 9), ao::kErrorInvalidFormat);
    CHECK_THROWS_WITH(ao::sceAudioOutOpen(ao::kUserIdSystem, 2, 0, 1024, 48000, ao::kFormatFloat8ch), "not modelled");
    CHECK_THROWS_WITH(ao::sceAudioOutOpen(7, ao::kPortTypeMain, 0, 1024, 48000, ao::kFormatFloat8ch), "cannot open");
    CHECK_THROWS_WITH(ao::sceAudioOutOpen(ao::kUserIdSystem, ao::kPortTypePadSpeaker, 0, 1024, 48000,
                                          ao::kFormatS16Mono),
                      "cannot open");  // the controller speaker belongs to a user
    const int32_t pad = ao::sceAudioOutOpen(1, ao::kPortTypePadSpeaker, 0, 1024, 48000, ao::kFormatFloat8ch);
    CHECK(pad > 0);  // mixed into the main output
    ao::PortState st;
    std::memset(&st, 0xAB, sizeof st);
    CHECK_EQ(ao::sceAudioOutGetPortState(pad, &st), PS4_OK);  // sceAudioOutGetPortState
    CHECK_EQ(st.output, ao::kStateOutputConnectedPrimary);   // Bloodborne mutes itself on 0
    CHECK_EQ(st.channel, ao::kStateChannel2);
    CHECK(st.volume == 0 && st.reroute_counter == 0 && st.flag == 0 && st.reserved64[0] == 0);
    CHECK_EQ(ao::sceAudioOutGetPortState(pad, nullptr), ao::kErrorInvalidPointer);
    CHECK_EQ(ao::sceAudioOutClose(pad), PS4_OK);
    CHECK_EQ(ao::sceAudioOutGetPortState(pad, &st), ao::kErrorInvalidPort);
    CHECK_EQ(ao::sceAudioOutClose(12345), ao::kErrorInvalidPort);
}

TEST_CASE(sceAudioOutOutputs_paces_at_48kHz_and_mixes) {
    set_headless(true);
    // The test title's port: 8-channel float, 1024 samples. Use 256 to keep the test short.
    const int32_t h = ao::sceAudioOutOpen(ao::kUserIdSystem, ao::kPortTypeMain, 0, 256, 48000, ao::kFormatFloat8ch);  // sceAudioOutOpen
    CHECK(h > 0);
    CHECK(ao::backend().rfind("clock", 0) == 0);
    const int32_t vol[8] = {32768, 32768, 32768, 0, 32768, 32768, 32768, 32768};
    CHECK_EQ(ao::sceAudioOutSetVolume(h, 0xFF, vol), PS4_OK);  // sceAudioOutSetVolume
    const int32_t loud[8] = {40000, 0, 0, 0, 0, 0, 0, 0};
    CHECK_EQ(ao::sceAudioOutSetVolume(h, 0x01, loud), ao::kErrorInvalidVolume);
    CHECK_EQ(ao::sceAudioOutSetVolume(h + 100, 0xFF, vol), ao::kErrorInvalidPort);

    std::vector<float> buf(256 * 8, 0.25f);
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 10; ++i) {
        const ao::OutputParam p{h, buf.data()};
        CHECK_EQ(ao::sceAudioOutOutputs(&p, 1), PS4_OK);  // sceAudioOutOutputs
    }
    CHECK_EQ(ao::sceAudioOutOutput(h, nullptr), PS4_OK);  // waits for the last buffer; sceAudioOutOutput
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    // 10 buffers of 256 frames are 53 ms of audio; the last returns once the 10th started.
    CHECK(ms >= 40);
    CHECK(ao::played_frames(h) >= 9u * 256u);
    CHECK_EQ(ao::sceAudioOutOutput(h + 100, buf.data()), ao::kErrorInvalidPort);
    CHECK_EQ(ao::sceAudioOutClose(h), PS4_OK);  // sceAudioOutClose
    CHECK_EQ(ao::sceAudioOutClose(h), ao::kErrorInvalidPort);
    CHECK(ao::backend().empty());  // last port closed: device stopped
}

TEST_CASE(the_mixer_hands_over_only_what_every_streaming_port_has_queued) {
    // One port streaming 1024-frame buffers: all of what it queued, and nothing while it is
    // between buffers (the device's buffer covers that; silence is not mixed in).
    const ao::PortFill one[] = {{1024, 3}};
    CHECK_EQ(ao::mixable_frames(one, 1), 1024u);  // mixable_frames
    const ao::PortFill between[] = {{0, 12}};
    CHECK_EQ(ao::mixable_frames(between, 1), 0u);
    // Two streaming ports stay aligned: the one that queued less sets the amount.
    const ao::PortFill two[] = {{1024, 2}, {256, 5}};
    CHECK_EQ(ao::mixable_frames(two, 2), 256u);
    const ao::PortFill late[] = {{1024, 2}, {0, 40}};
    CHECK_EQ(ao::mixable_frames(late, 2), 0u);
    // A port that stopped (or never played) does not hold the other back, and what it still
    // has queued goes out.
    const ao::PortFill stopped[] = {{1024, 2}, {0, ao::kActiveMs}};
    CHECK_EQ(ao::mixable_frames(stopped, 2), 1024u);
    const ao::PortFill tail[] = {{0, 1000}, {300, 900}};
    CHECK_EQ(ao::mixable_frames(tail, 2), 300u);
    CHECK_EQ(ao::mixable_frames(nullptr, 0), 0u);
}

TEST_CASE(real_output_device_plays_or_falls_back_to_the_clock) {
    set_headless(false);
    const int32_t h = ao::sceAudioOutOpen(ao::kUserIdSystem, ao::kPortTypeBgm, 0, 256, 48000, ao::kFormatS16Stereo);
    CHECK(h > 0);
    const std::string b = ao::backend();
    CHECK(b.rfind("WASAPI", 0) == 0 || b.rfind("clock", 0) == 0);
    std::vector<int16_t> silence(256 * 2, 0);
    for (int i = 0; i < 4; ++i) CHECK_EQ(ao::sceAudioOutOutput(h, silence.data()), PS4_OK);
    CHECK_EQ(ao::sceAudioOutOutput(h, nullptr), PS4_OK);
    CHECK(ao::played_frames(h) >= 3u * 256u);
    CHECK_EQ(ao::sceAudioOutClose(h), PS4_OK);
    set_headless(true);
}

int main() { return tf::run_all(); }
