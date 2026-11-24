// ps4-relinker CLI
//
//   ps4-relinker <input.elf> --dump-imports
//   ps4-relinker <input.elf> --dump-segments
//   ps4-relinker <input.elf> -o <output.exe> [--target windows|linux]
//
// Exit codes: 0 ok, 1 usage error, 2 invalid input, 3 unimplemented stage reached.

#include <cstdio>
#include <exception>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "elf_parser.hpp"
#include "patcher.hpp"
#include "pe_emitter.hpp"
#include "unimplemented.hpp"

#ifndef PS4RL_VERSION
#define PS4RL_VERSION "dev"
#endif

namespace {

constexpr int kExitOk = 0;
constexpr int kExitUsage = 1;
constexpr int kExitBadInput = 2;
constexpr int kExitUnimplemented = 3;

void print_usage(std::FILE* to) {
    std::fprintf(to,
                 "ps4-relinker %s - AOT PS4 static relinker (clean-room)\n"
                 "\n"
                 "Usage:\n"
                 "  ps4-relinker <input.elf> --dump-imports    list required modules, libraries and NIDs\n"
                 "  ps4-relinker <input.elf> --dump-segments   list program headers\n"
                 "  ps4-relinker <input.elf> -o <output.exe> [--target windows|linux]\n"
                 "  ps4-relinker --help | --version\n"
                 "\n"
                 "The input must be a decrypted PS4 ELF (eboot.elf), not a SELF/PKG.\n",
                 PS4RL_VERSION);
}

struct Options {
    std::string input;
    std::string output;
    std::string target = "windows";
    bool dump_imports = false;
    bool dump_segments = false;
};

void dump_segments(const ps4rl::ElfImage& image) {
    const auto& h = image.header();
    std::printf("ELF type %s (0x%04X), entry 0x%llx, %zu program headers\n",
                std::string(ps4rl::elf_type_name(h.type)).c_str(), h.type,
                static_cast<unsigned long long>(h.entry), image.program_headers().size());
    std::printf("  %-20s %-5s %-12s %-14s %-12s %-12s\n", "type", "flags", "offset", "vaddr",
                "filesz", "memsz");
    for (const auto& ph : image.program_headers()) {
        char flags[4] = {ph.flags & ps4rl::elf::PF_R ? 'R' : '-', ph.flags & ps4rl::elf::PF_W ? 'W' : '-',
                         ph.flags & ps4rl::elf::PF_X ? 'X' : '-', '\0'};
        std::printf("  %-20s %-5s 0x%-10llx 0x%-12llx 0x%-10llx 0x%-10llx\n",
                    std::string(ps4rl::program_header_type_name(ph.type)).c_str(), flags,
                    static_cast<unsigned long long>(ph.offset), static_cast<unsigned long long>(ph.vaddr),
                    static_cast<unsigned long long>(ph.filesz), static_cast<unsigned long long>(ph.memsz));
    }
}

void dump_imports(const ps4rl::ElfImage& image) {
    if (!image.needed_files().empty()) {
        std::printf("Needed files:\n");
        for (const auto& f : image.needed_files()) std::printf("  %s\n", f.c_str());
    }
    std::printf("Needed modules:\n");
    for (const auto& m : image.needed_modules()) {
        const auto dll = ps4rl::native_dll_for_module(m.name);
        std::printf("  [%u] %s v%u.%u -> %s\n", m.id, m.name.c_str(), m.version_major,
                    m.version_minor, dll ? std::string(*dll).c_str() : "(no native replacement yet)");
    }
    std::printf("Imported libraries:\n");
    for (const auto& l : image.imported_libraries()) {
        std::printf("  [%u] %s v%u\n", l.id, l.name.c_str(), l.version);
    }

    // library -> nid -> (relocation count, is_function)
    std::map<std::string, std::map<std::string, std::pair<int, bool>>> grouped;
    for (const auto& imp : image.imports()) {
        const std::string key = (imp.module.empty() ? "?" : imp.module) + "/" +
                                (imp.library.empty() ? "?" : imp.library);
        auto& entry = grouped[key][imp.nid];
        entry.first += 1;
        entry.second = entry.second || imp.is_function();
    }
    std::size_t unique = 0;
    for (const auto& [lib, nids] : grouped) {
        std::printf("\n%s (%zu NIDs)\n", lib.c_str(), nids.size());
        for (const auto& [nid, info] : nids) {
            std::printf("  %-12s %-4s relocs=%d\n", nid.c_str(), info.second ? "func" : "data", info.first);
        }
        unique += nids.size();
    }
    std::printf("\n%zu unique NIDs, %zu import relocations\n", unique, image.imports().size());
}

int translate(const ps4rl::ElfImage& image, const Options& opt) {
    const auto sites = ps4rl::scan_image(image);
    std::size_t syscalls = 0, tls = 0;
    for (const auto& s : sites) (s.kind == ps4rl::PatchKind::Syscall ? syscalls : tls)++;
    std::printf("patch candidates: %zu syscall, %zu fs-tls-load (byte scan)\n", syscalls, tls);

    if (opt.target == "linux") {
        ps4rl::relinker_unimplemented("ElfEmitter::emit (--target linux)");
    }
    if (opt.target != "windows") {
        std::fprintf(stderr, "error: unknown --target '%s'\n", opt.target.c_str());
        return kExitUsage;
    }

    ps4rl::PeEmitter emitter;
    const auto layout = emitter.plan(image);
    std::printf("PE layout: ImageBase 0x%llx, entry RVA 0x%x, %zu sections, SizeOfImage 0x%x\n",
                static_cast<unsigned long long>(layout.image_base), layout.entry_rva,
                layout.sections.size(), layout.size_of_image);
    for (const auto& lib : layout.imports) {
        std::printf("  import %-20s %zu NIDs\n", lib.dll.c_str(), lib.nids.size());
    }
    for (const auto& lib : layout.unsupported_libraries) {
        std::printf("  MISSING native module: %s\n", lib.c_str());
    }
    emitter.emit(image, opt.output);
    return kExitOk;
}

}  // namespace

