#!/usr/bin/env python3
"""Put the des_ring_done_wait instruction hook (port/insn_hooks.txt, 0x00ACCB08) into a lift made before it.

  ring_wake_patch.py [work/recomp]

A lift that reads insn_hooks.txt emits it itself, and this then changes nothing. Idempotent.
"""
import pathlib
import re
import sys

d = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "work/recomp")
CALL = "        des_ring_done_wait(ctx, 0x00ACCB08u);  /* INSN HOOK -> host */\n"
DECL = 'extern "C" void des_ring_done_wait(ppu_context* ctx, uint32_t addr); /* insn hook host impl */\n'
for f in sorted(d.glob("ppu_recomp_*.cpp")):
    s = f.read_text()
    if "void func_00ACCA20(ppu_context* ctx) {" not in s:
        continue
    if "des_ring_done_wait(ctx" in s:
        print(f"{f.name}: already there")
        break
    start = s.index("void func_00ACCA20(ppu_context* ctx) {")
    body_end = s.index("\n}\n", start)
    body = s[start:body_end]
    store = "        vm_write32(ctx->gpr[27] + 0x80, ctx->gpr[0]);\n"
    branch = "        if ((!(ctx->crf[7] & 2))) goto loc_00ACCB28;\n"
    if body.count(store + branch) != 1:
        sys.exit("func_00ACCA20 is not the lift this patch knows")
    body = body.replace(store + branch, store + CALL + branch)
    s = s[:start] + body + s[body_end:]
    m = re.search(r"/\* --insn-hooks host functions called in this file.*\n", s)
    if m:
        s = s[:m.end()] + DECL + s[m.end():]
    else:
        first = s.index("\nvoid func_")
        s = s[:first + 1] + "/* --insn-hooks host functions called in this file */\n" + DECL + "\n" + s[first + 1:]
    f.write_text(s)
    print(f"{f.name}: des_ring_done_wait at 0x00ACCB08")
    break
else:
    sys.exit("func_00ACCA20 not found")
