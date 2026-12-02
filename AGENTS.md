# Agent rules — ps4-relinker

`ps4-relinker` is an **Ahead-of-Time static relinker / binary translator**. It takes a
decrypted PS4 x86-64 ELF (`eboot.elf`), rewrites PS4-specific ELF segments, NID import
tables, raw `syscall` sites and `fs:`-segment TLS accesses, and emits a native Windows PE
(`.exe`) or Linux ELF linked against our clean-room replacement libraries in `libs/`. GCN
shaders are translated to SPIR-V by the GPU library (`libs/libSceGnmDriver`) when a title
first binds them, and cached: most titles load shaders from data files at run time, so the
relinker never sees them (docs/gpu.md).

**It is NOT an emulator or VM.** Do not add an interpreter, JIT, CPU loop or instruction
emulator. Guest x86-64 code runs natively; we only relink and patch it.

## 1. Source policy (non-negotiable)

- Our own code is written from documented behaviour. NEVER copy code from Sony's SDK, firmware,
  leaked or proprietary material, or from anything whose licence or origin is unclear — not
  even "small" helpers, macros or comments.
- `reference/` is **read-only documentation**: use it only for struct layouts, error codes,
  enum values and NID hashes. Record the fact, not the code.
- **Open-source code may be used when its licence allows it and we follow its terms** (decided
  by the owner on 2026-12-02; the project is GPL-3.0-or-later):
  1. The licence must be compatible with ours: MIT, BSD, ISC, zlib, Apache-2.0, LGPL,
     GPL-2.0-or-later, GPL-3.0. Not: GPL-2.0-only, non-commercial or no-derivatives terms,
     "source available", or no licence at all.
  2. It lives whole under `third_party/<name>/` with its licence file and a `README.md` saying
     where it came from (URL, version or commit), its licence, and what we changed. Never paste
     pieces of it into our own files. List it in the README's licence section.
  3. Ask before adding one. A lane asks the main session. The main session may approve
     permissively licensed code of clear origin (a hardware vendor's or standards body's own
     release: AMD, Khronos, Mesa). Code from other PS4 emulators or homebrew toolchains needs
     the owner's yes each time, even when its licence allows it: such a project cannot license
     what it had no right to publish, and its origin has to be looked at first.
- Using other projects for *facts* (layouts, register fields, behaviour) needs no permission:
  write them down in your own words under `docs/spec/` with the source named.
- NEVER commit copyrighted assets, firmware, keys, game dumps, `.pkg/.self/.prx/.elf/.bin`
  files, or anything extracted from a console. Tests build synthetic inputs in memory.
- If you are unsure whether something is allowed, stop and ask the human.

## 2. Loud failure rule

- Every unimplemented PS4 library function MUST call
  `PS4_UNIMPLEMENTED("<library>", "<function_name>", "<NID>")` in its native implementation,
  which logs to stderr and throws
  `std::runtime_error("UNIMPLEMENTED: <library>::<function_name> (<NID>)")`.
- That exception must NEVER unwind into guest code or through a `sysv_abi` frame (guest
  frames have no unwind info; MinGW GCC crashes unwinding sysv_abi frames). Guest entry
  points therefore forward through `ps4::guest_call`, which logs `[ps4] FATAL: ...` and
  aborts. Unit tests call the native API and catch the exception.
- NEVER silently `return 0;` / `return SCE_OK;` from a stub. The only exception is a
  function whose line in `docs/debt/<library>.md` carries a `— noop: <reason>` annotation.
- Relinker code paths that are not done yet throw `UNIMPLEMENTED: relinker::<what>`
  (see `relinker/unimplemented.hpp`). Never emit a half-valid binary silently.
- Survey mode (`PS4RL_SURVEY=1`, docs/survey.md) is an opt-in diagnostic that logs and
  counts stubs instead of aborting. It is off by default and never a reason to weaken a stub.

## 3. Library conventions (`libs/`)

- One directory per PS4 module: `libs/<module>/{CMakeLists.txt,include/ps4/<module>.h,src/}`.
- Two layers per function (see the header comment in `libs/common/include/ps4/common.hpp`):
  1. Native API: `ps4::<module>::sceFoo(...)`, host ABI, holds the logic, may throw.
  2. Guest entry: `extern "C" PS4_API <ret> PS4_SYSV_ABI sceFoo(...)` whose body is ONLY
     `return ps4::guest_call<&ps4::<module>::sceFoo>("sceFoo", args...);`.
  Guest code uses the System V ABI, also on Windows. MSVC `cl.exe` cannot emit it — use
  MinGW-w64 or clang-cl.
