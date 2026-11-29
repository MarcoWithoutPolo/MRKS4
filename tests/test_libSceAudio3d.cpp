// Tests for libSceAudio3d (AGENTS.md §4): native API ps4::libSceAudio3d::* and its NID table.
//
// Ports run headless (PS4RL_HEADLESS=1: libSceAudioOut's clock consumes audio at 48 kHz).
// The calls mirror God of War's (Wwise's Audio3d sink): see the header for what that implies.

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "ps4/libSceAudio3d.h"
#include "ps4/libSceAudioOut.h"
#include "test_framework.hpp"

namespace a3 = ps4::libSceAudio3d;
namespace ao = ps4::libSceAudioOut;

namespace {

constexpr uint32_t kG = 256;  // granularity used by the tests (God of War: 512)

a3::OpenParameters params(uint32_t granularity = kG, uint32_t max_objects = 4, uint32_t depth = 4) {
    a3::OpenParameters p{};
    p.size_this = sizeof p;
    p.granularity = granularity;
    p.rate = 0;
    p.max_objects = max_objects;
    p.queue_depth = depth;
    p.buffer_mode = a3::kBufferModeAdvanceAndPush;
    p.num_beds = 2;
    return p;
}

uint32_t open_port(uint32_t max_objects = 4, uint32_t depth = 4) {
    const a3::OpenParameters p = params(kG, max_objects, depth);
    uint32_t id = a3::kInvalidId;
    CHECK_EQ(a3::sceAudio3dPortOpen(ao::kUserIdSystem, &p, &id), PS4_OK);
    return id;
}

bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

float sample(const std::vector<float>& frame, uint32_t s, uint32_t channel) {
    return frame[static_cast<std::size_t>(s) * a3::kFrameChannels + channel];
}

a3::AttributeRecord rec(uint32_t id, const void* value, uint64_t size) { return {id, 0, value, size}; }

float power_of(const float* g) {
    float p = 0;
    for (uint32_t c = 0; c < a3::kFrameChannels; ++c) p += g[c] * g[c];
    return p;
}

}  // namespace

TEST_CASE(sceAudio3dInitialize_starts_the_library_and_libSceAudioOut) {
#if defined(_WIN32)
    _putenv_s("PS4RL_HEADLESS", "1");
#else
    setenv("PS4RL_HEADLESS", "1", 1);
#endif
    const a3::OpenParameters p = params();
    uint32_t id = 77;
    CHECK_EQ(a3::sceAudio3dPortOpen(ao::kUserIdSystem, &p, &id), a3::kErrorNotReady);
    CHECK_EQ(id, 77u);
    CHECK_EQ(a3::sceAudio3dTerminate(), a3::kErrorNotReady);  // sceAudio3dTerminate
    CHECK_EQ(a3::sceAudio3dInitialize(1), a3::kErrorInvalidParameter);
    CHECK(!a3::is_initialized());
    CHECK_EQ(a3::sceAudio3dInitialize(0), PS4_OK);  // sceAudio3dInitialize
    CHECK(a3::is_initialized());
    CHECK(ao::is_initialized());
    // God of War accepts 0x8026000E: libSceAudioOut was started already.
    CHECK_EQ(a3::sceAudio3dInitialize(0), ao::kErrorAlreadyInit);
    CHECK(a3::is_initialized());
}

