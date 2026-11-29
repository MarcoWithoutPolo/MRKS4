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

/// A moving gradient in NV12, of one colour (chroma `u`, `v`).
std::vector<uint8_t> frame_pixels(int n, int w = kW, int h = kH, uint8_t u = 128, uint8_t v = 128) {
    std::vector<uint8_t> f(static_cast<size_t>(w * h * 3 / 2));
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) f[static_cast<size_t>(y * w + x)] = static_cast<uint8_t>((x + y + n * 8) & 0xFF);
    }
    for (size_t i = static_cast<size_t>(w * h); i < f.size(); i += 2) {
        f[i] = u;
        f[i + 1] = v;
    }
    return f;
}

void ok(HRESULT hr, const char* what) {
    if (FAILED(hr)) throw std::runtime_error(std::string("test encoder: ") + what);
}

/// Presentation time of each encoded unit (the encoder may reorder frames: B-frames).
std::vector<int64_t> g_unit_times;

/// Encodes kFrames synthetic frames with Windows' H.264 encoder: one Annex B unit per output,
/// in decode order; their presentation times go to g_unit_times.
std::vector<std::vector<uint8_t>> encode_stream(int kW = ::kW, int kH = ::kH, uint8_t u = 128, uint8_t v = 128) {
    g_unit_times.clear();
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
                LONGLONG t = 0;
                s->GetSampleTime(&t);
                g_unit_times.push_back(t);
            }
            b->Release();
            s->Release();
            if (FAILED(hr)) return;
        }
    };
    for (int i = 0; i < kFrames; ++i) {
        const std::vector<uint8_t> px = frame_pixels(i, kW, kH, u, v);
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

TEST_CASE(crop_nv12_keeps_only_the_picture) {
    // A 6-byte-pitch surface of 6 rows (luma 0x10 + row, chroma 0x80 + row); the picture is
    // 4 x 4 at (2, 0), as a decoder pads 4 rows to 6.
    std::vector<uint8_t> s(6 * 6 * 3 / 2);
    for (int r = 0; r < 6; ++r) std::memset(s.data() + r * 6, 0x10 + r, 6);
    for (int r = 0; r < 3; ++r) std::memset(s.data() + 36 + r * 6, 0x80 + r, 6);
    const std::vector<uint8_t> c = ps4::videodec::crop_nv12(s.data(), s.size(), 6, 6, 2, 0, 4, 4);  // crop_nv12
    CHECK_EQ(c.size(), std::size_t{6 * 4 * 3 / 2});
    CHECK_EQ(int{c[0 * 6 + 0]}, 0x10);
    CHECK_EQ(int{c[3 * 6 + 3]}, 0x13);
    CHECK_EQ(int{c[24 + 0]}, 0x80);  // chroma right after the 4 picture rows, not the 6 surface rows
    CHECK_EQ(int{c[24 + 6 + 3]}, 0x81);
    // 4 rows from row 2: luma rows 2-5, chroma rows 1-2.
    const std::vector<uint8_t> d = ps4::videodec::crop_nv12(s.data(), s.size(), 6, 6, 0, 2, 6, 4);
    CHECK_EQ(int{d[0]}, 0x12);
    CHECK_EQ(int{d[24]}, 0x81);
    CHECK_THROWS_WITH(ps4::videodec::crop_nv12(s.data(), s.size(), 6, 6, 0, 4, 6, 4), "not inside");
    CHECK_THROWS_WITH(ps4::videodec::crop_nv12(s.data(), 10, 6, 6, 0, 0, 6, 4), "not inside");
}

#if defined(_WIN32)
TEST_CASE(pictures_padded_to_macroblocks_come_out_cropped) {
    // 200 rows decode as 208 (whole macroblocks): the title gets the 200 picture rows and the
    // chroma of those right after them - no padding rows, which show as a green band.
    constexpr int w = 320, h = 200;
    const auto units = encode_stream(w, h, 90, 200);
    auto backend = ps4::videodec::make_backend(1920, 1088);
    std::vector<ps4::videodec::Frame> frames;
    int64_t pts = 0;
    for (const auto& u : units) backend->decode(u.data(), u.size(), pts++ * 333333LL, frames);
    backend->flush(frames);
    CHECK_EQ(static_cast<int>(frames.size()), kFrames);
    for (size_t i = 0; i < frames.size(); ++i) {
        const auto& f = frames[i];
        CHECK_EQ(f.width, w);
        CHECK_EQ(f.height, h);
        CHECK_EQ(f.nv12.size(), static_cast<size_t>(f.pitch) * h * 3 / 2);
        // The last picture row is picture (the gradient as encoded), and so is the last chroma
        // row (the colour encoded, not the padding's zeros).
        const std::vector<uint8_t> want = frame_pixels(static_cast<int>(i), w, h, 90, 200);
        double luma_error = 0, chroma_error = 0;
        for (int x = 8; x < w - 8; ++x) {  // (away from the gradient's wrap to 0)
            const int expect = want[static_cast<size_t>((h - 1) * w + x)];
            if (expect < 16 || expect > 240) continue;
            luma_error += std::abs(int{f.nv12[static_cast<size_t>((h - 1) * f.pitch + x)]} - expect);
        }
        const size_t last_chroma = static_cast<size_t>(f.pitch) * h + static_cast<size_t>(h / 2 - 1) * f.pitch;
        for (int x = 0; x < w; x += 2) {
            chroma_error += std::abs(int{f.nv12[last_chroma + x]} - 90) + std::abs(int{f.nv12[last_chroma + x + 1]} - 200);
        }
        CHECK(luma_error / w < 10.0);
        CHECK(chroma_error / w < 10.0);
    }
}

TEST_CASE(decode_and_flush_through_the_title_api) {
    const auto units = encode_stream();
    const vd::ConfigInfo config = title_config();
    vd::ResourceInfo res{};
    res.this_size = sizeof res;
    CHECK_EQ(vd::sceVideodecQueryResourceInfo(&config, &res), PS4_OK);
    std::vector<uint8_t> cpu(res.cpu_memory_size), gpu(res.cpu_gpu_memory_size);
    res.cpu_memory = cpu.data();
    res.cpu_gpu_memory = gpu.data();
    vd::Ctrl ctrl{};
    ctrl.this_size = sizeof ctrl;
    CHECK_EQ(vd::sceVideodecCreateDecoder(&config, &res, &ctrl), PS4_OK);
    CHECK_EQ(vd::sceVideodecReset(&ctrl), PS4_OK);  // sceVideodecReset: what the title does next

    std::vector<uint8_t> pixels(res.max_frame_buffer_size);
    vd::FrameBuffer fb{sizeof(vd::FrameBuffer), pixels.data(), pixels.size()};
    vd::PictureInfo pic{};
    pic.this_size = sizeof pic;
    std::vector<uint64_t> shown;
    for (size_t i = 0; i < units.size(); ++i) {
        const auto pts = static_cast<uint64_t>(g_unit_times[i]);  // 100 ns units, 333333 per frame
        vd::InputData in{sizeof(vd::InputData), units[i].data(), units[i].size(), pts, pts, 0xA000u + pts / 333333u};
        CHECK_EQ(vd::sceVideodecDecode(&ctrl, &in, &fb, &pic), PS4_OK);  // sceVideodecDecode
        if (pic.is_valid) shown.push_back(pic.pts);
    }
    for (;;) {
        CHECK_EQ(vd::sceVideodecFlush(&ctrl, &fb, &pic), PS4_OK);  // sceVideodecFlush
        if (!pic.is_valid) break;
        shown.push_back(pic.pts);
        CHECK_EQ(pic.frame_width, static_cast<uint32_t>(kW));
        CHECK(pic.frame_pitch >= pic.frame_width);
        CHECK_EQ(pic.attached_data, 0xA000u + pic.pts / 333333u);
    }
    CHECK_EQ(static_cast<int>(shown.size()), kFrames);  // every picture, in presentation order
    for (size_t i = 1; i < shown.size(); ++i) {
        CHECK_EQ(shown[i] / 333333u, shown[0] / 333333u + i);  // consecutive, in display order
    }
    const std::vector<uint8_t> want = frame_pixels(kFrames - 1);  // the last picture is in the buffer
    double error = 0;
    for (int x = 0; x < kW; ++x) error += std::abs(int{pixels[static_cast<size_t>(10 * pic.frame_pitch + x)]} * 0 +
                                                   int{pixels[static_cast<size_t>(x)]} - int{want[static_cast<size_t>(x)]});
    CHECK(error / kW < 8.0);
    vd::FrameBuffer small{sizeof(vd::FrameBuffer), pixels.data(), 16};
    vd::InputData again{sizeof(vd::InputData), units[0].data(), units[0].size(), 0, 0, 0};
    CHECK_EQ(vd::sceVideodecReset(&ctrl), PS4_OK);
    bool threw = false;
    for (size_t i = 0; i < units.size() && !threw; ++i) {
        again.au_data = units[i].data();
        again.au_size = units[i].size();
        try {
            vd::sceVideodecDecode(&ctrl, &again, &small, &pic);
        } catch (const std::exception& e) {
            threw = std::string(e.what()).find("frame buffer has 16") != std::string::npos;
        }
    }
    if (!threw) {
        try {
            vd::sceVideodecFlush(&ctrl, &small, &pic);  // the pictures held back come out here
        } catch (const std::exception& e) {
            threw = std::string(e.what()).find("frame buffer has 16") != std::string::npos;
        }
    }
    CHECK(threw);  // a picture that does not fit fails loudly
    CHECK_EQ(vd::sceVideodecDeleteDecoder(&ctrl), PS4_OK);
}
#endif

int main() { return tf::run_all(); }
