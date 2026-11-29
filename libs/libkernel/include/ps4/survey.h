#pragma once
// Survey mode (docs/survey.md): one run of a title lists many blockers instead of stopping at
// the first. Off by default; PS4RL_SURVEY=1 turns it on. While on, a PS4_UNIMPLEMENTED stub
// reached from the guest, or an unresolved import's stub, is logged, counted here and answered
// with a made-up failure value (ps4::kSurveyFailure, nullptr, false or -1.0) instead of
// aborting. Anything else (real errors, crashes) still stops the process.
//
// libkernel owns the one process-wide hit table; the other libraries reach it through the
// ps4_survey_* exports declared in ps4/common.hpp.
//
// Environment:
//   PS4RL_SURVEY            set and not "0": survey mode on
//   PS4RL_SURVEY_FILE       summary path (default: ps4rl_survey.txt in the working folder)
//   PS4RL_SURVEY_INTERVAL   seconds between summary rewrites while running (default 5, 0: off)

#include <cstdint>
#include <string>

#include "ps4/common.hpp"

namespace ps4::libkernel::survey {

/// Whether survey mode is on (PS4RL_SURVEY, read once).
PS4_API bool enabled();
/// Overrides PS4RL_SURVEY (unit tests).
PS4_API void set_enabled(bool on);

/// Called by ps4_start before the guest runs: when survey mode is on, prints the banner,
/// writes the summary at exit and every PS4RL_SURVEY_INTERVAL seconds.
PS4_API void start();

/// Adds the crash hook (Windows: a vectored exception handler, last in the chain, so
/// guest_watch's handler still takes its own faults first). It writes the summary when an
/// exception that kills the process (access violation, illegal instruction, ...) comes in and
/// lets handling go on unchanged. start() calls it. False where there is none.
PS4_API bool install_crash_handler();

/// The crash hook's work: when survey mode is on, writes the summary with the reason
/// "crash: <code> at <address>" - the first time, and later only if calls were recorded since.
/// Returns whether it wrote. Does nothing when survey mode is off.
PS4_API bool crash(std::uint32_t code, std::uint64_t address);
/// How many times crash() wrote the summary (unit tests).
PS4_API std::uint64_t crash_writes();

/// Records one call let through to the guest. `key` is "lib::name (NID)"; `entry` is the
/// guest entry point it was reached through (empty or equal to the name: not shown).
PS4_API void record(const std::string& key, const std::string& kind, const std::string& entry);

/// Calls recorded for `key` ("lib::name (NID)"), 0 if never.
PS4_API std::uint64_t hits(const std::string& key);
/// Number of distinct functions recorded.
PS4_API std::size_t distinct();
/// Forgets every recorded hit (unit tests).
PS4_API void reset();

/// The summary text: functions in first-seen order and by hit count, with the warning that
/// everything after the first hit is unreliable.
PS4_API std::string summary(const std::string& reason);
/// Where the summary file goes (PS4RL_SURVEY_FILE or ps4rl_survey.txt).
PS4_API std::string summary_path();
/// Writes summary(reason) to summary_path() (via a temporary file, so a reader never sees
/// half of it). Returns false if it could not be written.
PS4_API bool write_summary(const std::string& reason);

}  // namespace ps4::libkernel::survey