TEST_CASE(sceAudio3dPortOpen_validates_the_parameter_block) {
    a3::OpenParameters p = params();
    uint32_t id = 77;
    CHECK_EQ(a3::sceAudio3dPortOpen(ao::kUserIdSystem, nullptr, &id), a3::kErrorInvalidParameter);
    CHECK_EQ(a3::sceAudio3dPortOpen(ao::kUserIdSystem, &p, nullptr), a3::kErrorInvalidParameter);
    p.granularity = 300;
    CHECK_EQ(a3::sceAudio3dPortOpen(ao::kUserIdSystem, &p, &id), a3::kErrorInvalidParameter);
    p = params();
    p.queue_depth = 0;
    CHECK_EQ(a3::sceAudio3dPortOpen(ao::kUserIdSystem, &p, &id), a3::kErrorInvalidParameter);
    CHECK_EQ(id, 77u);  // untouched on failure
    p = params();
    p.size_this = 0x20;
    CHECK_THROWS_WITH(a3::sceAudio3dPortOpen(ao::kUserIdSystem, &p, &id), "not modelled");
    p = params();
    p.buffer_mode = 1;
    CHECK_THROWS_WITH(a3::sceAudio3dPortOpen(ao::kUserIdSystem, &p, &id), "not modelled");
    p = params();
    p.rate = 1;
    CHECK_THROWS_WITH(a3::sceAudio3dPortOpen(ao::kUserIdSystem, &p, &id), "not modelled");

    const uint32_t port = open_port();  // sceAudio3dPortOpen
    CHECK(port != a3::kInvalidId);
    CHECK(a3::audioout_handle(port) > 0);
    CHECK_EQ(a3::sceAudio3dPortClose(port), PS4_OK);  // sceAudio3dPortClose
    CHECK_EQ(a3::sceAudio3dPortClose(port), a3::kErrorInvalidPort);
    CHECK_EQ(a3::audioout_handle(port), 0);
}

TEST_CASE(advance_fills_the_queue_up_to_its_depth) {
    const uint32_t port = open_port(4, 3);
    uint32_t level = 99, avail = 99;
    CHECK_EQ(a3::sceAudio3dPortGetQueueLevel(port, &level, &avail), PS4_OK);  // sceAudio3dPortGetQueueLevel
    CHECK_EQ(level, 0u);
    CHECK_EQ(avail, 3u);
    for (int i = 0; i < 3; ++i) CHECK_EQ(a3::sceAudio3dPortAdvance(port), PS4_OK);  // sceAudio3dPortAdvance
    CHECK_EQ(a3::sceAudio3dPortAdvance(port), a3::kErrorNotReady);  // full
    CHECK_EQ(a3::sceAudio3dPortGetQueueLevel(port, &level, nullptr), PS4_OK);
    CHECK_EQ(level, 3u);
    CHECK_EQ(a3::sceAudio3dPortGetQueueLevel(port, nullptr, &avail), PS4_OK);
    CHECK_EQ(avail, 0u);
    CHECK_EQ(a3::sceAudio3dPortGetQueueLevel(port, nullptr, nullptr), PS4_OK);
    CHECK_EQ(a3::sceAudio3dPortGetQueueLevel(port + 100, &level, &avail), a3::kErrorInvalidPort);
    CHECK_EQ(a3::sceAudio3dPortAdvance(port + 100), a3::kErrorInvalidPort);
    const std::vector<float> silent = a3::queued_frame(port, 0);
    CHECK_EQ(silent.size(), std::size_t{kG * a3::kFrameChannels});
    for (const float v : silent) CHECK_EQ(v, 0.0f);
    CHECK(a3::queued_frame(port, 3).empty());
    CHECK_EQ(a3::sceAudio3dPortClose(port), PS4_OK);
}

