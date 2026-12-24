"""Mods that change the program by shipping it whole or as a difference (docs/184 stage 5d).

Some PS3 mods replace the game's program: a patched EBOOT.BIN, or an xdelta (VCDIFF, RFC 3284) or bsdiff file
that makes one from the disc's. The PC version runs its own lift of the program, so such a file can't be used as
it is. Setup turns it into patch rows: the program the mod makes is compared with the player's own decrypted
program (<data>/inputs/PS3_GAME/USRDIR/EBOOT.elf), and each changed 4-byte word becomes a row of an RPCS3 patch
file (format 1.2) under the program's hash, written beside the mod's file as soulbrandt_eboot_patch.yml. The Mods
window then finds it like any mod's patch file:
  - rows in the program's data are applied when the game starts (ps3recomp runtime/patch/ppu_patch.cpp);
  - rows in its code need the program lifted again (stage 5b), and are kept in a patch of their own;
  - rows over the port's own heap-size sites (port/insn_hooks.txt des_heap_size, des_coreres_size) that only
    change a `lis` immediate are left out: the port sizes those heaps itself when mods are on.

The difference's source is the player's disc EBOOT.BIN or the decrypted program; VCDIFF's window checksums (or,
for bsdiff, a result that reads as this game's program) pick it. A patched program can be a plain ELF or a
fake-signed SELF (its segments plain, perhaps zlib-compressed); an encrypted SELF is decrypted by the
player's RPCS3, as setup's RPCS3 route decrypts the game's (rpcs3.Unlock), or refused by name without one. Nothing
here holds a key or writes the game's bytes anywhere but the rows, which are the mod's own changes.

Standard library only (docs/184: setup has no dependencies).

  python -m des_setup eboot-mods [MOD_FOLDER_OR_FILE]... [--data DIR] [--mods DIR] [--game DIR]
"""
import bz2
import hashlib
import re
import struct
import zlib
from pathlib import Path

OUT_NAME = "soulbrandt_eboot_patch.yml"         # at the top of the mod's folder (the host: mods.hpp kEbootPatch)
PROBLEM_NAME = "soulbrandt_eboot_problem.txt"   # why not, beside it (kEbootProblem); both start with the made-from line
# The files this reads: a whole program, or a difference (by name; the content decides which kind)
PROGRAM_NAMES = ("eboot.bin", "eboot.elf", "eboot.self")
DIFF_SUFFIXES = (".xdelta", ".xdelta3", ".vcdiff", ".bsdiff", ".bsdiff4", ".bsdiff40", ".bsdiff43")
MAX_WORDS = 65536          # more changed words than this: not a mod of this program (another version, or rebuilt)
US = "BLUS30443"           # the disc whose addresses port/insn_hooks.txt is written with
COVERED_HOOKS = {
    "des_heap_size": "a heap's size, which the port makes bigger itself when mods are on",
    "des_coreres_size": "CORERES's size, which the port makes bigger itself when mods are on",
}


class Problem(Exception):
    """Why a mod's file can't become patch rows, in words for the player."""


def is_candidate(name: str) -> bool:
    low = name.lower()
    return low in PROGRAM_NAMES or low.endswith(DIFF_SUFFIXES)


# ---- VCDIFF (xdelta3) -------------------------------------------------------------------------------------------

NOOP, ADD, RUN, COPY = 0, 1, 2, 3


def _code_table():
    t = [(RUN, 0, 0, NOOP, 0, 0)]
    t += [(ADD, i, 0, NOOP, 0, 0) for i in range(18)]
    for mode in range(9):
        t.append((COPY, 0, mode, NOOP, 0, 0))
        t += [(COPY, size, mode, NOOP, 0, 0) for size in range(4, 19)]
    for mode in range(6):
        t += [(ADD, a, 0, COPY, c, mode) for a in range(1, 5) for c in (4, 5, 6)]
    for mode in range(6, 9):
        t += [(ADD, a, 0, COPY, 4, mode) for a in range(1, 5)]
    t += [(COPY, 4, mode, ADD, 1, 0) for mode in range(9)]
    assert len(t) == 256
    return t


_CODES = _code_table()
VCDIFF_MAGIC = b"\xd6\xc3\xc4"


