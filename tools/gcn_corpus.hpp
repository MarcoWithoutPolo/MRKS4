#pragma once
// Offline survey of dumped GCN shader programs: what the translator (ps4/gcn_translate.h) cannot
// translate yet, ranked by how many programs each gap blocks. The command-line tool is
// tools/gcn_corpus.cpp (ps4rl_gcn_corpus); tests/test_gcn_corpus.cpp runs this on synthetic
// programs.
//
// A translation normally needs a draw's values (user data, and the tables and descriptors it
// points at in guest memory). Here they are made up - a *profile* is one word that every
// user-data SGPR and every dword of memory holds:
//   zeros       null pointers and null descriptors. Table loads resolve (a null table reads
//               zeros, as at run time) and an unbound resource reads zeros, so translation runs
//               on past every load to the next instruction it has no translation for.
//   the others  a word that reads as a bound descriptor of one shape wherever the translator
//               looks at descriptor fields (see shape_word), so the paths behind a bound image
//               or typed buffer run too.
// A program is then
//   a gap                   when it fails for null descriptors, or for every bound shape alike:
//                           the instruction, not the data, is what is missing;
//   in need of real values  when it fails for some shapes only: whether a title binds such a
//                           descriptor there, only a draw's values say.
// The instruction histogram is separate from both: every instruction name of the corpus is
// translated alone, and the ones the translator refuses outright are counted wherever they
// occur - also behind an earlier gap of the same program.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "ps4/gcn.h"
#include "ps4/gcn_translate.h"