TEST_CASE(sceAudio3dBedWrite_mixes_interleaved_channels_into_the_frame) {
    const uint32_t port = open_port();
    std::vector<float> stereo(kG * 2);
    for (uint32_t s = 0; s < kG; ++s) {
        stereo[s * 2] = 0.5f;
        stereo[s * 2 + 1] = -0.25f;
    }
    std::vector<float> six(kG * 6, 0.0f);
    for (uint32_t s = 0; s < kG; ++s) six[s * 6 + a3::kLFE] = 0.125f;
    CHECK_EQ(a3::sceAudio3dBedWrite(port, 2, a3::kFormatFloat, stereo.data(), kG), PS4_OK);  // sceAudio3dBedWrite
    CHECK_EQ(a3::sceAudio3dBedWrite(port, 6, a3::kFormatFloat, six.data(), kG / 2), PS4_OK);  // two beds add up
    CHECK_EQ(a3::sceAudio3dBedWrite(port, 4, a3::kFormatFloat, stereo.data(), kG), a3::kErrorTooManyChannels);
    CHECK_EQ(a3::sceAudio3dBedWrite(port, 2, 0, stereo.data(), kG), a3::kErrorInvalidParameter);
    CHECK_EQ(a3::sceAudio3dBedWrite(port, 2, a3::kFormatFloat, nullptr, kG), a3::kErrorInvalidParameter);
    CHECK_EQ(a3::sceAudio3dBedWrite(port, 2, a3::kFormatFloat, stereo.data(), kG + 1), a3::kErrorInvalidParameter);
    CHECK_EQ(a3::sceAudio3dBedWrite(port + 100, 2, a3::kFormatFloat, stereo.data(), kG), a3::kErrorInvalidPort);
    CHECK_EQ(a3::sceAudio3dPortAdvance(port), PS4_OK);
    CHECK_EQ(a3::sceAudio3dPortAdvance(port), PS4_OK);  // the bed is per frame
    const std::vector<float> f = a3::queued_frame(port, 0);
    CHECK_EQ(sample(f, 0, a3::kFL), 0.5f);
    CHECK_EQ(sample(f, kG - 1, a3::kFR), -0.25f);
    CHECK_EQ(sample(f, 0, a3::kLFE), 0.125f);
    CHECK_EQ(sample(f, kG - 1, a3::kLFE), 0.0f);  // the 6-channel bed covered half the frame
    CHECK_EQ(sample(f, 0, a3::kC), 0.0f);
    for (const float v : a3::queued_frame(port, 1)) CHECK_EQ(v, 0.0f);
    CHECK_EQ(a3::sceAudio3dPortClose(port), PS4_OK);
}

TEST_CASE(objects_are_reserved_up_to_the_port_limit) {
    const uint32_t port = open_port(2);
    uint32_t a = a3::kInvalidId, b = a3::kInvalidId, c = 55;
    CHECK_EQ(a3::sceAudio3dObjectReserve(port, &a), PS4_OK);  // sceAudio3dObjectReserve
    CHECK_EQ(a3::sceAudio3dObjectReserve(port, &b), PS4_OK);
    CHECK(a != a3::kInvalidId && b != a3::kInvalidId && a != b);
    CHECK_EQ(a3::sceAudio3dObjectReserve(port, &c), a3::kErrorOutOfResources);
    CHECK_EQ(a3::sceAudio3dObjectReserve(port, nullptr), a3::kErrorInvalidParameter);
    CHECK_EQ(a3::sceAudio3dObjectReserve(port + 100, &c), a3::kErrorInvalidPort);
    CHECK_EQ(a3::sceAudio3dObjectUnreserve(port, a), PS4_OK);  // sceAudio3dObjectUnreserve
    CHECK_EQ(a3::sceAudio3dObjectUnreserve(port, a), a3::kErrorInvalidObject);
    CHECK_EQ(a3::sceAudio3dObjectUnreserve(port, a3::kInvalidId), a3::kErrorInvalidObject);
    CHECK_EQ(a3::sceAudio3dObjectReserve(port, &c), PS4_OK);  // room again
    CHECK_EQ(a3::sceAudio3dPortClose(port), PS4_OK);
}

