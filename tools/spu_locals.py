#!/usr/bin/env python3
"""Keep the SPU registers (ctx->gpr[0..127]) and the local store's pointer in locals of each lifted SPU function, as
tools/ppu_locals.py does for the PPU (piste 5 of PLAN.md's REPRISE, 2026-12-10).

  spu_locals.py <spu_recomp.c> <out .c>        (one image: what CMake does, DESNX_SPU_LOCALS)
  spu_locals.py <spu_recomp.c> <out .c> <re>   (only the functions whose name matches the regular expression <re>,
                                                as build_spu.py's SPU_LOCALS does for a few hot regions)

The lift reads and writes every register through ctx->gpr[n]; a local store write goes through a uint8_t* (ctx->ls),
which may alias *ctx, so after each one the compiler reloads every register and ctx->ls, and before it writes back
every register it changed: a quadword load, a quadword store and the reload of ctx->ls an instruction. Here each
function reads the registers it uses into locals at its start (u128 _sN), and ctx stays the truth only where code may
look at it:

  - spu_ls_read128 / spu_ls_write128 (ctx, ...) touch only the local store: they become spu_ls_read128_l /
    spu_ls_write128_l (_ls, ...), on the local _ls = ctx->ls;
  - SPU_RGOTO(ctx, tgt, fn, label) goes to label in the same function on its fast path: the locals stay; its slow
    path (a trampoline return) first writes back the locals that may differ (SPU_RGOTO_L);
  - spu_wrch_latch / spu_rdch_latch (ctx, ...) write or read only ctx's DMA latch fields: the locals stay;
  - any other line that names ctx outside gpr[n] (a call, SPU_RET, a channel, pc, host_depth...) is left as it was;
    before it, the locals that may differ from ctx are written back (a forward data-flow over the gotos says which);
    after it, every local and _ls are read again. A goto inside such a line reads them again first;
  - before a return, the locals that may differ are written back.

SPU_LS_PROBES must be 0 (the default): the _l accessors have no probes.
"""
import pathlib
import re
import sys

FUNC_START = re.compile(r"^(?:static )?void (spu_\w+)\(spu_context\* ctx(?:, uint32_t entry)?\) \{$")
REG = re.compile(r"ctx->gpr\[(\d+)\]")
LSACC = re.compile(r"\bspu_ls_(read|write)128\(ctx, ")
# The channel latches (spu_lifter.py's spu_wrch_latch / spu_rdch_latch): in place, only ctx's latch fields; their slow
# path (spu_wrch / spu_rdch while a channel diagnostic is on) reads the registers only for its prints.
LATCH = re.compile(r"\bspu_(wrch|rdch)_latch\(ctx, ")
RGOTO = re.compile(r"\bSPU_RGOTO\(ctx, (0x[0-9A-Fa-f]+u), (\w+), (loc_[0-9A-Fa-f]+)\)")
CTX = re.compile(r"\bctx\b")
GOTO = re.compile(r"\bgoto (loc_[0-9A-Fa-f]+);")
LABEL = re.compile(r"^(loc_[0-9A-Fa-f]+):\s*$")
RET = re.compile(r"\breturn;")
ASSIGN_OPS = r"(?:=(?!=)|\+=|-=|\*=|/=|%=|&=|\|=|\^=|<<=|>>=)"
WRITE = re.compile(r"ctx->gpr\[(\d+)\](?:\._\w+\[\d+\])?\s*" + ASSIGN_OPS)
INCDEC = re.compile(r"(?:\+\+|--)\s*ctx->gpr\[\d+\]|ctx->gpr\[\d+\](?:\._\w+\[\d+\])?\s*(?:\+\+|--)")
ADDR = re.compile(r"&\s*ctx->gpr\b|ctx->gpr\s*\+|ctx->gpr\[[^\d]")

HELPERS = r'''
/* tools/spu_locals.py: the local store's quadword accessors on a local pointer (spu_context.h's, without probes). */
#if SPU_LS_PROBES
#error "spu_locals.py: SPU_LS_PROBES must be 0"
#endif
static inline __attribute__((always_inline)) u128 spu_ls_read128_l(const uint8_t* ls, uint32_t lsa)
{
    u128 v;
    const uint8_t* p = ls + (lsa & (SPU_LS_MASK & ~0xFu));
    uint32_t w0, w1, w2, w3;
    memcpy(&w0, p, 4); memcpy(&w1, p + 4, 4); memcpy(&w2, p + 8, 4); memcpy(&w3, p + 12, 4);
    v._u32[0] = SPU_BSWAP32(w0); v._u32[1] = SPU_BSWAP32(w1); v._u32[2] = SPU_BSWAP32(w2); v._u32[3] = SPU_BSWAP32(w3);
    return v;
}
static inline __attribute__((always_inline)) void spu_ls_write128_l(uint8_t* ls, uint32_t lsa, u128 val)
{
    uint8_t* p = ls + (lsa & (SPU_LS_MASK & ~0xFu));
    uint32_t w0 = SPU_BSWAP32(val._u32[0]), w1 = SPU_BSWAP32(val._u32[1]);
    uint32_t w2 = SPU_BSWAP32(val._u32[2]), w3 = SPU_BSWAP32(val._u32[3]);
    memcpy(p, &w0, 4); memcpy(p + 4, &w1, 4); memcpy(p + 8, &w2, 4); memcpy(p + 12, &w3, 4);
}
/* SPU_RGOTO with the locals written back on its slow path (a return to the trampoline). */
#define SPU_RGOTO_L(ctx, tgt, fn, label, flush) do {                       \
        (ctx)->steps++;                                                     \
        if (g_spu_goto_slow || g_yz_lockstep_on || g_pm_flow_ctx ||         \
            ((ctx)->int_enable &&                                           \
             (__atomic_load_n(&(ctx)->event_status, __ATOMIC_RELAXED) &     \
              (ctx)->event_mask))) {                                        \
            flush (ctx)->pc = (tgt); g_spu_trampoline_fn = (fn); return;    \
        }                                                                   \
        goto label;                                                         \
    } while (0)
'''


