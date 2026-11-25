# ps4-relinker

A clean-room, open-source **Ahead-of-Time static relinker and binary translator** for
decrypted PS4 x86-64 executables. It is *not* an emulator: guest code runs natively after
its PS4-specific pieces are rewritten.

Pipeline:

1. **Parse** the PS4 ELF (`PT_LOAD`, `PT_DYNAMIC`, `PT_SCE_DYNLIBDATA`, `PT_SCE_RELRO`,
   `PT_TLS`), its NID import table and all dynamic relocations — *working*. A SELF
   container with unencrypted segments (the `eboot.bin` of your own console dump) is
   unwrapped to its ELF automatically; encrypted or compressed segments are refused, since
   nothing here decrypts.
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

```sh
build/bin/ps4-relinker eboot.elf --dump-imports
build/bin/ps4-relinker eboot.elf --dump-segments
build/bin/ps4-relinker eboot.elf --dump-entry      # which registers/stack slots _start reads
build/bin/ps4-relinker eboot.bin --dump-self       # entries of a SELF container
build/bin/ps4-relinker eboot.elf -o build/bin/game.exe   # keep it next to the DLLs
```

NID stubs and the `docs/debt/` checklists are generated from a NID database:

```sh
python tools/gen_stubs.py --db reference/dynlib/dynlib.xml   # or a ps4libdoc JSON folder
```

## Contributing

Read [AGENTS.md](AGENTS.md) first (applies to humans too): clean-room policy, loud failures,
mandatory tests, and the `docs/debt/` claim workflow.
