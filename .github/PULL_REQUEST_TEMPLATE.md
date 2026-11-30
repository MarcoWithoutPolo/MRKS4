## What and why

<!-- What this changes, and why. Link the issue or the docs/debt/ line it closes. -->

## How you know it works

<!-- The test you added, a game run (where it now gets to), documentation you followed. -->

## Where the facts came from

<!-- e.g. "error code from public documentation", "AMD register reference", "observed: the
game passes 40 dwords". Facts only — no code or text copied from SDKs, emulators or leaks. -->

## Checklist

- [ ] Clean room: no code copied from emulators, SDKs or leaked material.
- [ ] No game files, firmware, keys or extracted console data added.
- [ ] Unimplemented paths fail loudly (`PS4_UNIMPLEMENTED` / a clear exception).
- [ ] A unit test covers every function implemented here.
- [ ] `cmake --build build`, `ctest --test-dir build` and `python tools/check_repo.py` pass.
- [ ] Generated stubs regenerated and the `docs/debt/` line ticked (if a library function).