namespace ps4rl::gcn_corpus {

namespace gcn = ps4::gcn;

struct Program {
    gcn::ShaderKind kind = gcn::ShaderKind::Vertex;
    std::string name;    // the dump's file stem: vs_<hash>, ps_<hash>, cs_<hash>
    std::string origin;  // the folder it was first found in
    std::vector<uint32_t> words;
    bool has_fetch = false;
    std::vector<uint32_t> fetch;  // the fetch shader a vertex shader calls, as dumped (up to S_SETPC_B64)
};

struct Profile {
    std::string name;
    uint32_t word;  // every user-data SGPR and every dword of memory
    std::string what;
};

/// A word that reads as a bound descriptor in every field the translator specializes on:
///   T# word 3: type [31:28], channel selects [11:0] = R G B A
///   T# word 1: number format [29:26] = (type & 3) << 2 | nfmt_low, data format [25:20]
///   V# word 3: data format [18:15], number format [14:12], selects as above
///   S# word 0: depth compare [14:12] (the V# number format: 7 always, 5 not equal, 1 less),
///              FORCE_DEGAMMA [20]; S# word 2: filter [20] (both the T# data format's low bit)
/// The fields share one word, so not every combination exists: an image of type 9 or 13 is
/// uint (nfmt_low 0), sint (1) or float (3); the other types read as float.
inline constexpr uint32_t shape_word(uint32_t image_type, uint32_t nfmt_low, uint32_t image_dfmt, uint32_t buffer_dfmt,
                                     uint32_t buffer_nfmt) {
    return image_type << 28 | nfmt_low << 26 | image_dfmt << 20 | buffer_dfmt << 15 | buffer_nfmt << 12 | 04u | 05u << 3 | 06u << 6 |
           07u << 9;
}

inline std::vector<Profile> default_profiles() {
    return {
        {"zeros", 0, "null pointers and descriptors"},
        {"tex2d", shape_word(9, 3, 4, 14, 7), "2D float images; 32_32_32_32 float buffers; compares always pass"},
        {"tex2d-uint", shape_word(9, 0, 4, 4, 4), "2D uint images of one 32-bit channel; 32 uint buffers"},
        {"tex2d-srgb", shape_word(9, 3, 1, 11, 5), "2D 8-bit images decoded from sRGB; 32_32 sint buffers; bilinear compares"},
        {"tex2d-array", shape_word(13, 3, 4, 10, 1), "2D array images; 8_8_8_8 snorm buffers"},
        {"tex3d", shape_word(10, 0, 4, 12, 7), "3D images; 16_16_16_16 float buffers"},
        {"cube", shape_word(11, 0, 4, 9, 1), "cube images; 2_10_10_10 snorm buffers"},
        {"tex1d", shape_word(8, 0, 4, 5, 4), "1D images; 16_16 uint buffers"},
        {"tex1d-array", shape_word(12, 0, 4, 13, 7), "1D array images; 32_32_32 float buffers"},
        // (MSAA: T# LAST_LEVEL [19:16] holds log2 of the samples; it shares bits with the V# data format.)
        {"msaa", shape_word(14, 0, 4, 1, 4), "2D multisampled images (type 14) of 1 sample; 8 uint buffers"},
        {"msaa-array", shape_word(15, 0, 4, 1, 1), "2D multisampled array images (type 15) of 1 sample; 8 snorm buffers"},
        {"msaa4", shape_word(14, 0, 4, 4, 7), "2D multisampled images of 4 samples; 32 float buffers"},
    };
}

struct Options {
    std::vector<Profile> profiles = default_profiles();
    uint32_t user_sgprs = 16;     // SGPRs taken as user data (a dump does not say how many a draw had)
    uint32_t subgroup_size = 64;  // below 64: compute waves emulated (TranslateOptions::subgroup_size)
    unsigned jobs = 0;            // threads; 0: one per core, at most 8
    std::string spirv_val;        // path of spirv-val: every distinct module made is checked with it
    std::string scratch;          // where modules are written for it (default: the temp directory)
};

struct Entry {
    std::string program, origin;
    std::string reason;    // in full
    std::string profiles;  // the profiles it fails under (needs_draw_values, invalid_spirv)
};
struct Group {
    std::string what;
    std::vector<Entry> entries;
    std::size_t when_bound = 0;  // gaps: entries that translate with null descriptors
};
struct Opcode {
    std::string name;
    std::size_t instructions = 0, programs = 0;
    std::string example;  // a program holding it
};
struct Row {  // one program under one profile
    std::string program, origin, profile, status, reason;
};
struct Report {
    std::vector<Profile> profiles;
    uint32_t user_sgprs = 16;
    std::size_t programs = 0, by_kind[3] = {}, with_fetch = 0, translated = 0, blocked = 0;
    std::vector<Group> gaps;               // ranked: most programs first
    std::vector<Group> needs_draw_values;  // fail for some descriptor shapes only
    std::vector<Group> missing_inputs;     // a vertex shader whose fetch shader was not dumped
    std::vector<Group> undecodable;
    std::vector<Group> invalid_spirv;      // translated, but spirv-val rejects the module
    std::vector<Group> audits;             // Translation::audits
    std::vector<Opcode> untranslated;      // instructions with no translation at all
    std::size_t modules_validated = 0;
    std::vector<Row> rows;
};

/// The part of a failure reason before any detail in parentheses (draw_shaders.cpp counts
/// blocked draws by the same).
inline std::string reason_kind(const std::string& reason) { return reason.substr(0, reason.find(" (")); }

/// A reason's detail with register numbers and addresses taken out, so that "image descriptor
/// in s24 ..." and "... in s56 ..." count as one.
inline std::string reason_detail(const std::string& reason) {
    const std::size_t at = reason.find(" (");
    if (at == std::string::npos) return "";
    std::string d = reason.substr(at + 2);
    if (!d.empty() && d.back() == ')') d.pop_back();
    std::string out;
    for (std::size_t i = 0; i < d.size();) {
        const bool word_start = i == 0 || !std::isalnum(static_cast<unsigned char>(d[i - 1]));
        if (word_start && d[i] == 's' && i + 1 < d.size() && std::isdigit(static_cast<unsigned char>(d[i + 1]))) {
            out += "sNN";
            for (++i; i < d.size() && std::isdigit(static_cast<unsigned char>(d[i])); ++i) {}
        } else if (word_start && d.compare(i, 2, "0x") == 0) {
            out += "0x..";
            for (i += 2; i < d.size() && std::isxdigit(static_cast<unsigned char>(d[i])); ++i) {}
        } else {
            out += d[i++];
        }
    }
    return out;
}

// ---- reading dumps ----

/// What PS4RL_DUMP_SHADERS wrote into folders: <stage>_<hash>.bin programs (raw little-endian
/// dwords) and fetch_<vs hash>.bin, the fetch shader the vertex shader of that hash called.
/// The same program in several folders is one program.
class Corpus {
public:
    std::size_t folders = 0, program_files = 0, fetch_files = 0;
    std::vector<std::string> problems;

