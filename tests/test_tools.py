"""Tests for tools/gen_stubs.py and tools/check_repo.py (run by CTest or `python -m unittest`)."""

from __future__ import annotations

import contextlib
import io
import json
import struct
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parent.parent / "tools"
sys.path.insert(0, str(TOOLS))

import check_repo  # noqa: E402
import gen_stubs  # noqa: E402
import nid as nid_tool  # noqa: E402
import self_to_elf  # noqa: E402
import title_progress  # noqa: E402
import atrac9_tables  # noqa: E402
import gcn_opcodes  # noqa: E402
import psarc  # noqa: E402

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
        self.assertIn("fill pending NIDs in", out)
        self.assertIn("skipping 1 module", out)

        # PS4_NID_PENDING was replaced in both the registration and the UNIMPLEMENTED call.
        hand = (self.root / "libs" / "libScePad" / "src" / "libScePad.cpp").read_text()
        self.assertNotIn("PS4_NID_PENDING", hand)
        self.assertIn('PS4_UNIMPLEMENTED("libScePad", "scePadInit", "AAAAAAAAAAA")', hand)
        self.assertIn('PS4_REGISTER_STUB("AAAAAAAAAAA", "scePadInit", scePadInit)', hand)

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

    def test_readme_progress_table_is_generated_and_guarded(self):
        readme = self.root / "README.md"
        readme.write_text("# x\n<!-- library-progress:begin -->\nold\n<!-- library-progress:end -->\ntail\n",
                          encoding="utf-8")
        rc, out = self.gen_stubs("--db", str(self.db))
        self.assertEqual(rc, 0, out)
        text = readme.read_text(encoding="utf-8")
        self.assertNotIn("old", text)
        self.assertTrue(text.endswith("<!-- library-progress:end -->\ntail\n"))
        self.assertIn("| [libScePad](docs/debt/libScePad.md) | 0 / 4 |", text)
        self.assertIn("0.0%", text)
        rc, out = self.check()
        self.assertEqual(rc, 0, out)

        # Marking a NID done without regenerating leaves the table stale: the guard fails.
        self.debt.write_text(self.debt.read_text(encoding="utf-8").replace(
            "- [ ] `scePadOpen`", "- [x] `scePadOpen`"), encoding="utf-8")
        rc, out = self.check()
        self.assertEqual(rc, 1, out)
        self.assertIn("library progress table is stale", out)
        rc, out = self.gen_stubs("--normalize")
        self.assertEqual(rc, 0, out)
        self.assertIn("| 1 / 4 | `█████░░░░░░░░░░░░░░░` 25.0% |", readme.read_text(encoding="utf-8"))
        rc, out = self.check()
        self.assertEqual(rc, 0, out)

    def test_no_fill_pending_only_reports(self):
        rc, out = self.gen_stubs("--db", str(self.db), "--no-fill-pending")
        self.assertEqual(rc, 0, out)
        self.assertIn('set NID for scePadInit -> "AAAAAAAAAAA"', out)
        hand = (self.root / "libs" / "libScePad" / "src" / "libScePad.cpp").read_text()
        self.assertIn("PS4_NID_PENDING", hand)

    def test_reads_dynlib_xml_and_folds_libraries_into_modules(self):
        kernel = self.root / "libs" / "libkernel"
        (kernel / "src").mkdir(parents=True)
        (kernel / "include" / "ps4").mkdir(parents=True)
        (kernel / "CMakeLists.txt").write_text("ps4_add_library(libkernel)\n")
        (kernel / "include" / "ps4" / "libkernel.h").write_text("#pragma once\n")
        (kernel / "src" / "libkernel.cpp").write_text("// nothing hand-written yet\n")
        xml = self.root / "dynlib.xml"
        xml.write_text(textwrap.dedent(
            """\
            <?xml version="1.0"?>
            <DynlibDatabase>
              <!-- comment -->
              <Entry obf="AAAAAAAAAAA" lib="libScePad" sym="scePadInit"/>
              <Entry obf="KKKKKKKKKKKextra" lib="libkernel" sym="sceKernelFoo"/>
              <Entry obf="PPPPPPPPPPP" lib="libScePosix" sym="pthread_self"/>
            </DynlibDatabase>
            """))
        rc, out = self.gen_stubs("--db", str(xml))
        self.assertEqual(rc, 0, out)
        debt = (self.root / "docs" / "debt" / "libkernel.md").read_text(encoding="utf-8")
        self.assertIn("`sceKernelFoo` `KKKKKKKKKKK`", debt)  # NID truncated to 11 chars
        self.assertIn("`pthread_self` `PPPPPPPPPPP`", debt)  # libScePosix -> libkernel
        gen = (kernel / "src" / "libkernel_stubs.gen.cpp").read_text()
        self.assertIn("PS4_SYSV_ABI ps4_pthread_self()", gen)
        self.assertIn('"AAAAAAAAAAA", "scePadInit"', (self.root / "libs" / "libScePad" / "src" /
                                                      "libScePad.cpp").read_text())

    def test_reads_ps4libdoc_directory(self):
        doc = self.root / "ps4libdoc" / "fw"
        doc.mkdir(parents=True)
        (doc / "libScePad.sprx.json").write_text(json.dumps({
            "modules": [{
                "name": "libScePad",
                "libraries": [
                    {"name": "libScePad", "is_export": True, "symbols": [
                        {"id": 1, "encoded_id": "AAAAAAAAAAA", "hex_id": "x", "name": "scePadInit"},
                        {"id": 2, "encoded_id": "QQQQQQQQQQQ", "hex_id": "y", "name": None},
                    ]},
                    {"name": "libkernel", "is_export": False, "symbols": [
                        {"encoded_id": "ZZZZZZZZZZZ", "name": "imported_not_exported"},
                    ]},
                ],
            }]
        }))
        rc, out = self.gen_stubs("--db", str(self.root / "ps4libdoc"))
        self.assertEqual(rc, 0, out)
        debt = self.debt.read_text(encoding="utf-8")
        self.assertIn("`nid_QQQQQQQQQQQ` `QQQQQQQQQQQ`", debt)  # nameless NID
        self.assertNotIn("ZZZZZZZZZZZ", debt)  # imports are not exports of the module
        self.assertIn("ps4_nid_QQQQQQQQQQQ", self.gen.read_text())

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

    def test_data_exports_count_as_implemented_and_need_tests(self):
        impl = self.root / "libs" / "libScePad" / "src" / "data.cpp"
        impl.write_text(
            'extern "C" { PS4_API uint64_t ps4_padTable = 7;\n'
            'PS4_REGISTER_DATA("BBBBBBBBBBB", "scePadOpen", ps4_padTable); }\n'
        )
        rc, out = self.gen_stubs("--db", str(self.db))
        self.assertEqual(rc, 0, out)
        self.assertNotIn("scePadOpen", self.gen.read_text())  # no function stub for data
        self.assertIn("- [x] `scePadOpen` `BBBBBBBBBBB`", self.debt.read_text(encoding="utf-8"))
        rc, out = self.check()
        self.assertEqual(rc, 1)
        self.assertIn("data export scePadOpen has no unit test", out)
        (self.root / "tests" / "test_libScePad.cpp").write_text("// scePadOpen table\n")
        rc, out = self.check()
        self.assertEqual(rc, 0, out)
        # A registered name that is not an exported object is rejected.
        impl.write_text('static uint64_t ps4_padTable = 7;\n'
                        'PS4_REGISTER_DATA("BBBBBBBBBBB", "scePadOpen", ps4_padTable);\n')
        rc, out = self.check()
        self.assertEqual(rc, 1)
        self.assertIn("must be defined as a PS4_API object", out)

    def test_internal_helper_sources_need_no_registrations(self):
        lib = self.root / "libs" / "libScePad" / "src"
        (lib / "helper.cpp").write_text("// internal helper\nint helper_add(int a, int b) { return a + b; }\n")
        self.gen_stubs("--normalize")
        rc, out = self.check()
        self.assertEqual(rc, 0, out)
        (lib / "entry.cpp").write_text(
            'extern "C" PS4_API int PS4_SYSV_ABI scePadFoo() { return ps4::guest_call<&x>("f"); }\n')
        rc, out = self.check()
        self.assertEqual(rc, 1)
        self.assertIn("entry.cpp: neither PS4_UNIMPLEMENTED stubs nor PS4_REGISTER_NID/DATA", out)

    def test_runtime_hooks_need_no_registration_but_must_use_guest_call(self):
        self.gen_stubs("--normalize")
        src = self.root / "libs" / "libScePad" / "src" / "libScePad.cpp"
        hook = ('extern "C" PS4_API int64_t PS4_SYSV_ABI ps4_unresolved_import(const char* w) '
                '{ return ps4::guest_call<&unresolved_import>("ps4_unresolved_import", w); }\n')
        src.write_text(HANDWRITTEN + hook)
        rc, out = self.check()
        self.assertEqual(rc, 0, out)
        # Any other exported System V function still needs a registration ...
        src.write_text(HANDWRITTEN + hook.replace("ps4_unresolved_import(", "ps4_other_hook("))
        rc, out = self.check()
        self.assertEqual(rc, 1)
        self.assertIn("guest entry point ps4_other_hook is not registered", out)
        # ... and the hook itself must still forward through guest_call.
        src.write_text(HANDWRITTEN + 'extern "C" PS4_API int64_t PS4_SYSV_ABI '
                       'ps4_unresolved_import(const char* w) { return helper(w); }\n')
        rc, out = self.check()
        self.assertEqual(rc, 1)
        self.assertIn("guest entry point ps4_unresolved_import must forward via ps4::guest_call", out)

    def test_debt_format_errors_are_reported(self):
        self.gen_stubs("--db", str(self.db))
        with self.debt.open("a", encoding="utf-8") as fh:
            fh.write("- [?] `broken` line\n")
        rc, out = self.check()
        self.assertEqual(rc, 1)
        self.assertIn("malformed checklist line", out)


