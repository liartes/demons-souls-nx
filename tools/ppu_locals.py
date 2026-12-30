#!/usr/bin/env python3
"""Keep the PPU registers gpr[], crf[], ctr and lr in locals of each lifted function (point 5 of PLAN.md's REPRISE).

  ppu_locals.py <lift folder> <out folder> [--only func_A,func_B] [-j N]
  ppu_locals.py --file <ppu_recomp_NNN.cpp> <out .cpp> [facts]   (one chunk: what CMake does, DESNX_PPU_LOCALS)

The lift writes every register through ctx->; a guest store goes through a uint8_t* that may alias *ctx, so the
compiler reloads ctx->gpr[n] after each store and keeps every write. Here each function reads the registers it
uses into locals at its start, and ctx stays the truth only where code may look at it:

  - a line that names ctx outside gpr[n] / crf[n] / ctr / lr (a call, DRAIN_TRAMPOLINE, a syscall, fpr, vr, xer...)
    is left as it was; before it, the locals that may differ from ctx are written back (a forward data-flow over
    the gotos says which); after it, every local is read again. A goto inside such a line reads them again first;
  - after a call to a guest function (func_X or ps3_indirect_call, then DRAIN_TRAMPOLINE), only the volatile
    registers are read again: the PPU ABI has the callee give back r1, r14-r31, cr2-cr4, f14-f31 and v20-v31 as it
    found them (and no HLE function writes them). On by default (2026-12-21: the generated code 10 % smaller; no
    fps nor lighter profile measured on the Erista, k19/k20); DESNX_PPU_NVKEEP=0: every local, as before;
  - before a return, the locals that may differ are written back.

Functions with a guest setjmp (PS3_GUEST_SETJMP) are left as they are. <out folder> gets recomp/ (the rewritten
chunks and ppu_recomp.h) and spu -> the lift's spu folder; build with -DDESNX_LIFT_DIR=<out folder>.
"""
import argparse
import os
import pathlib
import re
import sys
from multiprocessing import Pool

FUNC_START = re.compile(r"^(?:static )?void (func_[0-9A-Fa-f_A-Za-z]+)\(ppu_context\* ctx\) \{$")
REG = re.compile(r"ctx->(?:(gpr)\[(\d+)\]|(crf)\[(\d)\]|(ctr)\b|(lr)\b)")
# With the vector and floating-point registers too (DESNX_PPU_VLOCALS, default on): bits 42-73 vr[n], 74-105 fpr[n].
REG_VF = re.compile(r"ctx->(?:(gpr)\[(\d+)\]|(crf)\[(\d)\]|(ctr)\b|(lr)\b|(vr)\[(\d+)\]|(fpr)\[(\d+)\])")
VLOCALS = os.environ.get("DESNX_PPU_VLOCALS", "1") != "0"
VF_ANY = re.compile(r"ctx->(?:vr|fpr)\[(\d+)\]")
# A mention of vr[n] is a read only in the lift's known read forms; any other is taken as a write.
VR_AT = re.compile(r"ctx->vr\[(\d+)\]")
VR_READ_BEFORE = re.compile(r"(?:ppu_vld[fu]4\(&"
                            r"|,\s*(?:\((?:const )?u?int\d+_t\*\)\s*)?&"
                            r"|\b[abc]\s*=\s*\((?:const )?u?int\d+_t\*\)\s*&"
                            r"|=\s*\(\((?:const )?u?int\d+_t\*\)&)$")
FPR_AT = re.compile(r"ctx->fpr\[(\d+)\]")
FPR_WRITE = re.compile(r"ctx->fpr\[(\d+)\]\s*" + r"(?:=(?!=)|\+=|-=|\*=|/=)")
CTX = re.compile(r"\bctx\b")
GUEST_CALL = re.compile(r"^\s*(?:ctx->lr = 0x[0-9A-Fa-f]+; )?(?:func_[0-9A-Fa-f]{8}|ps3_indirect_call)\(ctx\); "
                        r"DRAIN_TRAMPOLINE\(ctx\);\s*$")
NVKEEP = os.environ.get("DESNX_PPU_NVKEEP", "1") != "0"
# The registers a callee gives back (bits as bit()): r1, r14-r31, cr2-cr4, v20-v31, f14-f31.
NONVOL = ((1 << 1) | sum(1 << b for b in range(14, 32)) | sum(1 << (32 + c) for c in (2, 3, 4))
          | sum(1 << (42 + v) for v in range(20, 32)) | sum(1 << (74 + f) for f in range(14, 32)))
GOTO = re.compile(r"\bgoto (loc_[0-9A-Fa-f]+);")
LABEL = re.compile(r"^(loc_[0-9A-Fa-f]+):\s*$")
RET = re.compile(r"\breturn;")
SWITCH_CTR = re.compile(r"^\s*switch \(\(uint32_t\)ctx->ctr\) \{(?: ?case 0x[0-9A-Fa-f]+u: goto loc_[0-9A-Fa-f]+;)+"
                        r" default: ps3_indirect_call\(ctx\); return; \} return;\s*$")
