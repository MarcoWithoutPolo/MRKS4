#pragma once
// Shared, header-only infrastructure for the native PS4 replacement libraries:
//   * PS4_API        - export/import a function from a library DLL/.so
//   * PS4_SYSV_ABI   - guest code calls us with the System V x86-64 ABI (also on Windows)
//   * PS4_UNIMPLEMENTED(lib, name, nid) - the loud-failure rule (see AGENTS.md)
//   * ps4::guest_call - the only way a guest entry point may call native code
//   * PS4_REGISTER_NID / PS4_REGISTER_STUB - per-library NID -> function table
//
// Two layers per PS4 function:
//
//   namespace ps4::libkernel {                          // native C++ API, host ABI.
//   int32_t sceKernelUsleep(uint32_t us) { ... }        // May throw; unit tests call this.
//   }
//   extern "C" PS4_API int32_t PS4_SYSV_ABI sceKernelUsleep(uint32_t us) {   // guest entry
//       return ps4::guest_call<&ps4::libkernel::sceKernelUsleep>("sceKernelUsleep", us);
//   }
//   PS4_REGISTER_NID("<nid>", "sceKernelUsleep", sceKernelUsleep);
//
// Why: C++ exceptions must never unwind through sysv_abi frames or translated guest code.
// Guest frames have no unwind info, and MinGW GCC's unwinder crashes on sysv_abi frames.
// guest_call catches in a non-inlined host-ABI frame, logs, and aborts the process.
//
// Survey mode (PS4RL_SURVEY=1, off by default; docs/survey.md): to list many blockers in one
// run, a PS4_UNIMPLEMENTED stub reached through guest_call is logged, counted by libkernel and
// answered with a made-up failure value (ps4::kSurveyFailure / nullptr) instead of aborting.
// Every other exception still aborts. Only the first hit of a survey run is trustworthy.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

// ---------------------------------------------------------------------------
// Export / calling convention
// ---------------------------------------------------------------------------
#if defined(_WIN32)
#  if defined(PS4_BUILDING_LIBRARY)
#    define PS4_API __declspec(dllexport)
#  else
#    define PS4_API __declspec(dllimport)
#  endif
#else
#  define PS4_API __attribute__((visibility("default")))
#endif

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#  define PS4_SYSV_ABI __attribute__((sysv_abi))
#else
// MSVC cl.exe has no sysv_abi; CMake warns. Functions still build for unit tests.
#  define PS4_SYSV_ABI
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#  define PS4_NOINLINE __declspec(noinline)
#else
#  define PS4_NOINLINE __attribute__((noinline))
#endif

// Generic success code returned by most SCE functions.
#define PS4_OK 0

// libkernel exports (process-wide state shared by every library DLL). Every library links
// libkernel (cmake/Ps4Library.cmake), so the inline code below may call them.
#if defined(_WIN32)
#  if defined(PS4_BUILDING_LIBKERNEL)
#    define PS4_KERNEL_API __declspec(dllexport)
#  else
#    define PS4_KERNEL_API __declspec(dllimport)
#  endif
#else
#  define PS4_KERNEL_API __attribute__((visibility("default")))
#endif

extern "C" {
/// Non-zero when survey mode is on (PS4RL_SURVEY set, not "0"). Host ABI, never throws.
PS4_KERNEL_API int ps4_survey_enabled(void);
/// Records one call let through to the guest: `library`::`function` (`nid`), reached via the
/// guest entry `entry` (may equal `function`). `library` may be null when `function` already
/// is the full "lib::name (NID)" text (unresolved imports). Host ABI, never throws.
PS4_KERNEL_API void ps4_survey_hit(const char* library, const char* function, const char* nid,
                                   const char* entry);
/// Writes the survey summary now (`reason` goes into its header). Host ABI, never throws.
PS4_KERNEL_API void ps4_survey_flush(const char* reason);
}

/// Placeholder until the NID for a hand-written function is confirmed from the NID
/// database. tools/gen_stubs.py reports the real value; check_repo.py warns on it.
#define PS4_NID_PENDING "nid-pending"