def synthetic_self(props_extra: int = 0) -> tuple[bytes, bytes]:
    """A SELF holding one PT_LOAD segment (b"CODE" at p_offset 0x100), and the expected ELF."""
    phdr = struct.pack("<IIQQQQQQ", 1, 5, 0x100, 0, 0, 4, 4, 0x10)
    ehdr = bytearray(64)
    ehdr[:4] = b"ELF"
    struct.pack_into("<Q", ehdr, 0x20, 64)       # e_phoff
    struct.pack_into("<HH", ehdr, 0x36, 56, 1)   # e_phentsize, e_phnum
    elf_headers = bytes(ehdr) + phdr
    seg_off = 0x20 + 2 * 32 + len(elf_headers)
    header = bytearray(0x20)
    header[:4] = b"O="
    struct.pack_into("<H", header, 0x18, 2)
    seg_table = struct.pack("<QQQQ", 0x4, 0, 0, 0)  # signature-style entry: no program header
    seg_table += struct.pack("<QQQQ", (0 << 20) | (1 << 11) | props_extra, seg_off, 4, 4)
    self_bytes = bytes(header) + seg_table + elf_headers + b"CODE"
    expected = elf_headers + bytes(0x100 - len(elf_headers)) + b"CODE"
    return self_bytes, expected


