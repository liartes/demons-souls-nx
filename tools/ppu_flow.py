#!/usr/bin/env python3
"""Which PPU registers each lifted function really needs from ctx, and which its callers read after it (2026-12-22).

  ppu_flow.py --facts <out> <ppu_recomp_NNN.cpp...>     what CMake runs before tools/ppu_locals.py (DESNX_PPU_FLOW)

tools/ppu_locals.py keeps the registers in locals and writes them back to ctx before a call, a tail jump and a return.
On its own it must write every one that changed. With the whole program at hand:

  use(F)   the registers F may read before it sets them, through what it calls and jumps to. Before a call or a jump
           only those are written back (and the volatile ones still read after the call, which F may leave alone);
  ret(F)   the volatile registers some caller of F reads after the call. Before a return only those are.

The registers a callee gives back (r1, r14-r31, cr2-cr4, f14-f31, v20-v31) keep one rule: AT EVERY RETURN ctx HOLDS WHAT
IT HELD AT ENTRY. A function that keeps r31 in a local and never writes it to ctx has nothing to give back. So the value
of ctx->gpr[31] may be an old one while r31 lives in a caller's local: only a function with r31 in its use() gets the
true one, and storing the caller's r31 in one's own frame (below the r1 of entry) is no use: whatever is stored there is
what the end of the function puts back.

Nothing is assumed of the game's code but that: no ABI for direct calls, whose real register use is followed. A call
through a pointer may reach any function: the ABI's argument registers, and what the functions whose address is taken
need beyond them. Host code (hooks, HLE, natives) is named line by line below, or read in the sources: a hook reads the
registers its source names (ctx->gpr[N]), and one the tool does not know reads and writes everything.

Checked on the whole program (2026-12-22): after a call nothing counts on a volatile register but the result, save behind
calls that never come back and in the functions with variable arguments. DESNX_PPU_POISON (CMake) checks it in the game:
what is found useless is filled with a wrong value instead of being left alone.
"""
import heapq
import os
import pathlib
import pickle
import re
import sys
from multiprocessing import Pool

import ppu_locals as P

ALL = (1 << 106) - 1
G = lambda *r: sum(1 << x for x in r)
V = lambda *r: sum(1 << (42 + x) for x in r)
F = lambda *r: sum(1 << (74 + x) for x in r)
CRF = 0xFF << 32
CTR, LR = 1 << 40, 1 << 41
NONVOL = P.NONVOL
VOL = ALL & ~NONVOL
ARGS = G(*range(1, 14)) | CTR | LR | F(*range(1, 14)) | V(*range(2, 14))
RESULT = G(3, 4) | F(1, 2, 3, 4) | V(2)      # what host code may read after a guest function

RG = P.REG_VF
FIELDS = re.compile(r"ctx->(?:xer|fpscr|vscr|vrsave|reserve_addr|reserve_value)\b")
# A constant made of a register, whatever it held: vxor v,v,v (0), vcmpequw v,v,v (all ones), xor r,r,r.
SAME = (re.compile(r"\{ uint64_t\* d = \(uint64_t\*\)&ctx->vr\[\d+\]; uint64_t\* a = \(uint64_t\*\)&ctx->vr\[(\d+)\]; "
                   r"uint64_t\* b = \(uint64_t\*\)&ctx->vr\[\1\]; d\[0\] = a\[0\] \^ b\[0\]; d\[1\] = a\[1\] \^ b\[1\]; \}\s*$"),
        re.compile(r"\{ uint32_t a\[4\],b\[4\]; ppu_vldu4\(&ctx->vr\[(\d+)\],a\); ppu_vldu4\(&ctx->vr\[\1\],b\); uint32_t d\[4\]; int t=0; "
                   r"for\(int i=0;i<4;i\+\+\)\{ int r=\(a\[i\]==b\[i\]\);"))
# A register changed in part, whose other bits seldom matter: the top half after fctiwz, the other bits of a field (cror).
PART = re.compile(r"memcpy\(&tmp, &ctx->fpr\[(\d+)\], 8\); tmp = \(tmp & 0xFFFFFFFF00000000ULL\) \| iv; memcpy\(&ctx->fpr\[\1\], &tmp, 8\);"
                  r"|ctx->crf\[(\d)\] = \(uint8_t\)\(\(ctx->crf\[\2\] & 0x[0-9A-Fa-f]+u\) \|")
SAME_G = re.compile(r"^\s*ctx->gpr\[\d+\] = ctx->gpr\[(\d+)\] \^ ctx->gpr\[\1\];")
CALL = re.compile(r"^\s*(ctx->lr = 0x[0-9A-Fa-f]+; )?(?:func_([0-9A-Fa-f]{8})\(ctx\)|(ps3_indirect_call|PS3_ICALL_SITE)\(ctx\)); "
                  r"DRAIN_TRAMPOLINE\(ctx\);\s*$")