- `libkernel` also hosts the runtime that relinker output calls (`ps4_start`, trap hooks,
  guest TLS; `ps4/libkernel_runtime.h`). The binary contract is `ps4/runtime_abi.hpp`:
  change both sides together and bump `kStartInfoVersion`.
- Export symbol name = the PS4 name if it starts with `sce`; otherwise `ps4_<name>`
  (avoids interposing libc/POSIX); unknown names → `ps4_nid_<mangled NID>`.
- Register every function with its NID: `PS4_REGISTER_NID(nid, name, fn)` for real
  implementations, `PS4_REGISTER_STUB(nid, name, fn)` for stubs. The relinker resolves
  imports through this table, never by guessing names.
- `src/*.gen.cpp` files are generated by `tools/gen_stubs.py`. Do not hand-edit them —
  move the function into a hand-written `src/*.cpp`, implement it, and re-run the generator
  (it skips NIDs/names that already have a `PS4_REGISTER_NID`).

## 4. Mandatory unit tests

- Every change that implements (not stubs) a function in `libs/` MUST add or extend a test
  in `tests/` exercising it (`tests/test_<module>.cpp`, registered in `tests/CMakeLists.txt`).
  Test the native API (`ps4::<module>::fn`); `check_repo.py` fails if no test names it.
- Every change in `relinker/` MUST keep `tests/test_elf_parser.cpp`, `test_patcher.cpp`
  and `test_pe_emitter.cpp` passing and add coverage for new behaviour.
- Tests use the tiny header framework in `tests/test_framework.hpp` (no external deps).

## 5. Build & verification (run before finishing ANY task)

Requirements: CMake ≥ 3.21, Ninja, a C++20 compiler (GCC ≥ 12 / Clang ≥ 15 / MinGW-w64),
Python ≥ 3.10. The first configure fetches Zydis, Vulkan-Headers and SPIRV-Headers (offline:
`-DFETCHCONTENT_SOURCE_DIR_<NAME>`). Install the Vulkan SDK (https://vulkan.lunarg.com/sdk/home)
so the SPIR-V the shader translator emits is checked with `spirv-val` in the tests (without it
they say validation was skipped; `-DPS4RL_REQUIRE_SPIRV_VAL=ON` makes it mandatory).
On Windows put the MinGW runtime (e.g. `C:\msys64\ucrt64\bin`) first on PATH: a different
`libstdc++-6.dll` (Git Bash ships one) makes binaries fail with 0xc0000139.

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build --output-on-failure
python tools/check_repo.py
```

A task is finished only when all four commands succeed with zero failures. Do not disable,
skip or weaken a test to make it pass. Report failures honestly.

## 6. Multi-agent coordination (`docs/debt/`)

1. Pick ONE unchecked item (`- [ ]`) from `docs/debt/<module>.md` that nobody has claimed.
2. Claim it by appending `— claimed: <agent-id>` to that line and commit that change alone.
3. Implement it in a hand-written `libs/<module>/src/*.cpp` + add its unit test.
4. Re-run `python tools/gen_stubs.py --db reference/dynlib/dynlib.xml` (or `--normalize`) so the
   generated stub disappears, then mark the line `- [x]` and drop the claim annotation.
5. Run the full verification in §5. One function or module per task — no drive-by
   refactors of other agents' claimed work.

Line format (parsed by `tools/check_repo.py`, see `docs/debt/README.md`):

```
- [ ] `sceKernelFoo` `AbCdEfGhIjK`
- [ ] `sceKernelFoo` `AbCdEfGhIjK` — claimed: agent-7
- [x] `sceKernelBar` `LmNoPqRsTuV`
- [x] `sceKernelBaz` `WxYz0123456` — noop: documented as advisory only, safe to ignore
```

## 7. Crash-driven workflow

Run a translated title; the first `UNIMPLEMENTED: lib::fn (NID)` it hits is the next thing
to implement. Prefer the function that blocks the most titles. Never paper over a crash.

## 8. Repo layout

| Path | Purpose |
|---|---|
| `relinker/` | CLI + core: ELF parser, Zydis-verified patcher, PE emitter, NID resolver |
| `libs/common/` | `PS4_UNIMPLEMENTED`, ABI/export macros, NID registry (header-only) |
| `libs/<module>/` | Native replacement for a PS4 system module |
| `tools/` | `gen_stubs.py` (NID DB → stubs + debt), `check_repo.py` (CI guard) |
| `docs/debt/` | Per-module NID checklists (union-merged) |
| `tests/` | Unit tests (CTest) |
| `reference/` | Local, git-ignored, read-only docs. Never copy from it. |

## 9. Style

- C++20, no exceptions disabled, no RTTI tricks, no global mutable state outside libs.
- Bounds-check every read of untrusted input (ELF files are untrusted).
- Keep diffs small and focused; explain *why* in commit messages.