class SelfToElfTest(unittest.TestCase):
    def test_unwraps_plain_text_segments(self):
        data, expected = synthetic_self()
        self.assertEqual(self_to_elf.self_to_elf(data), expected)

    def test_refuses_encrypted_segments_and_non_self_input(self):
        data, _ = synthetic_self(props_extra=self_to_elf.SEG_ENCRYPTED)
        with self.assertRaisesRegex(self_to_elf.SelfError, "encrypted"):
            self_to_elf.self_to_elf(data)
        with self.assertRaisesRegex(self_to_elf.SelfError, "not a SELF"):
            self_to_elf.self_to_elf(b"ELF" + bytes(60))
        with self.assertRaises(self_to_elf.SelfError):
            self_to_elf.self_to_elf(data[:0x30])  # truncated




class NidTest(unittest.TestCase):
    def test_known_nids(self):
        self.assertEqual(nid_tool.nid("sceKernelUsleep"), "1jfXLRVzisc")
        self.assertEqual(nid_tool.nid("__tls_get_addr"), "vNe1w4diLCs")
        self.assertEqual(nid_tool.nid("_sceKernelRtldSetApplicationHeapAPI"), "p5EcQeEeJAE")

    def test_check_mode(self):
        rc, out = run_quiet(nid_tool.main, ["--check", "959qrazPIrg", "sceKernelGetProc", "sceKernelGetProcParam"])
        self.assertEqual(rc, 0)
        self.assertIn("959qrazPIrg = sceKernelGetProcParam", out)
        rc, _ = run_quiet(nid_tool.main, ["--check", "959qrazPIrg", "nope"])
        self.assertEqual(rc, 1)


