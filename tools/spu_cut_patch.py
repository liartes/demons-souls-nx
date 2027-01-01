#!/usr/bin/env python3
"""spu_cut_patch.py [work/spu]: the lines of the hooks of spu_dma_hook.c, taken back in the lift of the images that have them.

The lifter adds two lines a hook, a declaration and a test, and GCC's profile finds the functions further down the file by their
line: a blank line before the function and a branch hint inside it, which do nothing, make room. To run again after a lift; does not
do again what is done.
"""
import pathlib, re, sys

HINT = "        /* branch hint (ignored) */;\n"
MARK = "   /* --native-hook, tools/spu_cut_patch.py */\n"
for f in sorted(pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "work/spu").glob("*/spu_recomp.c")):
    s = f.read_text(); n = 0
    for h in ("spu_hook_dma_cut", "spu_hook_dma_cut_lsa"):
        d = "\n\nint %s(spu_context* ctx);   /* --native-hook */\n" % h
        if d not in s: continue
        lines = s.count("\n")
        if s.count(d) != 1: sys.exit(f"spu_cut_patch: {f}: {h} declared {s.count(d)} times")
        i = s.index(d); s = s[:i] + "\nint %s(spu_context* ctx);" % h + MARK + s[i + len(d):]
        a = s.index("if (%s(ctx)) { SPU_RET(ctx); }\n" % h, i); j = s.index(HINT, a)
        if re.search(r"^\}", s[a:j], re.M): sys.exit(f"spu_cut_patch: {f}: no branch hint in the function of {h}")
        s = s[:j] + s[j + len(HINT):]; n += 1
        if s.count("\n") != lines - 2: sys.exit(f"spu_cut_patch: {f}: the number of lines is wrong")
    if n: f.write_text(s); print(f"{f}: {n} put right")
