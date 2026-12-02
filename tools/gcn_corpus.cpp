// Offline survey of GCN shader dumps (PS4RL_DUMP_SHADERS=<dir>): every program is decoded and
// translated with made-up draw values, and what the translator cannot do yet is ranked by how
// many programs it blocks. No GPU and no title needed; see tools/gcn_corpus.hpp for how the
// draw values are made up and how a failure is classified.
//
//   ps4rl_gcn_corpus [options] <folder>...
//     --spirv-val[=<path>]  check every module made with spirv-val (default: the Vulkan SDK's)
//     --examples <n>        example programs per line (default 3)
//     --csv <file>          one row per program and profile: program, origin, profile, status, reason
//     --jobs <n>            threads (default: cores, at most 8)
//     --user-sgprs <n>      user-data SGPRs (default 16)
//     --subgroup-size <n>   host subgroup size for compute waves (default 64)
//     --profile <name>      survey with this profile only (repeatable; zeros, tex2d, ...)
//
// Dumps come from a title: keep them, and anything made from them, out of the repository.

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "gcn_corpus.hpp"

namespace corpus = ps4rl::gcn_corpus;

namespace {

std::string find_spirv_val() {
    namespace fs = std::filesystem;
    std::vector<fs::path> candidates;
    if (const char* sdk = std::getenv("VULKAN_SDK")) {
        candidates.push_back(fs::path(sdk) / "Bin" / "spirv-val.exe");
        candidates.push_back(fs::path(sdk) / "bin" / "spirv-val");
    }
    std::error_code ec;
    if (fs::is_directory("C:/VulkanSDK", ec)) {
        std::vector<fs::path> versions;
        for (const auto& e : fs::directory_iterator("C:/VulkanSDK", ec)) versions.push_back(e.path());
        std::sort(versions.rbegin(), versions.rend());  // newest first
        for (const auto& v : versions) candidates.push_back(v / "Bin" / "spirv-val.exe");
    }
    for (const auto& c : candidates) {
        if (fs::exists(c, ec)) return c.string();
    }
    return "";
}

std::string csv_field(const std::string& s) {
    if (s.find_first_of(",\"\n") == std::string::npos) return s;
    std::string out = "\"";
    for (const char c : s) out += c == '"' ? std::string("\"\"") : std::string(1, c);
    return out + "\"";
}

int usage() {
    std::fprintf(stderr,
                 "usage: ps4rl_gcn_corpus [--spirv-val[=<path>]] [--examples <n>] [--csv <file>] [--jobs <n>]\n"
                 "                        [--user-sgprs <n>] [--subgroup-size <n>] [--profile <name>]... <folder>...\n");
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    corpus::Options options;
    corpus::Corpus input;
    std::size_t examples = 3;
    std::string csv;
    std::vector<std::string> only;
    for (int a = 1; a < argc; ++a) {
        const std::string arg = argv[a];
        auto value = [&]() -> std::string {
            if (a + 1 >= argc) {
                std::fprintf(stderr, "%s needs a value\n", arg.c_str());
                std::exit(usage());
            }
            return argv[++a];
        };
        if (arg == "--spirv-val") {
            options.spirv_val = find_spirv_val();
            if (options.spirv_val.empty()) {
                std::fprintf(stderr, "spirv-val not found: set VULKAN_SDK or pass --spirv-val=<path>\n");
                return 2;
            }
        } else if (arg.rfind("--spirv-val=", 0) == 0) {
            options.spirv_val = arg.substr(12);
        } else if (arg == "--examples") {
            examples = std::strtoul(value().c_str(), nullptr, 10);
        } else if (arg == "--csv") {
            csv = value();
        } else if (arg == "--jobs") {
            options.jobs = static_cast<unsigned>(std::strtoul(value().c_str(), nullptr, 10));
        } else if (arg == "--user-sgprs") {
            options.user_sgprs = static_cast<uint32_t>(std::strtoul(value().c_str(), nullptr, 10));
        } else if (arg == "--subgroup-size") {
            options.subgroup_size = static_cast<uint32_t>(std::strtoul(value().c_str(), nullptr, 10));
        } else if (arg == "--profile") {
            only.push_back(value());
        } else if (arg.rfind("--", 0) == 0) {
            return usage();
        } else {
            input.add_folder(arg);
        }
    }
    if (input.folders == 0) return usage();
    if (!only.empty()) {
        std::vector<corpus::Profile> chosen;
        for (const std::string& name : only) {
            bool found = false;
            for (const corpus::Profile& p : options.profiles) {
                if (p.name == name) {
                    chosen.push_back(p);
                    found = true;
                }
            }
            if (!found) {
                std::fprintf(stderr, "no profile '%s'\n", name.c_str());
                return 2;
            }
        }
        options.profiles = chosen;
    }
    for (const std::string& p : input.problems) std::fprintf(stderr, "%s\n", p.c_str());

    const auto start = std::chrono::steady_clock::now();
    const std::vector<corpus::Program> programs = input.programs();
    const corpus::Report report = corpus::survey(programs, options);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    std::printf("%zu folders: %zu program files, %zu fetch shaders; %zu distinct programs, surveyed in %.1f s\n\n", input.folders,
                input.program_files, input.fetch_files, programs.size(), seconds);
    std::fputs(corpus::format(report, examples).c_str(), stdout);
    if (!csv.empty()) {
        std::ofstream out(csv, std::ios::trunc);
        out << "program,origin,profile,status,reason\n";
        for (const corpus::Row& r : report.rows) {
            out << csv_field(r.program) << ',' << csv_field(r.origin) << ',' << csv_field(r.profile) << ',' << csv_field(r.status) << ','
                << csv_field(r.reason) << '\n';
        }
    }
    return 0;
}
