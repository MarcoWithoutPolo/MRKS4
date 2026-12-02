// Draw-time shader translation (see draw_shaders.hpp).
//
// Registers (GFX7, Linux amdgpu gfx_7_2_d.h / gfx_7_2_sh_mask.h): SPI_SHADER_PGM_RSRC2_VS 0x2C4B
// and _PS 0x2C0B (USER_SGPR in bits [5:1]); SPI_SHADER_USER_DATA_VS_0 0x2C4C and _PS_0 0x2C0C
// (16 each); SPI_PS_INPUT_CNTL_0..31 0xA191.. (OFFSET [5:0] - the vertex output, or with bit 5
// none: the constant DEFAULT_VAL [9:8] names; FLAT_SHADE bit 10).

#include "ps4/guest_watch.h"
#include "draw_shaders.hpp"
#include "ps4/fast_lock.h"
#include "renderer.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#endif

#include "pm4.hpp"
#include "ps4/gcn.h"
#include "ps4/gcn_translate.h"
#include "render_state.hpp"
#include "shaders.hpp"

namespace ps4::gnm {
namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kRsrc2Vs = 0x2C4B, kUserDataVs = 0x2C4C, kRsrc2Ps = 0x2C0B, kUserDataPs = 0x2C0C;
constexpr uint32_t kRsrc2Cs = 0x2E13, kUserDataCs = 0x2E40, kNumThreadXCs = 0x2E07;  // COMPUTE_*
constexpr uint32_t kPsInputCntl0 = 0xA191;
constexpr uint32_t kCbColor0Info = 0xA31C;  // CB_COLORn_INFO, n * 0xF apart
constexpr uint32_t kCbBlend0Control = 0xA1E0;
constexpr std::size_t kMaxFetchDwords = 4096;

// A translation is keyed by what the programs are (their content hashes), never by where they
// lie: an address may hold another program later (shaders.hpp), and the same program at two
// addresses is translated once.
struct Key {
    gcn::ShaderKind kind;
    uint64_t program;  // content hash
    uint64_t fetch;    // the fetch program's content hash (0: none)
    uint32_t user_sgprs;
    std::vector<int8_t> inputs;  // pixel shaders: SPI_PS_INPUT_CNTL offsets
    bool operator==(const Key&) const = default;
};
// (Hash maps: every draw looks its two stages up.)
struct KeyHash {
    std::size_t operator()(const Key& k) const {
        uint64_t h = (static_cast<uint64_t>(k.kind) << 32 | k.user_sgprs) ^ k.program * 0x9E3779B97F4A7C15ull ^ k.fetch * 0xC2B2AE3D27D4EB4Full;
        for (const int8_t v : k.inputs) h = (h ^ static_cast<uint8_t>(v)) * 0x100000001B3ull;
        return static_cast<std::size_t>(h ^ (h >> 31));
    }
};

FastMutex g_lock;  // guards everything below; guest_readable's cache has its own lock
// Process-lifetime caches (never destroyed, like the GPU queues).
auto& g_decoded = *new std::unordered_map<uint64_t, std::vector<gcn::Instruction>>();  // program hash -> decoded
// Fetch programs, by address: those seen there (never destroyed: translations point at them)
// and the one there at the last look. Its words are compared with memory every time - a title
// writes another where one was (a pool of them reused as meshes come and go), and the wrong
// one feeds a mesh's attributes from the wrong buffers.
struct FetchProgram {
    std::vector<uint32_t> words;  // up to and including S_SETPC_B64
    std::vector<gcn::Instruction> program;
    uint64_t hash = 0;  // of the words
};
struct FetchSlot {
    std::vector<std::unique_ptr<FetchProgram>> seen;
    const FetchProgram* current = nullptr;
};
auto& g_fetch = *new std::unordered_map<uint64_t, FetchSlot>();
bool fetch_there(const FetchProgram& f, uint64_t address) {
    return guest_readable(address, f.words.size() * 4) &&
           std::memcmp(reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), f.words.data(), f.words.size() * 4) == 0;
}
auto& g_vs_calls = *new std::unordered_map<uint64_t, int>();                           // VS hash -> S_SWAPPC_B64 index or -1
auto& g_translations = *new std::unordered_map<Key, std::vector<std::unique_ptr<gcn::Translation>>, KeyHash>();
auto& g_failed = *new std::unordered_map<Key, std::string, KeyHash>();
auto& g_reasons = *new std::set<std::string>();
auto& g_blocked_by = *new std::map<std::string, uint64_t>();  // reason kind -> draws blocked
auto& g_audits = *new std::map<std::string, std::set<uint64_t>>();  // what (Translation::audits) -> programs