ASSIGN_OPS = r"(?:=(?!=)|\+=|-=|\*=|/=|%=|&=|\|=|\^=|<<=|>>=)"
WRITE = re.compile(r"ctx->(?:(gpr)\[(\d+)\]|(crf)\[(\d)\]|(ctr)\b|(lr)\b)\s*" + ASSIGN_OPS)
INCDEC = re.compile(r"(?:\+\+|--)\s*ctx->(?:gpr\[\d+\]|crf\[\d\]|ctr|lr)\b|ctx->(?:gpr\[\d+\]|crf\[\d\]|ctr|lr)\s*(?:\+\+|--)")


def bit(m):
    if m.re is REG_VF and m.group(7):
        return 42 + int(m.group(8))
    if m.re is REG_VF and m.group(9):
        return 74 + int(m.group(10))
    if m.group(1):
        return int(m.group(2))
    if m.group(3):
        return 32 + int(m.group(4))
    return 40 if m.group(5) else 41


def name(b):
    if b >= 74:
        return f"_lf{b - 74}"
    if b >= 42:
        return f"_lv{b - 42}"
    if b < 32:
        return f"_lg{b}"
    if b < 40:
        return f"_lc{b - 32}"
    return "_lctr" if b == 40 else "_llr"


def field(b):
    if b >= 74:
        return f"ctx->fpr[{b - 74}]"
    if b >= 42:
        return f"ctx->vr[{b - 42}]"
    if b < 32:
        return f"ctx->gpr[{b}]"
    if b < 40:
        return f"ctx->crf[{b - 32}]"
    return "ctx->ctr" if b == 40 else "ctx->lr"


def ctype(b):
    if b >= 74:
        return "double"
    if b >= 42:
        return "__typeof__(ctx->vr[0])"
    return "uint8_t" if 32 <= b < 40 else "uint64_t"


def bits(mask):
    out = []
    b = 0
    while mask:
        if mask & 1:
            out.append(b)
        mask >>= 1
        b += 1
    return out


def flush(mask):
    return " ".join(f"{field(b)} = {name(b)};" for b in bits(mask))


def reload(mask):
    return " ".join(f"{name(b)} = {field(b)};" for b in bits(mask))


def vf_writes(l):
    w = 0
    for m in VR_AT.finditer(l):
        if not VR_READ_BEFORE.search(l[max(0, m.start() - 48):m.start()]):
            w |= 1 << (42 + int(m.group(1)))
    for m in FPR_AT.finditer(l):
        before = l[max(0, m.start() - 48):m.start()]
        if FPR_WRITE.match(l, m.start()) or (before.endswith("&") and not re.search(r",\s*&$", before)):
            w |= 1 << (74 + int(m.group(1)))
    return w


def vf_worth(body):
    """Keep vr/fpr in locals only where the lines that stop being barriers outweigh the reloads after the rest."""
    used = set()
    v = b = 0
    gp = set()
    for l in body:
        for m in VF_ANY.finditer(l):
            used.add(m.group(0))
        for m in REG.finditer(l):
            gp.add(m.group(0))
        if CTX.search(REG_VF.sub("", l)):
            b += 1
        elif VF_ANY.search(l):
            v += 1
    if not used or not v:
        return False
    return v * (len(gp) + 2) > 1.5 * b * len(used)


class Skip(Exception):
    pass


def rewrite(head, body):
    """head: the 'void func_X(ppu_context* ctx) {' line; body: the lines up to the closing '}' (excluded)."""
    text = "\n".join(body)
    if "PS3_GUEST_SETJMP" in text or "setjmp" in text:
        raise Skip("setjmp")
    n = len(body)
    R = REG_VF if VLOCALS and vf_worth(body) else REG
    used = 0
    for m in R.finditer(text):
        used |= 1 << bit(m)
    if not used:
        raise Skip("no register")
    if INCDEC.search(text):
        raise Skip("++/--")
    labels = {}
    for i, l in enumerate(body):
        m = LABEL.match(l)
        if m:
            labels[m.group(1)] = i
    writes = [0] * n
    isctx = [False] * n
    clears = [False] * n
    succ = [None] * n
    falls = [False] * n
    depth = 1
    for i, l in enumerate(body):
        d0 = depth
        depth += l.count("{") - l.count("}")
        w = 0
        for m in WRITE.finditer(l):
            w |= 1 << bit(m)
        if R is REG_VF:
            w |= vf_writes(l)
        writes[i] = w
        c = bool(CTX.search(R.sub("", l)))
        isctx[i] = c
        clears[i] = c and d0 == 1 and depth == 1
        s = []
        st = l.strip()
        falls[i] = not (re.fullmatch(r"goto loc_[0-9A-Fa-f]+;", st) or st == "return;"
                        or re.fullmatch(r"\{ g_trampoline_fn = [^;]*; return; \}", st))
        if falls[i]:
            s.append(i + 1)
        for g in GOTO.findall(l):
            if g not in labels:
                raise Skip("goto out of the function")
            s.append(labels[g])
        succ[i] = s
        if st.endswith(")") and not st.endswith(";"):
            raise Skip("unbraced statement")
        if st.startswith("else"):
            raise Skip("else at line start")
    if depth != 1:
        raise Skip("braces")
    # Forward data-flow: the registers whose local may differ from ctx at the start of each line.
    inn = [0] * (n + 1)
    seen = [False] * (n + 1)
    seen[0] = True
    changed = True
    while changed:
        changed = False
        for i in range(n):
            if not seen[i]:
                continue
            out = 0 if clears[i] else (inn[i] | writes[i])
            if isctx[i]:
                # A goto inside a line that names ctx reads the locals again first.
                out_goto = 0
            else:
                out_goto = inn[i] | writes[i]
            for j, s in enumerate(succ[i]):
                o = out if falls[i] and j == 0 else out_goto
                if not seen[s] or (inn[s] | o) != inn[s]:
                    inn[s] |= o
                    seen[s] = True
                    changed = True
    written = 0
    for w in writes:
        written |= w
    res = [head]
    decl = " ".join(f"{ctype(b)} {name(b)} = {field(b)};" for b in bits(used))
    res.append("        " + decl)
    rl = reload(used)
    for i, l in enumerate(body):
        if isctx[i]:
            f = inn[i] & written
            if f:
                res.append("        " + flush(f))
            if SWITCH_CTR.match(l):
                res.append(l)
            else:
                res.append(GOTO.sub(lambda m: "{ " + rl + " goto " + m.group(1) + "; }", l))
            if NVKEEP and GUEST_CALL.match(l):
                if used & ~NONVOL:
                    res.append("        " + reload(used & ~NONVOL))
            else:
                res.append("        " + rl)
        else:
            l2 = R.sub(lambda m: name(bit(m)), l)
            if RET.search(l2):
                f = (inn[i] | writes[i]) & written
                if f:
                    l2 = RET.sub("{ " + flush(f) + " return; }", l2)
            res.append(l2)
    if seen[n] and inn[n] & written:
        res.append("        " + flush(inn[n] & written))
    res.append("}")
    return res