class _Bytes:
    def __init__(self, b):
        self.b, self.p = b, 0

    def byte(self):
        if self.p >= len(self.b):
            raise Problem("The xdelta file is cut short.")
        self.p += 1
        return self.b[self.p - 1]

    def varint(self):
        v = 0
        while True:
            c = self.byte()
            v = (v << 7) | (c & 0x7F)
            if not c & 0x80:
                return v

    def take(self, n):
        if self.p + n > len(self.b):
            raise Problem("The xdelta file is cut short.")
        self.p += n
        return self.b[self.p - n:self.p]

    def done(self):
        return self.p >= len(self.b)


class WrongSource(Problem):
    """The difference was made from another file than this one."""


class Encrypted(Problem):
    """An encrypted (retail-signed) program, and no RPCS3 to decrypt it with."""


class Decrypting(Problem):
    """RPCS3 is open, or could not decrypt the program: not the source's fault, so the next source isn't tried."""


# What a damaged or misnamed file raises in the readers below, before any of their own checks: a Problem too.
DAMAGED = (struct.error, ValueError, IndexError, OverflowError, MemoryError, EOFError, zlib.error)
MAX_PROGRAM = 256 << 20     # (a bsdiff's new size: this game's program is about 20 MB)


def vcdiff_apply(patch: bytes, source: bytes) -> bytes:
    """The target an xdelta3/VCDIFF patch makes from `source`. WrongSource when a window's Adler-32 (xdelta3's
    checksum) fails or the source is too short; Problem for what this reader doesn't take (secondary compression,
    a custom code table)."""
    r = _Bytes(patch)
    if r.take(3) != VCDIFF_MAGIC or r.byte() != 0:
        raise Problem("It isn't an xdelta (VCDIFF) file.")
    hdr = r.byte()
    if hdr & 0x01:
        raise Problem("The xdelta file is compressed a second time (xdelta3 -S), which setup doesn't read. "
                      "A version made with `xdelta3 -S none` works.")
    if hdr & 0x02:
        raise Problem("The xdelta file has its own code table, which setup doesn't read.")
    if hdr & ~0x07:
        raise Problem("The xdelta file has header flags setup doesn't know.")
    if hdr & 0x04:
        r.take(r.varint())
    out = bytearray()
    checked = 0
    while not r.done():
        win = r.byte()
        if win & ~0x07 or (win & 3) == 3:
            raise Problem("The xdelta file has a window setup doesn't know.")
        seg = b""
        if win & 3:
            seg_len, seg_pos = r.varint(), r.varint()
            if win & 1:
                if seg_pos + seg_len > len(source):
                    raise WrongSource("the source is shorter than the one the xdelta was made from")
                seg = source[seg_pos:seg_pos + seg_len]
            else:
                if seg_pos + seg_len > len(out):
                    raise Problem("The xdelta file is damaged (a window reads past its own output).")
                seg = bytes(out[seg_pos:seg_pos + seg_len])
        d = _Bytes(r.take(r.varint()))
        tgt_len = d.varint()
        if d.byte() != 0:
            raise Problem("The xdelta file compresses its sections (xdelta3 -S), which setup doesn't read.")
        data_len, inst_len, addr_len = d.varint(), d.varint(), d.varint()
        want = int.from_bytes(d.take(4), "big") if win & 4 else None
        data, inst, addr = _Bytes(d.take(data_len)), _Bytes(d.take(inst_len)), _Bytes(d.take(addr_len))
        tgt = bytearray()
        n = len(seg)
        near, nxt, same = [0] * 4, 0, [0] * 768
        while not inst.done():
            t1, s1, m1, t2, s2, m2 = _CODES[inst.byte()]
            for typ, size, mode in ((t1, s1, m1), (t2, s2, m2)):
                if typ == NOOP:
                    continue
                if size == 0:
                    size = inst.varint()
                if typ == ADD:
                    tgt += data.take(size)
                elif typ == RUN:
                    tgt += bytes([data.byte()]) * size
                else:
                    here = n + len(tgt)
                    if mode == 0:
                        a = addr.varint()
                    elif mode == 1:
                        a = here - addr.varint()
                    elif mode < 6:
                        a = near[mode - 2] + addr.varint()
                    else:
                        a = same[(mode - 6) * 256 + addr.byte()]
                    near[nxt] = a
                    nxt = (nxt + 1) % 4
                    same[a % 768] = a
                    if a < 0 or a >= here:
                        raise Problem("The xdelta file is damaged (a copy from outside its window).")
                    if a + size <= n:
                        tgt += seg[a:a + size]
                    elif a >= n and a - n + size <= len(tgt):
                        tgt += tgt[a - n:a - n + size]
                    else:                       # overlapping, or across the source and the target
                        for i in range(size):
                            p = a + i
                            tgt.append(seg[p] if p < n else tgt[p - n])
        if len(tgt) != tgt_len:
            raise Problem("The xdelta file is damaged (a window's size is wrong).")
        if want is not None:
            if zlib.adler32(tgt) & 0xFFFFFFFF != want:
                raise WrongSource("a window's checksum fails")
            checked += 1
        out += tgt
    return bytes(out)


