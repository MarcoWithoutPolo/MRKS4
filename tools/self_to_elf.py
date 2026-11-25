#!/usr/bin/env python3
"""Unwrap a PS4 SELF container whose segments are stored in plain text into an ELF file.

ps4-relinker only accepts plain ELF input. A dumped eboot.bin / *.prx is often still a SELF
container (magic 4F 15 3D 1D) holding already-decrypted segments. This tool rebuilds the ELF:
the embedded ELF header + program headers go to offset 0, and every SELF segment that maps to
a program header (block flag set) is copied to that header's p_offset.

It refuses encrypted or compressed segments: those need keys, which this project never uses.

SELF layout used (little endian):
    0x00  u32 magic 0x1D3D154F, u8 version, u8 mode, u8 endian, u8 attributes
    0x08  u32 key type, u16 header size, u16 metadata size
    0x10  u64 file size
    0x18  u16 segment count, u16 flags, u32 reserved
    0x20  segment table, 32 bytes each: u64 properties, u64 offset, u64 file size, u64 mem size
          properties: bit 1 encrypted, bit 3 compressed, bit 11 maps to a program header,
                      bits 20.. program header index
    then  the ELF header (64 bytes) and its program headers

Usage:
    python tools/self_to_elf.py games/<title>/uroot/eboot.bin games/<title>/eboot.elf
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

SELF_MAGIC = b"\x4f\x15\x3d\x1d"
ELF_MAGIC = b"\x7fELF"
SEG_ENCRYPTED = 1 << 1
SEG_COMPRESSED = 1 << 3
SEG_HAS_PHDR = 1 << 11


class SelfError(Exception):
    pass


def _unpack(fmt: str, data: bytes, offset: int, what: str):
    size = struct.calcsize(fmt)
    if offset < 0 or offset + size > len(data):
        raise SelfError(f"truncated input reading {what} at {offset:#x}")
    return struct.unpack_from(fmt, data, offset)


def self_to_elf(data: bytes) -> bytes:
    if data[:4] != SELF_MAGIC:
        raise SelfError("not a SELF container (magic 4F 15 3D 1D expected)")
    (count,) = _unpack("<H", data, 0x18, "segment count")
    elf = 0x20 + 32 * count
    if data[elf:elf + 4] != ELF_MAGIC:
        raise SelfError(f"no ELF header after the segment table (at {elf:#x})")
    (phoff,) = _unpack("<Q", data, elf + 0x20, "e_phoff")
    phentsize, phnum = _unpack("<HH", data, elf + 0x36, "e_phentsize/e_phnum")
    if phentsize != 56:
        raise SelfError(f"unexpected e_phentsize {phentsize}")
    phdrs = [_unpack("<IIQQQQQQ", data, elf + phoff + 56 * i, f"program header {i}") for i in range(phnum)]

    headers_end = phoff + 56 * phnum
    size = max([headers_end] + [ph[2] + ph[5] for ph in phdrs])
    if size > 1 << 32:
        raise SelfError("program headers describe an implausibly large file")
    out = bytearray(size)
    out[:headers_end] = data[elf:elf + headers_end]

    copied = set()
    for i in range(count):
        props, off, filesz, _memsz = _unpack("<QQQQ", data, 0x20 + 32 * i, f"segment {i}")
        if not props & SEG_HAS_PHDR:
            continue
        if props & (SEG_ENCRYPTED | SEG_COMPRESSED):
            raise SelfError(f"segment {i} is encrypted or compressed; only plain-text SELFs are supported")
        idx = props >> 20
        if idx >= phnum:
            raise SelfError(f"segment {i} refers to missing program header {idx}")
        p_offset, p_filesz = phdrs[idx][2], phdrs[idx][5]
        if filesz != p_filesz:
            raise SelfError(f"segment {i}: size {filesz:#x} != p_filesz {p_filesz:#x} of header {idx}")
        if off + filesz > len(data):
            raise SelfError(f"segment {i} runs past the end of the input")
        out[p_offset:p_offset + filesz] = data[off:off + filesz]
        copied.add(idx)
    if not copied:
        raise SelfError("no segment maps to a program header")
    return bytes(out)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("input", type=Path, help="SELF file (eboot.bin, *.prx, *.sprx)")
    ap.add_argument("output", type=Path, help="ELF file to write")
    args = ap.parse_args(argv)
    try:
        elf = self_to_elf(args.input.read_bytes())
    except (OSError, SelfError) as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    args.output.write_bytes(elf)
    print(f"wrote {args.output} ({len(elf)} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
