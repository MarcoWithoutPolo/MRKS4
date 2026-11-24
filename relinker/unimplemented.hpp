#pragma once
// Loud-failure helper for relinker stages that are not written yet.
// Mirrors PS4_UNIMPLEMENTED in libs/common: never produce a half-valid output silently.

#include <cstdio>
#include <stdexcept>
#include <string>

namespace ps4rl {

[[noreturn]] inline void relinker_unimplemented(const std::string& what) {
    const std::string msg = "UNIMPLEMENTED: relinker::" + what;
    std::fprintf(stderr, "[ps4-relinker] %s\n", msg.c_str());
    std::fflush(stderr);
    throw std::runtime_error(msg);
}

}  // namespace ps4rl
