// libSceAjm: hand-written functions. Generated stubs live in libSceAjm_stubs.gen.cpp.

#include "ps4/libSceAjm.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "ps4/atrac9.h"

namespace {

struct Instance {
    uint32_t codec;
    uint64_t flags;
    std::shared_ptr<ps4::atrac9::Decoder> decoder;  // after a kControlInitialize job
    uint64_t gapless_total = 0;  // samples to output after a reset (0: not set)
    uint32_t skip_left = 0;      // samples still to drop at the start
    uint64_t emitted = 0;        // samples output since the reset
};

struct Context {
    std::set<uint32_t> codecs;
    std::map<uint32_t, Instance> instances;
    uint32_t next_instance = 1;
    std::set<uint32_t> batches;  // started, not waited for (they ran at start)
    uint32_t next_batch = 1;
};

/// Our job record (fits the room titles reserve: 0x40 control, 0x50 run).
struct Job {
    uint32_t magic;  // kControlMagic / kRunMagic
    uint32_t instance;
    uint64_t flags;
    const void* input;
    uint64_t input_size;
    void* output;
    uint64_t output_size;
    void* sideband;
    uint64_t sideband_size;
};
static_assert(sizeof(Job) <= ps4::libSceAjm::kControlJobBytes);
constexpr uint32_t kControlMagic = 0x434A4D41;  // "AMJC"
constexpr uint32_t kRunMagic = 0x524A4D41;      // "AMJR"

std::string hex64(uint64_t v) {
    char buf[24];
    std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
    return buf;
}

void run_control(Instance& in, const Job& j) {
    namespace aj = ps4::libSceAjm;
    constexpr uint64_t known = aj::kJobMarker | aj::kControlReset | aj::kControlInitialize | aj::kSidebandGapless;
    if ((j.flags & ~known) != 0 || (j.flags & aj::kJobMarker) == 0) {
        throw std::runtime_error("sceAjmBatchStartBuffer: control job flags " + hex64(j.flags) +
                                 " are not modelled yet");
    }
    if ((j.flags & aj::kControlInitialize) != 0 && (j.flags & aj::kSidebandGapless) != 0) {
        throw std::runtime_error("sceAjmBatchStartBuffer: an initialize job with a gapless input is not modelled yet");
    }
    if (in.codec != aj::kCodecAt9) throw std::runtime_error("sceAjmBatchStartBuffer: only ATRAC9 instances decode yet");
    if ((j.flags & aj::kControlInitialize) != 0) {
        if (j.input == nullptr || j.input_size < 4) throw std::invalid_argument("sceAjmBatchStartBuffer: no ATRAC9 config word");
        uint8_t config[4];
        std::memcpy(config, j.input, 4);
        auto decoder = std::make_shared<ps4::atrac9::Decoder>(config);
        // The instance's channel count is a maximum: FMOD creates a pooled 2-channel AT9 instance
        // at start-up (Bloodborne 0xd8113f) and initializes it with mono streams too. The PCM
        // has the stream's own channel count.
        const uint32_t channels = static_cast<uint32_t>((in.flags >> 3) & 0xF);
        if (static_cast<uint32_t>(decoder->config().channels) > channels) {
            char word[16];
            std::snprintf(word, sizeof word, "%02x %02x %02x %02x", config[0], config[1], config[2], config[3]);
            throw std::runtime_error("sceAjmBatchStartBuffer: the ATRAC9 stream (config " + std::string(word) +
                                     ") has " + std::to_string(decoder->config().channels) +
                                     " channels, more than the instance's " + std::to_string(channels) +
                                     " (flags " + hex64(in.flags) + ")");
        }
        in.decoder = std::move(decoder);
    }
    if ((j.flags & aj::kControlReset) != 0) {
        if (in.decoder == nullptr) throw std::runtime_error("sceAjmBatchStartBuffer: reset before initialize");
        in.decoder->reset();
        in.emitted = 0;
        in.skip_left = 0;
        in.gapless_total = 0;
    }
    if ((j.flags & aj::kSidebandGapless) != 0) {
        if (j.input == nullptr || j.input_size < 6) throw std::invalid_argument("sceAjmBatchStartBuffer: no gapless input");
        uint32_t total = 0;
        uint16_t skip = 0;
        std::memcpy(&total, j.input, 4);
        std::memcpy(&skip, static_cast<const uint8_t*>(j.input) + 4, 2);
        in.gapless_total = total;
        in.skip_left = skip;
        in.emitted = 0;
    }
    if (j.sideband != nullptr && j.sideband_size >= sizeof(aj::SidebandResult)) {
        std::memset(j.sideband, 0, sizeof(aj::SidebandResult));
    }
}

void run_job(Instance& in, const Job& j) {
    namespace aj = ps4::libSceAjm;
    constexpr uint64_t known = aj::kJobMarker | aj::kRunGetCodecInfo | aj::kRunMultipleFrames | aj::kSidebandStream;
    if ((j.flags & ~known) != 0 || (j.flags & aj::kJobMarker) == 0) {
        throw std::runtime_error("sceAjmBatchStartBuffer: run job flags " + hex64(j.flags) +
                                 " are not modelled yet");
    }
    if (in.decoder == nullptr) throw std::runtime_error("sceAjmBatchStartBuffer: run job before initialize");
    if ((in.flags & 7) != 1) {
        throw std::runtime_error("sceAjmBatchStartBuffer: output format " + std::to_string(in.flags & 7) +
                                 " is not modelled yet (only signed 16-bit)");
    }
    const auto& cfg = in.decoder->config();
    // Side-band: result, then codec info, stream counters and frame count, as the flags ask.
    std::size_t need = sizeof(aj::SidebandResult);
    if ((j.flags & aj::kRunGetCodecInfo) != 0) need += sizeof(aj::SidebandAt9Info);
    if ((j.flags & aj::kSidebandStream) != 0) need += sizeof(aj::SidebandStream);
    if ((j.flags & aj::kRunMultipleFrames) != 0) need += sizeof(aj::SidebandFrames);
    if (j.sideband == nullptr || j.sideband_size < need) {
        throw std::invalid_argument("sceAjmBatchStartBuffer: side-band output of " + std::to_string(j.sideband_size) +
                                    " bytes, " + std::to_string(need) + " needed");
    }
    std::vector<uint8_t> sb(need, 0);
    std::size_t at = sizeof(aj::SidebandResult);
    if ((j.flags & aj::kRunGetCodecInfo) != 0) {
        aj::SidebandAt9Info info{};
        info.superframe_size = static_cast<uint32_t>(cfg.superframe_bytes);
        info.frames_per_superframe = static_cast<uint32_t>(cfg.frames_per_superframe);
        info.frame_size = static_cast<uint32_t>(cfg.frame_bytes);
        info.frame_samples = static_cast<uint32_t>(cfg.frame_samples);
        std::memcpy(sb.data() + at, &info, sizeof info);
        at += sizeof info;
    }
    const bool decoding = j.input != nullptr && j.input_size > 0;
    uint64_t consumed = 0, written = 0, frames = 0;
    if (decoding) {
        // The stream's fixed unit is the superframe (its frames are packed inside it).
        const std::size_t channels = static_cast<std::size_t>(cfg.channels);
        const std::size_t samples = static_cast<std::size_t>(cfg.frame_samples) * static_cast<std::size_t>(cfg.frames_per_superframe);
        const std::size_t unit = static_cast<std::size_t>(cfg.superframe_bytes);
        std::vector<int16_t> pcm(samples * channels);
        auto* out = static_cast<uint8_t*>(j.output);
        const auto* data = static_cast<const uint8_t*>(j.input);
        const bool many = (j.flags & aj::kRunMultipleFrames) != 0;
        while (j.input_size - consumed >= unit && j.output_size - written >= samples * channels * 2) {
            if (in.gapless_total != 0 && in.emitted >= in.gapless_total) break;  // the stream's end
            in.decoder->decode_superframe(data + consumed, unit, pcm.data());
            consumed += unit;
            frames += static_cast<uint64_t>(cfg.frames_per_superframe);
            const std::size_t skip = std::min<std::size_t>(in.skip_left, samples);
            in.skip_left -= static_cast<uint32_t>(skip);
            std::size_t n = samples - skip;
            if (in.gapless_total != 0) n = static_cast<std::size_t>(std::min<uint64_t>(n, in.gapless_total - in.emitted));
            if (out != nullptr) std::memcpy(out + written, pcm.data() + skip * channels, n * channels * 2);
            written += n * channels * 2;
            in.emitted += n;
            if (!many) break;
        }
    }
    if ((j.flags & aj::kSidebandStream) != 0) {
        aj::SidebandStream st{};
        st.input_consumed = static_cast<int32_t>(consumed);
        st.output_written = static_cast<int32_t>(written);
        const uint64_t samples = written / (2 * static_cast<uint64_t>(cfg.channels));
        st.total_decoded = in.gapless_total != 0 ? in.gapless_total - in.emitted : samples;
        std::memcpy(sb.data() + at, &st, sizeof st);
        at += sizeof st;
    }
    if ((j.flags & aj::kRunMultipleFrames) != 0) {
        aj::SidebandFrames f{static_cast<uint32_t>(frames), 0};
        std::memcpy(sb.data() + at, &f, sizeof f);
    }
    std::memcpy(j.sideband, sb.data(), sb.size());
}

std::mutex g_lock;
std::map<uint32_t, Context> g_contexts;
uint32_t g_next_context = 1;

Context& context_of(const char* fn, uint32_t id) {
    const auto it = g_contexts.find(id);
    if (it == g_contexts.end()) {
        throw std::invalid_argument(std::string(fn) + ": context " + std::to_string(id) + " does not exist");
    }
    return it->second;
}

void check_codec(const char* fn, uint32_t codec) {
    if (codec >= ps4::libSceAjm::kCodecCount) {
        throw std::invalid_argument(std::string(fn) + ": codec " + std::to_string(codec) + " does not exist");
    }
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceAjm {

int32_t sceAjmInitialize(int64_t reserved, uint32_t* context) {
    if (context == nullptr) throw std::invalid_argument("sceAjmInitialize: null context");
    if (reserved != 0) throw std::invalid_argument("sceAjmInitialize: reserved must be 0");
    const std::lock_guard<std::mutex> guard(g_lock);
    *context = g_next_context++;
    g_contexts.emplace(*context, Context{});
    return PS4_OK;
}

int32_t sceAjmFinalize(uint32_t context) {
    const std::lock_guard<std::mutex> guard(g_lock);
    context_of("sceAjmFinalize", context);
    g_contexts.erase(context);
    return PS4_OK;
}

int32_t sceAjmModuleRegister(uint32_t context, uint32_t codec, int64_t reserved) {
    check_codec("sceAjmModuleRegister", codec);
    if (reserved != 0) throw std::invalid_argument("sceAjmModuleRegister: reserved must be 0");
    const std::lock_guard<std::mutex> guard(g_lock);
    if (!context_of("sceAjmModuleRegister", context).codecs.insert(codec).second) {
        throw std::runtime_error("sceAjmModuleRegister: codec " + std::to_string(codec) + " is already registered");
    }
    return PS4_OK;
}

int32_t sceAjmModuleUnregister(uint32_t context, uint32_t codec) {
    check_codec("sceAjmModuleUnregister", codec);
    const std::lock_guard<std::mutex> guard(g_lock);
    if (context_of("sceAjmModuleUnregister", context).codecs.erase(codec) == 0) {
        throw std::runtime_error("sceAjmModuleUnregister: codec " + std::to_string(codec) + " is not registered");
    }
    return PS4_OK;
}

int32_t sceAjmInstanceCreate(uint32_t context, uint32_t codec, uint64_t flags, uint32_t* instance) {
    check_codec("sceAjmInstanceCreate", codec);
    if (instance == nullptr) throw std::invalid_argument("sceAjmInstanceCreate: null instance");
    const std::lock_guard<std::mutex> guard(g_lock);
    Context& c = context_of("sceAjmInstanceCreate", context);
    if (c.codecs.count(codec) == 0) {
        throw std::runtime_error("sceAjmInstanceCreate: codec " + std::to_string(codec) + " is not registered");
    }
    *instance = c.next_instance++;
    c.instances.emplace(*instance, Instance{codec, flags});
    return PS4_OK;
}

void* sceAjmBatchJobControlBufferRa(void* job, uint32_t instance, uint64_t flags, const void* input,
                                    uint64_t input_size, void* sideband, uint64_t sideband_size,
                                    const void* /*return_address*/) {
    if (job == nullptr) throw std::invalid_argument("sceAjmBatchJobControlBufferRa: null job");
    Job j{kControlMagic, instance, flags, input, input_size, nullptr, 0, sideband, sideband_size};
    std::memcpy(job, &j, sizeof j);
    return static_cast<uint8_t*>(job) + kControlJobBytes;
}

void* sceAjmBatchJobRunBufferRa(void* job, uint32_t instance, uint64_t flags, const void* input, uint64_t input_size,
                                void* output, uint64_t output_size, void* sideband, uint64_t sideband_size,
                                const void* /*return_address*/) {
    if (job == nullptr) throw std::invalid_argument("sceAjmBatchJobRunBufferRa: null job");
    Job j{kRunMagic, instance, flags, input, input_size, output, output_size, sideband, sideband_size};
    std::memcpy(job, &j, sizeof j);
    return static_cast<uint8_t*>(job) + kRunJobBytes;
}

int32_t sceAjmBatchStartBuffer(uint32_t context, const void* buffer, uint64_t size, int32_t /*priority*/,
                               BatchError* error, uint32_t* batch) {
    if (batch == nullptr || (buffer == nullptr && size != 0)) {
        throw std::invalid_argument("sceAjmBatchStartBuffer: null argument");
    }
    if (error != nullptr) std::memset(error, 0, sizeof *error);
    const std::lock_guard<std::mutex> guard(g_lock);
    Context& c = context_of("sceAjmBatchStartBuffer", context);
    const auto* p = static_cast<const uint8_t*>(buffer);
    for (uint64_t at = 0; at < size;) {
        if (size - at < sizeof(Job)) throw std::invalid_argument("sceAjmBatchStartBuffer: a job is cut off at the end");
        Job j;
        std::memcpy(&j, p + at, sizeof j);
        if (j.magic != kControlMagic && j.magic != kRunMagic) {
            throw std::invalid_argument("sceAjmBatchStartBuffer: offset " + std::to_string(at) +
                                        " is not a job written by sceAjmBatchJob*");
        }
        const auto it = c.instances.find(j.instance);
        if (it == c.instances.end()) {
            throw std::invalid_argument("sceAjmBatchStartBuffer: instance " + std::to_string(j.instance) +
                                        " does not exist");
        }
        if (j.magic == kControlMagic) {
            run_control(it->second, j);
            at += kControlJobBytes;
        } else {
            run_job(it->second, j);
            at += kRunJobBytes;
        }
    }
    *batch = c.next_batch++;
    c.batches.insert(*batch);
    return PS4_OK;
}

int32_t sceAjmBatchWait(uint32_t context, uint32_t batch, uint32_t /*timeout*/, BatchError* error) {
    if (error != nullptr) std::memset(error, 0, sizeof *error);
    const std::lock_guard<std::mutex> guard(g_lock);
    if (context_of("sceAjmBatchWait", context).batches.erase(batch) == 0) {
        throw std::invalid_argument("sceAjmBatchWait: batch " + std::to_string(batch) + " was not started");
    }
    return PS4_OK;
}

int32_t sceAjmBatchCancel(uint32_t context, uint32_t batch) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (context_of("sceAjmBatchCancel", context).batches.count(batch) == 0) {
        throw std::invalid_argument("sceAjmBatchCancel: batch " + std::to_string(batch) + " was not started");
    }
    return PS4_OK;  // it already ran: nothing to cancel
}

int32_t sceAjmBatchErrorDump(const BatchInfo* info, const BatchError* error) {
    if (info == nullptr || error == nullptr) throw std::invalid_argument("sceAjmBatchErrorDump: null argument");
    std::fprintf(stderr, "[ps4] sceAjmBatchErrorDump: error 0x%08x at job %p (batch %p, %llu of %llu bytes)\n",
                 static_cast<unsigned>(error->code), error->job, info->buffer,
                 static_cast<unsigned long long>(info->offset), static_cast<unsigned long long>(info->size));
    return PS4_OK;
}

std::size_t pending_batches(uint32_t context) {
    const std::lock_guard<std::mutex> guard(g_lock);
    return context_of("pending_batches", context).batches.size();
}

int32_t sceAjmInstanceDestroy(uint32_t context, uint32_t instance) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (context_of("sceAjmInstanceDestroy", context).instances.erase(instance) == 0) {
        throw std::invalid_argument("sceAjmInstanceDestroy: instance " + std::to_string(instance) +
                                    " does not exist");
    }
    return PS4_OK;
}

}  // namespace ps4::libSceAjm

