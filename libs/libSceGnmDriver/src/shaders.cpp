// Shader programs the title binds (see shaders.hpp).

#include "shaders.hpp"

#include "draw_shaders.hpp"
#include "ps4/fast_lock.h"

#include "ps4/gcn.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace ps4::gnm {
namespace {

FastMutex g_lock;
// Never destroyed (process-lifetime, like the GPU queues).
struct ProgramKeyHash {
    std::size_t operator()(const std::pair<ShaderStage, uint64_t>& k) const {
        const uint64_t h = (k.second ^ static_cast<uint64_t>(k.first) << 1) * 0x9E3779B97F4A7C15ull;
        return static_cast<std::size_t>(h ^ (h >> 31));
    }
};
// The programs seen at one address (never destroyed: references to them are held), the one
// there at the last look, and when all of its words were last compared (coarse_ms).
struct Slot {
    std::vector<std::unique_ptr<ShaderProgram>> seen;
    ShaderProgram* current = nullptr;
    uint64_t compared = 0;
};
auto& g_programs = *new std::unordered_map<std::pair<ShaderStage, uint64_t>, Slot, ProgramKeyHash>();
std::size_t g_seen = 0;
uint64_t g_replaced = 0;

uint64_t fnv1a(const std::vector<uint32_t>& code) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t w : code) {
        for (int b = 0; b < 4; ++b) {
            h ^= (w >> (8 * b)) & 0xFFu;
            h *= 0x100000001b3ull;
        }
    }
    return h;
}

void dump(const ShaderProgram& p) {
    const char* dir = std::getenv("PS4RL_DUMP_SHADERS");
    if (dir == nullptr || *dir == '\0') return;
    char name[64];
    std::snprintf(name, sizeof name, "%s_%016llx.bin", stage_name(p.stage), static_cast<unsigned long long>(p.hash));
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const auto path = std::filesystem::path(dir) / name;
    if (std::filesystem::exists(path, ec)) return;
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(p.code.data()), static_cast<std::streamsize>(p.code.size() * 4));
    if (!out) std::fprintf(stderr, "[ps4] cannot write shader dump %s\n", path.string().c_str());
}

}  // namespace

const char* stage_name(ShaderStage stage) {
    switch (stage) {
        case ShaderStage::Vertex: return "vs";
        case ShaderStage::Pixel: return "ps";
        case ShaderStage::Compute: return "cs";
        case ShaderStage::Local: return "ls";
        case ShaderStage::Hull: return "hs";
    }
    return "?";
}

bool same_program(const ShaderProgram& p, const uint32_t* words, bool whole) {
    const std::size_t n = p.code.size();
    if (whole || n <= 8) return std::memcmp(words, p.code.data(), n * 4) == 0;
    const std::size_t at[8] = {0, 1, n / 5, 2 * n / 5, 3 * n / 5, 4 * n / 5, n - 2, n - 1};
    for (const std::size_t i : at) {
        if (words[i] != p.code[i]) return false;
    }
    return true;
}

const ShaderProgram& shader_at(ShaderStage stage, uint64_t address) {
    const std::lock_guard<FastMutex> guard(g_lock);
    auto& slot = g_programs[{stage, address}];
    // Guest addresses are host pointers (gpu.hpp).
    const auto* words = reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(address));
    const uint64_t now = coarse_ms();
    if (slot.current != nullptr) {
        const bool whole = now - slot.compared >= kWholeCompareMs;
        if (guest_readable(address, slot.current->code.size() * 4) && same_program(*slot.current, words, whole)) {
            if (whole) slot.compared = now;
            return *slot.current;
        }
        // Other words lie there now: a program seen there before, or a new one (below).
        ++g_replaced;
        const ShaderProgram* const was = slot.current;
        slot.current = nullptr;
        for (const auto& p : slot.seen) {
            if (p.get() != was && guest_readable(address, p->code.size() * 4) && same_program(*p, words, true)) {
                slot.current = p.get();
                slot.compared = now;
                return *slot.current;
            }
        }
    }
    if (address == 0 || address % 256 != 0) {
        if (slot.seen.empty()) g_programs.erase({stage, address});
        throw std::runtime_error(std::string(stage_name(stage)) + " shader address " + std::to_string(address) +
                                 " is not a 256-byte aligned program");
    }
    std::size_t n = 0;
    try {
        std::size_t dwords = 0;
        for (const auto& in : gcn::decode_program(words, kMaxShaderDwords)) dwords += in.size;
        n = dwords - 1;  // index of the final S_ENDPGM
    } catch (const std::exception&) {
        // Not decodable: the first S_ENDPGM word ends it (translation will report the cause).
        while (n < kMaxShaderDwords && words[n] != kSEndpgm) ++n;
    }
    if (n >= kMaxShaderDwords) {
        if (slot.seen.empty()) g_programs.erase({stage, address});
        throw std::runtime_error(std::string(stage_name(stage)) + " shader at " + std::to_string(address) +
                                 ": no S_ENDPGM within " + std::to_string(kMaxShaderDwords) + " dwords");
    }
    auto p = std::make_unique<ShaderProgram>();
    p->stage = stage;
    p->address = address;
    p->code.assign(words, words + n + 1);
    p->hash = fnv1a(p->code);
    dump(*p);
    slot.seen.push_back(std::move(p));
    slot.current = slot.seen.back().get();
    slot.compared = now;
    ++g_seen;
    return *slot.current;
}

std::size_t shaders_seen() {
    const std::lock_guard<FastMutex> guard(g_lock);
    return g_seen;
}

uint64_t shaders_replaced() {
    const std::lock_guard<FastMutex> guard(g_lock);
    return g_replaced;
}

}  // namespace ps4::gnm
