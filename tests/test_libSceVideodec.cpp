// Tests for libSceVideodec (AGENTS.md §4): native API ps4::libSceVideodec::* and its host
// backend. The H.264 test stream is made here with Windows' own encoder from synthetic frames.

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "ps4/libSceVideodec.h"
#include "ps4/videodec_backend.h"
#include "test_framework.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
// windows.h first
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wmcodecdsp.h>
#endif

namespace vd = ps4::libSceVideodec;

namespace {

vd::ConfigInfo title_config() {
    vd::ConfigInfo c{};
    c.this_size = sizeof c;
    c.codec_type = vd::kCodecH264;
    c.profile = 100;
    c.max_level = 42;
    c.max_frame_width = 1920;
    c.max_frame_height = 1088;
    c.max_dpb_frame_count = -1;
    return c;
}

#if defined(_WIN32)
constexpr int kW = 320, kH = 256, kFrames = 6;

/// A moving gradient in NV12.
std::vector<uint8_t> frame_pixels(int n) {
    std::vector<uint8_t> f(static_cast<size_t>(kW * kH * 3 / 2));
    for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) f[static_cast<size_t>(y * kW + x)] = static_cast<uint8_t>((x + y + n * 8) & 0xFF);
    }
    std::memset(f.data() + kW * kH, 128, static_cast<size_t>(kW * kH / 2));
    return f;
}

void ok(HRESULT hr, const char* what) {
    if (FAILED(hr)) throw std::runtime_error(std::string("test encoder: ") + what);
}

/// Encodes kFrames synthetic frames with Windows' H.264 encoder: one Annex B unit per output.
std::vector<std::vector<uint8_t>> encode_stream() {
    ok(CoInitializeEx(nullptr, COINIT_MULTITHREADED) == RPC_E_CHANGED_MODE ? S_OK : S_OK, "CoInitializeEx");
    ok(MFStartup(MF_VERSION, MFSTARTUP_LITE), "MFStartup");
    IMFTransform* enc = nullptr;
    ok(CoCreateInstance(CLSID_CMSH264EncoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_IMFTransform,
                        reinterpret_cast<void**>(&enc)),
       "creating the encoder");
    IMFMediaType* out = nullptr;
    ok(MFCreateMediaType(&out), "MFCreateMediaType");
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    out->SetUINT32(MF_MT_AVG_BITRATE, 2000000);
    out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(out, MF_MT_FRAME_SIZE, kW, kH);
    MFSetAttributeRatio(out, MF_MT_FRAME_RATE, 30, 1);
    MFSetAttributeRatio(out, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    ok(enc->SetOutputType(0, out, 0), "SetOutputType");
    IMFMediaType* in = nullptr;
    ok(MFCreateMediaType(&in), "MFCreateMediaType");
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(in, MF_MT_FRAME_SIZE, kW, kH);
    MFSetAttributeRatio(in, MF_MT_FRAME_RATE, 30, 1);
    MFSetAttributeRatio(in, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    ok(enc->SetInputType(0, in, 0), "SetInputType");
    enc->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);

    std::vector<std::vector<uint8_t>> units;
    auto drain = [&] {
        for (;;) {
            MFT_OUTPUT_STREAM_INFO info{};
            enc->GetOutputStreamInfo(0, &info);
            IMFSample* s = nullptr;
            IMFMediaBuffer* b = nullptr;
            MFCreateSample(&s);
            MFCreateMemoryBuffer(info.cbSize > 0 ? info.cbSize : kW * kH * 2, &b);
            s->AddBuffer(b);
            MFT_OUTPUT_DATA_BUFFER data{};
            data.pSample = s;
            DWORD status = 0;
            const HRESULT hr = enc->ProcessOutput(0, 1, &data, &status);
            if (data.pEvents != nullptr) data.pEvents->Release();
            if (SUCCEEDED(hr)) {
                BYTE* p = nullptr;
                DWORD len = 0;
                b->Lock(&p, nullptr, &len);
                units.emplace_back(p, p + len);
                b->Unlock();
            }
            b->Release();
            s->Release();
            if (FAILED(hr)) return;
        }
    };
    for (int i = 0; i < kFrames; ++i) {
        const std::vector<uint8_t> px = frame_pixels(i);
        IMFSample* s = nullptr;
        IMFMediaBuffer* b = nullptr;
        MFCreateSample(&s);
        MFCreateMemoryBuffer(static_cast<DWORD>(px.size()), &b);
        BYTE* p = nullptr;
        b->Lock(&p, nullptr, nullptr);
        std::memcpy(p, px.data(), px.size());
        b->Unlock();
        b->SetCurrentLength(static_cast<DWORD>(px.size()));
        s->AddBuffer(b);
        s->SetSampleTime(i * 333333LL);
        s->SetSampleDuration(333333LL);
        ok(enc->ProcessInput(0, s, 0), "ProcessInput");
        b->Release();
        s->Release();
        drain();
    }
    enc->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    drain();
    in->Release();
    out->Release();
    enc->Release();
    return units;
}
#endif

}  // namespace