# With tools/ppu_flow.py's facts (DESNX_PPU_FLOW, default on when CMake gives them): what each function reads of ctx, and
# what its callers read after it. See its head for the rules; here, for each register of the function,
#   D  its local may not be what ctx has,   L  its local may not be what it was at entry,   C  ctx may not have that.
# It is written back where it is needed and D and (L or C); at a return or a tail jump the registers a callee gives back
# all are, by the same test: one never written to ctx on the way costs nothing.
# DESNX_PPU_POISON=1 (when the chunks are made): a register found useless is not left alone but filled with POISON, so
# that a wrong fact shows at once.
POISON = os.environ.get("DESNX_PPU_POISON", "0") == "1"
# A call writes its return address to ctx->lr first. Where tools/ppu_flow.py shows that nothing the call reaches reads lr
# (a function that calls nothing never saves it), that store is left out: 68,000 of the 223,000 (2026-12-29). A freeze's
# report (ctx->lr of each thread) then names an earlier call. DESNX_PPU_NOLR=0 (when the chunks are made): all are kept.
NOLR = os.environ.get("DESNX_PPU_NOLR", "1") != "0"
SETLR = re.compile(r"ctx->lr = 0x[0-9A-Fa-f]+; ")
SAVE_STMT = re.compile(r"^\s*(?:vm_run_put64\(|vm_write64_stk\(|\{ uint64_t (?:tmp|ea)\b)")


def poison(mask):
    out = []
    for b in bits(mask):
        if b >= 74:
            out.append("{ const uint64_t _p = 0x7FF4DEAD0000%04XULL; memcpy(&%s, &_p, 8); }" % (b, field(b)))
        elif b >= 42:
            out.append("memset(&%s, 0x%02X, 16);" % (field(b), 0xA0 + b - 42))
        elif 32 <= b < 40:
            out.append("%s = 0;" % field(b))
        else:
            out.append("%s = 0xDEAD0000DEAD%04XULL;" % (field(b), b))
    return " ".join(out)


