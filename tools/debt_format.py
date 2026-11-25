"""Shared parsing/formatting for docs/debt/<module>.md checklists.

Line format (one NID per line):

    - [ ] `sceKernelFoo` `AbCdEfGhIjK`
    - [ ] `sceKernelFoo` `AbCdEfGhIjK` — claimed: agent-7
    - [x] `sceKernelBar` `LmNoPqRsTuV`
    - [x] `sceKernelBaz` `WxYz0123456` — noop: why returning success is safe

"--" is accepted in place of the em dash.
"""

from __future__ import annotations

import re
from dataclasses import dataclass
from pathlib import Path

NID_PENDING = "nid-pending"

LINE_RE = re.compile(
    r"^- \[(?P<state>[ x])\] `(?P<name>[^`]+)` `(?P<nid>[A-Za-z0-9+\-]{1,16}|nid-pending)`"
    r"(?: (?:—|--) (?P<tag>claimed|noop): (?P<note>\S.*))?$"
)
ITEM_PREFIX = "- ["


@dataclass
class DebtItem:
    name: str
    nid: str
    done: bool = False
    tag: str | None = None  # "claimed" | "noop" | None
    note: str | None = None

    def render(self) -> str:
        line = f"- [{'x' if self.done else ' '}] `{self.name}` `{self.nid}`"
        if self.tag:
            line += f" — {self.tag}: {self.note}"
        return line


@dataclass
class ParseError:
    line_no: int
    text: str


def parse_debt(text: str) -> tuple[list[DebtItem], list[ParseError]]:
    items: list[DebtItem] = []
    errors: list[ParseError] = []
    for i, raw in enumerate(text.splitlines(), start=1):
        line = raw.rstrip()
        if not line.startswith(ITEM_PREFIX):
            continue
        m = LINE_RE.match(line)
        if not m:
            errors.append(ParseError(i, line))
            continue
        items.append(
            DebtItem(
                name=m["name"],
                nid=m["nid"],
                done=m["state"] == "x",
                tag=m["tag"],
                note=m["note"],
            )
        )
    return items, errors


def merge_duplicates(items: list[DebtItem]) -> list[DebtItem]:
    """Collapse lines with the same NID (union merges can create them).

    Preference: done over not done, then an annotated line over a bare one.
    Pending NIDs are keyed by name instead.
    """
    best: dict[str, DebtItem] = {}
    order: list[str] = []
    for item in items:
        key = f"name:{item.name}" if item.nid == NID_PENDING else item.nid
        cur = best.get(key)
        if cur is None:
            best[key] = item
            order.append(key)
            continue
        score_new = (item.done, item.tag is not None)
        score_cur = (cur.done, cur.tag is not None)
        if score_new > score_cur:
            best[key] = item
    return [best[k] for k in order]


def render_debt(module: str, items: list[DebtItem]) -> str:
    header = (
        f"# {module} — NID debt tracker\n"
        "\n"
        "Maintained by `tools/gen_stubs.py`; format and workflow: [README.md](README.md).\n"
        "Claim one line at a time (`— claimed: <agent-id>`), mark `[x]` once implemented and tested.\n"
        "\n"
        "## Functions\n"
        "\n"
    )
    if not items:
        return header + (
            "_No NIDs tracked yet — run "
            "`python tools/gen_stubs.py --db reference/<nid-db>.json`._\n"
        )
    done = sum(1 for i in items if i.done)
    body = "\n".join(i.render() for i in sorted(items, key=lambda i: (i.name.lower(), i.nid)))
    return header + f"<!-- progress: {done}/{len(items)} -->\n\n" + body + "\n"


def debt_path(root: Path, module: str) -> Path:
    return root / "docs" / "debt" / f"{module}.md"


# ---------------------------------------------------------------------------
# Library progress table in the top-level README.md
# ---------------------------------------------------------------------------
PROGRESS_BEGIN = "<!-- library-progress:begin -->"
PROGRESS_END = "<!-- library-progress:end -->"
_BAR_WIDTH = 20


def module_progress(root: Path) -> list[tuple[str, int, int]]:
    """(module, implemented, total) for every docs/debt/<module>.md, sorted by name."""
    rows = []
    for md in sorted((root / "docs" / "debt").glob("*.md"), key=lambda p: p.stem.lower()):
        if md.name == "README.md":
            continue
        items, _ = parse_debt(md.read_text(encoding="utf-8"))
        rows.append((md.stem, sum(1 for i in items if i.done), len(items)))
    return rows


def _bar(done: int, total: int) -> str:
    pct = 100.0 * done / total if total else 0.0
    filled = round(_BAR_WIDTH * done / total) if total else 0
    if done and not filled:
        filled = 1  # any progress at all is visible
    return f"`{'█' * filled}{'░' * (_BAR_WIDTH - filled)}` {pct:.1f}%"


def render_progress(rows: list[tuple[str, int, int]]) -> str:
    lines = [
        "| Library | Implemented NIDs | Progress |",
        "|---|---:|---|",
    ]
    for module, done, total in rows:
        lines.append(f"| [{module}](docs/debt/{module}.md) | {done} / {total} | {_bar(done, total)} |")
    done = sum(r[1] for r in rows)
    total = sum(r[2] for r in rows)
    lines.append(f"| **All libraries** | **{done} / {total}** | {_bar(done, total)} |")
    return "\n".join(lines)


def readme_with_progress(root: Path) -> tuple[str, str] | None:
    """(current README text, README text with a fresh table), or None without markers."""
    path = root / "README.md"
    if not path.exists():
        return None
    text = path.read_text(encoding="utf-8")
    begin, end = text.find(PROGRESS_BEGIN), text.find(PROGRESS_END)
    if begin < 0 or end < begin:
        return None
    fresh = (text[: begin + len(PROGRESS_BEGIN)] + "\n" + render_progress(module_progress(root))
             + "\n" + text[end:])
    return text, fresh