class TitleProgressTest(unittest.TestCase):
    EBOOT_DUMP = textwrap.dedent("""\
        Imported libraries:
          [1] libkernel v1

        libkernel/libkernel (2 NIDs)
          AAAAAAAAAAA  func relocs=1
          BBBBBBBBBBB  func relocs=2

        libkernel/libScePosix (1 NIDs)
          CCCCCCCCCCC  func relocs=1

        libc/libc (1 NIDs)
          DDDDDDDDDDD  func relocs=1

        libSceFoo/libSceFoo (1 NIDs)
          EEEEEEEEEEE  func relocs=1

        4 unique NIDs, 5 import relocations

        Module: ne_ship v1.1
        """)
    LIBC_DUMP = textwrap.dedent("""\
        libkernel/libkernel (1 NIDs)
          AAAAAAAAAAA  func relocs=1

        Module: libc v1.1
        """)

    def _root(self, tmp: str) -> Path:
        root = Path(tmp)
        (root / "docs" / "debt").mkdir(parents=True)
        (root / "docs" / "debt" / "libkernel.md").write_text(
            "# libkernel\n\n- [x] `a` `AAAAAAAAAAA`\n- [ ] `b` `BBBBBBBBBBB`\n- [x] `c` `CCCCCCCCCCC`\n",
            encoding="utf-8")
        return root

    def test_parse_dump(self):
        own, imports = title_progress.parse_dump(self.EBOOT_DUMP)
        self.assertEqual(own, "ne_ship")
        self.assertIn(("libkernel", "libScePosix", "CCCCCCCCCCC"), imports)
        self.assertEqual(len(imports), 5)

    def test_measure_counts_implemented_relinked_and_missing(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = self._root(tmp)
            m = title_progress.measure(root, [self.EBOOT_DUMP], [self.LIBC_DUMP])
            self.assertEqual(m["bundled"], ["libc"])
            self.assertEqual(m["relinked"], 1)  # DDDD binds to the bundled libc
            self.assertEqual(m["libraries"]["libkernel"], [2, 3])  # A (shared, counted once) and C done
            self.assertEqual(m["libraries"]["libSceFoo"], [0, 1])

    def test_render_and_readme_section(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = self._root(tmp)
            data = {"milestones": [{"name": "Boot", "weight": 30, "percent": 100, "status": "done"},
                                   {"name": "Menu", "weight": 70, "percent": 50, "status": "in progress"}]}
            data["measured"] = title_progress.measure(root, [self.EBOOT_DUMP], [self.LIBC_DUMP])
            data["measured"].update(date="2026-01-01", stopped_at="libSceFoo::nid_EEEEEEEEEEE")
            title_progress.save(root, data)
            (root / "README.md").write_text(
                f"intro\n{title_progress.BEGIN}\nold\n{title_progress.END}\nrest\n", encoding="utf-8")
            current, fresh = title_progress.readme_texts(root)
            self.assertNotEqual(current, fresh)
            self.assertIn("| **Overall** | **100** | | `", fresh)
            self.assertIn("65.0%", fresh)  # 30 + 70 * 50%
            self.assertIn("stops at `libSceFoo::nid_EEEEEEEEEEE`", fresh)
            self.assertIn("libSceFoo (no library yet) | 0 / 1", fresh)
            self.assertIn("[libkernel](docs/debt/libkernel.md) | 2 / 3", fresh)
            self.assertIn("| **All imports** | **3 / 5** |", fresh)
            self.assertTrue(fresh.endswith("rest\n"))
            self.assertEqual(title_progress.main(["render", "--root", str(root)]), 0)
            current, fresh = title_progress.readme_texts(root)
            self.assertEqual(current, fresh)  # rendered in place: no longer stale

class Atrac9TablesTest(unittest.TestCase):
    def test_generated_tables_match_the_spec(self):
        # libs/libSceAjm/src/atrac9_tables.gen.cpp must be regenerated whenever the spec changes.
        self.assertEqual(atrac9_tables.main(["--check"]), 0)

    def test_every_codebook_is_parsed(self):
        t = atrac9_tables.parse(atrac9_tables.SPEC.read_text(encoding="utf-8"))
        self.assertEqual(len(t["books"]), 52)
        self.assertEqual(len(t["T3_coarse"]), 16)
        self.assertEqual([len(r) for r in t["T4"]], [32, 32, 16, 8, 8])


class GcnOpcodesTest(unittest.TestCase):
    def test_generated_table_matches_the_csv(self):
        # libs/libSceGnmDriver/src/gcn_opcodes.gen.cpp must be regenerated whenever the CSV changes.
        self.assertEqual(gcn_opcodes.main(["--check"]), 0)

    def test_every_format_has_opcodes(self):
        rows = gcn_opcodes.parse(gcn_opcodes.CSV.read_text(encoding="utf-8"))
        formats = {f for f, _, _ in rows}
        self.assertEqual(formats, set(gcn_opcodes.FORMATS) - {"EXP"})
        self.assertIn(("SOPP", 1, "S_ENDPGM"), rows)
        self.assertEqual(len([r for r in rows if r[0] == "VOPC"]), 196)

    def test_duplicates_are_rejected(self):
        with self.assertRaises(ValueError):
            gcn_opcodes.parse("format,opcode,name\nSOP2,0,S_ADD_U32\nSOP2,0,S_SUB_U32\n")


class PsarcTest(unittest.TestCase):
    def test_reads_a_synthetic_archive(self):
        import zlib
        block = 0x10000
        manifest = b"/sound/a.wem\n/b.bin"
        file_a = bytes(range(256)) * 600  # 153600 bytes: 3 blocks
        file_b = b"stored"
        blobs, sizes, entries = [], [], []
        def add(data: bytes, compress: bool) -> None:
            first = len(sizes)
            offset = sum(len(b) for b in blobs)
            for k in range(0, len(data), block):
                chunk = data[k:k + block]
                z = zlib.compress(chunk) if compress else chunk
                blobs.append(z)
                sizes.append(len(z))
            entries.append((first, len(data), offset))
        add(manifest, True)
        add(file_a, True)
        add(file_b, False)
        count, entry_size = len(entries), 30
        toc_len = 32 + count * entry_size + 2 * len(sizes)
        data_start = toc_len
        out = bytearray(struct.pack(">4sI4sIIIII", b"PSAR", 0x10004, b"zlib", toc_len, entry_size, count, block, 0))
        for first, size, offset in entries:
            out += bytes(16) + struct.pack(">I", first) + size.to_bytes(5, "big") + (data_start + offset).to_bytes(5, "big")
        for z in sizes:
            out += z.to_bytes(2, "big")
        for b in blobs:
            out += b
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "t.psarc"
            path.write_bytes(bytes(out))
            a = psarc.Psarc(path)
            self.assertEqual(a.names[1:], ["/sound/a.wem", "/b.bin"])
            self.assertEqual(a.read(1), file_a)
            self.assertEqual(a.read(2), file_b)
            a.f.close()
            rc, _ = run_quiet(psarc.main, ["extract", str(path), str(Path(tmp) / "out"), "--match", ".wem"])
            self.assertEqual(rc, 0)
            self.assertEqual((Path(tmp) / "out" / "sound" / "a.wem").read_bytes(), file_a)


if __name__ == "__main__":
    unittest.main()