def rewrite_flow(head, body, facts):
    import ppu_flow as W
    m = FUNC_START.match(head)
    name_ = m.group(1)[5:]
    f = W.scan(name_, body, W.host_of)
    if f.why:
        raise Skip(f.why)
    if not f.names:
        raise Skip("no register")
    n = f.n
    use = lambda x: facts.get(x, (W.ALL, 0))[0]
    ret = facts[name_][1]
    # What may be read after each line (for the volatile registers a callee may leave as they are).
    live = [0] * (n + 1)
    live[n] = ret
    changed = True
    while changed:
        changed = False
        for i in range(n - 1, -1, -1):
            x = live[i + 1] if f.falls[i] else 0
            for s in f.succ[i]:
                x |= live[s]
            k = f.kind[i]
            if k == W.CALLS:
                x = (use(f.tgt[i]) | x & (W.RESULT | W.G(2) | NONVOL)) & ~(W.LR if f.setlr[i] else 0)
            elif k == W.TAILS:
                x |= f.gen[i] | use(f.tgt[i]) | ret
            elif k == W.SWITCH:
                x |= W.ARGS | ret
            else:
                if f.ret[i]:
                    x |= ret
                x = f.gen[i] | f.may.get(i, 0) | x & ~f.kill[i]
            if x != live[i]:
                live[i] = x
                changed = True
    used = f.names
    vol = ~NONVOL & W.ALL

    def before(i):
        """(what the line needs in ctx, what it may change there)"""
        k = f.kind[i]
        if k == W.CALLS:
            return use(f.tgt[i]) & ~(W.LR if f.setlr[i] else 0) | live[i + 1] & vol & (W.RESULT | W.G(2)), vol
        if k == W.TAILS:
            return NONVOL | use(f.tgt[i]) | ret, 0
        if k == W.SWITCH:
            return W.ALL, 0
        if k == W.MFCR:
            return W.CRF, 0
        if k == W.HOST:
            own = W.ALL if f.ret[i] or "lv2_syscall" in body[i] else 0
            return own | f.gen[i] | f.writes[i] | vol, f.writes[i] | vol
        if k == W.RETS:
            return NONVOL | ret, 0
        return 0, 0

    def step(i, s):
        """(D, L, C) after line i (past its write-backs)."""
        d, l, c = s
        need, change = before(i)
        k = f.kind[i]
        if k in (W.CALLS, W.HOST, W.MFCR):
            fl = d & (l | c) & need & used
            if POISON and k == W.CALLS:
                bad = d & (l | c) & ~need & NONVOL & used & ~2
                c |= bad
            d &= ~fl
            c = c & ~fl | l & fl
            d &= ~change
            l |= change
            c |= change
        w = f.writes[i]
        if k in (W.HOST,):
            return d, l, c
        if w:
            d |= w
            l |= w
            if f.rest[i] is not None:
                l &= ~(1 << f.rest[i])
            if w & 2 and f.delta[i + 1] == 0 and f.delta[i + 1] is not False:
                l &= ~2
        return d, l, c

    inn = [None] * (n + 1)
    inn[0] = (0, 0, 0)
    todo = [0]
    while todo:
        i = todo.pop()
        while i < n:
            o = step(i, inn[i])
            nxt = list(f.succ[i]) + ([i + 1] if f.falls[i] else [])
            go = None
            for s in nxt:
                was = inn[s]
                now = o if was is None else (was[0] | o[0], was[1] | o[1], was[2] | o[2])
                if now != was:
                    inn[s] = now
                    if s == i + 1:
                        go = s
                    else:
                        todo.append(s)
            if go is None:
                break
            i = go
    sp = "        "
    res = [head]
    snap = [b for b in bits(f.snap) if b not in f.top]
    dead_top = set(f.top)
    rl = lambda mask: reload(mask & used)
    out = []
    drop = {i for i in f.saves}
    for i, l in enumerate(body):
        k = f.kind[i]
        st = inn[i]
        if st is None:                      # (never reached: as it was, on the locals)
            st = (W.ALL, W.ALL, W.ALL)
        d, lo, c = st
        need, change = before(i)
        fl = d & (lo | c) & need & used
        if k == W.PLAIN:
            if i in drop and SAVE_STMT.match(l):
                continue
            if f.rest[i] is not None and f.rest[i] not in f.top:
                out.append(sp + "%s = _csx_%d;" % (name(f.rest[i]), f.rest[i]))
                continue
            out.append(REG_VF.sub(lambda m: name(bit(m)), l))
        elif k == W.MFCR:
            if fl:
                out.append(sp + flush(fl))
            out.append(re.sub(r"ctx->gpr\[(\d+)\]", r"_lg\1", l))
        elif k == W.CALLS:
            if fl:
                out.append(sp + flush(fl))
            if POISON:
                bad = d & (lo | c) & ~need & used & ~2 & ~(W.LR if f.setlr[i] else 0)
                if bad:
                    out.append(sp + poison(bad))
            if NOLR and f.setlr[i] and not use(f.tgt[i]) & W.LR:
                l = SETLR.sub(poison(W.LR) + " " if POISON else "", l, count=1)
            out.append(l)
            if used & vol:
                out.append(sp + rl(vol))
        elif k == W.HOST:
            if fl:
                out.append(sp + flush(fl))
            out.append(GOTO.sub(lambda m: "{ " + rl(change) + " goto " + m.group(1) + "; }", l))
            if f.falls[i] and change & used:
                out.append(sp + rl(change))
        elif k == W.SWITCH:
            l2 = REG_VF.sub(lambda m: name(bit(m)), l)
            out.append(l2.replace("default: ps3_indirect_call(ctx); return;", "default: " + flush(fl) + " ps3_indirect_call(ctx); return;"))
        else:                               # a return or a tail jump, on a condition or not
            l2 = REG_VF.sub(lambda m: name(bit(m)), l)
            extra = flush(fl)
            if POISON:
                bad = d & (lo | c) & ~need & used & vol
                if bad:
                    extra += " " + poison(bad)
            if extra:
                l2 = RET.sub("{ " + extra + " return; }", l2)
            out.append(l2)
    if inn[n] is not None:
        d, lo, c = inn[n]
        fl = d & (lo | c) & (NONVOL | ret) & used
        if fl:
            out.append(sp + flush(fl))
    decl = " ".join(f"{ctype(b)} {name(b)} = {field(b)};" for b in bits(used))
    res.append(sp + decl)
    if snap:
        res.append(sp + " ".join(f"const {ctype(b)} _csx_{b} = {name(b)};" for b in snap))
    res += out
    res.append("}")
    return res


