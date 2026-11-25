#!/usr/bin/env python3
"""Title progress in README.md: milestones and measured import coverage of the test title.

docs/progress.json holds the milestones (hand-maintained: name, weight, percent, status) and
the last measurement. Two commands:

    python tools/title_progress.py measure --relinker build/bin/ps4-relinker.exe \\
        --elf games/<Title>/eboot.elf [--module games/<Title>/libc.elf ...] [--stopped-at TEXT]
    python tools/title_progress.py render      (the default)

`measure` lists the imports of the title and of its bundled modules (ps4-relinker
--dump-imports), counts the ones bound to a bundled module (relinked) and, for the rest,
the ones marked implemented in docs/debt/<module>.md, and stores the counts. `render`
rewrites the README section between the title-progress markers; tools/check_repo.py fails
when it is stale. tools/run_title.ps1 runs both after every run of a title.
"""
from __future__ import annotations

import argparse
import datetime
import json
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from debt_format import _bar, debt_path, parse_debt  # noqa: E402

BEGIN = "<!-- title-progress:begin -->"
END = "<!-- title-progress:end -->"

# Library names folded into the module that implements them (as tools/gen_stubs.py does).
LIBRARY_TO_MODULE = {
    "libScePosix": "libkernel",
    "libSceAppContent": "libSceAppContentUtil",
    "libSceLibcInternalExt": "libSceLibcInternal",
}

_BLOCK_RE = re.compile(r"^(?P<module>\S+)/(?P<library>\S+) \(\d+ NIDs?\)$")
_NID_RE = re.compile(r"^  (?P<nid>[A-Za-z0-9+\-]{11})\s")
_MODULE_RE = re.compile(r"^Module: (?P<name>\S+)")


def progress_path(root: Path) -> Path:
    return root / "docs" / "progress.json"


def load(root: Path) -> dict:
    return json.loads(progress_path(root).read_text(encoding="utf-8"))


def save(root: Path, data: dict) -> None:
    progress_path(root).write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8",
                                   newline="\n")


# ---------------------------------------------------------------------------
# Measuring
# ---------------------------------------------------------------------------
def parse_dump(text: str) -> tuple[str | None, list[tuple[str, str, str]]]:
    """(the ELF's own module name, [(module, library, nid)]) from --dump-imports output."""
    own = None
    imports = []
    block = None
    for line in text.splitlines():
        m = _MODULE_RE.match(line)
        if m:
            own = m.group("name")
            continue
        m = _BLOCK_RE.match(line)
        if m:
            block = (m.group("module"), m.group("library"))
            continue
        m = _NID_RE.match(line)
        if m and block is not None:
            imports.append((block[0], block[1], m.group("nid")))
            continue
        if not line.strip():
            block = None
    return own, imports


def implemented_nids(root: Path, module: str) -> set[str] | None:
    """NIDs marked [x] in docs/debt/<module>.md, or None when the module has no library."""
    path = debt_path(root, module)
    if not path.exists():
        return None
    items, _ = parse_debt(path.read_text(encoding="utf-8"))
    return {i.nid for i in items if i.done}


def measure(root: Path, dumps: list[str], bundled_dumps: list[str]) -> dict:
    bundled = set()
    all_imports: set[tuple[str, str]] = set()  # (module, nid)
    for text in bundled_dumps:
        own, _ = parse_dump(text)
        if own:
            bundled.add(own)
    for text in dumps + bundled_dumps:
        _, imports = parse_dump(text)
        for module, library, nid in imports:
            all_imports.add((LIBRARY_TO_MODULE.get(library, LIBRARY_TO_MODULE.get(module, module)), nid))
    libraries: dict[str, list[int]] = {}
    relinked = 0
    for module, nid in sorted(all_imports):
        if module in bundled:
            relinked += 1
            continue
        done = implemented_nids(root, module)
        row = libraries.setdefault(module, [0, 0])
        row[1] += 1
        if done is not None and nid in done:
            row[0] += 1
    return {"bundled": sorted(bundled), "relinked": relinked, "libraries": libraries}


