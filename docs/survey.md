# Survey mode: many blockers from one run

The crash-driven loop (AGENTS.md §7) finds one blocker per run: the first
`UNIMPLEMENTED: lib::fn (NID)` aborts the title. Survey mode is an **opt-in diagnostic**
that lets a run go on past such calls, so one run lists many candidates.

It is **off by default**. Normal runs keep AGENTS.md §2 exactly: loud failure that aborts.

## Turning it on

```powershell
$env:PS4RL_SURVEY = "1"     # anything but empty or "0"
```

or `tools/run_title.ps1 -Title <folder> -Survey`, which also prints the summary and does not
record the run in the README progress table.

| Variable | Meaning |
|---|---|
| `PS4RL_SURVEY` | set and not `0`: survey mode on |
| `PS4RL_SURVEY_FILE` | summary path (default `ps4rl_survey.txt` in the working folder) |
| `PS4RL_SURVEY_INTERVAL` | seconds between summary rewrites while the title runs (default 5; `0`: only at exit / FATAL) |

## What it does

- A `PS4_UNIMPLEMENTED` stub reached from the guest (through `ps4::guest_call`) is recorded
  and returns a made-up failure value instead of aborting.
- An import the relinker could not bind (its loud stub calls `ps4_unresolved_import`) is
  recorded the same way.
- Everything else still stops the process: real errors (any other exception), crashes,
  unimplemented syscalls, and stubs whose return type is a struct (no failure value can be
  made up for it).

Each let-through call is logged to stderr:

```
[ps4] SURVEY: UNIMPLEMENTED: libSceNpManager::sceNpCheckNpAvailability (2rsFmlGWleQ) -> failure value to the guest (#1, hit 1)
```

Every hit is logged up to 100 per function, then only at 128, 256, ... (the summary has the
exact count), so a stub polled every frame does not flood stderr.

## The failure value

| Return type | Value |
|---|---|
| integer (`int32_t`, `int64_t`, ...) | `ps4::kSurveyFailure` = `0xBAD5BAD5` as `int32_t`, sign-extended (`0xFFFFFFFFBAD5BAD5`) for 64 bits |
| pointer | `nullptr` |
| `bool` | `false` |
| enum | `0xBAD5BAD5` converted |
| floating point | `-1.0` |
| `void` | nothing |
| unresolved import | `rax = 0xFFFFFFFFBAD5BAD5` (its real type is unknown) |

`0xBAD5BAD5` is negative but deliberately **not** a PS4 code: SCE error codes are
`0x80xxxxxx`, and it is not an errno value either. If you see it in a register or a log, it
came from survey mode.

Generated stubs (`src/*.gen.cpp`) return `int64_t` because their real signature is unknown,
so a function that really returns a pointer gets a non-null bad value, not `nullptr`; the
same holds for unresolved imports. Expect crashes after such calls.

## The summary

libkernel keeps one table for the whole process (the other libraries reach it through the
`ps4_survey_*` exports declared in `ps4/common.hpp`; every library links libkernel). The
summary is written:

- when the title starts (empty),
- every `PS4RL_SURVEY_INTERVAL` seconds while new calls come in (a title killed by a timeout
  still leaves one),
- before a FATAL abort (`guest_fatal`),
- when the process crashes (Windows: access violation, illegal instruction, divide error,
  ...): a vectored exception handler, added last so libkernel's guest_watch handler still
  takes its own faults first, writes `crash: <code> at <address>` and lets the crash go on.
  It writes once, and again only if new calls came in since, so a fault something else
  handles cannot use up the write. Not on stack overflow (no stack left to write with), and
  not yet on Linux (the last periodic summary stays),
- and at exit (also printed to stderr).

It lists the functions in first-seen order (with the time of the first call) and by hit
count.

**Only entry #1 is reliable.** It is where a normal run stops. Every later entry ran on
fake results: it may be caused by them (a title that sees a failure takes error paths it
would not take on a console), and blockers further on may be missing. Use the list to plan
and batch work, then confirm each item with a normal run.

## Tests

`tests/test_survey.cpp` (on and off, simulated crashes, guest_watch faults left alone),
`test_survey_real_error_aborts` (a real error still aborts with survey on, and the FATAL path
writes the summary), `test_survey_crash_writes_summary` (a real access violation writes it),
and the `e2e_*_survey` end-to-end runs next to the aborting ones.
