# NID debt trackers

Each `<module>.md` file in this folder lists every NID (PS4 function) that module exports,
and whether our clean-room replacement in `libs/<module>/` implements it. These files are
the shared to-do list for humans and AI agents.

## Crash-driven workflow

We don't implement libraries top-to-bottom. We implement what real titles actually call:

1. **Generate.** `python tools/gen_stubs.py --db reference/dynlib/dynlib.xml` (ps4libdoc
   JSON files/folders and CSV also work) creates a loud-failure stub
   (`libs/<module>/src/<module>_stubs.gen.cpp`) for every NID, replaces `PS4_NID_PENDING` in
   hand-written code, and fills these checklists. The database is only read for NID/name facts.
2. **Translate and run.** Relink a title with `ps4-relinker` and run it.
3. **Crash.** The first missing function throws
   `UNIMPLEMENTED: <library>::<function> (<NID>)`. At the guest boundary, `ps4::guest_call`
   logs `[ps4] FATAL: <function>: UNIMPLEMENTED: ...` and aborts.
4. **Claim.** Find that line here, append `— claimed: <agent-id>`, and commit just that
   change. One function (or one tightly coupled group) per agent at a time.
5. **Implement and test.** In a hand-written `libs/<module>/src/*.cpp`, write the native
   `ps4::<module>::fn` and its `guest_call` entry point, then register it with
   `PS4_REGISTER_NID`. Add a unit test in `tests/` and re-run `gen_stubs.py`; the stub
   disappears and the line becomes `[x]`.
6. **Verify.** `cmake --build build`, `ctest --test-dir build --output-on-failure`,
   `python tools/check_repo.py`. Repeat from step 2.

## Line format

Parsed by `tools/check_repo.py`; anything that starts with `- [` must match:

```
- [ ] `sceKernelFoo` `AbCdEfGhIjK`                       not started
- [ ] `sceKernelFoo` `AbCdEfGhIjK` — claimed: agent-7    someone is working on it
- [x] `sceKernelBar` `LmNoPqRsTuV`                       implemented + tested
- [x] `sceKernelBaz` `WxYz0123456` — noop: <reason>      returning success is safe
```

- The first backtick field is the PS4 name; the second is the NID (`nid-pending` is allowed
  only while the NID is not confirmed).
- `--` may be used instead of `—`.
- `noop` is the **only** way a function may silently `return 0;` / `PS4_OK`. The reason must
  explain why ignoring the call cannot change program behaviour.

## Merging

`.gitattributes` sets `docs/debt/** merge=union`, so parallel edits never conflict. If two
branches changed the same line, both versions survive; `check_repo.py` then reports the
duplicate NID, and `python tools/gen_stubs.py --normalize` keeps the most advanced state
(`[x]` beats `[ ]`, annotated beats bare).