# ---- bsdiff -----------------------------------------------------------------------------------------------------

def _off(b, at):
    v = int.from_bytes(b[at:at + 8], "little")
    return -(v & ~(1 << 63)) if v >> 63 else v


def _add_into(new: bytearray, at: int, diff: bytes, old: bytes, old_at: int):
    """new[at:at+len(diff)] = diff + old[old_at:...] bytewise, mod 256. A bsdiff's diff bytes are mostly zero, so
    the old bytes are copied whole and only the runs of non-zero diff bytes are added one by one."""
    n = len(diff)
    if old_at < 0 or old_at + n > len(old):
        raise WrongSource("the difference reads past the end of the source")
    new[at:at + n] = old[old_at:old_at + n]
    for m in re.finditer(rb"[^\x00]+", diff):
        for i in range(m.start(), m.end()):
            new[at + i] = (new[at + i] + diff[i]) & 0xFF


def bsdiff_apply(patch: bytes, source: bytes) -> bytes:
    """The file a bsdiff patch (BSDIFF40, or ENDSLEY/BSDIFF43) makes from `source`."""
    try:
        if patch[:8] == b"BSDIFF40":
            ctrl_len, diff_len, size = _off(patch, 8), _off(patch, 16), _off(patch, 24)
            if min(ctrl_len, diff_len, size) < 0 or 32 + ctrl_len + diff_len > len(patch):
                raise Problem("The bsdiff file is damaged.")
            ctrl = bz2.decompress(patch[32:32 + ctrl_len])
            diff = bz2.decompress(patch[32 + ctrl_len:32 + ctrl_len + diff_len])
            extra = bz2.decompress(patch[32 + ctrl_len + diff_len:])
            steps = [(_off(ctrl, i), _off(ctrl, i + 8), _off(ctrl, i + 16)) for i in range(0, len(ctrl) - 23, 24)]
            parts = None
        elif patch[:16] == b"ENDSLEY/BSDIFF43":
            size = _off(patch, 16)
            if size < 0:
                raise Problem("The bsdiff file is damaged.")
            parts = bz2.decompress(patch[24:])
            steps = None
        else:
            raise Problem("It isn't a bsdiff file.")
    except (OSError, ValueError, EOFError) as e:
        if isinstance(e, Problem):
            raise
        raise Problem(f"The bsdiff file is damaged ({e}).")
    if size > MAX_PROGRAM:
        raise Problem("The bsdiff file is damaged (it makes a file far bigger than a program).")
    new = bytearray(size)
    newpos = oldpos = 0
    di = ei = pi = si = 0
    while newpos < size:
        if steps is not None:
            if si >= len(steps):
                raise Problem("The bsdiff file is damaged (it ends early).")
            x, y, z = steps[si]
            si += 1
            d, di = diff[di:di + x], di + x
        else:
            if pi + 24 > len(parts):
                raise Problem("The bsdiff file is damaged (it ends early).")
            x, y, z = _off(parts, pi), _off(parts, pi + 8), _off(parts, pi + 16)
            pi += 24
            d, pi = parts[pi:pi + x], pi + x
        if x < 0 or y < 0 or newpos + x + y > size or len(d) != x:
            raise Problem("The bsdiff file is damaged.")
        _add_into(new, newpos, d, source, oldpos)
        newpos += x
        oldpos += x
        if steps is not None:
            e, ei = extra[ei:ei + y], ei + y
        else:
            e, pi = parts[pi:pi + y], pi + y
        if len(e) != y:
            raise Problem("The bsdiff file is damaged.")
        new[newpos:newpos + y] = e
        newpos += y
        oldpos += z
    return bytes(new)


