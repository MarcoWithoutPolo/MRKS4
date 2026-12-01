#!/usr/bin/env python3
"""Ranked backlog of the library functions titles import that we do not implement yet.

Static: no title is run. For each title, `ps4-relinker <eboot.elf> --list-missing --module ...`
resolves every import the way a link does (bundled modules first, then the native libraries'
NID tables) and lists the ones bound to a PS4_UNIMPLEMENTED stub or with no native export at
all. This tool merges those lists, names the NIDs, guesses how early a title needs each
function, and writes docs/backlog.md.

    python tools/import_backlog.py \\
        --relinker build/bin/ps4-relinker.exe \\
        --title A=<folder with eboot.elf and the title's unwrapped module ELFs> \\
        --title B=<folder> --title C=<folder> \\
        [--survey A=<ps4rl_survey.txt>]... [--list B=<saved --list-missing output>]... \\
        [--db reference/dynlib/dynlib.xml] [--out docs/backlog.md] [--detail <local file>]

A --title folder is the one tools/run_title.ps1 unwraps into: eboot.elf plus one <name>.elf
per bundled module (every other *.elf in the folder is passed as --module). --list takes a
saved `--list-missing` output instead.

Labels (A, B, ...) are for the local --detail file only. The document in docs/ names no title:
it counts titles, so it can be committed while the titles stay local.

Survey summaries (docs/survey.md; PS4RL_SURVEY_FILE of a `run_title.ps1 -Survey` run) add the
calls a live run actually made: per function, how many titles called it, the hits, and the
earliest first call. The ranking is: number of titles that import the function, then titles
whose survey run called it, then how early it is needed (stage), then survey hits.
"""
from __future__ import annotations

import argparse
import csv
import re
import subprocess
import sys
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from debt_format import debt_path, parse_debt  # noqa: E402

# PS4 libraries implemented by a differently named module (as tools/gen_stubs.py folds them).
LIBRARY_TO_MODULE = {
    "libScePosix": "libkernel",
    "libSceAppContent": "libSceAppContentUtil",
    "libSceLibcInternalExt": "libSceLibcInternal",
}

KIND_LABEL = {
    "stub": "stub",
    "no-export": "no export",
    "no-library": "no library",
    "not-in-module": "bundled module lacks it",
}

# ---------------------------------------------------------------------------
# Stage guess: how early a title needs a function. Lower is earlier.
# ---------------------------------------------------------------------------
STAGES = {
    1: "start-up",
    2: "per frame",
    3: "feature: save data",
    4: "feature: dialogs",
    5: "feature: PSN / trophies",
    6: "feature: network",
    7: "feature: video / voice / camera",
    8: "debug / tooling",
}

_PER_FRAME_GNM = re.compile(
    r"^sceGnm(Draw|Dispatch|Set|Update|Insert|Submit|RequestFlip|DingDong|Begin|End|Flush|"
    r"Reset|GetEqEvent|GetEqTimeStamp|AddEqEvent|DeleteEqEvent|Validate|Debug)")
_DEBUG = re.compile(r"(Razor|Capture|Trace|MipStats|DebugHardware|ProtectionFault|LastWaited|"
                    r"GetGpuBlockStatus|GetShaderStatus|Debug|Profil|Report)")
_STARTUP_WORDS = re.compile(r"(Init|Initialize|Create|Open|Load|Register|Get.*Info|Get.*Param|"
                            r"Mount|Query|Set.*Param|Terminate|Start)")


