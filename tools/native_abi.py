#!/usr/bin/env python3
"""native_abi.py <address...> [--void] [--lift work/recomp]: what a function's callers read after the call.

A native version (src/game/ppu_native.cpp) gives back only what the PPU's ABI guarantees: r3 (and f1, v2) and the non-volatile
registers. If a caller reads a volatile one after the call (r0, r4-r12, f0, f2-f13, v0-v1, v3-v19, cr0/1/5/6/7, ctr) without
writing it first, the game's compiler relied on what the function left there: the native version must leave it too. Each caller
is read straight on from the call to a label, a jump, a return or another call. A tail jump (g_trampoline_fn = func_X) returns
to the caller's caller: those count too.
"""
import bisect, collections, pathlib, re, sys
argv = sys.argv[1:]
lift = pathlib.Path(__file__).resolve().parent.parent / "work" / "recomp"
if "--lift" in argv:
    k = argv.index("--lift"); lift = pathlib.Path(argv[k + 1]); del argv[k:k + 2]
VOL = {f"gpr[{i}]" for i in [0] + list(range(4, 13))} | {f"fpr[{i}]" for i in [0] + list(range(2, 14))} | \
      {f"vr[{i}]" for i in [0, 1] + list(range(3, 20))} | {f"crf[{i}]" for i in (0, 1, 5, 6, 7)} | {"ctr"}
if "--void" in argv:   # functions with no result: r3, f1 and v2 must not be read either
    argv.remove("--void"); VOL |= {"gpr[3]", "fpr[1]", "vr[2]"}
REG = re.compile(r"ctx->(gpr\[\d+\]|fpr\[\d+\]|vr\[\d+\]|crf\[\d\]|ctr)\b")
STOP = re.compile(r"^loc_[0-9A-F]+:|\bgoto\b|\breturn\b|func_[0-9A-F]{8}\(ctx\)|lv2_syscall|ps3_indirect|PS3_ICALL")
FN = re.compile(r"^(?:static )?void func_([0-9A-F]{8})(?:_lifted)?\(ppu_context\* ctx\) \{$")
CALL = re.compile(r"func_([0-9A-F]{8})\(ctx\); DRAIN_TRAMPOLINE\(ctx\);")
TAIL = re.compile(r"g_trampoline_fn = \(void\(\*\)\(void\*\)\)func_([0-9A-F]{8});")
calls = collections.defaultdict(list)     # callee -> [(lines, k)]
tail = collections.defaultdict(set)       # callee -> functions that tail-call it
for f in sorted(lift.glob("ppu_recomp_*.cpp")):
    lines = f.read_text().split("\n"); cur = None
    for k, l in enumerate(lines):
        if l.startswith(("void func_", "static void func_")):
            m = FN.match(l)
            if m: cur = m.group(1)
            continue
        if "func_" not in l: continue
        for m in CALL.finditer(l): calls[m.group(1)].append((lines, k))
        for m in TAIL.finditer(l):
            if cur: tail[m.group(1)].add(cur)
def family(a):
    out, todo = {a}, [a]
    while todo:
        for b in tail.get(todo.pop(), ()):
            if b not in out: out.add(b); todo.append(b)
    return out
for a0 in argv:
    sites = bad = 0
    for a in sorted(family(a0)):
        for lines, k in calls.get(a, ()):
            sites += 1; written = set()
            for m in lines[k + 1:k + 60]:
                if STOP.search(m): break
                asg = re.match(r"\s*ctx->(gpr\[\d+\]|fpr\[\d+\]|vr\[\d+\]|crf\[\d\]|ctr) = (.*)", m)
                lhs, rhs = (asg.group(1), asg.group(2)) if asg else ("", m)
                for r in REG.findall(rhs):
                    if r in VOL and r not in written:
                        bad += 1; written.add(r)
                        print(f"  func_{a0} (a caller of func_{a}) reads {r} after the call: {m.strip()[:100]}")
                if lhs: written.add(lhs)
                for r in re.findall(r"(?:memcpy\(|ppu_vst[fu]4\(|\(uint\d+_t\*\)|\(uint\d+_t\*\) ?)&ctx->(vr\[\d+\])", m)[:1]: written.add(r)
    print(f"func_{a0}: {sites} calls (tail jumps included), {bad} reads of volatile registers after the call")
