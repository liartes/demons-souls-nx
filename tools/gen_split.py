#!/usr/bin/env python3
"""What Soulbrandt's port/CMakeLists.txt generates for DES_SPLIT, for this build.

  gen_split.py PORT PS3RECOMP SPU_DIR OUT

OUT/des_game_title_funcs.h: the port functions the lifted code calls by name (the function overrides and
the instruction hooks). OUT/spu_workloads.cpp: the SPU table without its static constructor, as the
module's init hands its registration to the host. Files are rewritten only when their text changes.
"""
import json
import pathlib
import re
import sys

port, ps3, spu, out = map(pathlib.Path, sys.argv[1:5])
out.mkdir(parents=True, exist_ok=True)


def write(path, text):
    if not path.exists() or path.read_text() != text:
        path.write_text(text)


fns = []
for o in json.loads((port.parent / "scripts/lift_ppu.json").read_text())["override_funcs"]:
    fns += re.findall(r"=\s*([A-Za-z_]\w*)\s*$", o)
for line in (port / "insn_hooks.txt").read_text().splitlines():
    fns += re.findall(r"^\s*0x[0-9A-Fa-f]+\s*=\s*([A-Za-z_]\w*)", line)
fns = list(dict.fromkeys(fns))
write(out / "des_game_title_funcs.h",
      "#pragma once\n#define DES_GAME_TITLE_FUNCS(X)" + "".join(" \\\n    X(%s)" % f for f in fns) + "\n")

text = (spu / "_gen/spu_workloads.cpp").read_text()
text = text.replace("__attribute__((constructor)) static void des_spu_autoreg(void)",
                    "[[maybe_unused]] static void des_spu_autoreg(void)")
text = text.replace('#include "../../runtime/spu/', '#include "%s/runtime/spu/' % ps3)
if "constructor" in text:
    sys.exit("spu_workloads.cpp still has a static constructor")
write(out / "spu_workloads.cpp", text)

hooks = set(re.findall(r'"0x[0-9A-Fa-f]+(?:-0x[0-9A-Fa-f]+)?=([A-Za-z_]\w*)"', (port.parent / "scripts/build_spu.py").read_text()))
missing = [h for h in sorted(hooks) if "X(%s)" % h not in (ps3 / "include/ps3emu/game_module.h").read_text()]
if missing:
    sys.exit("PS3_GAME_HOST_FUNCS lacks " + ", ".join(missing))
print("split: %d port functions for the lift" % len(fns))