TAIL = re.compile(r"\{ g_trampoline_fn = \(void\(\*\)\(void\*\)\)func_([0-9A-Fa-f]{8}); return; \}")
CRPACK = re.compile(r"^\s*ctx->gpr\[(\d+)\] = ppu_cr_pack\(ctx\);\s*$")
LIFTED = re.compile(r"\bfunc_([0-9A-F]{8})_lifted\(ctx\);")
HOOK = re.compile(r"\b(\w+)\((?:[^()]*, )?ctx\b")
SNAP = re.compile(r"^\s*uint64_t _cs_(\d+) = ctx->gpr\[(\d+)\];\s*$")
REST = re.compile(r"^\s*ctx->gpr\[(\d+)\] = _cs_(\d+);\s*$")
R1ADD = re.compile(r"\bctx->gpr\[1\] (?:\+= (-?(?:0x[0-9A-Fa-f]+|\d+))|= ctx->gpr\[1\] \+ \(int64_t\)\((-?(?:0x[0-9A-Fa-f]+|\d+))\));")
CONST = re.compile(r"^\s*ctx->gpr\[(\d+)\] = \(int64_t\)\(int32_t\)\((-?(?:0x[0-9A-Fa-f]+|\d+))\);\s*$")
SKRUN = re.compile(r"\{ uint8_t\* const _sk = vm_stk_run\(ctx->gpr\[1\] \+ (-?(?:0x[0-9A-Fa-f]+|\d+)), \d+\);")
SAVE_RUN = re.compile(r"^\s*vm_run_put64\(_sk \+ (\d+), ctx->gpr\[(\d+)\]\);\s*$")
SAVE_G = re.compile(r"^\s*vm_write64_stk\(ctx->gpr\[1\] \+ (-?0x[0-9A-Fa-f]+), ctx->gpr\[(\d+)\]\);\s*$")
SAVE_F = re.compile(r"^\s*\{ uint64_t tmp; memcpy\(&tmp, &ctx->fpr\[(\d+)\], 8\); vm_write64_stk\(ctx->gpr\[1\] \+ "
                    r"(-?0x[0-9A-Fa-f]+), tmp\); \}\s*$")
SAVE_V = re.compile(r"^\s*\{ uint64_t ea = \(\(ctx->gpr\[1\] \+ ctx->gpr\[(\d+)\]\)\) & ~0xFULL; "
                    r"(?:memcpy|vm_card_memcpy)\((?:vm_base \+ |vm_base, )\(uint32_t\)ea, &ctx->vr\[(\d+)\], 16\); \}\s*$")
LOAD_F = re.compile(r"^\s*\{ uint64_t tmp = vm_read64\(ctx->gpr\[1\] \+ (-?0x[0-9A-Fa-f]+)\); memcpy\(&ctx->fpr\[(\d+)\], &tmp, 8\); \}\s*$")
LOAD_V = re.compile(r"^\s*\{ uint64_t ea = \(\(ctx->gpr\[1\] \+ ctx->gpr\[(\d+)\]\)\) & ~0xFULL; "
                    r"memcpy\(&ctx->vr\[(\d+)\], vm_base \+ \(uint32_t\)ea, 16\); \}\s*$")
SAVE_TOC = re.compile(r"vm_write64_stk\(ctx->gpr\[1\] \+ 0x28, ctx->gpr\[2\]\);|vm_run_put64\(_sk \+ \d+, ctx->gpr\[2\]\);")
TOC = re.compile(r"^\s*ctx->gpr\[2\] = vm_read64\(ctx->gpr\[1\] \+ 0x28\);\s*$")
R1OFF = re.compile(r"ctx->gpr\[1\] \+ (?:\(int64_t\)\((-?(?:0x[0-9A-Fa-f]+|\d+))\)|(-?(?:0x[0-9A-Fa-f]+|\d+))\b)")
# The register a line sets whole, whatever it held (the first argument, or d).
SET_V = re.compile(r"\b(?:(?:ppu_(?!vld)\w+|PPU_\w+|memcpy|memset)\(|d\s*=\s*\(u?int\d+_t\*\)\s*)&ctx->vr\[(\d+)\]")
SET_VB = re.compile(r"for \(int i = 0; i < 16; i\+\+\) \(\(uint8_t\*\)&ctx->vr\[(\d+)\]\)\[i\] = ")
SET_F = re.compile(r"\bmemcpy\(&ctx->fpr\[(\d+)\], |\bctx->fpr\[(\d+)\] = (?!=)")
SET_G = re.compile(r"\bctx->(?:(gpr)\[(\d+)\]|(crf)\[(\d)\]|(ctr)|(lr)) ?= ?(?!=)")
IF = re.compile(r"\bif ?\(|\bwhile ?\(|\belse\b|\bswitch\b")
RETURN = re.compile(r"\breturn;")