# The lift's VMX helpers as arm64 NEON, always in line (a lift made before ppu_lifter.py had them).
VLD_OLD = 'static inline void ppu_vldf4(const void* v, float o[4]) {\n    const uint8_t* p = (const uint8_t*)v;\n    for (int i = 0; i < 4; i++) { uint32_t b; memcpy(&b, p + i*4, 4); b = ppu_vbswap32(b); memcpy(&o[i], &b, 4); }\n}\nstatic inline void ppu_vstf4(void* v, const float in[4]) {\n    uint8_t* p = (uint8_t*)v;\n    for (int i = 0; i < 4; i++) { uint32_t b; memcpy(&b, &in[i], 4); b = ppu_vbswap32(b); memcpy(p + i*4, &b, 4); }\n}\nstatic inline void ppu_vldu4(const void* v, uint32_t o[4]) {\n    const uint8_t* p = (const uint8_t*)v;\n    for (int i = 0; i < 4; i++) { uint32_t b; memcpy(&b, p + i*4, 4); o[i] = ppu_vbswap32(b); }\n}\nstatic inline void ppu_vstu4(void* v, const uint32_t in[4]) {\n    uint8_t* p = (uint8_t*)v;\n    for (int i = 0; i < 4; i++) { uint32_t b = ppu_vbswap32(in[i]); memcpy(p + i*4, &b, 4); }\n}\n'
VLD_NEW = '#if defined(__aarch64__) && !defined(PPU_VLD_SCALAR)\n/* arm64: one load and one rev32 a vector, always in line (out of line they were ~2% of HighGraphics) */\n#include <arm_neon.h>\nstatic inline __attribute__((always_inline)) void ppu_vldf4(const void* v, float o[4]) {\n    vst1q_f32(o, vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8((const uint8_t*)v))));\n}\nstatic inline __attribute__((always_inline)) void ppu_vstf4(void* v, const float in[4]) {\n    vst1q_u8((uint8_t*)v, vrev32q_u8(vreinterpretq_u8_f32(vld1q_f32(in))));\n}\nstatic inline __attribute__((always_inline)) void ppu_vldu4(const void* v, uint32_t o[4]) {\n    vst1q_u32(o, vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8((const uint8_t*)v))));\n}\nstatic inline __attribute__((always_inline)) void ppu_vstu4(void* v, const uint32_t in[4]) {\n    vst1q_u8((uint8_t*)v, vrev32q_u8(vreinterpretq_u8_u32(vld1q_u32(in))));\n}\n#else\nstatic inline void ppu_vldf4(const void* v, float o[4]) {\n    const uint8_t* p = (const uint8_t*)v;\n    for (int i = 0; i < 4; i++) { uint32_t b; memcpy(&b, p + i*4, 4); b = ppu_vbswap32(b); memcpy(&o[i], &b, 4); }\n}\nstatic inline void ppu_vstf4(void* v, const float in[4]) {\n    uint8_t* p = (uint8_t*)v;\n    for (int i = 0; i < 4; i++) { uint32_t b; memcpy(&b, &in[i], 4); b = ppu_vbswap32(b); memcpy(p + i*4, &b, 4); }\n}\nstatic inline void ppu_vldu4(const void* v, uint32_t o[4]) {\n    const uint8_t* p = (const uint8_t*)v;\n    for (int i = 0; i < 4; i++) { uint32_t b; memcpy(&b, p + i*4, 4); o[i] = ppu_vbswap32(b); }\n}\nstatic inline void ppu_vstu4(void* v, const uint32_t in[4]) {\n    uint8_t* p = (uint8_t*)v;\n    for (int i = 0; i < 4; i++) { uint32_t b = ppu_vbswap32(in[i]); memcpy(p + i*4, &b, 4); }\n}\n#endif\n'


# The functions where the profile (tools/piles.py, console/l_piles_p1) found the guest memory accessors called
# out of line: there they become the always-inline _ai ones (ppu_lift.h). DESNX_PPU_HOT=0: none.
HOT_FILE = pathlib.Path(__file__).with_name("ppu_hot.txt")
HOT = set()
if HOT_FILE.exists() and os.environ.get("DESNX_PPU_HOT", "1") != "0":
    HOT = {l.strip() for l in HOT_FILE.read_text().split("\n") if l.strip() and not l.startswith("#")}
VM_ACC = re.compile(r"\bvm_(read|write)(8|16|32|64)(_stk)?\(")


def hot_body(body):
    return [VM_ACC.sub(lambda m: m.group(0)[:-1] + "_ai(", l) for l in body]


