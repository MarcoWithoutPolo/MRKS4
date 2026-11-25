#!/usr/bin/env python3
"""List or extract the files of a PSARC archive (PlayStation archive, version 1.x).

    python tools/psarc.py list <archive.psarc>
    python tools/psarc.py extract <archive.psarc> <out_dir> [--match SUFFIX]

For local checks against a title's own data (for example its ATRAC9 audio, decoded with
build/bin/ps4rl_at9_wav). Extract into a build or scratch folder, never into the repository.

Format: a 32-byte big-endian header (magic "PSAR", version, compression "zlib", table-of-
contents length, entry size, entry count, block size, flags); then one entry per file (16-byte
digest, first block index, 40-bit size, 40-bit offset); then the compressed size of every block
(0 = a full, uncompressed block). Entry 0 is the manifest: the other entries' names, one per
line. A block is zlib data when it starts with a zlib header, otherwise stored.
"""
from __future__ import annotations

import argparse
import struct
import sys
import zlib
from pathlib import Path


class Psarc:
    def __init__(self, path: Path):
        self.f = path.open("rb")
        head = self.f.read(32)
        magic, version, comp, toc_len, self.entry_size, count, self.block, _flags = struct.unpack(">4sI4sIIIII", head)
        if magic != b"PSAR":
            raise SystemExit(f"psarc: {path} is not a PSARC archive")
        if comp != b"zlib":
            raise SystemExit(f"psarc: compression {comp!r} is not supported")
        toc = self.f.read(toc_len - 32)
        self.entries = []
        for i in range(count):
            e = toc[i * self.entry_size:(i + 1) * self.entry_size]
            first = struct.unpack(">I", e[16:20])[0]
            size = int.from_bytes(e[20:25], "big")
            offset = int.from_bytes(e[25:30], "big")
            self.entries.append((first, size, offset))
        width = 2 if self.block <= 0x10000 else 3 if self.block <= 0x1000000 else 4
        table = toc[count * self.entry_size:]
        self.blocks = [int.from_bytes(table[i:i + width], "big") for i in range(0, len(table) - width + 1, width)]
        manifest = self.read(0).decode("utf-8", "replace")
        self.names = ["<manifest>"] + [n for n in manifest.replace("\r", "").split("\n") if n]

    def read(self, index: int) -> bytes:
        first, size, offset = self.entries[index]
        out = bytearray()
        block = first
        self.f.seek(offset)
        while len(out) < size:
            zsize = self.blocks[block]
            raw = self.f.read(zsize if zsize else self.block)
            if zsize and raw[:1] == b"\x78":
                try:
                    raw = zlib.decompress(raw)
                except zlib.error:
                    pass  # stored data that happens to start with 0x78
            out += raw
            block += 1
        return bytes(out[:size])


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=["list", "extract"])
    ap.add_argument("archive", type=Path)
    ap.add_argument("out_dir", type=Path, nargs="?")
    ap.add_argument("--match", default="", help="extract only names ending with this suffix")
    args = ap.parse_args(argv)
    a = Psarc(args.archive)
    for i in range(1, len(a.entries)):
        name = a.names[i] if i < len(a.names) else f"entry_{i}"
        if args.command == "list":
            print(f"{a.entries[i][1]:>12}  {name}")
        elif name.lower().endswith(args.match.lower()):
            if args.out_dir is None:
                ap.error("extract needs an output folder")
            dest = args.out_dir / name.lstrip("/")
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(a.read(i))
            print(dest)
    return 0


if __name__ == "__main__":
    sys.exit(main())
