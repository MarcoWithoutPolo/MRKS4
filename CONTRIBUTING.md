# Contributing to MRKS4

Thanks for helping. This page tells you how to find work, how to do it so it gets merged, and
the few rules that keep the project safe to host.

The full rulebook is [AGENTS.md](AGENTS.md) (written for both people and AI coding assistants).
Where the two differ, AGENTS.md wins.

## 1. The rules that are never bent

1. **Clean room.** Do not copy code — not even a "small helper" — from emulators, Sony SDKs,
   leaked material or decompiled system software. Write it yourself from:
   - documented behaviour (public docs, AMD's GPU manuals and register references),
   - facts: error codes, enum values, NID hashes, struct layouts, register bit fields,
   - what a game observably does with a function.
   If you looked at another implementation, write down the *fact* you learned, not the code.
   Unsure? Ask in Discussions before opening the PR.
2. **No protected content.** Never commit or attach games, game files, firmware, keys,
   SDK files, or anything extracted from a console. Tests build their inputs in memory.
3. **Loud failure.** A function that is not implemented must stop with
   `PS4_UNIMPLEMENTED("<library>", "<function>", "<NID>")`. Never `return 0;` to "get past it",
   unless its line in `docs/debt/` carries `— noop: <why that is the real behaviour>`.
4. **Tests.** Every implemented function gets a unit test in `tests/`. Do not weaken or skip
   a test to make it pass.

## 2. Finding something to do

- **[`docs/debt/`](docs/debt/)** — one checklist per PS4 library, one line per function:
  - `- [ ]` not done, `- [x]` done, `— claimed: <your GitHub name>` someone is on it.
  - To claim: open a PR (or comment on the tracking issue) adding `— claimed: <name>` to one
    line. One function or module at a time, please.
- **Issues labelled `good first issue`** — small, well-described tasks.
- **Compatibility reports** — a game stops at `UNIMPLEMENTED: X`? X is a task.
- **GPU work** — rendering bugs come with captures and notes; see [docs/gpu.md](docs/gpu.md).

## 3. Setting up

Follow [Building](README.md#building). You need MSYS2 UCRT64 (GCC, CMake, Ninja) and Python
3.10+. The Vulkan SDK is optional but lets the tests validate generated SPIR-V.

To regenerate library stubs and debt lists you need a NID database (function name ↔ NID).
Several are public (e.g. the community `ps4libdoc` data). Keep it outside the repository:

```sh
python tools/gen_stubs.py --db <path to the NID database>
```

## 4. Making a change

1. Implement the function in a hand-written `libs/<library>/src/*.cpp` — never edit
   `*.gen.cpp`, they are generated.
2. Two layers per function (see `libs/common/include/ps4/common.hpp`):
   - the native API `ps4::<library>::sceFoo(...)`: the logic, may throw;
   - the guest entry `extern "C" ... sceFoo(...)`: only forwards through `ps4::guest_call`.
3. Register it: `PS4_REGISTER_NID("<NID>", "sceFoo", sceFoo);`
4. Add a test in `tests/test_<library>.cpp`.
5. Regenerate stubs (`tools/gen_stubs.py`), tick the line in `docs/debt/`.
6. Run all four commands — they must pass with zero failures:

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build --output-on-failure
python tools/check_repo.py
```

## 5. Pull requests

- One function or one topic per PR. No drive-by refactors of code someone else has claimed.
- The description says *what* and *why*, and *how you know* (test, game run, documentation).
- Say where facts came from (e.g. "error code from public SDK docs", "observed: the game
  passes 40 dwords"). Do not paste code or text from SDKs or emulators.
- CI must be green.
- AI-assisted contributions are welcome under the same rules; you are responsible for what
  you submit.

## 6. Reporting problems

Use the issue templates: **Bug report**, **Compatibility report**, **Feature / library
request**. Include the last lines of the log (`[ps4] FATAL ...` or `UNIMPLEMENTED ...`), your
GPU and driver, and the commit you built.

Never attach game files, save files from games, firmware or keys, and never link to them.
Screenshots of rendering bugs are fine; keep them to what shows the bug.

## 7. Conduct

Be kind and assume good faith — see [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).
