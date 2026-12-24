"""Tests for the build of mods that change the program's code (des_setup/program_build.py): the clash check against
the port's own hooks and addresses, the code-cave check, the launcher's answer, the time estimate and the set's
compile paths. No game data: the clash check reads this tree's tables, the rest made-up values.

  cd tools/setup && python -m unittest tests.test_program_build
"""
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from des_setup import journal, lift  # noqa: E402
from des_setup import program_build as pb  # noqa: E402
from des_setup import program_mods as pm  # noqa: E402


def patch(writes, name="p"):
    return pm.Patch("mod.yml", name, [(a, bytes(b)) for a, b in writes], code=True)


def be32(w):
    return w.to_bytes(4, "big")


class Clash(unittest.TestCase):
    """guard(): a write over a port hook, a function the port replaces, or an address the port's code uses."""

    @classmethod
    def setUpClass(cls):
        cls.hooks, cls.overrides = pb._hooks(lift.SRC)
        cls.check = staticmethod(pb.guard(lift.SRC, lift.US))

    def test_tables_read(self):
        self.assertTrue(self.hooks, "port/insn_hooks.txt gave no hooks")
        self.assertTrue(self.overrides, "lift_ppu.json gave no override_funcs")

    def test_hook(self):
        at, fn = self.hooks[0]
        why = self.check(at, 4)
        self.assertIn("where the port hooks the program", why)
        self.assertIn(f"0x{at:08X}", why)
        # A write that only overlaps the hooked instruction's last byte is a clash too.
        self.assertTrue(self.check(at - 3, 4))

    def test_override(self):
        at, fn = self.overrides[0]
        self.assertIn("which the port replaces with its own code", self.check(at, 4))
        self.assertIn(fn, self.check(at, 4))

    def test_override_whole_function(self):
        at, _ = self.overrides[0]
        check = pb.guard(lift.SRC, lift.US, [{"start": f"0x{at:X}", "end": f"0x{at + 0x40:X}"}])
        self.assertIn("replaces with its own code", check(at + 0x20, 4))
        self.assertNotIn("replaces with its own code", check(at + 0x40, 4))   # (past its end)

    def test_free_place(self):
        # Some word of the code is free of the port's addresses, and the check says nothing there.
        a = 0x10200
        while self.check(a, 4) and a < 0x20000:
            a += 4
        self.assertLess(a, 0x20000)
        self.assertEqual(self.check(a, 4), "")


class Cave(unittest.TestCase):
    """cave(): a written branch into the middle of another function (or nowhere) is stage 5c."""

    FUNCS = [(0x1000, 0x1100), (0x2000, 0x2080)]

    def test_no_branch(self):
        self.assertEqual(pb.cave(patch([(0x1010, be32(0x60000000))]), self.FUNCS), "")   # nop

    def test_branch_in_own_function(self):
        # b +0x20 at 0x1010 -> 0x1030
        self.assertEqual(pb.cave(patch([(0x1010, be32(0x48000020))]), self.FUNCS), "")

    def test_call_to_function_start(self):
        # bl 0x2000 from 0x1010: +0xFF0
        self.assertEqual(pb.cave(patch([(0x1010, be32(0x48000FF1))]), self.FUNCS), "")

    def test_branch_into_other_function(self):
        # b 0x2010 from 0x1010: +0x1000
        why = pb.cave(patch([(0x1010, be32(0x48001000))]), self.FUNCS)
        self.assertIn("code cave", why)
        self.assertIn("stage 5c", why)
        self.assertIn("0x00002010", why)

    def test_branch_to_nowhere(self):
        # b 0x1800 from 0x1010 (between the functions): +0x7F0
        self.assertIn("code cave", pb.cave(patch([(0x1010, be32(0x480007F0))]), self.FUNCS))

    def test_backwards_bc(self):
        # bc 12,2,-0x10 at 0x1020 -> 0x1010 (own function): BO=12 BI=2, BD=-16
        w = (16 << 26) | (12 << 21) | (2 << 16) | (0x10000 - 0x10)
        self.assertEqual(pb.cave(patch([(0x1020, be32(w))]), self.FUNCS), "")

    def test_absolute_branch(self):
        # ba 0x2040 (inside the second function, not its start)
        self.assertIn("code cave", pb.cave(patch([(0x1010, be32(0x48002042))]), self.FUNCS))

    def test_no_function_list(self):
        self.assertEqual(pb.cave(patch([(0x1010, be32(0x48001000))]), []), "")

    def test_data_that_looks_like_a_branch(self):
        # a table value 0x48001000 written outside the code ranges is data, not a branch
        code = [(0x1000, 0x3000)]
        self.assertEqual(pb.cave(patch([(0x8010, be32(0x48001000))]), self.FUNCS, code), "")
        self.assertIn("code cave", pb.cave(patch([(0x1010, be32(0x48001000))]), self.FUNCS, code))


