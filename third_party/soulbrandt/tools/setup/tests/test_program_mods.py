"""Tests for the patch.yml reader for mods that change the program's code
(des_setup/program_mods.py), on a made-up ELF (no game data). The cases follow
ps3recomp/runtime/patch/tests/test_ppu_patch.cpp, with the differences: a write into
the code is allowed (the patch is marked), and a code cave is refused as stage 5c.

  cd tools/setup && python -m unittest tests.test_program_mods
"""
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from des_setup import program_mods as pm  # noqa: E402

TITLE, VER = "ABCD12345", "01.00"


def make_elf(with_spu=False):
    """A code segment at 0x10000 (its first 0x800 bytes an executable section, the rest read-only data) and a
    data segment at 0x20000 (0x100 bytes from the file, 0x200 in memory). The same bytes as the C++ test's, so the
    key is the same. with_spu: an SPU program's ELF image (0x100 bytes) at 0x10C00."""
    ph, sh, code = 64, 64 + 2 * 56, 0x200
    data = code + 0x1000
    e = bytearray(data + 0x100)

    def put(at, fmt, *v):
        struct.pack_into(">" + fmt, e, at, *v)

    e[0:4] = b"\x7fELF"
    e[4], e[5], e[6] = 2, 2, 1
    put(16, "H", 2)
    put(18, "H", 21)
    put(24, "Q", 0x10000)
    put(32, "Q", ph)
    put(40, "Q", sh)
    put(54, "H", 56)
    put(56, "H", 2)
    put(58, "H", 64)
    put(60, "H", 2)
    put(ph, "II", 1, 5)                                              # the code segment, R X
    put(ph + 8, "QQQQQ", code, 0x10000, 0x10000, 0x1000, 0x1000)
    put(ph + 56, "II", 1, 6)                                         # the data segment, R W, half of it BSS
    put(ph + 64, "QQQQQ", data, 0x20000, 0x20000, 0x100, 0x200)
    put(sh + 64 + 4, "I", 1)                                         # section 1: .text, 0x800 bytes, ALLOC | EXECINSTR
    put(sh + 64 + 8, "Q", 6)
    put(sh + 64 + 16, "Q", 0x10000)
    put(sh + 64 + 24, "Q", code)
    put(sh + 64 + 32, "Q", 0x800)
    for i in range(0, 0x1000, 4):
        put(code + i, "I", 0x60000000)                               # nop
    for i in range(0x100):
        e[data + i] = i
    if with_spu:
        s = code + 0xC00
        e[s:s + 0x100] = bytes(0x100)
        e[s:s + 4] = b"\x7fELF"
        e[s + 4], e[s + 5], e[s + 6] = 1, 2, 1                       # 32-bit, big-endian
        put(s + 16, "H", 2)
        put(s + 18, "H", 23)                                         # EM_SPU
        put(s + 28, "I", 52)                                         # one program header after the ELF header
        put(s + 42, "H", 32)
        put(s + 44, "H", 1)
        put(s + 52, "I", 1)                                          # PT_LOAD: 0x80 bytes at 0x80
        put(s + 52 + 4, "I", 0x80)
        put(s + 52 + 16, "I", 0x80)
        put(s + 52 + 20, "I", 0x80)
    return bytes(e)


ELF, SPU_ELF = make_elf(), make_elf(True)
PROG, SPU_PROG = pm.read_program(ELF), pm.read_program(SPU_ELF)
GAMES = '    Games:\n      "Test":\n        ABCD12345: [ 01.00 ]\n'


def with_key(t, key=PROG.key):
    """The text with the program's key in place of KEY, and the test game's "Games" in place of G."""
    return t.replace("KEY", key).replace("    G\n", GAMES)


def memory(elf):
    """Guest memory as the runtime loads the ELF (0xEE where nothing is)."""
    m = bytearray(b"\xee" * 0x30000)
    m[0x10000:0x11000] = elf[0x200:0x1200]
    m[0x20000:0x20100] = elf[0x1200:0x1300]
    m[0x20100:0x20200] = bytes(0x100)
    return m