    void add_folder(const std::filesystem::path& dir) {
        namespace fs = std::filesystem;
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) {
            problems.push_back(dir.generic_string() + ": not a folder");
            return;
        }
        ++folders;
        // (Sorted: directory order is not the same everywhere, and "first found in" should be.)
        std::vector<fs::path> files;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            if (e.is_regular_file(ec) && e.path().extension() == ".bin") files.push_back(e.path());
        }
        std::sort(files.begin(), files.end());
        const std::string origin = short_name(dir);
        for (const fs::path& file : files) {
            const std::string stem = file.stem().string();
            const bool fetch = stem.rfind("fetch_", 0) == 0;
            if (!fetch && stem.rfind("vs_", 0) != 0 && stem.rfind("ps_", 0) != 0 && stem.rfind("cs_", 0) != 0) continue;
            std::vector<uint32_t> words = read_words(file);
            if (words.empty()) {
                problems.push_back(file.generic_string() + ": empty or unreadable");
                continue;
            }
            if (fetch) {
                ++fetch_files;
                auto& known = fetches_[stem.substr(6)];
                if (std::find(known.begin(), known.end(), words) == known.end()) known.push_back(std::move(words));
            } else {
                ++program_files;
                add_program(stem, origin, std::move(words));
            }
        }
    }

    /// A program given directly (tests).
    void add_program(const std::string& stem, const std::string& origin, std::vector<uint32_t> words) {
        auto& known = programs_[stem];
        for (const auto& p : known) {
            if (p.second == words) return;
        }
        known.emplace_back(origin, std::move(words));
    }
    void add_fetch(const std::string& vs_hash, std::vector<uint32_t> words) {
        auto& known = fetches_[vs_hash];
        if (std::find(known.begin(), known.end(), words) == known.end()) known.push_back(std::move(words));
    }

    /// The distinct programs, each vertex shader once per fetch shader dumped for it.
    std::vector<Program> programs() const {
        std::vector<Program> out;
        for (const auto& [stem, versions] : programs_) {
            for (const auto& [origin, words] : versions) {
                Program p;
                p.kind = stem[0] == 'v' ? gcn::ShaderKind::Vertex : stem[0] == 'p' ? gcn::ShaderKind::Pixel : gcn::ShaderKind::Compute;
                p.name = stem;
                p.origin = origin;
                p.words = words;
                const auto f = p.kind == gcn::ShaderKind::Vertex ? fetches_.find(stem.substr(3)) : fetches_.end();
                if (f == fetches_.end()) {
                    out.push_back(std::move(p));
                    continue;
                }
                for (std::size_t k = 0; k < f->second.size(); ++k) {
                    Program q = p;
                    q.has_fetch = true;
                    q.fetch = f->second[k];
                    if (k > 0) q.name += "+fetch" + std::to_string(k + 1);
                    out.push_back(std::move(q));
                }
            }
        }
        return out;
    }

    static std::vector<uint32_t> read_words(const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary);
        const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::vector<uint32_t> words(bytes.size() / 4);
        for (std::size_t i = 0; i < words.size(); ++i) {
            words[i] = static_cast<uint8_t>(bytes[4 * i]) | static_cast<uint8_t>(bytes[4 * i + 1]) << 8 |
                       static_cast<uint8_t>(bytes[4 * i + 2]) << 16 |
                       static_cast<uint32_t>(static_cast<uint8_t>(bytes[4 * i + 3])) << 24;
        }
        return words;
    }

