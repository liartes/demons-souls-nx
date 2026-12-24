#!/usr/bin/env python3
"""native_patch.py [work/recomp]: puts the PPU functions written by hand (src/game/ppu_native.cpp) in the lift.

Each function declared NATIVE(XXXXXXXX) in ppu_native.cpp becomes, in its chunk of the lift:
    static void func_XXXXXXXX_lifted(ppu_context* ctx) { ...the lift, unchanged... }
    void func_XXXXXXXX(ppu_context* ctx) { if (desnx_nat_XXXXXXXX(ctx)) return; func_XXXXXXXX_lifted(ctx); desnx_nat_post(..); }
After the lift, desnx_nat_post compares memory with what the native version would have written (DESNX_NATIVE_CHECK=1).
The native version returns 0 to let the lift do it: turned off (DESNX_NATIVE=0, or DESNX_NATIVE_OFF=<addresses>), or a case
it does not take. To run again after each lift and each NATIVE() added; does not do again what is done.
"""
import pathlib, re, sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
LIFT = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "work" / "recomp"
SRC = ROOT / "src" / "game" / "ppu_native.cpp"
decls = SRC.read_text() + "".join(f.read_text() for f in sorted(SRC.parent.glob("ppu_native_*.inc")))
want = re.findall(r"^NATIVE\(([0-9A-F]{8})\)", decls, re.M)
# NATIVE(XXXXXXXX)   /* after the profile */: added after pgo/'s training. GCC finds a function there by its name and its line: a
# #line after the added lines gives the chunk's next functions the numbers they had.
late = set(re.findall(r"^NATIVE\(([0-9A-F]{8})\) +/\* after the profile \*/", decls, re.M))
def line_at(s, j):
    """The number GCC gives the line that begins at j."""
    k = s.rfind("\n#line ", 0, j)
    if k < 0: return s.count("\n", 0, j) + 1
    e = s.index("\n", k + 1) + 1
    return int(s[k + 7:e]) + s.count("\n", e, j)
files = sorted(LIFT.glob("ppu_recomp_*.cpp"))
texts = {f: f.read_text() for f in files}
done = undone = 0
# A NATIVE() taken out of the sources: its function is the lift's again (the wrapper would call what no longer exists).
for f, s in texts.items():
    for a in re.findall(r'^extern "C" int desnx_nat_([0-9A-F]{8})\(ppu_context\* ctx\);', s, re.M):
        if a in want: continue
        w0 = s.index('extern "C" int desnx_nat_%s(ppu_context* ctx);' % a); w1 = s.index("\n}\n", w0) + 3
        lifted = "static void func_%s_lifted(ppu_context* ctx) {" % a
        if "desnx_nat_post(0x%su)" % a not in s[w0:w1] or s.count(lifted) != 1: sys.exit(f"native_patch: func_{a} cannot be taken out")
        if s.startswith("#line ", w1): w1 = s.index("\n", w1) + 1
        s = (s[:w0] + s[w1:]).replace(lifted, "void func_%s(ppu_context* ctx) {" % a)
        undone += 1
    texts[f] = s
for a in want:
    head = "\nvoid func_%s(ppu_context* ctx) {\n" % a
    wrapped = "\nstatic void func_%s_lifted(ppu_context* ctx) {\n" % a
    hits = [f for f, s in texts.items() if head in s or wrapped in s]
    if len(hits) != 1:
        sys.exit(f"native_patch: func_{a} found {len(hits)} times")
    f = hits[0]; s = texts[f]
    if wrapped in s:
        # already branched: only an older wrapper (without desnx_nat_post) is made again
        w0 = s.index('extern "C" int desnx_nat_%s(ppu_context* ctx);' % a)
        w1 = s.index("\n}\n", w0) + 3
        if "desnx_nat_post(0x%su)" % a in s[w0:w1]:
            continue
        i = s.index(wrapped) + 1; j = w0; s = s[:w0] + s[w1:]; body = s[i:j]
    else:
        i = s.index(head) + 1
        j = s.index("\n}\n", i) + 3
        body = s[i:j].replace("void func_%s(ppu_context* ctx) {" % a, "static void func_%s_lifted(ppu_context* ctx) {" % a, 1)
    wrap = ('extern "C" int desnx_nat_%s(ppu_context* ctx);   /* desnx native_patch.py */\n'
            'extern "C" void desnx_nat_post(uint32_t addr);\n'
            "void func_%s(ppu_context* ctx) {\n"
            "        if (desnx_nat_%s(ctx)) return;\n"
            "        func_%s_lifted(ctx);\n"
            "        desnx_nat_post(0x%su);\n}\n") % (a, a, a, a, a)
    if a in late: wrap += "#line %d\n" % line_at(s, j)
    texts[f] = s[:i] + body + wrap + s[j:]
    done += 1
