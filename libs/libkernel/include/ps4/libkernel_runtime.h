#pragma once
// libkernel runtime: process start, trap hooks for patched instructions, guest TLS.
// The binary contract with relinker output is ps4/runtime_abi.hpp.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

#include "ps4/common.hpp"
#include "ps4/runtime_abi.hpp"

// ---- Native C++ API (host ABI, may throw; unit tests call these) ----
namespace ps4::libkernel::rt {

/// Applies `*target = *slot + addend` for each fixup.
PS4_API void apply_fixups(const ps4::rt::ImportFixup* fixups, std::size_t count);

/// Registers the static TLS layout of every linked module (index k-1 = TLS module k);
/// threads created afterwards get a copy of each block. Validates offsets/alignment.
PS4_API void set_tls_modules(const ps4::rt::TlsModule* modules, std::size_t count);

/// Single-module form of set_tls_modules (the executable only, TLS module 1).
PS4_API void set_tls_template(const void* image, std::size_t filesz, std::size_t memsz,
                              std::size_t align);

/// Folder containing the running executable.
PS4_API std::filesystem::path host_executable_dir();
/// Mounts /app0 (read-only, if `app0_dir` is set) and the writable /temp0, /download0, /data
/// (ps4fs/<name> next to the executable, created if missing).
PS4_API void mount_title_filesystem(const char* app0_dir);

/// Records the executable's process-parameter block (sceKernelGetProcParam returns it).
PS4_API void set_proc_param(void* address);

/// __tls_get_addr: address of `index->offset` in TLS module `index->module` for the
/// calling thread. Throws for an unknown module or an offset outside its block.
PS4_API void* tls_get_addr(const ps4::rt::TlsIndex* index);

/// Runs bundled modules' initializers in order (see ps4::rt::ModuleInit). Throws if one
/// returns a negative value.
PS4_API void run_module_inits(const ps4::rt::ModuleInit* inits, std::size_t count);
/// Records the bundled modules linked into the image (for sceKernelLoadStartModule).
PS4_API void set_linked_modules(const ps4::rt::LinkedModule* modules, std::size_t count);

/// The calling thread's guest thread pointer (what guest code sees as fs:[0]).
/// Created on first use: static TLS block initialised from the template, then the TCB.
PS4_API std::uint8_t* thread_pointer();

/// Handles a patched `mov r64, fs:[disp32]`: dest = *(uint64_t*)(tp + disp).
PS4_API void handle_fs_load(ps4::rt::GuestFrame& frame, std::uint64_t info);

/// Handles a patched `syscall` (FreeBSD convention: number in rax, arguments in
/// rdi, rsi, rdx, r10, r8, r9; result in rax, carry flag set on error with rax = errno).
/// Unknown numbers throw UNIMPLEMENTED: libkernel::syscall_<n> (syscall).
PS4_API void handle_syscall(ps4::rt::GuestFrame& frame, std::uint64_t site);

/// Builds the startup block the guest entry receives in rdi (layout: runtime_abi.hpp).
/// The block stores the given string pointers; they must outlive the guest.
PS4_API std::vector<std::uint64_t> build_entry_block(std::uint64_t entry,
                                                     const std::vector<const char*>& argv,
                                                     const std::vector<const char*>& envp);

/// Address of the cleanup function passed in rsi and rdx (flushes stdio when called).
PS4_API std::uint64_t guest_cleanup_address();

/// Calls `entry` as a System V function: rdi = block, rsi = rdx = cleanup.
/// Returns whatever the entry returns in eax (real titles normally call exit() instead).
PS4_API int call_guest_entry(std::uint64_t entry, std::uint64_t* block);

/// Validates `info`, applies fixups, sets up TLS and runs the guest entry point.
/// Returns the guest's exit code (ps4_start passes it to exit()).
PS4_API int run(const ps4::rt::StartInfo* info);

}  // namespace ps4::libkernel::rt

// ---- Hooks called by relinker-generated code (host ABI). Never throw: abort on error. ----
extern "C" {

PS4_API void ps4_start(const ps4::rt::StartInfo* info);
PS4_API void ps4_trap_syscall(ps4::rt::GuestFrame* frame, std::uint64_t site);
PS4_API void ps4_trap_fs_load(ps4::rt::GuestFrame* frame, std::uint64_t info);
/// Target of the relinker's per-import stub (message in rcx and rdi, guest return address on
/// the stack). System V so that survey mode (ps4/survey.h) can return to the guest: it then
/// yields ps4::kSurveyFailure sign-extended; otherwise it logs and aborts.
PS4_API std::int64_t PS4_SYSV_ABI ps4_unresolved_import(const char* what);

}  // extern "C"