PLAIN, CALLS, TAILS, RETS, HOST, SWITCH, MFCR = range(7)


def num(s):
    return int(s, 0)


class Fn:
    """One function, line by line: kind; gen (registers read before the line sets them); kill (set whole, always);
    writes (may be set); tgt (callee, or the target of a tail jump); succ and falls (where it goes); rest (the register
    this line puts back as it was at entry). And before each line: delta (r1 less r1 at entry, False: unknown, None:
    never reached) and loc (the registers whose local may not be what it was at entry)."""
    __slots__ = ("name", "n", "kind", "gen", "kill", "tgt", "succ", "falls", "setlr", "writes", "ret", "delta", "loc", "rest",
                 "saves", "top", "why", "snap", "names", "may")


LINES = {}


def always(l, p):
    """The statement at p of a line that has an if: run whatever the if says (its own, right in the line's braces)."""
    s = max(l.rfind("; ", 0, p), l.rfind("} ", 0, p))
    return s >= 0 and l.count("{", 0, p) - l.count("}", 0, p) <= 1 and not re.search(r"\bif ?\([^;]*$|\belse\b[^;]*$|\bfor ?\([^{}]*$",
                                                                                    l[s:p] if l[s] == "}" else l[s + 1:p])


def line(l, host):
    """What a line is, from its text alone: (kind, gen, writes, sets, target, sets lr, a way out, falls, gotos, named,
    braces opened less closed, why the function cannot be rewritten)."""
    st = l.strip()
    why = None
    if "setjmp" in l or "SETJMP" in l:
        why = "setjmp"
    if P.INCDEC.search(l):
        why = "++/--"
    if st.endswith(")") and not st.endswith(";") or st.startswith("else"):
        why = "statement"
    gotos = tuple(P.GOTO.findall(l)) if "goto" in l else ()
    br = l.count("{") - l.count("}")
    mentions = [(m.start(), P.bit(m)) for m in RG.finditer(l)]
    named = 0
    for _, b in mentions:
        named |= 1 << b
    m = CALL.match(l)
    if m:
        return CALLS, 0, 0, 0, m.group(2) or "*", bool(m.group(1)), False, True, gotos, named, br, why
    m = LIFTED.search(l)
    if m:
        return CALLS, 0, 0, 0, m.group(1) + "_lifted", False, False, True, gotos, named, br, why
    if P.SWITCH_CTR.match(l):
        return SWITCH, ALL, 0, 0, None, False, False, False, gotos, named, br, why
    if CRPACK.match(l):
        return MFCR, CRF, named, named, None, False, False, True, gotos, named, br, why
    kind, tgt, ret, falls = PLAIN, None, False, True
    t = TAIL.search(l)
    rest = FIELDS.sub("", RG.sub("", l))
    if t:
        kind, tgt, falls, ret = TAILS, t.group(1), st != t.group(0), True
    elif P.CTX.search(rest):
        hs = HOOK.findall(rest)
        r, w = host(tuple(hs)) if hs and len(P.CTX.findall(rest)) == len(hs) else (ALL, ALL)
        if RETURN.search(l):
            ret, falls = True, bool(re.match(r"if ?\(", st))
        return HOST, r | named, w | named, 0, None, False, ret, falls, gotos, named, br, why
    elif RETURN.search(l):
        kind, falls, ret = RETS, st != "return;", True
    elif st.startswith("goto "):
        falls = False
    # Plain registers: those the line sets whole, and every other mention is a read, but one of a register that an
    # earlier statement of the line has set.
    at, done = {}, {}
    for m in SET_G.finditer(l):
        at[m.start()] = int(m.group(2)) if m.group(1) else 32 + int(m.group(4)) if m.group(3) else 40 if m.group(5) else 41
    if named >> 42:
        for rx, base in (SET_F, 74), (SET_V, 42), (SET_VB, 42):
            for m in rx.finditer(l):
                at[l.index("ctx->", m.start())] = base + int(m.group(m.lastindex))
    cond = IF.search(l)
    sets = 0
    for p, b in at.items():
        if cond and not always(l, p):
            continue
        sets |= 1 << b
        done[b] = min(done.get(b, len(l)), (l + ";").index(";", p))
    gen = may = 0
    for p, b in mentions:
        if p not in at and p <= done.get(b, len(l)):
            gen |= 1 << b
    if named >> 42:
        for x in SAME:
            m = x.search(l)
            if m:
                gen &= ~(1 << (42 + int(m.group(1))))
    m = SAME_G.match(l)
    if m:
        gen &= ~(1 << int(m.group(1)))
    m = PART.search(l)
    if m:
        may = 1 << (74 + int(m.group(1)) if m.group(1) else 32 + int(m.group(2)))
        if not (m.group(1) and "ppu_f2i32(ctx->fpr[%s]" % m.group(1) in l):
            gen &= ~may
    w = P.vf_writes(l) if named >> 42 else 0
    for b in at.values():
        w |= 1 << b
    for m in P.WRITE.finditer(l):
        w |= 1 << P.bit(m)
    if may:
        return kind, gen, w, sets, may, False, ret, falls, gotos, named, br, why
    return kind, gen, w, sets, tgt, False, ret, falls, gotos, named, br, why