// ---- Guest entry points -------------------------------------------------------
namespace aj = ps4::libSceAjm;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceAjmInitialize(int64_t reserved, uint32_t* context) {
    return ps4::guest_call<&aj::sceAjmInitialize>("sceAjmInitialize", reserved, context);
}
PS4_REGISTER_NID("dl+4eHSzUu4", "sceAjmInitialize", sceAjmInitialize);

PS4_API int32_t PS4_SYSV_ABI sceAjmFinalize(uint32_t context) {
    return ps4::guest_call<&aj::sceAjmFinalize>("sceAjmFinalize", context);
}
PS4_REGISTER_NID("MHur6qCsUus", "sceAjmFinalize", sceAjmFinalize);

PS4_API int32_t PS4_SYSV_ABI sceAjmModuleRegister(uint32_t context, uint32_t codec, int64_t reserved) {
    return ps4::guest_call<&aj::sceAjmModuleRegister>("sceAjmModuleRegister", context, codec, reserved);
}
PS4_REGISTER_NID("Q3dyFuwGn64", "sceAjmModuleRegister", sceAjmModuleRegister);

PS4_API int32_t PS4_SYSV_ABI sceAjmModuleUnregister(uint32_t context, uint32_t codec) {
    return ps4::guest_call<&aj::sceAjmModuleUnregister>("sceAjmModuleUnregister", context, codec);
}
PS4_REGISTER_NID("Wi7DtlLV+KI", "sceAjmModuleUnregister", sceAjmModuleUnregister);

