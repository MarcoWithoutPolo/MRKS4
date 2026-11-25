// Local check: disassemble GCN shader programs dumped with PS4RL_DUMP_SHADERS=<dir>.
//
//   ps4rl_gcn_dis <file.bin>...   prints each program; exits 1 if one does not decode
//   ps4rl_gcn_dis --stats <files> decodes them all and counts instructions by name
//
// Dumped programs come from a title; keep them out of the repository.

#include <cstdio>
#include <exception>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "ps4/gcn.h"

int main(int argc, char** argv) {
    bool stats = false;
    std::map<std::string, unsigned> counts;
    int failures = 0, programs = 0;
    for (int a = 1; a < argc; ++a) {
        const std::string arg = argv[a];
        if (arg == "--stats") {
            stats = true;
            continue;
        }
        std::ifstream in(arg, std::ios::binary);
        const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::vector<uint32_t> words(bytes.size() / 4);
        for (std::size_t i = 0; i < words.size(); ++i) {
            words[i] = static_cast<uint8_t>(bytes[4 * i]) | static_cast<uint8_t>(bytes[4 * i + 1]) << 8 |
                       static_cast<uint8_t>(bytes[4 * i + 2]) << 16 | static_cast<uint32_t>(static_cast<uint8_t>(bytes[4 * i + 3])) << 24;
        }
        ++programs;
        try {
            const auto program = ps4::gcn::decode_program(words.data(), words.size());
            if (!stats) std::printf("== %s (%zu dwords)\n", arg.c_str(), words.size());
            std::size_t pos = 0;
            for (const auto& inst : program) {
                if (stats) {
                    ++counts[ps4::gcn::disassemble(inst).substr(0, ps4::gcn::disassemble(inst).find(' '))];
                } else {
                    std::printf("  %4zu: %s\n", pos, ps4::gcn::disassemble(inst).c_str());
                }
                pos += inst.size;
            }
        } catch (const std::exception& e) {
            ++failures;
            std::fprintf(stderr, "%s: %s\n", arg.c_str(), e.what());
        }
    }
    if (stats) {
        std::printf("%d programs, %d failed\n", programs, failures);
        for (const auto& [name, n] : counts) std::printf("%7u %s\n", n, name.c_str());
    }
    return failures == 0 ? 0 : 1;
}
