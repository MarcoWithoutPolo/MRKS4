// libScePlayGo: hand-written functions. Generated stubs live in libScePlayGo_stubs.gen.cpp.

#include "ps4/libScePlayGo.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <mutex>
#include <stdexcept>
#include <string>

#include "ps4/libkernel.h"

namespace {

struct State {
    std::mutex lock;
    bool initialized = false;
    bool open = false;
    uint64_t language_mask = ps4::libScePlayGo::kAllLanguages;
    int32_t install_speed = ps4::libScePlayGo::kInstallSpeedFull;
    uint64_t app0_bytes = 0;  // cached on first progress query
};

State& state() {
    static State s;
    return s;
}

void require_open(State& s, uint32_t handle, const char* fn) {
    if (!s.initialized || !s.open || handle != ps4::libScePlayGo::kHandle) {
        throw std::runtime_error(std::string(fn) + ": PlayGo handle " + std::to_string(handle) +
                                 " is not open (title bug; the PS4 error code is not modelled)");
    }
}

void require_ids(const uint16_t* ids, uint32_t count, const char* fn) {
    if (count != 0 && ids == nullptr) throw std::invalid_argument(std::string(fn) + ": null chunk id list");
}

/// chunk_count="N" of /app0/sce_sys/playgo-manifest.xml, or 0 when there is none to read.
uint32_t manifest_chunk_count() {
    std::ifstream in(ps4::libkernel::translate_path("/app0/sce_sys/playgo-manifest.xml"), std::ios::binary);
    if (!in) return 0;
    std::ostringstream text;
    text << in.rdbuf();
    const std::string s = text.str();
    const std::string key = "chunk_count=\"";
    const auto at = s.find(key);
    if (at == std::string::npos) return 0;
    uint32_t n = 0;
    for (std::size_t i = at + key.size(); i < s.size() && s[i] >= '0' && s[i] <= '9' && n < 0x10000; ++i) {
        n = n * 10 + static_cast<uint32_t>(s[i] - '0');
    }
    return n > 0xFFFF ? 0 : n;  // chunk ids are 16-bit
}

uint64_t app0_size() {
    uint64_t total = 0;
    std::error_code ec;
    const auto root = ps4::libkernel::translate_path("/app0");
    for (const auto& e : std::filesystem::recursive_directory_iterator(root, ec)) {
        if (e.is_regular_file(ec)) total += e.file_size(ec);
    }
    return total == 0 ? 1 : total;  // never 0: titles divide by it
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libScePlayGo {

int32_t scePlayGoInitialize(const InitParams* params) {
    if (params == nullptr) throw std::invalid_argument("scePlayGoInitialize: null params");
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    s.initialized = true;
    return PS4_OK;
}

int32_t scePlayGoTerminate() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    s.initialized = false;
    s.open = false;
    return PS4_OK;
}

int32_t scePlayGoOpen(uint32_t* handle, const void* /*param: titles pass NULL*/) {
    if (handle == nullptr) throw std::invalid_argument("scePlayGoOpen: null handle");
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    if (!s.initialized) throw std::runtime_error("scePlayGoOpen before scePlayGoInitialize");
    s.open = true;
    *handle = kHandle;
    return PS4_OK;
}

int32_t scePlayGoClose(uint32_t handle) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    require_open(s, handle, "scePlayGoClose");
    s.open = false;
    return PS4_OK;
}

int32_t scePlayGoGetLocus(uint32_t handle, const uint16_t* chunk_ids, uint32_t count, int8_t* loci) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    require_open(s, handle, "scePlayGoGetLocus");
    require_ids(chunk_ids, count, "scePlayGoGetLocus");
    if (count != 0 && loci == nullptr) throw std::invalid_argument("scePlayGoGetLocus: null output");
    for (uint32_t i = 0; i < count; ++i) loci[i] = kLocusLocalFast;
    return PS4_OK;
}

uint32_t chunk_count() {
    const uint32_t n = manifest_chunk_count();
    if (n == 0) {
        throw std::runtime_error("scePlayGoGetChunkId: /app0/sce_sys/playgo-manifest.xml with a chunk_count is needed "
                                 "(playgo-chunk.dat's format is not modelled)");
    }
    return n;
}

int32_t scePlayGoGetChunkId(uint32_t handle, uint16_t* chunk_ids, uint32_t count, uint32_t* entries) {
    if (entries == nullptr) throw std::invalid_argument("scePlayGoGetChunkId: null entries");
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    require_open(s, handle, "scePlayGoGetChunkId");
    const uint32_t total = chunk_count();
    if (chunk_ids == nullptr) {
        *entries = total;
        return PS4_OK;
    }
    const uint32_t n = count < total ? count : total;
    for (uint32_t i = 0; i < n; ++i) chunk_ids[i] = static_cast<uint16_t>(i);
    *entries = n;
    return PS4_OK;
}

