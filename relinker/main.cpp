// ps4-relinker CLI
//
//   ps4-relinker <input.elf> --dump-imports
//   ps4-relinker <input.elf> --dump-segments
//   ps4-relinker <input.elf> --dump-entry
//   ps4-relinker <input.elf> --list-missing [--module <prx.elf>]... [--lib-dir <dir>]
//   ps4-relinker <input.elf> -o <output.exe> [--module <prx.elf>]... [--app0 <dir>]
//                [--target windows|linux] [--lib-dir <dir>] [--allow-unpatched]
//
// Exit codes: 0 ok, 1 usage error, 2 invalid input, 3 unimplemented stage reached.

#include <cstdio>
#include <exception>
#include <filesystem>
#include <iterator>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "elf_parser.hpp"
#include "nid_resolver.hpp"
#include "patcher.hpp"
#include "pe_emitter.hpp"
#include "unimplemented.hpp"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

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
                 "  ps4-relinker <input.elf> --dump-entry      disassemble _start; show which argument\n"
                 "                                            registers / stack slots it reads\n"
                 "  ps4-relinker <input.elf> --list-missing [--module <prx.elf>]... [--lib-dir <dir>]\n"
                 "                                            resolve every import as a link would and\n"
                 "                                            list the ones nothing implements; writes\n"
                 "                                            no executable (see below)\n"
                 "  ps4-relinker <input.elf> -o <output.exe> [--module <prx.elf>]... [--app0 <dir>]\n"
                 "               [--target windows|linux] [--lib-dir <dir>] [--allow-unpatched]\n"
                 "  ps4-relinker --help | --version\n"
                 "\n"
                 "  --lib-dir <dir>      folder with the native libs/*.dll; their NID tables decide\n"
                 "                       which export each import binds to (default: the folder\n"
                 "                       containing ps4-relinker)\n"
                 "  --module <prx.elf>   link one of the title's bundled modules (sce_module/*.prx,\n"
                 "                       unwrapped with tools/self_to_elf.py) into the output;\n"
                 "                       imports from it bind to its exports instead of a DLL.\n"
                 "                       Repeatable.\n"
                 "  --app0 <dir>         the title's own files (the dump's root folder); the output\n"
                 "                       sees it read-only as /app0. Stored as an absolute path.\n"
                 "                       Writable mounts (/temp0, /download0, /data) live in\n"
                 "                       ps4fs/ next to the running .exe.\n"
                 "  --allow-unpatched    turn syscall/fs sites that cannot be rewritten safely into\n"
                 "                       ud2 traps instead of failing\n"
                 "\n"
                 "--list-missing prints one tab-separated line per import and importing image:\n"
                 "  missing <kind> <importer> <module> <library> <NID> <func|data>[,weak] <name|->\n"
                 "kind: stub (a PS4_UNIMPLEMENTED stub), no-export (the native library lacks the\n"
                 "NID), no-library (no native library for the module), not-in-module (a bundled\n"
                 "module lacks it), plain-name (weak reference by name, never resolved).\n"
                 "\n"
                 "The input must be a decrypted PS4 ELF (eboot.elf), not a SELF/PKG.\n"
                 "Copy the native DLLs next to the output .exe to run it.\n",
                 PS4RL_VERSION);
}

struct Options {
    std::string input;
    std::string output;
    std::string target = "windows";
    std::string lib_dir;
    std::vector<std::string> modules;
    std::string app0;
    bool allow_unpatched = false;
    bool dump_imports = false;
    bool dump_segments = false;
    bool dump_entry = false;
    bool list_missing = false;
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

    if (const auto& mi = image.module_info()) {
        std::printf("\nModule: %s v%u.%u%s%s\n", mi->name.c_str(), mi->version_major, mi->version_minor,
                    image.soname().empty() ? "" : ", soname ", image.soname().c_str());
    }
    const auto& init = image.init_info();
    if (init.init) std::printf("DT_INIT 0x%llx\n", static_cast<unsigned long long>(*init.init));
    if (!image.exports().empty()) {
        std::map<std::string, std::size_t> per_lib;
        for (const auto& e : image.exports()) ++per_lib[e.library.empty() ? "?" : e.library];
        std::printf("Exports: %zu symbols\n", image.exports().size());
        for (const auto& [lib, n] : per_lib) std::printf("  %-24s %zu\n", lib.c_str(), n);
    }
}