std::string reason_kind(const std::string& reason) { return reason.substr(0, reason.find(" (")); }
DrawShaderStats g_stats;

gcn::DrawValues draw_values(const std::vector<uint32_t>& regs, uint32_t user_data_base) {
    gcn::DrawValues v;
    for (uint32_t i = 0; i < 16; ++i) v.user_data[i] = regs[user_data_base + i];
    v.read_memory = [](uint64_t address, uint32_t count, uint32_t* out) {
        if (!guest_readable(address, uint64_t{count} * 4)) return false;
        std::memcpy(out, reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), std::size_t{count} * 4);
        return true;
    };
    return v;
}

const std::vector<gcn::Instruction>& decoded(const ShaderProgram& p) {
    auto it = g_decoded.find(p.hash);
    if (it == g_decoded.end()) {
        it = g_decoded.emplace(p.hash, gcn::decode_program(p.code.data(), p.code.size())).first;
    }
    return it->second;
}

// The fetch program a vertex shader calls: S_SWAPPC_B64 with the address in user data.
const FetchProgram* fetch_program(const ShaderProgram& vs_program, const std::vector<gcn::Instruction>& vs,
                                  const gcn::DrawValues& draw, uint32_t user_sgprs, uint64_t* address) {
    *address = 0;
    auto call = g_vs_calls.find(vs_program.hash);
    if (call == g_vs_calls.end()) {
        int index = -1;
        for (std::size_t i = 0; i < vs.size() && index < 0; ++i) {
            if (std::strcmp(vs[i].name, "S_SWAPPC_B64") == 0) index = static_cast<int>(i);
        }
        call = g_vs_calls.emplace(vs_program.hash, index).first;
    }
    if (call->second < 0) return nullptr;
    const uint32_t src = vs[static_cast<std::size_t>(call->second)].src[0];
    if (src + 1 >= user_sgprs) throw std::runtime_error("fetch shader address is not user data");
    *address = (static_cast<uint64_t>(draw.user_data[src + 1] & 0xFFFFu) << 32) | draw.user_data[src];
    FetchSlot& slot = g_fetch[*address];
    if (slot.current != nullptr) {
        if (fetch_there(*slot.current, *address)) return slot.current;
        ++g_stats.fetch_replaced;
        const FetchProgram* const was = slot.current;
        slot.current = nullptr;
        for (const auto& f : slot.seen) {
            if (f.get() != was && fetch_there(*f, *address)) return slot.current = f.get();
        }
    }
    std::vector<gcn::Instruction> program;
    const auto* words = reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(*address));
    std::size_t pos = 0;
    while (true) {
        if (pos + 3 > kMaxFetchDwords || !guest_readable(*address + pos * 4, 12)) {
            throw std::runtime_error("fetch shader is not readable or has no S_SETPC_B64");
        }
        program.push_back(gcn::decode(words + pos, kMaxFetchDwords - pos, 0));
        pos += program.back().size;
        if (std::strcmp(program.back().name, "S_SETPC_B64") == 0) break;
    }
    // PS4RL_DUMP_SHADERS=<dir>: the fetch shader too, named after the first vertex shader calling it.
    if (const char* dir = std::getenv("PS4RL_DUMP_SHADERS"); dir != nullptr && *dir != '\0') {
        char name[64];
        std::snprintf(name, sizeof name, "fetch_%016llx.bin", static_cast<unsigned long long>(vs_program.hash));
        std::ofstream out(std::filesystem::path(dir) / name, std::ios::binary);
        out.write(reinterpret_cast<const char*>(words), static_cast<std::streamsize>(pos * 4));
    }
    auto made = std::make_unique<FetchProgram>();
    made->words.assign(words, words + pos);
    made->program = std::move(program);
    made->hash = 0xcbf29ce484222325ull;
    for (const uint32_t w : made->words) made->hash = (made->hash ^ w) * 0x100000001b3ull;
    made->hash ^= made->hash >> 29;
    if (made->hash == 0) made->hash = 1;  // (0 says "no fetch program")
    slot.seen.push_back(std::move(made));
    return slot.current = slot.seen.back().get();
}

// The last lookup of each kind of stage (guarded by g_lock): draws mostly come in runs with the
// same shaders and state, and building the key (some ninety bytes on the heap), hashing it and
// looking it up for both stages of every draw was most of what preparing a draw cost.
// `words`: the registers the key is made from, as they were; `fetch_src`: the user-data
// register holding a vertex shader's fetch program address (-1: it calls none).
struct StageMemo {
    bool valid = false;
    uint64_t program = 0, fetch = 0;  // the program's content hash; the fetch program's address
    const FetchProgram* fetch_was = nullptr;  // what lay there
    uint32_t user_sgprs = 0;
    int fetch_src = -1;
    uint32_t words[64] = {};
    uint32_t count = 0;
    std::vector<std::unique_ptr<gcn::Translation>>* entries = nullptr;  // (map nodes: they stay where they are)
};
StageMemo g_memo[6];  // vertex, pixel, compute; a tessellated draw's LS, HS and domain shader