# The x86-shaped VMX helpers as the arm64 instruction each is (ps3emu/ppu_vmx_neon.h): vperm one tbl, lvlx/lvrx one
# tbl, vmaxfp/vminfp FMAX/FMIN, and vmaddfp's loop (28,000 of them) one fused FMLA, as the PPU's (one rounding).
# DESNX_PPU_NEON=0 (when the chunks are made): none; DESNX_PPU_VFMA=0: vmaddfp stays the loop.
NEON = os.environ.get("DESNX_PPU_NEON", "1") != "0"
VFMA = os.environ.get("DESNX_PPU_VFMA", "1") != "0"
# A vperm whose two sources are one register (5,762 of 8,037): a tbl on that register. DESNX_PPU_VPERM1=0: on the pair.
VPERM1 = os.environ.get("DESNX_PPU_VPERM1", "1") != "0"
VPERM_SAME = re.compile(r"\bppu_vperm_n\((&[^,;]+), (&[^,;]+), \2, (&[^,;)]+)\);")
NEON_CALLS = re.compile(r"\b(ppu_vperm|ppu_lvlx|ppu_lvrx|ppu_vmaxfp|ppu_vminfp)\(")
VMADD = re.compile(r"\{ float a\[4\],b\[4\],c\[4\],d\[4\]; ppu_vldf4\(([^,;]+),a\); ppu_vldf4\(([^,;]+),b\); "
                   r"ppu_vldf4\(([^,;]+),c\); for\(int i=0;i<4;i\+\+\) d\[i\]=a\[i\]\*c\[i\]\+b\[i\]; "
                   r"ppu_vstf4\(([^,;]+),d\); \}")


# Store cards (ps3emu/vm_cards.h, DESNX_PPU_CARDS, default on): the lift's vector stores write guest memory with a
# memcpy of their own, not through vm_write*; each stamps its page's card as well.
CARDS = os.environ.get("DESNX_PPU_CARDS", "1") != "0"
VSTORE = "memcpy(vm_base + (uint32_t)ea, "


def cards_text(text):
    at = text.find("\nvoid func_")
    if at < 0 or VSTORE not in text:
        return text
    head = "\n#include \"ps3emu/vm_cards.h\"\n"
    return text[:at] + head + text[at:].replace(VSTORE, "vm_card_memcpy(vm_base, (uint32_t)ea, ")


# A cache at each indirect call site (ps3emu/ppu_icall_site.h, DESNX_PPU_ICALL_SITE, default on): the site calls the
# target it found last at once, without the runtime's thunk, diagnostic tests and table lookup.
ICALL = os.environ.get("DESNX_PPU_ICALL_SITE", "1") != "0"
ICALL_OLD = "ps3_indirect_call(ctx); DRAIN_TRAMPOLINE(ctx);"


def icall_text(text):
    at = text.find("\nvoid func_")
    if at < 0 or ICALL_OLD not in text:
        return text
    head = "\n#include \"ps3emu/ppu_icall_site.h\"\n"
    return text[:at] + head + text[at:].replace(ICALL_OLD, "PS3_ICALL_SITE(ctx); DRAIN_TRAMPOLINE(ctx);")


def neon_text(text):
    head = "#if defined(__aarch64__)\n#include \"ps3emu/ppu_vmx_neon.h\"\n#endif\n"
    at = text.find("\nvoid func_")
    if at < 0:
        return text
    body = text[at:]
    body = NEON_CALLS.sub(lambda m: m.group(1) + "_n(", body)
    if VPERM1:
        body = VPERM_SAME.sub(r"ppu_vperm1_n(\1, \2, \3);", body)
    if VFMA:
        body = VMADD.sub(lambda m: "ppu_vmaddfp_n(%s, %s, %s, %s);" % (m.group(4), m.group(1), m.group(3), m.group(2)), body)
    return text[:at] + "\n" + head + body


# A compiler barrier on every backward goto (DESNX_PPU_BACKEDGE, default on). Guest loads are plain C loads: in a
# loop that neither stores nor calls, GCC may load once before it. A guest loop that waits on a byte another thread
# sets (the Havok PPU thread in func_01292030 waits for an SPU job's status, 2026-12-11) then never sees it change: the
# PGO build had made it "b ." and the game froze in m08. The barrier is an empty asm with a memory clobber: no
# instruction, guest memory read again on each turn.
BACKEDGE = os.environ.get("DESNX_PPU_BACKEDGE", "1") != "0"
BARRIER = '__asm__ __volatile__("" ::: "memory"); '
GOTO_ADDR = re.compile(r"\bgoto loc_([0-9A-Fa-f]+);")
FUNC_ADDR = re.compile(r"^(?:static )?void func_([0-9A-Fa-f]{8})\(ppu_context\* ctx\) \{$")


def backedge_lines(lines):
    here = None
    n = 0
    for k, l in enumerate(lines):
        m = FUNC_ADDR.match(l)
        if m:
            here = int(m.group(1), 16); continue
        m = LABEL.match(l)
        if m:
            here = int(m.group(1)[4:], 16); continue
        if here is None or "goto loc_" not in l or l.lstrip().startswith("switch"):
            continue
        def sub(g):
            nonlocal n
            if int(g.group(1), 16) > here:
                return g.group(0)
            n += 1
            return "{ " + BARRIER + g.group(0) + " }"
        lines[k] = GOTO_ADDR.sub(sub, l)
    return n


# The loads that can be the GCM reference register, whose read makes the fences advance (ppu_loader.cpp, GCM_REFPOLL):
# the control register's pointer + 8, or an address computed some other way. They keep the test for it in a build with
# DESNX_VM_DIRECT (ps3emu/ppu_lift.h, PPU_VM_DIRECT); a load at any other constant offset cannot be it. Without that
# option vm_read32_ref is vm_read32.
RD32_PLAIN = re.compile(r"\bvm_read32\((?!ctx->gpr\[\d+\] \+ (?!0x0*8\)|8\))-?(?:0x[0-9A-Fa-f]+|\d+)\))")


