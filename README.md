# ps4-relinker

A clean-room, open-source **Ahead-of-Time static relinker and binary translator** for
decrypted PS4 x86-64 executables. It is *not* an emulator: guest code runs natively after
its PS4-specific pieces are rewritten.

Pipeline:

1. **Parse** the PS4 ELF (`PT_LOAD`, `PT_DYNAMIC`, `PT_SCE_DYNLIBDATA`, `PT_SCE_RELRO`,
   `PT_TLS`), its NID import table and all dynamic relocations — *working*.
2. **Patch** raw `syscall` (`0F 05`) and every instruction with an `fs:` memory operand
   (`fs:[0]`, `fs:[disp32]`, `fs:[base + index*scale + disp]`, loads, stores and
   read-modify-write): a [Zydis](https://github.com/zyantific/zydis) linear sweep finds them
   at exact instruction boundaries, then each site becomes a `jmp` into a trampoline that
   calls `libkernel` (`ps4_trap_syscall` / `ps4_trap_fs_load`); generic `fs:` forms are
   re-encoded by Zydis against the guest thread pointer — *working*. Sites that cannot be
   rewritten safely are reported (or turned into `ud2` with `--allow-unpatched`).
3. **Translate** AMD GCN shaders to SPIR-V — *TODO*.
4. **Emit** a native PE32+ `.exe` at ImageBase `0x3F0000` with guest code at its original
   address `0x400000` (ASLR off), statically applied relocations, and an Import Address Table
   bound to the `libs/*.dll` exports chosen by each library's own NID table. Imports without a
   native export get a stub that aborts with `UNIMPLEMENTED: <module>::nid_<NID>` —
   *working for Windows*; `--target linux` is TODO.

At run time `libkernel`'s `ps4_start` copies resolved imports into the guest GOT, sets up the
guest thread pointer and static TLS, and calls the guest entry point System V style with the
FreeBSD process-start layout (`rdi` → `{argc, argv…, 0, envp…, 0, auxv…}`, cleanup function
in `rsi` and `rdx`; see `libs/common/include/ps4/runtime_abi.hpp`). That layout is not yet
confirmed on a retail title: `--dump-entry` shows what a real `_start` reads. Only a handful of
syscalls and library functions are implemented so far: real titles stop at the first
`UNIMPLEMENTED` call (see `docs/debt/`).

## Library progress

PS4 system modules with a clean-room replacement in `libs/`: share of their exported NIDs
that are implemented (not `PS4_UNIMPLEMENTED` stubs). Generated from `docs/debt/` by
`tools/gen_stubs.py`; `tools/check_repo.py` fails when it is out of date.

<!-- library-progress:begin -->
| Library | Implemented NIDs | Progress |
|---|---:|---|
| [libc](docs/debt/libc.md) | 8 / 2092 | `█░░░░░░░░░░░░░░░░░░░` 0.4% |
| [libkernel](docs/debt/libkernel.md) | 122 / 427 | `██████░░░░░░░░░░░░░░` 28.6% |
| [libSceAjm](docs/debt/libSceAjm.md) | 6 / 15 | `████████░░░░░░░░░░░░` 40.0% |
| [libSceAppContentUtil](docs/debt/libSceAppContentUtil.md) | 1 / 14 | `█░░░░░░░░░░░░░░░░░░░` 7.1% |
| [libSceAudioOut](docs/debt/libSceAudioOut.md) | 6 / 8 | `███████████████░░░░░` 75.0% |
| [libSceCommonDialog](docs/debt/libSceCommonDialog.md) | 1 / 2 | `██████████░░░░░░░░░░` 50.0% |
| [libSceDiscMap](docs/debt/libSceDiscMap.md) | 2 / 2 | `████████████████████` 100.0% |
| [libSceGnmDriver](docs/debt/libSceGnmDriver.md) | 7 / 95 | `█░░░░░░░░░░░░░░░░░░░` 7.4% |
| [libSceLibcInternal](docs/debt/libSceLibcInternal.md) | 1 / 1 | `████████████████████` 100.0% |
| [libSceNet](docs/debt/libSceNet.md) | 2 / 63 | `█░░░░░░░░░░░░░░░░░░░` 3.2% |
| [libSceNetCtl](docs/debt/libSceNetCtl.md) | 7 / 10 | `██████████████░░░░░░` 70.0% |
| [libSceNpManager](docs/debt/libSceNpManager.md) | 1 / 39 | `█░░░░░░░░░░░░░░░░░░░` 2.6% |
| [libSceNpTrophy](docs/debt/libSceNpTrophy.md) | 7 / 14 | `██████████░░░░░░░░░░` 50.0% |
| [libScePad](docs/debt/libScePad.md) | 3 / 13 | `█████░░░░░░░░░░░░░░░` 23.1% |
| [libScePlayGo](docs/debt/libScePlayGo.md) | 10 / 14 | `██████████████░░░░░░` 71.4% |
| [libSceSaveData](docs/debt/libSceSaveData.md) | 2 / 13 | `███░░░░░░░░░░░░░░░░░` 15.4% |
| [libSceSysmodule](docs/debt/libSceSysmodule.md) | 2 / 3 | `█████████████░░░░░░░` 66.7% |
| [libSceSystemService](docs/debt/libSceSystemService.md) | 3 / 12 | `█████░░░░░░░░░░░░░░░` 25.0% |
| [libSceUserService](docs/debt/libSceUserService.md) | 5 / 7 | `██████████████░░░░░░` 71.4% |
| [libSceVideoOut](docs/debt/libSceVideoOut.md) | 7 / 35 | `████░░░░░░░░░░░░░░░░` 20.0% |
| **All libraries** | **203 / 2879** | `█░░░░░░░░░░░░░░░░░░░` 7.1% |
<!-- library-progress:end -->

## Build

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build --output-on-failure
```

On Windows use MinGW-w64 (e.g. MSYS2 UCRT64) or clang-cl: the replacement libraries export
System V ABI functions, which MSVC `cl.exe` cannot compile. With MinGW, put its runtime first
on `PATH` (e.g. `C:\msys64\ucrt64\bin`) when running tests or translated titles.

The first configure downloads Zydis v4.1.1 with `FetchContent`; for offline builds pass
`-DFETCHCONTENT_SOURCE_DIR_ZYDIS=<path to a zydis checkout with submodules>`.

## Usage

A dumped `eboot.bin` is often still a SELF container with plain-text segments; turn it into
the ELF the relinker accepts first (encrypted SELFs are refused):

```sh
python tools/self_to_elf.py <dump>/eboot.bin eboot.elf
```

```sh
build/bin/ps4-relinker eboot.elf --dump-imports
build/bin/ps4-relinker eboot.elf --dump-segments
build/bin/ps4-relinker eboot.elf --dump-entry      # which registers/stack slots _start reads
build/bin/ps4-relinker eboot.elf -o build/bin/game.exe   # keep it next to the DLLs
```

Titles ship some libraries themselves (`sce_module/libc.prx`, `libSceFios2.prx`, ...). Unwrap
them the same way and link them into the executable; imports from a bundled module then bind
straight to its exports, every module gets its own TLS block, and their `DT_INIT` run (in
dependency order) before the title's entry point:

```sh
python tools/self_to_elf.py <dump>/sce_module/libc.prx libc.elf
build/bin/ps4-relinker eboot.elf -o build/bin/game.exe --module libc.elf --module libSceFios2.elf
```

For the crash-driven loop there is a one-step helper (Windows): it unwraps missing ELFs from
`games/<Title>/uroot/`, builds, relinks with every bundled module and `--app0`, runs the title
with a timeout and prints where it stopped:

```powershell
powershell -File tools/run_title.ps1 -Title games/<Title>
```

NID stubs and the `docs/debt/` checklists are generated from a NID database:

```sh
python tools/gen_stubs.py --db reference/dynlib/dynlib.xml   # or a ps4libdoc JSON folder
```

## Contributing

Read [AGENTS.md](AGENTS.md) first (applies to humans too): clean-room policy, loud failures,
mandatory tests, and the `docs/debt/` claim workflow.
