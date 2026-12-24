"""Mods that change the program's code (docs/184 stage 5b): a game module built from a copy of the program with the
mods' code patches in it.

The mods' patch files (patch.yml, RPCS3's format) are read by program_mods.py, the same way the game reads them at
its start (ps3recomp runtime/patch/ppu_patch.cpp). A patch that changes only data needs nothing here: the game
writes it when it starts. A patch that changes the program's code (its .text) needs the code lifted again, so:

  plan     the patches for this disc, each checked: one over an address the port hooks, replaces or reads is left
           out (the clash check), as is one that puts new code outside .text (a code cave, or the "alloc" type:
           stage 5c, not built). The patches that are left make the "patch set"; its name is the sum of their writes
           and of what the module is built from (the game's own module, the lift's tools).
  build    <data>/program_mods/<set>/: the program with the set's writes in it, the PPU steps of the lift on it
           (lift.py's loader, ppu, patches, nids: the code patches go in before the loader, so the steps after it
           read the patched program), and the compile into its own game/des_game.dll. The SPU programs and libsre
           are the game's own build's (a .text patch doesn't change them): the compile reads them from <data>/work.
  check    whether the set's module is built and current: then the game starts with it (PS3_GAME_MODULE), and the
           runtime is told which patches are in it (PS3_PATCHES_BUILT), so it writes their bytes into memory too and
           doesn't refuse them as code it can't lift.

One module per set, kept: turning a mod off and on again doesn't build again. Everything written is game-derived
and stays in the data folder.
"""
import hashlib
import json
import os
import shutil
from pathlib import Path

from . import compile as compile_step
from . import journal
from . import lift
from . import program_mods

ROOT = "program_mods"              # under the data folder
BUILT = "built.json"               # in a set's folder, written last: the set is built
BUILT_LIST = "patches.txt"         # in a set's folder: the patches in its module, for the runtime (PS3_PATCHES_BUILT)
FORMAT = 1


class Plan:
    def __init__(self):
        self.prog = None              # program_mods.Program of the game's own program
        self.patches = []             # every patch for this program, in apply order (program_mods.Patch)
        self.code = []                # the code patches that go in the module
        self.refused = []             # the patches left out, with their reasons (code or data)
        self.set = ""                 # the set's name ("" without code patches)
        self.id = ""                  # the patches' id: the program and the writes alone, the same on every PC
        self.base_module = ""         # the game's own module's sum (ready.txt), part of the set's name


def read_list(path) -> list:
    """A list of patch files, one path per line (the launcher writes it): [(name, text)], unreadable ones skipped."""
    out = []
    for line in Path(path).read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            out.append((line, Path(line).read_text(encoding="utf-8", errors="replace")))
        except OSError:
            out.append((line, None))
    return out


# ---- the clash check: addresses the port owns ----

