// libkernel: modules loaded at run time (sceKernelLoadStartModule).
//
// A relinked executable already contains every module the title ships (linked with
// ps4-relinker --module, started by ps4_start). Loading one of them again hands back that copy.

#include <atomic>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "ps4/libkernel.h"
#include "ps4/libkernel_runtime.h"

namespace {

struct Linked {
    std::string name;
    std::string file;
};

std::mutex g_lock;
std::vector<Linked> g_modules;
std::atomic<ps4::libkernel::GuestThreadAtexitCount> g_atexit_count{nullptr};
std::atomic<ps4::libkernel::GuestThreadAtexitReport> g_atexit_report{nullptr};

std::string last_component(const std::string& path) {
    const auto slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string without_extension(const std::string& file) {
    for (const char* ext : {".sprx", ".prx"}) {
        const std::string e = ext;
        if (file.size() > e.size() && file.compare(file.size() - e.size(), e.size(), e) == 0) {
            return file.substr(0, file.size() - e.size());
        }
    }
    return file;
}

}  // namespace

namespace ps4::libkernel::rt {

void set_linked_modules(const ps4::rt::LinkedModule* modules, std::size_t count) {
    std::vector<Linked> list;
    for (std::size_t i = 0; i < count; ++i) {
        auto str = [](std::uint64_t p) {
            return p == 0 ? std::string() : std::string(reinterpret_cast<const char*>(static_cast<std::uintptr_t>(p)));
        };
        list.push_back({str(modules[i].name), str(modules[i].file)});
    }
    const std::lock_guard<std::mutex> guard(g_lock);
    g_modules = std::move(list);
}

}  // namespace ps4::libkernel::rt

namespace ps4::libkernel {

int32_t sceKernelLoadStartModule(const char* path, uint64_t argc, const void* argv, uint32_t flags, const void* opt,
                                 int32_t* result) {
    if (path == nullptr) throw std::invalid_argument("sceKernelLoadStartModule: null path");
    if (argc != 0 || argv != nullptr || flags != 0 || opt != nullptr || result != nullptr) {
        throw std::runtime_error(std::string("sceKernelLoadStartModule(") + path +
                                 "): start arguments, flags, options or a result are not modelled yet");
    }
    const std::string file = last_component(path);
    const std::lock_guard<std::mutex> guard(g_lock);
    for (std::size_t i = 0; i < g_modules.size(); ++i) {
        const Linked& m = g_modules[i];
        if ((!m.file.empty() && m.file == file) || m.name == without_extension(file)) {
            return static_cast<int32_t>(i + 2);
        }
    }
    throw std::runtime_error(std::string("sceKernelLoadStartModule: ") + path +
                             " is not linked into this executable; unwrap it and relink with --module");
}

void set_thread_atexit_count(GuestThreadAtexitCount count) { g_atexit_count.store(count); }

int32_t pending_thread_atexits(int32_t module_handle) {
    const GuestThreadAtexitCount count = g_atexit_count.load();
    return count != nullptr ? count(module_handle) : 0;
}

void set_thread_atexit_report(GuestThreadAtexitReport report) { g_atexit_report.store(report); }

void report_thread_atexits(int32_t module_handle) {
    if (const GuestThreadAtexitReport report = g_atexit_report.load()) report(module_handle);
}

}  // namespace ps4::libkernel

extern "C" {

PS4_API void PS4_SYSV_ABI ps4__sceKernelSetThreadAtexitReport(ps4::libkernel::GuestThreadAtexitReport report) {
    ps4::guest_call<&ps4::libkernel::set_thread_atexit_report>("_sceKernelSetThreadAtexitReport", report);
}
PS4_REGISTER_NID("WhCc1w3EhSI", "_sceKernelSetThreadAtexitReport", ps4__sceKernelSetThreadAtexitReport);

PS4_API void PS4_SYSV_ABI ps4__sceKernelSetThreadAtexitCount(ps4::libkernel::GuestThreadAtexitCount count) {
    ps4::guest_call<&ps4::libkernel::set_thread_atexit_count>("_sceKernelSetThreadAtexitCount", count);
}
PS4_REGISTER_NID("pB-yGZ2nQ9o", "_sceKernelSetThreadAtexitCount", ps4__sceKernelSetThreadAtexitCount);

PS4_API int32_t PS4_SYSV_ABI sceKernelLoadStartModule(const char* path, uint64_t argc, const void* argv,
                                                      uint32_t flags, const void* opt, int32_t* result) {
    return ps4::guest_call<&ps4::libkernel::sceKernelLoadStartModule>("sceKernelLoadStartModule", path, argc, argv,
                                                                      flags, opt, result);
}
PS4_REGISTER_NID("wzvqT4UqKX8", "sceKernelLoadStartModule", sceKernelLoadStartModule);

}  // extern "C"