def scan(name, body, host):
    """host(line's functions): (reads, writes) of host code that gets ctx."""
    f = Fn()
    n = len(body)
    f.name, f.n, f.why = name, n, None
    f.kind, f.gen, f.kill, f.writes = [PLAIN] * n, [0] * n, [0] * n, [0] * n
    f.tgt, f.succ, f.falls, f.setlr, f.ret = [None] * n, [()] * n, [True] * n, [False] * n, [False] * n
    labels = {}
    for i, l in enumerate(body):
        if l.startswith("loc_"):
            m = P.LABEL.match(l)
            if m:
                labels[m.group(1)] = i
    names = 0
    f.may = {}
    depth = 1
    for i, l in enumerate(body):
        if "ctx" not in l and "goto" not in l and "return" not in l:
            depth += l.count("{") - l.count("}")
            continue
        x = LINES.get(l)
        if x is None:
            x = LINES[l] = line(l, host)
        f.kind[i], f.gen[i], f.writes[i], sets, f.tgt[i], f.setlr[i], f.ret[i], f.falls[i], gotos, named, br, why = x
        names |= named
        if f.kind[i] in (PLAIN, RETS, TAILS) and f.tgt[i].__class__ is int:     # (line() gives the registers read in part there)
            f.may[i], f.tgt[i] = f.tgt[i], None
        if sets and depth == 1 and not br:
            f.kill[i] = sets
        elif f.kind[i] == HOST and depth == 1 and not br and l.strip().startswith("lv2_syscall(ctx);"):
            f.kill[i] = VOL
        depth += br
        if why:
            f.why = why
        if gotos:
            if any(g not in labels for g in gotos):
                f.why = "goto out of the function"
            f.succ[i] = tuple(labels[g] for g in gotos if g in labels)
    if depth != 1:
        f.why = "braces"
    f.names = names
    f.top, f.rest, f.saves, f.snap = {}, [None] * n, {}, 0
    for i, l in enumerate(body):        # _cs_N = ctx->gpr[N], before anything else
        m = SNAP.match(l)
        if m and m.group(1) == m.group(2):
            f.top[int(m.group(1))] = i
        elif "ctx" in l or l.startswith("loc_"):
            break
    if names & 4:                       # r2 put back after a call: the function's own TOC, as it was at entry...
        back, call, kept, sure = [], None, False, True
        for i, l in enumerate(body):
            if l.startswith("loc_"):
                call, kept = None, False
            elif f.kind[i] == CALLS:
                call = f.tgt[i]
            elif "ctx" in l:
                if TOC.match(l):
                    sure = sure and call is not None and (call != "*" or kept)
                    back.append(i)
                elif "ctx->gpr[2]" in l and SAVE_TOC.search(l):
                    kept = True
                call = None
        if back and sure:               # ...unless it begins right after one (func_0001CAC8, func_016B9E54)
            for i in back:
                f.rest[i] = 2
            f.snap |= 4
    if f.top:
        for i, l in enumerate(body):
            if "= _cs_" in l:
                m = REST.match(l)
                if m and m.group(1) == m.group(2) and int(m.group(1)) in f.top:
                    f.rest[i] = int(m.group(1))
    flow(f, body)
    for i in range(n):
        if f.kind[i] == MFCR:           # the caller's cr2-cr4: only ever put away
            f.gen[i] &= ~(NONVOL & CRF) | f.loc[i]
    slots(f, body)
    return f


