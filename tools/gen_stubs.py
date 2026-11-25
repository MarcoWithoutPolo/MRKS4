#!/usr/bin/env python3
"""Generate loud-failure C++ stubs and docs/debt checklists from a NID database.

Input formats (--db may be given several times; a directory is searched recursively for
*.json / *.xml / *.csv files)
-------------
Simple JSON:
    {"modules": [{"name": "libkernel", "symbols": [{"nid": "...", "name": "..."}]}]}
ps4libdoc-style JSON (one file per module, symbols grouped by library):
    {"modules": [{"name": "libkernel", "libraries": [{"name": "libkernel", "is_export": true,
        "symbols": [{"encoded_id": "...", "name": "..." | null}]}]}]}
dynlib XML (reference/dynlib/dynlib.xml):
    <DynlibDatabase><Entry obf="<NID>" lib="<library>" sym="<name>"/>...</DynlibDatabase>
CSV with a header row containing `module`, `nid`, `name` (`library` is accepted for module).

Library names are folded into the module that exports them (LIBRARY_TO_MODULE), e.g. the
POSIX library libScePosix is part of the libkernel module.

For every module that has a directory in libs/ (or all with --create-missing):
  * libs/<module>/src/<module>_stubs.gen.cpp gets one PS4_UNIMPLEMENTED stub per NID that
    is not already defined in a hand-written src/*.cpp (matched by NID or name);
  * PS4_NID_PENDING in hand-written src/*.cpp is replaced by the database NID for that
    function name (disable with --no-fill-pending);
  * docs/debt/<module>.md is rewritten, preserving existing [x] / claimed / noop state;
  * the library progress table in README.md (between its marker comments) is refreshed.

docs/nids_extra.csv (module,nid,name), names confirmed with tools/nid.py that the database
lacks, is always read in addition to --db.

The NID database is only *read*; nothing from reference/ is copied besides NID/name facts.

Examples
--------
    python tools/gen_stubs.py --db reference/dynlib/dynlib.xml
    python tools/gen_stubs.py --db reference/ps4libdoc --db extra.csv
    python tools/gen_stubs.py --db nids.csv --modules libkernel,libScePad --dry-run
    python tools/gen_stubs.py --normalize          # dedupe debt files, no database needed
"""

from __future__ import annotations

import argparse
import csv
import json
import re
import sys
import xml.etree.ElementTree as ET
from collections import defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from debt_format import (  # noqa: E402
    NID_PENDING,
    DebtItem,
    debt_path,
    merge_duplicates,
    parse_debt,
    readme_with_progress,
    render_debt,
)

IDENT_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
NID_RE = re.compile(r"^[A-Za-z0-9+\-]{1,16}$")
REGISTER_RE = re.compile(
    r'PS4_REGISTER_(?P<kind>NID|STUB|DATA)\(\s*(?:PS4_NID_PENDING|"(?P<nid>[^"]*)")\s*,\s*"(?P<name>[^"]+)"'
)
# Hand-written uses of the placeholder that --fill-pending rewrites, keyed by function name.
PENDING_REGISTER_RE = re.compile(
    r'(?P<head>PS4_REGISTER_(?:NID|STUB|DATA)\(\s*)PS4_NID_PENDING(?P<tail>\s*,\s*"(?P<name>[^"]+)")'
)
PENDING_UNIMPL_RE = re.compile(
    r'(?P<head>PS4_UNIMPLEMENTED\(\s*"[^"]*"\s*,\s*"(?P<name>[^"]+)"\s*,\s*)PS4_NID_PENDING(?P<tail>\s*\))'
)

# PS4 libraries that are exported by a differently named module.
LIBRARY_TO_MODULE = {
    "libScePosix": "libkernel",
    "libSceAppContent": "libSceAppContentUtil",
    "libSceLibcInternalExt": "libSceLibcInternal",
}

DB_SUFFIXES = (".json", ".xml", ".csv")


# ---------------------------------------------------------------------------
# Database loading
# ---------------------------------------------------------------------------
class Db:
    """Accumulates {module: {nid: name}} across files; first non-empty name wins."""

    def __init__(self) -> None:
        self.modules: dict[str, dict[str, str]] = defaultdict(dict)
        self.conflicts = 0

    def add(self, module: str, nid: str, name: str | None) -> None:
        module = module_for(module.strip())
        nid = nid.strip()
        name = (name or "").strip()
        if not module or not nid:
            return
        syms = self.modules[module]
        old = syms.get(nid)
        if old is None or (not old and name):
            syms[nid] = name
        elif name and old != name:
            self.conflicts += 1

    def result(self) -> dict[str, list[tuple[str, str]]]:
        out: dict[str, list[tuple[str, str]]] = {}
        for module, syms in self.modules.items():
            bad = [n for n in syms if not NID_RE.match(n)]
            if bad:
                raise SystemExit(f"module {module}: invalid NID(s) {bad[:5]}")
            out[module] = sorted(syms.items(), key=lambda kv: (kv[1].lower(), kv[0]))
        return out


