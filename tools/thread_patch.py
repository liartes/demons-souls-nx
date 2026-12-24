#!/usr/bin/env python3
"""thread_patch.py [work/recomp] [--shadows]: the PS3's division into threads, looked at again for the Switch (European disc).

1. FXHGDrawEntityTracer (DES_FXHG_INLINE). func_014A27F0 (HighGraphics, once an image) waits for the event "done"
   (object+0x16038), swaps the double buffer (byte object+0x122A60), clears "done" and sets "work" (object+0x16028); the
   thread func_014AAF18 then goes through the buffer put aside (func_014A6450 an element, plain computing) and sets "done".
   That is 0.07 ms of work an image, and HighGraphics waited 3.1 ms for it, as each wake waits for a core. The loop, copied
   as it is in the lift into func_014AAF18_body, is called by HighGraphics in place of the two events: "done" stays set, and
   the thread sleeps until the game stops.
2. The SPU tasks of Havok and of the characters (DES_HAVOK_TASKS). The physics object keeps their number at +0x6E (4);
   buffers, tables and the ends waited for follow from it. func_001D3CF0, which makes them, asks the host for it first.
3. The characters' SPU tasks (DES_CHR_INLINE). func_00297748 and func_00299488 start them (func_003CB520), then wait for their
   ends (func_003CB440) with nothing in between; each waited 1 to 4 ms for a free core. The thread that starts them keeps one
   and runs it itself just before it waits.
   The player's character (DES_PC_INLINE): the main thread starts two tasks the same way in func_00250008 and waits for them in
   func_0024F338, which func_00349CB8 and func_00250410 always call after it; what it kept runs as func_0024F338 begins
   (even if that one does not wait: a kept task must never stay).
4. The models drawn (DES_CULL*, src/platform/nx_des_cull.c). func_000F4488 (entity, context, subset) asks the host first; on a
   1 it returns at once, as it does for a pass the entity is not in. func_000F98C8 does the same for each mesh of the model,
   where its own mask test is; with --shadows, func_000F87F8 too for the shadow map's (desnx_cull_shadow).

The host reads the settings (src/platform/nx_des_threads.c). To run again after each lift; changes nothing that is done.
"""
import pathlib, sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SHADOWS = "--shadows" in sys.argv   # the shadow map's meshes too: tried on 2026-12-22, left out since
ARGS = [x for x in sys.argv[1:] if x != "--shadows"]
LIFT = pathlib.Path(ARGS[0]) if ARGS else ROOT / "work" / "recomp"
MARK = "/* desnx thread_patch.py */\n"
MARK3 = "/* desnx thread_patch.py: characters */\n"
MARK7 = "/* desnx thread_patch.py: player */\n"
MARK4 = "/* desnx thread_patch.py: models */\n"
MARK5 = "/* desnx thread_patch.py: meshes */\n"
MARK6 = "/* desnx thread_patch.py: shadows */\n"
HEAD = "void func_%s(ppu_context* ctx) {\n"


def function(s, a):
    h = "\n" + HEAD % a
    if s.count(h) != 1:
        sys.exit(f"thread_patch: func_{a} is not there exactly once")
    i = s.index(h) + 1
    return i, s.index("\n}\n", i) + 3


def after(body, line, add, a):
    if body.count(line) != 1:
        sys.exit(f"thread_patch: func_{a} is not the lift this patch knows ({line.strip()[:60]})")
    return body.replace(line, line + add)


