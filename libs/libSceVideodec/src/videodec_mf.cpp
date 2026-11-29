// H.264 decoding with Windows Media Foundation's built-in decoder (an operating-system
// component: nothing is shipped or copied). Input is an Annex B byte stream, one access unit
// per call; output is NV12.

#include "ps4/videodec_backend.h"

#include <cstring>
#include <stdexcept>
#include <string>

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

namespace ps4::videodec {

std::vector<uint8_t> crop_nv12(const uint8_t* surface, size_t bytes, int pitch, int rows, int x, int y, int width, int height) {
    if (pitch <= 0 || rows <= 0 || x < 0 || y < 0 || width <= 0 || height <= 0 || x % 2 != 0 || y % 2 != 0 || height % 2 != 0 ||
        x + width > pitch || y + height > rows || bytes < static_cast<size_t>(pitch) * static_cast<size_t>(rows) * 3 / 2) {
        throw std::invalid_argument("crop_nv12: a " + std::to_string(width) + "x" + std::to_string(height) + " area at (" +
                                    std::to_string(x) + ", " + std::to_string(y) + ") is not inside a " + std::to_string(pitch) +
                                    "-byte by " + std::to_string(rows) + "-row NV12 surface of " + std::to_string(bytes) + " bytes");
    }
    const size_t p = static_cast<size_t>(pitch);
    std::vector<uint8_t> out(p * static_cast<size_t>(height) * 3 / 2, 0);
    for (int r = 0; r < height; ++r) {  // luma
        std::memcpy(out.data() + static_cast<size_t>(r) * p, surface + static_cast<size_t>(y + r) * p + static_cast<size_t>(x),
                    static_cast<size_t>(width));
    }
    const uint8_t* chroma = surface + p * static_cast<size_t>(rows);
    uint8_t* chroma_out = out.data() + p * static_cast<size_t>(height);
    for (int r = 0; r < height / 2; ++r) {  // interleaved U V, half the rows
        std::memcpy(chroma_out + static_cast<size_t>(r) * p, chroma + static_cast<size_t>(y / 2 + r) * p + static_cast<size_t>(x),
                    static_cast<size_t>(width));
    }
    return out;
}

#if defined(_WIN32)
namespace {

void check(HRESULT hr, const char* what) {
    if (FAILED(hr)) {
        char buf[128];
        std::snprintf(buf, sizeof buf, "Media Foundation H.264 decoder: %s failed (HRESULT 0x%08lx)", what,
                      static_cast<unsigned long>(hr));
        throw std::runtime_error(buf);
    }
}

template <typename T>
struct Com {
    T* p = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() { reset(); }
    void reset() {
        if (p != nullptr) p->Release();
        p = nullptr;
    }
    T** out() {
        reset();
        return &p;
    }
    T* operator->() const { return p; }
};

/// COM and Media Foundation for the calling thread (decoder calls come from title threads).
void start_media_foundation() {
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(co) && co != RPC_E_CHANGED_MODE) check(co, "CoInitializeEx");
    static const HRESULT started = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    check(started, "MFStartup");
}

class MediaFoundationBackend final : public Backend {
public:
    MediaFoundationBackend(int max_width, int max_height) : max_width_(max_width), max_height_(max_height) {
        start_media_foundation();
        check(CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_IMFTransform,
                               reinterpret_cast<void**>(mft_.out())),
              "creating the decoder");
        Com<IMFMediaType> in;
        check(MFCreateMediaType(in.out()), "MFCreateMediaType");
        check(in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "input major type");
        check(in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264), "input subtype");
        check(MFSetAttributeSize(in.p, MF_MT_FRAME_SIZE, static_cast<UINT32>(max_width_), static_cast<UINT32>(max_height_)),
              "input frame size");
        check(mft_->SetInputType(0, in.p, 0), "SetInputType");
        choose_nv12_output();
        check(mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0), "begin streaming");
    }

    std::string name() const override { return "Media Foundation"; }

    void decode(const uint8_t* data, size_t size, int64_t pts, std::vector<Frame>& out) override {
        start_media_foundation();
        Com<IMFSample> sample;
        Com<IMFMediaBuffer> buffer;
        check(MFCreateSample(sample.out()), "MFCreateSample");
        check(MFCreateMemoryBuffer(static_cast<DWORD>(size), buffer.out()), "MFCreateMemoryBuffer");
        BYTE* bytes = nullptr;
        check(buffer->Lock(&bytes, nullptr, nullptr), "locking the input");
        std::memcpy(bytes, data, size);
        buffer->Unlock();
        check(buffer->SetCurrentLength(static_cast<DWORD>(size)), "input length");
        check(sample->AddBuffer(buffer.p), "AddBuffer");
        check(sample->SetSampleTime(pts), "SetSampleTime");
        for (;;) {
            const HRESULT hr = mft_->ProcessInput(0, sample.p, 0);
            if (hr == MF_E_NOTACCEPTING) {
                drain(out);  // output is waiting: take it, then the input fits
                continue;
            }
            check(hr, "ProcessInput");
            break;
        }
        drain(out);
    }

    void flush(std::vector<Frame>& out) override {
        start_media_foundation();
        check(mft_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0), "drain");
        drain(out);
    }

    void reset() override {
        start_media_foundation();
        check(mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0), "flush");
    }

