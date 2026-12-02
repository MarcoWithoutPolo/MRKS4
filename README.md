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
in `rsi` and `rdx`; see `libs/common/include/ps4/runtime_abi.hpp`). A run stops at the first
`UNIMPLEMENTED` call; that call is the next thing to implement (see `docs/debt/`). The GPU
back end and its stages are described in [docs/gpu.md](docs/gpu.md).

## Title progress

How far a retail test title gets (the dump is not in the repository). Milestones and their
weights (each one's estimated share of the work) live in `docs/progress.json`; the last run
and the import counts are measured by `tools/title_progress.py`, which `tools/run_title.ps1`
runs after every run. `tools/check_repo.py` fails when this section is out of date.

<!-- title-progress:begin -->
| Milestone | Weight | Status | Progress |
|---|---:|---|---|
| Relink: ELF to Windows .exe with bundled modules, TLS and relocations | 10 | done | `████████████████████` 100.0% |
| Boot: module start-up, memory, threads, files, clocks | 10 | done | `████████████████████` 100.0% |
| System services: user, PSN id, trophies, save data, network state | 5 | done | `████████████████████` 100.0% |
| Display and GPU setup: window, display buffers, compute queue | 5 | done | `████████████████████` 100.0% |
| Audio, input and network setup | 5 | in progress: audio plays, ATRAC9 decoder built (AJM batches not reached), network set up offline | `███████████████░░░░░` 75.0% |
| GPU command processing (stage G1) | 10 | done: the title runs its main loop at 60 flips/s (~2000 draws, ~38 dispatches per frame, counted not rendered) | `████████████████████` 100.0% |
| First frame on screen (stage G2) | 10 | done: the intro movie renders through translated shaders on Vulkan and is presented | `████████████████████` 100.0% |
| Start menu rendered (stage G3: shaders, draws, textures) | 25 | in progress: the title screen renders (MRT, depth, BC textures, 1D untiling); next: 2D-tiled textures, stencil, culling, performance | `████████████░░░░░░░░` 60.0% |
| In-game | 10 | not started | `░░░░░░░░░░░░░░░░░░░░` 0.0% |
| Playable: controls, decoded audio, saves, stable frame rate | 10 | not started | `░░░░░░░░░░░░░░░░░░░░` 0.0% |
| **Overall** | **100** | | `██████████████░░░░░░` 69.0% |

Last run (2026-11-26): stops at `timeout after 60 s`.

Imports of the test title and its bundled modules that our libraries implement (imports bound to a bundled module are relinked as they are):

| Library | Implemented imports | Progress |
|---|---:|---|
| [libkernel](docs/debt/libkernel.md) | 119 / 148 | `████████████████░░░░` 80.4% |
| [libSceAjm](docs/debt/libSceAjm.md) | 6 / 11 | `███████████░░░░░░░░░` 54.5% |
| [libSceAppContentUtil](docs/debt/libSceAppContentUtil.md) | 1 / 26 | `█░░░░░░░░░░░░░░░░░░░` 3.8% |
| [libSceAudioOut](docs/debt/libSceAudioOut.md) | 6 / 6 | `████████████████████` 100.0% |
| [libSceCommonDialog](docs/debt/libSceCommonDialog.md) | 1 / 1 | `████████████████████` 100.0% |
| [libSceDiscMap](docs/debt/libSceDiscMap.md) | 2 / 2 | `████████████████████` 100.0% |
| libSceErrorDialog (no library yet) | 0 / 4 | `░░░░░░░░░░░░░░░░░░░░` 0.0% |
| [libSceGnmDriver](docs/debt/libSceGnmDriver.md) | 20 / 85 | `█████░░░░░░░░░░░░░░░` 23.5% |
| [libSceHttp](docs/debt/libSceHttp.md) | 8 / 18 | `█████████░░░░░░░░░░░` 44.4% |
| [libSceLibcInternal](docs/debt/libSceLibcInternal.md) | 1 / 17 | `█░░░░░░░░░░░░░░░░░░░` 5.9% |
| [libSceMsgDialog](docs/debt/libSceMsgDialog.md) | 0 / 3 | `░░░░░░░░░░░░░░░░░░░░` 0.0% |
| [libSceNet](docs/debt/libSceNet.md) | 4 / 30 | `███░░░░░░░░░░░░░░░░░` 13.3% |
| [libSceNetCtl](docs/debt/libSceNetCtl.md) | 6 / 6 | `████████████████████` 100.0% |
| [libSceNpManager](docs/debt/libSceNpManager.md) | 6 / 14 | `█████████░░░░░░░░░░░` 42.9% |
| [libSceNpTrophy](docs/debt/libSceNpTrophy.md) | 7 / 7 | `████████████████████` 100.0% |
| [libScePad](docs/debt/libScePad.md) | 7 / 7 | `████████████████████` 100.0% |
| [libScePlayGo](docs/debt/libScePlayGo.md) | 10 / 10 | `████████████████████` 100.0% |
| [libSceSaveData](docs/debt/libSceSaveData.md) | 8 / 8 | `████████████████████` 100.0% |
| [libSceSaveDataDialog](docs/debt/libSceSaveDataDialog.md) | 0 / 5 | `░░░░░░░░░░░░░░░░░░░░` 0.0% |
| [libSceSsl](docs/debt/libSceSsl.md) | 2 / 2 | `████████████████████` 100.0% |
| [libSceSysmodule](docs/debt/libSceSysmodule.md) | 2 / 2 | `████████████████████` 100.0% |
| [libSceSystemService](docs/debt/libSceSystemService.md) | 5 / 6 | `█████████████████░░░` 83.3% |
| [libSceUserService](docs/debt/libSceUserService.md) | 5 / 5 | `████████████████████` 100.0% |
| [libSceVideodec](docs/debt/libSceVideodec.md) | 6 / 6 | `████████████████████` 100.0% |
| [libSceVideoOut](docs/debt/libSceVideoOut.md) | 11 / 13 | `█████████████████░░░` 84.6% |
| Bound to bundled modules (dlcldr, libSceFios2, libc) | 148 | relinked |
| **All imports** | **391 / 590** | `█████████████░░░░░░░` 66.3% |
<!-- title-progress:end -->

## Library progress

PS4 system modules with a clean-room replacement in `libs/`: share of their exported NIDs
that are implemented (not `PS4_UNIMPLEMENTED` stubs). Generated from `docs/debt/` by
`tools/gen_stubs.py`; `tools/check_repo.py` fails when it is out of date.

<!-- library-progress:begin -->
| Library | Implemented NIDs | Progress |
|---|---:|---|
| [libc](docs/debt/libc.md) | 8 / 2092 | `█░░░░░░░░░░░░░░░░░░░` 0.4% |
| [libkernel](docs/debt/libkernel.md) | 204 / 472 | `█████████░░░░░░░░░░░` 43.2% |
| [libSceAjm](docs/debt/libSceAjm.md) | 12 / 16 | `███████████████░░░░░` 75.0% |
| [libSceAppContentUtil](docs/debt/libSceAppContentUtil.md) | 3 / 33 | `██░░░░░░░░░░░░░░░░░░` 9.1% |
| [libSceAudio3d](docs/debt/libSceAudio3d.md) | 15 / 21 | `██████████████░░░░░░` 71.4% |
| [libSceAudioOut](docs/debt/libSceAudioOut.md) | 7 / 9 | `████████████████░░░░` 77.8% |
| [libSceAvPlayer](docs/debt/libSceAvPlayer.md) | 16 / 20 | `████████████████░░░░` 80.0% |
| [libSceCommonDialog](docs/debt/libSceCommonDialog.md) | 1 / 2 | `██████████░░░░░░░░░░` 50.0% |
| [libSceDiscMap](docs/debt/libSceDiscMap.md) | 2 / 2 | `████████████████████` 100.0% |
| [libSceFiber](docs/debt/libSceFiber.md) | 6 / 15 | `████████░░░░░░░░░░░░` 40.0% |
| [libSceGnmDriver](docs/debt/libSceGnmDriver.md) | 40 / 102 | `████████░░░░░░░░░░░░` 39.2% |
| [libSceHttp](docs/debt/libSceHttp.md) | 30 / 83 | `███████░░░░░░░░░░░░░` 36.1% |
| [libSceImeDialog](docs/debt/libSceImeDialog.md) | 5 / 8 | `████████████░░░░░░░░` 62.5% |
| [libSceLibcInternal](docs/debt/libSceLibcInternal.md) | 2 / 2 | `████████████████████` 100.0% |
| [libSceMsgDialog](docs/debt/libSceMsgDialog.md) | 4 / 10 | `████████░░░░░░░░░░░░` 40.0% |
| [libSceNet](docs/debt/libSceNet.md) | 23 / 64 | `███████░░░░░░░░░░░░░` 35.9% |
| [libSceNetCtl](docs/debt/libSceNetCtl.md) | 8 / 13 | `████████████░░░░░░░░` 61.5% |
| [libSceNpAuth](docs/debt/libSceNpAuth.md) | 7 / 10 | `██████████████░░░░░░` 70.0% |
| [libSceNpCommerce](docs/debt/libSceNpCommerce.md) | 4 / 9 | `█████████░░░░░░░░░░░` 44.4% |
| [libSceNpManager](docs/debt/libSceNpManager.md) | 40 / 49 | `████████████████░░░░` 81.6% |
| [libSceNpMatching2](docs/debt/libSceNpMatching2.md) | 54 / 55 | `████████████████████` 98.2% |
| [libSceNpScore](docs/debt/libSceNpScore.md) | 38 / 38 | `████████████████████` 100.0% |
| [libSceNpTrophy](docs/debt/libSceNpTrophy.md) | 7 / 16 | `█████████░░░░░░░░░░░` 43.8% |
| [libSceNpTus](docs/debt/libSceNpTus.md) | 95 / 95 | `████████████████████` 100.0% |
| [libSceNpUtility](docs/debt/libSceNpUtility.md) | 3 / 26 | `██░░░░░░░░░░░░░░░░░░` 11.5% |
| [libSceNpWebApi](docs/debt/libSceNpWebApi.md) | 29 / 35 | `█████████████████░░░` 82.9% |
| [libScePad](docs/debt/libScePad.md) | 14 / 14 | `████████████████████` 100.0% |
| [libScePlayGo](docs/debt/libScePlayGo.md) | 14 / 15 | `███████████████████░` 93.3% |
| [libSceRtc](docs/debt/libSceRtc.md) | 12 / 37 | `██████░░░░░░░░░░░░░░` 32.4% |
| [libSceSaveData](docs/debt/libSceSaveData.md) | 10 / 21 | `██████████░░░░░░░░░░` 47.6% |
| [libSceSaveDataDialog](docs/debt/libSceSaveDataDialog.md) | 4 / 10 | `████████░░░░░░░░░░░░` 40.0% |
| [libSceShareUtility](docs/debt/libSceShareUtility.md) | 3 / 4 | `███████████████░░░░░` 75.0% |
| [libSceSsl](docs/debt/libSceSsl.md) | 2 / 16 | `██░░░░░░░░░░░░░░░░░░` 12.5% |
| [libSceSysmodule](docs/debt/libSceSysmodule.md) | 3 / 5 | `████████████░░░░░░░░` 60.0% |
| [libSceSystemService](docs/debt/libSceSystemService.md) | 7 / 15 | `█████████░░░░░░░░░░░` 46.7% |
| [libSceUserService](docs/debt/libSceUserService.md) | 6 / 9 | `█████████████░░░░░░░` 66.7% |
| [libSceVideodec](docs/debt/libSceVideodec.md) | 6 / 6 | `████████████████████` 100.0% |
| [libSceVideoOut](docs/debt/libSceVideoOut.md) | 14 / 36 | `████████░░░░░░░░░░░░` 38.9% |
| **All libraries** | **758 / 3485** | `████░░░░░░░░░░░░░░░░` 21.8% |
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

Controls: a DualSense (PS5 controller, USB; Bluetooth input too) is used first, with its touch
pad, motion sensors (acceleration, angular velocity, orientation), rumble and light bar
(`PS4RL_PAD_TRACE=1` prints what the title gets). Else an XInput game controller (Xbox-style) maps onto the DualShock 4 (A Cross, B Circle,
X Square, Y Triangle, LB/RB L1/R1, triggers L2/R2, Start Options, Back touch-pad click). Without
one the keyboard is read while the game window has focus: arrows D-pad, W/A/S/D and I/J/K/L the
sticks, Enter/Space Cross, Escape/Backspace Circle, F Square, R Triangle, Q/E L1/R1, 1/3 L2/R2,
Z/C L3/R3, Tab Options, T touch pad. Audio plays on the default output device; relinked titles
are offline (no PSN, no HTTP).

Scripted input for unattended runs: `PS4RL_PAD_SCRIPT=<file>` merges timed events into what
the controller reports, one a line, seconds from the title's first pad read (`#` comments):

```
20   accel 1 0 0          # held sideways (accelerometer in g: x right, y up, z to the player)
26   gyro 0 10 0          # angular velocity in rad/s
30   tap cross            # also: down / up <button>
31   stick left 255 128   # 0..255, 128 the centre
32   trigger r2 255       # the R2 button is down above 30
```

Buttons: cross circle square triangle l1 r1 l2 r2 l3 r3 options touchpad up down left right.
The log names each event as it fires.

To check audio decoding against a title's own files (output stays in `build/`):
`python tools/psarc.py list|extract <archive.psarc> ...` unpacks PSARC archives, and
`build/bin/ps4rl_at9_wav <file> <out_dir>` decodes every ATRAC9 stream it finds to `.wav`
(the decoder follows the clean-room spec in `docs/audio/atrac9.md`).

NID stubs and the `docs/debt/` checklists are generated from a NID database:

```sh
python tools/gen_stubs.py --db reference/dynlib/dynlib.xml   # or a ps4libdoc JSON folder
```

## Contributing

Read [AGENTS.md](AGENTS.md) first (applies to humans too): source policy (what may and may not be copied), loud failures,
mandatory tests, and the `docs/debt/` claim workflow.