int32_t scePlayGoGetProgress(uint32_t handle, const uint16_t* chunk_ids, uint32_t count, Progress* out) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    require_open(s, handle, "scePlayGoGetProgress");
    require_ids(chunk_ids, count, "scePlayGoGetProgress");
    if (out == nullptr) throw std::invalid_argument("scePlayGoGetProgress: null output");
    if (s.app0_bytes == 0) s.app0_bytes = app0_size();
    out->progress_size = s.app0_bytes;
    out->total_size = s.app0_bytes;
    return PS4_OK;
}

int32_t scePlayGoGetEta(uint32_t handle, const uint16_t* chunk_ids, uint32_t count, int64_t* eta) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    require_open(s, handle, "scePlayGoGetEta");
    require_ids(chunk_ids, count, "scePlayGoGetEta");
    if (eta == nullptr) throw std::invalid_argument("scePlayGoGetEta: null output");
    *eta = 0;
    return PS4_OK;
}

int32_t scePlayGoGetInstallSpeed(uint32_t handle, int32_t* speed) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    require_open(s, handle, "scePlayGoGetInstallSpeed");
    if (speed == nullptr) throw std::invalid_argument("scePlayGoGetInstallSpeed: null output");
    *speed = s.install_speed;
    return PS4_OK;
}

int32_t scePlayGoSetInstallSpeed(uint32_t handle, int32_t speed) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    require_open(s, handle, "scePlayGoSetInstallSpeed");
    if (speed != kInstallSpeedSuspended && speed != kInstallSpeedTrickle && speed != kInstallSpeedFull) {
        throw std::invalid_argument("scePlayGoSetInstallSpeed: install speed " + std::to_string(speed));
    }
    s.install_speed = speed;
    return PS4_OK;
}

int32_t scePlayGoSetToDoList(uint32_t handle, const ToDo* list, uint32_t count) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    require_open(s, handle, "scePlayGoSetToDoList");
    if (count != 0 && list == nullptr) throw std::invalid_argument("scePlayGoSetToDoList: null list");
    return PS4_OK;  // every chunk is already local: there is nothing to schedule
}

int32_t scePlayGoGetToDoList(uint32_t handle, ToDo* list, uint32_t count, uint32_t* entries) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    require_open(s, handle, "scePlayGoGetToDoList");
    if ((count != 0 && list == nullptr) || entries == nullptr) {
        throw std::invalid_argument("scePlayGoGetToDoList: null list or count");
    }
    *entries = 0;
    return PS4_OK;
}

int32_t scePlayGoSetLanguageMask(uint32_t handle, uint64_t mask) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    require_open(s, handle, "scePlayGoSetLanguageMask");
    s.language_mask = mask;
    return PS4_OK;
}

int32_t scePlayGoGetLanguageMask(uint32_t handle, uint64_t* mask) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    require_open(s, handle, "scePlayGoGetLanguageMask");
    if (mask == nullptr) throw std::invalid_argument("scePlayGoGetLanguageMask: null output");
    *mask = s.language_mask;
    return PS4_OK;
}

uint64_t language_mask() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.language_mask;
}

}  // namespace ps4::libScePlayGo

// ---- Guest entry points -------------------------------------------------------
namespace pg = ps4::libScePlayGo;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI scePlayGoInitialize(const pg::InitParams* params) {
    return ps4::guest_call<&pg::scePlayGoInitialize>("scePlayGoInitialize", params);
}
PS4_REGISTER_NID("ts6GlZOKRrE", "scePlayGoInitialize", scePlayGoInitialize);

PS4_API int32_t PS4_SYSV_ABI scePlayGoTerminate(void) {
    return ps4::guest_call<&pg::scePlayGoTerminate>("scePlayGoTerminate");
}
PS4_REGISTER_NID("MPe0EeBGM-E", "scePlayGoTerminate", scePlayGoTerminate);

PS4_API int32_t PS4_SYSV_ABI scePlayGoOpen(uint32_t* handle, const void* param) {
    return ps4::guest_call<&pg::scePlayGoOpen>("scePlayGoOpen", handle, param);
}
PS4_REGISTER_NID("M1Gma1ocrGE", "scePlayGoOpen", scePlayGoOpen);