private:
    // The last two parts of a folder's path ("dock1/shaders"): enough to tell corpora apart.
    static std::string short_name(const std::filesystem::path& dir) {
        std::vector<std::string> parts;
        for (const auto& part : dir.lexically_normal()) {
            const std::string s = part.generic_string();
            if (!s.empty() && s != "/" && s != ".") parts.push_back(s);
        }
        if (parts.empty()) return dir.generic_string();
        return parts.size() == 1 ? parts.back() : parts[parts.size() - 2] + "/" + parts.back();
    }

    std::map<std::string, std::vector<std::pair<std::string, std::vector<uint32_t>>>> programs_;  // stem -> (origin, words)
    std::map<std::string, std::vector<std::vector<uint32_t>>> fetches_;                           // vs hash -> fetch programs
};

// ---- the survey ----

namespace detail {

inline constexpr uint32_t kEndpgm = 0xBF810000u;
// A dump does not hold the dispatch's registers: group ids x, y, z, thread ids x, y, z and
// 48 KiB of LDS (COMPUTE_PGM_RSRC2), 64 x 1 x 1 threads.
inline constexpr uint32_t kComputeRsrc2 = (7u << 7) | (2u << 11) | (96u << 15);

// A fetch shader, as draw_shaders.cpp reads one from memory: up to its S_SETPC_B64.
inline std::vector<gcn::Instruction> decode_fetch(const std::vector<uint32_t>& words) {
    std::vector<gcn::Instruction> out;
    for (std::size_t pos = 0;;) {
        if (pos >= words.size()) throw std::runtime_error("fetch shader has no S_SETPC_B64");
        out.push_back(gcn::decode(words.data(), words.size(), pos));
        pos += out.back().size;
        if (std::strcmp(out.back().name, "S_SETPC_B64") == 0) return out;
    }
}

inline gcn::TranslateOptions stage_options(gcn::ShaderKind kind, const Options& options) {
    gcn::TranslateOptions o;
    o.kind = kind;
    o.user_sgprs = std::min<uint32_t>(options.user_sgprs, 16);
    o.descriptor_set = kind == gcn::ShaderKind::Pixel ? 1 : 0;
    o.subgroup_size = options.subgroup_size;
    if (kind == gcn::ShaderKind::Compute) o.compute_rsrc2 = kComputeRsrc2;
    return o;
}

// Whether the translator has nothing at all for this instruction: alone in a program, it is
// refused without a detail (a refusal with one - a missing descriptor, a variant - means the
// instruction is known).
inline bool no_translation(const gcn::Instruction& in, gcn::ShaderKind kind, const Options& options) {
    static const gcn::Instruction end = gcn::decode(&kEndpgm, 1, 0);
    if (std::strcmp(in.name, "S_ENDPGM") == 0) return false;
    try {
        gcn::translate({in, end}, stage_options(kind, options));  // (no draw: images read as 2D float)
        return false;
    } catch (const std::exception& e) {
        return std::string(e.what()) == std::string("GCN translate: ") + in.name + " is not translated yet";
    }
}

inline std::string first_line(const std::string& text) {
    std::string line = text.substr(0, text.find_first_of("\r\n"));
    // spirv-val names ids ("'123[%name]'", "<id> '45'"): the numbers differ per module.
    std::string out;
    for (std::size_t i = 0; i < line.size(); ++i) {
        if (std::isdigit(static_cast<unsigned char>(line[i]))) {
            if (out.empty() || out.back() != '#') out += '#';
        } else {
            out += line[i];
        }
    }
    return out;
}

// Runs spirv-val on a module; "" when it is valid.
inline std::string validate(const std::vector<uint32_t>& spirv, const Options& options, const std::string& tag) {
    namespace fs = std::filesystem;
    const fs::path dir = options.scratch.empty() ? fs::temp_directory_path() / "ps4rl_gcn_corpus" : fs::path(options.scratch);
    fs::create_directories(dir);
    const fs::path module = dir / (tag + ".spv"), log = dir / (tag + ".log");
    {
        std::ofstream out(module, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(spirv.data()), static_cast<std::streamsize>(spirv.size() * 4));
    }
    std::string cmd = "\"" + options.spirv_val + "\" --target-env vulkan1.1 \"" + module.string() + "\" > \"" + log.string() + "\" 2>&1";
#ifdef _WIN32
    cmd = "\"" + cmd + "\"";  // cmd.exe wants a command starting with a quoted path quoted once more
#endif
    const int rc = std::system(cmd.c_str());
    std::string text;
    {
        std::ifstream in(log);
        text.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
    std::error_code ec;
    fs::remove(log, ec);
    if (rc == 0) {
        fs::remove(module, ec);
        return "";
    }
    // (The module stays, for a closer look.)
    return (text.empty() ? "spirv-val failed (exit " + std::to_string(rc) + ")" : first_line(text)) + " [" + module.generic_string() + "]";
}

struct Run {
    bool ok = false;
    std::string reason;   // why not
    std::string invalid;  // translated, but spirv-val says this
};
struct Work {
    bool decoded = false;
    std::string decode_error;
    std::vector<gcn::Instruction> program, fetch;
    std::vector<Run> runs;  // one per profile
    std::set<std::string> audits;
};

inline Group& group(std::vector<Group>& groups, const std::string& what) {
    for (Group& g : groups) {
        if (g.what == what) return g;
    }
    groups.push_back({what, {}, 0});
    return groups.back();
}
inline void rank(std::vector<Group>& groups) {
    std::stable_sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) {
        return a.entries.size() != b.entries.size() ? a.entries.size() > b.entries.size() : a.what < b.what;
    });
}

}  // namespace detail