int main(int argc, char** argv) {
    Options opt;
    std::vector<std::string_view> args(argv + 1, argv + argc);
    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto a = args[i];
        if (a == "-h" || a == "--help") {
            print_usage(stdout);
            return kExitOk;
        } else if (a == "--version") {
            std::printf("ps4-relinker %s\n", PS4RL_VERSION);
            return kExitOk;
        } else if (a == "--dump-imports") {
            opt.dump_imports = true;
        } else if (a == "--dump-segments") {
            opt.dump_segments = true;
        } else if (a == "-o" || a == "--target") {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "error: %s needs a value\n", std::string(a).c_str());
                return kExitUsage;
            }
            (a == "-o" ? opt.output : opt.target) = std::string(args[++i]);
        } else if (!a.empty() && a.front() == '-') {
            std::fprintf(stderr, "error: unknown option '%s'\n", std::string(a).c_str());
            print_usage(stderr);
            return kExitUsage;
        } else if (opt.input.empty()) {
            opt.input = std::string(a);
        } else {
            std::fprintf(stderr, "error: unexpected argument '%s'\n", std::string(a).c_str());
            return kExitUsage;
        }
    }

    if (opt.input.empty() || (!opt.dump_imports && !opt.dump_segments && opt.output.empty())) {
        print_usage(stderr);
        return kExitUsage;
    }

    try {
        const auto image = ps4rl::ElfImage::from_file(opt.input);
        if (!image.is_ps4_executable()) {
            std::fprintf(stderr, "warning: e_type is not an SCE type; is this really a PS4 ELF?\n");
        }
        if (opt.dump_segments) dump_segments(image);
        if (opt.dump_imports) dump_imports(image);
        if (!opt.output.empty()) return translate(image, opt);
        return kExitOk;
    } catch (const ps4rl::ElfError& e) {
        std::fprintf(stderr, "error: %s: %s\n", opt.input.c_str(), e.what());
        return kExitBadInput;
    } catch (const std::exception& e) {
        const std::string_view msg = e.what();
        std::fprintf(stderr, "error: %s\n", e.what());
        return msg.starts_with("UNIMPLEMENTED:") ? kExitUnimplemented : kExitBadInput;
    }
}