def guess_stage(module: str, name: str) -> int:
    n = name or ""
    if _DEBUG.search(n) and not n.startswith("sceKernelDebugRaise"):
        return 8
    if module.startswith("libSceGnm"):
        return 2 if _PER_FRAME_GNM.match(n) else 1
    if module in ("libSceVideoOut",):
        return 2 if re.search(r"(Flip|Vblank|Event|Status)", n) else 1
    if module in ("libScePad", "libSceAudioOut", "libSceAjm", "libSceAudio3d", "libSceMouse", "libSceMove"):
        return 1 if _STARTUP_WORDS.search(n) else 2
    if module.startswith("libSceSaveData") and "Dialog" not in module:
        return 3
    if "Dialog" in module:
        return 4
    if module.startswith("libSceNpTrophy") or module.startswith("libSceNp"):
        return 5
    if module in ("libSceNet", "libSceNetCtl", "libSceHttp", "libSceSsl", "libSceRudp"):
        return 6
    if module in ("libSceVoice", "libSceAudioIn", "libSceCamera", "libSceAvPlayer", "libSceVideodec",
                  "libSceVideoRecording", "libSceHeadTracker", "libSceFace", "libSceHand", "libSceSmart",
                  "libSceS3DConversion"):
        return 7
    return 1  # libkernel, libc, system services, app content, job manager, ...


# ---------------------------------------------------------------------------
# Inputs
# ---------------------------------------------------------------------------
@dataclass
class Missing:
    module: str
    nid: str
    name: str = ""
    kind: str = ""
    data: bool = False
    titles: set[str] = field(default_factory=set)
    importers: set[str] = field(default_factory=set)
    survey_titles: set[str] = field(default_factory=set)
    survey_hits: int = 0
    survey_first_s: float | None = None

    @property
    def stage(self) -> int:
        return guess_stage(self.module, self.name)


def parse_list(text: str) -> list[dict]:
    """Rows of `ps4-relinker --list-missing` output."""
    rows = []
    for line in text.splitlines():
        if not line.startswith("missing\t"):
            continue
        parts = line.split("\t")
        if len(parts) != 8:
            raise SystemExit(f"import_backlog: unexpected --list-missing line: {line!r}")
        _, kind, importer, module, library, nid, flags, name = parts
        rows.append({"kind": kind, "importer": importer, "module": module, "library": library, "nid": nid,
                     "data": flags.startswith("data"), "weak": "weak" in flags,
                     "name": "" if name == "-" else name})
    return rows