inline Report survey(const std::vector<Program>& programs, const Options& options) {
    using detail::Run;
    using detail::Work;
    Report report;
    report.profiles = options.profiles;
    report.user_sgprs = options.user_sgprs;
    report.programs = programs.size();
    const std::size_t profile_count = options.profiles.size();
    std::vector<Work> work(programs.size());

    // Modules already checked with spirv-val, by content: programs without descriptors give the
    // same module under every profile.
    std::mutex validated_lock;
    std::map<uint64_t, std::string> validated;

    auto one = [&](std::size_t index) {
        const Program& p = programs[index];
        Work& w = work[index];
        try {
            w.program = gcn::decode_program(p.words.data(), p.words.size());
            if (p.has_fetch) w.fetch = detail::decode_fetch(p.fetch);
            w.decoded = true;
        } catch (const std::exception& e) {
            w.decode_error = e.what();
            return;
        }
        gcn::TranslateOptions o = detail::stage_options(p.kind, options);
        o.program = std::strtoull(p.name.c_str() + 3, nullptr, 16);
        if (p.has_fetch) o.fetch_program = &w.fetch;
        w.runs.resize(profile_count);
        // A translation that specialized on nothing did not look at a descriptor field: every
        // profile gives the same module (table words are read at draw time, not translated in).
        bool value_free = false;
        for (std::size_t k = 0; k < profile_count; ++k) {
            if (value_free) {
                w.runs[k] = w.runs[0];
                continue;
            }
            const uint32_t word = options.profiles[k].word;
            gcn::DrawValues draw;
            for (uint32_t& v : draw.user_data) v = word;
            draw.read_memory = [word](uint64_t, uint32_t count, uint32_t* out) {
                std::fill(out, out + count, word);
                return true;
            };
            o.draw = &draw;
            Run& run = w.runs[k];
            try {
                const gcn::Translation t = gcn::translate(w.program, o);
                run.ok = true;
                value_free = k == 0 && t.specializations.empty();
                for (const std::string& a : t.audits) w.audits.insert(a);
                if (!options.spirv_val.empty()) {
                    uint64_t h = 0xcbf29ce484222325ull;
                    for (const uint32_t v : t.spirv) h = (h ^ v) * 0x100000001b3ull;
                    bool known = false;
                    {
                        const std::lock_guard<std::mutex> guard(validated_lock);
                        if (const auto it = validated.find(h); it != validated.end()) {
                            known = true;
                            run.invalid = it->second;
                        }
                    }
                    if (!known) {  // (two threads may check the same module at once: harmless)
                        std::string tag = p.name + "_" + options.profiles[k].name;
                        std::replace(tag.begin(), tag.end(), '+', '_');
                        run.invalid = detail::validate(t.spirv, options, tag);
                        const std::lock_guard<std::mutex> guard(validated_lock);
                        validated.emplace(h, run.invalid);
                    }
                }
            } catch (const std::exception& e) {
                run.reason = e.what();
            }
        }
    };

    unsigned jobs = options.jobs != 0 ? options.jobs : std::min(8u, std::max(1u, std::thread::hardware_concurrency()));
    jobs = static_cast<unsigned>(std::min<std::size_t>(jobs, std::max<std::size_t>(programs.size(), 1)));
    if (jobs <= 1) {
        for (std::size_t i = 0; i < programs.size(); ++i) one(i);
    } else {
        std::atomic<std::size_t> next{0};
        std::vector<std::thread> threads;
        for (unsigned t = 0; t < jobs; ++t) {
            threads.emplace_back([&] {
                for (std::size_t i; (i = next.fetch_add(1)) < programs.size();) one(i);
            });
        }
        for (std::thread& t : threads) t.join();
    }
    report.modules_validated = validated.size();

    // Instructions the translator has nothing for, by stage and name (the first one seen of a
    // name stands for all of them).
    std::map<std::pair<int, std::string>, bool> refused;
    auto is_refused = [&](const gcn::Instruction& in, gcn::ShaderKind kind) {
        const auto key = std::make_pair(static_cast<int>(kind), std::string(in.name));
        auto it = refused.find(key);
        if (it == refused.end()) it = refused.emplace(key, detail::no_translation(in, kind, options)).first;
        return it->second;
    };
    std::map<std::string, Opcode> opcodes;

    std::size_t null_profile = profile_count;
    for (std::size_t k = 0; k < profile_count; ++k) {
        if (options.profiles[k].word == 0 && null_profile == profile_count) null_profile = k;
    }
    for (std::size_t i = 0; i < programs.size(); ++i) {
        const Program& p = programs[i];
        const Work& w = work[i];
        ++report.by_kind[static_cast<int>(p.kind)];
        if (p.has_fetch) ++report.with_fetch;
        if (!w.decoded) {
            detail::group(report.undecodable, w.decode_error).entries.push_back({p.name, p.origin, w.decode_error, ""});
            report.rows.push_back({p.name, p.origin, "", "undecodable", w.decode_error});
            continue;
        }
        // The histogram: the program's instructions, and its fetch shader's but for the return.
        std::map<std::string, std::size_t> here;
        for (const gcn::Instruction& in : w.program) {
            if (is_refused(in, p.kind)) ++here[in.name];
        }
        for (const gcn::Instruction& in : w.fetch) {
            if (std::strcmp(in.name, "S_SETPC_B64") != 0 && is_refused(in, p.kind)) ++here[in.name];
        }
        for (const auto& [name, count] : here) {
            Opcode& o = opcodes[name];
            o.name = name;
            o.instructions += count;
            if (o.programs++ == 0) o.example = p.name + " [" + p.origin + "]";
        }
        for (const std::string& a : w.audits) detail::group(report.audits, a).entries.push_back({p.name, p.origin, a, ""});

        std::size_t failed = 0, bound = 0, bound_failed = 0;
        bool same_kind = true;
        std::string first_bound;
        for (std::size_t k = 0; k < profile_count; ++k) {
            const Run& run = w.runs[k];
            report.rows.push_back({p.name, p.origin, options.profiles[k].name,
                                   !run.ok ? "blocked" : run.invalid.empty() ? "ok" : "invalid", run.ok ? run.invalid : run.reason});
            if (run.ok && !run.invalid.empty()) {
                // (Without the module's path, so that programs with the same fault are one group.)
                Group& g = detail::group(report.invalid_spirv, run.invalid.substr(0, run.invalid.rfind(" [")));
                if (!g.entries.empty() && g.entries.back().program == p.name) {
                    g.entries.back().profiles += " " + options.profiles[k].name;
                } else {
                    g.entries.push_back({p.name, p.origin, run.invalid, options.profiles[k].name});
                }
            }
            if (k != null_profile) ++bound;
            if (run.ok) continue;
            ++failed;
            if (k != null_profile) {
                if (bound_failed++ == 0) first_bound = run.reason;
                same_kind = same_kind && reason_kind(run.reason) == reason_kind(first_bound);
            }
        }
        if (failed == 0) {
            ++report.translated;
            continue;
        }
        ++report.blocked;
        const bool null_fails = null_profile != profile_count && !w.runs[null_profile].ok;
        const std::string& lead = null_fails ? w.runs[null_profile].reason : first_bound;
        if (lead.find("fetch shader not supplied") != std::string::npos) {
            detail::group(report.missing_inputs, "the fetch shader the vertex shader calls was not dumped").entries.push_back({p.name, p.origin, lead, ""});
        } else if (null_fails || (bound != 0 && bound_failed == bound && same_kind)) {
            Group& g = detail::group(report.gaps, reason_kind(lead));
            g.entries.push_back({p.name, p.origin, lead, ""});
            if (!null_fails && null_profile != profile_count) ++g.when_bound;
        } else {
            // Some shapes only: grouped by what about the shape fails ("image type 14"), whatever
            // the instruction; one entry per program and group, with the shapes it fails under.
            std::map<std::string, std::pair<std::string, std::string>> by_what;  // what -> (a reason, profiles)
            for (std::size_t k = 0; k < profile_count; ++k) {
                if (w.runs[k].ok) continue;
                const std::string d = reason_detail(w.runs[k].reason);
                auto& [reason, names] = by_what[d.empty() ? reason_kind(w.runs[k].reason) : d];
                if (reason.empty()) reason = w.runs[k].reason;
                names += (names.empty() ? "" : " ") + options.profiles[k].name;
            }
            for (const auto& [what, entry] : by_what) {
                detail::group(report.needs_draw_values, what).entries.push_back({p.name, p.origin, entry.first, entry.second});
            }
        }
    }
    for (auto* groups : {&report.gaps, &report.needs_draw_values, &report.missing_inputs, &report.undecodable, &report.invalid_spirv, &report.audits}) {
        detail::rank(*groups);
    }
    for (auto& [name, o] : opcodes) report.untranslated.push_back(o);
    std::stable_sort(report.untranslated.begin(), report.untranslated.end(), [](const Opcode& a, const Opcode& b) {
        return a.programs != b.programs ? a.programs > b.programs : a.instructions > b.instructions;
    });
    return report;
}