def bits(mask):
    out, b = [], 0
    while mask:
        if mask & 1:
            out.append(b)
        mask >>= 1
        b += 1
    return out


def flush(mask):
    return " ".join(f"ctx->gpr[{b}] = _s{b};" for b in bits(mask))


def reload(mask):
    return " ".join(f"_s{b} = ctx->gpr[{b}];" for b in bits(mask)) + " _ls = ctx->ls;"


class Skip(Exception):
    pass


def rewrite(head, body):
    text = "\n".join(body)
    if "setjmp" in text:
        raise Skip("setjmp")
    if INCDEC.search(text):
        raise Skip("++/--")
    if ADDR.search(text):
        raise Skip("address of a register")
    used = 0
    for m in REG.finditer(text):
        used |= 1 << int(m.group(1))
    if not used:
        raise Skip("no register")
    n = len(body)
    labels = {}
    for i, l in enumerate(body):
        m = LABEL.match(l)
        if m:
            labels[m.group(1)] = i
    writes, isctx, clears, succ, falls, rgoto = [0] * n, [False] * n, [False] * n, [None] * n, [False] * n, [False] * n
    depth = 1
    for i, l in enumerate(body):
        d0 = depth
        depth += l.count("{") - l.count("}")
        w = 0
        for m in WRITE.finditer(l):
            w |= 1 << int(m.group(1))
        writes[i] = w
        rest = RGOTO.sub("", LATCH.sub("", LSACC.sub("", REG.sub("", l))))
        c = bool(CTX.search(rest))
        isctx[i] = c
        clears[i] = c and d0 == 1 and depth == 1
        rgoto[i] = bool(RGOTO.search(l))
        if c and rgoto[i]:
            raise Skip("SPU_RGOTO on a ctx line")
        st = l.strip()
        falls[i] = not (re.fullmatch(r"goto loc_[0-9A-Fa-f]+;", st) or st == "return;")
        s = [i + 1] if falls[i] else []
        for g in GOTO.findall(l) + [m.group(3) for m in RGOTO.finditer(l)]:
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
            out_goto = 0 if isctx[i] else (inn[i] | writes[i])
            for j, s in enumerate(succ[i]):
                o = out if falls[i] and j == 0 else out_goto
                if not seen[s] or (inn[s] | o) != inn[s]:
                    inn[s] |= o
                    seen[s] = True
                    changed = True
    written = 0
    for w in writes:
        written |= w
    res = [head, "        " + " ".join(f"u128 _s{b} = ctx->gpr[{b}];" for b in bits(used)) + " uint8_t* _ls = ctx->ls;"]
    rl = reload(used)
    for i, l in enumerate(body):
        if isctx[i]:
            f = inn[i] & written
            if f:
                res.append("        " + flush(f))
            res.append(GOTO.sub(lambda m: "{ " + rl + " goto " + m.group(1) + "; }", l))
            res.append("        " + rl)
        else:
            f = (inn[i] | writes[i]) & written
            l2 = LSACC.sub(lambda m: f"spu_ls_{m.group(1)}128_l(_ls, ", l)
            l2 = REG.sub(lambda m: "_s" + m.group(1), l2)
            l2 = RGOTO.sub(lambda m: f"SPU_RGOTO_L(ctx, {m.group(1)}, {m.group(2)}, {m.group(3)}, {flush(f)})", l2)
            if RET.search(l2) and not rgoto[i]:
                if f:
                    l2 = RET.sub("{ " + flush(f) + " return; }", l2)
            res.append(l2)
    if seen[n] and inn[n] & written:
        res.append("        " + flush(inn[n] & written))
    res.append("}")
    return res


def do_file(src, dst, only=None):
    text = pathlib.Path(src).read_text()
    d = str(pathlib.Path(src).resolve().parent)
    text = text.replace('#include "spu_recomp.h"', f'#include "{d}/spu_recomp.h"', 1)
    lines = text.split("\n")
    # the helpers after the includes at the top
    k = max(i for i, l in enumerate(lines[:40]) if l.startswith("#include")) + 1
    lines[k:k] = HELPERS.split("\n")
    out, i, done, skipped, reasons = [], 0, 0, 0, {}
    while i < len(lines):
        m = FUNC_START.match(lines[i])
        if not m:
            out.append(lines[i])
            i += 1
            continue
        j = i + 1
        while lines[j] != "}":
            j += 1
        if only is not None and not only.search(m.group(1)):
            out.extend(lines[i:j + 1])
            i = j + 1
            continue
        try:
            out.extend(rewrite(lines[i], lines[i + 1:j]))
            done += 1
        except Skip as e:
            out.extend(lines[i:j + 1])
            skipped += 1
            reasons[str(e)] = reasons.get(str(e), 0) + 1
        i = j + 1
    pathlib.Path(dst).write_text("\n".join(out))
    print(f"{pathlib.Path(src).parent.name}: {done} functions rewritten, {skipped} left as they were: {reasons}")


if __name__ == "__main__":
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    tmp = sys.argv[2] + ".tmp"
    do_file(sys.argv[1], tmp, re.compile(sys.argv[3]) if len(sys.argv) == 4 else None)
    pathlib.Path(tmp).replace(sys.argv[2])