TEST_CASE(sceAudio3dObjectSetAttributes_places_object_pcm_in_the_frame) {
    const uint32_t port = open_port();
    uint32_t front = 0, right = 0, left_pass = 0;
    CHECK_EQ(a3::sceAudio3dObjectReserve(port, &front), PS4_OK);
    CHECK_EQ(a3::sceAudio3dObjectReserve(port, &right), PS4_OK);
    CHECK_EQ(a3::sceAudio3dObjectReserve(port, &left_pass), PS4_OK);

    std::vector<float> mono(kG, 0.5f);
    const a3::Pcm pcm{a3::kFormatFloat, 0, mono.data(), kG, 0};
    const float ahead[3] = {0, 0, 2};
    const float to_the_right[3] = {3, 0, 0};
    const float half = 0.5f, spread = 0.0f;
    const int32_t priority = 50;
    // God of War's full object update: PCM, priority, position, spread, gain.
    const a3::AttributeRecord full[] = {rec(a3::kAttrPcm, &pcm, sizeof pcm), rec(a3::kAttrPriority, &priority, 4),
                                        rec(a3::kAttrPosition, ahead, 12), rec(a3::kAttrSpread, &spread, 4),
                                        rec(a3::kAttrGain, &half, 4)};
    CHECK_EQ(a3::sceAudio3dObjectSetAttributes(port, front, 5, full), PS4_OK);  // sceAudio3dObjectSetAttributes
    const a3::AttributeRecord r[] = {rec(a3::kAttrPcm, &pcm, sizeof pcm), rec(a3::kAttrPosition, to_the_right, 12)};
    CHECK_EQ(a3::sceAudio3dObjectSetAttributes(port, right, 2, r), PS4_OK);
    const uint32_t route_left = 1;  // God of War's first passthrough object
    const a3::AttributeRecord pass[] = {rec(a3::kAttrPassthrough, &route_left, 4), rec(a3::kAttrPcm, &pcm, sizeof pcm)};
    CHECK_EQ(a3::sceAudio3dObjectSetAttributes(port, left_pass, 2, pass), PS4_OK);
    std::fill(mono.begin(), mono.end(), 9.0f);  // the PCM was copied
    CHECK_EQ(a3::sceAudio3dPortAdvance(port), PS4_OK);

    const std::vector<float> f = a3::queued_frame(port, 0);
    CHECK(near(sample(f, 0, a3::kC), 0.25f));  // 0.5 * gain 0.5, straight ahead
    CHECK(near(sample(f, kG - 1, a3::kSR), 0.5f));  // 90 degrees right: the right surround
    CHECK(near(sample(f, 0, a3::kFL), 0.5f));  // passthrough: only the front left
    CHECK(near(sample(f, 0, a3::kFR), 0.0f));
    CHECK(near(sample(f, 0, a3::kLFE), 0.0f));
    CHECK(near(sample(f, 0, a3::kBL), 0.0f));

    // PCM is per frame; position and gain stay.
    CHECK_EQ(a3::sceAudio3dPortAdvance(port), PS4_OK);
    for (const float v : a3::queued_frame(port, 1)) CHECK_EQ(v, 0.0f);
    std::fill(mono.begin(), mono.end(), 1.0f);
    CHECK_EQ(a3::sceAudio3dObjectSetAttributes(port, front, 1, full), PS4_OK);
    CHECK_EQ(a3::sceAudio3dPortAdvance(port), PS4_OK);
    CHECK(near(sample(a3::queued_frame(port, 2), 0, a3::kC), 0.5f));

    // Errors.
    const a3::AttributeRecord short_position = rec(a3::kAttrPosition, ahead, 8);
    CHECK_EQ(a3::sceAudio3dObjectSetAttributes(port, front, 1, &short_position), a3::kErrorInvalidParameter);
    const float bad[3] = {NAN, 0, 0};
    const a3::AttributeRecord nan_position = rec(a3::kAttrPosition, bad, 12);
    CHECK_EQ(a3::sceAudio3dObjectSetAttributes(port, front, 1, &nan_position), a3::kErrorInvalidParameter);
    const a3::Pcm too_long{a3::kFormatFloat, 0, mono.data(), kG + 1, 0};
    const a3::AttributeRecord long_pcm = rec(a3::kAttrPcm, &too_long, sizeof too_long);
    CHECK_EQ(a3::sceAudio3dObjectSetAttributes(port, front, 1, &long_pcm), a3::kErrorInvalidParameter);
    const uint32_t channel16 = 16;
    const a3::AttributeRecord bad_ambi = rec(a3::kAttrAmbisonics, &channel16, 4);
    CHECK_EQ(a3::sceAudio3dObjectSetAttributes(port, front, 1, &bad_ambi), a3::kErrorInvalidParameter);
    CHECK_EQ(a3::sceAudio3dObjectSetAttributes(port, front, 1, nullptr), a3::kErrorInvalidParameter);
    CHECK_EQ(a3::sceAudio3dObjectSetAttributes(port, a3::kInvalidId, 1, full), a3::kErrorInvalidObject);
    CHECK_EQ(a3::sceAudio3dObjectSetAttributes(port + 100, front, 1, full), a3::kErrorInvalidPort);
    const uint32_t seven = 0;
    const a3::AttributeRecord unknown = rec(7, &seven, 4);
    CHECK_THROWS_WITH(a3::sceAudio3dObjectSetAttributes(port, front, 1, &unknown), "attribute 7 is not modelled");
    const uint32_t route4 = 4;
    const a3::AttributeRecord odd_route = rec(a3::kAttrPassthrough, &route4, 4);
    CHECK_THROWS_WITH(a3::sceAudio3dObjectSetAttributes(port, front, 1, &odd_route), "not modelled");
    const a3::Pcm s16{0, 0, mono.data(), kG, 0};
    const a3::AttributeRecord s16_pcm = rec(a3::kAttrPcm, &s16, sizeof s16);
    CHECK_THROWS_WITH(a3::sceAudio3dObjectSetAttributes(port, front, 1, &s16_pcm), "PCM format 0");
    CHECK_EQ(a3::sceAudio3dPortClose(port), PS4_OK);
}

