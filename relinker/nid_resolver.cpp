#include "nid_resolver.hpp"

#include <stdexcept>
#include <unordered_map>

#include "pe_emitter.hpp"  // native_dll_for_module
#include "ps4/common.hpp"   // ps4::NidEntry layout shared with the libraries

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <dlfcn.h>
#endif

namespace ps4rl {

std::optional<NidExport> MapNidResolver::resolve(std::string_view module, std::string_view nid) const {
    const auto it = table_.find({std::string(module), std::string(nid)});
    if (it == table_.end()) return std::nullopt;
    return it->second;
}

struct DllNidResolver::Impl {
    std::filesystem::path dir;
    // module -> (nid -> export); loaded lazily
    mutable std::unordered_map<std::string, std::unordered_map<std::string, NidExport>> tables;

    const std::unordered_map<std::string, NidExport>& table_for(const std::string& module) const {
        if (auto it = tables.find(module); it != tables.end()) return it->second;

        using TableFn = const ps4::NidEntry* (*)(std::size_t*);
        const std::string symbol = "ps4_" + module + "_nid_table";
#if defined(_WIN32)
        const auto path = dir / (module + ".dll");
        // Altered search path: the DLL's own dependencies resolve from its directory.
        HMODULE lib = LoadLibraryExW(path.wstring().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (lib == nullptr) {
            throw std::runtime_error("cannot load native library " + path.string() + " (error " +
                                     std::to_string(GetLastError()) +
                                     "); pass --lib-dir <folder with the built libs/*.dll>");
        }
        const auto fn = reinterpret_cast<TableFn>(
            reinterpret_cast<void*>(GetProcAddress(lib, symbol.c_str())));
#else
        const auto path = dir / (module + ".so");
        void* lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (lib == nullptr) {
            throw std::runtime_error("cannot load native library " + path.string() + ": " + dlerror() +
                                     "; pass --lib-dir <folder with the built libs/*.so>");
        }
        const auto fn = reinterpret_cast<TableFn>(dlsym(lib, symbol.c_str()));
#endif
        if (fn == nullptr) throw std::runtime_error(path.string() + " does not export " + symbol);

        // The library stays loaded for the lifetime of the process; we copy the strings anyway.
        std::size_t count = 0;
        const ps4::NidEntry* entries = fn(&count);
        auto& table = tables[module];
        for (std::size_t i = 0; i < count; ++i) {
            table[entries[i].nid] = NidExport{entries[i].export_name, entries[i].name, entries[i].implemented};
        }
        return table;
    }
};

DllNidResolver::DllNidResolver(std::filesystem::path dir) : impl_(std::make_unique<Impl>()) {
    impl_->dir = std::move(dir);
}

DllNidResolver::~DllNidResolver() = default;

std::optional<NidExport> DllNidResolver::resolve(std::string_view module, std::string_view nid) const {
    if (!native_dll_for_module(module)) return std::nullopt;
    const auto& table = impl_->table_for(std::string(module));
    const auto it = table.find(std::string(nid));
    if (it == table.end()) return std::nullopt;
    return it->second;
}

}  // namespace ps4rl
