#!/usr/bin/env python3
"""Reads an NRO's name, author, version and icon back from the file, and fails if they are
not what the port ships with.

    python tools/check_nro.py build/demonsouls.nro
    python tools/check_nro.py build/demonsouls_game.nro --elf build/demonsouls_game.elf

With the ELF, also that crt0 reaches the exception entry with its own branch: past 128 MB the linker puts a veneer in
between, which overwrites x16 in every thread whose fault was answered (src/platform/nx_guest_fault.s).
"""

import argparse
import pathlib
import struct
import sys

EXPECTED_NAME = "Demon's Souls"
EXPECTED_AUTHOR = "Liartes, Soulbrandt"
ICON_SIZE = (256, 256)


def jpeg_size(data):
    """Returns (width, height) from a JPEG's frame header, or None."""
    if data[:2] != b"\xff\xd8":
        return None
    offset = 2
    while offset + 9 < len(data):
        if data[offset] != 0xFF:
            return None
        marker = data[offset + 1]
        length = struct.unpack(">H", data[offset + 2:offset + 4])[0]
        if marker in (0xC0, 0xC1, 0xC2):
            height, width = struct.unpack(">HH", data[offset + 5:offset + 9])
            return width, height
        offset += 2 + length
    return None


def exception_entry_problems(path):
    """Reads the ELF's symbol table: no veneer, _start at 0, the entry within a branch's reach of it."""
    with path.open("rb") as f:
        header = f.read(64)
        if header[:5] != b"\x7fELF\x02":
            return ["%s is not a 64-bit ELF" % path]
        shoff = struct.unpack_from("<Q", header, 40)[0]
        shentsize, shnum = struct.unpack_from("<HH", header, 58)
        f.seek(shoff)
        table = f.read(shentsize * shnum)
        sections = [struct.unpack_from("<IIQQQQIIQQ", table, i * shentsize) for i in range(shnum)]
        found = {}
        veneer = False
        for section in sections:
            if section[1] != 2:     # SHT_SYMTAB
                continue
            f.seek(sections[section[6]][4])
            names = f.read(sections[section[6]][5])
            f.seek(section[4])
            symbols = f.read(section[5])
            veneer = names.find(b"__libnx_exception_entry_veneer\0") >= 0
            for wanted in (b"_start", b"__libnx_exception_entry"):
                offsets = set()
                at = names.find(wanted + b"\0")
                while at >= 0:      # the string may be another name's tail: st_name points at its start
                    offsets.add(at)
                    at = names.find(wanted + b"\0", at + 1)
                for name, _, _, shndx, value, _ in struct.iter_unpack("<IBBHQQ", symbols):
                    if name in offsets and shndx:
                        found[wanted.decode()] = value
    print("%s: _start at %s, the exception entry at %s%s" % (
        path.name, *(("%#x" % found[n]) if n in found else "?" for n in ("_start", "__libnx_exception_entry")),
        ", behind a veneer" if veneer else ""))
    problems = []
    if veneer:
        problems.append("a veneer stands in front of __libnx_exception_entry: x16 is lost at every fault answered")
    if found.get("_start") != 0:
        problems.append("_start is not at 0")
    if not 0 < found.get("__libnx_exception_entry", -1) < 128 << 20:
        problems.append("__libnx_exception_entry is missing or past 128 MB")
    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("nro", type=pathlib.Path)
    parser.add_argument("--elf", type=pathlib.Path, help="its ELF, for the exception entry's place")
    args = parser.parse_args()

    data = args.nro.read_bytes()
    if data[0x10:0x14] != b"NRO0":
        raise SystemExit("%s is not an NRO" % args.nro)
    assets = struct.unpack("<I", data[0x18:0x1C])[0]
    if data[assets:assets + 4] != b"ASET":
        raise SystemExit("the NRO has no icon or NACP")
    icon_offset, icon_size, nacp_offset, nacp_size = struct.unpack("<QQQQ", data[assets + 8:assets + 40])
    icon = data[assets + icon_offset:assets + icon_offset + icon_size]
    nacp = data[assets + nacp_offset:assets + nacp_offset + nacp_size]

    name = nacp[0:0x200].split(b"\0")[0].decode("utf-8")
    author = nacp[0x200:0x300].split(b"\0")[0].decode("utf-8")
    version = nacp[0x3060:0x3070].split(b"\0")[0].decode("utf-8")
    size = jpeg_size(icon)
    print("%s: %s, by %s, version %s, icon %s, %.1f MB" % (
        args.nro.name, name, author, version, "%dx%d JPEG" % size if size else "not a JPEG", len(data) / 1e6))

    problems = []
    if name != EXPECTED_NAME:
        problems.append("the name is %r, not %r" % (name, EXPECTED_NAME))
    if not author.startswith(EXPECTED_AUTHOR):      # (the game's NRO adds Soulbrandt)
        problems.append("the author is %r, not %r" % (author, EXPECTED_AUTHOR))
    if size != ICON_SIZE:
        problems.append("the icon is not a %dx%d JPEG" % ICON_SIZE)
    if args.elf:
        problems += exception_entry_problems(args.elf)
    for problem in problems:
        print("ERROR: " + problem)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
