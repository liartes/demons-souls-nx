#!/usr/bin/env python3
"""The packed NRO's pack (src/pack/nx_pack.h), and back.

    python tools/pack_nro.py PLAIN.nro PACK.bin [--level 19]       what src/pack/nx_pack_start.s takes in
    python tools/pack_nro.py --unpack PACKED.nro PROGRAM.bin       the program in a packed NRO, byte for byte
    python tools/pack_nro.py --compare PACKED.nro PLAIN.nro        fails if they do not hold the same program

Needs the zstd program. What is written is unpacked again and compared first.
"""
import argparse
import array
import pathlib
import re
import struct
import subprocess
import sys

MAGIC, VERSION, HEAD = b"DSNXPACK", 1, struct.Struct("<8sIIIIQ")


def nro_sizes(data):
    """(the program's bytes, its code's, its .bss)"""
    if data[0x10:0x14] != b"NRO0":
        sys.exit("not an NRO")
    size, = struct.unpack_from("<I", data, 0x18)
    text_at, text = struct.unpack_from("<II", data, 0x20)
    bss, = struct.unpack_from("<I", data, 0x38)
    if text_at or text % 4096 or size > len(data):
        sys.exit("an NRO of another shape")
    return size, text, bss


def places(program, text, sign):
    """The distances of the code's bl and adrp to places in the program (sign 1), or back (-1): nx_pack_main.c."""
    code = array.array("I", program[:text])
    if code.itemsize != 4 or sys.byteorder != "little":
        sys.exit("this Python has no little-endian 32-bit array")
    top = program[3:text:4]
    for m in re.finditer(rb"[\x94-\x97]", top):
        i = m.start()
        code[i] = 0x94000000 | (code[i] + sign * i) & 0x3FFFFFF
    for m in re.finditer(rb"[\x90\xb0\xd0\xf0]", top):
        i = m.start()
        w = code[i]
        page = ((w >> 5 & 0x7FFFF) << 2 | w >> 29 & 3) + sign * (i >> 10) & 0x1FFFFF
        code[i] = w & 0x9F00001F | (page & 3) << 29 | page >> 2 << 5
    return code.tobytes() + program[text:]


def zstd(args, data):
    try:
        return subprocess.run(["zstd", "-q", "-c", *args], input=data, stdout=subprocess.PIPE, check=True).stdout
    except FileNotFoundError:
        sys.exit("no zstd program")


def unpacked(data):
    at = data.find(MAGIC + struct.pack("<I", VERSION))
    if at < 0:
        sys.exit("no pack in it")
    _, _, program, _, text, packed = HEAD.unpack_from(data, at)
    out = zstd(["-d", "--long=27"], data[at + HEAD.size:at + HEAD.size + packed])
    if len(out) != program:
        sys.exit("the pack is damaged")
    return places(out, text, -1)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("input", type=pathlib.Path)
    p.add_argument("output", type=pathlib.Path)
    p.add_argument("--level", type=int, default=19)
    p.add_argument("--threads", type=int, default=4)
    p.add_argument("--unpack", action="store_true")
    p.add_argument("--compare", action="store_true")
    a = p.parse_args()
    data = a.input.read_bytes()
    if a.unpack:
        a.output.write_bytes(unpacked(data))
        return
    if a.compare:
        plain = a.output.read_bytes()
        if unpacked(data) != plain[:nro_sizes(plain)[0]]:
            sys.exit("not the same program")
        print(f"the same program: {len(data) / 1e6:.1f} MB packed, {len(plain) / 1e6:.1f} plain")
        return
    size, text, bss = nro_sizes(data)
    program = data[:size]
    # (a file, not a pipe: the frame then says its size)
    raw = a.output.with_suffix(".tmp")
    raw.write_bytes(places(program, text, 1))
    try:
        frame = subprocess.run(["zstd", "-q", "-c", f"-{a.level}", "--long=27", f"-T{a.threads}", "--check", str(raw)],
                               stdout=subprocess.PIPE, check=True).stdout
    except FileNotFoundError:
        sys.exit("no zstd program")
    finally:
        raw.unlink()
    pack = HEAD.pack(MAGIC, VERSION, size, bss, text, len(frame)) + frame
    if unpacked(pack) != program:
        sys.exit("the pack does not give the program back")
    a.output.write_bytes(pack)
    print(f"packed: {size / 1e6:.1f} MB in {len(pack) / 1e6:.1f}")


main()