def mixer(s):
    """func_0154CFC8, the loop of the thread _sys_MixerChStripMain (src/game/ppu_native_snd.inc): one round of it for a caller
    that says so (desnx_mix_here), and the mix of a silent round passed over (desnx_mix_silent, desnx_mix_done)."""
    head = "\nvoid func_0154CFC8(ppu_context* ctx) {\n"
    i = s.index(head); j = s.index("\n}\n", i); b = s[i:j]
    def put(old, new):
        nonlocal b
        if b.count(old) != 1: sys.exit("native_patch: func_0154CFC8 is not the lift this patch knows : " + old.strip()[:80])
        b = b.replace(old, new)
    unlock = ("loc_0154D164:\n        ctx->gpr[3] = vm_read32(ctx->gpr[23] + 0xB0);\n"
              "        ctx->gpr[11] = (int64_t)(int32_t)(0x68);\n        lv2_syscall(ctx);\n")
    put(unlock, unlock + "loc_0154D170:\n")
    put("loc_0154D110:\n", "loc_0154D110:\n        if (desnx_mix_here()) goto loc_0154D170;\n")
    put("loc_0154D398:\n", "loc_0154D398:\n        if (desnx_mix_silent((uint32_t)ctx->gpr[22])) { vm_write32(ctx->gpr[23] + 0x178, 0); goto loc_0154E438; }\n")
    put("loc_0154E438:\n", "loc_0154E438:\n        desnx_mix_done((uint32_t)ctx->gpr[22]);\n")
    put("loc_0154E48C:\n", "loc_0154E48C:\n        if (desnx_mix_here()) goto loc_0154E4B8;\n")
    out = "        ctx->lr = 0x0154E4B4; func_016BCF7C(ctx); DRAIN_TRAMPOLINE(ctx);\n        ctx->gpr[2] = vm_read64(ctx->gpr[1] + 0x28);\n"
    put("loc_0154E498:\n", "loc_0154E498:\n        if (desnx_mix_here()) goto loc_0154E4B8;\n")
    put(out, out + "loc_0154E4B8:\n")
    decl = ('\nextern "C" int desnx_mix_here(void);   /* desnx native_patch.py: src/game/ppu_native_snd.inc */\n'
            'extern "C" int desnx_mix_silent(uint32_t g);\nextern "C" void desnx_mix_done(uint32_t g);')
    return s[:i] + decl + b + s[j:]


def ray(s):
    """func_0123A228, Havok's cast of a segment through the world's boxes: its three loops over the sorted ends of the boxes
    done by desnx_ray_axes (src/game/ppu_native_ray.inc); when it says no, the lift's own."""
    head = "\nvoid func_0123A228(ppu_context* ctx) {\n"
    i = s.index(head); j = s.index("\n}\n", i); b = s[i:j]
    for at, more in (("loc_0123A46C:\n",
                      "        if (desnx_ray_axes((uint32_t)ctx->gpr[0], (uint32_t)ctx->gpr[26], vm_read32((uint32_t)vm_read64(ctx->gpr[1] + 0x178) + 4u), "
                      "(uint32_t)ctx->gpr[1])) goto loc_0123A85C;\n"),
                     ("loc_0123A85C:\n", "        desnx_ray_axes_post();\n")):
        if b.count(at) != 1: sys.exit("native_patch: func_0123A228 is not the lift this patch knows : " + at.strip())
        b = b.replace(at, at + more)
    decl = ('\nextern "C" int desnx_ray_axes(uint32_t axes, uint32_t bits, uint32_t n, uint32_t sp);   /* desnx native_patch.py */\n'
            'extern "C" void desnx_ray_axes_post(void);')
    return s[:i] + decl + b + s[j:]