PS4_API int32_t PS4_SYSV_ABI sceAjmInstanceCreate(uint32_t context, uint32_t codec, uint64_t flags,
                                                  uint32_t* instance) {
    return ps4::guest_call<&aj::sceAjmInstanceCreate>("sceAjmInstanceCreate", context, codec, flags, instance);
}
PS4_REGISTER_NID("AxoDrINp4J8", "sceAjmInstanceCreate", sceAjmInstanceCreate);

PS4_API int32_t PS4_SYSV_ABI sceAjmInstanceDestroy(uint32_t context, uint32_t instance) {
    return ps4::guest_call<&aj::sceAjmInstanceDestroy>("sceAjmInstanceDestroy", context, instance);
}
PS4_REGISTER_NID("RbLbuKv8zho", "sceAjmInstanceDestroy", sceAjmInstanceDestroy);

PS4_API void* PS4_SYSV_ABI sceAjmBatchJobControlBufferRa(void* job, uint32_t instance, uint64_t flags,
                                                         const void* input, uint64_t input_size, void* sideband,
                                                         uint64_t sideband_size, const void* ra) {
    return ps4::guest_call<&aj::sceAjmBatchJobControlBufferRa>("sceAjmBatchJobControlBufferRa", job, instance, flags,
                                                               input, input_size, sideband, sideband_size, ra);
}
PS4_REGISTER_NID("dmDybN--Fn8", "sceAjmBatchJobControlBufferRa", sceAjmBatchJobControlBufferRa);