def flow(f, body):
    n = f.n
    f.delta, f.loc = [None] * (n + 1), [0] * (n + 1)
    f.delta[0] = 0
    todo = [0]
    while todo:
        i = todo.pop()
        while i < n:
            d, loc = f.delta[i], f.loc[i]
            w = f.writes[i]
            if f.kind[i] == CALLS:
                loc |= VOL
            elif w:
                loc |= w | (VOL if f.kind[i] == HOST else 0)
                if f.rest[i] is not None:
                    loc &= ~(1 << f.rest[i])
                if w & 2:
                    m = R1ADD.search(body[i])
                    if m and d is not False and f.kind[i] == PLAIN and len(P.WRITE.findall(body[i])) == 1 and not IF.search(body[i]):
                        d += num(m.group(1) or m.group(2))
                    else:
                        d = False
                    loc = loc & ~2 if d == 0 and d is not False else loc | 2
            for s in f.succ[i]:
                if merge(f, s, d, loc):
                    todo.append(s)
            if not f.falls[i] or not merge(f, i + 1, d, loc):
                break
            i += 1


def merge(f, s, d, loc):
    od, ol = f.delta[s], f.loc[s]
    if od is None:
        f.delta[s], f.loc[s] = d, loc
        return True
    nd = od if od is not False and d is not False and od == d else False
    nl = ol | loc
    if nd is False:
        nl |= 2
    if nl == ol and (nd is False) == (od is False):
        return False
    f.delta[s], f.loc[s] = nd, nl
    return True


def slots(f, body):
    """The stores of a caller's register into this function's own frame: f.saves[line] = (register, offset from r1 at
    entry, bytes): they read it only to give it back. A vector or a double so kept in one place, and loaded from there
    alone, is put back by those loads: f.rest, as the lift's _cs_N does for the gpr."""
    run, const, loads, other = None, {}, [], []
    for i, l in enumerate(body):
        if l.startswith("loc_"):
            const = {}
            continue
        if "ctx" not in l:
            continue
        d = f.delta[i]
        known = d is not None and d is not False
        at = load = None
        m = SKRUN.search(l)
        if m:
            run = num(m.group(1))
            continue
        if known and "vm_run_put64(_sk" in l:
            m = SAVE_RUN.match(l)
            if m and run is not None:
                at = (int(m.group(2)), run + int(m.group(1)), 8)
        elif known and "ctx->gpr[1] + " in l:
            m = SAVE_G.match(l)
            if m:
                at = (int(m.group(2)), num(m.group(1)), 8)
            elif SAVE_F.match(l):
                m = SAVE_F.match(l)
                at = (74 + int(m.group(1)), num(m.group(2)), 8)
            elif SAVE_V.match(l):
                m = SAVE_V.match(l)
                if int(m.group(1)) in const:
                    at = (42 + int(m.group(2)), const[int(m.group(1))] & ~0xF, 16)
            elif LOAD_F.match(l):
                m = LOAD_F.match(l)
                load = (74 + int(m.group(2)), num(m.group(1)), 8)
            elif LOAD_V.match(l):
                m = LOAD_V.match(l)
                if int(m.group(1)) in const:
                    load = (42 + int(m.group(2)), const[int(m.group(1))] & ~0xF, 16)
            if not at and not load:
                for m in R1OFF.finditer(l):
                    other.append(num(m.group(1) or m.group(2)) + d)
        if load:
            loads.append((i, load[0], load[1] + d, load[2]))
        if at:
            b, off, size = at
            if NONVOL >> b & 1 and b != 1 and not f.loc[i] >> b & 1 and off + d + size <= 0:
                f.saves[i] = (b, off + d, size)
                f.gen[i] &= ~(1 << b)
            else:
                other.append(off + d)
        w = f.writes[i] | (VOL if f.kind[i] in (CALLS, HOST) else 0)
        if w and const:
            for r in [r for r in const if w >> r & 1]:
                del const[r]
        m = CONST.match(l)
        if m:
            const[int(m.group(1))] = num(m.group(2))
    for r, i in f.top.items():
        f.gen[i] = 0
        f.writes[i] = 0
    where = {}
    for i, (b, off, size) in f.saves.items():
        where.setdefault(b, set()).add((off, size))
    # a slot something else of the frame touches is no plain save: its store stays, and so do its loads
    touched = other + [off for _, b, off, _ in loads if where.get(b) != {(off, 16 if b < 74 else 8)}]
    f.saves = {i: s for i, s in f.saves.items()
               if len(where[s[0]]) == 1 and not any(s[1] <= o < s[1] + s[2] for o in touched)}
    good = {s[0]: s[1] for s in f.saves.values()}
    for i, b, off, size in loads:
        if good.get(b) == off:
            f.rest[i] = b
            f.snap |= 1 << b
    if f.snap & ~4:
        flow(f, body)
    # The stores nobody needs: every way out has the frame closed and the register as it was.
    shut = left = 0
    if any(f.kind[i] == HOST and "lv2_syscall(" not in body[i] for i in range(f.n)):
        shut = None                     # (a hook may read the frame)
    for i in range(f.n + 1):
        if f.delta[i] is None or not (i == f.n or f.ret[i] or f.kind[i] == SWITCH):
            continue
        if f.delta[i] is False or f.delta[i] != 0 or i < f.n and f.kind[i] == SWITCH:
            shut = None
            break
        left |= f.loc[i]
    f.saves = {} if shut is None else {i: s for i, s in f.saves.items() if not left >> s[0] & 1}