def load_csv(path: Path, db: Db) -> None:
    # utf-8-sig: tolerate the BOM many Windows tools write.
    with path.open(newline="", encoding="utf-8-sig") as fh:
        reader = csv.DictReader(fh)
        fields = {f.lower(): f for f in (reader.fieldnames or [])}
        mod_key = fields.get("module") or fields.get("library")
        if not mod_key or "nid" not in fields:
            raise SystemExit(f"{path}: CSV needs 'module' (or 'library') and 'nid' columns")
        for row in reader:
            db.add(row[mod_key] or "", row[fields["nid"]] or "", row.get(fields.get("name", ""), ""))


def load_json(path: Path, db: Db) -> None:
    data = json.loads(path.read_text(encoding="utf-8-sig"))
    if isinstance(data, dict) and isinstance(data.get("modules"), list):
        modules = data["modules"]
    elif isinstance(data, dict) and "name" in data and ("libraries" in data or "symbols" in data):
        modules = [data]  # a single module object
    else:
        raise SystemExit(f"{path}: expected {{\"modules\": [...]}} (simple or ps4libdoc layout)")

    def add_symbols(module: str, symbols) -> None:
        for sym in symbols or []:
            if not isinstance(sym, dict):
                continue
            nid = sym.get("encoded_id", sym.get("nid"))
            if nid:
                db.add(module, str(nid), sym.get("name"))

    for mod in modules:
        module = str(mod.get("name", ""))
        add_symbols(module, mod.get("symbols"))
        for lib in mod.get("libraries") or []:
            # ps4libdoc lists the module's own exports and its imports; keep exports only.
            if lib.get("is_export") is False:
                continue
            add_symbols(module, lib.get("symbols"))


def load_xml(path: Path, db: Db) -> None:
    # Local, trusted reference file; ElementTree does not resolve external entities.
    root = ET.parse(path).getroot()
    if root.tag != "DynlibDatabase":
        raise SystemExit(f"{path}: expected a <DynlibDatabase> root element")
    for entry in root.iter("Entry"):
        obf = entry.get("obf", "")
        # Per the format's own documentation, characters past the 11th are ignored.
        db.add(entry.get("lib", ""), obf[:11], entry.get("sym"))


def load_db(paths: list[Path]) -> dict[str, list[tuple[str, str]]]:
    """Returns {module: [(nid, name), ...]} with NIDs de-duplicated per module."""
    db = Db()
    files: list[Path] = []
    for p in paths:
        if p.is_dir():
            files += sorted(f for f in p.rglob("*") if f.suffix.lower() in DB_SUFFIXES)
        elif p.is_file():
            files.append(p)
        else:
            raise SystemExit(f"{p}: no such file or directory")
    if not files:
        raise SystemExit("no NID database files found")
    for f in files:
        suffix = f.suffix.lower()
        if suffix == ".csv":
            load_csv(f, db)
        elif suffix == ".xml":
            load_xml(f, db)
        else:
            load_json(f, db)
    if db.conflicts:
        print(f"note: {db.conflicts} NID(s) have different names in different sources "
              "(kept the first)", file=sys.stderr)
    return db.result()


def normalize_module(name: str) -> str:
    for suffix in (".sprx", ".prx"):
        if name.endswith(suffix):
            name = name[: -len(suffix)]
    return name


def module_for(name: str) -> str:
    name = normalize_module(name)
    return LIBRARY_TO_MODULE.get(name, name)


# ---------------------------------------------------------------------------
# Source scanning / naming
# ---------------------------------------------------------------------------
def handwritten_registrations(src_dir: Path) -> list[dict]:
    regs = []
    if not src_dir.is_dir():
        return regs
    for cpp in sorted(src_dir.glob("*.cpp")):
        if cpp.name.endswith(".gen.cpp"):
            continue
        for m in REGISTER_RE.finditer(cpp.read_text(encoding="utf-8")):
            regs.append(
                {
                    "nid": m["nid"] if m["nid"] is not None else NID_PENDING,
                    "name": m["name"],
                    "implemented": m["kind"] in ("NID", "DATA"),
                    "file": cpp,
                }
            )
    return regs