def fxhg(s):
    i, j = function(s, "014AAF18")
    w = s[i:j]
    start = "        ctx->lr = 0x014AAFA8; func_01181F30(ctx); DRAIN_TRAMPOLINE(ctx);\n        ctx->gpr[2] = vm_read64(ctx->gpr[1] + 0x28);\n"
    end = "loc_014AB0A4:\n"
    if w.count(start) != 1 or w.count(end) != 1:
        sys.exit("thread_patch: func_014AAF18 is not the lift this patch knows")
    loop = w[w.index(start) + len(start):w.index(end)]
    if "func_01181" in loop or loop.count("func_014A6450(ctx)") != 1:
        sys.exit("thread_patch: func_014AAF18's loop is not the one known")
    keep = range(22, 32)
    body = ("static void func_014AAF18_body(ppu_context* ctx) {\n"
            + "".join(f"        uint64_t _cs_{r} = ctx->gpr[{r}];\n" for r in keep)
            + "        ctx->gpr[25] = ctx->gpr[3];\n        ctx->gpr[22] = ctx->gpr[3];\n"
            + loop + end
            + "".join(f"        ctx->gpr[{r}] = _cs_{r};\n" for r in keep)
            + "        return;\n}\n")
    w = after(w, "        ctx->gpr[28] = vm_read32(ctx->gpr[25] + 0x4);\n        ctx->gpr[4] = (int64_t)(int32_t)(0);\n"
                 "        ctx->gpr[22] = ctx->gpr[3] | ctx->gpr[3];\n",
              "        desnx_fxhg_worker((uint32_t)ctx->gpr[28], (uint32_t)ctx->gpr[25]);\n", "014AAF18")
    w = after(w, "loc_014AB11C:\n", "        desnx_fxhg_worker(0, 0);\n", "014AAF18")
    s = s[:i] + body + "\n" + w + s[j:]
    i, j = function(s, "014A27F0")
    k = s[i:j]
    k = after(k, "        vm_write8(ctx->gpr[28] + 0x2A60, ctx->gpr[0]);\n",
              "        ctx->gpr[3] = desnx_fxhg_worker_of((uint32_t)ctx->gpr[28] - 0x120000u);\n"
              "        if (ctx->gpr[3] != 0) goto loc_014A2858;\n"
              "        ctx->gpr[3] = ctx->gpr[29];\n", "014A27F0")
    last = "        ctx->gpr[0] = vm_read64(ctx->gpr[1] + 0xB0);\n"
    if k.count(last) != 1 or "loc_014A2858" in s[i:j] or "loc_014A2860" in s[i:j]:
        sys.exit("thread_patch: func_014A27F0 is not the lift this patch knows")
    k = k.replace(last, "        goto loc_014A2860;\nloc_014A2858:\n"
                        "        ctx->lr = 0x014A285C; func_014AAF18_body(ctx); DRAIN_TRAMPOLINE(ctx);\nloc_014A2860:\n" + last)
    decl = (MARK + 'extern "C" void desnx_fxhg_worker(uint32_t obj, uint32_t worker);\n'
            'extern "C" uint32_t desnx_fxhg_worker_of(uint32_t obj);\nstatic void func_014AAF18_body(ppu_context* ctx);\n\n')
    return s[:i] + decl + k + s[j:]


def havok(s):
    i, j = function(s, "001D3CF0")
    f = after(s[i:j], "    DS_FRAME(0x001D3CF0);\n",
              "        vm_write8(ctx->gpr[3] + 0x6E, desnx_havok_tasks(vm_read8(ctx->gpr[3] + 0x6E)));\n", "001D3CF0")
    return s[:i] + MARK + 'extern "C" uint8_t desnx_havok_tasks(uint8_t asked);\n\n' + f + s[j:]


def characters(s):
    import re
    first = None
    for a in ("00297748", "00299488"):
        if "\n" + HEAD % a not in s:
            sys.exit(f"thread_patch: func_{a} is not in the same chunk")
        i, j = function(s, a)
        f = s[i:j]
        go = re.findall(r"\n( *ctx->lr = 0x[0-9A-F]+; func_003CB520\(ctx\); DRAIN_TRAMPOLINE\(ctx\);)\n", f)
        wait = re.findall(r"\n( *ctx->lr = 0x[0-9A-F]+; func_003CB440\(ctx\); DRAIN_TRAMPOLINE\(ctx\);)\n", f)
        if len(go) != 1 or len(wait) != 1 or f.index(go[0]) > f.index(wait[0]):
            sys.exit(f"thread_patch: func_{a} is not the lift this patch knows")
        f = f.replace(go[0], "        desnx_chr_tasks(1);\n" + go[0] + "\n        desnx_chr_tasks(0);")
        f = f.replace(wait[0], "        desnx_chr_tasks(2);\n" + wait[0])
        s = s[:i] + f + s[j:]
        first = i if first is None else min(first, i)
    return s[:first] + MARK3 + 'extern "C" void desnx_chr_tasks(int what);\n\n' + s[first:]


