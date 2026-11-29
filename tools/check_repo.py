#!/usr/bin/env python3
"""CI guard for ps4-relinker. Exits non-zero on any violation.

Checks
  1. No console dumps / keys / binaries are staged (or tracked, with --all-files).
  2. Every libs/<module>/src/*.cpp either implements functions or uses PS4_UNIMPLEMENTED;
     no exported function is empty or a silent `return 0;` unless its debt line says
     `— noop: <reason>`; every exported function is registered with its NID; every
     PS4_REGISTER_NID implementation is mentioned by a test in tests/.
  3. docs/debt/*.md lines are well-formed and contain no duplicate NIDs.

Usage
  python tools/check_repo.py               # staged files (git), libs/, docs/debt/
  python tools/check_repo.py --all-files   # every tracked file instead of only staged
  python tools/check_repo.py --skip-git    # walk the working tree instead of asking git
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from debt_format import NID_PENDING, parse_debt, readme_with_progress  # noqa: E402
from title_progress import readme_texts as title_progress_texts  # noqa: E402

FORBIDDEN_EXT = {
    ".exe", ".dll", ".so", ".dylib", ".obj", ".o", ".pdb", ".pkg", ".self", ".bin", ".elf",
    ".prx", ".sprx", ".sfo", ".gp4", ".rif", ".key",
}
FORBIDDEN_DIRS = {"dumps", "games", "keys", "firmware", "reference", "build", "build-release", "out", "generated"}
WALK_SKIP_DIRS = FORBIDDEN_DIRS | {".git", ".cache", ".vscode", ".idea", ".claude", "__pycache__",
                                   "CMakeFiles", ".opencode"}
BINARY_MAGICS = {
    b"\x7fELF": "ELF executable",
    b"\x4f\x15\x3d\x1d": "PS4 SELF",
    b"\x7fCNT": "PS4 PKG",
    b"MZ": "PE executable",
}
MAX_FILE_BYTES = 2 * 1024 * 1024

FUNC_DEF_RE = re.compile(
    r"\b(?P<fn>[A-Za-z_]\w*)\s*\((?P<params>[^;{}()]*(?:\([^()]*\)[^;{}()]*)*)\)\s*"
    r"(?:const\s*)?(?:noexcept\s*)?\{"
)
NOT_FUNCTIONS = {"if", "for", "while", "switch", "catch", "return", "sizeof", "decltype", "namespace"}
GUEST_CALL_RE = re.compile(r"guest_call\s*<\s*&\s*(?P<impl>[\w:]+)\s*>")
REGISTER_RE = re.compile(
    r'PS4_REGISTER_(?P<kind>NID|STUB|DATA)\(\s*(?:PS4_NID_PENDING|"(?P<nid>[^"]*)")\s*,\s*"(?P<name>[^"]+)"'
    r"\s*,\s*(?P<fn>\w+)\s*\)"
)
# libkernel runtime hooks that relinker-emitted stubs jump to by symbol name
# (ps4/runtime_abi.hpp). They are System V because they may return to guest code, but they are
# not PS4 functions, so they have no NID registration. They still forward via guest_call.
RUNTIME_HOOKS = {"ps4_unresolved_import"}
TRIVIAL_BODY_RE = re.compile(r"^\s*return\s+(?:0|PS4_OK|SCE_OK|ORBIS_OK)\s*;\s*$")


class Report:
    def __init__(self) -> None:
        self.errors: list[str] = []
        self.warnings: list[str] = []

    def error(self, msg: str) -> None:
        self.errors.append(msg)

    def warn(self, msg: str) -> None:
        self.warnings.append(msg)


# ---------------------------------------------------------------------------
# 1. Forbidden files
# ---------------------------------------------------------------------------
def git_files(root: Path, all_files: bool) -> list[str] | None:
    cmd = ["git", "ls-files"] if all_files else ["git", "diff", "--cached", "--name-only",
                                                 "--diff-filter=ACMR"]
    try:
        res = subprocess.run(cmd, cwd=root, capture_output=True, text=True, check=True)
    except (OSError, subprocess.CalledProcessError):
        return None
    return [line for line in res.stdout.splitlines() if line]


def walk_files(root: Path) -> list[str]:
    out = []
    for path in root.rglob("*"):
        rel = path.relative_to(root)
        if any(part in WALK_SKIP_DIRS for part in rel.parts):
            continue
        if path.is_file():
            out.append(rel.as_posix())
    return out


def check_forbidden(root: Path, files: list[str], rep: Report) -> None:
    for rel in files:
        p = Path(rel)
        if p.suffix.lower() in FORBIDDEN_EXT:
            rep.error(f"{rel}: forbidden file type '{p.suffix}' (dumps/keys/binaries never go in git)")
            continue
        if p.parts and p.parts[0] in FORBIDDEN_DIRS:
            rep.error(f"{rel}: files under '{p.parts[0]}/' must never be committed")
            continue
        full = root / rel
        if not full.is_file():
            continue
        size = full.stat().st_size
        if size > MAX_FILE_BYTES:
            rep.error(f"{rel}: {size} bytes exceeds {MAX_FILE_BYTES} — large binaries are not allowed")
            continue
        with full.open("rb") as fh:
            head = fh.read(4)
        for magic, kind in BINARY_MAGICS.items():
            if head.startswith(magic):
                rep.error(f"{rel}: looks like a {kind} (magic {magic!r})")


# ---------------------------------------------------------------------------
# 2. libs/
# ---------------------------------------------------------------------------
def strip_comments(src: str) -> str:
    src = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), src, flags=re.S)
    return re.sub(r"//[^\n]*", "", src)


def body_at(src: str, open_brace: int) -> str:
    depth = 0
    for i in range(open_brace, len(src)):
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                return src[open_brace + 1 : i]
    return src[open_brace + 1 :]


def function_defs(src: str):
    """Yields (name, body, is_guest_entry, decl) for every function definition in `src`."""
    for m in FUNC_DEF_RE.finditer(src):
        fn = m["fn"]
        if fn in NOT_FUNCTIONS:
            continue
        decl_start = max(src.rfind(c, 0, m.start()) for c in ";{}") + 1
        decl = src[decl_start : m.start()]
        if "=" in decl or "(" in decl:  # initializer, macro call, or expression, not a definition
            continue
        yield fn, body_at(src, m.end() - 1), "PS4_SYSV_ABI" in decl, decl


def noop_names(root: Path, module: str) -> set[str]:
    path = root / "docs" / "debt" / f"{module}.md"
    if not path.exists():
        return set()
    items, _ = parse_debt(path.read_text(encoding="utf-8"))
    return {i.name for i in items if i.tag == "noop"}


def check_libs(root: Path, rep: Report) -> None:
    libs = root / "libs"
    if not libs.is_dir():
        rep.error("libs/ directory missing")
        return
    tests_text = "\n".join(p.read_text(encoding="utf-8", errors="replace")
                           for p in (root / "tests").glob("*") if p.suffix in {".cpp", ".hpp", ".py"}) \
        if (root / "tests").is_dir() else ""

    for mod_dir in sorted(p for p in libs.iterdir() if p.is_dir() and p.name != "common"):
        module = mod_dir.name
        for required in ("CMakeLists.txt", f"include/ps4/{module}.h"):
            if not (mod_dir / required).exists():
                rep.error(f"libs/{module}: missing {required}")
        if not (root / "docs" / "debt" / f"{module}.md").exists():
            rep.error(f"libs/{module}: missing docs/debt/{module}.md tracker")
        noops = noop_names(root, module)

        sources = sorted((mod_dir / "src").glob("*.cpp"))
        if not sources:
            rep.error(f"libs/{module}/src: no sources")

        # Collect across the whole module: impls and entries may live in different files.
        registered: dict[str, dict] = {}        # guest export fn -> registration
        guest_defs: dict[str, tuple[str, str]] = {}   # fn -> (body, file)
        native_defs: dict[str, tuple[str, str]] = {}  # fn -> (body, file)
        exported_guest: set[str] = set()  # PS4_API guest entries (DLL exports)
        for cpp in sources:
            rel = cpp.relative_to(root).as_posix()
            src = strip_comments(cpp.read_text(encoding="utf-8"))
            # Internal helpers (no guest entry points, e.g. a presenter) need no registrations.
            if "PS4_SYSV_ABI" in src and not any(k in src for k in ("PS4_UNIMPLEMENTED", "PS4_REGISTER_NID",
                                                                    "PS4_REGISTER_DATA")):
                rep.error(f"{rel}: neither PS4_UNIMPLEMENTED stubs nor PS4_REGISTER_NID/DATA implementations")
            for m in REGISTER_RE.finditer(src):
                registered[m["fn"]] = {"kind": m["kind"], "name": m["name"],
                                       "nid": m["nid"] or NID_PENDING, "file": rel}
                if m["nid"] is None:
                    rep.warn(f"{rel}: {m['name']} uses PS4_NID_PENDING")
            for fn, body, is_guest, decl in function_defs(src):
                (guest_defs if is_guest else native_defs)[fn] = (body, rel)
                if is_guest and "PS4_API" in decl:
                    exported_guest.add(fn)
                if not body.strip():
                    rep.error(f"{rel}: {fn} has an empty body — use PS4_UNIMPLEMENTED or implement it")

        # Guest entry points: exported ones are registered; every System V function (exported
        # or an internal callback handed to guest code) forwards through ps4::guest_call only.
        for fn, (body, rel) in guest_defs.items():
            if fn in exported_guest and fn not in registered and fn not in RUNTIME_HOOKS:
                rep.error(f"{rel}: guest entry point {fn} is not registered "
                          "(PS4_REGISTER_NID / PS4_REGISTER_STUB)")
            if not GUEST_CALL_RE.search(body):
                rep.error(f"{rel}: guest entry point {fn} must forward via ps4::guest_call<&impl> "
                          "(exceptions must never unwind into guest code)")

        # Each registration: its native implementation obeys the loud-failure rule.
        for fn, reg in registered.items():
            rel = reg["file"]
            if reg["kind"] == "DATA":
                src = strip_comments((root / rel).read_text(encoding="utf-8"))
                if not re.search(rf"\bPS4_API\b[^;{{}}()]*\b{re.escape(fn)}\b", src):
                    rep.error(f"{rel}: data export {fn} must be defined as a PS4_API object")
                if not re.search(rf"\b{re.escape(reg['name'])}\b", tests_text):
                    rep.error(f"{rel}: data export {reg['name']} has no unit test in tests/")
                continue
            if fn not in guest_defs:
                rep.error(f"{rel}: registered {fn} has no PS4_SYSV_ABI guest entry definition")
                continue
            m = GUEST_CALL_RE.search(guest_defs[fn][0])
            impl = m["impl"].split("::")[-1] if m else None
            if impl is None or impl not in native_defs:
                rep.error(f"{rel}: native implementation of {fn} not found in libs/{module}/src")
                continue
            impl_body, impl_rel = native_defs[impl]
            if reg["kind"] == "STUB":
                if "PS4_UNIMPLEMENTED" not in impl_body:
                    rep.error(f"{impl_rel}: {impl} is registered as a STUB but does not call "
                              "PS4_UNIMPLEMENTED")
                continue
            if TRIVIAL_BODY_RE.match(impl_body) and reg["name"] not in noops:
                rep.error(f"{impl_rel}: {impl} silently returns success; implement it, use "
                          f"PS4_UNIMPLEMENTED, or mark it '— noop: <reason>' in docs/debt/{module}.md")
            if not re.search(rf"\b{re.escape(reg['name'])}\b", tests_text):
                rep.error(f"{impl_rel}: implemented function {reg['name']} has no unit test in tests/")


# ---------------------------------------------------------------------------
# 3. docs/debt/
# ---------------------------------------------------------------------------
def check_debt(root: Path, rep: Report) -> None:
    debt = root / "docs" / "debt"
    if not (debt / "README.md").exists():
        rep.error("docs/debt/README.md missing")
    for md in sorted(debt.glob("*.md")):
        if md.name == "README.md":
            continue
        rel = md.relative_to(root).as_posix()
        text = md.read_text(encoding="utf-8")
        if not text.startswith("# "):
            rep.error(f"{rel}: must start with a '# <module>' heading")
        if not (root / "libs" / md.stem).is_dir():
            rep.warn(f"{rel}: no matching libs/{md.stem}/ directory")
        items, errors = parse_debt(text)
        for e in errors:
            rep.error(f"{rel}:{e.line_no}: malformed checklist line: {e.text!r}")
        seen: dict[str, int] = {}
        for item in items:
            if item.nid == NID_PENDING:
                continue
            seen[item.nid] = seen.get(item.nid, 0) + 1
        for nid, count in seen.items():
            if count > 1:
                rep.error(f"{rel}: NID {nid} listed {count} times (merge leftover? run "
                          "`python tools/gen_stubs.py --normalize`)")
        for item in items:
            if item.tag == "noop" and not item.done:
                rep.error(f"{rel}: {item.name} is a noop but not marked [x]")
    texts = readme_with_progress(root)
    if texts is not None and texts[0] != texts[1]:
        rep.error("README.md: library progress table is stale "
                  "(run `python tools/gen_stubs.py --normalize`)")
    texts = title_progress_texts(root)
    if texts is not None and texts[0] != texts[1]:
        rep.error("README.md: title progress section is stale (run `python tools/title_progress.py`)")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent)
    ap.add_argument("--all-files", action="store_true", help="check all tracked files, not just staged")
    ap.add_argument("--skip-git", action="store_true", help="walk the working tree instead of using git")
    args = ap.parse_args(argv)
    root = args.root.resolve()
    rep = Report()

    files = None if args.skip_git else git_files(root, args.all_files)
    if files is None:
        if not args.skip_git:
            rep.warn("not a git repository (or git unavailable); scanning the working tree")
        files = walk_files(root)
    check_forbidden(root, files, rep)
    check_libs(root, rep)
    check_debt(root, rep)

    for w in rep.warnings:
        print(f"warning: {w}")
    for e in rep.errors:
        print(f"ERROR: {e}")
    if rep.errors:
        print(f"check_repo: FAILED with {len(rep.errors)} error(s)")
        return 1
    print(f"check_repo: OK ({len(files)} files scanned, {len(rep.warnings)} warning(s))")
    return 0


if __name__ == "__main__":
    sys.exit(main())
