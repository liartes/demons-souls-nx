"""Tests for mods' changed programs turned into patch files (des_setup/eboot_mods.py, docs/184 stage 5d): the VCDIFF
and bsdiff readers, the SELF reader, the rows and the file the host reads. On made-up programs: no game data.

  cd tools/setup && python -m unittest discover -s tests
"""
import bz2
import io
import json
import os
import shutil
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from des_setup import eboot_mods as em, protocol, sfo  # noqa: E402

CODE_VA, DATA_VA = 0x10000, 0x20000
LIS_SITE = CODE_VA + 0x40          # a made-up heap-size site (the test's insn_hooks.txt names it)


def make_elf(code: bytes, data: bytes, sections=True) -> bytes:
    """A 64-bit big-endian ELF: a code segment (R+X) and a data segment (R+W), with a .text section header."""
    ehsize, phnum = 64, 2
    phoff = ehsize
    code_off = 0x200
    data_off = code_off + len(code)
    shoff = data_off + len(data) if sections else 0
    shnum = 2 if sections else 0
    hdr = bytearray(64)
    hdr[:16] = b"\x7fELF\x02\x02\x01\x66" + bytes(8)
    struct.pack_into(">HHIQQQIHHHHHH", hdr, 16, 2, 21, 1, CODE_VA, phoff, shoff, 0, 64, 56, phnum, 64, shnum, 0)
    ph = struct.pack(">IIQQQQQQ", 1, 5, code_off, CODE_VA, CODE_VA, len(code), len(code), 0x10000)
    ph += struct.pack(">IIQQQQQQ", 1, 6, data_off, DATA_VA, DATA_VA, len(data), len(data) + 0x100, 0x10000)
    out = bytearray(hdr + ph)
    out += bytes(code_off - len(out))
    out += code + data
    if sections:
        out += bytes(64)                                                      # the null section
        out += struct.pack(">IIQQQQIIQQ", 1, 1, 6, CODE_VA, code_off, len(code), 0, 0, 4, 0)   # .text: ALLOC|EXEC
    return bytes(out)


def base_parts():
    code = bytearray(b"\x60\x00\x00\x00" * 64)                  # nop
    code[0x40:0x44] = bytes.fromhex("3c600020")                  # lis r3,0x20 at LIS_SITE
    data = bytearray(range(256)) * 2
    return bytes(code), bytes(data)


def changed_parts():
    code, data = (bytearray(x) for x in base_parts())
    code[0x40:0x44] = bytes.fromhex("3c600080")                  # the heap site: left out
    code[0x80:0x84] = bytes.fromhex("38600001")                  # a code row
    data[0x10:0x14] = b"\xde\xad\xbe\xef"                        # a data row
    return bytes(code), bytes(data)


def make_self(elf: bytes, key_rev=0x8000, compress=False, encrypted=False) -> bytes:
    """A SELF around `elf` (its segments plain, or zlib-compressed), as make_fself writes for a modded program."""
    phoff, = struct.unpack_from(">Q", elf, 32)
    shoff, = struct.unpack_from(">Q", elf, 40)
    phnum, = struct.unpack_from(">H", elf, 56)
    shnum, = struct.unpack_from(">H", elf, 60)
    head = 0x100
    elf_off, phdr_off, info_off = head, head + 64, head + 64 + 56 * phnum
    shdr_off = info_off + 32 * phnum
    body = bytearray()
    infos = []
    seg_at = shdr_off + 64 * shnum
    for i in range(phnum):
        o, = struct.unpack_from(">Q", elf, phoff + 56 * i + 8)
        fs, = struct.unpack_from(">Q", elf, phoff + 56 * i + 32)
        seg = elf[o:o + fs]
        if compress:
            seg = zlib.compress(seg)
        infos.append(struct.pack(">QQIIII", seg_at + len(body), len(seg), 2 if compress else 1, 0, 0,
                                 1 if encrypted else 2))
        body += seg
    out = bytearray(head)
    out[:4] = b"SCE\0"
    struct.pack_into(">IHHIQQ", out, 4, 2, key_rev, 1, 0, head, len(body))
    struct.pack_into(">QQQQQQ", out, 0x20, 1, 0x70, elf_off, phdr_off, shdr_off if shnum else 0, info_off)
    out += elf[:64] + elf[phoff:phoff + 56 * phnum] + b"".join(infos)
    if shnum:
        out += elf[shoff:shoff + 64 * shnum]
    return bytes(out + body)