def cast(s):
    """func_0123A228 again: the whole cast by desnx_ray_cast (src/game/ppu_native_cast.inc) once the bytes are asked for and
    before they are zeroed; the two others only for its check (what the lift asked the collector, and was told)."""
    head = "\nvoid func_0123A228(ppu_context* ctx) {\n"
    i = s.index(head); j = s.index("\n}\n", i); b = s[i:j]
    for at, more in (("loc_0123A428:\n", "        ctx->gpr[26] = ctx->gpr[3];\n        if (desnx_ray_cast(ctx)) goto loc_0123B238;\n"),
                     ("loc_0123B238:\n", "        desnx_ray_cast_post(ctx);\n")):
        if b.count(at) != 1: sys.exit("native_patch: func_0123A228 is not the lift this patch knows : " + at.strip())
        b = b.replace(at, at + more)
    call = "        ps3_indirect_call(ctx); DRAIN_TRAMPOLINE(ctx);\n"
    if b.count(call) != 7: sys.exit("native_patch: func_0123A228: %d calls" % b.count(call))
    b = b.replace(call, "        desnx_ray_asks(ctx, 0);\n" + call + "        desnx_ray_asks(ctx, 1);\n")
    decl = ('\nextern "C" int desnx_ray_cast(ppu_context* ctx);   /* desnx native_patch.py */\n'
            'extern "C" void desnx_ray_cast_post(ppu_context* ctx);\nextern "C" void desnx_ray_asks(ppu_context* ctx, int told);')
    return s[:i] + decl + b + s[j:]


def group(s):
    """func_01237F50, the segments cast from one point: the boxes that hold it by desnx_ray_from (ppu_native_cast.inc)."""
    head = "\nvoid func_01237F50(ppu_context* ctx) {\n"
    i = s.index(head); j = s.index("\n}\n", i); b = s[i:j]
    for at, more in (("loc_012380D0:\n", "        if (desnx_ray_from(ctx)) goto loc_012383D0;\n"),
                     ("loc_012383D0:\n", "        desnx_ray_from_post();\n")):
        if b.count(at) != 1: sys.exit("native_patch: func_01237F50 is not the lift this patch knows : " + at.strip())
        b = b.replace(at, at + more)
    return (s[:i] + '\nextern "C" int desnx_ray_from(ppu_context* ctx);   /* desnx native_patch.py */\n'
            'extern "C" void desnx_ray_from_post(void);' + b + s[j:])


for f, s in texts.items():
    if "\nvoid func_0154CFC8(ppu_context* ctx) {\n" in s and "desnx_mix_here" not in s:
        texts[f] = mixer(s); done += 1
    if "\nvoid func_0123A228(ppu_context* ctx) {\n" in s and "desnx_ray_axes" not in s:
        texts[f] = ray(texts[f]); done += 1
    if "\nvoid func_0123A228(ppu_context* ctx) {\n" in s and "desnx_ray_cast" not in s:
        texts[f] = cast(texts[f]); done += 1
    if "\nvoid func_01237F50(ppu_context* ctx) {\n" in s and "desnx_ray_from" not in s:
        texts[f] = group(texts[f]); done += 1
for f, s in texts.items():
    if s is not None and f.read_text() != s:
        f.write_text(s)
print(f"native_patch: {done} functions put in, {undone} taken out, {len(want)} declared")