def ref_text(text):
    at = text.find("\nvoid func_")
    if at < 0:
        return text
    return text[:at] + RD32_PLAIN.sub("vm_read32_ref(", text[at:])


# The commands HighGraphics writes for SPU image 2 (src/game/ppu_native_ring.inc): the game's code puts an entry at put, a
# full barrier, then put = put + 16, about 800 times over. Here the barrier and that store become one call,
# desnx_ring_put(control block, new put), which may see that the command sets what is already so and leave put where it
# is: the next command, which reads put again, takes the same entry (DESNX_RING_SKIP). Only where the text between is
# plain (no call, no label) and the register that held the new put is never read again (ring_dead); any other barrier
# followed by a store of put, but for the jump back to the first entry (a type 1 in plain sight), gets
# desnx_ring_seen(put), which reads the entry about to go out, so that none is missed. DESNX_PPU_RING=0: none.
RING = os.environ.get("DESNX_PPU_RING", "1") != "0"
RING_WR = re.compile(r"^\s*vm_write32(?:_\w+)?\((\w+) \+ 0x80, (\w+)\);\s*$")
RING_STOP = re.compile(r"^loc_|\bgoto\b|\breturn\b|\bctx\b|DRAIN_TRAMPOLINE|PPU_FENCE")


def ring_dead(body, k, x, labels):
    """x, a local, is not read on any path from line k (a flush of it to ctx is no read: r9 and its like, which no call
    takes unset) before it is set."""
    seen = set()
    todo = [k]
    word = re.compile(r"\b%s\b" % x)
    setx = re.compile(r"^\s*%s = (.*)$" % x)
    flushx = re.compile(r"ctx->gpr\[\d+\] = %s;" % x)
    while todo:
        i = todo.pop()
        while i < len(body):
            if i in seen:
                break
            seen.add(i)
            l = flushx.sub("", body[i])
            m = setx.match(l)
            if m:
                if word.search(m.group(1)):
                    return False
                break
            if re.search(r"(?:^|[{;])\s*%s = ctx->gpr" % x, l) and not word.search(re.sub(r"\b%s = ctx->gpr\[\d+\];" % x, "", l)):
                break
            if word.search(l):
                return False
            for g in GOTO_ADDR.findall(l):
                if ("loc_" + g) in labels:
                    todo.append(labels["loc_" + g])
            if re.match(r"\s*(?:goto loc_\w+;|return;)", l):
                break
            i += 1
    return True


RING_W0 = re.compile(r"vm_write32(?:_\w+)?\(\w+ \+ 0x0, (\w+)\);|vm_run_put32\(_sr \+ 0, (\w+)\);")


def ring_jump(body, k):
    """The entry written before the barrier at k is a jump: its first word is a register just set to 1."""
    for i in range(k - 1, max(-1, k - 14), -1):
        if LABEL.match(body[i]):
            return False
        m = RING_W0.search(body[i])
        if m:
            x = m.group(1) or m.group(2)
            for q in range(i - 1, max(-1, i - 14), -1):
                if LABEL.match(body[q]):
                    return False
                if re.match(r"\s*%s = " % x, body[q]):
                    return bool(re.match(r"\s*%s = \(int64_t\)\(int32_t\)\((?:1|0x1)\);" % x, body[q]))
            return False
    return False


def ring_lines(lines, left=None):
    """Rewrites lines in place; returns (barriers before a store of put, those replaced). left: gets the others."""
    seen = done = 0
    i = 0
    while i < len(lines):
        if not FUNC_START.match(lines[i]):
            i += 1
            continue
        j = i + 1
        while lines[j] != "}":
            j += 1
        body = lines[i + 1:j]
        labels = {l[:-1]: k for k, l in enumerate(body) if LABEL.match(l)}
        for k, l in enumerate(body):
            if "PPU_FENCE(seq_cst);" not in l:
                continue
            for w in range(k + 1, min(k + 14, len(body))):
                m = RING_WR.match(body[w])
                if m or RING_STOP.search(body[w]):
                    break
            else:
                continue
            if not m:
                continue
            seen += 1
            c, x = m.group(1), m.group(2)
            between = body[k + 1:w]
            rd = [n for n, b in enumerate(between) if re.match(r"\s*%s = vm_read32(?:_\w+)?\(%s \+ 0x80\);" % (x, c), b)]
            def other(why):
                nonlocal done
                if ring_jump(body, k):
                    return
                ok = not any(re.match(r"\s*%s = " % c, b) for b in between)
                if ok:
                    body[k] = body[k].rstrip() + " desnx_ring_seen(vm_read32((uint32_t)%s + 0x80));" % c
                    if "/*" in body[k]:   # (the lift's comment ends the line)
                        body[k] = "        PPU_FENCE(seq_cst); desnx_ring_seen(vm_read32((uint32_t)%s + 0x80));" % c
                else:   # (c set in between: just before the store)
                    body[w] = "        desnx_ring_seen(vm_read32((uint32_t)%s + 0x80));%s" % (c, body[w])
                if left is not None:
                    left.append((lines[i], k, why, ok))
            if len(rd) != 1:
                other("put not read once")
                continue
            after = [b for b in between[rd[0] + 1:] if re.search(r"\b%s\b" % x, b) or re.match(r"\s*%s = " % c, b)]
            if len(after) != 1 or not re.match(r"\s*%s = %s \+ \(int64_t\)\(0x10\);" % (x, x), after[0]):
                other("not put + 16")
                continue
            if any("vm_write" in b or "vm_st_run" in b for b in between) or not ring_dead(body, w + 1, x, labels):
                other("the new put is read again")
                continue
            body[k] = body[k].replace("PPU_FENCE(seq_cst);", "/* desnx_ring_put below */", 1)
            body[w] = "        desnx_ring_put((uint32_t)%s, (uint32_t)%s);" % (c, x)
            done += 1
        lines[i + 1:j] = body
        i = j + 1
    if seen:
        at = next(k for k, l in enumerate(lines) if FUNC_START.match(l))
        lines[at:at] = ['extern "C" void desnx_ring_put(uint32_t c, uint32_t put);   /* src/game/ppu_native_ring.inc */',
                        'extern "C" void desnx_ring_seen(uint32_t entry);']
    return seen, done