def player(s):
    """func_00250008 starts (func_003CB520), func_0024F338 waits: both in the same chunk."""
    import re
    i, j = function(s, "00250008")
    f = s[i:j]
    go = re.findall(r"\n( *ctx->lr = 0x002503D8; func_003CB520\(ctx\); DRAIN_TRAMPOLINE\(ctx\);)\n", f)
    if len(go) != 1:
        sys.exit("thread_patch: func_00250008 is not the lift this patch knows")
    s = s[:i] + f.replace(go[0], "        desnx_chr_tasks(3);\n" + go[0] + "\n        desnx_chr_tasks(0);") + s[j:]
    i, j = function(s, "0024F338")
    f = after(s[i:j], "    DS_FRAME(0x0024F338);\n", "        desnx_chr_tasks(4);\n", "0024F338")
    return s[:i] + MARK7 + 'extern "C" void desnx_chr_tasks(int what);\n\n' + f + s[j:]


def meshes(s):
    i, j = function(s, "000F98C8")
    f = after(s[i:j], "        if ((ctx->crf[0] & 2)) goto loc_000F9AE0;\n        ctx->gpr[27] = (int64_t)(int32_t)ctx->gpr[4];\n",
              "        if (desnx_cull_mesh((uint32_t)ctx->gpr[1], (uint32_t)ctx->gpr[24], (uint32_t)ctx->gpr[28])) goto loc_000F9AE0;\n",
              "000F98C8")
    return s[:i] + MARK5 + 'extern "C" int desnx_cull_mesh(uint32_t sp, uint32_t context, uint32_t mesh);\n\n' + f + s[j:]


def shadows(s):
    i, j = function(s, "000F87F8")
    f = after(s[i:j], "        if ((ctx->crf[0] & 2)) goto loc_000F89E8;\n        ctx->gpr[9] = vm_read32(ctx->gpr[23] + 0x3C);\n",
              "        if (desnx_cull_shadow((uint32_t)ctx->gpr[23], vm_read32(ctx->gpr[1] + 0xB0), vm_read32(ctx->gpr[1] + 0xB4), "
              "(uint32_t)ctx->gpr[21], (uint32_t)ctx->gpr[29])) goto loc_000F89E8;\n",
              "000F87F8")
    return s[:i] + MARK6 + 'extern "C" int desnx_cull_shadow(uint32_t params, uint32_t bones, uint32_t bones2, uint32_t context, uint32_t mesh);\n\n' + f + s[j:]


def models(s):
    i, j = function(s, "000F4488")
    f = after(s[i:j], "    DS_FRAME(0x000F4488);\n",
              "        if (desnx_cull((uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[4], (uint32_t)ctx->gpr[5])) return;\n", "000F4488")
    return s[:i] + MARK4 + 'extern "C" int desnx_cull(uint32_t entity, uint32_t context, uint32_t subset);\n\n' + f + s[j:]


for a, patch, MARK in (("014AAF18", fxhg, MARK), ("001D3CF0", havok, MARK), ("00297748", characters, MARK3),
                       ("0024F338", player, MARK7),
                       ("000F4488", models, MARK4), ("000F98C8", meshes, MARK5), *([("000F87F8", shadows, MARK6)] if SHADOWS else [])):
    for f in sorted(LIFT.glob("ppu_recomp_*.cpp")):
        s = f.read_text()
        if "\n" + HEAD % a not in s:
            continue
        if MARK in s:
            print(f"thread_patch: {f.name} already patched")
        else:
            f.write_text(patch(s))
            print(f"thread_patch: {f.name} : func_{a}")
        break
    else:
        sys.exit(f"thread_patch: func_{a} not found")
