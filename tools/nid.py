#!/usr/bin/env python3
"""Compute PS4 NIDs from symbol names, to name NIDs missing from the reference database.

A NID is derived from the symbol name alone: SHA-1 over the name followed by a fixed
16-byte suffix; the first 8 digest bytes, read as a little-endian 64-bit number, are
written as 11 characters of 6 bits each (big-endian, the last character holds the low
4 bits shifted left by 2) in the alphabet A-Z a-z 0-9 + -.

    python tools/nid.py sceKernelUsleep                 -> 1jfXLRVzisc
    python tools/nid.py --check p5EcQeEeJAE name1 name2 -> which candidate matches
    python tools/nid.py --check=-RJWNMK3fC8 name1 ...   (NIDs starting with '-' need '=')

Verified names that the NID database lacks go into docs/nids_extra.csv (module,nid,name),
which tools/gen_stubs.py reads alongside the database.
"""

from __future__ import annotations

import argparse
import hashlib
import struct
import sys

NID_SUFFIX = bytes.fromhex("518D64A635DED8C1E6B039B1C3E55230")
ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-"


def nid(name: str) -> str:
    digest = hashlib.sha1(name.encode("utf-8") + NID_SUFFIX).digest()
    (value,) = struct.unpack("<Q", digest[:8])
    bits = value << 2  # 66 bits: 11 groups of 6
    return "".join(ALPHABET[(bits >> (60 - 6 * i)) & 0x3F] for i in range(11))


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--check", metavar="NID", help="report which of the names hash to this NID")
    ap.add_argument("names", nargs="+")
    args = ap.parse_args(argv)
    if args.check:
        hits = [n for n in args.names if nid(n) == args.check]
        for n in hits:
            print(f"{args.check} = {n}")
        if not hits:
            print(f"{args.check}: no candidate matches", file=sys.stderr)
        return 0 if hits else 1
    for n in args.names:
        print(f"{nid(n)}  {n}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