// ---- the report, as text ----

inline std::string format(const Report& r, std::size_t examples = 3) {
    std::string out;
    auto line = [&](const char* fmt, auto... args) {
        char buffer[1024];
        std::snprintf(buffer, sizeof buffer, fmt, args...);
        out += buffer;
        out += '\n';
    };
    auto stages = [](const Group& g) {
        std::size_t n[3] = {};
        for (const Entry& e : g.entries) ++n[e.program[0] == 'v' ? 0 : e.program[0] == 'p' ? 1 : 2];
        std::string s;
        static const char* const names[3] = {"vs", "ps", "cs"};
        for (int k = 0; k < 3; ++k) {
            if (n[k] != 0) s += (s.empty() ? "" : ", ") + std::string(names[k]) + " " + std::to_string(n[k]);
        }
        return s;
    };
    auto example_list = [&](const Group& g, const std::string& detail_filter, bool with_profiles) {
        std::string s;
        std::size_t shown = 0;
        for (const Entry& e : g.entries) {
            if (!detail_filter.empty() && reason_detail(e.reason) != detail_filter) continue;
            if (shown++ == examples) break;
            s += (s.empty() ? "" : "  ") + e.program + " [" + e.origin + (with_profiles && !e.profiles.empty() ? ": " + e.profiles : "") + "]";
        }
        return s;
    };

    line("%zu programs (vs %zu, ps %zu, cs %zu; %zu with a fetch shader), %u user-data SGPRs, profiles:", r.programs, r.by_kind[0], r.by_kind[1],
         r.by_kind[2], r.with_fetch, r.user_sgprs);
    for (const Profile& p : r.profiles) line("  %-12s 0x%08x  %s", p.name.c_str(), p.word, p.what.c_str());
    std::size_t undecodable = 0;
    for (const Group& g : r.undecodable) undecodable += g.entries.size();
    line("%zu translate under every profile, %zu are blocked, %zu do not decode", r.translated, r.blocked, undecodable);

    line("%s", "");
    line("== Gaps, by programs blocked (%zu kinds) ==", r.gaps.size());
    for (const Group& g : r.gaps) {
        line("%5zu  %s  [%s]%s", g.entries.size(), g.what.c_str(), stages(g).c_str(),
             g.when_bound == 0 ? "" : g.when_bound == g.entries.size() ? "  (once the descriptor is bound)" : "  (some once the descriptor is bound)");
        // The details, most frequent first.
        std::map<std::string, std::size_t> details;
        for (const Entry& e : g.entries) ++details[reason_detail(e.reason)];
        std::vector<std::pair<std::string, std::size_t>> sorted(details.begin(), details.end());
        std::stable_sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        if (sorted.size() == 1 && sorted[0].first.empty()) {
            line("         %s", example_list(g, "", false).c_str());
            continue;
        }
        std::size_t shown = 0;
        for (const auto& [d, n] : sorted) {
            if (shown++ == 6) {
                line("         ... %zu more details", sorted.size() - 6);
                break;
            }
            std::string some;
            std::size_t k = 0;
            for (const Entry& e : g.entries) {
                if (reason_detail(e.reason) != d) continue;
                if (k++ == examples) break;
                some += "  " + e.program + " [" + e.origin + "]";
            }
            line("       %5zu  (%s)%s", n, d.empty() ? "no detail" : d.c_str(), some.c_str());
        }
    }
    if (r.gaps.empty()) line("%s", "  none");

    line("%s", "");
    line("== Needs real draw values: fails for some descriptor shapes only (%zu kinds) ==", r.needs_draw_values.size());
    for (const Group& g : r.needs_draw_values) {
        // The instructions refused for it, most programs first.
        std::map<std::string, std::size_t> by_instruction;
        for (const Entry& e : g.entries) {
            std::string k = reason_kind(e.reason);
            if (k.rfind("GCN translate: ", 0) == 0) k = k.substr(15);
            if (const std::size_t at = k.find(" is not translated yet"); at != std::string::npos) k.resize(at);
            ++by_instruction[k];
        }
        std::vector<std::pair<std::string, std::size_t>> sorted(by_instruction.begin(), by_instruction.end());
        std::stable_sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        std::string which;
        for (const auto& [name, n] : sorted) which += (which.empty() ? "" : ", ") + name + " " + std::to_string(n);
        line("%5zu  %s  [%s]", g.entries.size(), g.what.c_str(), stages(g).c_str());
        line("         at %s", which.c_str());
        line("         %s", example_list(g, "", true).c_str());
    }
    if (r.needs_draw_values.empty()) line("%s", "  none");

    line("%s", "");
    line("== Instructions with no translation at all (%zu) ==", r.untranslated.size());
    if (!r.untranslated.empty()) line("%s", "  programs  instructions  name");
    for (const Opcode& o : r.untranslated) line("  %8zu  %12zu  %-28s %s", o.programs, o.instructions, o.name.c_str(), o.example.c_str());
    if (r.untranslated.empty()) line("%s", "  none");

    auto section = [&](const char* title, const std::vector<Group>& groups, bool with_profiles) {
        if (groups.empty()) return;
        line("%s", "");
        line("== %s ==", title);
        for (const Group& g : groups) {
            line("%5zu  %s  [%s]", g.entries.size(), g.what.c_str(), stages(g).c_str());
            line("         %s", example_list(g, "", with_profiles).c_str());
        }
    };
    section("Missing inputs", r.missing_inputs, false);
    section("Not decodable", r.undecodable, false);
    if (r.modules_validated != 0) {
        line("%s", "");
        line("== spirv-val: %zu distinct modules checked ==", r.modules_validated);
        if (r.invalid_spirv.empty()) line("%s", "  all valid");
        for (const Group& g : r.invalid_spirv) {
            line("%5zu  %s  [%s]", g.entries.size(), g.what.c_str(), stages(g).c_str());
            line("         %s", example_list(g, "", true).c_str());
        }
    }
    section("Audits: translated, but roughly or oddly", r.audits, false);
    return out;
}

}  // namespace ps4rl::gcn_corpus