TEST_CASE(positioned_objects_pan_with_constant_power) {
    float g[a3::kFrameChannels];
    const float ahead[3] = {0, 0, 1};
    a3::object_gains(ahead, 0, g);  // object_gains
    CHECK(near(g[a3::kC], 1.0f));
    CHECK(near(power_of(g), 1.0f));
    // -60 degrees: halfway between the front left (-30) and the left surround (-90).
    const float front_left[3] = {-std::sin(60.0f * 3.14159265f / 180), 0, std::cos(60.0f * 3.14159265f / 180)};
    a3::object_gains(front_left, 0, g);
    CHECK(near(g[a3::kFL], std::sqrt(0.5f)));
    CHECK(near(g[a3::kSL], std::sqrt(0.5f)));
    CHECK(near(power_of(g), 1.0f));
    const float behind[3] = {0, 0, -5};
    a3::object_gains(behind, 0, g);
    CHECK(near(g[a3::kBL], std::sqrt(0.5f)));
    CHECK(near(g[a3::kBR], std::sqrt(0.5f)));
    // Fully spread, overhead, or at the listener: every main speaker equally; never the LFE.
    const float overhead[3] = {0, 4, 0};
    const float here[3] = {0, 0, 0};
    for (int k = 0; k < 3; ++k) {
        if (k == 0) a3::object_gains(ahead, 2 * 3.14159265f, g);
        if (k == 1) a3::object_gains(overhead, 0, g);
        if (k == 2) a3::object_gains(here, 0, g);
        CHECK(near(g[a3::kFL], 1 / std::sqrt(7.0f)));
        CHECK(near(g[a3::kBR], 1 / std::sqrt(7.0f)));
        CHECK_EQ(g[a3::kLFE], 0.0f);
        CHECK(near(power_of(g), 1.0f));
    }
    // Half spread keeps the power and leans toward the direction.
    a3::object_gains(ahead, 3.14159265f, g);
    CHECK(near(power_of(g), 1.0f));
    CHECK(g[a3::kC] > g[a3::kFL] && g[a3::kFL] > 0);
}