PS4_API void* PS4_SYSV_ABI sceAjmBatchJobRunBufferRa(void* job, uint32_t instance, uint64_t flags, const void* input,
                                                     uint64_t input_size, void* output, uint64_t output_size,
                                                     void* sideband, uint64_t sideband_size, const void* ra) {
    return ps4::guest_call<&aj::sceAjmBatchJobRunBufferRa>("sceAjmBatchJobRunBufferRa", job, instance, flags, input,
                                                           input_size, output, output_size, sideband, sideband_size,
                                                           ra);
}
PS4_REGISTER_NID("ElslOCpOIns", "sceAjmBatchJobRunBufferRa", sceAjmBatchJobRunBufferRa);

PS4_API int32_t PS4_SYSV_ABI sceAjmBatchStartBuffer(uint32_t context, const void* buffer, uint64_t size,
                                                    int32_t priority, aj::BatchError* error, uint32_t* batch) {
    return ps4::guest_call<&aj::sceAjmBatchStartBuffer>("sceAjmBatchStartBuffer", context, buffer, size, priority,
                                                        error, batch);
}
PS4_REGISTER_NID("fFFkk0xfGWs", "sceAjmBatchStartBuffer", sceAjmBatchStartBuffer);

PS4_API int32_t PS4_SYSV_ABI sceAjmBatchWait(uint32_t context, uint32_t batch, uint32_t timeout,
                                             aj::BatchError* error) {
    return ps4::guest_call<&aj::sceAjmBatchWait>("sceAjmBatchWait", context, batch, timeout, error);
}
PS4_REGISTER_NID("-qLsfDAywIY", "sceAjmBatchWait", sceAjmBatchWait);

PS4_API int32_t PS4_SYSV_ABI sceAjmBatchCancel(uint32_t context, uint32_t batch) {
    return ps4::guest_call<&aj::sceAjmBatchCancel>("sceAjmBatchCancel", context, batch);
}
PS4_REGISTER_NID("NVDXiUesSbA", "sceAjmBatchCancel", sceAjmBatchCancel);

PS4_API int32_t PS4_SYSV_ABI sceAjmBatchErrorDump(const aj::BatchInfo* info, const aj::BatchError* error) {
    return ps4::guest_call<&aj::sceAjmBatchErrorDump>("sceAjmBatchErrorDump", info, error);
}
PS4_REGISTER_NID("WfAiBW8Wcek", "sceAjmBatchErrorDump", sceAjmBatchErrorDump);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceAjm)