# ---- the program: an ELF, or a SELF with its segments plain ------------------------------------------------------

class Program:
    """A PS3 program's loaded segments: [(type, flags, vaddr, filesz, memsz, bytes)], and its code ranges (the
    executable sections, else the executable segments) as [(start, end)]."""

    def __init__(self, segments, code, key):
        self.segments, self.code, self.key = segments, code, key


def _ppu_key(phdrs_raw, segs) -> str:
    """RPCS3's PPU hash (PPUModule.cpp ppu_load_exec; ps3recomp ppu_patch.cpp): SHA-1 over each program header's
    type and flags, and for a LOAD segment with memory its address, memory size and bytes."""
    h = hashlib.sha1()
    for raw, seg in zip(phdrs_raw, segs):
        h.update(raw[:8])
        if seg is not None:
            h.update(raw[16:24])
            h.update(raw[40:48])
            h.update(seg)
    return "PPU-" + h.hexdigest()


def _parse(elf_hdr: bytes, phdr_bytes: bytes, shdr_bytes: bytes, segment_bytes) -> Program:
    if elf_hdr[:4] != b"\x7fELF" or elf_hdr[4] != 2 or elf_hdr[5] != 2:
        raise Problem("It isn't a PS3 program (no 64-bit big-endian ELF header).")
    phentsize, phnum = struct.unpack_from(">HH", elf_hdr, 54)
    shentsize, shnum = struct.unpack_from(">HH", elf_hdr, 58)
    if phentsize < 56:
        raise Problem("It isn't a PS3 program (its program headers are too short).")
    raws, segs, loads = [], [], []
    for i in range(phnum):
        raw = phdr_bytes[i * phentsize:i * phentsize + 56]
        if len(raw) != 56:
            raise Problem("The program is cut short (its program headers).")
        ptype, flags, _off_, vaddr, _pa, filesz, memsz = struct.unpack(">IIQQQQQ", raw[:48])
        raws.append(raw)
        if ptype == 1 and memsz:
            data = segment_bytes(i)
            if len(data) != filesz:
                raise Problem("The program is cut short (a segment).")
            segs.append(data)
            loads.append((ptype, flags, vaddr, filesz, memsz, data))
        else:
            segs.append(None)
    code = []
    if shdr_bytes and shentsize >= 64:
        for i in range(shnum):
            sh = shdr_bytes[i * shentsize:i * shentsize + 64]
            if len(sh) < 64:
                break
            _name, _type, shflags, addr, _o, size = struct.unpack_from(">IIQQQQ", sh)
            if shflags & 4 and size:
                code.append((addr, addr + size))
    if not code:
        code = [(v, v + m) for (_t, f, v, _fs, m, _d) in loads if f & 1]
    return Program(loads, code, _ppu_key(raws, segs))


def read_elf(b: bytes) -> Program:
    if len(b) < 64:
        raise Problem("It isn't a PS3 program (too short).")
    phoff, shoff = struct.unpack_from(">QQ", b, 32)
    phentsize, phnum, shentsize, shnum = struct.unpack_from(">HHHH", b, 54)

    def seg(i):
        o, fs = struct.unpack_from(">Q", b, phoff + i * phentsize + 8)[0], \
            struct.unpack_from(">Q", b, phoff + i * phentsize + 32)[0]
        return b[o:o + fs]
    return _parse(b[:64], b[phoff:phoff + phnum * phentsize],
                  b[shoff:shoff + shnum * shentsize] if shoff else b"", seg)


