# CLAUDE.md

The agent rules for this repository live in `AGENTS.md` and apply to Claude in full.
They are imported below so there is a single source of truth — edit `AGENTS.md`, not this file.

@AGENTS.md

## Claude-specific reminders

- Before finishing: `cmake -B build -G Ninja`, `cmake --build build`,
  `ctest --test-dir build --output-on-failure`, `python tools/check_repo.py`.
- Never read files from `reference/` into code you write; quote facts (offsets, enum values,
  NIDs) only.
- Claim exactly one `docs/debt/` item per task.
