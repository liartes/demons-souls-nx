#!/usr/bin/env python3
"""lift_game.py: translates your decrypted EBOOT to the C++ the port is compiled from, in work/.

  python3 tools/lift_game.py <EBOOT.elf> [--work work] [-j N]

The European disc's (BLES00932 1.00), decrypted with your own RPCS3. Everything it writes is made from your game: it stays on
your computer (.gitignore leaves work/ out, tools/check_repo.py refuses it). Needs capstone (third_party/ps3recomp/requirements.txt).

  loader    third_party/ps3recomp/tools/ppu_loader.py         the functions and the imports
  ppu       third_party/ps3recomp/tools/ppu_lifter.py         work/recomp, with Soulbrandt's hooks at this disc's addresses
  patches   apply_boot_patches.py, then this port's own       heap_patch, ring_wake_patch, thread_patch, native_patch
  spu       third_party/soulbrandt/scripts/build_spu.py       work/spu: 12 images and 2 jobs, each checked by its fingerprint
            tools/spu_fx_share_patch.py, tools/spu_cut_patch.py
"""
import argparse, hashlib, importlib.util, json, os, pathlib, shutil, subprocess, sys, time

ROOT = pathlib.Path(__file__).resolve().parent.parent
PS3 = ROOT / "third_party" / "ps3recomp"
SB = ROOT / "third_party" / "soulbrandt"
TITLE = "BLES00932"
EBOOT_SHA256 = "ad67e0b852faa2b459a2344f80dbae21ce3c92263ebea67c643231c653e30ed3"


def run(name, script, *args):
    t = time.time()
    r = subprocess.run([sys.executable, "-X", "utf8", str(script), *map(str, args)], cwd=ROOT, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True, errors="replace")
    if r.returncode:
        sys.exit("%s failed (%d):\n%s" % (name, r.returncode, "\n".join(r.stdout.splitlines()[-25:])))
    print("%-22s %4.0f s" % (name, time.time() - t), flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("eboot", type=pathlib.Path)
    ap.add_argument("--work", type=pathlib.Path, default=ROOT / "work")
    ap.add_argument("-j", type=int, default=os.cpu_count() or 4)
    a = ap.parse_args()
    eboot, w = a.eboot.resolve(), a.work.resolve()
    if not eboot.is_file():
        sys.exit("%s: no such file" % eboot)
    got = hashlib.sha256(eboot.read_bytes()).hexdigest()
    if got != EBOOT_SHA256:
        sys.exit("%s is not the decrypted EBOOT of %s 1.00\n  its SHA-256: %s\n  expected:    %s" % (eboot, TITLE, got, EBOOT_SHA256))
    if importlib.util.find_spec("capstone") is None:
        sys.exit("capstone is missing: python3 -m pip install -r third_party/ps3recomp/requirements.txt")

    spec = importlib.util.spec_from_file_location("des_region", SB / "scripts" / "des_region.py")
    region = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(region)
    table = region.load_table(SB / "port" / "regions" / (TITLE + ".inc"))
    flags = json.loads((SB / "scripts" / "lift_ppu.json").read_text(encoding="utf-8"))

    for d in ("loader", "recomp", "spu", "spu_images", "spu_jobs"):
        shutil.rmtree(w / d, ignore_errors=True)
    (w / "loader").mkdir(parents=True)
    hooks = w / "loader" / "insn_hooks.txt"
    # des_ring_done_wait is listed at the European address, not the US one: tools/ring_wake_patch.py puts it in below
    listed = [x for x in (SB / flags["insn_hooks"]).read_text(encoding="utf-8").split("\n") if "=des_ring_done_wait" not in x]
    hooks.write_text(region.insn_hooks("\n".join(listed), table), encoding="utf-8")

    run("loader", PS3 / "tools" / "ppu_loader.py", eboot, "-o", w / "loader")
    run("ppu", PS3 / "tools" / "ppu_lifter.py", eboot, "--functions", w / "loader" / "EBOOT.functions.json",
        "--hle-stubs", w / "loader" / "EBOOT.imports.json", "--override-funcs", ",".join(region.override_funcs(flags["override_funcs"], table)),
        "--insn-hooks", "@" + str(hooks), *(["--shadow-stack"] if flags.get("shadow_stack") else []),
        "--chunk-lines", flags["chunk_lines"], "--output", w / "recomp", "-j", a.j)
    run("apply_boot_patches", SB / "scripts" / "apply_boot_patches.py", w / "recomp", "--title", TITLE)
    for p in ("heap_patch", "ring_wake_patch", "thread_patch", "native_patch"):
        run(p, ROOT / "tools" / (p + ".py"), w / "recomp")
    spu = ("--elf-dir", w / "spu_images", "--job-dir", w / "spu_jobs", "--ps3recomp", PS3, "--out-dir", w / "spu")
    run("spu", SB / "scripts" / "build_spu.py", "--eboot", eboot, *spu, "-j", a.j)
    for p in ("spu_fx_share_patch", "spu_cut_patch"):
        run(p, ROOT / "tools" / (p + ".py"), w / "spu")
    print("%d PPU chunks, %d SPU images and jobs in %s" % (len(list((w / "recomp").glob("ppu_recomp_*.cpp"))),
                                                          len(list((w / "spu").glob("*/spu_recomp.c"))), w))


if __name__ == "__main__":
    main()
