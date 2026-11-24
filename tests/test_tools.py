"""Tests for tools/gen_stubs.py and tools/check_repo.py (run by CTest or `python -m unittest`)."""

from __future__ import annotations

import contextlib
import io
import json
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parent.parent / "tools"
sys.path.insert(0, str(TOOLS))

import check_repo  # noqa: E402
import gen_stubs  # noqa: E402

HANDWRITTEN = textwrap.dedent(
    """\
    #include "ps4/libScePad.h"
    namespace ps4::libScePad {
    int32_t scePadInit() {
        PS4_UNIMPLEMENTED("libScePad", "scePadInit", PS4_NID_PENDING);
    }
    }  // namespace ps4::libScePad
    extern "C" {
    PS4_API int32_t PS4_SYSV_ABI scePadInit(void) {
        return ps4::guest_call<&ps4::libScePad::scePadInit>("scePadInit");
    }
    PS4_REGISTER_STUB(PS4_NID_PENDING, "scePadInit", scePadInit);
    }
    """
)


def guest_entry(fn: str, impl: str, kind: str, nid: str) -> str:
    return (
        f'extern "C" PS4_API int32_t PS4_SYSV_ABI {fn}(int32_t h) '
        f'{{ return ps4::guest_call<&{impl}>("{fn}", h); }}\n'
        f'PS4_REGISTER_{kind}("{nid}", "{fn}", {fn});\n'
    )

DB = {
    "modules": [
        {
            "name": "libScePad",
            "symbols": [
                {"nid": "AAAAAAAAAAA", "name": "scePadInit"},
                {"nid": "BBBBBBBBBBB", "name": "scePadOpen"},
                {"nid": "CCCCCCCCCCC", "name": "pthread_create"},
                {"nid": "DD+DDDDD-DD", "name": ""},
            ],
        },
        {"name": "libSceNotOurs", "symbols": [{"nid": "EEEEEEEEEEE", "name": "sceNotOurs"}]},
    ]
}


def run_quiet(fn, argv):
    out = io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
        rc = fn(argv)
    return rc, out.getvalue()


class ToolsTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        lib = self.root / "libs" / "libScePad"
        (lib / "src").mkdir(parents=True)
        (lib / "include" / "ps4").mkdir(parents=True)
        (lib / "CMakeLists.txt").write_text("ps4_add_library(libScePad)\n")
        (lib / "include" / "ps4" / "libScePad.h").write_text("#pragma once\n")
        (lib / "src" / "libScePad.cpp").write_text(HANDWRITTEN)
        (self.root / "docs" / "debt").mkdir(parents=True)
        (self.root / "docs" / "debt" / "README.md").write_text("# debt\n")
        (self.root / "tests").mkdir()
        self.db = self.root / "nids.json"
        self.db.write_text(json.dumps(DB))
        self.debt = self.root / "docs" / "debt" / "libScePad.md"
        self.gen = lib / "src" / "libScePad_stubs.gen.cpp"

    def tearDown(self):
        self._tmp.cleanup()

    def gen_stubs(self, *extra):
        return run_quiet(gen_stubs.main, ["--root", str(self.root), *extra])

    def check(self):
        return run_quiet(check_repo.main, ["--root", str(self.root), "--skip-git"])

    def test_generates_stubs_and_debt(self):
        rc, out = self.gen_stubs("--db", str(self.db))
        self.assertEqual(rc, 0, out)
        self.assertIn('set NID for scePadInit -> "AAAAAAAAAAA"', out)
        self.assertIn("skipping 1 module", out)

        gen = self.gen.read_text()
        self.assertNotIn("scePadInit", gen)  # hand-written, skipped
        self.assertIn("PS4_SYSV_ABI scePadOpen()", gen)
        self.assertIn("guest_call<&impl_scePadOpen>", gen)  # guest entry never throws
        self.assertIn("PS4_SYSV_ABI ps4_pthread_create()", gen)  # non-sce names are prefixed
        self.assertIn("ps4_nid_DD_PDDDDD_MDD", gen)  # nameless NID, mangled
        self.assertIn('PS4_UNIMPLEMENTED("libScePad", "scePadOpen", "BBBBBBBBBBB")', gen)

        debt = self.debt.read_text(encoding="utf-8")
        self.assertIn("- [ ] `scePadOpen` `BBBBBBBBBBB`", debt)
        self.assertEqual(debt.count("\n- ["), 4)
        self.assertFalse((self.root / "docs" / "debt" / "libSceNotOurs.md").exists())

        rc, out = self.check()
        self.assertEqual(rc, 0, out)

    def test_preserves_state_and_normalizes_union_merge_duplicates(self):
        self.gen_stubs("--db", str(self.db))
        text = self.debt.read_text(encoding="utf-8")
        text = text.replace("- [ ] `scePadOpen` `BBBBBBBBBBB`",
                            "- [ ] `scePadOpen` `BBBBBBBBBBB` — claimed: agent-1\n"
                            "- [ ] `scePadOpen` `BBBBBBBBBBB`")
        self.debt.write_text(text, encoding="utf-8")

        rc, out = self.check()
        self.assertEqual(rc, 1)
        self.assertIn("listed 2 times", out)

        self.gen_stubs("--normalize")
        debt = self.debt.read_text(encoding="utf-8")
        self.assertEqual(debt.count("BBBBBBBBBBB"), 1)
        self.assertIn("— claimed: agent-1", debt)

        self.gen_stubs("--db", str(self.db))  # regeneration keeps the claim
        self.assertIn("— claimed: agent-1", self.debt.read_text(encoding="utf-8"))

    def test_check_repo_rejects_silent_success_and_forbidden_files(self):
        self.gen_stubs("--db", str(self.db))
        bad = self.root / "libs" / "libScePad" / "src" / "bad.cpp"
        bad.write_text(
            "namespace { int32_t closeImpl(int32_t) { return 0; } }\n"
            + guest_entry("scePadClose", "closeImpl", "STUB", "ZZZZZZZZZZZ")
            + "namespace { int32_t lightImpl(int32_t) { return PS4_OK; } }\n"
            + guest_entry("scePadSetLight", "lightImpl", "NID", "XXXXXXXXXXX")
            # A guest entry that calls native code directly (exception could escape):
            + 'extern "C" PS4_API int32_t PS4_SYSV_ABI scePadRaw(int32_t h) { return closeImpl(h); }\n'
            + 'PS4_REGISTER_STUB("WWWWWWWWWWW", "scePadRaw", scePadRaw);\n'
        )
        (self.root / "tests" / "test_pad.cpp").write_text("// scePadSetLight\n")
        (self.root / "eboot.elf").write_bytes(b"\x7fELF" + b"\0" * 60)
        rc, out = self.check()
        self.assertEqual(rc, 1)
        self.assertIn("closeImpl is registered as a STUB but does not call PS4_UNIMPLEMENTED", out)
        self.assertIn("lightImpl silently returns success", out)
        self.assertIn("scePadRaw must forward via ps4::guest_call", out)
        self.assertIn("eboot.elf: forbidden file type", out)

        # Marking the no-op in the debt tracker makes the silent success legal.
        with self.debt.open("a", encoding="utf-8") as fh:
            fh.write("- [x] `scePadSetLight` `XXXXXXXXXXX` — noop: cosmetic only\n")
        _, out = self.check()
        self.assertNotIn("lightImpl silently returns success", out)

    def test_check_repo_requires_tests_for_implementations(self):
        impl = self.root / "libs" / "libScePad" / "src" / "impl.cpp"
        impl.write_text(
            "namespace ps4::libScePad { int32_t scePadSetLightBar(int32_t h) { return h > 0 ? 0 : -1; } }\n"
            + guest_entry("scePadSetLightBar", "ps4::libScePad::scePadSetLightBar", "NID", "YYYYYYYYYYY")
        )
        self.gen_stubs("--normalize")
        rc, out = self.check()
        self.assertEqual(rc, 1)
        self.assertIn("scePadSetLightBar has no unit test", out)
        (self.root / "tests" / "test_libScePad.cpp").write_text("// scePadSetLightBar(1)\n")
        rc, out = self.check()
        self.assertEqual(rc, 0, out)

    def test_debt_format_errors_are_reported(self):
        self.gen_stubs("--db", str(self.db))
        with self.debt.open("a", encoding="utf-8") as fh:
            fh.write("- [?] `broken` line\n")
        rc, out = self.check()
        self.assertEqual(rc, 1)
        self.assertIn("malformed checklist line", out)


if __name__ == "__main__":
    unittest.main()
