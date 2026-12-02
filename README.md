# MRKS4

**An open-source, clean-room ahead-of-time relinker that runs PlayStation 4 games natively on PC.**

MRKS4 takes the executable of a PS4 game **you own and dumped from your own console**, rewrites
the parts that only make sense on a PS4 (system calls, thread-local storage, library imports)
and links it against our own re-implementations of the PS4 system libraries. The result is a
native Windows program.

It is **not an emulator**: the game's x86-64 code runs directly on your CPU. Graphics are
translated from the PS4's AMD GCN shaders to Vulkan the first time a game uses them.

> ⚠️ **Early and experimental.** No game is playable yet. Expect crashes, missing graphics and
> missing sound. Right now this project is for people who want to help build it.

**Jump to:** [Status](#status) · [Building](#building) · [Running a game](#running-a-game) ·
[Contributing](#contributing) · [Legal](#legal)

---

## What you need

- Windows 10 or 11 with a GPU that supports Vulkan 1.3 (NVIDIA, AMD or Intel).
- A PS4 game **that you own**, dumped from **your own console**, whose executable your console
  has already decrypted. MRKS4 never decrypts anything and contains no keys.
- To build: [MSYS2](https://www.msys2.org/) (UCRT64: GCC, CMake, Ninja), Python 3.10+, and
  optionally the [Vulkan SDK](https://vulkan.lunarg.com/sdk/home) for shader validation in tests.

MRKS4 does **not** include, and will never include or link to: games or game files, PS4
firmware or system software, encryption keys, or Sony SDK files. See [LEGAL.md](LEGAL.md).

## How it works

1. **Parse** the game's decrypted executable (ELF): segments, library imports (by NID),
   relocations, thread-local storage.
2. **Patch** PS4-only instructions — raw `syscall`s and `fs:` thread-pointer accesses — into
   calls to our runtime. A [Zydis](https://github.com/zyantific/zydis) disassembly finds every
   site; anything that cannot be rewritten safely is reported, never silently skipped.
3. **Link** a native `.exe` whose imports bind to our clean-room libraries in [`libs/`](libs/),
   one per PS4 system module (kernel, graphics, audio, pad, save data, ...). Libraries the game
   ships itself are linked in as they are.
4. **Run**: GPU command buffers go through our own command processor and are drawn with
   Vulkan; GCN shaders are translated to SPIR-V and cached ([docs/gpu.md](docs/gpu.md)).

Anything a game needs that is not implemented yet stops the run with a clear
`UNIMPLEMENTED: <library>::<function>` message. That message is the next thing to build.

## Status

| Area | State |
|---|---|
| Relinking, boot, threads, memory, files, clocks | working |
| GPU: command processing, GCN → SPIR-V translation, Vulkan rendering | working, many gaps |
| Audio output, ATRAC9 decoding | working, partial |
| Controllers (DualSense, Xbox-style, keyboard) | working |
| Save data, trophies (local), PlayGo | working |
| Online services | offline only — every game sees "no PSN account" |
| Performance | not yet real time in heavy scenes |

### Compatibility

Games the developers test with copies they own. "Boots" only means the game starts and runs
its own code.

| Game | Furthest point | Main open problems |
|---|---|---|
| inFAMOUS Second Son | in game (tutorial area), rendered | one shadow cascade too dark, a glitch while dashing, ~20 fps |
| Bloodborne | title screen and first-launch settings, rendered | stops at the opening movie (video player library not written yet) |
| God of War (2018) | boots, starts its GPU work | missing shader instructions in the GCN translator, one unnamed library function |

Want to add a game? Open a **Compatibility report** issue (see [Contributing](#contributing)).

Per-library progress, function by function: [`docs/debt/`](docs/debt/).

### Title progress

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

### Library progress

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

## Building

From an MSYS2 UCRT64 shell (or any shell with `C:\msys64\ucrt64\bin` first on `PATH`):

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
python tools/check_repo.py
```

The first configure downloads Zydis, Vulkan-Headers and SPIRV-Headers. MSVC's `cl.exe` cannot
build the libraries (they export System V ABI functions); use MinGW-w64 or clang-cl.

## Running a game

A dumped `eboot.bin` is usually a SELF container. If its segments are already decrypted (your
console did that when you dumped it), unwrap it into the ELF MRKS4 reads. Encrypted SELFs are
refused.

```sh
python tools/self_to_elf.py <your dump>/eboot.bin eboot.elf
build/bin/ps4-relinker eboot.elf -o build/bin/game.exe
```

Games ship some libraries of their own (`sce_module/*.prx`); unwrap and link them too with
`--module <file>.elf`. On Windows, one command does all of it for a dump folder:

```powershell
powershell -File tools/run_title.ps1 -Title <path to your dump folder>
```

**Controls:** a DualSense (USB or Bluetooth) is used first, then an Xbox-style controller,
then the keyboard (arrows = D-pad, WASD / IJKL = sticks, Enter = Cross, Esc = Circle,
F = Square, R = Triangle, Q/E = L1/R1, 1/3 = L2/R2, Tab = Options).

Useful switches for debugging (environment variables): `PS4RL_STATS=1` (per-second stats),
`PS4RL_MONITOR=2` (open the window on another monitor), `PS4RL_MUTE_AUDIO=1`,
`PS4RL_PAD_SCRIPT=<file>` (scripted input). More in [docs/gpu.md](docs/gpu.md).

## Contributing

Everyone is welcome — C++, GPU, audio, reverse-engineering-free API research, testing and
documentation all help. Start with **[CONTRIBUTING.md](CONTRIBUTING.md)**. The short version:

- **Clean room.** Never copy code from emulators, SDKs or leaked material. Implement from
  documented behaviour and observed facts (struct layouts, error codes, register fields).
  AMD's public GPU documentation is fine.
- **Loud failures.** Unimplemented means a clear `UNIMPLEMENTED` stop — never a silent success.
- **Tests.** Every implemented function gets a unit test; the four commands above must pass.
- **Pick work without collisions.** [`docs/debt/`](docs/debt/) lists every library function;
  claim one line, implement it, tick it off.

Questions and ideas: **Discussions**. Bugs and game reports: **Issues** (templates provided).
Look for the `good first issue` label.

## Legal

MRKS4 is an independent project and is **not affiliated with, endorsed or sponsored by Sony
Interactive Entertainment**. "PlayStation", "PS4" and "DualSense" are trademarks of Sony
Interactive Entertainment Inc., used here only to describe compatibility. Game titles are
trademarks of their owners, named only in compatibility reports.

The repository contains no copyrighted material from Sony or any game publisher and no means
of circumventing copy protection. Do not post games, firmware, keys or links to them anywhere
in this project. Full policy and contact for rights holders: [LEGAL.md](LEGAL.md).

## License

[GPL-3.0-or-later](LICENSE). Third-party components keep their own licences: Zydis (MIT),
Vulkan-Headers (Apache-2.0 / MIT), SPIRV-Headers (MIT-style).
