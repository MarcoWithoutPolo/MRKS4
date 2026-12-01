// libSceAvPlayer's media back end on Windows: Media Foundation's source reader (an operating-
// system component) demuxes the movie and decodes H.264 to NV12 and AAC to 16-bit PCM.

#include "avplayer_media.h"

#include <cstring>
#include <stdexcept>
#include <string>

#if defined(_WIN32)
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0601
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0601  // MFCreateMFByteStreamOnStream (Windows 7)
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
// windows.h first
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propvarutil.h>
#include <shlwapi.h>
#if defined(__MINGW32__)
// mfplat exports it (Windows 7+); MinGW's mfidl.h does not declare it.
extern "C" HRESULT WINAPI MFCreateMFByteStreamOnStream(IStream* stream, IMFByteStream** byte_stream);
#endif
#endif

namespace ps4::avplayer {

#if defined(_WIN32)
namespace {

void check(HRESULT hr, const char* what) {
    if (FAILED(hr)) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "AvPlayer (Media Foundation): %s failed (HRESULT 0x%08lx)", what, static_cast<unsigned long>(hr));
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

/// COM and Media Foundation for the calling thread (the title's, and the player's worker).
void start_media_foundation() {
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(co) && co != RPC_E_CHANGED_MODE) check(co, "CoInitializeEx");
    static const HRESULT started = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    check(started, "MFStartup");
}

class MediaFoundationSource final : public Source {
public:
    explicit MediaFoundationSource(IMFSourceReader* reader) {
        reader_.p = reader;
        PROPVARIANT duration;
        PropVariantInit(&duration);
        uint64_t duration_ms = 0;
        if (SUCCEEDED(reader_->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &duration))) {
            duration_ms = duration.uhVal.QuadPart / 10000;
        }
        PropVariantClear(&duration);
        check(reader_->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE), "deselecting the streams");
        for (DWORD i = 0;; ++i) {
            Com<IMFMediaType> native;
            const HRESULT hr = reader_->GetNativeMediaType(i, 0, native.out());
            if (hr == MF_E_INVALIDSTREAMNUMBER) break;
            check(hr, "reading a stream's type");
            GUID major{};
            check(native->GetGUID(MF_MT_MAJOR_TYPE, &major), "a stream's major type");
            if (major != MFMediaType_Video && major != MFMediaType_Audio) continue;
            MediaStream s;
            s.video = major == MFMediaType_Video;
            s.duration_ms = duration_ms;
            Com<IMFMediaType> want;
            check(MFCreateMediaType(want.out()), "MFCreateMediaType");
            check(want->SetGUID(MF_MT_MAJOR_TYPE, major), "output major type");
            if (s.video) {
                check(want->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12), "output subtype");
            } else {
                check(want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM), "output subtype");
                check(want->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16), "output sample size");
            }
            check(reader_->SetCurrentMediaType(i, nullptr, want.p), s.video ? "choosing NV12 video" : "choosing 16-bit PCM audio");
            native_.push_back(i);
            streams_.push_back(s);
            describe(streams_.size() - 1);
        }
        if (streams_.empty()) throw std::runtime_error("AvPlayer: the movie has no video or audio stream");
        ended_.assign(streams_.size(), false);
        selected_.assign(streams_.size(), false);
    }

    const std::vector<MediaStream>& streams() const override { return streams_; }

    void select(uint32_t stream, bool on) override {
        check(reader_->SetStreamSelection(native_.at(stream), on ? TRUE : FALSE), "selecting a stream");
        selected_.at(stream) = on;
    }

    bool read(Sample* out) override {
        for (;;) {
            bool any = false;
            for (size_t i = 0; i < streams_.size(); ++i) any = any || (selected_[i] && !ended_[i]);
            if (!any) return false;
            DWORD index = 0, flags = 0;
            LONGLONG time = 0;
            Com<IMFSample> sample;
            check(reader_->ReadSample(MF_SOURCE_READER_ANY_STREAM, 0, &index, &flags, &time, sample.out()), "ReadSample");
            const uint32_t s = ours(index);
            if ((flags & MF_SOURCE_READERF_ERROR) != 0) throw std::runtime_error("AvPlayer: the movie's stream " + std::to_string(s) + " failed to decode");
            if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0) describe(s);
            if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) ended_.at(s) = true;
            if (sample.p == nullptr) continue;
            out->stream = s;
            out->time_ms = time > 0 ? static_cast<uint64_t>(time) / 10000 : 0;
            Com<IMFMediaBuffer> buffer;
            check(sample->ConvertToContiguousBuffer(buffer.out()), "ConvertToContiguousBuffer");
            if (streams_[s].video) {
                video_bytes(buffer.p, s, out);
            } else {
                BYTE* data = nullptr;
                DWORD length = 0;
                check(buffer->Lock(&data, nullptr, &length), "locking audio");
                out->bytes.assign(data, data + length);
                buffer->Unlock();
            }
            return true;
        }
    }

    void rewind() override {
        PROPVARIANT start;
        PropVariantInit(&start);
        start.vt = VT_I8;
        start.hVal.QuadPart = 0;
        check(reader_->SetCurrentPosition(GUID_NULL, start), "rewinding");
        ended_.assign(streams_.size(), false);
    }

