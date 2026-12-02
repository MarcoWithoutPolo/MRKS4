// libkernel: helpers the title's own libc (a FreeBSD libc) calls into the kernel library for.
//
// - __elf_phdr_match_addr(info, addr): whether `addr` lies in an executable PT_LOAD segment
//   of the module `info` describes (struct dl_phdr_info). libc's __cxa_finalize uses it to
//   pick the atexit handlers that belong to a module being unloaded.
// - __pthread_cxa_finalize(info): the thread library's part of unloading a module: it drops
//   the module's pthread_atfork handlers. The PS4 kernel library exports no pthread_atfork and
//   a title cannot fork, so there are none: nothing to drop (noop, docs/debt/libkernel.md).
// - _is_signal_return(pc): whether a frame returns into the signal trampoline (the unwinder
//   asks). No signal is ever delivered to a relinked title (signal.cpp), so no frame does.
//
// Layouts (FreeBSD amd64): struct dl_phdr_info starts {Elf64_Addr dlpi_addr; const char*
// dlpi_name; const Elf64_Phdr* dlpi_phdr; Elf64_Half dlpi_phnum; ...}; Elf64_Phdr is 56 bytes
// {u32 p_type, u32 p_flags, u64 p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align};
// PT_LOAD = 1, PF_X = 1.

#include "ps4/libkernel.h"

namespace ps4::libkernel {

int32_t elf_phdr_match_addr(const DlPhdrInfo* info, uint64_t addr) {
    if (info == nullptr || info->dlpi_phdr == nullptr) return 0;
    for (uint16_t i = 0; i < info->dlpi_phnum; ++i) {
        const ElfPhdr& ph = info->dlpi_phdr[i];
        if (ph.p_type != kPtLoad || (ph.p_flags & kPfX) == 0) continue;
        const uint64_t base = info->dlpi_addr + ph.p_vaddr;
        if (addr >= base && addr - base < ph.p_memsz) return 1;
    }
    return 0;
}

void pthread_cxa_finalize(const DlPhdrInfo* info) {
    (void)info;  // no pthread_atfork handlers can exist (see above)
}

int32_t is_signal_return(uint64_t pc) {
    (void)pc;  // no signal is ever delivered, so no frame returns into a signal trampoline
    return 0;
}

}  // namespace ps4::libkernel

// ---- Guest entry points -------------------------------------------------------
namespace k = ps4::libkernel;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI ps4___elf_phdr_match_addr(const k::DlPhdrInfo* info, uint64_t addr) {
    return ps4::guest_call<&k::elf_phdr_match_addr>("__elf_phdr_match_addr", info, addr);
}
PS4_REGISTER_NID("Fjc4-n1+y2g", "__elf_phdr_match_addr", ps4___elf_phdr_match_addr);

PS4_API void PS4_SYSV_ABI ps4___pthread_cxa_finalize(const k::DlPhdrInfo* info) {
    ps4::guest_call<&k::pthread_cxa_finalize>("__pthread_cxa_finalize", info);
}
PS4_REGISTER_NID("kbw4UHHSYy0", "__pthread_cxa_finalize", ps4___pthread_cxa_finalize);

PS4_API int32_t PS4_SYSV_ABI ps4__is_signal_return(uint64_t pc) {
    return ps4::guest_call<&k::is_signal_return>("_is_signal_return", pc);
}
PS4_REGISTER_NID("crb5j7mkk1c", "_is_signal_return", ps4__is_signal_return);

}  // extern "C"