def run(text, elf=ELF, prog=PROG, guard=None, title=TITLE, ver=VER):
    """The patches picked from one file, and the guest memory after the fine ones (and the copy's)."""
    patches = pm.pick([("test.yml", text)], prog, title, ver, guard)
    return patches, memory(pm.patched_copy(elf, prog, patches))


def fine(patches):
    return [p.name for p in patches if p.name and not p.why]


def rd32(m, a):
    return struct.unpack_from(">I", m, a)[0]


class Program(unittest.TestCase):
    def test_key_and_ranges(self):
        self.assertEqual(PROG.key, "PPU-20c67ffdf499d866f95b7e9a77035b941361fe47")   # as the C++ test's
        self.assertEqual(PROG.loaded, [(0x10000, 0x11000), (0x20000, 0x20200)])
        self.assertEqual(PROG.code, [(0x10000, 0x10800)])
        self.assertEqual(PROG.spu, [])
        self.assertEqual(PROG.segments, [(0x10000, 0x200, 0x1000, 0x1000), (0x20000, 0x1200, 0x100, 0x200)])
        self.assertEqual(SPU_PROG.spu, [(0x10C00, 0x10D00)])
        self.assertNotEqual(SPU_PROG.key, PROG.key)

    def test_not_an_elf(self):
        with self.assertRaises(ValueError):
            pm.read_program(b"not an elf at all, not an elf at all, not an elf at all, not an elf!")

    def test_executable_segments_when_no_sections(self):
        e = bytearray(ELF)
        struct.pack_into(">H", e, 60, 0)   # no section headers
        struct.pack_into(">Q", e, 40, 0)
        self.assertEqual(pm.read_program(bytes(e)).code, [(0x10000, 0x11000)])


class Numbers(unittest.TestCase):
    def test_number(self):
        self.assertEqual(pm.number("0x10"), (16, False))
        self.assertEqual(pm.number("010"), (8, False))
        self.assertEqual(pm.number("-7"), (7, True))
        for bad in ("08", "A", "0x", "", "1 2", "0x1g", "1_0", "99999999999999999999"):
            self.assertIsNone(pm.number(bad), bad)

    def test_integer(self):
        self.assertEqual(pm.integer("-1", 2), 0xFFFF)
        self.assertEqual(pm.integer("0xFFFF", 2), 0xFFFF)
        self.assertIsNone(pm.integer("0x10000", 2))
        self.assertIsNone(pm.integer("-129", 1))
        self.assertEqual(pm.integer("-128", 1), 0x80)

    def test_real(self):
        self.assertEqual(pm.real("1.5", True), 1.5)
        self.assertEqual(pm.real("-2", True), -2.0)
        self.assertEqual(pm.real("1e-3", False), 1e-3)
        self.assertEqual(pm.real("-.inf", True), float("-inf"))
        for bad in ("0x3F800000", "inf", "1e39", "", ".", "1e"):
            self.assertIsNone(pm.real(bad, True), bad)
        self.assertEqual(pm.real("1e39", False), 1e39)