# --- the whole program -------------------------------------------------------------------------------------------------

# Two kinds of reads. Those written in the code are followed wherever they lead. Those that only may happen (the ABI's
# arguments at a call through a pointer, in host code, in a switch's case the lift does not know) stop at the call before
# them: there a volatile register holds nothing the caller can count on, but the result. Checked on the whole program
# (2026-12-22): no written read counts on another one after a call, through tail jumps too, but behind calls that never
# return (malloc's and free's "heap corrupted", func_0167C7C8; exit, func_00011C20) and in the functions with a variable
# number of arguments, which put r4-r10 in their frame whether set or not. So ret(F) is part of the result and r2.

def pack(f):
    """The function for the solver: blocks [ops from the last to the first, the blocks after it]; an op is (gen, may
    read, kill, callee or None, target or None, a return)."""
    start = {0}
    for i in range(f.n):
        if f.succ[i] or not f.falls[i]:
            start.add(i + 1)
            start.update(f.succ[i])
    order = sorted(s for s in start if s < f.n)
    num_of = {s: k for k, s in enumerate(order)}
    blocks = []
    for k, a in enumerate(order):
        b = order[k + 1] if k + 1 < len(order) else f.n
        ops, g, kl = [], 0, 0
        for i in range(b - 1, a - 1, -1):
            kd = f.kind[i]
            if kd != PLAIN or f.ret[i]:
                if g or kl:
                    ops.append((g, 0, kl, None, None, False))
                g = kl = 0
                may = f.gen[i] if kd in (HOST, MFCR) else ARGS if kd == SWITCH else 0
                ops.append((f.gen[i] if kd in (TAILS, RETS, PLAIN) else 0, may, LR if f.setlr[i] else f.kill[i] if kd in (MFCR, HOST) else 0,
                            f.tgt[i] if kd == CALLS else None, f.tgt[i] if kd == TAILS else None, f.ret[i] and kd != TAILS))
            elif i in f.may:
                ops.append((g, 0, kl, None, None, False))
                ops.append((f.gen[i], f.may[i], f.kill[i], None, None, False))
                g = kl = 0
            elif f.gen[i] or f.kill[i]:
                g, kl = f.gen[i] | (g & ~f.kill[i]), kl | f.kill[i]
        if g or kl:
            ops.append((g, 0, kl, None, None, False))
        last = b - 1
        after = [num_of[s] for s in f.succ[last]]
        if f.falls[last]:
            if b < f.n:
                after.append(num_of[b])
            else:
                ops.insert(0, (0, 0, 0, None, None, True))
        blocks.append((ops, tuple(after)))
    return blocks


def step(op, x, m, use, ret, after=None):
    """x: read later for sure, m: maybe; both before the op, from both after it."""
    g, may, kl, c, t, r = op
    if c is not None:
        if after:
            after(c, x, m)
        u, v = use(c)
        return (u | x) & ~kl, (v | m & ~VOL) & ~kl
    if t is not None:
        if after:
            after(t, None, None)
        u, v = use(t)
        return x | g | u | ret, m | v
    if r:
        x |= ret
    return g | x & ~kl, may | m & ~kl


def solve(blocks, use, ret, after=None):
    """What is live at the start (for sure, maybe); ret: the registers live at a return; after(callee, live after the
    call), after(target, None) for a tail jump."""
    n = len(blocks)
    live = [(0, 0)] * n
    for last in (False, True) if after else (False,):
        changed = True
        while changed:
            changed = False
            for k in range(n - 1, -1, -1):
                ops, nxt = blocks[k]
                x = m = 0
                for s in nxt:
                    x |= live[s][0]
                    m |= live[s][1]
                for op in ops:
                    x, m = step(op, x, m, use, ret, after if last else None)
                if not last and (x, m) != live[k]:
                    live[k] = x, m
                    changed = True
    return live[0] if n else (0, 0)


# --- host code that gets ctx -------------------------------------------------------------------------------------------