// A tessellated draw's stage (prepare_stage): which, where its RSRC2 and user data are.
struct TessStage {
    gcn::TranslateOptions::Tess stage;
    uint32_t rsrc2, user_data;  // register indices
    const TessDraw* draw;
};

// The registers a stage's key depends on besides its program and user-data count.
uint32_t key_words(const std::vector<uint32_t>& regs, bool vs, bool cs, uint32_t out[64]) {
    uint32_t n = 0;
    if (cs) {
        out[n++] = regs[kRsrc2Cs];
        for (uint32_t c = 0; c < 3; ++c) out[n++] = regs[kNumThreadXCs + c];
    }
    if (!vs) {
        for (uint32_t i = 0; i < 32; ++i) out[n++] = regs[kPsInputCntl0 + i];
        for (uint32_t t = 0; t < 8; ++t) out[n++] = regs[kCbColor0Info + t * 0xF];
        out[n++] = regs[reg::kSpiPsInputAddr];
        out[n++] = regs[reg::kSpiShaderColFormat];
        out[n++] = regs[kCbBlend0Control];
    }
    return n;
}

// Finds or makes the translation of one stage; false (reported once) when it cannot be made.
bool prepare_stage(const std::vector<uint32_t>& regs, gcn::ShaderKind kind, const ShaderProgram& program,
                   PreparedStage* out, const TessStage* tess = nullptr) {
    using Tess = gcn::TranslateOptions::Tess;
    const bool vs = kind == gcn::ShaderKind::Vertex, cs = kind == gcn::ShaderKind::Compute;
    const bool fetches = vs || (tess != nullptr && tess->stage == Tess::Local);  // calls a fetch shader
    const uint32_t user_sgprs = (regs[tess != nullptr ? tess->rsrc2 : cs ? kRsrc2Cs : vs ? kRsrc2Vs : kRsrc2Ps] >> 1) & 0x1Fu;
    const gcn::DrawValues draw = draw_values(regs, tess != nullptr ? tess->user_data : cs ? kUserDataCs : vs ? kUserDataVs : kUserDataPs);
    StageMemo& memo = g_memo[tess != nullptr ? 2 + static_cast<uint32_t>(tess->stage) : vs ? 0 : cs ? 2 : 1];
    uint32_t now_words[64];
    uint32_t now_count = key_words(regs, vs, cs, now_words);
    if (tess != nullptr) {  // the draw's tessellation shape
        now_words[now_count++] = regs[pm4::kVgtLsHsConfig];
        now_words[now_count++] = regs[pm4::kVgtTfParam];
        now_words[now_count++] = tess->draw->lds_bytes;
    }
    if (memo.valid && memo.program == program.hash && memo.user_sgprs == user_sgprs && memo.count == now_count &&
        std::memcmp(memo.words, now_words, now_count * 4) == 0) {
        // The same key as last time, but for the fetch program: its address (user data), and
        // that the words there are still its own.
        bool same = true;
        if (fetches && memo.fetch_src >= 0) {
            const uint32_t src = static_cast<uint32_t>(memo.fetch_src);
            same = src + 1 < user_sgprs && memo.fetch == ((static_cast<uint64_t>(draw.user_data[src + 1] & 0xFFFFu) << 32) | draw.user_data[src]) &&
                   memo.fetch_was != nullptr && fetch_there(*memo.fetch_was, memo.fetch);
        }
        if (same) {
            std::vector<uint32_t> words;
            words.reserve(64);
            for (const auto& t : *memo.entries) {
                if (gcn::evaluate_loads(*t, draw, words, nullptr) && gcn::matches(*t, draw, words)) {
                    if (out != nullptr) *out = PreparedStage{t.get(), draw, std::move(words), program.hash};
                    return true;
                }
            }
        }
    }
    memo.valid = false;
    Key key{kind, program.hash, 0, user_sgprs, {}};
    uint64_t fetch_address = 0;
    const FetchProgram* fetch = nullptr;
    key.inputs.reserve(96);
    gcn::TranslateOptions options;
    options.kind = kind;
    options.program = program.hash;
    options.user_sgprs = std::min<uint32_t>(user_sgprs, 16);
    options.descriptor_set = vs || cs ? 0 : 1;  // a pipeline gives each graphics stage its own set
    if (tess != nullptr) {
        // gcn::TranslateOptions::tess: the LS and HS as compute shaders of one HS threadgroup a
        // workgroup (no workgroup-id SGPRs, no workgroup LDS: their LDS is a buffer).
        const TessDraw& t = *tess->draw;
        options.tess = tess->stage;
        options.patches = t.patches;
        options.input_cp = t.input_cp;
        options.output_cp = t.output_cp;
        options.lds_bytes = t.lds_bytes;
        options.tf_param = t.tf_param;
        if (cs) {
            options.subgroup_size = host_subgroup_size();
            options.compute_rsrc2 = 0;
            options.threads[0] = t.patches * (tess->stage == Tess::Local ? t.input_cp : t.output_cp);
        }
        for (const uint32_t v : {static_cast<uint32_t>(tess->stage), t.patches, t.input_cp, t.output_cp, t.lds_bytes, t.tf_param}) {
            for (int b = 0; b < 4; ++b) key.inputs.push_back(static_cast<int8_t>(v >> (8 * b)));
        }
    } else if (cs) {
        options.subgroup_size = host_subgroup_size();
        // COMPUTE_PGM_RSRC2 and NUM_THREAD_FULL [15:0] of COMPUTE_NUM_THREAD_X/Y/Z.
        options.compute_rsrc2 = regs[kRsrc2Cs];
        for (uint32_t c = 0; c < 3; ++c) options.threads[c] = std::max<uint32_t>(regs[kNumThreadXCs + c] & 0xFFFFu, 1);
        for (const uint32_t v : {options.compute_rsrc2, options.threads[0], options.threads[1], options.threads[2]}) {
            for (int b = 0; b < 4; ++b) key.inputs.push_back(static_cast<int8_t>(v >> (8 * b)));
        }
    }
    if (!vs) {
        for (uint32_t i = 0; i < 32; ++i) {
            const uint32_t cntl = regs[kPsInputCntl0 + i];
            options.ps_input_location[i] = static_cast<int8_t>(cntl & 0x1Fu);
            options.ps_input_default[i] = (cntl & 0x20u) != 0 ? static_cast<int8_t>((cntl >> 8) & 3u) : int8_t{-1};
            key.inputs.push_back(options.ps_input_location[i]);
            key.inputs.push_back(options.ps_input_default[i]);
        }
        for (uint32_t t = 0; t < 8; ++t) {  // CB_COLORn_INFO.COMP_SWAP [12:11]
            options.mrt_swap[t] = static_cast<uint8_t>((regs[kCbColor0Info + t * 0xF] >> 11) & 3u);
            key.inputs.push_back(static_cast<int8_t>(options.mrt_swap[t]));
        }
        if (!cs) {  // the values loaded into the pixel shader's first registers
            options.ps_input_addr = regs[reg::kSpiPsInputAddr] & 0xFFFFu;
            key.inputs.push_back(static_cast<int8_t>(options.ps_input_addr));
            key.inputs.push_back(static_cast<int8_t>(options.ps_input_addr >> 8));
        }
        // SPI_SHADER_COL_FORMAT: four bits a target, the form its exports arrive in.
        const uint32_t col_format = regs[reg::kSpiShaderColFormat];
        for (uint32_t t = 0; t < 8; ++t) {
            using Packed = gcn::TranslateOptions::Packed;
            const uint32_t f = (col_format >> (4 * t)) & 0xFu;
            options.mrt_packed[t] = f == 5 ? Packed::Unorm : f == 6 ? Packed::Snorm : f == 7 ? Packed::Uint : f == 8 ? Packed::Sint : Packed::Half;
            key.inputs.push_back(static_cast<int8_t>(options.mrt_packed[t]));
        }
        // CB_BLEND0_CONTROL: blending on (ENABLE [30]) with a SRC1_* factor (15-18) in COLOR_SRCBLEND
        // [4:0], COLOR_DESTBLEND [12:8], ALPHA_SRCBLEND [20:16] or ALPHA_DESTBLEND [28:24].
        const uint32_t blend0 = regs[kCbBlend0Control];
        if (blend0 & (1u << 30)) {
            for (const uint32_t shift : {0u, 8u, 16u, 24u}) {
                const uint32_t factor = (blend0 >> shift) & 0x1Fu;
                options.dual_source = options.dual_source || (factor >= 15 && factor <= 18);
            }
        }
        key.inputs.push_back(options.dual_source ? 1 : 0);
    }
    try {
        const auto& prog = decoded(program);
        if (fetches) {
            fetch = fetch_program(program, prog, draw, user_sgprs, &fetch_address);
            if (fetch != nullptr) {
                options.fetch_program = &fetch->program;
                key.fetch = fetch->hash;
            }
        }
        if (const auto failed = g_failed.empty() ? g_failed.end() : g_failed.find(key); failed != g_failed.end()) {
            ++g_blocked_by[reason_kind(failed->second)];
            return false;
        }
        auto& entries = g_translations[key];
        // (Remembered for the next draw: whichever way this one ends, the key is good.)
        memo.program = program.hash;
        memo.user_sgprs = user_sgprs;
        memo.fetch = fetch_address;
        memo.fetch_was = fetch;
        memo.fetch_src = -1;
        if (fetches) {
            const auto call = g_vs_calls.find(program.hash);
            if (call != g_vs_calls.end() && call->second >= 0) memo.fetch_src = static_cast<int>(prog[static_cast<std::size_t>(call->second)].src[0]);
        }
        std::memcpy(memo.words, now_words, now_count * 4);
        memo.count = now_count;
        memo.entries = &entries;
        memo.valid = true;
        std::vector<uint32_t> words;
        words.reserve(64);
        for (const auto& t : entries) {
            if (gcn::evaluate_loads(*t, draw, words, nullptr) && gcn::matches(*t, draw, words)) {
                if (out != nullptr) *out = PreparedStage{t.get(), draw, std::move(words), program.hash};
                return true;
            }
        }
        options.draw = &draw;
        entries.push_back(std::make_unique<gcn::Translation>(gcn::translate(prog, options)));
        ++g_stats.translations;
        for (const std::string& what : entries.back()->audits) g_audits[what].insert(program.hash);
        if (out != nullptr) {
            std::vector<uint32_t> fresh;
            gcn::evaluate_loads(*entries.back(), draw, fresh, nullptr);
            *out = PreparedStage{entries.back().get(), draw, std::move(fresh), program.hash};
        }
        // PS4RL_DUMP_SPIRV=<dir>: every translation as <stage>_<program hash>_<n>.spv (the hashes of
        // PS4RL_DUMP_SHADERS and the GPU profile; check with spirv-val).
        if (const char* dir = std::getenv("PS4RL_DUMP_SPIRV"); dir != nullptr && *dir != '\0') {
            char name[80];
            std::snprintf(name, sizeof name, "%s_%016llx_%u.spv", cs ? "cs" : vs ? "vs" : "ps",
                          static_cast<unsigned long long>(program.hash), static_cast<unsigned>(g_stats.translations));
            std::ofstream out(std::filesystem::path(dir) / name, std::ios::binary);
            const auto& spv = entries.back()->spirv;
            out.write(reinterpret_cast<const char*>(spv.data()), static_cast<std::streamsize>(spv.size() * 4));
        }
        return true;
    } catch (const std::exception& e) {
        memo.valid = false;  // (the key fails from now on: the long way says so)
        const std::string reason = e.what();
        if (g_failed.emplace(key, reason).second) ++g_stats.failures;
        // Log each kind of failure once (the part before any detail in parentheses).
        const std::string kind_of = reason_kind(reason);
        ++g_blocked_by[kind_of];
        // Each program's failure once (up to 256), a pixel shader's with what the draw does with
        // it: colour formats and DB_SHADER_CONTROL (a draw exporting no colour, no depth and no
        // kill would not run it on the console).
        char key_text[24];
        std::snprintf(key_text, sizeof key_text, "%016llx ", static_cast<unsigned long long>(program.hash));
        if (g_reasons.size() < 256 && g_reasons.insert(key_text + kind_of).second) {
            char state[256] = "";
            if (!cs && !vs) {
                std::snprintf(state, sizeof state, " [col_format 0x%x, db_shader_control 0x%x]", regs[pm4::kSpiShaderZFormat + 1],
                              regs[pm4::kDbShaderControl]);
            }
            std::string user = " user data:";  // (what the draw passed: a table pointer of 0 is the title's or ours)
            for (uint32_t i = 0; i < user_sgprs && i < 16; ++i) {
                char w[12];
                std::snprintf(w, sizeof w, " %x", draw.user_data[i]);
                user += w;
            }
            if (reason.find("not readable") != std::string::npos) std::strncat(state, user.c_str(), sizeof state - std::strlen(state) - 1);
            std::fprintf(stderr, "[ps4] GPU: %s shader at 0x%llx (%016llx) not translated: %s%s\n", cs ? "compute" : vs ? "vertex" : "pixel",
                         static_cast<unsigned long long>(program.address), static_cast<unsigned long long>(program.hash),
                         reason.c_str(), state);
        }
        return false;
    }
}

