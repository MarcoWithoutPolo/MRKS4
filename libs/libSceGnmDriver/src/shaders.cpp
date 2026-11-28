// Shader programs the title binds (see shaders.hpp).

#include "shaders.hpp"

#include "ps4/fast_lock.h"

#include "ps4/gcn.h"

#include <cstdio>
#include <cstdlib>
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
auto& g_programs = *new std::unordered_map<std::pair<ShaderStage, uint64_t>, std::unique_ptr<ShaderProgram>, ProgramKeyHash>();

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
    }
    return "?";
}

const ShaderProgram& shader_at(ShaderStage stage, uint64_t address) {
    const std::lock_guard<FastMutex> guard(g_lock);
    auto& slot = g_programs[{stage, address}];
    if (slot != nullptr) return *slot;
    if (address == 0 || address % 256 != 0) {
        g_programs.erase({stage, address});
        throw std::runtime_error(std::string(stage_name(stage)) + " shader address " + std::to_string(address) +
                                 " is not a 256-byte aligned program");
    }
    // Guest addresses are host pointers (gpu.hpp).
    const auto* words = reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(address));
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
        g_programs.erase({stage, address});
        throw std::runtime_error(std::string(stage_name(stage)) + " shader at " + std::to_string(address) +
                                 ": no S_ENDPGM within " + std::to_string(kMaxShaderDwords) + " dwords");
    }
    auto p = std::make_unique<ShaderProgram>();
    p->stage = stage;
    p->address = address;
    p->code.assign(words, words + n + 1);
    p->hash = fnv1a(p->code);
    dump(*p);
    slot = std::move(p);
    return *slot;
}

std::size_t shaders_seen() {
    const std::lock_guard<FastMutex> guard(g_lock);
    return g_programs.size();
}

}  // namespace ps4::gnm