PS4_API int32_t PS4_SYSV_ABI scePlayGoGetChunkId(uint32_t handle, uint16_t* chunk_ids, uint32_t count,
                                                 uint32_t* entries) {
    return ps4::guest_call<&ps4::libScePlayGo::scePlayGoGetChunkId>("scePlayGoGetChunkId", handle, chunk_ids, count,
                                                                    entries);
}
PS4_REGISTER_NID("73fF1MFU8hA", "scePlayGoGetChunkId", scePlayGoGetChunkId);

PS4_API int32_t PS4_SYSV_ABI scePlayGoClose(uint32_t handle) {
    return ps4::guest_call<&pg::scePlayGoClose>("scePlayGoClose", handle);
}
PS4_REGISTER_NID("Uco1I0dlDi8", "scePlayGoClose", scePlayGoClose);

PS4_API int32_t PS4_SYSV_ABI scePlayGoGetLocus(uint32_t handle, const uint16_t* ids, uint32_t count, int8_t* loci) {
    return ps4::guest_call<&pg::scePlayGoGetLocus>("scePlayGoGetLocus", handle, ids, count, loci);
}
PS4_REGISTER_NID("uWIYLFkkwqk", "scePlayGoGetLocus", scePlayGoGetLocus);

PS4_API int32_t PS4_SYSV_ABI scePlayGoGetProgress(uint32_t handle, const uint16_t* ids, uint32_t count,
                                                  pg::Progress* out) {
    return ps4::guest_call<&pg::scePlayGoGetProgress>("scePlayGoGetProgress", handle, ids, count, out);
}
PS4_REGISTER_NID("-RJWNMK3fC8", "scePlayGoGetProgress", scePlayGoGetProgress);

PS4_API int32_t PS4_SYSV_ABI scePlayGoGetEta(uint32_t handle, const uint16_t* ids, uint32_t count, int64_t* eta) {
    return ps4::guest_call<&pg::scePlayGoGetEta>("scePlayGoGetEta", handle, ids, count, eta);
}
PS4_REGISTER_NID("v6EZ-YWRdMs", "scePlayGoGetEta", scePlayGoGetEta);

PS4_API int32_t PS4_SYSV_ABI scePlayGoGetInstallSpeed(uint32_t handle, int32_t* speed) {
    return ps4::guest_call<&pg::scePlayGoGetInstallSpeed>("scePlayGoGetInstallSpeed", handle, speed);
}
PS4_REGISTER_NID("rvBSfTimejE", "scePlayGoGetInstallSpeed", scePlayGoGetInstallSpeed);

PS4_API int32_t PS4_SYSV_ABI scePlayGoSetInstallSpeed(uint32_t handle, int32_t speed) {
    return ps4::guest_call<&pg::scePlayGoSetInstallSpeed>("scePlayGoSetInstallSpeed", handle, speed);
}
PS4_REGISTER_NID("4AAcTU9R3XM", "scePlayGoSetInstallSpeed", scePlayGoSetInstallSpeed);

PS4_API int32_t PS4_SYSV_ABI scePlayGoSetToDoList(uint32_t handle, const pg::ToDo* list, uint32_t count) {
    return ps4::guest_call<&pg::scePlayGoSetToDoList>("scePlayGoSetToDoList", handle, list, count);
}
PS4_REGISTER_NID("gUPGiOQ1tmQ", "scePlayGoSetToDoList", scePlayGoSetToDoList);

PS4_API int32_t PS4_SYSV_ABI scePlayGoGetToDoList(uint32_t handle, pg::ToDo* list, uint32_t count, uint32_t* entries) {
    return ps4::guest_call<&pg::scePlayGoGetToDoList>("scePlayGoGetToDoList", handle, list, count, entries);
}
PS4_REGISTER_NID("Nn7zKwnA5q0", "scePlayGoGetToDoList", scePlayGoGetToDoList);

PS4_API int32_t PS4_SYSV_ABI scePlayGoSetLanguageMask(uint32_t handle, uint64_t mask) {
    return ps4::guest_call<&pg::scePlayGoSetLanguageMask>("scePlayGoSetLanguageMask", handle, mask);
}
PS4_REGISTER_NID("LosLlHOpNqQ", "scePlayGoSetLanguageMask", scePlayGoSetLanguageMask);

PS4_API int32_t PS4_SYSV_ABI scePlayGoGetLanguageMask(uint32_t handle, uint64_t* mask) {
    return ps4::guest_call<&pg::scePlayGoGetLanguageMask>("scePlayGoGetLanguageMask", handle, mask);
}
PS4_REGISTER_NID("3OMbYZBaa50", "scePlayGoGetLanguageMask", scePlayGoGetLanguageMask);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libScePlayGo)