def fill_pending(root: Path, src_dir: Path, db_by_name: dict[str, str], dry_run: bool) -> list[str]:
    """Replaces PS4_NID_PENDING with the database NID in hand-written sources.

    Returns the names that are still pending (not in the database)."""
    still_pending: list[str] = []
    if not src_dir.is_dir():
        return still_pending
    for cpp in sorted(src_dir.glob("*.cpp")):
        if cpp.name.endswith(".gen.cpp"):
            continue
        text = cpp.read_text(encoding="utf-8")

        def repl(m: re.Match) -> str:
            nid = db_by_name.get(m["name"])
            if nid is None:
                still_pending.append(m["name"])
                return m.group(0)
            return f'{m["head"]}{c_string(nid)}{m["tail"]}'

        new = PENDING_UNIMPL_RE.sub(repl, PENDING_REGISTER_RE.sub(repl, text))
        if new != text:
            print(f"{'would fill' if dry_run else 'fill'} pending NIDs in {cpp.relative_to(root)}")
            if not dry_run:
                cpp.write_text(new, encoding="utf-8", newline="\n")
    return sorted(set(still_pending))


def mangle_nid(nid: str) -> str:
    return nid.replace("+", "_P").replace("-", "_M")


def export_name(name: str, nid: str) -> str:
    if name and IDENT_RE.match(name):
        return name if name.startswith("sce") else f"ps4_{name}"
    return f"ps4_nid_{mangle_nid(nid)}"


def c_string(s: str) -> str:
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def render_stubs(module: str, db_name: str, stubs: list[tuple[str, str]]) -> str:
    lines = [
        f"// AUTO-GENERATED by tools/gen_stubs.py from {db_name} -- DO NOT EDIT.",
        "// To implement a function: move it into a hand-written src/*.cpp (native function in",
        "// namespace ps4::<module> + guest entry via ps4::guest_call), register it with",
        "// PS4_REGISTER_NID, add a unit test in tests/, then re-run tools/gen_stubs.py.",
        "",
        '#include "ps4/common.hpp"',
        "",
        "#include <cstdint>",
        "",
    ]
    used: set[str] = set()
    for nid, name in stubs:
        sym = export_name(name, nid)
        if sym in used:
            sym = f"{sym}_{mangle_nid(nid)}"
        used.add(sym)
        display = name or f"nid_{nid}"
        lines.append(
            f"namespace {{ int64_t impl_{sym}() "
            f"{{ PS4_UNIMPLEMENTED({c_string(module)}, {c_string(display)}, {c_string(nid)}); }} }}"
        )
        lines.append(
            f'extern "C" PS4_API int64_t PS4_SYSV_ABI {sym}() '
            f"{{ return ::ps4::guest_call<&impl_{sym}>({c_string(display)}); }}"
        )
        lines.append(f"PS4_REGISTER_STUB({c_string(nid)}, {c_string(display)}, {sym});")
    lines.append("")
    return "\n".join(lines)


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------
def write(path: Path, text: str, dry_run: bool) -> None:
    old = path.read_text(encoding="utf-8") if path.exists() else None
    if old == text:
        return
    print(f"{'would write' if dry_run else 'write'} {path}")
    if not dry_run:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8", newline="\n")


def update_readme(root: Path, dry_run: bool) -> None:
    """Refreshes the library progress table in README.md (between its marker comments)."""
    texts = readme_with_progress(root)
    if texts is not None:
        write(root / "README.md", texts[1], dry_run)