class Reader(unittest.TestCase):
    def test_nodes(self):
        r = pm.read_patch_file('E: &a z\nA: 1 # c\nB:\n  - x\n  - [ 1, "two, 2", *a ]\nC: ~\nD: |\n  text: [\n', "t")
        self.assertEqual([k for k, _ in r.map], ["E", "A", "B", "C", "D"])
        self.assertEqual((r.at("A").kind, r.at("A").text, r.at("A").line), (pm.SCALAR, "1", 2))
        self.assertEqual(r.at("C").kind, pm.NULL)
        self.assertEqual(r.at("D").kind, pm.SCALAR)

    def test_errors(self):
        for text, line in (("A:\n  - [ be32, 0x20000, 1\n", None), ("Version: 1.2\n  bad indent: 1\nback: 2\n", 2),
                           ("- just\n- a list\n", 1), ("A: [ *nothing ]\n", 1), ('A: "\\q"\n', 1),
                           ('A: "\\u00"\n', 1), ("A: 'open\n", None)):
            with self.assertRaises(pm.PatchFileError, msg=text) as c:
                pm.read_patch_file(text, "t")
            if line:
                self.assertEqual(c.exception.line, line, text)

    def test_unreadable_file_is_one_patch(self):
        out = pm.pick([("bad.yml", "A: [ *nothing ]\n")], PROG, TITLE, VER)
        self.assertEqual(len(out), 1)
        self.assertEqual((out[0].file, out[0].name), ("bad.yml", ""))
        self.assertIn("not read: line 1: no anchor named nothing", out[0].why)

    def test_nothing_for_the_program(self):
        text = ("Version: 1.2\nPPU-1111111111111111111111111111111111111111:\n  X:\n    Patch:\n"
                "      - [ be32, 0x20000, 1 ]\n")
        self.assertEqual(run(text)[0], [])