private:
    void choose_nv12_output() {
        for (DWORD i = 0;; ++i) {
            Com<IMFMediaType> type;
            const HRESULT hr = mft_->GetOutputAvailableType(0, i, type.out());
            if (hr == MF_E_NO_MORE_TYPES) throw std::runtime_error("Media Foundation H.264 decoder: no NV12 output");
            check(hr, "GetOutputAvailableType");
            GUID subtype{};
            if (SUCCEEDED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) && subtype == MFVideoFormat_NV12) {
                check(mft_->SetOutputType(0, type.p, 0), "SetOutputType");
                UINT32 w = 0, h = 0;
                MFGetAttributeSize(type.p, MF_MT_FRAME_SIZE, &w, &h);
                width_ = static_cast<int>(w);
                height_ = static_cast<int>(h);
                UINT32 stride = 0;
                pitch_ = SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)) ? static_cast<int>(stride) : width_;
                // The picture within the decoded surface: the surface is whole macroblocks
                // (1080 rows decode as 1088), the stream's cropping says which part is picture.
                area_x_ = area_y_ = 0;
                area_w_ = width_;
                area_h_ = height_;
                MFVideoArea area{};
                UINT32 got = 0;
                if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof area, &got)) &&
                    got == sizeof area && area.Area.cx > 0 && area.Area.cy > 0 && area.OffsetX.value >= 0 && area.OffsetY.value >= 0 &&
                    area.OffsetX.value + area.Area.cx <= width_ && area.OffsetY.value + area.Area.cy <= height_) {
                    area_x_ = area.OffsetX.value & ~1;
                    area_y_ = area.OffsetY.value & ~1;
                    area_w_ = static_cast<int>(area.Area.cx);
                    area_h_ = static_cast<int>(area.Area.cy) & ~1;
                }
                return;
            }
        }
    }

    void drain(std::vector<Frame>& out) {
        for (;;) {
            MFT_OUTPUT_STREAM_INFO info{};
            check(mft_->GetOutputStreamInfo(0, &info), "GetOutputStreamInfo");
            Com<IMFSample> sample;
            Com<IMFMediaBuffer> buffer;
            const bool provide = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                                                  MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) == 0;
            if (provide) {
                check(MFCreateSample(sample.out()), "MFCreateSample");
                check(MFCreateMemoryBuffer(info.cbSize, buffer.out()), "MFCreateMemoryBuffer");
                check(sample->AddBuffer(buffer.p), "AddBuffer");
            }
            MFT_OUTPUT_DATA_BUFFER data{};
            data.pSample = sample.p;
            DWORD status = 0;
            const HRESULT hr = mft_->ProcessOutput(0, 1, &data, &status);
            if (data.pEvents != nullptr) data.pEvents->Release();
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return;
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                choose_nv12_output();  // the stream told the decoder its real size
                continue;
            }
            check(hr, "ProcessOutput");
            IMFSample* produced = data.pSample;
            Frame f;
            f.width = area_w_;
            f.height = area_h_;
            f.pitch = pitch_;
            LONGLONG time = 0;
            produced->GetSampleTime(&time);
            f.pts = time;
            Com<IMFMediaBuffer> contiguous;
            check(produced->ConvertToContiguousBuffer(contiguous.out()), "ConvertToContiguousBuffer");
            BYTE* bytes = nullptr;
            DWORD length = 0;
            check(contiguous->Lock(&bytes, nullptr, &length), "locking the output");
            if (area_x_ == 0 && area_y_ == 0 && area_w_ == width_ && area_h_ == height_) {
                f.nv12.assign(bytes, bytes + length);
            } else {
                try {  // only the picture: no padding rows (shown, they are a green band)
                    f.nv12 = crop_nv12(bytes, length, pitch_, height_, area_x_, area_y_, area_w_, area_h_);
                } catch (...) {
                    contiguous->Unlock();
                    throw;
                }
            }
            contiguous->Unlock();
            if (!provide) produced->Release();  // the decoder allocated it
            out.push_back(std::move(f));
        }
    }

    int max_width_, max_height_;
    int width_ = 0, height_ = 0, pitch_ = 0;  // the decoded surface
    int area_x_ = 0, area_y_ = 0, area_w_ = 0, area_h_ = 0;  // the picture in it
    Com<IMFTransform> mft_;
};

}  // namespace

std::unique_ptr<Backend> make_backend(int max_width, int max_height) {
    return std::make_unique<MediaFoundationBackend>(max_width, max_height);
}
#else
std::unique_ptr<Backend> make_backend(int, int) {
    throw std::runtime_error("H.264 decoding: no backend on this platform yet (Media Foundation is Windows-only)");
}
#endif

}  // namespace ps4::videodec