void dump_entry(const ps4rl::ElfImage& image) {
    const auto probe = ps4rl::probe_entry(image);
    std::printf("Entry point 0x%llx (ELF vaddr):\n", static_cast<unsigned long long>(image.header().entry));
    for (const auto& line : probe.lines) std::printf("  %s\n", line.c_str());
    std::string regs;
    for (const auto& r : probe.args_read_first) regs += (regs.empty() ? "" : ", ") + r;
    std::printf("\nArgument registers read before written: %s\n", regs.empty() ? "(none)" : regs.c_str());
    std::printf("Reads the incoming stack before moving rsp: %s\n", probe.reads_initial_stack ? "yes" : "no");
    std::printf("ps4_start passes: rdi = {argc, argv.., 0, envp.., 0, auxv..}, rsi = rdx = cleanup\n");
}

std::filesystem::path executable_dir(const char* argv0) {
#if defined(_WIN32)
    wchar_t buf[32768];
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (n > 0 && n < std::size(buf)) return std::filesystem::path(buf).parent_path();
#else
    std::error_code ec;
    const auto self = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec) return self.parent_path();
#endif
    return std::filesystem::absolute(argv0).parent_path();
}

std::vector<ps4rl::ElfImage> load_modules(const Options& opt) {
    std::vector<ps4rl::ElfImage> modules;
    modules.reserve(opt.modules.size());
    for (const auto& path : opt.modules) {
        try {
            modules.push_back(ps4rl::ElfImage::from_file(path));
        } catch (const ps4rl::ElfError& e) {
            throw ps4rl::ElfError(path + ": " + e.what());
        }
    }
    return modules;
}

/// --list-missing: the link's import resolution (bundled modules first, then the native
/// libraries' NID tables) without writing anything. The image is built in memory and dropped,
/// so the list is exactly what a link of the same inputs reports.
int list_missing(const ps4rl::ElfImage& image, const Options& opt, const std::filesystem::path& lib_dir) {
    ps4rl::PeEmitOptions options;
    options.allow_unpatched = true;  // patch sites do not matter for a list
    const ps4rl::PeEmitter emitter(options);
    const ps4rl::DllNidResolver resolver(lib_dir);
    const auto modules = load_modules(opt);
    std::vector<const ps4rl::ElfImage*> images = {&image};
    for (const auto& m : modules) images.push_back(&m);
    ps4rl::EmitReport report;
    (void)emitter.build(std::span<const ps4rl::ElfImage* const>(images), resolver, &report);

    std::size_t stubs = 0;
    for (const auto& mi : report.missing) {
        if (mi.kind == ps4rl::MissingImport::Kind::Stub) ++stubs;
        std::printf("missing\t%s\t%s\t%s\t%s\t%s\t%s%s\t%s\n",
                    std::string(ps4rl::missing_import_kind_name(mi.kind)).c_str(), mi.importer.c_str(),
                    mi.module.c_str(), mi.library.empty() ? "-" : mi.library.c_str(), mi.nid.c_str(),
                    mi.function ? "func" : "data", mi.weak ? ",weak" : "",
                    mi.name.empty() ? "-" : mi.name.c_str());
    }
    std::printf("# %zu missing import(s): %zu PS4_UNIMPLEMENTED stub(s), %zu without a native export; "
                "%zu import(s) bound to bundled modules; nothing written\n",
                report.missing.size(), stubs, report.missing.size() - stubs, report.static_bindings);
    return kExitOk;
}

