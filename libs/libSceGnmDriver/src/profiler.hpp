// Sampling profiler for the GPU threads (diagnostic, PS4RL_PROFILE=1).
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace ps4::gnm::profiler {

/// With PS4RL_PROFILE=1 (Windows): samples the calling thread (reported as `name`) about every millisecond from a
/// thread of its own - its program counter and call stack, unwound through the unwind tables
/// of the code it runs - until the process ends. Otherwise does nothing.
void sample_this_thread(const std::string& name);

/// Per sampled thread, a line "thread <name>, N samples" and the `count` functions most
/// samples were in since the last call, most first, as lines
/// "self S% incl I% <module>+0x<offset of the function's start>" (self: the sample's own
/// function; incl: anywhere on its stack). Empty without samples.
std::vector<std::string> take_report(std::size_t count);

}  // namespace ps4::gnm::profiler