def run_relinker(relinker: Path, folder: Path, lib_dir: Path | None) -> str:
    eboot = folder / "eboot.elf"
    if not eboot.exists():
        raise SystemExit(f"import_backlog: no eboot.elf in {folder}")
    cmd = [str(relinker), str(eboot), "--list-missing"]
    for m in sorted(folder.glob("*.elf")):
        if m.name != "eboot.elf":
            cmd += ["--module", str(m)]
    if lib_dir is not None:
        cmd += ["--lib-dir", str(lib_dir)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise SystemExit(f"import_backlog: {' '.join(cmd)} failed ({r.returncode}):\n{r.stderr}")
    return r.stdout


_SURVEY_ROW = re.compile(r"^\s*(?P<order>\d+)\s+(?P<first>[0-9.]+)\s+(?P<hits>\d+)\s+(?P<key>\S+) \((?P<nid>[^)]+)\)")


def parse_survey(text: str) -> dict[str, tuple[int, float]]:
    """NID -> (hits, first call in seconds) from a survey summary's first-seen table."""
    out: dict[str, tuple[int, float]] = {}
    in_table = False
    for line in text.splitlines():
        if line.startswith("in first-seen order:"):
            in_table = True
            continue
        if in_table and line.startswith("by hits:"):
            break
        m = _SURVEY_ROW.match(line) if in_table else None
        if m:
            out[m.group("nid")] = (int(m.group("hits")), float(m.group("first")))
    return out


def load_names(db: Path | None, extra: Path) -> dict[str, str]:
    names: dict[str, str] = {}
    if db is not None and db.exists():
        for m in re.finditer(r'obf="([^"]+)"\s+lib="[^"]*"\s+sym="([^"]+)"', db.read_text(encoding="utf-8")):
            names.setdefault(m.group(1)[:11], m.group(2))
    if extra.exists():
        with extra.open(encoding="utf-8", newline="") as f:
            for row in csv.DictReader(f):
                names[row["nid"]] = row["name"]
    return names


def debt_state(root: Path, module: str, nid: str, cache: dict) -> str:
    if module not in cache:
        path = debt_path(root, module)
        cache[module] = {i.nid: i for i in parse_debt(path.read_text(encoding="utf-8"))[0]} if path.exists() else None
    items = cache[module]
    if items is None:
        return "no library"
    item = items.get(nid)
    if item is None:
        return "not listed"
    if item.done:
        return "done"
    if item.tag == "claimed":
        return f"claimed: {item.note}"
    return "open"


# ---------------------------------------------------------------------------
# Output
# ---------------------------------------------------------------------------
def rank_key(m: Missing):
    return (-len(m.titles), -len(m.survey_titles), m.stage, -m.survey_hits, m.module.lower(), m.name or m.nid)


def render(items: list[Missing], n_titles: int, n_survey: int, root: Path) -> str:
    cache: dict = {}
    out = [
        "# Library backlog: imported functions we do not implement",
        "",
        "Generated by `tools/import_backlog.py` (run it again after a batch of library work; do",
        "not edit by hand). Source: `ps4-relinker --list-missing` on "
        f"{n_titles} local title(s), no game run"
        + (f", plus survey-mode summaries of {n_survey} live run(s)" if n_survey else "") + ".",
        "Titles are not named here; the count says how many of them import each function.",
        "",
        "Columns:",
        "",
        "- **Titles**: how many titles import it (the executable or one of its bundled modules).",
        "- **Stage**: a guess at how early a title needs it, from the library and the name:",
        "  start-up, per frame, or a feature (save data, dialogs, PSN / trophies, network, video /",
        "  voice / camera, debug / tooling). A guess, not a measurement.",
        "- **Kind**: `stub` = bound to a `PS4_UNIMPLEMENTED` stub; `no export` = the native",
        "  library has no entry for the NID (not in the NID database); `no library` = no native",
        "  library for that PS4 module yet. All of them abort when called (AGENTS.md section 2).",
        "- **Called**: survey-mode data (docs/survey.md): titles whose live run called it / total",
        "  hits / earliest first call in seconds. Empty until survey summaries are fed in with",
        "  `--survey`. Only a survey's first entry is reliable; the rest ran on fake results.",
        "- **Debt**: the line in `docs/debt/<library>.md` (open, claimed, done).",
        "",
        "Ranking: titles, then titles whose survey called it, then stage, then survey hits.",
        "",
    ]
    by_titles: dict[int, int] = defaultdict(int)
    for m in items:
        by_titles[len(m.titles)] += 1
    out.append("| Imported by | Functions |")
    out.append("|---|---:|")
    for k in sorted(by_titles, reverse=True):
        out.append(f"| {k} title(s) | {by_titles[k]} |")
    out.append(f"| **all** | **{len(items)}** |")
    out.append("")
    per_lib: dict[str, list[int]] = defaultdict(lambda: [0, 0])
    for m in items:
        per_lib[m.module][0] += 1
        per_lib[m.module][1] = max(per_lib[m.module][1], len(m.titles))
    out.append("## By library")
    out.append("")
    out.append("| Library | Missing functions | Most titles importing one |")
    out.append("|---|---:|---:|")
    for lib in sorted(per_lib, key=lambda l: (-per_lib[l][1], -per_lib[l][0], l.lower())):
        out.append(f"| {lib} | {per_lib[lib][0]} | {per_lib[lib][1]} |")
    out.append("")
    out.append("## Ranked")
    out.append("")
    out.append("| # | Function | Library | NID | Titles | Stage | Kind | Called | Debt |")
    out.append("|---:|---|---|---|---:|---|---|---|---|")
    for i, m in enumerate(items, 1):
        called = ""
        if m.survey_titles:
            first = f"{m.survey_first_s:.2f}" if m.survey_first_s is not None else "?"
            called = f"{len(m.survey_titles)} / {m.survey_hits} / {first}"
        name = f"`{m.name}`" if m.name else "(unnamed)"
        if m.data:
            name += " (data)"
        out.append(f"| {i} | {name} | {m.module} | `{m.nid}` | {len(m.titles)} | {STAGES[m.stage]} | "
                   f"{KIND_LABEL.get(m.kind, m.kind)} | {called} | {debt_state(root, m.module, m.nid, cache)} |")
    out.append("")
    return "\n".join(out)


def render_detail(items: list[Missing], labels: list[str]) -> str:
    lines = ["rank\tmodule\tnid\tname\tkind\tstage\ttitles\timporters\tsurvey_titles\tsurvey_hits\tfirst_s"]
    for i, m in enumerate(items, 1):
        lines.append("\t".join([str(i), m.module, m.nid, m.name or "?", m.kind, STAGES[m.stage],
                                ",".join(l for l in labels if l in m.titles), ",".join(sorted(m.importers)),
                                ",".join(l for l in labels if l in m.survey_titles), str(m.survey_hits),
                                "" if m.survey_first_s is None else f"{m.survey_first_s:.2f}"]))
    return "\n".join(lines) + "\n"


def labelled(values: list[str], what: str) -> list[tuple[str, str]]:
    out = []
    for v in values:
        if "=" not in v:
            raise SystemExit(f"import_backlog: {what} wants LABEL=PATH, got {v!r}")
        label, path = v.split("=", 1)
        out.append((label, path))
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent)
    ap.add_argument("--relinker", type=Path, help="ps4-relinker executable (for --title)")
    ap.add_argument("--lib-dir", type=Path, help="native libraries (default: next to the relinker)")
    ap.add_argument("--title", action="append", default=[], metavar="LABEL=FOLDER")
    ap.add_argument("--list", action="append", default=[], metavar="LABEL=FILE",
                    help="saved `ps4-relinker --list-missing` output")
    ap.add_argument("--survey", action="append", default=[], metavar="LABEL=FILE",
                    help="survey-mode summary of a live run of that title")
    ap.add_argument("--db", type=Path, help="NID database for names (default: reference/dynlib/dynlib.xml)")
    ap.add_argument("--out", type=Path, help="markdown output (default: docs/backlog.md)")
    ap.add_argument("--detail", type=Path, help="local TSV naming which title imports what (keep it out of git)")
    args = ap.parse_args(argv)
    root = args.root

    lists: list[tuple[str, str]] = []
    for label, folder in labelled(args.title, "--title"):
        if args.relinker is None:
            ap.error("--title needs --relinker")
        lists.append((label, run_relinker(args.relinker, Path(folder), args.lib_dir)))
    for label, path in labelled(args.list, "--list"):
        lists.append((label, Path(path).read_text(encoding="utf-8")))
    if not lists:
        ap.error("give at least one --title or --list")
    labels = list(dict.fromkeys(l for l, _ in lists))

    names = load_names(args.db or root / "reference" / "dynlib" / "dynlib.xml", root / "docs" / "nids_extra.csv")

    items: dict[tuple[str, str], Missing] = {}
    for label, text in lists:
        for row in parse_list(text):
            if row["kind"] == "plain-name":  # weak by-name reference: never resolved on a PS4 either
                continue
            module = LIBRARY_TO_MODULE.get(row["library"], row["module"])
            key = (module, row["nid"])
            m = items.setdefault(key, Missing(module=module, nid=row["nid"], kind=row["kind"], data=row["data"]))
            m.name = m.name or row["name"] or names.get(row["nid"], "")
            m.titles.add(label)
            m.importers.add(row["importer"])
    n_survey = 0
    for label, path in labelled(args.survey, "--survey"):
        n_survey += 1
        for nid, (hits, first) in parse_survey(Path(path).read_text(encoding="utf-8", errors="replace")).items():
            for m in items.values():
                if m.nid == nid:
                    m.survey_titles.add(label)
                    m.survey_hits += hits
                    m.survey_first_s = first if m.survey_first_s is None else min(m.survey_first_s, first)

    ranked = sorted(items.values(), key=rank_key)
    out = args.out or root / "docs" / "backlog.md"
    out.write_text(render(ranked, len(labels), n_survey, root), encoding="utf-8", newline="\n")
    if args.detail:
        args.detail.write_text(render_detail(ranked, labels), encoding="utf-8", newline="\n")
    print(f"import_backlog: {len(ranked)} functions from {len(labels)} title(s) -> {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