def _des_region(src: Path):
    """scripts/des_region.py of the source tree (the disc's addresses for the US ones)."""
    import importlib.util
    spec = importlib.util.spec_from_file_location("des_region", Path(src) / "scripts" / "des_region.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _hooks(src: Path):
    """[(US address, host function)] from port/insn_hooks.txt."""
    flags = json.loads((src / "scripts" / "lift_ppu.json").read_text(encoding="utf-8"))
    out = []
    for line in lift.hooks_text(src / flags["insn_hooks"]).splitlines():
        line = line.split("#", 1)[0].strip()
        if "=" in line:
            a, f = line.split("=", 1)
            try:
                out.append((int(a.strip(), 16), f.strip()))
            except ValueError:
                pass
    return out, [(int(a, 16), f) for a, f in (o.split("=", 1) for o in flags["override_funcs"])]


def guard(src: Path, title: str, functions=None):
    """The clash check, as a program_mods guard: guard(addr, size) is "" or why the port can't take a write there.
    The addresses: port/regions/ (every address the port's code uses, hooks and data, at this disc's place), the
    instruction hooks (port/insn_hooks.txt) and the functions the port replaces whole (lift_ppu.json's
    override_funcs: their whole span, from the loader's function list when given)."""
    src = Path(src)
    reg = _des_region(src)
    table = reg.load_table(src / "port" / "regions" / "BLES00932.inc")     # every US address is in each table
    if title and title != lift.US:
        table = reg.load_table(reg.table_of(title, src))
        at = lambda us: table.get(us, reg.NOT_ON_DISC)                    # noqa: E731
    else:
        at = lambda us: us                                                # noqa: E731
    hooks, overrides = _hooks(src)
    ends = {}
    if functions:
        for f in functions:
            try:
                ends[int(f["start"], 16)] = int(f["end"], 16)
            except (KeyError, ValueError, TypeError):
                pass
    spans = []                                                            # (start, end, why)
    for us, fn in overrides:
        a = at(us)
        if a != reg.NOT_ON_DISC:
            spans.append((a, ends.get(a, a + 4),
                          f"it changes the function at 0x{a:08X}, which the port replaces with its own code ({fn})"))
    for us, fn in hooks:
        a = at(us)
        if a != reg.NOT_ON_DISC:
            spans.append((a, a + 4,
                          f"it changes the instruction at 0x{a:08X}, where the port hooks the program ({fn})"))
    for us in table:
        a = at(us)
        if a != reg.NOT_ON_DISC:
            spans.append((a, a + 4, f"it writes at 0x{a:08X}, which the port's own code reads or changes (a setting "
                                    f"may already do what this patch does)"))

    def check(addr, size):
        for s, e, why in spans:
            if addr < e and s < addr + size:
                return why
        return ""
    return check


# ---- branches into the middle of other code: a code cave ----

def _starts(functions) -> list:
    """[(start, end)] of the program's functions (the loader's list), sorted."""
    out = []
    for f in functions or ():
        try:
            out.append((int(f["start"], 16), int(f["end"], 16)))
        except (KeyError, ValueError, TypeError):
            pass
    return sorted(out)


def cave(patch, funcs, code=None) -> str:
    """Why a code patch is a code cave the lift can't follow (stage 5c), or "": a branch it writes that goes into
    the middle of another function. The lifter starts from the functions the loader finds, so code reached that way
    (the usual cave: new code written over a function nothing calls, and a branch to it) isn't lifted. `code`: the
    program's code ranges (start, end); a write outside them is data, whatever its bytes look like."""
    if not funcs:
        return ""
    import bisect
    starts = [a for a, _ in funcs]

    def owner(a):
        i = bisect.bisect_right(starts, a) - 1
        return funcs[i] if i >= 0 and funcs[i][0] <= a < funcs[i][1] else None
    for addr, b in patch.writes:
        for k in range(0, len(b) - 3):
            at = addr + k
            if at % 4 or (code and not any(lo <= at < hi for lo, hi in code)):
                continue
            w = int.from_bytes(b[k:k + 4], "big")
            op = w >> 26
            if op == 18:                                  # b, bl, ba, bla
                d = w & 0x03FFFFFC
                d -= (1 << 26) if d & 0x02000000 else 0
                to = d if w & 2 else at + d
            elif op == 16:                                # bc
                d = w & 0xFFFC
                d -= (1 << 16) if d & 0x8000 else 0
                to = d if w & 2 else at + d
            else:
                continue
            to &= 0xFFFFFFFF
            here, there = owner(at), owner(to)
            if there is None or (there != here and to != there[0]):
                return (f"it branches at 0x{at:08X} to 0x{to:08X}, inside other code (a code cave): the lift doesn't "
                        f"follow that yet, that is stage 5c")
    return ""


# ---- the plan ----

def _ready(data: Path) -> dict:
    p = data / "setup" / "ready.txt"
    out = {}
    if p.is_file():
        for line in p.read_text(encoding="utf-8").splitlines():
            if "=" in line and not line.startswith("#"):
                k, v = line.split("=", 1)
                out[k.strip()] = v.strip()
    return out


def title_of(data, sfo) -> tuple:
    """(title ID, app version) of the game set up in `data`, as the game gives them to the patch reader at its start
    (the PARAM.SFO's TITLE_ID and APP_VER; an update's, when the disc has one)."""
    data = Path(data)
    r = _ready(data)
    title, ver = lift.US, "01.00"
    for key in ("game", "update"):
        if not r.get(key):
            continue
        base = Path(r[key]) if Path(r[key]).is_absolute() else data / r[key]
        for f in (base / "PS3_GAME" / "PARAM.SFO", base / "PARAM.SFO"):
            try:
                v = sfo.parse(f.read_bytes())
            except Exception:                            # (missing, or not an SFO: the next place)
                continue
            title = v.get("TITLE_ID") or title
            ver = v.get("APP_VER") or ver
            break
    return title, ver


def _base_module(data: Path) -> str:
    """The game's own module's SHA-256: ready.txt's, else the file's own (a ready.txt from before it had the sum),
    so that a new build of the game always names a new set."""
    r = _ready(data)
    if r.get("module_sha256"):
        return r["module_sha256"]
    f = data / r.get("module", "game/" + _module_name())
    h = hashlib.sha256()
    try:
        with open(f, "rb") as fh:
            for block in iter(lambda: fh.read(1 << 20), b""):
                h.update(block)
    except OSError:
        return ""
    return h.hexdigest()


def plan(data, files, title=lift.US, app_ver="01.00", src=lift.SRC) -> Plan:
    """The patch set for these patch files ([(name, text)], lowest mod first) on the game set up in `data`."""
    data, src = Path(data), Path(src)
    p = Plan()
    elf = (data / "inputs" / lift.EBOOT).read_bytes()
    p.prog = program_mods.read_program(elf)
    functions = None
    fj = data / "work" / "loader" / "EBOOT.functions.json"
    if fj.is_file():
        functions = json.loads(fj.read_text(encoding="utf-8"))
    g = guard(src, title, functions)
    readable = [(n, t) for n, t in files if t is not None]
    p.patches = program_mods.pick(readable, p.prog, title or lift.US, app_ver, guard=g)
    for n, t in files:
        if t is None:
            p.refused.append(program_mods.Patch(n, "", [], "the file can't be read", False))
    funcs = _starts(functions)
    for x in p.patches:
        if not x.why and x.code:
            x.why = cave(x, funcs, p.prog.code)
    # The writes the copy can't take (past a segment's file bytes) leave their patch out here, before the set is
    # named, so that the set and its list are what is built.
    program_mods.patched_copy(elf, p.prog, [x for x in p.patches if x.code and not x.why])
    for x in p.patches:
        if x.why:
            p.refused.append(x)
        elif x.code:
            p.code.append(x)
    p.base_module = _base_module(data) if p.code else ""
    if p.code:
        writes = "".join(f"{addr:08x}:{b.hex()}\n" for x in p.code for addr, b in x.writes)
        # The id: the program and the writes alone, the same on every PC (the co-op mods warning shows it). The set:
        # the id and this PC's build of the game and setup's tools too, so a new version builds again.
        p.id = hashlib.sha256(f"{p.prog.key}\n{writes}".encode()).hexdigest()[:16]
        p.set = hashlib.sha256(f"format {FORMAT}\n{p.prog.key}\n{p.base_module}\n{lift.toolset(src)}\n{writes}"
                               .encode()).hexdigest()[:16]
    return p


def folder(data, name) -> Path:
    return Path(data) / ROOT / name


def built(data, p: Plan) -> bool:
    """The set's module is there, and from these patches on this build of the game."""
    if not p.set:
        return False
    d = folder(data, p.set)
    try:
        b = json.loads((d / BUILT).read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return False
    m = d / b.get("module", "")
    return b.get("format") == FORMAT and b.get("set") == p.set and m.is_file() and m.stat().st_size == b.get("size")


def check(data, files, title=lift.US, app_ver="01.00", src=lift.SRC) -> dict:
    """What the launcher needs: {"code": n code patches, "set", "built", "module", "list" (PS3_PATCHES_BUILT),
    "refused": [{"file", "patch", "why"}], "minutes": [low, high]}."""
    data = Path(data)
    p = plan(data, files, title, app_ver, src)
    d = folder(data, p.set) if p.set else None
    out = {"code": len(p.code), "set": p.set, "id": p.id, "built": built(data, p),
           "module": str(d / "game" / _module_name()) if d else "", "list": str(d / BUILT_LIST) if d else "",
           "patches": [{"file": x.file, "patch": x.name} for x in p.code],
           "refused": [{"file": x.file, "patch": x.name, "why": x.why} for x in p.refused],
           "minutes": list(estimate(data))}
    if d and out["built"]:
        b = json.loads((d / BUILT).read_text(encoding="utf-8"))
        out["module"] = str(d / b["module"])
        # The set is its writes: the same writes from a file moved or renamed, or a patch renamed, use the same build,
        # and the runtime's list (PS3_PATCHES_BUILT) names them as they are now.
        listed = _list_text(p)
        try:
            same = (d / BUILT_LIST).read_text(encoding="utf-8") == listed
        except OSError:
            same = False
        if not same:
            try:
                (d / BUILT_LIST).write_text(listed, encoding="utf-8", newline="\n")
            except OSError:
                pass                                     # (the runtime then leaves the code's bytes as they were)
    return out


def _module_name() -> str:
    """The game module's file name on this system (the build description's, as compile.py names it)."""
    try:
        return json.loads(Path(compile_step.DESC).read_text(encoding="utf-8")).get("dll", "des_game.dll")
    except (OSError, ValueError):
        return "des_game.dll"


def _list_text(p: Plan) -> str:
    """The runtime's list of the code patches in a set's module: "<file>TAB<patch name>" a line."""
    return "".join(f"{x.file}\t{x.name}\n" for x in p.code)


def check_lines(out: dict) -> str:
    """check()'s answer as the launcher reads it (port/ui/src/program_mods.cpp): one "key=value" a line; a patch
    built in as "patch=<file>TAB<name>", one left out as "refused=<file>TAB<name>TAB<why>"; "error=..." alone when
    the check itself failed."""
    if "error" in out:
        return "error=%s\n" % " ".join(str(out["error"]).split())
    clean = lambda v: " ".join(str(v).replace("\t", " ").split())  # noqa: E731
    lines = ["code=%d" % out["code"], "set=" + (out["set"] or ""), "id=" + (out.get("id") or ""),
             "built=%d" % (1 if out["built"] else 0),
             "module=" + out["module"], "list=" + out["list"], "minutes=%d %d" % tuple(out["minutes"])]
    lines += ["patch=%s\t%s" % (clean(x["file"]), clean(x["patch"])) for x in out["patches"]]
    lines += ["refused=%s\t%s\t%s" % (clean(x["file"]), clean(x["patch"]), clean(x["why"])) for x in out["refused"]]
    return "\n".join(lines) + "\n"


def estimate(data) -> tuple:
    """Minutes the build takes on this PC, low and high, from the game's own setup run (its journal's times): the PPU
    steps of the lift and the compile, which a set does again; else a figure for a slow PC."""
    try:
        steps = json.loads((Path(data) / "setup" / "journal.json").read_text(encoding="utf-8"))["steps"]
        span = lambda names: max(steps[n]["end"] for n in names) - min(steps[n]["start"] for n in names)  # noqa
        secs = span(["loader", "ppu", "patches", "nids"])
        secs += span([n for n in steps if n.startswith("cc:")] + ["link"])
    except (OSError, ValueError, KeyError, TypeError):
        secs = 0
    if secs <= 0:
        return (10, 30)
    m = max(1, round(secs / 60))
    return (m, max(m + 2, round(m * 1.5)))


# ---- the build ----

class _SetCompile(compile_step.Compile):
    """The compile of a set: its own lift of the PPU code ({work}/recomp) and its own objects and module, with the
    game's own build's SPU programs and libsre ({work}/spu, {work}/libsre, {work}/gen)."""

    def __init__(self, set_dir: Path, base: Path, jr, cc, ld, **kw):
        self.recomp = Path(set_dir) / "work" / "recomp"
        super().__init__(set_dir, jr, cc, ld, **kw)
        self.work = Path(base) / "work"

    def expand(self, s: str, pattern: bool = False) -> str:
        if "{work}/recomp" in s:
            q = __import__("glob").escape if pattern else (lambda x: x)
            s = s.replace("{work}/recomp", q(self.recomp.as_posix()))
        return super().expand(s, pattern)


def build(data, p: Plan, title=lift.US, src=lift.SRC, jobs=0, progress=None, memory=None, cc=None, ld=None) -> Path:
    """Build the set's module (the module's docstring); returns its path. Resumes where it stopped (its own
    journal)."""
    data, src = Path(data), Path(src)
    if not p.set:
        raise journal.StepFailed("program-mods", "no patch changes the program's code")
    d = folder(data, p.set)
    (d / "setup").mkdir(parents=True, exist_ok=True)
    (d / BUILT).unlink(missing_ok=True)
    elf = (data / "inputs" / lift.EBOOT).read_bytes()
    out = program_mods.patched_copy(elf, p.prog, p.code)
    eboot = d / "inputs" / lift.EBOOT
    eboot.parent.mkdir(parents=True, exist_ok=True)
    if not eboot.is_file() or eboot.read_bytes() != out:
        tmp = eboot.with_name(eboot.name + ".tmp")
        tmp.write_bytes(out)
        os.replace(tmp, eboot)
    sha = hashlib.sha256(out).hexdigest()
    jr = journal.Journal(d / "setup" / "journal.json")
    lf = lift.Lift(d, jr, src=src, workers=jobs, progress=progress)
    lf._ppu_steps(eboot, sha, title or lift.US)
    # libsre's image, which the module reads at its start from beside it (lift.py: "@module/../work/libsre/...")
    img = data / "work" / "libsre" / "libsre_image.bin"
    libsre = (data / "work" / "libsre" / "lifted" / "ppu_recomp.c").is_file() and img.is_file()
    if libsre:
        dst = d / "work" / "libsre" / "libsre_image.bin"
        dst.parent.mkdir(parents=True, exist_ok=True)
        if not dst.is_file() or dst.stat().st_size != img.stat().st_size:
            shutil.copyfile(img, dst)
    cc_, ld_ = compile_step.toolchain(data, cc, ld)
    module = _SetCompile(d, data, jr, cc_, ld_, src=src, jobs=jobs, progress=progress, memory=memory,
                         libsre=libsre).run_all()
    (d / BUILT_LIST).write_text(_list_text(p), encoding="utf-8", newline="\n")
    rec = {"format": FORMAT, "set": p.set, "program": p.prog.key, "base_module": p.base_module,
           "module": Path(os.path.relpath(module, d)).as_posix(), "size": Path(module).stat().st_size,
           "patches": [{"file": x.file, "patch": x.name, "writes": len(x.writes)} for x in p.code]}
    tmp = d / (BUILT + ".tmp")
    tmp.write_text(json.dumps(rec, indent=1), encoding="utf-8")
    os.replace(tmp, d / BUILT)
    return Path(module)