TEST_CASE(ambisonic_objects_decode_first_order_fuma) {
    float w[a3::kFrameChannels], x[a3::kFrameChannels], y[a3::kFrameChannels], z[a3::kFrameChannels];
    a3::ambisonic_gains(0, w);  // ambisonic_gains
    a3::ambisonic_gains(1, x);
    a3::ambisonic_gains(2, y);
    a3::ambisonic_gains(3, z);
    CHECK(near(w[a3::kC], std::sqrt(2.0f) / 7) && near(w[a3::kBL], std::sqrt(2.0f) / 7));
    CHECK_EQ(w[a3::kLFE], 0.0f);
    CHECK(x[a3::kC] > 0 && x[a3::kBL] < 0 && near(x[a3::kSL], 0));
    CHECK(y[a3::kFL] > 0 && y[a3::kFR] < 0 && near(y[a3::kC], 0));
    for (uint32_t c = 0; c < a3::kFrameChannels; ++c) CHECK_EQ(z[c], 0.0f);
    float r[a3::kFrameChannels];
    a3::ambisonic_gains(4, r);  // second order: not decoded
    for (uint32_t c = 0; c < a3::kFrameChannels; ++c) CHECK_EQ(r[c], 0.0f);

    // A plane wave from the front (FuMa W = s / sqrt(2), X = s) through four objects, the way
    // God of War feeds its ambisonic bed: the front speaker gets (1 + 1) / 7, the back ones ~0.
    const uint32_t port = open_port(4);
    const float s = 0.7f;
    const float values[4] = {s / std::sqrt(2.0f), s, 0, 0};
    for (uint32_t ch = 0; ch < 4; ++ch) {
        uint32_t obj = 0;
        CHECK_EQ(a3::sceAudio3dObjectReserve(port, &obj), PS4_OK);
        std::vector<float> mono(kG, values[ch]);
        const a3::Pcm pcm{a3::kFormatFloat, 0, mono.data(), kG, 0};
        const a3::AttributeRecord attrs[] = {rec(a3::kAttrAmbisonics, &ch, 4), rec(a3::kAttrPcm, &pcm, sizeof pcm)};
        CHECK_EQ(a3::sceAudio3dObjectSetAttributes(port, obj, 2, attrs), PS4_OK);
    }
    CHECK_EQ(a3::sceAudio3dPortAdvance(port), PS4_OK);
    const std::vector<float> f = a3::queued_frame(port, 0);
    CHECK(near(sample(f, 0, a3::kC), s * 2 / 7));
    CHECK(near(sample(f, 0, a3::kFL), sample(f, 0, a3::kFR)));
    CHECK(sample(f, 0, a3::kBL) < 0.02f);
    CHECK_EQ(a3::sceAudio3dPortClose(port), PS4_OK);
}

TEST_CASE(sceAudio3dPortGetAttributesSupported_lists_what_is_rendered) {
    const uint32_t port = open_port();
    uint32_t n = 0;
    CHECK_EQ(a3::sceAudio3dPortGetAttributesSupported(port, nullptr, &n), PS4_OK);  // sceAudio3dPortGetAttributesSupported
    CHECK_EQ(n, 7u);
    std::vector<uint32_t> ids(n, 0);
    CHECK_EQ(a3::sceAudio3dPortGetAttributesSupported(port, ids.data(), &n), PS4_OK);
    CHECK_EQ(n, 7u);
    bool position = false;
    for (const uint32_t id : ids) position = position || id == a3::kAttrPosition;
    CHECK(position);  // God of War looks for the position attribute
    uint32_t two = 2;
    CHECK_EQ(a3::sceAudio3dPortGetAttributesSupported(port, ids.data(), &two), PS4_OK);
    CHECK_EQ(two, 2u);
    CHECK_EQ(a3::sceAudio3dPortGetAttributesSupported(port, ids.data(), nullptr), a3::kErrorInvalidParameter);
    CHECK_EQ(a3::sceAudio3dPortGetAttributesSupported(port + 100, nullptr, &n), a3::kErrorInvalidPort);
    CHECK_EQ(a3::sceAudio3dPortClose(port), PS4_OK);
}

TEST_CASE(sceAudio3dPortPush_plays_frames_at_the_real_rate) {
    const uint32_t port = open_port(4, 4);
    CHECK_EQ(a3::sceAudio3dPortPush(port, 1), PS4_OK);  // nothing queued: returns at once; sceAudio3dPortPush
    CHECK_THROWS_WITH(a3::sceAudio3dPortPush(port, 0), "blocking mode 0");
    CHECK_EQ(a3::sceAudio3dPortPush(port + 100, 1), a3::kErrorInvalidPort);
    // God of War's loop: prime the queue, then one Advance per Push.
    uint32_t avail = 0;
    CHECK_EQ(a3::sceAudio3dPortGetQueueLevel(port, nullptr, &avail), PS4_OK);
    for (uint32_t i = 0; i < avail; ++i) CHECK_EQ(a3::sceAudio3dPortAdvance(port), PS4_OK);
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 12; ++i) {
        CHECK_EQ(a3::sceAudio3dPortPush(port, 1), PS4_OK);
        CHECK_EQ(a3::sceAudio3dPortAdvance(port), PS4_OK);
    }
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    CHECK(ms >= 40);  // 12 frames of 256 samples are 64 ms; the 12th push returns once the 11th played
    CHECK(ao::played_frames(a3::audioout_handle(port)) >= 10u * kG);
    uint32_t level = 0;
    CHECK_EQ(a3::sceAudio3dPortGetQueueLevel(port, &level, nullptr), PS4_OK);
    CHECK_EQ(level, 4u);
    CHECK_EQ(a3::sceAudio3dPortClose(port), PS4_OK);
}