class BaseModule(unittest.TestCase):
    """_base_module(): ready.txt's sum, else the module file's own."""

    def test_sum_or_file(self):
        import hashlib
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            (d / "setup").mkdir()
            (d / "game").mkdir()
            (d / "game" / "m.dll").write_bytes(b"module")
            (d / "setup" / "ready.txt").write_text("module=game/m.dll\n", encoding="utf-8")
            self.assertEqual(pb._base_module(d), hashlib.sha256(b"module").hexdigest())
            (d / "setup" / "ready.txt").write_text("module=game/m.dll\nmodule_sha256=abc\n", encoding="utf-8")
            self.assertEqual(pb._base_module(d), "abc")
            (d / "setup" / "ready.txt").write_text("module=game/none.dll\n", encoding="utf-8")
            self.assertEqual(pb._base_module(d), "")


class Answer(unittest.TestCase):
    """check_lines(): what the launcher reads (port/ui/src/program_mods.cpp)."""

    OUT = {"code": 1, "set": "0123456789abcdef", "id": "fedcba9876543210", "built": False, "module": "C:/d/m.dll",
           "list": "C:/d/patches.txt",
           "patches": [{"file": "C:/mods/a.yml", "patch": "Wide\tview"}],
           "refused": [{"file": "C:/mods/a.yml", "patch": "Cave", "why": "it uses 'alloc',\nthat is stage 5c"}],
           "minutes": [5, 8]}

    def test_lines(self):
        lines = pb.check_lines(self.OUT).splitlines()
        self.assertEqual(lines[:7], ["code=1", "set=0123456789abcdef", "id=fedcba9876543210", "built=0",
                                     "module=C:/d/m.dll", "list=C:/d/patches.txt", "minutes=5 8"])
        self.assertEqual(lines[7], "patch=C:/mods/a.yml\tWide view")
        self.assertEqual(lines[8], "refused=C:/mods/a.yml\tCave\tit uses 'alloc', that is stage 5c")
        self.assertEqual(len(lines), 9)

    def test_error(self):
        self.assertEqual(pb.check_lines({"error": "no\nELF"}), "error=no ELF\n")


class Estimate(unittest.TestCase):
    def test_from_journal(self):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "setup").mkdir()
            steps = {"loader": {"start": 0, "end": 10}, "ppu": {"start": 10, "end": 70}, "patches": {"start": 70,
                     "end": 75}, "nids": {"start": 75, "end": 80}, "cc:ppu": {"start": 100, "end": 300},
                     "link": {"start": 300, "end": 340}}
            (Path(d) / "setup" / "journal.json").write_text(json.dumps({"steps": steps}), encoding="utf-8")
            self.assertEqual(pb.estimate(d), (5, 8))     # 80 s + 240 s = 320 s: about 5 minutes

    def test_without_journal(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertEqual(pb.estimate(d), (10, 30))


class SetPaths(unittest.TestCase):
    """_SetCompile: the set's own lift and objects, the game's build's SPU programs and libsre."""

    def test_expand(self):
        with tempfile.TemporaryDirectory() as d:
            base, s = Path(d) / "base", Path(d) / "base" / "program_mods" / "x[1]"
            jr = journal.Journal(Path(d) / "j.json")
            c = pb._SetCompile(s, base, jr, "cc", "ld")
            self.assertEqual(c.expand("{work}/recomp/a.cpp"), (s / "work" / "recomp").as_posix() + "/a.cpp")
            self.assertIn("x[[]1]", c.expand("{work}/recomp/*.cpp", pattern=True))
            self.assertEqual(Path(c.expand("{work}/spu/a.cpp")), base / "work" / "spu" / "a.cpp")
            self.assertEqual(c.objdir, s / "build" / "obj")
            self.assertEqual(c.out, s / "game")


if __name__ == "__main__":
    unittest.main()