class Writes(unittest.TestCase):
    def test_every_type(self):
        patches, m = run(with_key(
            "Version: 1.2   # the format\n"
            "\n"
            "KEY:\n"
            "  \"Data, every type\":   # a comment\n"
            "    Games:\n"
            "      \"A Game's Name # not a comment\":\n"
            "        ABCD12345: [ 01.00 ]\n"
            "    Author: someone\n"
            "    Notes: |\n"
            "      More text: - [ not, an, entry ]\n"
            "    Patch Version: 1.0\n"
            "    Patch:\n"
            "      - [ be32, 0x20010, 0x11223344 ]\n"
            "      - [ bd32, 0x20014, 0xAABBCCDD ]\n"
            "      - [ le16, 0x20018, 0x1234 ]\n"
            "      - [ be16, 0x2001A, -1 ]\n"
            "      - [ byte, 0x2001C, 0x7F ]\n"
            "      - [ bef32, 0x20020, 1.5 ]\n"
            "      - [ be64, 0x20028, 0x0102030405060708 ]\n"
            "      - [ lef64, 0x20030, 2.0 ]\n"
            "      - [ utf8, 0x20038, \"Hi\" ]\n"
            "      - [ cutf8, 0x2003A, 'Yo' ]\n"
            "      - [ be32, 0x10900, 0x3F800000 ]   # read-only data in the code segment\n"))
        self.assertEqual(fine(patches), ["Data, every type"])
        self.assertFalse(patches[0].code)
        self.assertEqual((rd32(m, 0x20010), rd32(m, 0x20014)), (0x11223344, 0xAABBCCDD))
        self.assertEqual(bytes(m[0x20018:0x2001D]), b"\x34\x12\xff\xff\x7f")
        self.assertEqual(rd32(m, 0x20020), 0x3FC00000)
        self.assertEqual(bytes(m[0x20028:0x20030]), bytes(range(1, 9)))
        self.assertEqual(bytes(m[0x20030:0x20038]), b"\0\0\0\0\0\0\0\x40")
        self.assertEqual(bytes(m[0x20038:0x2003D]), b"HiYo\0")
        self.assertEqual(rd32(m, 0x10900), 0x3F800000)

    def test_all_or_nothing(self):
        patches, m = run(with_key(
            "Version: 1.2\n"
            "KEY:\n"
            "  Outside:\n    G\n    Patch:\n      - [ be32, 0x2FFF0, 1 ]\n"
            "  Across the end:\n    G\n    Patch:\n      - [ be32, 0x201FE, 1 ]\n"
            "  A breakpoint:\n    G\n    Patch:\n      - [ bpex, 0x10100, 0 ]\n      - [ be32, 0x20010, 1 ]\n"
            "  A C++ name:\n    G\n    Patch:\n      - [ c_utf8, 0x20010, Yo ]\n"
            "  Another:\n    G\n    Patch:\n      - [ jump_link, 0x20010, 0x10000 ]\n"
            "  A number for a type:\n    G\n    Patch:\n      - [ 14, 0x20010, 1 ]\n"
            "  A decimal address:\n    G\n    Patch:\n      - [ be32, 131088, 1 ]\n"
            "  No value:\n    G\n    Patch:\n      - [ utf8, 0x20010 ]\n"
            "  A null value:\n    G\n    Patch:\n      - [ cutf8, 0x20010, ~ ]\n"
            "  Moves a file:\n    G\n    Patch:\n      - [ move_file, /dev_hdd0/a, /dev_hdd0/b ]\n"
            "  Not a number:\n    G\n    Patch:\n      - [ be16, 0x20010, 0x10000 ]\n"
            "  Fine:\n    G\n    Patch:\n      - [ be32, 0x20040, 5 ]\n"))
        self.assertEqual(fine(patches), ["Fine"])
        by = {p.name: p.why for p in patches}
        self.assertEqual(by["Outside"], "it writes at 0x0002FFF0, outside the program")
        self.assertEqual(by["Across the end"], "it writes at 0x000201FE, outside the program")
        self.assertIn("RPCS3 writes 'cutf8'", by["A C++ name"])
        self.assertIn("'bpex'", by["A breakpoint"])
        self.assertIn("which this reader doesn't know", by["A number for a type"])
        self.assertIn("isn't one (hex", by["A decimal address"])
        self.assertIn("has no value", by["No value"])
        self.assertIn("has no value", by["A null value"])
        self.assertIn("'move_file'", by["Moves a file"])
        self.assertIn("doesn't fit be16", by["Not a number"])
        self.assertEqual(rd32(m, 0x20010), 0x10111213)
        self.assertEqual(rd32(m, 0x20040), 5)

    def test_code_cave_is_stage_5c(self):
        patches, m = run(with_key(
            "Version: 1.2\n"
            "KEY:\n"
            "  A:\n    G\n    Patch:\n      - [ alloc, 0x01000000, 0x100 ]\n"
            "  B:\n    G\n    Patch:\n      - [ calloc, 0x20010, 0x100 ]\n"
            "  C:\n    G\n    Patch:\n      - [ jump, 0x20010, 0x10000 ]\n"
            "  D:\n    G\n    Patch:\n      - [ jumpl, 0x20010, 0x10000 ]\n"
            "  E:\n    G\n    Patch:\n      - [ jumpf, 0x20010, \"cellGame:x\" ]\n"))
        self.assertEqual(fine(patches), [])
        for p, t in zip(patches, ("alloc", "calloc", "jump", "jumpl", "jumpf")):
            self.assertEqual(p.why, "it uses '%s', which puts new code outside the program's code (a code cave): "
                                    "that is stage 5c, not built yet" % t)
        self.assertEqual(m[0x20010:0x20014], bytes([0x10, 0x11, 0x12, 0x13]))

    def test_code_write_is_allowed_and_marked(self):
        patches, m = run(with_key(
            "Version: 1.2\n"
            "KEY:\n"
            "  Code:\n    G\n    Patch:\n      - [ be32, 0x20010, 1 ]\n      - [ be32, 0x10100, 0x4E800020 ]\n"
            "  Edge:\n    G\n    Patch:\n      - [ be32, 0x107FC, 0x4E800020 ]\n"
            "  Just after:\n    G\n    Patch:\n      - [ be32, 0x10800, 7 ]\n"))
        self.assertEqual(fine(patches), ["Code", "Edge", "Just after"])
        self.assertEqual([p.code for p in patches], [True, True, False])
        self.assertEqual((rd32(m, 0x20010), rd32(m, 0x10100), rd32(m, 0x107FC)), (1, 0x4E800020, 0x4E800020))

    def test_straddling_write_is_refused(self):
        patches, m = run(with_key(
            "Version: 1.2\n"
            "KEY:\n"
            "  Over the end:\n    G\n    Patch:\n      - [ be32, 0x20010, 1 ]\n      - [ be32, 0x107FE, 1 ]\n"
            "  Before the start:\n    G\n    Patch:\n      - [ be64, 0xFFFC, 1 ]\n"))
        self.assertEqual(fine(patches), [])
        self.assertEqual(patches[0].why, "it writes across the end of the program's code at 0x000107FE")
        self.assertTrue(patches[0].code)
        self.assertEqual(rd32(m, 0x20010), 0x10111213)
        self.assertEqual(rd32(m, 0x107FC), 0x60000000)

    def test_spu_program_is_refused(self):
        text = with_key("Version: 1.2\nKEY:\n"
                        "  SPU:\n    G\n    Patch:\n      - [ be32, 0x10CFC, 1 ]\n"
                        "  SPU header:\n    G\n    Patch:\n      - [ byte, 0x10BFF, 1 ]\n      - [ be16, 0x10BFF, 1 ]\n"
                        "  After it:\n    G\n    Patch:\n      - [ be32, 0x10D00, 0x3F800000 ]\n", SPU_PROG.key)
        patches, m = run(text, SPU_ELF, SPU_PROG)
        self.assertEqual(fine(patches), ["After it"])
        self.assertTrue(patches[0].why.startswith("it changes the SPU program at 0x00010C00 (at 0x00010CFC)"))
        self.assertEqual((rd32(m, 0x10CFC), m[0x10BFF], rd32(m, 0x10D00)), (0, 0, 0x3F800000))

    def test_guard(self):
        def guard(addr, size):
            return "the title changes 0x00020040 itself" if addr < 0x20044 and addr + size > 0x20040 else ""
        patches, m = run(with_key(
            "Version: 1.2\nKEY:\n  Guarded:\n    G\n    Patch:\n      - [ bef32, 0x20042, 1.0 ]\n"
            "  Free:\n    G\n    Patch:\n      - [ be32, 0x20050, 3 ]\n"), guard=guard)
        self.assertEqual(fine(patches), ["Free"])
        self.assertEqual(patches[0].why, "the title changes 0x00020040 itself")
        self.assertEqual((rd32(m, 0x20040), rd32(m, 0x20050)), (0x40414243, 3))

    def test_guard_is_checked_after_the_other_refusals(self):
        seen = []
        patches, _ = run(with_key("Version: 1.2\nKEY:\n  Out:\n    G\n    Patch:\n      - [ be32, 0x2FFF0, 1 ]\n"),
                         guard=lambda a, n: seen.append(a) or "no")
        self.assertIn("outside the program", patches[0].why)
        self.assertEqual(seen, [])