def prepare(text):
    """The lifted chunk with its helpers as this port has them; the functions' lines are then what rewrite() takes."""
    if VLD_OLD in text and "PPU_VLD_SCALAR" not in text:
        text = text.replace(VLD_OLD, VLD_NEW, 1)
    if NEON:
        text = neon_text(text)
    if CARDS:
        text = cards_text(text)
    if ICALL:
        text = icall_text(text)
    return ref_text(text)


def do_file(args):
    src, dst, only = args[:3]
    facts = None
    if len(args) > 3 and args[3] and os.environ.get("DESNX_PPU_FLOW", "1") != "0":
        import pickle
        import ppu_flow as W
        facts = pickle.loads(pathlib.Path(args[3]).read_bytes())
        W.HOSTS = W.Host(W.host_files(pathlib.Path(__file__).resolve().parent.parent))
    lines = prepare(pathlib.Path(src).read_text()).split("\n")
    out = []
    i = 0
    done = skipped = 0
    reasons = {}
    while i < len(lines):
        m = FUNC_START.match(lines[i])
        if not m:
            out.append(lines[i])
            i += 1
            continue
        j = i + 1
        while lines[j] != "}":
            j += 1
        body = lines[i + 1:j]
        if m.group(1) in HOT and not facts:
            body = hot_body(body)
            lines[i + 1:j] = body
        if only is not None and m.group(1) not in only:
            out.extend(lines[i:j + 1])
        else:
            try:
                new = rewrite_flow(lines[i], body, facts) if facts else rewrite(lines[i], body)
                out.extend(hot_body(new) if facts and m.group(1) in HOT else new)
                done += 1
            except Skip as e:
                out.extend([lines[i]] + (hot_body(body) if facts and m.group(1) in HOT else body) + ["}"])
                skipped += 1
                reasons[str(e)] = reasons.get(str(e), 0) + 1
        i = j + 1
    if BACKEDGE:
        backedge_lines(out)
    if RING:
        ring_lines(out)
    pathlib.Path(dst).write_text("\n".join(out))
    return os.path.basename(src), done, skipped, reasons


def main():
    if len(sys.argv) in (4, 5) and sys.argv[1] == "--file":
        tmp = sys.argv[3] + ".tmp"
        do_file((sys.argv[2], tmp, None, sys.argv[4] if len(sys.argv) == 5 else None))
        if os.path.exists(sys.argv[3]) and open(sys.argv[3], "rb").read() == open(tmp, "rb").read():
            os.remove(tmp)              # (the same: Ninja compiles nothing again)
        else:
            os.replace(tmp, sys.argv[3])
        return 0
    ap = argparse.ArgumentParser()
    ap.add_argument("lift")
    ap.add_argument("out")
    ap.add_argument("--only", help="comma-separated function names (default: every function)")
    ap.add_argument("-j", type=int, default=os.cpu_count())
    a = ap.parse_args()
    lift = pathlib.Path(a.lift).resolve()
    out = pathlib.Path(a.out)
    (out / "recomp").mkdir(parents=True, exist_ok=True)
    spu = out / "spu"
    if not spu.exists():
        spu.symlink_to(os.path.relpath(lift / "spu", out))
    for h in (lift / "recomp").glob("*.h"):
        (out / "recomp" / h.name).write_bytes(h.read_bytes())
    for c in (lift / "recomp").glob("*.cpp"):
        if not c.name.startswith("ppu_recomp_"):
            (out / "recomp" / c.name).write_bytes(c.read_bytes())
    only = set(a.only.split(",")) if a.only else None
    jobs = [(str(c), str(out / "recomp" / c.name), only) for c in sorted((lift / "recomp").glob("ppu_recomp_*.cpp"))]
    tot_d = tot_s = 0
    reasons = {}
    with Pool(a.j) as p:
        for fn, d, s, r in p.imap_unordered(do_file, jobs):
            tot_d += d
            tot_s += s
            for k, v in r.items():
                reasons[k] = reasons.get(k, 0) + v
    print(f"{tot_d} functions rewritten, {tot_s} left as they were: {reasons}")


if __name__ == "__main__":
    sys.exit(main())