TEST_CASE(query_create_and_delete_a_decoder) {
    const vd::ConfigInfo config = title_config();
    vd::ResourceInfo res{};
    res.this_size = sizeof res;
    CHECK_EQ(vd::sceVideodecQueryResourceInfo(&config, &res), PS4_OK);  // sceVideodecQueryResourceInfo
    CHECK(res.cpu_memory_size > 0);
    CHECK(res.cpu_gpu_memory_size > 0);
    CHECK(res.max_frame_buffer_size >= uint64_t{1920} * 1088 * 3 / 2);
    CHECK_EQ(res.frame_buffer_alignment, 256u);
    std::vector<uint8_t> cpu(res.cpu_memory_size), gpu(res.cpu_gpu_memory_size);
    res.cpu_memory = cpu.data();
    res.cpu_gpu_memory = gpu.data();
    vd::Ctrl ctrl{};
    ctrl.this_size = sizeof ctrl;
    CHECK_EQ(vd::sceVideodecCreateDecoder(&config, &res, &ctrl), PS4_OK);  // sceVideodecCreateDecoder
    CHECK(ctrl.handle != 0);
    CHECK_EQ(vd::decoder_backend(ctrl.handle), std::string("Media Foundation"));
    CHECK_EQ(vd::sceVideodecDeleteDecoder(&ctrl), PS4_OK);  // sceVideodecDeleteDecoder
    CHECK_THROWS_WITH(vd::sceVideodecDeleteDecoder(&ctrl), "does not exist");

    vd::ConfigInfo bad = config;
    bad.codec_type = 1;
    CHECK_THROWS_WITH(vd::sceVideodecQueryResourceInfo(&bad, &res), "not modelled");
    bad = config;
    bad.this_size = 32;
    CHECK_THROWS_WITH(vd::sceVideodecQueryResourceInfo(&bad, &res), "config size");
    res.cpu_memory = nullptr;
    CHECK_THROWS_WITH(vd::sceVideodecCreateDecoder(&config, &res, &ctrl), "did not allocate");
}

#if defined(_WIN32)
TEST_CASE(media_foundation_backend_decodes_h264) {
    const auto units = encode_stream();
    CHECK(!units.empty());
    auto backend = ps4::videodec::make_backend(1920, 1088);
    std::vector<ps4::videodec::Frame> frames;
    int64_t pts = 0;
    for (const auto& u : units) backend->decode(u.data(), u.size(), pts++ * 333333LL, frames);
    backend->flush(frames);
    CHECK_EQ(static_cast<int>(frames.size()), kFrames);
    for (size_t i = 0; i < frames.size(); ++i) {
        const auto& f = frames[i];
        CHECK_EQ(f.width, kW);
        CHECK(f.height >= kH);  // decoders may pad to a macroblock multiple
        const std::vector<uint8_t> want = frame_pixels(static_cast<int>(i));
        double error = 0;
        for (int y = 0; y < kH; ++y) {
            for (int x = 0; x < kW; ++x) {
                error += std::abs(int{f.nv12[static_cast<size_t>(y * f.pitch + x)]} - int{want[static_cast<size_t>(y * kW + x)]});
            }
        }
        CHECK(error / (kW * kH) < 6.0);  // lossy, but the picture is the one encoded
    }
}
#endif

int main() { return tf::run_all(); }