// Readable regions found by VirtualQuery, re-checked after a second: VirtualQuery is slow in a
// relinked title's address space (tens of milliseconds a call), and tables are read every draw.
struct Region {
    uint64_t begin, end;
    uint64_t checked;  // coarse_ms()
};
FastMutex g_region_lock;
auto& g_regions = *new std::vector<Region>();
constexpr uint64_t kRegionTtl = 1000;  // ms
constexpr std::size_t kMaxRegions = 256;

}  // namespace

// Milliseconds, cheaply (the high-resolution clock was a few percent of recording: draws ask
// for every table they read).
uint64_t coarse_ms() {
#if defined(_WIN32)
    return GetTickCount64();
#else
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());
#endif
}

bool guest_readable(uint64_t address, uint64_t bytes) {
    if (address == 0 || bytes == 0 || address + bytes < address) return false;
    const uint64_t end = address + bytes;
    const uint64_t now = coarse_ms();
    // Each thread's last hit first (draws read the same tables again and again), then the
    // shared list.
    thread_local Region last_hit{0, 0, 0};
    if (last_hit.begin <= address && end <= last_hit.end && now - last_hit.checked < kRegionTtl) return true;
    {
        const std::lock_guard<FastMutex> guard(g_region_lock);
        for (const Region& r : g_regions) {
            if (r.begin <= address && end <= r.end && now - r.checked < kRegionTtl) {
                last_hit = r;
                return true;
            }
        }
    }
#if defined(_WIN32)
    // (Regions of one allocation differ in protection where the guest watch made units
    // read-only; the next few readable regions are taken in too (up to 64 MiB on), so one entry
    // covers more than one unit.)
    // (Pages the guest watch keeps inaccessible for the GPU's shadows are readable: a read
    // fetches them.)
    auto readable = [](const MEMORY_BASIC_INFORMATION& m) {
        if (m.State != MEM_COMMIT || (m.Protect & PAGE_GUARD) != 0) return false;
        if ((m.Protect & PAGE_NOACCESS) == 0) return true;
        const auto at = reinterpret_cast<uint64_t>(m.BaseAddress);
        return ps4::libkernel::guest_watch::owned_since(at, at + m.RegionSize, ~uint64_t{0});
    };
    uint64_t at = address, first = 0, last = 0;
    while (at < end) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(reinterpret_cast<const void*>(static_cast<uintptr_t>(at)), &mbi, sizeof mbi) == 0) return false;
        if (!readable(mbi)) return false;
        if (first == 0) first = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        at = last = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    }
    for (int more = 0; more < 4 && last < end + (64ull << 20); ++more) {  // (a few: VirtualQuery can be slow)
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(reinterpret_cast<const void*>(static_cast<uintptr_t>(last)), &mbi, sizeof mbi) == 0 || !readable(mbi)) break;
        last = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    }
    last_hit = Region{first, last, now};
    const std::lock_guard<FastMutex> guard(g_region_lock);
    const auto stale = std::remove_if(g_regions.begin(), g_regions.end(),
                                      [&](const Region& r) { return now - r.checked >= kRegionTtl; });
    g_regions.erase(stale, g_regions.end());
    if (g_regions.size() >= kMaxRegions) g_regions.erase(g_regions.begin());
    g_regions.push_back({first, last, now});
    return true;