def read_self(b: bytes) -> Program:
    """A SELF whose segments are plain (a fake-signed one: key revision 0x8000, as make_fself and scetool write
    for a modded program). An encrypted one raises Encrypted: _read has the player's RPCS3 decrypt it."""
    if len(b) < 0x60 or b[:4] != b"SCE\0":
        raise Problem("It isn't a PS3 program.")
    key_rev, header_type = struct.unpack_from(">HH", b, 8)
    if header_type != 1:
        raise Problem("It is a signed PS3 file, but not a program (SELF).")
    _self_type, _app, elf_off, phdr_off, shdr_off, info_off = struct.unpack_from(">QQQQQQ", b, 0x20)
    elf_hdr = b[elf_off:elf_off + 64]
    if elf_hdr[:4] != b"\x7fELF":
        raise Problem("The program inside the SELF has no ELF header.")
    phentsize, phnum, shentsize, shnum = struct.unpack_from(">HHHH", elf_hdr, 54)
    infos = [struct.unpack_from(">QQIIII", b, info_off + 32 * i) for i in range(phnum)]
    phdrs = b[phdr_off:phdr_off + phnum * phentsize]
    for i, (_o, _s, _c, _u1, _u2, enc) in enumerate(infos):
        ptype, memsz = struct.unpack_from(">I", phdrs, i * phentsize)[0], \
            struct.unpack_from(">Q", phdrs, i * phentsize + 40)[0]
        if ptype == 1 and memsz and (enc == 1 or key_rev != 0x8000):
            raise Encrypted("The mod's program is encrypted, and setup has no RPCS3 to decrypt it with. Setup "
                            "decrypts it with the RPCS3 chosen in setup (the RPCS3 route), as it does the game's.")

    def seg(i):
        o, s, comp = infos[i][0], infos[i][1], infos[i][2]
        data = b[o:o + s]
        if comp == 2:
            try:
                data = zlib.decompress(data)
            except zlib.error:
                raise Problem("A segment of the mod's program is damaged.")
        return data
    return _parse(elf_hdr, phdrs, b[shdr_off:shdr_off + shnum * shentsize] if shdr_off else b"", seg)


def _read(b: bytes, decrypt=None) -> Program:
    """read_program, and an encrypted program decrypted first by decrypt(bytes) -> ELF bytes (rpcs3_decrypter)."""
    try:
        return read_program(b)
    except Encrypted:
        if decrypt is None:
            raise
        return read_program(decrypt(b))


def rpcs3_decrypter(exe, work: Path, log_path: Path, shared=False, **kw):
    """decrypt(bytes) -> the ELF RPCS3 makes of it with `--decrypt`: setup's own unlock (rpcs3.Unlock, docs/90 3.4),
    the way the RPCS3 route decrypts the game's program. Setup ships no keys; the player's RPCS3 has them. Nothing
    decrypted stays: the folder goes after each one. kw: Unlock's (the tests' stand-in RPCS3)."""
    from . import journal, rpcs3

    class Quiet:            # (the unlock's own progress lines: the Mods window shows none)
        def file(self, *a):
            pass

        def progress(self, *a):
            pass

    def decrypt(b: bytes) -> bytes:
        if shared and rpcs3.running(exe):
            raise Decrypting("The mod's program is encrypted, and RPCS3 is open. Close it so setup can start it to "
                          "decrypt the program, then try again.")
        work.mkdir(parents=True, exist_ok=True)
        src = work / "EBOOT.BIN"
        src.write_bytes(b)
        job = rpcs3.Job(src, {"path": "EBOOT.BIN", "size": len(b), "sha256": _sha(b)},
                        {"path": "EBOOT.elf", "magic": "7f454c46"})
        try:
            rpcs3.Unlock(exe, work / "unlock", [job], Quiet(), log_path, shared=shared, **kw).run()
            return job.out.read_bytes()
        except journal.StepFailed as e:
            raise Decrypting(f"The mod's program is encrypted, and RPCS3 could not decrypt it: {e.message}")
        finally:
            import shutil
            shutil.rmtree(work, ignore_errors=True)
    return decrypt


def read_program(b: bytes) -> Program:
    if b[:4] == b"SCE\0":
        return read_self(b)
    if b[:4] == b"\x7fELF":
        return read_elf(b)
    raise Problem("It isn't a PS3 program (an ELF or a SELF).")


# ---- the rows ---------------------------------------------------------------------------------------------------