class Host:
    """What the hooks (third_party/soulbrandt/port), the natives (src/game) and their helpers read and write of ctx,
    from their text: the registers they name, and the guest functions they call. Anything else done with ctx: ALL."""
    DEF = re.compile(r"^(?!\s)(?:[\w:<>\*&,\"]+[ \t\*&]+)+(\w+)\s*\(([^;{}]*)\)\s*(?:noexcept\s*)?\{", re.M)
    NATDEF = re.compile(r"^NATIVE\(([0-9A-F]{8})\)", re.M)
    FIXED = {"lv2_syscall": (ARGS, VOL), "ps3_hle_call": (ARGS, VOL), "ps3_lwmutex_lock_direct": (ARGS, VOL),
             "ppu_cr_pack": (CRF, 0), "ppu_cr_unpack": (0, CRF), "ps3_indirect_call": (CTR | LR, VOL),
             "PS3_ICALL_SITE": (CTR | LR, VOL), "PS3_GUEST_SETJMP": (ARGS, VOL), "DRAIN_TRAMPOLINE": (0, 0), "tf": (0, 0), "tf_": (0, 0)}

    def __init__(self, files):
        self.text = {}
        self.guest = set()
        for p in files:
            t = pathlib.Path(p).read_text(errors="replace")
            t = re.sub(r"/\*.*?\*/", " ", t, flags=re.S)
            t = re.sub(r"//[^\n]*", "", t)
            self.guest.update(re.findall(r"\bfunc_([0-9A-Fa-f]{8})\b", t))
            for rx in (self.DEF, self.NATDEF):
                for m in rx.finditer(t):
                    e = t.find("\n}", m.end() - 1)
                    one = t.find("\n", m.end())
                    line = t[m.start():one if one >= 0 else len(t)]
                    body = line if line.count("{") == line.count("}") and "{" in line else t[m.start():e if e >= 0 else len(t)]
                    nm = m.group(1) if rx is self.DEF else "desnx_nat_" + m.group(1)
                    self.text[nm] = self.text.get(nm, "") + body[body.index("{") if "{" in body else 0:]
        self.memo = {}

    def one(self, name):
        """(reads, writes, guest functions called, by pointer or not)"""
        if name in self.FIXED:
            r, w = self.FIXED[name]
            return r, w, frozenset({"*"} if "indirect" in name or "ICALL" in name else ())
        m = re.fullmatch(r"func_([0-9A-Fa-f]{8})", name)
        if m:
            return 0, VOL, frozenset({m.group(1)})
        if name in self.memo:
            return self.memo[name]
        if name not in self.text:
            self.memo[name] = (ALL, ALL, frozenset())
            return self.memo[name]
        self.memo[name] = (0, 0, frozenset())      # (one that calls itself)
        t = self.text[name]
        r = 0
        calls = set()
        for m in RG.finditer(t):
            r |= 1 << P.bit(m)
        t = FIELDS.sub("", RG.sub("", t))
        for m in re.finditer(r"ctx->(gpr|fpr|vr|crf)\b", t):       # an index worked out, or the array itself
            r |= {"gpr": G(*range(32)), "fpr": F(*range(32)), "vr": V(*range(32)), "crf": CRF}[m.group(1)]
        t = re.sub(r"ctx->\w+", "", t)
        w = r
        for m in HOOK.finditer(t):
            if m.group(1) in ("if", "while", "return", "sizeof"):
                continue
            a, b, c = self.one(m.group(1))
            r |= a
            w |= b
            calls |= c
        t = HOOK.sub("(", t)
        t = re.sub(r"\(void\)\s*ctx\b|\(void\*\)\s*\(?ctx\b", "", t)
        if P.CTX.search(t):
            r = w = ALL
        if name.startswith("desnx_nat_"):       # (src/game/ppu_native.cpp: the ABI's arguments, and what is named in it)
            r = w = ARGS
            for m in RG.finditer(self.text[name]):
                r |= 1 << P.bit(m)
        self.memo[name] = (r, w, frozenset(calls))
        return self.memo[name]


def functions(text):
    """(name after func_, first line of the body, lines) of a chunk as ppu_locals.prepare() leaves it."""
    lines = text.split("\n")
    i = 0
    while i < len(lines):
        m = P.FUNC_START.match(lines[i])
        if not m:
            i += 1
            continue
        j = i + 1
        while lines[j] != "}":
            j += 1
        yield m.group(1)[5:], i, lines[i + 1:j]
        i = j + 1


HOSTS = None


def host_of(names):
    r = w = 0
    for h in names:
        a, b, c = HOSTS.one(h)
        r |= a
        w |= b
        if c:
            r |= ARGS        # (what those functions need beyond them: main() adds it, by name)
    return r, w


def host_files(root):
    root = pathlib.Path(root)
    out = []
    for d, ext in (("src", (".c", ".cpp", ".inc", ".h")), ("third_party/soulbrandt/port", (".cpp", ".h"))):
        out += [str(p) for p in sorted((root / d).rglob("*")) if p.suffix in ext]
    return out