class PatchedCopy(unittest.TestCase):
    def test_bytes_at_the_file_offsets_and_nothing_else(self):
        patches = pm.pick([("t.yml", with_key(
            "Version: 1.2\nKEY:\n  P:\n    G\n    Patch:\n      - [ be32, 0x10100, 0x4E800020 ]\n"
            "      - [ be16, 0x20008, 0xBEEF ]\n"))], PROG, TITLE, VER)
        out = pm.patched_copy(ELF, PROG, patches)
        self.assertEqual(len(out), len(ELF))
        self.assertEqual(out[0x300:0x304], b"\x4e\x80\x00\x20")
        self.assertEqual(out[0x1208:0x120A], b"\xbe\xef")
        diff = [i for i in range(len(ELF)) if ELF[i] != out[i]]
        self.assertEqual(diff, [0x300, 0x301, 0x303, 0x1208, 0x1209])   # (0x302 is 0 before and after)
        self.assertEqual(ELF[0x300:0x304], b"\x60\x00\x00\x00")   # (the input is not changed)

    def test_write_past_the_file_bytes_is_left_out(self):
        patches = pm.pick([("t.yml", with_key(
            "Version: 1.2\nKEY:\n  Bss:\n    G\n    Patch:\n      - [ be32, 0x20010, 1 ]\n"
            "      - [ be32, 0x20180, 7 ]\n"
            "  Edge:\n    G\n    Patch:\n      - [ be32, 0x200FE, 7 ]\n"
            "  Fine:\n    G\n    Patch:\n      - [ be32, 0x20020, 7 ]\n"))], PROG, TITLE, VER)
        self.assertEqual(fine(patches), ["Bss", "Edge", "Fine"])   # (fine until written)
        out = pm.patched_copy(ELF, PROG, patches)
        self.assertEqual(fine(patches), ["Fine"])
        self.assertIn("0x00020180", patches[0].why)
        self.assertIn("no bytes for", patches[0].why)
        self.assertEqual(out[0x1210:0x1214], bytes([0x10, 0x11, 0x12, 0x13]))   # (left out whole)
        self.assertEqual(out[0x1220:0x1224], b"\0\0\0\x07")

    def test_a_later_patch_stays(self):
        files = [("a.yml", with_key("Version: 1.2\nKEY:\n  A:\n    G\n    Patch:\n      - [ be32, 0x20010, 1 ]\n")),
                 ("b.yml", with_key("Version: 1.2\nKEY:\n  B:\n    G\n    Patch:\n      - [ be32, 0x20010, 2 ]\n"))]
        patches = pm.pick(files, PROG, TITLE, VER)
        self.assertEqual(rd32(memory(pm.patched_copy(ELF, PROG, patches)), 0x20010), 2)


