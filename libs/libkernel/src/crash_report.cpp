// A report of a crash nobody handles: the exception, the registers and the return addresses
// into the title's code found on the crashing thread's stack (guest frames carry no unwind
// information, so the stack is scanned; a value that points into code is a likely return
// address). Without it a crash ends the process silently (exit 0xC0000005).

#include <algorithm>
#include <cstdint>
#include <cstdio>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace ps4::libkernel {

#if defined(_WIN32)
namespace {

struct CodeRange {
    std::uintptr_t begin = 0, end = 0;
};
CodeRange g_code[16];
int g_code_count = 0;

// The executable's code sections (the relinked title and the modules linked into it).
void find_code() {
    const auto* base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
    if (base == nullptr) return;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections && g_code_count < 16; ++i, ++s) {
        if ((s->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) continue;
        g_code[g_code_count++] = {reinterpret_cast<std::uintptr_t>(base) + s->VirtualAddress,
                                  reinterpret_cast<std::uintptr_t>(base) + s->VirtualAddress + s->Misc.VirtualSize};
    }
}

bool in_code(std::uint64_t v) {
    for (int i = 0; i < g_code_count; ++i) {
        if (v >= g_code[i].begin && v < g_code[i].end) return true;
    }
    return false;
}

LONG WINAPI on_unhandled(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD* r = e->ExceptionRecord;
    const CONTEXT* c = e->ContextRecord;
    std::fprintf(stderr, "[ps4] CRASH: exception 0x%08lX at 0x%llX", r->ExceptionCode, static_cast<unsigned long long>(c->Rip));
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2) {
        std::fprintf(stderr, " (%s 0x%llX)", r->ExceptionInformation[0] == 0 ? "reading" : r->ExceptionInformation[0] == 1 ? "writing" : "executing",
                     static_cast<unsigned long long>(r->ExceptionInformation[1]));
    }
    std::fprintf(stderr, ", thread %lu\n", GetCurrentThreadId());
    std::fprintf(stderr, "[ps4]   rax %016llX rbx %016llX rcx %016llX rdx %016llX\n", c->Rax, c->Rbx, c->Rcx, c->Rdx);
    std::fprintf(stderr, "[ps4]   rsi %016llX rdi %016llX rbp %016llX rsp %016llX\n", c->Rsi, c->Rdi, c->Rbp, c->Rsp);
    std::fprintf(stderr, "[ps4]   r12 %016llX r13 %016llX r14 %016llX r15 %016llX\n", c->R12, c->R13, c->R14, c->R15);
    // The stack, up to 64 KiB or its committed end: values pointing into code.
    std::fprintf(stderr, "[ps4]   code addresses on the stack (likely return addresses, innermost first):");
    MEMORY_BASIC_INFORMATION mbi{};
    std::uint64_t end = c->Rsp + 64 * 1024;
    if (VirtualQuery(reinterpret_cast<const void*>(c->Rsp), &mbi, sizeof mbi) != 0) {
        end = std::min<std::uint64_t>(end, reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize);
    }
    int shown = 0;
    for (std::uint64_t at = c->Rsp & ~7ull; at + 8 <= end && shown < 48; at += 8) {
        const std::uint64_t v = *reinterpret_cast<const std::uint64_t*>(at);
        if (!in_code(v)) continue;
        std::fprintf(stderr, "%s0x%llX", shown % 8 == 0 ? "\n[ps4]     " : " ", static_cast<unsigned long long>(v));
        ++shown;
    }
    std::fprintf(stderr, "\n");
    // The top of the stack as it is, and 64 bytes behind its first few values that point to
    // readable memory (objects a frame was working on).
    std::fprintf(stderr, "[ps4]   stack:");
    int pointed = 0;
    for (int i = 0; i < 24 && c->Rsp + 8 * (i + 1) <= end; ++i) {
        const std::uint64_t v = *reinterpret_cast<const std::uint64_t*>(c->Rsp + 8 * i);
        std::fprintf(stderr, "%s%016llX", i % 4 == 0 ? "\n[ps4]     " : " ", static_cast<unsigned long long>(v));
    }
    std::fprintf(stderr, "\n");
    for (int i = 0; i < 24 && pointed < 6 && c->Rsp + 8 * (i + 1) <= end; ++i) {
        const std::uint64_t v = *reinterpret_cast<const std::uint64_t*>(c->Rsp + 8 * i);
        if (v < 0x10000 || in_code(v) || (v >= c->Rsp && v < end)) continue;
        MEMORY_BASIC_INFORMATION m{};
        if (VirtualQuery(reinterpret_cast<const void*>(v), &m, sizeof m) == 0 || m.State != MEM_COMMIT ||
            (m.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)) == 0 ||
            v + 64 > reinterpret_cast<std::uintptr_t>(m.BaseAddress) + m.RegionSize) {
            continue;
        }
        ++pointed;
        std::fprintf(stderr, "[ps4]   at %016llX:", static_cast<unsigned long long>(v));
        for (int k = 0; k < 8; ++k) {
            std::fprintf(stderr, " %016llX", static_cast<unsigned long long>(reinterpret_cast<const std::uint64_t*>(v)[k]));
        }
        std::fprintf(stderr, "\n");
    }
    std::fflush(stderr);
    return EXCEPTION_CONTINUE_SEARCH;
}

// Called after every other vectored handler (guest_watch's page faults are theirs): an access
// to the first 64 KiB - a null pointer, or a title's deliberate crash (Bloodborne's panics
// write to address 0) - is reported once, before any frame-based handling or the end.
LONG WINAPI on_last_chance(EXCEPTION_POINTERS* e) {
    static LONG said = 0;
    const EXCEPTION_RECORD* r = e->ExceptionRecord;
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 && r->ExceptionInformation[1] < 0x10000 &&
        InterlockedExchange(&said, 1) == 0) {
        on_unhandled(e);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace
#endif

void install_crash_report() {
#if defined(_WIN32)
    find_code();
    SetUnhandledExceptionFilter(on_unhandled);
    AddVectoredExceptionHandler(0, on_last_chance);
#endif
}

}  // namespace ps4::libkernel