TEST_CASE(sceAudio3dAudioOutOpen_opens_plain_audio_out_ports) {
    const uint32_t port = open_port();
    CHECK_EQ(a3::sceAudio3dAudioOutOpen(port + 100, ao::kUserIdSystem, ao::kPortTypeMain, 0, 512, 48000,
                                        ao::kFormatFloat8chStd),
             a3::kErrorInvalidPort);
    // God of War's main output: 8 channels, float, its granularity.
    const int32_t h = a3::sceAudio3dAudioOutOpen(port, ao::kUserIdSystem, ao::kPortTypeMain, 0, 512, 48000,
                                                 ao::kFormatFloat8chStd);  // sceAudio3dAudioOutOpen
    CHECK(h > 0);
    ao::PortState st{};
    CHECK_EQ(ao::sceAudioOutGetPortState(h, &st), PS4_OK);  // a regular libSceAudioOut handle
    std::vector<float> buf(512 * 8, 0.0f);
    CHECK_EQ(a3::sceAudio3dAudioOutOutput(h, buf.data()), PS4_OK);  // sceAudio3dAudioOutOutput
    CHECK_EQ(a3::sceAudio3dAudioOutClose(h), PS4_OK);  // sceAudio3dAudioOutClose
    CHECK_EQ(a3::sceAudio3dAudioOutClose(h), ao::kErrorInvalidPort);
    CHECK_EQ(a3::sceAudio3dAudioOutOpen(port, ao::kUserIdSystem, ao::kPortTypeMain, 0, 500, 48000,
                                        ao::kFormatFloat8chStd),
             ao::kErrorInvalidSize);
    // Closing the Audio3d port closes what was opened through it.
    const int32_t h2 = a3::sceAudio3dAudioOutOpen(port, ao::kUserIdSystem, ao::kPortTypeMain, 0, 256, 48000,
                                                  ao::kFormatFloatStereo);
    CHECK(h2 > 0);
    CHECK_EQ(a3::sceAudio3dPortClose(port), PS4_OK);
    CHECK_EQ(ao::sceAudioOutClose(h2), ao::kErrorInvalidPort);
}

TEST_CASE(sceAudio3dTerminate_closes_every_port) {
    const uint32_t a = open_port();
    const uint32_t b = open_port();
    const int32_t ha = a3::audioout_handle(a);
    CHECK_EQ(a3::sceAudio3dTerminate(), PS4_OK);
    CHECK(!a3::is_initialized());
    CHECK_EQ(ao::sceAudioOutClose(ha), ao::kErrorInvalidPort);
    CHECK_EQ(a3::sceAudio3dPortAdvance(b), a3::kErrorNotReady);
    CHECK_EQ(a3::sceAudio3dPortClose(b), a3::kErrorNotReady);
    CHECK_EQ(a3::sceAudio3dInitialize(0), ao::kErrorAlreadyInit);  // libSceAudioOut stays started
    CHECK(a3::is_initialized());
    CHECK_EQ(a3::sceAudio3dPortClose(b), a3::kErrorInvalidPort);
    CHECK_EQ(a3::sceAudio3dTerminate(), PS4_OK);
}

TEST_CASE(audio3d_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceAudio3d_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{21});  // dynlib.xml + docs/nids_extra.csv lines for libSceAudio3d
    int implemented = 0;
    for (std::size_t i = 0; i < count; ++i) {
        CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
        if (table[i].implemented) ++implemented;
    }
    CHECK_EQ(implemented, 15);
}

int main() { return tf::run_all(); }