#else
    // Other hosts: no check yet. Table pointers come from the title's own GPU state.
    return true;
#endif
}

// PS4RL_TRACE_TESS=1: each distinct (LS, HS, domain shader) of a tessellated draw once, with
// the registers that shape it (docs/gpu.md); with PS4RL_DUMP_SHADERS their programs are written
// as ls_ / hs_ / vs_<hash>.bin. (Called with g_lock held.)
void trace_tessellation(const std::vector<uint32_t>& regs) {
    static const bool on = [] {
        const char* v = std::getenv("PS4RL_TRACE_TESS");
        return v != nullptr && *v != '\0' && *v != '0';
    }();
    if (!on) return;
    static std::set<std::tuple<uint64_t, uint64_t, uint64_t>> seen;
    try {
        const auto& ls = shader_at(ShaderStage::Local, shader_address(regs[pm4::kSpiShaderPgmLoLs], regs[pm4::kSpiShaderPgmLoLs + 1]));
        const auto& hs = shader_at(ShaderStage::Hull, shader_address(regs[pm4::kSpiShaderPgmLoHs], regs[pm4::kSpiShaderPgmLoHs + 1]));
        const auto& ds = shader_at(ShaderStage::Vertex, shader_address(regs[pm4::kSpiShaderPgmLoVs], regs[pm4::kSpiShaderPgmLoVs + 1]));
        if (!seen.insert({ls.hash, hs.hash, ds.hash}).second || seen.size() > 64) return;
        std::string user;
        char item[24];
        for (uint32_t i = 0; i < 16; ++i) {
            std::snprintf(item, sizeof item, " %08x", regs[pm4::kSpiShaderPgmLoHs + 4 + i]);
            user += item;
        }
        std::fprintf(stderr,
                     "[ps4] tessellation: ls %016llx (%u dwords) hs %016llx (%u dwords) ds %016llx (%u dwords): stages 0x%x prim %u "
                     "LS_HS_CONFIG 0x%x TF_PARAM 0x%x min/max tess %g/%g RSRC1/2 LS 0x%x/0x%x RSRC2 HS 0x%x RSRC2 VS 0x%x; HS user data%s\n",
                     static_cast<unsigned long long>(ls.hash), static_cast<unsigned>(ls.code.size()), static_cast<unsigned long long>(hs.hash),
                     static_cast<unsigned>(hs.code.size()), static_cast<unsigned long long>(ds.hash), static_cast<unsigned>(ds.code.size()),
                     regs[pm4::kVgtShaderStagesEn], regs[0xC242] & 0x3Fu, regs[pm4::kVgtLsHsConfig], regs[pm4::kVgtTfParam],
                     std::bit_cast<float>(regs[pm4::kVgtHosMaxTessLevel + 1]), std::bit_cast<float>(regs[pm4::kVgtHosMaxTessLevel]),
                     regs[pm4::kSpiShaderPgmLoLs + 2], regs[pm4::kSpiShaderPgmLoLs + 3], regs[pm4::kSpiShaderPgmLoHs + 3],
                     regs[pm4::kSpiShaderPgmLoVs + 3], user.c_str());
    } catch (const std::exception& e) {
        static int said = 0;
        if (said++ < 4) std::fprintf(stderr, "[ps4] tessellation: %s\n", e.what());
    }
}