def update_debt(root: Path, module: str, db_syms: list[tuple[str, str]] | None,
                regs: list[dict], dry_run: bool) -> None:
    path = debt_path(root, module)
    existing: list[DebtItem] = []
    if path.exists():
        existing, errors = parse_debt(path.read_text(encoding="utf-8"))
        for e in errors:
            print(f"warning: {path}:{e.line_no}: unparsable line dropped: {e.text}", file=sys.stderr)
    by_nid = {i.nid: i for i in merge_duplicates(existing) if i.nid != NID_PENDING}

    items: list[DebtItem] = merge_duplicates(existing)
    if db_syms is not None:
        seen = set()
        items = []
        for nid, name in db_syms:
            prev = by_nid.get(nid)
            items.append(prev if prev else DebtItem(name=name or f"nid_{nid}", nid=nid))
            seen.add(nid)
        # Keep lines for NIDs the database does not know (e.g. from a newer database).
        items += [i for i in merge_duplicates(existing) if i.nid not in seen]

    implemented_nids = {r["nid"] for r in regs if r["implemented"] and r["nid"] != NID_PENDING}
    implemented_names = {r["name"] for r in regs if r["implemented"]}
    for item in items:
        if item.nid in implemented_nids or item.name in implemented_names:
            item.done = True
            if item.tag == "claimed":
                item.tag = item.note = None
    write(path, render_debt(module, items), dry_run)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--db", type=Path, action="append",
                    help="NID database file (.json/.xml/.csv) or directory; repeatable")
    ap.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent,
                    help="repository root (default: parent of tools/)")
    ap.add_argument("--modules", help="comma-separated module filter")
    ap.add_argument("--create-missing", action="store_true",
                    help="also create debt files for modules without a libs/ directory")
    ap.add_argument("--normalize", action="store_true",
                    help="only dedupe/refresh docs/debt files (no database needed)")
    ap.add_argument("--no-fill-pending", action="store_true",
                    help="do not replace PS4_NID_PENDING in hand-written sources")
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args(argv)

    root: Path = args.root.resolve()
    libs_dir = root / "libs"
    lib_modules = sorted(p.name for p in libs_dir.iterdir() if (p / "CMakeLists.txt").exists()
                         and p.name != "common") if libs_dir.is_dir() else []
    wanted = set(args.modules.split(",")) if args.modules else None

    if args.normalize or args.db is None:
        if args.db is None and not args.normalize:
            ap.error("--db is required unless --normalize is given")
        for module in lib_modules:
            if wanted and module not in wanted:
                continue
            regs = handwritten_registrations(libs_dir / module / "src")
            update_debt(root, module, None, regs, args.dry_run)
        update_readme(root, args.dry_run)
        return 0

    # Names verified with tools/nid.py that the database lacks are always included.
    extra = root / "docs" / "nids_extra.csv"
    db_paths = list(args.db)
    if extra.is_file() and all(p.resolve() != extra.resolve() for p in db_paths):
        db_paths.append(extra)
    db = load_db(db_paths)
    targets = [m for m in db if (m in lib_modules or args.create_missing)]
    if wanted:
        targets = [m for m in targets if m in wanted]
    skipped = sorted(set(db) - set(targets))
    if skipped:
        print(f"skipping {len(skipped)} module(s) without libs/ dir: {', '.join(skipped[:8])}"
              + (" ..." if len(skipped) > 8 else ""))

    db_label = ", ".join(p.name for p in db_paths)
    for module in sorted(targets):
        syms = db[module]
        src_dir = libs_dir / module / "src"
        db_by_name: dict[str, str] = {}
        for nid, name in syms:
            if name:
                db_by_name.setdefault(name, nid)

        if not args.no_fill_pending and module in lib_modules:
            for name in fill_pending(root, src_dir, db_by_name, args.dry_run):
                print(f"warning: {module}: {name} uses PS4_NID_PENDING and is not in the database",
                      file=sys.stderr)
        regs = handwritten_registrations(src_dir)
        if args.dry_run and not args.no_fill_pending:
            for r in regs:  # what the (skipped) fill would have produced
                if r["nid"] == NID_PENDING and r["name"] in db_by_name:
                    r["nid"] = db_by_name[r["name"]]
        for r in regs:
            if r["nid"] == NID_PENDING and r["name"] in db_by_name:
                print(f"note: {r['file'].relative_to(root)}: set NID for {r['name']} -> "
                      f"\"{db_by_name[r['name']]}\" (currently PS4_NID_PENDING)")
        hand_nids = {r["nid"] for r in regs if r["nid"] != NID_PENDING}
        hand_names = {r["name"] for r in regs}

        stubs = [(nid, name) for nid, name in syms if nid not in hand_nids and name not in hand_names]
        if module in lib_modules:
            gen_path = src_dir / f"{module}_stubs.gen.cpp"
            if stubs:
                write(gen_path, render_stubs(module, db_label, stubs), args.dry_run)
            elif gen_path.exists():
                print(f"{'would remove' if args.dry_run else 'remove'} {gen_path}")
                if not args.dry_run:
                    gen_path.unlink()
        update_debt(root, module, syms, regs, args.dry_run)
        print(f"{module}: {len(syms)} NIDs, {len(syms) - len(stubs)} hand-written, {len(stubs)} stubbed")
    update_readme(root, args.dry_run)
    return 0


if __name__ == "__main__":
    sys.exit(main())