def chunk(path):
    text = P.prepare(pathlib.Path(path).read_text())
    out = []
    for name, _, body in functions(text):
        f = scan(name, body, host_of)
        hooks = set()
        for i in range(f.n):
            if f.kind[i] == HOST:
                for h in HOOK.findall(FIELDS.sub("", RG.sub("", body[i]))):
                    hooks |= HOSTS.one(h)[2]
        out.append((name, f.why, pack(f), frozenset(hooks)))
    return out


def facts(paths, root, jobs, say=None):
    """{name: (use, ret)}, and under "*" those of a call through a pointer."""
    global HOSTS
    HOSTS = Host(host_files(root))
    fn = {}
    with Pool(jobs) as p:
        for part in p.imap_unordered(chunk, paths):
            for name, why, blocks, hooks in part:
                fn[name] = (why, blocks, hooks)
    use, ret = whole(fn)
    return fn, use, ret


def whole(fn, star=ARGS, results=G(3) | F(1) | V(2)):
    bad = {k for k, (w, _, _) in fn.items() if w and w != "setjmp"}
    use = {k: ((ALL, ALL) if k in bad else (0, 0)) for k in fn}
    use["*"] = (0, star)
    users = {}
    for k, (w, blocks, hooks) in fn.items():
        for ops, _ in blocks:
            for op in ops:
                for x in op[3:5]:
                    if x is not None:
                        users.setdefault(x, set()).add(k)
        for h in hooks:
            users.setdefault(h, set()).add(k)
    get = lambda x: use.get(x, (ALL, ALL))
    order, seen = [], set()             # callees first
    calls = {}
    for x, ks in users.items():
        if x in fn:
            for k in ks:
                calls.setdefault(k, []).append(x)
    for r in sorted(fn):
        if r in seen:
            continue
        seen.add(r)
        path = [(r, iter(calls.get(r, ())))]
        while path:
            k, it = path[-1]
            for x in it:
                if x not in seen:
                    seen.add(x)
                    path.append((x, iter(calls.get(x, ()))))
                    break
            else:
                order.append(k)
                path.pop()
    rank = {k: i for i, k in enumerate(order)}
    todo = list(range(len(order)))
    inn = set(order)
    while todo:
        k = order[heapq.heappop(todo)]
        inn.discard(k)
        if k in bad:
            continue
        u, v = solve(fn[k][1], get, 0)
        for h in fn[k][2]:
            v |= get(h)[0] | get(h)[1]
        if (u, v) != use[k]:
            use[k] = u, v
            for x in users.get(k, ()):
                if x not in inn:
                    inn.add(x)
                    heapq.heappush(todo, rank[x])
    ret = {k: results for k in fn}      # (any function may be reached by a pointer, and by host code that reads the result)
    for k in fn:
        if HOSTS and k.split("_")[0] in HOSTS.guest:
            ret[k] = RESULT
    ret["*"] = results
    todo = [-i for i in range(len(order))]      # callers first
    heapq.heapify(todo)
    inn = set(fn)
    while todo:
        k = order[-heapq.heappop(todo)]
        inn.discard(k)
        more = {}

        def after(c, x, m):
            more[c] = more.get(c, 0) | (ret[k] if x is None else (x | m) & (RESULT | G(2)))
        solve(fn[k][1], get, ret[k], after)
        for c, v in more.items():
            if c in ret and ret[c] | v != ret[c]:
                ret[c] |= v
                again = [c] if c in fn else []
                if c == "*":
                    for x in fn:
                        if ret[x] | v != ret[x]:
                            ret[x] |= v
                            again.append(x)
                for x in again:
                    if x not in inn:
                        inn.add(x)
                        heapq.heappush(todo, -rank[x])
    return {k: u | v for k, (u, v) in use.items()}, ret


def show(m):
    return ",".join(P.name(b)[2:] for b in P.bits(m)) or "-"


def main():
    if len(sys.argv) >= 4 and sys.argv[1] == "--facts":
        root = pathlib.Path(__file__).resolve().parent.parent
        fn, use, ret = facts(sys.argv[3:], root, os.cpu_count())
        data = pickle.dumps(({k: (use[k], ret.get(k, 0)) for k in sorted(use)}), protocol=4)
        out = pathlib.Path(sys.argv[2])
        if not out.exists() or out.read_bytes() != data:
            tmp = out.with_suffix(".tmp")
            tmp.write_bytes(data)
            os.replace(tmp, out)
        return 0
    raise SystemExit(__doc__)


if __name__ == "__main__":
    sys.exit(main())