class Picking(unittest.TestCase):
    PICKS = (
        "Version: 1.2\n"
        "KEY:\n"
        "  Res A:\n    G\n    Group: Res\n    Patch:\n      - [ be32, 0x20060, 1 ]\n"
        "  Res B:\n    G\n    Group: Res\n    Patch:\n      - [ be32, 0x20060, 2 ]\n"
        "  Bright, every version:\n    Games:\n      \"Test\":\n        ABCD12345: [ All ]\n"
        "    Group: Bright\n    Patch:\n      - [ be32, 0x20064, 1 ]\n"
        "  Bright, this version:\n    G\n    Group: Bright\n    Patch:\n      - [ be32, 0x20064, 2 ]\n"
        "  This game:\n    G\n    Patch:\n      - [ be32, 0x20068, 6 ]\n"
        "  Every game:\n    Games:\n      All:\n        All: [ All ]\n    Patch:\n      - [ be32, 0x20068, 5 ]\n"
        "  Another version:\n    Games:\n      \"Test\":\n        ABCD12345: [ 01.01 ]\n"
        "    Patch:\n      - [ be32, 0x2006C, 1 ]\n"
        "  Another game:\n    Games:\n      \"Other\":\n        WXYZ00000: [ 01.00 ]\n"
        "    Patch:\n      - [ be32, 0x2006C, 2 ]\n"
        "  No games:\n    Patch:\n      - [ be32, 0x2006C, 3 ]\n"
        "  All under a title:\n    Games:\n      \"Test\":\n        All: [ All ]\n"
        "    Patch:\n      - [ be32, 0x2006C, 4 ]\n")

    def test_games_and_groups(self):
        patches, m = run(with_key(self.PICKS))
        # in the order they apply: the patches for "All" before those for this game
        self.assertEqual(fine(patches), ["Every game", "Res A", "Bright, this version", "This game"])
        self.assertEqual(rd32(m, 0x20068), 6)
        self.assertEqual((rd32(m, 0x20060), rd32(m, 0x20064), rd32(m, 0x2006C)), (1, 2, 0x6C6D6E6F))
        by = {p.name: p.why for p in patches}
        self.assertEqual(by["Res B"], 'it is in the group "Res", which applies one patch: "Res A"')
        self.assertEqual(by["Bright, every version"],
                         'it is in the group "Bright", which applies one patch: "Bright, this version"')
        self.assertEqual(by["Another version"], "it is for ABCD12345 01.01, and this is ABCD12345 01.00")
        self.assertEqual(by["Another game"], "it is for WXYZ00000 01.00, and this is ABCD12345 01.00")
        self.assertTrue(by["No games"].startswith("it names no game ('Games')"))
        self.assertTrue(by["All under a title"].startswith("its 'Games' has 'All' as a title ID"))

    def test_title_not_known(self):
        patches, m = run(with_key(self.PICKS), title="", ver="")
        self.assertEqual(fine(patches), ["Every game"])
        self.assertEqual((rd32(m, 0x20068), rd32(m, 0x20060)), (5, 0x60616263))
        why = {p.name: p.why for p in patches}["This game"]
        self.assertIn("this is a game whose title ID isn't known", why.replace("it is for ABCD12345 01.00, and ", ""))

    def test_loads_anchors_configurable_values_and_the_title_key(self):
        patches, m = run(with_key(
            "Version: 1.2\n"
            "Anchors:\n"
            "  two: &two\n"
            "    - [ be32, 0x200C0, 1 ]\n"
            "    - [ be32, 0x200C4, 2 ]\n"
            "  nest: &nest\n"
            "    - [ load, *two, 0x30 ]\n"
            "  note: &note\n"
            "    \"A note on a line of its own,\n"
            "    and on the next\"\n"
            "PPU-0000000000000000000000000000000000000000:\n"
            "  Not this one:\n    G\n    Patch:\n      - [ be32, 0x20000, 9 ]\n"
            "WXYZ00000-KEY:\n"
            "  Another title's:\n    G\n    Patch:\n      - [ be32, 0x20004, 9 ]\n"
            "ABCD12345-KEY:\n"
            "  Loads:\n"
            "    G\n"
            "    Notes: *note\n"
            "    Patch:\n"
            "      - [ load, *two ]\n"
            "      - [ load, *two, 0x10 ]\n"
            "      - [ load, *nest, 0x40 ]\n"
            "  Negative:\n    G\n    Patch:\n      - [ load, *two, -0x10 ]\n"
            "  A name for an offset:\n    G\n    Patch:\n      - [ load, *two, A ]\n"
            "  Configurable:\n"
            "    G\n"
            "    Configurable Values:\n"
            "      A:\n"
            "        Type: long_range\n"
            "        Value: 7\n"
            "        Min: 0\n"
            "        Max: 10\n"
            "    Patch:\n"
            "      - [ be32, 0x20048, A ]\n"
            "      - [\n"
            "          be32, 0x2004C,\n"
            "          8 ]\n"))
        self.assertEqual(fine(patches), ["Loads", "Configurable"])
        self.assertEqual([p.name for p in patches], ["Loads", "Negative", "A name for an offset", "Configurable"])
        self.assertIn("is negative", patches[1].why)
        self.assertIn("isn't a number", patches[2].why)
        self.assertEqual((rd32(m, 0x20000), rd32(m, 0x20004)), (0x00010203, 0x04050607))
        self.assertEqual((rd32(m, 0x200C0), rd32(m, 0x200C4), rd32(m, 0x200D0), rd32(m, 0x200D4)), (1, 2, 1, 2))
        # a load in a load: its own offset only
        self.assertEqual((rd32(m, 0x200F0), rd32(m, 0x200F4), rd32(m, 0x20100)), (1, 2, 0))
        self.assertEqual((rd32(m, 0x20048), rd32(m, 0x2004C)), (7, 8))

    def test_text_numbers_escapes(self):
        patches, m = run(with_key(
            'Version: 1.2\n'
            'KEY:\n'
            '  Text:\n'
            '    G\n'
            '    Notes: a long\n'
            '      note on two lines\n'
            '    Author: "a name\n'
            '      # on two lines"\n'
            '    Patch Version: for a "big screen   # (a quote inside a plain value is text)\n'
            '    Configurable Values:\n'
            '      Hi:\n'
            '        Type: long_range\n'
            '        Value: 1\n'
            '        Min: 0\n'
            '        Max: 2\n'
            '    Patch:\n'
            '      - [ utf8, 0x20070, "\\u00e9\\x41\\U0001F600" ]\n'
            "      - [ utf8, 0x20078, Don't ]   # a comment\n"
            '      - [ utf8, 0x20080, Hi ]\n'
            '      - [ be32, 0x20084, 010 ]\n'
            '      - [ be32, 0x20088, Hi ]\n'
            "      - [ utf8, 0x2008C, 'it''s' ]\n"
            '      - [ bef32, 0x20090, .inf ]\n'
            '      - [ utf8, 0x20094, "\\xE9" ]\n'
            '  Octal 8:\n    G\n    Patch:\n      - [ be32, 0x200A0, 08 ]\n'
            '  A hex float:\n    G\n    Patch:\n      - [ bef32, 0x200A0, 0x3F800000 ]\n'
            '  Too big a float:\n    G\n    Patch:\n      - [ bef32, 0x200A0, 1e39 ]\n'
            '  Not YAML\'s inf:\n    G\n    Patch:\n      - [ bef32, 0x200A0, inf ]\n'))
        self.assertEqual(fine(patches), ["Text"])
        self.assertEqual(bytes(m[0x20070:0x20077]), b"\xc3\xa9A\xf0\x9f\x98\x80")
        self.assertEqual(m[0x20077], 0x77)
        self.assertEqual((bytes(m[0x20078:0x2007D]), bytes(m[0x20080:0x20082])), (b"Don't", b"Hi"))
        self.assertEqual((rd32(m, 0x20084), rd32(m, 0x20088), bytes(m[0x2008C:0x20090])), (8, 1, b"it's"))
        self.assertEqual((rd32(m, 0x20090), bytes(m[0x20094:0x20096])), (0x7F800000, b"\xc3\xa9"))
        self.assertEqual(rd32(m, 0x200A0), 0xA0A1A2A3)

    def test_non_ascii_names(self):
        patches, _ = run(with_key("Version: 1.2\nKEY:\n  Größe \"é\":\n    G\n    Patch:\n"
                                  "      - [ be32, 0x20050, 1 ]\n"))
        self.assertEqual(patches[0].name, "Größe \"é\"")

    def test_two_files_in_order(self):
        a = with_key("Version: 1.2\nKEY:\n"
                     "  Low:\n    G\n    Group: Res\n    Patch:\n      - [ be32, 0x200B0, 1 ]\n"
                     "  Low only:\n    G\n    Patch:\n      - [ be32, 0x200B4, 1 ]\n      - [ be32, 0x200B8, 1 ]\n")
        b = with_key("Version: 1.2\nKEY:\n"
                     "  High:\n    G\n    Group: Res\n    Patch:\n      - [ be32, 0x200BC, 2 ]\n"
                     "  High too:\n    G\n    Patch:\n      - [ be32, 0x200B8, 2 ]\n")
        patches = pm.pick([("a.yml", a), ("b.yml", b)], PROG, TITLE, VER)
        self.assertEqual([(p.file, p.name) for p in patches],
                         [("a.yml", "Low"), ("a.yml", "Low only"), ("b.yml", "High"), ("b.yml", "High too")])
        self.assertEqual(patches[0].why, 'it is in the group "Res", which applies one patch: "High" (b.yml)')
        m = memory(pm.patched_copy(ELF, PROG, patches))
        self.assertEqual((rd32(m, 0x200B0), rd32(m, 0x200B4), rd32(m, 0x200B8), rd32(m, 0x200BC)),
                         (0xB0B1B2B3, 1, 2, 2))

    def test_title_key_after_program_key(self):
        text = with_key("Version: 1.2\n"
                        "ABCD12345-KEY:\n  Title:\n    G\n    Patch:\n      - [ be32, 0x20010, 2 ]\n"
                        "KEY:\n  Program:\n    G\n    Patch:\n      - [ be32, 0x20010, 1 ]\n")
        patches, m = run(text)
        self.assertEqual([p.name for p in patches], ["Program", "Title"])
        self.assertEqual(rd32(m, 0x20010), 2)


if __name__ == "__main__":
    unittest.main()