private:
    uint32_t ours(DWORD native) const {
        for (size_t i = 0; i < native_.size(); ++i) {
            if (native_[i] == native) return static_cast<uint32_t>(i);
        }
        throw std::runtime_error("AvPlayer: a sample of an unlisted stream " + std::to_string(native));
    }

    // The decoded format of stream s (sizes may change once decoding starts).
    void describe(size_t s) {
        Com<IMFMediaType> type;
        check(reader_->GetCurrentMediaType(native_[s], type.out()), "GetCurrentMediaType");
        MediaStream& m = streams_[s];
        if (m.video) {
            UINT32 w = 0, h = 0;
            check(MFGetAttributeSize(type.p, MF_MT_FRAME_SIZE, &w, &h), "frame size");
            coded_width_ = w;
            coded_height_ = h;
            MFVideoArea area{};
            if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof area, nullptr)) &&
                area.Area.cx > 0 && area.Area.cy > 0 && static_cast<UINT32>(area.Area.cx) <= w && static_cast<UINT32>(area.Area.cy) <= h) {
                w = static_cast<UINT32>(area.Area.cx);
                h = static_cast<UINT32>(area.Area.cy);
            }
            m.width = w;
            m.height = h;
            UINT32 num = 0, den = 0;
            if (SUCCEEDED(MFGetAttributeRatio(type.p, MF_MT_FRAME_RATE, &num, &den)) && den != 0) m.frame_rate = (num + den / 2) / den;
            UINT32 par_n = 1, par_d = 1;
            if (FAILED(MFGetAttributeRatio(type.p, MF_MT_PIXEL_ASPECT_RATIO, &par_n, &par_d)) || par_d == 0) par_n = par_d = 1;
            m.aspect_ratio = h != 0 ? static_cast<float>(w) * par_n / (static_cast<float>(h) * par_d) : 0.0f;
            LONG stride = 0;
            default_stride_ = SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, reinterpret_cast<UINT32*>(&stride))) && stride > 0
                                  ? static_cast<uint32_t>(stride)
                                  : coded_width_;
        } else {
            m.channels = MFGetAttributeUINT32(type.p, MF_MT_AUDIO_NUM_CHANNELS, 0);
            m.sample_rate = MFGetAttributeUINT32(type.p, MF_MT_AUDIO_SAMPLES_PER_SECOND, 0);
            if (m.channels == 0 || m.sample_rate == 0) throw std::runtime_error("AvPlayer: the audio stream's format is unknown");
        }
    }

    void video_bytes(IMFMediaBuffer* buffer, uint32_t s, Sample* out) {
        out->rows = coded_height_;
        out->width = streams_[s].width;
        out->height = streams_[s].height;
        Com<IMF2DBuffer> two_d;
        if (SUCCEEDED(buffer->QueryInterface(IID_PPV_ARGS(two_d.out())))) {
            BYTE* scan0 = nullptr;
            LONG pitch = 0;
            check(two_d->Lock2D(&scan0, &pitch), "Lock2D");
            if (pitch <= 0) {
                two_d->Unlock2D();
                throw std::runtime_error("AvPlayer: a bottom-up NV12 frame");
            }
            out->pitch = static_cast<uint32_t>(pitch);
            out->bytes.assign(scan0, scan0 + static_cast<size_t>(pitch) * coded_height_ * 3 / 2);
            two_d->Unlock2D();
            return;
        }
        BYTE* data = nullptr;
        DWORD length = 0;
        check(buffer->Lock(&data, nullptr, &length), "locking video");
        out->pitch = default_stride_;
        const size_t need = static_cast<size_t>(default_stride_) * coded_height_ * 3 / 2;
        if (length < need) {
            buffer->Unlock();
            throw std::runtime_error("AvPlayer: a video frame of " + std::to_string(length) + " bytes, " + std::to_string(need) + " expected");
        }
        out->bytes.assign(data, data + need);
        buffer->Unlock();
    }

    Com<IMFSourceReader> reader_;
    std::vector<DWORD> native_;
    std::vector<MediaStream> streams_;
    std::vector<bool> ended_, selected_;
    uint32_t coded_width_ = 0, coded_height_ = 0, default_stride_ = 0;
};

}  // namespace

std::unique_ptr<Source> open_file(const std::filesystem::path& path) {
    start_media_foundation();
    if (!std::filesystem::exists(path)) throw std::runtime_error("AvPlayer: no movie at " + path.string());
    IMFSourceReader* reader = nullptr;
    check(MFCreateSourceReaderFromURL(path.wstring().c_str(), nullptr, &reader), "opening the movie");
    return std::make_unique<MediaFoundationSource>(reader);
}

std::unique_ptr<Source> open_memory(std::vector<uint8_t> bytes) {
    start_media_foundation();
    if (bytes.empty() || bytes.size() > 0xFFFFFFFFu) throw std::runtime_error("AvPlayer: a movie of " + std::to_string(bytes.size()) + " bytes");
    Com<IStream> stream;
    stream.p = SHCreateMemStream(bytes.data(), static_cast<UINT>(bytes.size()));
    if (stream.p == nullptr) throw std::runtime_error("AvPlayer: SHCreateMemStream failed");
    Com<IMFByteStream> byte_stream;
    check(MFCreateMFByteStreamOnStream(stream.p, byte_stream.out()), "MFCreateMFByteStreamOnStream");
    IMFSourceReader* reader = nullptr;
    check(MFCreateSourceReaderFromByteStream(byte_stream.p, nullptr, &reader), "opening the movie");
    return std::make_unique<MediaFoundationSource>(reader);
}

#else

std::unique_ptr<Source> open_file(const std::filesystem::path& path) {
    throw std::runtime_error("AvPlayer: movie playback needs a media back end this host lacks (" + path.string() + ")");
}
std::unique_ptr<Source> open_memory(std::vector<uint8_t>) {
    throw std::runtime_error("AvPlayer: movie playback needs a media back end this host lacks");
}

#endif

}  // namespace ps4::avplayer