int translate(const ps4rl::ElfImage& image, const Options& opt, const std::filesystem::path& lib_dir) {
    if (opt.target == "linux") {
        ps4rl::relinker_unimplemented("ElfEmitter::emit (--target linux)");
    }
    if (opt.target != "windows") {
        std::fprintf(stderr, "error: unknown --target '%s'\n", opt.target.c_str());
        return kExitUsage;
    }

    ps4rl::PeEmitOptions options;
    options.allow_unpatched = opt.allow_unpatched;
    if (!opt.app0.empty()) {
        std::error_code ec;
        const auto dir = std::filesystem::absolute(opt.app0, ec);
        if (ec || !std::filesystem::is_directory(dir, ec)) {
            std::fprintf(stderr, "error: --app0 %s is not a directory\n", opt.app0.c_str());
            return kExitUsage;
        }
        const auto utf8 = dir.lexically_normal().generic_u8string();  // UTF-8, '/' separators
        options.app0_dir.assign(reinterpret_cast<const char*>(utf8.data()), utf8.size());
    }
    const ps4rl::PeEmitter emitter(options);
    const ps4rl::DllNidResolver resolver(lib_dir);
    ps4rl::EmitReport report;
    const auto modules = load_modules(opt);
    std::vector<const ps4rl::ElfImage*> images = {&image};
    for (const auto& m : modules) images.push_back(&m);
    emitter.emit(std::span<const ps4rl::ElfImage* const>(images), resolver, opt.output, &report);

    const auto& layout = report.layout;
    std::printf("patch sites: %zu byte-scan candidates, %zu rejected by Zydis, "
                "%zu syscall + %zu fs-load + %zu fs-access rewritten, %zu unpatchable\n",
                report.patch_candidates, report.false_positives, report.patched_syscalls,
                report.patched_fs_loads, report.patched_fs_accesses, report.unpatchable.size());
    for (const auto& u : report.unpatchable) {
        std::printf("  UNPATCHED (ud2) %s at 0x%llx: %s\n",
                    std::string(ps4rl::patch_kind_name(u.site.kind)).c_str(),
                    static_cast<unsigned long long>(u.site.vaddr), u.reason.c_str());
    }
    std::printf("PE: ImageBase 0x%llx, entry RVA 0x%x, %zu sections, SizeOfImage 0x%x, "
                "%zu import fixups\n",
                static_cast<unsigned long long>(layout.image_base), layout.entry_rva,
                layout.sections.size(), layout.size_of_image, report.import_fixups);
    for (const auto& lib : layout.imports) {
        std::printf("  import %-20s %zu symbols\n", lib.dll.c_str(), lib.nids.size());
    }
    if (layout.modules.size() > 1) {
        std::printf("linked modules (TLS id, base):\n");
        for (std::size_t i = 0; i < layout.modules.size(); ++i) {
            std::printf("  [%zu] %-20s 0x%llx\n", i + 1, layout.modules[i].name.c_str(),
                        static_cast<unsigned long long>(layout.modules[i].bias));
        }
        std::string order;
        for (const auto& n : report.module_inits) order += (order.empty() ? "" : " -> ") + n;
        std::printf("%zu import(s) bound statically to bundled modules; init order: %s\n",
                    report.static_bindings, order.empty() ? "(none)" : order.c_str());
    }
    if (!report.stubbed.empty()) {
        std::printf("%zu imported function(s) are PS4_UNIMPLEMENTED stubs (abort if called):\n",
                    report.stubbed.size());
        for (const auto& s : report.stubbed) std::printf("  %s\n", s.c_str());
    }
    if (!report.unresolved.empty()) {
        std::printf("%zu import(s) have no native export (loud stub / NULL):\n",
                    report.unresolved.size());
        for (const auto& s : report.unresolved) std::printf("  %s\n", s.c_str());
    }
    for (const auto& w : report.warnings) std::fprintf(stderr, "warning: %s\n", w.c_str());
    if (!emitter.options().app0_dir.empty()) std::printf("/app0 -> %s\n", emitter.options().app0_dir.c_str());
    std::printf("wrote %s\n", opt.output.c_str());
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
        } else if (a == "--dump-entry") {
            opt.dump_entry = true;
        } else if (a == "--list-missing") {
            opt.list_missing = true;
        } else if (a == "--allow-unpatched") {
            opt.allow_unpatched = true;
        } else if (a == "--module") {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "error: --module needs a value\n");
                return kExitUsage;
            }
            opt.modules.emplace_back(args[++i]);
        } else if (a == "--app0") {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "error: --app0 needs a value\n");
                return kExitUsage;
            }
            opt.app0 = std::string(args[++i]);
        } else if (a == "-o" || a == "--target" || a == "--lib-dir") {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "error: %s needs a value\n", std::string(a).c_str());
                return kExitUsage;
            }
            std::string& dest = a == "-o" ? opt.output : a == "--target" ? opt.target : opt.lib_dir;
            dest = std::string(args[++i]);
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

    if (opt.input.empty() ||
        (!opt.dump_imports && !opt.dump_segments && !opt.dump_entry && !opt.list_missing && opt.output.empty())) {
        print_usage(stderr);
        return kExitUsage;
    }
    if (opt.list_missing && !opt.output.empty()) {
        std::fprintf(stderr, "error: --list-missing writes no executable; drop -o\n");
        return kExitUsage;
    }

    try {
        const auto image = ps4rl::ElfImage::from_file(opt.input);
        if (!image.is_ps4_executable()) {
            std::fprintf(stderr, "warning: e_type is not an SCE type; is this really a PS4 ELF?\n");
        }
        if (opt.dump_segments) dump_segments(image);
        if (opt.dump_imports) dump_imports(image);
        if (opt.dump_entry) dump_entry(image);
        if (opt.list_missing) {
            const auto lib_dir = opt.lib_dir.empty() ? executable_dir(argv[0])
                                                     : std::filesystem::path(opt.lib_dir);
            return list_missing(image, opt, lib_dir);
        }
        if (!opt.output.empty()) {
            const auto lib_dir = opt.lib_dir.empty() ? executable_dir(argv[0])
                                                     : std::filesystem::path(opt.lib_dir);
            return translate(image, opt, lib_dir);
        }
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
