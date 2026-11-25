// Local check: disassemble or translate GCN shader programs dumped with PS4RL_DUMP_SHADERS=<dir>.
//
//   ps4rl_gcn_dis <file.bin>...                 prints each program; exits 1 if one does not decode
//   ps4rl_gcn_dis --stats <files>               decodes them all and counts instructions by name
//   ps4rl_gcn_dis --translate [--spv <dir>] <files>
//                                               translates vs_*/ps_* programs to SPIR-V, counts what
//                                               translates and why the rest does not; --spv writes
//                                               each result as <dir>/<name>.spv (check with spirv-val)
//
// Dumped programs come from a title; keep them and their translations out of the repository.

#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "ps4/gcn.h"
#include "ps4/gcn_translate.h"

namespace {

std::vector<uint32_t> read_words(const std::string& path) {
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

}  // namespace

int main(int argc, char** argv) {
    bool stats = false, translate = false;
    std::string spv_dir;
    std::map<std::string, unsigned> counts;
    int failures = 0, programs = 0, translated = 0, skipped = 0;
    for (int a = 1; a < argc; ++a) {
        const std::string arg = argv[a];
        if (arg == "--stats") {
            stats = true;
            continue;
        }
        if (arg == "--translate") {
            translate = true;
            continue;
        }
        if (arg == "--spv" && a + 1 < argc) {
            spv_dir = argv[++a];
            std::filesystem::create_directories(spv_dir);
            continue;
        }
        const auto words = read_words(arg);
        ++programs;
        try {
            const auto program = ps4::gcn::decode_program(words.data(), words.size());
            if (translate) {
                const std::string base = std::filesystem::path(arg).stem().string();
                ps4::gcn::TranslateOptions options;
                if (base.rfind("vs_", 0) == 0) {
                    options.kind = ps4::gcn::ShaderKind::Vertex;
                } else if (base.rfind("ps_", 0) == 0) {
                    options.kind = ps4::gcn::ShaderKind::Pixel;
                } else if (base.rfind("cs_", 0) == 0) {
                    // Without the dispatch's registers: group ids x, y, z, thread ids x, y, z
                    // and 48 KiB of LDS (COMPUTE_PGM_RSRC2), 64 threads.
                    options.kind = ps4::gcn::ShaderKind::Compute;
                    options.compute_rsrc2 = (7u << 7) | (2u << 11) | (96u << 15);
                } else {
                    ++skipped;
                    continue;
                }
                try {
                    const auto t = ps4::gcn::translate(program, options);
                    ++translated;
                    if (!spv_dir.empty()) {
                        std::ofstream out(std::filesystem::path(spv_dir) / (base + ".spv"), std::ios::binary);
                        out.write(reinterpret_cast<const char*>(t.spirv.data()),
                                  static_cast<std::streamsize>(t.spirv.size() * 4));
                    }
                } catch (const std::exception& e) {
                    std::string why = e.what();
                    const auto paren = why.find(" (");
                    ++counts[paren == std::string::npos ? why : why.substr(0, paren)];
                }
                continue;
            }
            if (!stats) std::printf("== %s (%zu dwords)\n", arg.c_str(), words.size());
            std::size_t pos = 0;
            for (const auto& inst : program) {
                const std::string text = ps4::gcn::disassemble(inst);
                if (stats) {
                    ++counts[text.substr(0, text.find(' '))];
                } else {
                    std::printf("  %4zu: %s\n", pos, text.c_str());
                }
                pos += inst.size;
            }
        } catch (const std::exception& e) {
            ++failures;
            std::fprintf(stderr, "%s: %s\n", arg.c_str(), e.what());
        }
    }
    if (translate) {
        std::printf("%d programs: %d translated, %d compute skipped, %d not decodable\n", programs, translated, skipped,
                    failures);
        for (const auto& [why, n] : counts) std::printf("%7u %s\n", n, why.c_str());
    } else if (stats) {
        std::printf("%d programs, %d failed\n", programs, failures);
        for (const auto& [name, n] : counts) std::printf("%7u %s\n", n, name.c_str());
    }
    return failures == 0 ? 0 : 1;
}