bool prepare_draw_shaders(const std::vector<uint32_t>& regs, PreparedDraw* prepared) {
    const std::lock_guard<FastMutex> guard(g_lock);
    const auto start = Clock::now();
    bool ok = true;
    // VGT_SHADER_STAGES_EN: LS_EN [1:0], HS_EN 2, ES_EN [4:3], GS_EN 5, VS_EN [7:6]. LS -> HS ->
    // a domain shader in the VS stage (0x45) is drawn with Vulkan's tessellation (docs/gpu.md,
    // "Tessellation"); geometry shaders (ES / GS) are not translated yet: such a draw is blocked,
    // not drawn with its last stage alone.
    const uint32_t stages = regs[pm4::kVgtShaderStagesEn];
    const bool tessellated = (stages & 0x3Fu) == 0x05u && ((stages >> 6) & 3u) == 1u;
    if ((stages & 0x7u) != 0) trace_tessellation(regs);
    if ((stages & 0x3Fu) != 0 && !(tessellated && host_tessellation())) {
        ++g_blocked_by[(stages & 0x38u) != 0 ? "geometry shaders (ES / GS stages) are not rendered yet"
                       : tessellated         ? "tessellation: the GPU has no tessellation shaders"
                                             : "tessellation (LS / HS stages) in this combination is not rendered yet"];
        ++g_stats.draws_blocked;
        return false;
    }
    TessDraw tess;
    if (tessellated) {
        // VGT_LS_HS_CONFIG: NUM_PATCHES [7:0], HS_NUM_INPUT_CP [13:8], HS_NUM_OUTPUT_CP [19:14];
        // RSRC2_LS.LDS_SIZE [15:7] in 512-byte units; OC_LDS_EN (bit 7 of RSRC2_HS and of
        // RSRC2_VS): HS outputs in the off-chip buffer, not modelled.
        const uint32_t cfg = regs[pm4::kVgtLsHsConfig];
        tess.on = true;
        tess.patches = std::max<uint32_t>(cfg & 0xFFu, 1);
        tess.input_cp = std::max<uint32_t>((cfg >> 8) & 0x3Fu, 1);
        tess.output_cp = std::max<uint32_t>((cfg >> 14) & 0x3Fu, 1);
        tess.lds_bytes = ((regs[pm4::kSpiShaderPgmLoLs + 3] >> 7) & 0x1FFu) * 512;
        tess.tf_param = regs[pm4::kVgtTfParam];
        tess.max_level = std::bit_cast<float>(regs[pm4::kVgtHosMaxTessLevel]);
        tess.min_level = std::bit_cast<float>(regs[pm4::kVgtHosMaxTessLevel + 1]);
        const bool off_chip = ((regs[pm4::kSpiShaderPgmLoHs + 3] | regs[pm4::kSpiShaderPgmLoVs + 3]) & 0x80u) != 0;
        if (off_chip || tess.lds_bytes == 0) {
            ++g_blocked_by[off_chip ? "tessellation with off-chip HS outputs is not rendered yet" : "tessellation without LDS"];
            ++g_stats.draws_blocked;
            return false;
        }
    }
    try {
        if (tessellated) {
            using Tess = gcn::TranslateOptions::Tess;
            const TessStage ls{Tess::Local, pm4::kSpiShaderPgmLoLs + 3, pm4::kSpiShaderPgmLoLs + 4, &tess};
            const TessStage hs{Tess::Hull, pm4::kSpiShaderPgmLoHs + 3, pm4::kSpiShaderPgmLoHs + 4, &tess};
            ok = prepare_stage(regs, gcn::ShaderKind::Compute,
                               shader_at(ShaderStage::Local, shader_address(regs[pm4::kSpiShaderPgmLoLs], regs[pm4::kSpiShaderPgmLoLs + 1])),
                               prepared != nullptr ? &prepared->ls : nullptr, &ls);
            ok = prepare_stage(regs, gcn::ShaderKind::Compute,
                               shader_at(ShaderStage::Hull, shader_address(regs[pm4::kSpiShaderPgmLoHs], regs[pm4::kSpiShaderPgmLoHs + 1])),
                               prepared != nullptr ? &prepared->hs : nullptr, &hs) && ok;
            if (prepared != nullptr) prepared->tess = tess;
        }
        const TessStage domain{gcn::TranslateOptions::Tess::Domain, kRsrc2Vs, kUserDataVs, &tess};
        const auto& vs = shader_at(ShaderStage::Vertex, shader_address(regs[pm4::kSpiShaderPgmLoVs], regs[pm4::kSpiShaderPgmLoVs + 1]));
        ok = prepare_stage(regs, gcn::ShaderKind::Vertex, vs, prepared != nullptr ? &prepared->vs : nullptr, tessellated ? &domain : nullptr) && ok;
        const uint64_t ps_address = shader_address(regs[pm4::kSpiShaderPgmLoPs], regs[pm4::kSpiShaderPgmLoPs + 1]);
        if (ps_address != 0) {
            ok = prepare_stage(regs, gcn::ShaderKind::Pixel, shader_at(ShaderStage::Pixel, ps_address),
                               prepared != nullptr ? &prepared->ps : nullptr) && ok;
        }
    } catch (const std::exception&) {
        ok = false;  // the program itself is not readable: count_draw reports that loudly
    }
    ++(ok ? g_stats.draws_ready : g_stats.draws_blocked);
    // PS4RL_TRACE_DRAWS=<n>: the first n distinct render states, for studying what titles draw.
    static const long trace_limit = [] {
        const char* v = std::getenv("PS4RL_TRACE_DRAWS");
        return v != nullptr ? std::strtol(v, nullptr, 10) : 0L;
    }();
    if (trace_limit > 0) {
        static auto& seen = *new std::set<std::string>();
        const std::string line = describe(decode_render_state(regs));
        if (static_cast<long>(seen.size()) < trace_limit && seen.insert(line).second) {
            std::fprintf(stderr, "[ps4] draw %s: %s\n", ok ? "ready" : "blocked", line.c_str());
        }
    }
    g_stats.nanoseconds += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
    return ok;
}

bool prepare_dispatch_shader(const std::vector<uint32_t>& regs, PreparedStage* prepared) {
    const std::lock_guard<FastMutex> guard(g_lock);
    try {
        const auto& cs = shader_at(ShaderStage::Compute, shader_address(regs[pm4::kComputePgmLo], regs[pm4::kComputePgmLo + 1]));
        return prepare_stage(regs, gcn::ShaderKind::Compute, cs, prepared);
    } catch (const std::exception&) {
        return false;  // the program itself is not readable: count_dispatch reports that loudly
    }
}

DrawShaderStats draw_shader_stats() {
    const std::lock_guard<FastMutex> guard(g_lock);
    DrawShaderStats s = g_stats;
    s.top_blockers.assign(g_blocked_by.begin(), g_blocked_by.end());
    std::sort(s.top_blockers.begin(), s.top_blockers.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    if (s.top_blockers.size() > 5) s.top_blockers.resize(5);
    for (const auto& [what, programs] : g_audits) s.audits.emplace_back(what, std::make_pair(uint64_t{programs.size()}, *programs.begin()));
    return s;
}

}  // namespace ps4::gnm
