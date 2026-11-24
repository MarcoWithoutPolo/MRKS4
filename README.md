# ps4-relinker

A clean-room, open-source **Ahead-of-Time static relinker and binary translator** for
decrypted PS4 x86-64 executables. It is *not* an emulator: guest code runs natively after
its PS4-specific pieces are rewritten.

Pipeline (most stages are skeletons today and fail loudly):

1. **Parse** the PS4 ELF (`PT_LOAD`, `PT_DYNAMIC`, `PT_SCE_DYNLIBDATA`, `PT_SCE_RELRO`) and
   its NID import table — *working*.
2. **Patch** raw `syscall` (`0F 05`) and `fs:` TLS accesses into trampolines into
   `libkernel` — *site scanning works; rewriting is TODO*.
3. **Translate** AMD GCN shaders to SPIR-V — *TODO*.
4. **Emit** a native PE32+ (`.exe`) or ELF whose imports bind to the clean-room libraries in
   `libs/` — *layout + headers work; section/IAT emission is TODO*.

## Build

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build --output-on-failure
```

On Windows use MinGW-w64 (e.g. MSYS2 UCRT64) or clang-cl: the replacement libraries export
System V ABI functions, which MSVC `cl.exe` cannot compile.

## Usage

```sh
build/bin/ps4-relinker eboot.elf --dump-imports
build/bin/ps4-relinker eboot.elf --dump-segments
build/bin/ps4-relinker eboot.elf -o game.exe
```

## Contributing

Read [AGENTS.md](AGENTS.md) first (applies to humans too): clean-room policy, loud failures,
mandatory tests, and the `docs/debt/` claim workflow.