def changed_words(base: Program, mod: Program):
    """[(address, old word, new word)] for each 4-byte word the mod's program changes. Problem when its segments
    aren't this program's (moved, grown or another count): rows can only change bytes that are there."""
    if [(s[0], s[2], s[3], s[4]) for s in base.segments] != [(s[0], s[2], s[3], s[4]) for s in mod.segments]:
        raise Problem("Its program is laid out differently from this game's (segments moved or grown), so it can't "
                      "be turned into changes. It may be for another version of the game.")
    out = []
    for (_t, _f, vaddr, filesz, memsz, a), (_t2, _f2, _v2, _fs2, _m2, b) in zip(base.segments, mod.segments):
        step = 1 << 16
        for at in range(0, filesz, step):
            if a[at:at + step] == b[at:at + step]:
                continue
            for w in range(at & ~3, min(at + step, filesz), 4):
                x, y = a[w:w + 4], b[w:w + 4]
                if x != y and len(y) < 4:
                    # (the segment's file bytes end inside this word: memory after them is zero, up to memsz)
                    if w + 4 > memsz:
                        raise Problem("It changes the last bytes of a part of the program that ends inside a "
                                      "4-byte word, which a patch row can't write on its own.")
                    x, y = x.ljust(4, b"\0"), y.ljust(4, b"\0")
                if x != y:
                    out.append((vaddr + w, x, y))
                    if len(out) > MAX_WORDS:
                        raise Problem("It changes far more of the program than a mod does (over 256 KB): it is "
                                      "probably for another version of the game.")
    return out


def _region_map(src: Path, title: str) -> dict:
    """US address -> the disc's, from port/regions/<title>.inc (the US disc: itself)."""
    if not title or title == US:
        return None
    inc = src / "port" / "regions" / f"{title}.inc"
    if not inc.is_file():
        return {}
    pairs = re.findall(r"DES_REGION_ADDR\(\s*(0x[0-9A-Fa-f]+)\s*,\s*(0x[0-9A-Fa-f]+)\s*\)", inc.read_text("utf-8"))
    return {int(a, 16): int(b, 16) for a, b in pairs}


def covered_sites(src: Path, title: str) -> dict:
    """{address: what the port does there} for the heap-size sites the port sets itself with mods, at the player's
    disc's addresses."""
    hooks = src / "port" / "insn_hooks.txt"
    if not hooks.is_file():
        return {}
    to = _region_map(src, title)
    out = {}
    for line in hooks.read_text("utf-8").splitlines():
        m = re.match(r"\s*(0x[0-9A-Fa-f]+)\s*=\s*(\w+)", line)
        if not m or m.group(2) not in COVERED_HOOKS:
            continue
        a = int(m.group(1), 16)
        a = a if to is None else to.get(a)
        if a is not None:
            out[a] = COVERED_HOOKS[m.group(2)]
    return out


def _lis_same_reg(old: bytes, new: bytes) -> bool:
    """Both words `lis rD,imm` (addis rD,0,imm) to the same register: only the immediate differs."""
    o, n = int.from_bytes(old, "big"), int.from_bytes(new, "big")
    return o >> 26 == 15 and (o >> 16) & 0x1F == 0 and (o & 0xFFFF0000) == (n & 0xFFFF0000)


def classify(base: Program, words, covered: dict):
    """(data rows, code rows, covered [(address, what)]) from changed_words."""
    data, code, skip = [], [], []
    for addr, old, new in words:
        if addr in covered and _lis_same_reg(old, new):
            skip.append((addr, covered[addr], old, new))
        elif any(s <= addr < e for s, e in base.code):
            code.append((addr, new))
        else:
            data.append((addr, new))
    return data, code, skip


def _q(s: str) -> str:
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def write_yml(path: Path, mod: str, source: str, key: str, title: str, data, code, skip, made_from: str):
    """The patch file: one patch for the data rows (applied at start), one for the code rows (stage 5b)."""
    lines = [
        "# Written by setup from the mod's " + source + " (docs/184 stage 5d). It is remade when that file changes;",
        "# edit the mod's file, not this one.",
        "# made-from: " + made_from,
        "Version: 1.2",
    ]
    for addr, what, old, new in skip:
        lines.append(f"# 0x{addr:08X}: {old.hex()} -> {new.hex()} left out: {what}")
    if data or code:
        lines.append(key + ":")

    def patch(name, rows, note):
        lines.extend([
            "  " + _q(f"{mod}: {name}") + ":",
            "    Games:",
            "      \"Demon's Souls\":",
            f"        {title or US}: [ All ]",
            "    Author: " + _q(mod),
            "    Notes: " + _q(note),
            "    Patch Version: 1.0",
            "    Patch:",
        ])
        lines.extend(f"      - [ be32, 0x{a:08X}, 0x{int.from_bytes(v, 'big'):08X} ]" for a, v in rows)
    if data:
        patch("program data", data, f"From {source}: the program's data, changed when the game starts.")
    if code:
        patch("program code", code, f"From {source}: the program's code, which needs the program lifted again.")
    if not data and not code:
        lines.append("# Nothing left to change: the port already does all of it.")
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_text("\n".join(lines) + "\n", encoding="utf-8")
    tmp.replace(path)