namespace ps4 {

// ---------------------------------------------------------------------------
// Loud failure
// ---------------------------------------------------------------------------
/// Thrown by PS4_UNIMPLEMENTED instead of a plain std::runtime_error when survey mode is on,
/// so guest_call can tell "not implemented" from a real error. Same message, same base class.
class SurveyUnimplemented : public std::runtime_error {
public:
    SurveyUnimplemented(const std::string& what, const char* lib, const char* fn, const char* id)
        : std::runtime_error(what), library(lib), function(fn), nid(id) {}
    const char* library;   ///< string literals from PS4_UNIMPLEMENTED (static storage)
    const char* function;
    const char* nid;
};

[[noreturn]] inline void unimplemented(const char* library, const char* function, const char* nid) {
    const std::string msg =
        std::string("UNIMPLEMENTED: ") + library + "::" + function + " (" + nid + ")";
    if (ps4_survey_enabled() != 0) throw SurveyUnimplemented(msg, library, function, nid);
    std::fprintf(stderr, "[ps4] %s\n", msg.c_str());
    std::fflush(stderr);
    throw std::runtime_error(msg);
}

// ---------------------------------------------------------------------------
// Survey mode: the value a let-through stub returns
// ---------------------------------------------------------------------------
/// What a survey-mode stub returns to the guest for integer results: 0xBAD5BAD5 as int32,
/// sign-extended for 64-bit results. Negative, and deliberately NOT any PS4 error code (those
/// are 0x80xxxxxx) or errno value, so it is recognisable in a debugger or a log.
inline constexpr std::int32_t kSurveyFailure = static_cast<std::int32_t>(0xBAD5BAD5u);

/// True for return types survey mode can make up a failure value for.
template <typename R>
inline constexpr bool kSurveyCanFail = std::is_void_v<R> || std::is_pointer_v<R> ||
                                       std::is_arithmetic_v<R> || std::is_enum_v<R>;

/// The failure value for return type R: nothing, nullptr, false, kSurveyFailure (converted),
/// or -1.0 for floating-point results.
template <typename R>
R survey_failure() noexcept {
    if constexpr (std::is_void_v<R>) {
        return;
    } else if constexpr (std::is_pointer_v<R>) {
        return nullptr;
    } else if constexpr (std::is_same_v<R, bool>) {
        return false;
    } else if constexpr (std::is_floating_point_v<R>) {
        return static_cast<R>(-1);
    } else if constexpr (std::is_enum_v<R>) {
        return static_cast<R>(static_cast<std::underlying_type_t<R>>(std::int64_t{kSurveyFailure}));
    } else {
        return static_cast<R>(std::int64_t{kSurveyFailure});  // sign-extended
    }
}

// ---------------------------------------------------------------------------
// Guest boundary
// ---------------------------------------------------------------------------
[[noreturn]] inline void guest_fatal(const char* function, const char* what) noexcept {
    std::fprintf(stderr, "[ps4] FATAL: %s: %s\n", function, what);
    std::fflush(stderr);
    if (ps4_survey_enabled() != 0) ps4_survey_flush("stopped by the FATAL error above");
    std::abort();
}

/// Calls the native implementation `Impl` from a guest (sysv_abi) entry point.
/// No exception ever leaves this frame: it is logged and the process aborts. In survey mode a
/// PS4_UNIMPLEMENTED stub is recorded and answered with survey_failure<R>() instead.
template <auto Impl, typename... Args>
PS4_NOINLINE auto guest_call(const char* function, Args... args) noexcept
    -> decltype(Impl(args...)) {
    using R = decltype(Impl(args...));
    try {
        return Impl(args...);
    } catch (const SurveyUnimplemented& e) {
        if constexpr (kSurveyCanFail<R>) {
            ps4_survey_hit(e.library, e.function, e.nid, function);
            return survey_failure<R>();
        } else {
            guest_fatal(function, e.what());  // no failure value to make up for this type
        }
    } catch (const std::exception& e) {
        guest_fatal(function, e.what());
    } catch (...) {
        guest_fatal(function, "unknown C++ exception");
    }
}

// ---------------------------------------------------------------------------
// NID registry (one per shared library: symbols are hidden by default)
// ---------------------------------------------------------------------------
struct NidEntry {
    const char* nid;          ///< 11-character NID, or PS4_NID_PENDING
    const char* name;         ///< PS4 symbol name
    const char* export_name;  ///< C symbol exported by the DLL/.so
    void* address;            ///< function address
    bool implemented;         ///< false for PS4_UNIMPLEMENTED stubs
};

inline std::vector<NidEntry>& nid_registry() {
    static std::vector<NidEntry> entries;
    return entries;
}

struct NidRegistrar {
    explicit NidRegistrar(const NidEntry& e) { nid_registry().push_back(e); }
};

}  // namespace ps4

#define PS4_UNIMPLEMENTED(library, function, nid) ::ps4::unimplemented(library, function, nid)

#define PS4_DETAIL_CONCAT2(a, b) a##b
#define PS4_DETAIL_CONCAT(a, b) PS4_DETAIL_CONCAT2(a, b)
#define PS4_DETAIL_REGISTER(nid, name, fn, implemented)                                  \
    static const ::ps4::NidRegistrar PS4_DETAIL_CONCAT(ps4_nid_registrar_, __LINE__){     \
        ::ps4::NidEntry{nid, name, #fn, reinterpret_cast<void*>(&fn), implemented}}

/// Register a real implementation. tools/gen_stubs.py will not generate a stub for it.
#define PS4_REGISTER_NID(nid, name, fn) PS4_DETAIL_REGISTER(nid, name, fn, true)
/// Register a loud-failure stub.
#define PS4_REGISTER_STUB(nid, name, fn) PS4_DETAIL_REGISTER(nid, name, fn, false)
/// Register a data export (a variable the guest reads through its GOT, e.g. a canary or a
/// FILE* table). `var` must be an exported (PS4_API) object; the relinker binds its address.
#define PS4_REGISTER_DATA(nid, name, var) PS4_DETAIL_REGISTER(nid, name, var, true)

/// Exports `ps4_<module>_nid_table(size_t* count)` so the relinker/runtime can bind NIDs.
#define PS4_DEFINE_NID_TABLE(module)                                                     \
    extern "C" PS4_API const ::ps4::NidEntry* ps4_##module##_nid_table(std::size_t* count) { \
        const auto& entries = ::ps4::nid_registry();                                     \
        if (count != nullptr) *count = entries.size();                                   \
        return entries.data();                                                           \
    }

/// Declares the table accessor in a public header.
#define PS4_DECLARE_NID_TABLE(module) \
    extern "C" PS4_API const ::ps4::NidEntry* ps4_##module##_nid_table(std::size_t* count)