def vcdiff(source: bytes, target: bytes, checksum=True) -> bytes:
    """An xdelta3-style VCDIFF of target from source: one window over the whole source, each run of the same bytes a
    COPY (mode 0) and each changed run an ADD, with xdelta3's Adler-32."""
    def varint(v):
        out = [v & 0x7F]
        v >>= 7
        while v:
            out.append(0x80 | (v & 0x7F))
            v >>= 7
        return bytes(reversed(out))
    data, inst, addr = bytearray(), bytearray(), bytearray()
    i = 0
    while i < len(target):
        j = i
        if i < len(source) and target[i] == source[i]:
            while j < len(target) and j < len(source) and target[j] == source[j]:
                j += 1
            inst += bytes([19]) + varint(j - i)                    # COPY, size follows, mode 0
            addr += varint(i)
        else:
            while j < len(target) and not (j < len(source) and target[j] == source[j]):
                j += 1
            inst += bytes([1]) + varint(j - i)                     # ADD, size follows
            data += target[i:j]
        i = j
    body = varint(len(target)) + b"\0" + varint(len(data)) + varint(len(inst)) + varint(len(addr))
    if checksum:
        body += (zlib.adler32(target) & 0xFFFFFFFF).to_bytes(4, "big")
    body += bytes(data) + bytes(inst) + bytes(addr)
    win = bytes([0x01 | (0x04 if checksum else 0)]) + varint(len(source)) + varint(0) + varint(len(body)) + body
    return b"\xd6\xc3\xc4\x00" + b"\x00" + win


def _offt(v):
    return (v if v >= 0 else (-v) | (1 << 63)).to_bytes(8, "little")


def bsdiff40(old: bytes, new: bytes) -> bytes:
    """A BSDIFF40 of new from old (same size): one step, every byte as a difference; and a second step with extra
    bytes, to cover the extra block."""
    half = len(new) - 8
    ctrl = _offt(half) + _offt(8) + _offt(8)
    diff = bytes((n - o) & 0xFF for o, n in zip(old[:half], new[:half]))
    c, d, x = bz2.compress(ctrl), bz2.compress(diff), bz2.compress(new[half:])
    return b"BSDIFF40" + _offt(len(c)) + _offt(len(d)) + _offt(len(new)) + c + d + x


def another_version():
    """A program of another version (its data differs) and that version's mod: a difference made from it copies
    bytes the player's program doesn't have."""
    (code, data), (ncode, ndata) = base_parts(), changed_parts()
    return make_elf(code, bytes(x ^ 0x55 for x in data)), make_elf(ncode, bytes(x ^ 0x55 for x in ndata))


def bsdiff43(old: bytes, new: bytes) -> bytes:
    diff = bytes((n - o) & 0xFF for o, n in zip(old, new))
    return b"ENDSLEY/BSDIFF43" + _offt(len(new)) + bz2.compress(_offt(len(new)) + _offt(0) + _offt(0) + diff)


class Folders:
    """A data folder with the player's program, a disc's EBOOT.BIN, a source tree with insn_hooks.txt, a mods
    folder."""

    def __init__(self, tmp: Path):
        self.tmp = tmp
        self.base = make_elf(*base_parts())
        self.data = tmp / "data"
        elf = self.data / "inputs" / "PS3_GAME" / "USRDIR" / "EBOOT.elf"
        elf.parent.mkdir(parents=True)
        elf.write_bytes(self.base)
        self.disc_bin = make_self(self.base, key_rev=0x0004, encrypted=True)   # (stands in for the disc's: unread)
        self.game = tmp / "game"
        (self.game / "PS3_GAME" / "USRDIR").mkdir(parents=True)
        (self.game / "PS3_GAME" / "USRDIR" / "EBOOT.BIN").write_bytes(self.disc_bin)
        (self.game / "PS3_GAME" / "PARAM.SFO").write_bytes(sfo.build({"TITLE_ID": "BLUS30443", "CATEGORY": "DG"}))
        self.src = tmp / "src"
        (self.src / "port").mkdir(parents=True)
        (self.src / "port" / "insn_hooks.txt").write_text(
            f"# test\n0x{LIS_SITE:08X}=des_heap_size   # a heap's lis\n0x{CODE_VA + 0x80:08X}=des_other\n",
            encoding="utf-8")
        self.mods = tmp / "mods"
        self.mods.mkdir()

    def mod(self, name, files: dict) -> Path:
        d = self.mods / name
        for rel, b in files.items():
            (d / rel).parent.mkdir(parents=True, exist_ok=True)
            (d / rel).write_bytes(b)
        return d

    def run(self, *targets):
        lines, out = [], io.StringIO()
        bad = em.run([str(t) for t in targets], self.data, self.src, str(self.game), str(self.mods),
                     log=lines.append, emit=protocol.Emitter(out))
        return bad, lines, out.getvalue()


class EbootModsTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="eboot_mods_"))
        self.f = Folders(self.tmp)
        self.new = make_elf(*changed_parts())

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def rows(self, folder: Path) -> str:
        return (folder / em.OUT_NAME).read_text(encoding="utf-8")

    def check_rows(self, text: str):
        key = em.read_elf(self.f.base).key
        self.assertIn(key + ":", text)
        self.assertIn(f"- [ be32, 0x{DATA_VA + 0x10:08X}, 0xDEADBEEF ]", text)
        self.assertIn(f"- [ be32, 0x{CODE_VA + 0x80:08X}, 0x38600001 ]", text)
        self.assertIn(": program data\":", text)
        self.assertIn(": program code\":", text)
        self.assertIn(f"# 0x{LIS_SITE:08X}: 3c600020 -> 3c600080 left out", text)
        self.assertNotIn(f"0x{LIS_SITE:08X}, ", text)
        # (the data rows' patch comes first: the runtime applies it; the code rows wait for stage 5b)
        self.assertLess(text.index("program data"), text.index("program code"))

    def test_xdelta_of_the_decrypted_program(self):
        d = self.f.mod("big", {"big.xdelta": vcdiff(self.f.base, self.new)})
        bad, lines, proto = self.f.run(d)
        self.assertEqual(bad, 0, lines)
        self.check_rows(self.rows(d))
        self.assertIn("@done ok", proto)
        self.assertTrue(any("1 data rows, 1 code rows, 1 left out" in ln for ln in lines), lines)

    def test_xdelta_of_the_disc_program_gives_a_fake_signed_self(self):
        target = make_self(self.new, compress=True)
        d = self.f.mod("disc", {"sub/eboot.xdelta3": vcdiff(self.f.disc_bin, target)})
        bad, lines, _ = self.f.run(d)
        self.assertEqual(bad, 0, lines)
        self.check_rows(self.rows(d))                        # (at the top of the mod's folder, not beside the file)
        self.assertTrue(any("from the disc's EBOOT.BIN" in ln for ln in lines), lines)

    def test_xdelta_for_another_program(self):
        other, mod = another_version()
        d = self.f.mod("other", {"x.vcdiff": vcdiff(other, mod)})
        bad, lines, proto = self.f.run(d)
        self.assertEqual(bad, 1)
        self.assertFalse((d / em.OUT_NAME).exists())
        why = (d / em.PROBLEM_NAME).read_text(encoding="utf-8")
        self.assertTrue(why.startswith("# made-from: x.vcdiff "), why)
        self.assertIn("another version", why)
        self.assertIn("@error step eboot-mods", proto)
        self.assertIn("@done failed", proto)

    def test_secondary_compression_is_named(self):
        patch = bytearray(vcdiff(self.f.base, self.new))
        patch[4] = 0x01
        with self.assertRaisesRegex(em.Problem, "xdelta3 -S none"):
            em.vcdiff_apply(bytes(patch), self.f.base)

    def test_bsdiff_both_formats(self):
        for name, patch in (("a.bsdiff", bsdiff40(self.f.base, self.new)), ("b.bsdiff43", bsdiff43(self.f.base, self.new))):
            with self.subTest(name=name):
                self.assertEqual(em.bsdiff_apply(patch, self.f.base), self.new)
                d = self.f.mod(name.split(".")[0], {name: patch})
                bad, lines, _ = self.f.run(d)
                self.assertEqual(bad, 0, lines)
                self.check_rows(self.rows(d))

    def test_patched_program_whole(self):
        for name, prog in (("EBOOT.BIN", make_self(self.new)), ("EBOOT.ELF", self.new)):
            with self.subTest(name=name):
                d = self.f.mod("whole_" + name.split(".")[1], {name: prog})
                bad, lines, _ = self.f.run(d)
                self.assertEqual(bad, 0, lines)
                self.check_rows(self.rows(d))

    def test_encrypted_program_is_refused_by_name(self):
        d = self.f.mod("enc", {"EBOOT.BIN": make_self(self.new, key_rev=0x0004, encrypted=True)})
        bad, _, _ = self.f.run(d)
        self.assertEqual(bad, 1)
        self.assertIn("encrypted", (d / em.PROBLEM_NAME).read_text(encoding="utf-8"))

    def stand_in_rpcs3(self, fixture: bytes, mode="ok") -> Path:
        """test_unlock's stand-in RPCS3 (fake_rpcs3.py), whose `--decrypt EBOOT.BIN` writes `fixture` as EBOOT.elf."""
        r = self.tmp / "RPCS3"
        r.mkdir()
        (r / ("rpcs3.exe" if os.name == "nt" else "rpcs3")).write_bytes(b"a stand-in: the tests run fake_rpcs3.py")
        shutil.copyfile(Path(__file__).with_name("fake_rpcs3.py"), r / "fake_rpcs3.py")
        (self.tmp / "fixtures").mkdir()
        (self.tmp / "fixtures" / "EBOOT.BIN").write_bytes(fixture)
        (r / "fake.json").write_text(json.dumps({
            "mode": mode, "fixtures": str(self.tmp / "fixtures"), "calls": str(self.tmp / "calls.jsonl"),
            "root": str(self.tmp), "heartbeat": str(self.tmp / "heartbeat.txt")}), encoding="utf-8")
        return r

    def run_with_rpcs3(self, r: Path, *targets):
        lines, out = [], io.StringIO()
        kw = {"stall": 10.0, "poll": 0.05, "launch": [sys.executable, "-I", str(r / "fake_rpcs3.py")]}
        bad = em.run([str(t) for t in targets], self.f.data, self.f.src, str(self.f.game), str(self.f.mods),
                     log=lines.append, emit=protocol.Emitter(out), rpcs3_path=str(r), unlock_kw=kw)
        return bad, lines, out.getvalue()

    def test_encrypted_program_is_decrypted_by_rpcs3(self):
        r = self.stand_in_rpcs3(self.new)
        d = self.f.mod("enc", {"EBOOT.BIN": make_self(self.new, key_rev=0x0004, encrypted=True)})
        bad, lines, proto = self.run_with_rpcs3(r, d)
        self.assertEqual(bad, 0, lines)
        self.check_rows(self.rows(d))
        self.assertIn("@done ok", proto)
        self.assertFalse((self.f.data / "setup" / "eboot_mods_unlock").exists())   # (nothing decrypted stays)

    def test_encrypted_program_rpcs3_fails(self):
        r = self.stand_in_rpcs3(self.new, mode="fail=EBOOT.BIN")
        d = self.f.mod("enc", {"EBOOT.BIN": make_self(self.new, key_rev=0x0004, encrypted=True)})
        bad, lines, _ = self.run_with_rpcs3(r, d)
        self.assertEqual(bad, 1)
        self.assertIn("RPCS3 could not decrypt it", (d / em.PROBLEM_NAME).read_text(encoding="utf-8"))
        self.assertFalse((self.f.data / "setup" / "eboot_mods_unlock").exists())

    def test_a_program_laid_out_differently_is_refused(self):
        code, data = changed_parts()
        d = self.f.mod("grown", {"EBOOT.ELF": make_elf(code, data + bytes(16))})
        bad, _, _ = self.f.run(d)
        self.assertEqual(bad, 1)
        self.assertIn("laid out differently", (d / em.PROBLEM_NAME).read_text(encoding="utf-8"))

    def test_a_heap_site_changed_to_another_instruction_stays_a_code_row(self):
        code, data = (bytearray(x) for x in base_parts())
        code[0x40:0x44] = bytes.fromhex("38600080")              # li, not lis: not the port's sizing
        d = self.f.mod("li", {"EBOOT.ELF": make_elf(bytes(code), bytes(data))})
        self.assertEqual(self.f.run(d)[0], 0)
        self.assertIn(f"- [ be32, 0x{LIS_SITE:08X}, 0x38600080 ]", self.rows(d))

    def test_only_heap_sizes_leave_a_file_with_no_patches(self):
        code, data = (bytearray(x) for x in base_parts())
        code[0x40:0x44] = bytes.fromhex("3c600080")
        d = self.f.mod("heaps", {"heaps.xdelta": vcdiff(self.f.base, make_elf(bytes(code), bytes(data)))})
        self.assertEqual(self.f.run(d)[0], 0)
        text = self.rows(d)
        self.assertNotIn("PPU-", text)
        self.assertIn("the port already does all of it", text)

    def test_again_is_skipped_and_a_problem_is_cleared(self):
        d = self.f.mod("again", {"m.xdelta": vcdiff(*another_version())})
        self.assertEqual(self.f.run(d)[0], 1)
        self.assertTrue((d / em.PROBLEM_NAME).exists())
        (d / "m.xdelta").write_bytes(vcdiff(self.f.base, self.new))         # the mod's file, fixed
        bad, lines, _ = self.f.run(d)
        self.assertEqual(bad, 0, lines)
        self.assertFalse((d / em.PROBLEM_NAME).exists())
        bad, lines, _ = self.f.run(d)
        self.assertEqual(bad, 0)
        self.assertTrue(any("already turned into" in ln for ln in lines), lines)

    def test_every_mod_in_the_folder_and_one_program_per_mod(self):
        self.f.mod("a", {"a.xdelta": vcdiff(self.f.base, self.new), "z.bsdiff": bsdiff43(self.f.base, self.new)})
        self.f.mod("none", {"chr/c0000.chrbnd": b"x"})
        bad, lines, proto = self.f.run()
        self.assertEqual(bad, 0, lines)
        self.assertTrue((self.f.mods / "a" / em.OUT_NAME).exists())
        self.assertFalse((self.f.mods / "none" / em.OUT_NAME).exists())
        self.assertTrue(any("z.bsdiff left out" in ln for ln in lines), lines)
        self.assertIn("@done ok", proto)

    def test_ppu_key_is_rpcs3s(self):
        """The key covers each header's type and flags, and a loaded segment's address, size and bytes: a change
        in a segment changes it; a change outside (the section headers) doesn't."""
        a = em.read_elf(self.f.base).key
        self.assertRegex(a, r"^PPU-[0-9a-f]{40}$")
        self.assertNotEqual(a, em.read_elf(self.new).key)
        self.assertEqual(a, em.read_elf(make_elf(*base_parts(), sections=False)).key)

    def test_short_last_word_of_a_segment(self):
        # (the data segment's file bytes end 2 bytes into a word; memory after them is zero up to memsz)
        code, data = base_parts()
        base = make_elf(code, data + bytes(2))
        self.f.data.joinpath("inputs", "PS3_GAME", "USRDIR", "EBOOT.elf").write_bytes(base)
        d = self.f.mod("short", {"EBOOT.ELF": make_elf(code, data + bytes([0, 7]))})
        bad, lines, _ = self.f.run(d)
        self.assertEqual(bad, 0, lines)
        self.assertIn(f"- [ be32, 0x{DATA_VA + len(data):08X}, 0x00070000 ]", self.rows(d))

    def test_damaged_files_are_problems_not_crashes(self):
        selfb = bytearray(make_self(self.new))
        struct.pack_into(">Q", selfb, 0x20 + 32, len(selfb) + 0x1000)       # phdr offset past the end
        neg = b"ENDSLEY/BSDIFF43" + struct.pack(">Q", 1 << 63 | 5) + bz2.compress(b"")
        huge = b"ENDSLEY/BSDIFF43" + struct.pack(">Q", 1 << 62) + bz2.compress(b"")
        for name, b in (("EBOOT.BIN", bytes(selfb[:0x200])), ("n.bsdiff43", neg), ("h.bsdiff43", huge)):
            with self.subTest(name=name):
                d = self.f.mod("bad_" + name.split(".")[0], {name: b})
                bad, lines, proto = self.f.run(d)
                self.assertEqual(bad, 1, lines)
                self.assertTrue((d / em.PROBLEM_NAME).is_file())
                self.assertIn("@done failed", proto)

    def test_no_game_folder_uses_the_recorded_title_or_refuses(self):
        d = self.f.mod("big", {"big.xdelta": vcdiff(self.f.base, self.new)})
        lines = []
        self.assertEqual(em.run([str(d)], self.f.data, self.f.src, None, None, log=lines.append), 1)
        self.assertFalse((d / em.OUT_NAME).exists())
        (self.f.data / "setup").mkdir()
        (self.f.data / "setup" / "disc_check.txt").write_text("format=1\ntitle=BLUS30443\n", encoding="utf-8")
        self.assertEqual(em.run([str(d)], self.f.data, self.f.src, None, None, log=lines.append), 0, lines)
        self.check_rows(self.rows(d))

    def test_the_port_moving_its_sites_makes_the_file_again(self):
        d = self.f.mod("big", {"big.xdelta": vcdiff(self.f.base, self.new)})
        self.assertEqual(self.f.run(d)[0], 0)
        hooks = self.f.src / "port" / "insn_hooks.txt"
        hooks.write_text("# no heap sites\n", encoding="utf-8")
        bad, lines, _ = self.f.run(d)
        self.assertEqual(bad, 0, lines)
        self.assertFalse(any("already turned" in ln for ln in lines), lines)
        self.assertIn(f"0x{LIS_SITE:08X}, 0x3C600080", self.rows(d))


if __name__ == "__main__":
    unittest.main()
