#pragma once
// Runs Khronos' SPIR-V validator (spirv-val, from the Vulkan SDK) on a module built by a test.
//
// CMake finds spirv-val (VULKAN_SDK, PATH, or C:/VulkanSDK/<version>/Bin) and passes its path
// as PS4RL_SPIRV_VAL. Without it, validate() says so and returns "unavailable"; configure with
// -DPS4RL_REQUIRE_SPIRV_VAL=ON to make a missing validator an error instead.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace spirv_test {

inline bool validator_available() {
#ifdef PS4RL_SPIRV_VAL
    return true;
#else
    return false;
#endif
}

/// "" when the module is valid for Vulkan 1.1; otherwise the validator's message.
inline std::string validate(const std::vector<uint32_t>& words, const std::string& tag) {
#ifndef PS4RL_SPIRV_VAL
    (void)words;
    std::fprintf(stderr, "[spirv] %s: spirv-val not found at configure time, module not validated\n", tag.c_str());
    return "unavailable";
#else
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "ps4rl_spirv_test";
    fs::create_directories(dir);
    const fs::path module = dir / (tag + ".spv");
    const fs::path log = dir / (tag + ".log");
    {
        std::ofstream out(module, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(words.data()), static_cast<std::streamsize>(words.size() * 4));
    }
    // cmd.exe needs the whole command quoted once more when it starts with a quoted path.
    std::string cmd = std::string("\"") + PS4RL_SPIRV_VAL + "\" --target-env vulkan1.1 \"" + module.string() +
                      "\" > \"" + log.string() + "\" 2>&1";
#ifdef _WIN32
    cmd = "\"" + cmd + "\"";
#endif
    const int rc = std::system(cmd.c_str());
    std::ifstream in(log);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (rc == 0) return "";
    return text.empty() ? "spirv-val failed (exit " + std::to_string(rc) + ")" : text;
#endif
}

}  // namespace spirv_test