def dump_imports(relinker: Path, elf: Path) -> str:
    r = subprocess.run([str(relinker), str(elf), "--dump-imports"], capture_output=True, text=True)
    if r.returncode != 0:
        raise SystemExit(f"title_progress: {relinker} --dump-imports {elf} failed:\n{r.stderr}")
    return r.stdout


# ---------------------------------------------------------------------------
# Rendering
# ---------------------------------------------------------------------------
def render(data: dict, root: Path) -> str:
    out = []
    ms = data["milestones"]
    out.append("| Milestone | Weight | Status | Progress |")
    out.append("|---|---:|---|---|")
    total_w = sum(m["weight"] for m in ms)
    score = 0.0
    for m in ms:
        pct = m["percent"]
        score += m["weight"] * pct / 100.0
        out.append(f"| {m['name']} | {m['weight']} | {m['status']} | {_bar(pct, 100)} |")
    out.append(f"| **Overall** | **{total_w}** | | {_bar(round(score * 100 / total_w), 100)} |")
    meas = data.get("measured")
    if meas:
        out.append("")
        stop = meas.get("stopped_at") or "it exits cleanly"
        out.append(f"Last run ({meas['date']}): stops at `{stop}`." if meas.get("stopped_at")
                   else f"Last run ({meas['date']}): {stop}.")
        out.append("")
        out.append("Imports of the test title and its bundled modules that our libraries implement "
                   "(imports bound to a bundled module are relinked as they are):")
        out.append("")
        out.append("| Library | Implemented imports | Progress |")
        out.append("|---|---:|---|")
        libs = meas["libraries"]
        for name in sorted(libs, key=str.lower):
            done, total = libs[name]
            label = f"[{name}](docs/debt/{name}.md)" if debt_path(root, name).exists() else f"{name} (no library yet)"
            out.append(f"| {label} | {done} / {total} | {_bar(done, total)} |")
        done = sum(v[0] for v in libs.values())
        total = sum(v[1] for v in libs.values())
        bundled = ", ".join(meas["bundled"]) or "none"
        out.append(f"| Bound to bundled modules ({bundled}) | {meas['relinked']} | relinked |")
        out.append(f"| **All imports** | **{done + meas['relinked']} / {total + meas['relinked']}** | "
                   f"{_bar(done + meas['relinked'], total + meas['relinked'])} |")
    return "\n".join(out)


def readme_texts(root: Path) -> tuple[str, str] | None:
    """(current README, README with a fresh title-progress section), or None without markers."""
    path = root / "README.md"
    if not path.exists() or not progress_path(root).exists():
        return None
    text = path.read_text(encoding="utf-8")
    begin, end = text.find(BEGIN), text.find(END)
    if begin < 0 or end < begin:
        return None
    fresh = text[: begin + len(BEGIN)] + "\n" + render(load(root), root) + "\n" + text[end:]
    return text, fresh


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", nargs="?", default="render", choices=["render", "measure"])
    ap.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent)
    ap.add_argument("--relinker", type=Path)
    ap.add_argument("--elf", type=Path, help="the title's eboot.elf")
    ap.add_argument("--module", type=Path, action="append", default=[], help="a bundled module ELF")
    ap.add_argument("--stopped-at", default="", help="where the last run stopped (empty: it exited cleanly)")
    args = ap.parse_args(argv)
    root = args.root
    if args.command == "measure":
        if args.relinker is None or args.elf is None:
            ap.error("measure needs --relinker and --elf")
        data = load(root)
        m = measure(root, [dump_imports(args.relinker, args.elf)],
                    [dump_imports(args.relinker, mod) for mod in args.module])
        m["date"] = datetime.date.today().isoformat()
        m["stopped_at"] = args.stopped_at
        data["measured"] = m
        save(root, data)
    texts = readme_texts(root)
    if texts is None:
        print("title_progress: README.md has no title-progress markers or docs/progress.json is missing",
              file=sys.stderr)
        return 1
    if texts[0] != texts[1]:
        (root / "README.md").write_text(texts[1], encoding="utf-8", newline="\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
