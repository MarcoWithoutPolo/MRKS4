#pragma once
// Maps an imported (PS4 module, NID) pair to the symbol our native library exports for it.
//
// The authoritative source is the library itself: every libs/<module> DLL exports
// `ps4_<module>_nid_table`, built from its PS4_REGISTER_NID / PS4_REGISTER_STUB lines.
// DllNidResolver loads each DLL from a directory and reads that table, so the relinker never
// guesses export names.

#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace ps4rl {

struct NidExport {
    std::string export_name;   ///< symbol in the native DLL
    std::string name;          ///< PS4 function name (for diagnostics)
    bool implemented = false;  ///< false: a PS4_UNIMPLEMENTED stub
};

class NidResolver {
public:
    virtual ~NidResolver() = default;
    /// nullopt: the module has a native library but it does not export this NID, or the
    /// module has no native library at all.
    virtual std::optional<NidExport> resolve(std::string_view module, std::string_view nid) const = 0;
};

/// In-memory table (tests, or callers that already know the exports).
class MapNidResolver final : public NidResolver {
public:
    void add(std::string module, std::string nid, NidExport e) {
        table_[{std::move(module), std::move(nid)}] = std::move(e);
    }
    std::optional<NidExport> resolve(std::string_view module, std::string_view nid) const override;

private:
    std::map<std::pair<std::string, std::string>, NidExport> table_;
};

/// Loads `<dir>/<module>.dll` (or .so) on first use and reads its NID table.
/// Throws std::runtime_error if a supported module's library cannot be loaded.
class DllNidResolver final : public NidResolver {
public:
    explicit DllNidResolver(std::filesystem::path dir);
    ~DllNidResolver() override;
    DllNidResolver(const DllNidResolver&) = delete;
    DllNidResolver& operator=(const DllNidResolver&) = delete;

    std::optional<NidExport> resolve(std::string_view module, std::string_view nid) const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ps4rl
