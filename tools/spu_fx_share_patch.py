#!/usr/bin/env python3
"""spu_fx_share_patch.py [work/spu]: puts spu_fx_share_hook.c (the particles on two threads) in the lift of images spu_0004 and spu_0005.

Two calls in region 0x4768 of each: before the loop 0x4958, and at 0x5638, at the end of a batch. The file's number of lines does
not change (blank lines or nops of the same region make room), as GCC's profile finds a function by its name and its line. To run
again after a lift; does not do again what is done.
"""
import pathlib, sys

HELPERS = '#include "../../runtime/spu/spu_helpers.h"\n'
NOP = "        /* nop */;\n"
for image in ("spu_0004_at_0178CC00", "spu_0005_at_0179CD00"):
    f = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "work/spu") / image / "spu_recomp.c"
    s = f.read_text()
    if "spu_hook_fx_share" in s: print(f"{f}: already there"); continue
    lines = s.count("\n")
    for a, b in ((HELPERS + "\n\n", HELPERS + "int spu_hook_fx_share(spu_context* ctx);   /* tools/spu_fx_share_patch.py */\nint spu_hook_fx_more(spu_context* ctx);\n"),
                 (NOP + "loc_00004958:\n", "        if (spu_hook_fx_share(ctx)) goto loc_00004958;\nloc_00004958:\n"),
                 ("loc_00005638:\n", "loc_00005638:\n        switch (spu_hook_fx_more(ctx)) { case 0: break; case 1: goto loc_00004958; case 2: SPU_RET(ctx); case 3: goto loc_00005610; }\n")):
        if s.count(a) != 1: sys.exit(f"spu_fx_share_patch: {f} : {s.count(a)} times, not once: {a[:80]!r}")
        s = s.replace(a, b)
    i = s.index("loc_00005644:\n"); j = s.index(NOP, i); s = s[:j] + s[j + len(NOP):]
    if s.count("\n") != lines: sys.exit(f"spu_fx_share_patch: {f} : the number of lines changed")
    f.write_text(s); print(f"{f}: put in")