# ---- one mod's file ---------------------------------------------------------------------------------------------

def _sha(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def made_from(out: Path) -> str:
    try:
        for line in out.read_text("utf-8").splitlines()[:4]:
            if line.startswith("# made-from: "):
                return line[len("# made-from: "):]
    except OSError:
        pass
    return ""


def _write_problem(path: Path, stamp: str, text: str):
    path.write_text(f"# made-from: {stamp}\n# Written by setup (docs/184 stage 5d): why the mod's program couldn't "
                    f"become a patch file.\n{text}\n", encoding="utf-8")


def convert(f: Path, base_elf: Path, disc_eboot, src: Path, title: str, mod: str = None, log=print,
            folder: Path = None, decrypt=None) -> dict:
    """Turn one mod file into OUT_NAME at the top of the mod's folder (default: the file's own folder). Returns
    {"rows": (data, code, covered), "out": path} or raises Problem, after writing PROBLEM_NAME there with the
    reason. Skipped (same result) when the file and the player's program haven't changed since. decrypt: for an
    encrypted program (rpcs3_decrypter), or None."""
    folder = Path(folder) if folder else f.parent
    mod = mod or folder.name
    raw = f.read_bytes()
    base_bytes = base_elf.read_bytes()
    sites = covered_sites(src, title)
    # (the port's covered sites are in it too: a port that moves them makes the file again)
    stamp = (f"{f.name} {_sha(raw)[:16]} {_sha(base_bytes)[:16]} "
             f"{_sha(repr(sorted(sites.items())).encode())[:16]}")
    out = folder / OUT_NAME
    try:
        try:
            r = _convert(f, raw, base_bytes, disc_eboot, src, title, mod, log, stamp, out, decrypt, sites)
        except DAMAGED as e:
            raise Problem(f"The mod's {f.name} is damaged, or isn't what its name says ({type(e).__name__}).")
    except Problem as e:
        _write_problem(folder / PROBLEM_NAME, stamp, str(e))
        raise
    try:
        (folder / PROBLEM_NAME).unlink()
    except OSError:
        pass
    return r


def _convert(f, raw, base_bytes, disc_eboot, src, title, mod, log, stamp, out, decrypt=None, sites=None):
    if made_from(out) == stamp:
        log(f"[eboot-mods] {mod}: {f.name}: already turned into {OUT_NAME}")
        return {"out": out, "rows": None}
    base = read_elf(base_bytes)
    sources = [("the decrypted program", base_bytes)]
    if disc_eboot and Path(disc_eboot).is_file():
        sources.append(("the disc's EBOOT.BIN", Path(disc_eboot).read_bytes()))
    kind = "program"
    if raw[:3] == VCDIFF_MAGIC:
        kind, apply = "xdelta", vcdiff_apply
    elif raw[:8] == b"BSDIFF40" or raw[:16] == b"ENDSLEY/BSDIFF43":
        kind, apply = "bsdiff", bsdiff_apply
    if kind == "program":
        patched, used = _read(raw, decrypt), None
    else:
        patched = used = None
        why = []
        for name, s in sources:
            try:
                p = _read(apply(raw, s), decrypt)
                if [(x[0], x[2], x[3], x[4]) for x in p.segments] != [(x[0], x[2], x[3], x[4]) for x in base.segments]:
                    raise WrongSource("the result isn't laid out as this game's program")
                patched, used = p, name
                break
            except (Encrypted, Decrypting):
                raise                       # (it fits: the result is a program, one to decrypt)
            except Problem as e:            # (this source doesn't fit: the next one)
                why.append(f"{name}: {e}")
            except DAMAGED as e:
                why.append(f"{name}: no program came out ({type(e).__name__})")
        if patched is None:
            log(f"[eboot-mods] {mod}: {f.name}: no source fits ({'; '.join(why)})")
            raise Problem(f"The {kind} file was made from another version of the game's program than yours (or "
                          f"from a program already patched).")
    words = changed_words(base, patched)
    data, code, skip = classify(base, words, covered_sites(src, title) if sites is None else sites)
    write_yml(out, mod, f.name, base.key, title, data, code, skip, stamp)
    log(f"[eboot-mods] {mod}: {f.name} ({kind}{', from ' + used if used else ''}): {len(data)} data rows, "
        f"{len(code)} code rows, {len(skip)} left out (the port does them) -> {OUT_NAME}")
    return {"out": out, "rows": (data, code, skip)}


def _recorded_title(data: Path) -> str:
    """The TITLE_ID setup's last build checked (setup/disc_check.txt's title= line, disc.record), or ""."""
    try:
        for line in (Path(data) / "setup" / "disc_check.txt").read_text("utf-8").splitlines():
            if line.startswith("title="):
                return line[6:].strip()
    except OSError:
        pass
    return ""


def mod_files(folder: Path) -> list:
    """The files of a mod folder this reads: at its top, or one folder down (a download's own folder)."""
    found = []
    for d in [folder] + sorted(p for p in folder.iterdir() if p.is_dir()):
        try:
            found += sorted(p for p in d.iterdir() if p.is_file() and is_candidate(p.name))
        except OSError:
            continue
    return found


def run(targets, data: Path, src: Path, game=None, mods_dir=None, log=print, emit=None, rpcs3_path=None,
        unlock_kw=None) -> int:
    """Each target (a mod folder or file; none: every folder in mods_dir). Returns the number of problems. emit:
    the protocol (protocol.Emitter) for the host, which waits for its @done line (and reads the @error's text).
    rpcs3_path: the RPCS3 that decrypts an encrypted program (the request's, on the RPCS3 route); unlock_kw: its
    Unlock's (the tests' stand-in)."""
    def fail(text):
        if emit:
            emit.error("step", "eboot-mods", text)
            emit.done("failed")
        return 1
    from . import gamefiles
    base_elf = data / "inputs" / "PS3_GAME" / "USRDIR" / "EBOOT.elf"
    if not base_elf.is_file():
        log(f"[eboot-mods] setup hasn't made the game's program yet ({base_elf} is missing): run setup first")
        return fail("Setup hasn't read the game yet. Set the game up first, then try again.")
    disc = None
    title = ""
    if game:
        root = Path(game)
        for cand in (root / "PS3_GAME" / "USRDIR" / "EBOOT.BIN", root / "USRDIR" / "EBOOT.BIN"):
            if cand.is_file():
                disc = cand
                break
        title = gamefiles.title_of(root) or ""
    decrypt = None
    if rpcs3_path:
        from . import rpcs3
        exe = rpcs3.find(rpcs3_path)
        if exe is not None:
            decrypt = rpcs3_decrypter(exe, data / "setup" / "eboot_mods_unlock", data / "setup" / "logs" /
                                      "eboot_mods_unlock.log", shared=rpcs3.is_shared(data, exe), **(unlock_kw or {}))
    if not title:
        title = _recorded_title(data)
    if not title:
        log("[eboot-mods] setup doesn't know which disc this is (no game folder, no setup/disc_check.txt)")
        return fail("Setup doesn't know which version of the game you have. Set the game up again, then try again.")
    files = []
    if not targets and mods_dir and Path(mods_dir).is_dir():
        targets = sorted(p for p in Path(mods_dir).iterdir() if p.is_dir())
    for t in targets:
        t = Path(t)
        if t.is_file():
            files.append((t, t.parent))
        elif t.is_dir():
            found = mod_files(t)
            # (one changed program per mod: the first by its path, as the host's note_program picks it)
            found.sort(key=lambda p: str(p.relative_to(t)).replace("\\", "/"))
            for extra in found[1:]:
                log(f"[eboot-mods] {t.name}: {extra.relative_to(t)} left out: only one changed program per mod is read")
            files += [(f, t) for f in found[:1]]
    bad, last = 0, ""
    for f, folder in files:
        try:
            convert(f, base_elf, disc, src, title, folder.name, log, folder, decrypt)
        except Problem as e:
            bad += 1
            last = str(e)
            log(f"[eboot-mods] {folder.name}: {f.name}: {e}")
    if not files:
        log("[eboot-mods] no mod has a program or a program's difference (EBOOT.BIN, .xdelta, .bsdiff)")
    if bad:
        return fail(last)
    if emit:
        emit.done("ok")
    return 0
