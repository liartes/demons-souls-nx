#!/usr/bin/env python3
"""spu_dead.py <spu_recomp.c> <out .c> : the lifted SPU code's short-lived values in locals (CMake: DESNX_SPU_DEAD).
spu_dead.py --check <spu_recomp.c> <out .c> [walks [seed [part parts]]] : random paths through both, every value read compared.

The lift writes every SPU register to ctx->gpr[n]. Most values are read once or twice a few instructions later and never
again, but the compiler has to store them all the same: ctx is visible to every call and at every return.

tools/spu_locals.py kept every register of a function in a local: worse (2026-12-10), as 128 of them do not fit in 32
NEON registers and all go back to ctx at each exit. Here only a value that nothing outside can read is taken out: made
by one line, read by the lines after it in the same straight run, and dead at the end of it. All other values are stored
by the same line as before. What is dead comes from a liveness analysis of the 128 registers over the whole image:

  - a goto, a conditional exit: what the target reads;
  - a call to a function of the image: what it reads before writing it (Image.reads: with nothing live at its returns), and what is
    live after the call; a jump to one through the trampoline: its live registers at its entry;
  - a return: r0, which its macro reads, and what is live after the calls of the functions it ends (Image.owners); after any call through a pointer too, and ABI
    below for another image or the host, for a function whose address is taken or that nothing here calls;
  - an indirect call: r0-r5, what the functions it may go to read of r7-r20 (those whose address is in the image's data or made by
    an instruction: tools/spu_const.py writes them at the head of the file; WIDE without that line) if this one may have set it
    since its last call or been given it (Func.given), and what is live after it;
  - a channel: r0-r5 (the runtime looks at a few registers, for its traces and the sound's waits); a halt: nothing, the program
    ends there (its trace may show a register that was not stored);
  - a stop: r0-r5, and as a return (the runtime reads r3, r4 and goes back by the link);
  - a jump table turned into a switch (spu_bi_switch.h): what its cases read; its way out goes to the same places, only by the
    trampoline;
  - a native hook of the runtime: r0-r5, what the lifted code after it reads, and every register number written in its source
    file, and ABI if it computes one (but for AUDITED); it may write any register.
    (A hook's check mode compares registers with the lift's, the dead ones too: build with DESNX_SPU_DEAD=OFF for it.)
  - a jump through a word just loaded from memory, no table of addresses after it: a call by pointer that ends the function,
    as such a call, and what is live after a call (a table comes right after its jump: its words read as stops; build_spu.py's BI_SWITCH
    has them all);
  - a jump to a number (an address with no code) or among words that are no instruction (messages lifted as code): never made;
  - any other indirect jump: what is live at any entry of the image (the runtime can only go to one of them), and WIDE;
  - the function of the messages (the SPU's printf) stores all the registers that may hold an argument, r4-r19: only those some
    call of the image gives it count, and their first word;
  - anything else that names ctx: all 128 registers.

  - a function that stores r80-r127 on the stack as it starts, to give them back at its end: that is no reading of them (what the
    caller still needs of them, the lines after the call say). But one that is jumped to, by its name or a pointer, gives them back to the caller of the one
    that jumps: those live after its calls are live at the jump; and where the code before it runs into it, or jumps to it in the
    same function, the store is a reading.

ABI: r0-r5 (link, stack, results, what the runtime reads) and r80-r127 (kept by the callee). WIDE, a jump to an unknown
place: r0-r20 and r80-r127. The jumps backwards get SPU_LS_SYNC
(spu_context.h): the local store may have been written by another thread. Not for YZ_LOCKSTEP, which compares all registers.

And a shuffle whose control was made by cwd, chd, cbd or cdd (or their x forms) earlier in the same straight run becomes
the insertion it is, spu_ins_w/h/b/d (spu_helpers.h): 5 instructions for some 15 with a pair of registers to make up. One
instruction (spu_put_w/h/b/d) where the control was made from the stack pointer, always on a quadword (ABI): the place is known
(SPU_DEAD_STACK=0 leaves that out, for tools/spu_banc, which starts a function in its middle with any stack pointer).

Then the values of which nothing reads more than the first word, a third of them (addresses, counts, tests): the same
analysis with two bits a register, word 0 and the rest. Such a local is an integer where that costs less than going to and
from a vector register; lqd + rotqby is the load of one word, and lqd + insertion + stqd of the same quadword the store of
one word. SPU_DEAD_WORDS=0 leaves this pass out: --check follows the text of the two versions and does not know these forms,
tools/spu_banc runs them.

Stores to other addresses may stand between such a lqd and its stqd (SPU_DEAD_RMW): the stqd writes the whole quadword back as
the lqd read it, so the SPU's compiler, which moved those stores there, knew them to be in other quadwords; if one were not, the
program itself would lose it. 0: only where the addresses alone show it. 2 (a build to check with): 1, and each such store
compares the quadword with what the lqd read, and says so when it changed between them ([spu-rmw], spu_rmw_check).
"""
import os, pathlib, re, sys

FUNC = re.compile(r"^(?:static )?void (spu_\w+)\(spu_context\* ctx(?:, uint32_t entry)?\) \{$")
WRAP = re.compile(r"^(?:static )?void (spu_\w+)\(spu_context\* ctx\) \{ (spu_\w+)\(ctx, 0x([0-9A-Fa-f]+)u\); \}$")
REG = re.compile(r"ctx->gpr\[(\d+)\]")
DEF = re.compile(r"^(\s*)ctx->gpr\[(\d+)\] = (.*;)\s*$")
PART = re.compile(r"^\s*ctx->gpr\[(\d+)\]\._\w+\[\d+\]\s*(?:=(?!=)|\+=|-=|\|=|&=|\^=)")
STORE = re.compile(r"^\s*spu_ls_write128\(ctx, .*\);\s*$")
SAFE = re.compile(r"\bspu_ls_(?:read|write)128\(ctx, |\bspu_(?:wrch|rdch)_latch\(ctx, |\bSPU_RGOTO\(ctx, 0x[0-9A-Fa-f]+u, \w+, loc_[0-9A-Fa-f]+\)")
RGOTO = re.compile(r"\bSPU_RGOTO(?:_[BF])?\(ctx, 0x[0-9A-Fa-f]+u, \w+, (loc_[0-9A-Fa-f]+)\)|\bgoto (loc_[0-9A-Fa-f]+);")
LABEL = re.compile(r"^(loc_[0-9A-Fa-f]+):\s*$")
H = r"0x[0-9A-Fa-f]+u?"
CASE = re.compile(r"^\s*case 0x[0-9A-Fa-f]+u: goto loc_")       # (the switch a region starts with)
TAKEN = re.compile(r"^/\* functions whose address is taken:((?: [0-9A-F]{8})*) \*/$")
NOP = re.compile(r"^\s*(?:/\*[^*]*\*/\s*;?|(?:/\*[^*]*\*/\s*)?spu_unsupported\(" + H + r", \"[^\"]*\"\);|spu_arch_fence\(\);)?\s*$")
CALL = re.compile(r"^\s*ctx->gpr\[(\d+)\] = spu_link\(" + H + r"\); \{ int32_t _si = \(int32_t\)ctx->image_id; "
                  r"(?:ctx->pc = (ctx->gpr\[\d+\])\._u32\[0\]; )?ctx->host_depth\+\+; (\w+)\(ctx\); spu_call_done\(ctx, " + H + r", _si\); \}\s*$")
COND = r"^\s*(?:if \(ctx->gpr\[\d+\]\._u(?:16|32)\[0\] [!=]= 0\) |(case " + H + r": ))?"
TAIL = re.compile(COND + r"\{? ?ctx->pc = " + H + r"; g_spu_trampoline_fn = (\w+); return; ?\}?\s*$")
RET = re.compile(COND + r"(?:SPU_RET\(ctx\);|\{ SPU_RET\(ctx\); \})\s*$")
LINKTAIL = re.compile(r"^\s*ctx->gpr\[\d+\] = spu_link\(")
HALT = re.compile(r"^\s*if \((?:\(int32_t\))?ctx->gpr\[\d+\]\._u32\[0\] (?:==|>) \((?:int32_t|uint32_t)\)\(-?\d+\)\) \{ extern void spu_halt\(spu_context\*\); fprintf\(.*\); ctx->status = SPU_STATUS_STOPPED_BY_HALT; spu_halt\(ctx\); return; \}\s*$")
CHAN = re.compile(r"^\s*(?:spu_wrch\(ctx, \w+, ctx->gpr\[\d+\]\);|ctx->gpr\[(\d+)\] = (?:spu_rdch\(ctx, \w+\)|spu_pref_u32\(spu_rchcnt\(ctx, \w+\)\));)\s*$")
STOP = re.compile(r"^\s*ctx->stop_code = (?:0u|" + H + ")" + r"; ctx->status = SPU_STATUS_STOPPED_BY_STOP; spu_stop\(ctx\);( if \(ctx->status != SPU_STATUS_RUNNING\))? return;\s*$")
BISW = re.compile(r"^\s*if \(spu_bi_switch_on\(ctx, [^()]*\)\) switch \(ctx->gpr\[(\d+)\]\._u32\[0\] & SPU_LS_MASK\) \{\s*$")
BI = re.compile(r"^\s*ctx->pc = ctx->gpr\[(\d+)\]\._u32\[0\]; g_spu_trampoline_fn = spu_indirect_branch; return;\s*$")
LINKTO = re.compile(r"^\s*ctx->gpr\[(\d+)\] = spu_link\(" + H + r"\); \{ ctx->pc = " + H + r"; g_spu_trampoline_fn = (\w+); return; \}\s*$")
JUMP = re.compile(r"^\s*(?:if \(ctx->gpr\[\d+\]\._u(?:16|32)\[0\] [!=]= 0\) \{ )?(?:ctx->int_enable = \d; )?ctx->pc = (?:ctx->gpr\[\d+\]\._u32\[0\]|" + H + r"); g_spu_trampoline_fn = spu_indirect_branch; return;(?: \})?\s*$")
HOOK = re.compile(r"^\s*if \((spu_hook_\w+)\(ctx\)\) (?:goto loc_[0-9A-Fa-f]+;|\{ SPU_RET\(ctx\); \})\s*$|"
                  r"^\s*switch \((spu_hook_\w+)\(ctx\)\) \{ case 0: break;(?: (?:case \d+|default): (?:goto loc_[0-9A-Fa-f]+|SPU_RET\(ctx\));)+ \}\s*$")
ALL = (1 << 128) - 1
LOOK = (1 << 6) - 1
KEPT = ALL >> 80 << 80
ABI = LOOK | KEPT
WIDE = ((1 << 21) - 1) | (ALL >> 80 << 80)
SAVED = re.compile(r"^\s*spu_ls_write128\(ctx, ctx->gpr\[1\]\._u32\[0\] \+ -?0x[0-9A-Fa-f]+, ctx->gpr\[(\d+)\]\);\s*$")


WORDS = os.environ.get("SPU_DEAD_WORDS", "1") != "0"
RMW = int(os.environ.get("SPU_DEAD_RMW", "1"))
STACK = os.environ.get("SPU_DEAD_STACK", "1") != "0"
RUNTIME = pathlib.Path(__file__).resolve().parent.parent / "third_party/ps3recomp/runtime/spu"
# Hooks whose source was read (2026-12-22): on entry they read only what the lifted code they stand for reads (its next line,
# which the analysis follows) and ABI; the other registers they name are results. Read it again when one of them changes.
AUDITED = {"spu_hook_ring_fetch", "spu_hook_ring_post", "spu_hook_state_diff", "spu_hook_entry_scan", "spu_hook_record_copy"}
# Blocks made from the lifted code they stand for (tools/spu_block_gen.py, with this same analysis): they read what it reads, and
# write what is read after it.
GENERATED = {"spu_hook_fx_8bc0", "spu_hook_fx_89f8", "spu_hook_fx_e230", "spu_hook_fx_e1d0"}
_hooks = {}


def hook_reads(name):
    """The registers whose number is written in the source file of a hook: r[5], g[80], ctx->gpr[12]; all the numbers of
    the file if an index is computed (they come from its tables of register numbers)."""
    if not _hooks:
        for p in list(RUNTIME.glob("*.c")) + list(RUNTIME.glob("*.inc")):
            s = p.read_text(errors="replace"); names = re.findall(r"^(?!\s|extern\b)[^;(]*\b(spu_hook_\w+)\(spu_context", s, re.M)
            if not names: continue
            s = re.sub(r"/\*.*?\*/|//[^\n]*", " ", s, flags=re.S)
            loose = re.search(r"\b(?:r|g)\[(?!i\]|\d+\])", s)
            num = re.findall(r"\b(0x[0-9A-Fa-f]+|\d+)[uU]?\b", s) if loose else re.findall(r"\b(?:r|g|gpr|gw|gn)\[(\d+)\]", s)
            m = 0
            for x in num:
                if int(x, 0 if x.startswith("0x") else 10) < 128: m |= 1 << int(x, 0 if x.startswith("0x") else 10)
            for h in names: _hooks[h] = LOOK if h in AUDITED else m | (ABI if loose else LOOK)
    if name not in _hooks: sys.exit("spu_dead: no definition of %s in %s (one made by a macro is not seen)" % (name, RUNTIME))
    return _hooks[name]


def hooks(dst):
    """What hook_reads finds, a hook a line, in dst, written when it changes: what the build makes the texts again for."""
    hook_reads("spu_hook_ring_fetch")
    new = "".join("%s %032x\n" % x for x in sorted(_hooks.items())); p = pathlib.Path(dst)
    if not p.exists() or p.read_text() != new: p.parent.mkdir(parents=True, exist_ok=True); p.write_text(new)


GIVEN = re.compile(r"^\s*ctx->gpr\[(\d+)\] = spu_ls_read128\(ctx, ctx->gpr\[1\]\._u32\[0\] \+ -?0x[0-9A-Fa-f]+\);\s*$")


def messages(fn, wrap):
    """The lines, (function, number), where the function of the messages stores a register no call gives it as an argument.
    And the other lines there. fn: name -> lines; wrap: name -> (function, label or address)."""
    out = set(); save = {}; every = set()
    for f, body in fn.items():
        i = 0
        while i < len(body):
            j = i
            while j < len(body) and (m := SAVED.match(body[j])) and int(m[1]) == 4 + j - i: j += 1
            if j - i == 16: save[f, i] = j
            i = max(j, i + 1)
    for (f, i), j in save.items():
        k = i                                   # its label, and the names it is called by
        while k > 0 and not LABEL.match(fn[f][k - 1]): k -= 1
        lab = LABEL.match(fn[f][k - 1])[1] if k else None; most = 3
        names = {x for x, (g, l) in wrap.items() if g == f and lab and (l if isinstance(l, str) else "loc_%08X" % l) == lab} | (set() if k else {f})
        for body in fn.values():
            for c, l in enumerate(body):
                if "(ctx); spu_call_done(" not in l and "g_spu_trampoline_fn = " not in l or not any(x in l for x in names): continue
                a, given = c - 1, set()
                while a >= 0 and not LABEL.match(body[a]) and not CALL.match(body[a]):
                    if m := DEF.match(body[a]): given.add(int(m[2]))
                    a -= 1
                r = 3
                while r + 1 in given: r += 1
                most = max(most, r)
        out |= {(f, i + r - 4) for r in range(max(most, 6) + 1, 20)}; every |= {(f, x) for x in range(i, j)}
    return out, every - out


def kept(fn, wrap, doors):
    """The lines, (function, number, register), where a function stores a register of its caller to give it back at its end.
    doors: the names functions are called by."""
    out = set()
    for x in doors:
        f, l = wrap.get(x, (x, None)); body = fn.get(f)
        if body is None: continue
        l = l if l is None or isinstance(l, str) else "loc_%08X" % l; i = 0 if l is None else body.index(l + ":") + 1 if l + ":" in body else None
        if i is None: continue
        back = {int(m[1]) for b in body if (m := GIVEN.match(b))}; made = set()
        while i < len(body):
            b = body[i]
            if (m := SAVED.match(b)) and 80 <= int(m[1]) <= 127 and int(m[1]) not in made and int(m[1]) in back: out.add((f, i, int(m[1])))
            elif m := DEF.match(b):
                if "ctx" in SAFE.sub("", REG.sub("", b)): break
                made.add(int(m[2]))
            elif not (NOP.match(b) or STORE.match(b) or HOOK.match(b)): break
            i += 1
    return out


def called(bodies):
    """The names the functions of these texts are called by."""
    out = set()
    for body in bodies:
        for l in body:
            if m := re.search(r"host_depth\+\+; (\w+)\(ctx\); spu_call_done\(", l): out.add(m[1])
    return out


def regs(text):
    r = 0
    for m in REG.finditer(text): r |= 1 << int(m[1])
    return r


class Func:
    """Per line: own = registers its text reads, full = wholly written, seen = what else may be read (fixed part), call /
    tail = the function it goes to, ret, ends = no register may stay in a local past it (a callee may write them)."""
    def __init__(self, name, body):
        n = len(body); self.name, self.body, self.n = name, body, n
        self.lab = {m[1]: i for i, l in enumerate(body) if (m := LABEL.match(l))}
        self.own, self.full, self.seen, self.succ = [0] * n, [0] * n, [0] * n, [()] * n
        self.to, self.ret, self.call, self.site = [None] * n, [False] * n, [False] * n, [False] * n; self.hook, self.jump = [False] * n, [False] * n
        self.inn = [0] * n + [ALL]; self.calls = {}; self.away = []; self.wide = {}      # (wide: seen in two halves, as words() has them)
        depth = 0; table = None                 # (table: the register of the jump table being read)
        for i, l in enumerate(body):
            d0 = depth; depth += l.count("{") - l.count("}"); st = l.strip(); nxt = (i + 1,)
            if m := BISW.match(l): table = m[1]; self.own[i] = regs(l); self.succ[i] = nxt; continue
            if table and st in ("default: break;", "}"): self.succ[i] = nxt; continue
            if table and (m := BI.match(l)) and m[1] == table:
                k = i - 1; self.own[i] = regs(l); table = None
                while not BISW.match(body[k]):
                    if t := RGOTO.search(body[k]): self.succ[i] += (self.lab[t[1] or t[2]],)
                    elif body[k].strip().startswith("case "): self.seen[i] = ABI; self.succ[i] = (); break
                    k -= 1
                continue
            if table and not st.startswith("case "): table = None
            if LABEL.match(l) or NOP.match(l): self.succ[i] = nxt; continue
            goes = [a or b for a, b in RGOTO.findall(l)]
            if any(g not in self.lab for g in goes): raise ValueError("%s: a goto out of the function" % name)
            always = bool(re.match(r"(SPU_RGOTO\(.*\);|goto loc_\w+;)$", st))
            self.succ[i] = (() if always else nxt) + tuple(self.lab[g] for g in goes)
            if m := CALL.match(l):
                self.full[i] = 1 << int(m[1]); self.own[i] = regs(m[2] or "") & ~self.full[i]; self.call[i] = self.site[i] = True
                if m[2]:
                    if m[3] != "spu_indirect_branch": self.seen[i] = ALL
                    else: self.seen[i] = LOOK | regs(m[2]); self.away.append(i)
                else: self.to[i] = m[3]
                continue
            if (m := LINKTO.match(l)) and m[2] != "spu_indirect_branch":
                self.full[i] = 1 << int(m[1]); self.to[i] = m[2]; self.call[i] = self.site[i] = True; continue
            if JUMP.match(l):
                if self.pointer(i) or "ctx->pc = 0x" in l or self.text(i): self.own[i] = regs(l); self.seen[i] = LOOK; self.away.append(i); self.ret[i] = True; self.succ[i] = nxt if st.startswith("if") else (); continue
                self.own[i] = regs(l); self.jump[i] = True; self.succ[i] = nxt if st.startswith("if") else (); continue
            if LINKTAIL.match(l): self.site[i] = True       # (another form of call: it comes back to the next line)
            if (m := TAIL.match(l)) and m[2] != "spu_indirect_branch":
                self.own[i] = regs(l); self.to[i] = m[2]
                self.succ[i] = nxt if re.match(r"(if|case)\b", st) else (); continue
            if m := STOP.match(l): self.seen[i] = LOOK; self.ret[i] = True; self.succ[i] = nxt if m[1] else (); continue
            if st == "spu_halt(ctx); return;": self.succ[i] = (); continue
            if m := HOOK.match(l):
                self.hook[i] = True
                if (m[1] or m[2]) in GENERATED: self.succ[i] = nxt; continue
                self.seen[i] = hook_reads(m[1] or m[2]); self.ret[i] = "SPU_RET" in l; continue
            if RET.match(l):
                self.own[i] = regs(l); self.seen[i] = 1; self.ret[i] = True; self.succ[i] = nxt if st.startswith("if") else (); continue
            if HALT.match(l): self.own[i] = regs(l); continue
            if m := CHAN.match(l):
                self.seen[i] = LOOK
                if m[1]: self.full[i] = 1 << int(m[1])
                else: self.own[i] = regs(l)
                continue
            rest = SAFE.sub("", REG.sub("", l))
            if "ctx" in rest or "return" in rest or d0 != depth or (d0 and not goes) or "++" in rest or "--" in rest: self.seen[i] = ALL; continue
            if m := DEF.match(l):
                if re.search(r"gpr\[\d+\](?:\._\w+\[\d+\])?\s*(?:[-+|&^]?=)(?!=)", m[3]): self.seen[i] = ALL; continue
                self.full[i] = 1 << int(m[2]); self.own[i] = regs(m[3])
            elif PART.match(l) or STORE.match(l) or goes or re.match(r"^\s*spu_(wrch|rdch)_latch\(", l):
                self.own[i] = regs(l)                       # (a partial write keeps the rest: a read)
            else: self.seen[i] = ALL
        if depth: raise ValueError("%s: braces" % name)
        self.pred = [[] for _ in range(n + 1)]
        for i, s in enumerate(self.succ):
            for j in s: self.pred[j].append(i)
        self.away = {i: self.given(i) for i in self.away}; self.exits = [i for i in range(n) if self.to[i] or self.ret[i] or self.jump[i] or i in self.away]
        self.work = list(range(n))

    def given(self, i):
        """The registers r7-r20 written on some way to line i since the last call; all of them if a way starts at an entry."""
        wrote, seen, work = 0, {i}, [i]
        while work:
            k = work.pop()
            if k == 0: return WIDE
            for p in self.pred[k]:
                if CASE.match(self.body[p]):    # (the switch at the head of a region: an entry, but for the line a call comes back to)
                    if k - 1 not in self.pred[k] or not (self.call[k - 1] or self.site[k - 1]): return WIDE
                elif p not in seen and not self.call[p] and not self.site[p]: seen.add(p); wrote |= self.full[p]; work.append(p)
        return wrote & WIDE

    def called_only(self, i, r):
        """Line i, among the stores a function starts with, is come to by calls (or jumps from other functions) alone, and with the
        register r as the caller left it. (The end of the switch a region starts with is its first function's entry.)"""
        door = self.body.index("    }") if self.body and self.body[0].lstrip().startswith("switch (entry)") else -1
        while True:
            come = [p for p in self.pred[i] if p != door and not CASE.match(self.body[p])]
            if any(p != i - 1 for p in come): return False
            if not come: return True
            i -= 1; b = self.body[i]; m = DEF.match(b)
            if m and (int(m[2]) == r or "ctx" in SAFE.sub("", REG.sub("", b))): return False
            if not (m or LABEL.match(b) or NOP.match(b) or STORE.match(b) or HOOK.match(b)): return False

    def leads(self, k):
        """Line k leads to a word that is no instruction: it is not code."""
        seen, work = {k}, [k]
        while work:
            i = work.pop()
            if i >= self.n: continue
            if '".word")' in self.body[i]: return True
            work += [j for j in self.succ[i] if j not in seen]; seen |= set(self.succ[i])
        return False

    def pointer(self, i):
        """Line i jumps through a word loaded from memory in the same straight run, and no jump table follows it."""
        m = BI.match(self.body[i])
        if not m: return False
        want, step = int(m[1]), 0
        for k in range(i - 1, -1, -1):
            l = self.body[k]
            if NOP.match(l): continue
            d = DEF.match(l)
            if not d:
                if STORE.match(l): continue
                return False
            if int(d[2]) != want: continue
            if step == 0:
                e = re.match(r"spu_rotqby\(ctx->gpr\[(\d+)\], ctx->gpr\[\d+\]\);$", d[3])
                if not e: return False
                want, step = int(e[1]), 1
            elif d[3].startswith("spu_ls_read128(ctx, "): break
            else: return False
        else: return False
        for k in range(i + 1, self.n):
            l = self.body[k]
            if LABEL.match(l) or NOP.match(l): continue
            return not STOP.match(l)
        return True

    def text(self, i):
        """Line i stands among words that are no instruction: the image's messages, lifted as if they were code."""
        for step in (-1, 1):
            k = i + step
            while 0 <= k < self.n and not LABEL.match(self.body[k]):
                if '".word")' in self.body[k]: return True
                k += step
        return False

    def leaves(self, i):
        """Line i goes to another function, by its name or through a pointer, which returns to our caller."""
        return not self.site[i] and not self.call[i] and bool(self.to[i] or i in self.away)

    def beyond(self, i, image):
        """What line i lets others read, besides its own text and the lines after it."""
        s = self.seen[i]
        if self.to[i]: s |= image.reads[self.to[i]] if self.call[i] and image.reads else image.entry(self.to[i])
        if self.ret[i]: s |= image.back(self, i)
        elif self.leaves(i): s |= image.back(self, i) & KEPT       # (it stores them, and gives them back to our caller)
        if self.jump[i]: s |= image.any
        if i in self.away: s |= image.arg & (self.away[i] | LOOK)
        return s

    def solve(self, image):
        inn, queued, work = self.inn, set(self.work), self.work
        while work:
            i = work.pop(); queued.discard(i); s = self.beyond(i, image); o = 0
            for j in self.succ[i]: o |= inn[j]
            v = ((o | (s if self.call[i] else 0)) & ~self.full[i]) | self.own[i] | (0 if self.call[i] else s)
            if v != inn[i]:
                inn[i] = v
                for p in self.pred[i]:
                    if p not in queued: queued.add(p); work.append(p)


class Image:
    def __init__(self, lines):
        self.fn, self.wrap, self.at, self.any, i = {}, {}, {}, WIDE, 0; taken = None
        while i < len(lines):
            if m := TAKEN.match(lines[i]): taken = set(m[1].split())
            elif m := WRAP.match(lines[i]): self.wrap[m[1]] = (m[2], "loc_%08X" % int(m[3], 16))
            elif m := FUNC.match(lines[i]):
                j = i + 1
                while lines[j] != "}": j += 1
                self.fn[m[1]] = Func(m[1], lines[i + 1:j]); self.at[i] = (m[1], j); i = j
            i += 1
        body = {x: f.body for x, f in self.fn.items()}
        none, self.said = messages(body, self.wrap)
        for f, i in none: self.fn[f].own[i] = 1 << 1
        for f, i, r in kept(body, self.wrap, called(body.values())):
            if self.fn[f].called_only(i, r): self.fn[f].own[i] = 1 << 1
        # (a region's body is entered by its wrappers only)
        self.entries = list(self.wrap) + [f for f in self.fn if "_spu_region_" not in f]
        def start(x):                           # (no way into a function's first line from the code before it, and no message after it)
            f, l = self.wrap.get(x, (x, None)); f = self.fn.get(f); k = f.lab.get(l, 0) if f and l else 0
            return not f or not f.leads(k) and all(p > k or CASE.match(f.body[p]) or k <= f.body.index("    }") + 1 for p in f.pred[k])
        self.aims = None if taken is None else [x for x in self.entries if x[-8:] in taken and start(x)]; self.arg = WIDE & ~KEPT if taken is None else LOOK
        self.owners(); self.reads = None
        for reads in (True, False):             # (first what the functions read themselves, their returns reading nothing)
            for f in self.fn.values(): f.inn = [0] * f.n + [0 if reads else ALL]; f.work = list(range(f.n))
            self.rets = [0] * self.count if reads else self.returns(lambda f, i: 0, ABI); again = True
            while again:
                again = False
                for f in self.fn.values(): f.solve(self)
                rets = self.rets if reads else self.returns(lambda f, i: f.inn[i + 1], ABI); top, arg = self.any, self.arg
                for x in self.entries: top |= self.entry(x)
                for x in self.aims or []: arg |= (self.reads[x] if self.reads else self.entry(x)) & WIDE & ~KEPT
                if (rets, top, arg) != (self.rets, self.any, self.arg): self.rets, self.any, self.arg = rets, top, arg; again = True
                for f in self.fn.values():      # (the lines whose target's needs grew)
                    for i in f.exits:
                        s = f.beyond(i, self)
                        if (s & ~f.full[i] if f.call[i] else s) & ~f.inn[i]: f.work.append(i); again = True
            if reads: self.reads = {x: self.entry(x) for x in self.entries}; self.any = WIDE
        self.ret = 0
        for r in self.rets: self.ret |= r

    def owners(self):
        """Which functions each return ends: own, (function, line) -> their numbers. free: those the host, or a call through a
        pointer, may enter. heir: function -> those that return to its callers in its place (jumps to them). after: the calls."""
        self.own, self.after, self.heir, num, todo = {}, {}, {}, {}, []
        def at(x):
            f, l = self.wrap.get(x, (x, None)); g = self.fn.get(f)
            return (f, g.lab[l] if l else 0) if g and (not l or l in g.lab) else None
        def number(e):
            if e not in num: num[e] = len(num); todo.append(e)
            return num[e]
        self.free = {number(e) for x in (self.entries if self.aims is None else self.aims) if (e := at(x))}
        for f in self.fn.values():
            if "_spu_region_" not in f.name: self.free.add(number((f.name, 0)))
        for f in self.fn.values():
            for i in range(f.n):
                if f.site[i]:
                    e = at(f.to[i]) if f.to[i] else None
                    self.after.setdefault(number(e) if e else None, []).append((f, i))
            for l, k in f.lab.items():          # (a label nothing comes to: something may)
                if (f.name, k) not in num and all(CASE.match(f.body[p]) or f.body[p].strip() in ("}", "default: break;") for p in f.pred[k]): self.free.add(number((f.name, k)))
        while todo:
            e = todo.pop(); f, k = self.fn[e[0]], e[1]; n = num[e]; seen, work = {k}, [k]
            while work:
                i = work.pop()
                if i >= f.n: self.own.setdefault((f.name, i), set()).add(n); continue
                if f.ret[i] or f.leaves(i): self.own.setdefault((f.name, i), set()).add(n)
                if i in f.away and not f.call[i]: self.heir.setdefault(n, set()).add(None)
                if f.to[i] and not f.site[i]:
                    g = at(f.to[i]); self.heir.setdefault(n, set()).add(number(g) if g else None)
                for j in f.succ[i]:
                    if j not in seen: seen.add(j); work.append(j)
        self.count = len(num)

    def returns(self, live, host):
        """What is live after the functions, by their numbers; live: what is live after a call, host: what the host reads."""
        r = [0] * self.count; ptr = host
        for f, i in self.after.get(None, []): ptr |= live(f, i)
        for n, sites in self.after.items():
            if n is not None:
                for f, i in sites: r[n] |= live(f, i)
        again = True
        while again:
            again = False
            for n in range(self.count):
                if n in self.free and ptr & ~r[n]: r[n] |= ptr; again = True
                for h in self.heir.get(n, ()):
                    if h is None:
                        if r[n] & ~ptr: ptr |= r[n]; again = True
                    elif r[n] & ~r[h]: r[h] |= r[n]; again = True
        return r

    def back(self, f, i, rets=None):
        rets = self.rets if rets is None else rets; own = self.own.get((f.name, i)); s = 0
        for n in range(self.count) if own is None else own: s |= rets[n]
        return s

    def entry(self, name):
        if name in self.wrap:
            f, l = self.wrap[name]; f = self.fn.get(f)
            return f.inn[f.lab[l]] if f and l in f.lab else ALL
        f = self.fn.get(name)
        return f.inn[0] if f else ALL


def rewrite(f, image, stat):
    new, n, inn, k = list(f.body), f.n, f.inn, 0
    for i in range(n):
        m = DEF.match(f.body[i])
        if not f.full[i] or f.seen[i] or f.call[i] or not m: continue
        stat["defs"] += 1; bit = f.full[i]; r = bit.bit_length() - 1; j = i + 1; uses = []; ok = None
        if any(inn[s] & bit for s in f.succ[i] if s != i + 1): continue
        while ok is None:
            if j >= n: ok = False; break
            if LABEL.match(f.body[j]): ok = not inn[j] & bit; break
            if f.own[j] & bit: uses.append(j)
            s = f.beyond(j, image)
            if f.call[j]:                   # (nothing in a local past a call: the callee may write the register)
                ok = bool(f.full[j] & bit) or not (s | inn[j + 1]) & bit; break
            if s & bit: ok = False; break
            if f.hook[j]: ok = not any(inn[x] & bit for x in f.succ[j]); break      # (it may write the register)
            if f.full[j] & bit: ok = True; break
            if any(inn[x] & bit for x in f.succ[j] if x != j + 1): ok = False; break
            if j + 1 not in f.succ[j]: ok = True; break
            j += 1
        if not ok: continue
        name = "_v%d" % k; k += 1; pat = re.compile(r"ctx->gpr\[%d\]" % r); stat["dead"] += 1
        m = DEF.match(new[i]); new[i] = "%su128 %s = %s" % (m[1], name, m[3])
        for u in uses:
            if f.full[u] & bit:             # the line that overwrites it: only what it reads
                h, e = new[u].split(" = ", 1); new[u] = h + " = " + pat.sub(name, e)
            else: new[u] = pat.sub(name, new[u])
    made = insertions(f, new, stat)
    if WORDS: single(f, new, made, stat)
    for i, (w, k) in f.at_stack.items():
        m = re.match(r"^(.*\bspu_)ins_%s\((\S+), (\S+), \S+\);\s*$" % w, new[i])
        if m: new[i] = "%sput_%s(%s, %s, %d);" % (m[1], w, m[2], m[3], k // dict(w=4, h=2, b=1, d=8)[w]); stat["stack"] += 1
    for i in range(n):                      # jumps backwards: the local store must be read again (SPU_LS_SYNC)
        if any(j <= i for j in f.succ[i]):
            new[i] = re.sub(r"\bgoto (loc_\w+);", r"{ SPU_LS_SYNC(ctx); goto \1; }", new[i].replace("SPU_RGOTO(ctx, ", "SPU_RGOTO_B(ctx, "))
        else: new[i] = new[i].replace("SPU_RGOTO(ctx, ", "SPU_RGOTO_F(ctx, ")
    return new


MAKE = re.compile(r"^spu_c([wbhd])[dx]\(")
COPY = re.compile(r"^spu_ori\(ctx->gpr\[(\d+)\], 0\);$")
SHUF = re.compile(r"^spu_shufb\(ctx->gpr\[\d+\], ctx->gpr\[\d+\], ctx->gpr\[(\d+)\]\);$")


def insertions(f, new, stat):
    """Returns, for each line made an insertion, the line that made its control."""
    kind, made = {}, {}; at_stack = f.at_stack = {}     # kind: register -> (w, h, b or d, the line that made it): it holds such a control
    for i, l in enumerate(f.body):
        if LABEL.match(l) or f.call[i] or f.hook[i] or f.seen[i] == ALL: kind = {}; continue
        m = DEF.match(l)
        if not m:
            for r in list(kind):
                if f.own[i] >> r & 1 and PART.match(l) and PART.match(l)[1] == str(r): del kind[r]
            continue
        r = int(m[2]); e = m[3]
        if s := SHUF.match(e):
            stat["shuf"] += 1
            if k := kind.get(int(s[1])): stat["ins"] += 1; made[i] = k[1]; new[i] = new[i].replace("spu_shufb(", "spu_ins_%s(" % k[0], 1)
        if s := MAKE.match(e): kind[r] = (s[1], i)
        elif (s := COPY.match(e)) and int(s[1]) in kind: kind[r] = kind[int(s[1])]
        else: kind.pop(r, None)
    for i, k in made.items():               # (after new[k] took its final text)
        c = re.search(r"= spu_c([wbhd])d\(ctx->gpr\[1\], (-?\d+)\);\s*$", f.body[k])
        if c and STACK: at_stack[i] = (c[1], int(c[2]) & 15)
    return made


# ---- one word ------------------------------------------------------------------------------------------------------------
# Word i of the result needs only word i of the operands.
EACH = set("""a sf ai sfi and or xor nor nand andc orc eqv andi ori xori shli shl rotmi rotmai roti rot rotm rotma ceq ceqi cgt
cgti clgt clgti mpy mpyi mpyu mpyui quot rem mpyh mpys mpyhh mpyhhu mpya selb xsbh xshw clz fa fs fm fma fms fnms fcgt fceq fcmgt fcmeq cflts
cfltu csflt cuflt frest frsqest fi ah ahi sfh sfhi andhi andbi orhi orbi xorhi xorbi ceqb ceqbi ceqh ceqhi cgtb cgtbi cgth cgthi
clgtb clgtbi clgth clgthi cntb shlhi shlh roth rothi rothmi rothm rotmahi rotmah iohl addx sfx cg bg""".split())
RIGHT = set("rotqmbii rotqmbyi rotqmby rotqmbi rotqmbybi".split())    # (a shift of the quadword to the right: zeros come in)
COUNT = set("rotqby shlqby rotqmby rotqbi shlqbi rotqmbi rotqbybi shlqbybi rotqmbybi".split())      # (the second operand)
WORD0 = re.compile(r"ctx->gpr\[(\d+)\]\._u(?:32|16)\[0\]")
OP = re.compile(r"^spu_(\w+)\((.*)\);$")


SHUFK = re.compile(r"^SPU_SHUFK\(ctx->gpr\[(\d+)\], ctx->gpr\[(\d+)\], ((?:\d+, ){15}\d+)\);$")


def needs(e, ins):
    """Registers an expression reads: whole, their word 0, and as much as what is read of the result. ins: as the
    insertion (not of a doubleword) this shuffle is."""
    full = word = each = 0
    if m := SHUFK.match(e):
        k = [int(x) for x in m[3].split(", ")]
        for x, at in ((m[1], 0), (m[2], 16)):
            if any(at + 4 <= v < at + 16 for v in k): full |= 1 << int(x)
            elif any(at <= v < at + 4 for v in k): word |= 1 << int(x)
        return full, word, 0
    for m in WORD0.finditer(e): word |= 1 << int(m[1])
    e = WORD0.sub("@", e); m = OP.match(e); op = m[1] if m else ""; args = m[2].split(", ") if m else [e]
    for k, x in enumerate(args):
        r = regs(x)
        if not r: continue
        if op in EACH or (op in RIGHT and k == 0) or (op in ("shlqbyi", "rotqbyi") and args[1] == "0"): each |= r
        elif (op in COUNT and k == 1) or re.match(r"c[wbhd][dx]$", op) or op in ("fsm", "fsmb", "fsmh"): word |= r
        elif op == "shufb" and ins and k < 2:
            if k: each |= r
            else: word |= r
        else: full |= r
    return full, word, each


def half(m): return m | m << 128


def words(image):
    """f.two, per line: the registers live before it, bits 0-127 their word 0, bits 128-255 the rest."""
    for f in image.fn.values():
        new = list(f.body); insertions(f, new, dict(shuf=0, ins=0)); f.need = []
        for i, l in enumerate(f.body):
            m = DEF.match(l)
            if m and f.full[i] and not f.seen[i] and not f.call[i]: f.need.append(needs(m[3], bool(re.search(r"= spu_ins_[whb]\(", new[i]))))
            else:
                w = 0
                for m in WORD0.finditer(l): w |= 1 << int(m[1])
                w &= f.own[i] & ~regs(WORD0.sub("@", l))
                if (f.name, i) in image.said: w = f.own[i]
                f.need.append((f.own[i] & ~w, w, 0))
    def entry(x):
        if x in image.wrap:
            g, l = image.wrap[x]; g = image.fn.get(g); return g.two[g.lab[l]] if g and l in g.lab else half(ALL)
        g = image.fn.get(x); return g.two[0] if g else half(ALL)
    def beyond(f, i):
        s = f.wide.get(i, half(f.seen[i]))
        if f.to[i]: s |= true[f.to[i]] if f.call[i] and true else entry(f.to[i])
        if f.ret[i]: s |= image.back(f, i, rets)
        elif f.leaves(i): s |= image.back(f, i, rets) & half(KEPT)
        if f.jump[i]: s |= top
        if i in f.away: s |= arg & half(f.away[i] | LOOK)
        return s
    true = None; arg = half(WIDE & ~KEPT if image.aims is None else LOOK)
    for reads in (True, False):
        for f in image.fn.values(): f.two = [0] * f.n + [0 if reads else half(ALL)]; f.work = list(range(f.n))
        top = half(WIDE); rets = [0] * image.count if reads else image.returns(lambda f, i: 0, half(ABI)); again = True
        while again:
            again = False
            for f in image.fn.values():
                queued = set(f.work)
                while f.work:
                    i = f.work.pop(); queued.discard(i); s = beyond(f, i); o = 0
                    for j in f.succ[i]: o |= f.two[j]
                    if f.call[i]: o |= s; s = 0
                    full, word, each = f.need[i]; k = f.full[i]
                    v = (o & ~half(k)) | s | half(full) | word | (half(each) if (o >> 128) & k or not k else each)
                    if v != f.two[i]:
                        f.two[i] = v
                        for p in f.pred[i]:
                            if p not in queued: queued.add(p); f.work.append(p)
            t2, a2 = top, arg; r2 = rets if reads else image.returns(lambda f, i: f.two[i + 1], half(ABI))
            for x in image.entries: t2 |= entry(x)
            for x in image.aims or []: a2 |= (true[x] if true else entry(x)) & half(WIDE & ~KEPT)
            if (r2, t2, a2) != (rets, top, arg): rets, top, arg = r2, t2, a2; again = True
            for f in image.fn.values():
                for i in f.exits:
                    s = beyond(f, i)
                    if (s & ~half(f.full[i]) if f.call[i] else s) & ~f.two[i]: f.work.append(i); again = True
        if reads: true = {x: entry(x) for x in image.entries}


def u(x): return "(uint32_t)(%s)" % x
def signed(x): return "(int32_t)" + x
def low(x): return "(int32_t)(int16_t)" + x
def test(x): return "-(uint32_t)(%s)" % x


def integer(op, a, width):
    """Word 0 of spu_<op>(a...) as an integer (the register operands' word 0 already in the text), or None. width: how many of
    its low bits are read, 8, 16 or 32."""
    n = len(a)
    if op in ("il", "ila", "ilhu", "ilh", "fsmbi"):
        v = int(a[0], 0)
        if op == "il": v &= 0xFFFFFFFF
        elif op == "ila": v &= 0x3FFFF
        elif op == "ilhu": v = (v & 0xFFFF) << 16
        elif op == "ilh": v = (v & 0xFFFF) * 0x10001
        else: v = sum(0xFF << (24 - 8 * k) for k in range(4) if v >> (15 - k) & 1)
        return "0x%Xu" % v
    if op in ("shli", "rotmi", "rotmai", "roti"):
        k = int(a[1], 0)
        if op == "shli": k &= 63; return "%s << %d" % (a[0], k) if k < 32 else "0u"
        if op == "roti": return "spu_s_rot(%s, %du)" % (a[0], k & 31)
        k = -k & 63
        if op == "rotmi": return "%s >> %d" % (a[0], k) if k < 32 else "0u"
        return u("%s >> %d" % (signed(a[0]), min(k, 31)))
    if op == "rotqmbii": return "%s >> %d" % (a[0], -int(a[1], 0) & 7)
    if op == "ceqbi" and width == 8: return "((uint8_t)%s == (uint8_t)(%s) ? 0xFFu : 0u)" % (a[0], a[1])
    if op == "ceqhi" and width <= 16: return "((int16_t)%s == (int16_t)(%s) ? 0xFFFFu : 0u)" % (a[0], a[1])
    if op == "xsbh" and width <= 16: return "(uint32_t)(uint16_t)(int16_t)(int8_t)" + a[0]
    if op in ("shl", "rotm", "rotma", "rot", "xsbh", "clz", "quot", "rem", "ceqbi", "ceqhi", "selb"): return "spu_s_%s(%s)" % (op, ", ".join(a))
    f = {"a": "{0} + {1}", "sf": "{1} - {0}", "and": "{0} & {1}", "or": "{0} | {1}", "xor": "{0} ^ {1}", "nor": "~({0} | {1})",
         "nand": "~({0} & {1})", "andc": "{0} & ~{1}", "orc": "{0} | ~{1}", "eqv": "~({0} ^ {1})", "iohl": "{0} | (uint32_t)({1})",
         "ai": "{0} + (uint32_t)({1})", "sfi": "(uint32_t)({1}) - {0}", "andi": "{0} & (uint32_t)({1})", "ori": "{0} | (uint32_t)({1})",
         "xori": "{0} ^ (uint32_t)({1})", "ceq": test("{0} == {1}"), "cgt": test("(int32_t){0} > (int32_t){1}"), "clgt": test("{0} > {1}"),
         "ceqi": test("(int32_t){0} == (int32_t)({1})"), "cgti": test("(int32_t){0} > (int32_t)({1})"), "clgti": test("{0} > (uint32_t)({1})"),
         "xshw": "(uint32_t)(int32_t)(int16_t){0}", "mpy": u(low("{0}") + " * " + low("{1}")), "mpyi": u(low("{0}") + " * " + low("({1})")),
         "mpyu": "(uint32_t)(uint16_t){0} * (uint32_t)(uint16_t){1}", "mpyui": "(uint32_t)(uint16_t){0} * (uint32_t)(uint16_t)({1})",
         "mpyh": u(low("({0} >> 16)") + " * " + low("{1}")) + " << 16", "mpya": u(low("{0}") + " * " + low("{1}")) + " + {2}"}.get(op)
    return f.format(*a) if f else None


LOCAL = re.compile(r"^(\s*)u128 (_v\d+) = (.*;)\s*$")
NAME = re.compile(r"\b_v\d+\b")
OPERAND = re.compile(r"(?:_v\d+|ctx->gpr\[\d+\])$")
READ = re.compile(r"^spu_ls_read128\(ctx, (.*)\);$")
INS = re.compile(r"^spu_ins_([whb])\((\S+), (_v\d+), \S+\);$")
WROTE = re.compile(r"^\s*(?:spu_rmw_check\([^;]*\); )?spu_ls_write(?:128|_[whb])\(ctx, (.*?), [^,]*(?:, [^,]*)?\);\s*$")
CONST = ("il", "ila", "ilhu", "ilh", "fsmbi")
GONE = "        /* (in one word) */;"


def single(f, new, made, stat):
    n = f.n; at = {}
    for i in range(n):
        if m := LOCAL.match(new[i]): at[m[2]] = i
    def word0(i): return not (f.two[i + 1] >> 128) & f.full[i]
    def uses(v):
        i = at[v]; r = re.compile(r"\b%s\b" % v); out = []
        for j in range(i + 1, n):
            if LABEL.match(new[j]): break
            if r.search(new[j]): out.append(j)
        return out
    def stable(e, a, b):
        """The registers of ctx that e names keep their values from line a (its own write too) to before line b."""
        r = regs(e)
        if not r: return True
        for t in range(a, b):
            if f.call[t] or f.hook[t] or f.seen[t] == ALL: return False
            m = DEF.match(new[t]) or PART.match(new[t])
            if m and r >> int(m[2] if len(m.groups()) > 1 else m[1]) & 1: return False
        return True
    def split(a):
        m = re.match(r"(.*) \+ (-?0x[0-9A-Fa-f]+)$", a); return (m[1], int(m[2], 16)) if m else (a, 0)
    def quiet(a, b, addr, stores=False):
        """No line between a and b can write the quadword at addr (stores: but for a store to another address, SPU_DEAD_RMW)."""
        for t in range(a + 1, b):
            l = new[t]
            if l == GONE or NOP.match(l): continue
            if f.seen[t] or f.call[t] or f.hook[t] or "_latch(" in l or LABEL.match(l): return False
            if m := WROTE.match(f.body[t]):
                x = split(WROTE.match(l)[1]); y = split(addr)
                if stores and x != y: continue
                if x[0] != y[0] or not 16 <= abs(x[1] - y[1]) < 0x3FF00 or not stable(x[0], a, b): return False
            elif not (DEF.match(f.body[t]) or RGOTO.search(l)): return False
        return True
    # stores of one word
    for j in range(n):
        m = re.match(r"^(\s*)spu_ls_write128\(ctx, (.*), (_v\d+)\);\s*$", new[j])
        if not m or m[3] not in at: continue
        i = at[m[3]]; s = INS.match(LOCAL.match(new[i])[3])
        if not s or i not in made or uses(m[3]) != [j] or s[3] not in at or uses(s[3]) != [i]: continue
        q = at[s[3]]; r = READ.match(LOCAL.match(new[q])[3]); stat["stores"] += 1
        if not r or r[1] != m[2] or not stable(m[2], q, j): continue
        sure = quiet(q, j, m[2])
        if not sure and not (RMW and quiet(q, j, m[2], True)): continue
        mk = made[i]; c = re.search(r"= spu_c[whb]([dx])\((\S+), (\S+)\);$", new[mk])
        if not c or not stable(s[2], i, j): continue
        pos = "%s._u32[0] + %s" % (c[2], c[3] + "._u32[0]" if c[1] == "x" else u(c[3]))
        if not stable(pos, mk, j): continue
        new[j] = "%sspu_ls_write_%s(ctx, %s, %s, %s._u32[0]);" % (m[1], s[1], m[2], pos, s[2])
        new[i] = GONE; del at[m[3]]; stat["store1"] += 1; stat["rmw"] += not sure
        if RMW == 2 and not sure: new[j] = "%sspu_rmw_check(ctx, %s, %s, __LINE__); %s" % (m[1], m[2], s[3], new[j].lstrip()); continue
        new[q] = GONE; del at[s[3]]
    # loads of one word: every use of the quadword takes one word of it
    native = set()                          # (locals that are integers from the start)
    for v in list(at):
        q = at[v]; r = READ.match(LOCAL.match(new[q])[3])
        if not r: continue
        todo = []
        for j in uses(v):
            m = LOCAL.match(new[j]) or DEF.match(new[j]); e = m and re.match(r"^spu_(rotqby|rotqbyi|shlqbyi)\(%s, (\S+)\);$" % v, m[3])
            if not e or not word0(j) or not quiet(q, j, r[1]) or not stable(r[1], q, j) or v in e[2]: todo = None; break
            if e[1] == "rotqby": k = e[2] + "._u32[0]"
            else:
                k = int(e[2], 0) & (31 if e[1] == "shlqbyi" else 15)
                if k > 12 and e[1] == "shlqbyi": todo = None; break
                k = "%du" % k
            todo.append((j, "spu_ls_read_w(ctx, %s, %s);" % (r[1], k)))
        if todo and len(todo) <= 4:
            for j, e in todo:
                stat["load1"] += 1
                if m := LOCAL.match(new[j]): new[j] = "%su128 %s = %s" % (m[1], m[2], e); native.add(m[2])
                else: m = DEF.match(new[j]); new[j] = "%sctx->gpr[%s] = spu_v(%s);" % (m[1], m[2], e[:-1])
            new[q] = GONE; del at[v]
        elif word0(q): new[q] = new[q].replace("spu_ls_read128(ctx, " + r[1], "spu_ls_read_w(ctx, %s, 0u" % r[1]); native.add(v); stat["load1"] += 1
    # which of the others are integers
    order = sorted(at, key=at.get); info = {}; where = {v: uses(v) for v in order}
    for v in order:
        i = at[v]; m = OP.match(LOCAL.match(new[i])[3])
        if v in native or not word0(i) or not m: continue
        a = m[2].split(", ")
        if integer(m[1], ["0"] * len(a) if m[1] not in CONST else a, 32) is not None: info[v] = (m[1], a)
    ints = set(info) | native; const = {v for v in info if info[v][0] in CONST}
    def as_int(v, j):
        """How many times line j reads v as an integer, and as a vector, with the choice made so far."""
        l = new[j]; k = len(re.findall(r"\b%s\._u(?:32|16)\[0\]" % v, l)); rest = re.sub(r"\b%s\._u(?:32|16)\[0\]" % v, "", l)
        c = len(re.findall(r"\b%s\b" % v, rest)); d = LOCAL.match(l); e = OP.match((d or DEF.match(l) or [0, 0, 0, ""])[3])
        if not c: return k, 0
        if d and d[2] in ints and d[2] in info: return k + c, 0
        if e and (re.match(r"c[wbhd][dx]$", e[1]) or (e[1] in ("rotqby", "shlqby", "rotqmby") and e[2].endswith(", " + v))): return k + 1, c - 1
        return k, c
    for _ in range(6):
        was = set(ints)
        for v in order:
            if v not in info or v in const: continue
            op, a = info[v]; o = [x for x in a if OPERAND.match(x)]; imm = len(o) < len(a) and a[-1] != "0"
            vec = sum(x in at and x not in ints for x in o); sca = sum(x in ints and x not in const for x in o)
            k = [as_int(v, j) for j in where[v]]; ki, kv = sum(x[0] for x in k), sum(x[1] for x in k)
            if 2 * vec + bool(kv) <= sca + imm + 2 * bool(ki): ints.add(v)
            else: ints.discard(v)
        if ints == was: break
    for v in const:                         # (a constant: whichever its uses ask for)
        k = [as_int(v, j) for j in where[v]]
        if not sum(x[0] for x in k): ints.discard(v)
    # how many of their bits are read
    width = {}
    for v in reversed(order):
        if v not in ints: continue
        w = 0
        for j in where[v]:
            l = new[j]; d = LOCAL.match(l); x = d[2] if d else None
            if x in ints and x in info:
                op = info[x][0]; y = width[x]
                w = max(w, 8 if op == "xsbh" and y <= 16 else y if op in ("ceqbi", "and", "or", "xor", "nor", "nand", "andc", "orc", "eqv", "selb", "ori", "andi")
                        else 16 if op == "ceqhi" and y <= 16 else 32)
            else:
                rest = re.sub(r"\b%s\._u16\[0\]" % v, "", l); w = max(w, 32 if re.search(r"\b%s\b" % v, rest) else 16)
        width[v] = w or 32
    # the text
    def word(x): return x + "._u32[0]" if OPERAND.match(x) else x
    for i in range(n):
        l = new[i]
        if not NAME.search(l): continue
        d = LOCAL.match(l); g = DEF.match(l)
        if d and d[2] in ints:
            if d[2] in info: op, a = info[d[2]]; e = integer(op, [word(x) for x in a], width[d[2]]) + ";"
            else: e = d[3]
            l = "%suint32_t %s = %s" % (d[1], "_w" + d[2][2:], e); stat["ints"] += 1
        elif d or g:
            h, e = l.split(" = ", 1); m = OP.match(e.strip()); a = m[2].split(", ") if m else []
            if m and re.match(r"c[wbhd][dx]$", m[1]) and any(x in ints for x in a):
                e = "spu_%sd_pos((int)(%s + %s));" % (m[1][:2], word(a[0]), word(a[1]) if OPERAND.match(a[1]) else u(a[1]))
            elif m and m[1] in ("rotqby", "shlqby", "rotqmby") and a[1] in ints:
                e = {"rotqby": "spu_qb_rot(%s, (int)(%s & 0x0F));", "shlqby": "spu_qb_shl(%s, (int)(%s & 0x1F));",
                     "rotqmby": "spu_qb_shr(%s, (int)((0u - %s) & 0x1F));"}[m[1]] % (a[0], word(a[1]))
            elif g and m and word0(i) and sum(x in ints for x in a) and not any(x in at and x not in ints for x in a) and (
                    c := integer(m[1], [word(x) for x in a], 32)): e = "spu_v(%s);" % c
            l = h + " = " + e
        def sub(m):
            if m[1] not in ints: return m[0]
            w = "_w" + m[1][2:]; return w if m[2] == "._u32[0]" else "(uint16_t)" + w if m[2] else "spu_v(%s)" % w
        new[i] = re.sub(r"\b(_v\d+)\b(\._u(?:32|16)\[0\])?", sub, l)


def functions(path):
    L = pathlib.Path(path).read_text().split("\n"); i = 0; out = {}; wrap = {}
    while i < len(L):
        if m := WRAP.match(L[i]): wrap[m[1]] = (m[2], int(m[3], 16))
        if FUNC.match(L[i]):
            j = i + 1
            while L[j] != "}": j += 1
            out[FUNC.match(L[i])[1]] = L[i + 1:j]; i = j
        i += 1
    return out, wrap


def check(src, dst, walks, seed=1, part=0, parts=1):
    """Random paths through the two texts together, calls and returns followed, each value standing for the text that made
    it: every value read must be the same in both; r0-r5 and r80-r127 where the runtime or another image may look; all 128
    registers wherever a line lets ctx out in a way not followed here. Written without the analysis above, but for the functions
    a return ends when the walk began in the middle of one (Image.owners): from an entry, it goes back to one of its calls."""
    import random
    rnd = random.Random(seed); steps = wrong = 0; hit = set()
    (A, wa), (B, wb) = functions(src), functions(dst); assert list(A) == list(B) and wa == wb
    tok = re.compile(r"ctx->gpr\[(\d+)\]|\b(_v\d+)\b")
    asg = re.compile(r"^\s*(?:u128 )?(ctx->gpr\[\d+\]|_v\d+)(\._\w+\[\d+\])?\s*((?:[-+|&^]|<<|>>)?=)(?!=)(.*)$")
    safe = re.compile(r"spu_ls_(?:read|write)128\(ctx,|spu_(?:wrch|rdch)_latch\(ctx,|SPU_RGOTO(?:_[BF])?\(ctx,|SPU_LS_SYNC\(ctx\)|ctx->gpr\[")
    chan = re.compile(r"spu_(?:wrch|rdch|rchcnt)\(ctx,")
    names = {m[1] for a in A.values() for l in a if (m := re.search(r"host_depth\+\+; (\w+)\(ctx\); spu_call_done\(", l))}
    abi = [x for x in range(128) if ABI >> x & 1]; lab = {}; none = messages(A, wa)[0]; keep = {(f, i): r for f, i, r in kept(A, wa, names)}
    im = Image(pathlib.Path(src).read_text().split("\n")); to = im.arg; called = [x for x in range(128) if to >> x & 1]
    for f, a in A.items():
        assert len(a) == len(B[f]), f
        lab[f] = {m[1]: i for i, l in enumerate(a) if (m := LABEL.match(l))}
    def where(fn):
        if fn in wa: return (wa[fn][0], lab[wa[fn][0]]["loc_%08X" % wa[fn][1]])
        return (fn, 0) if fn in A else None
    sites, blind = {}, []                   # entry -> the lines after its calls; the lines after the calls through a pointer
    for f, a in A.items():
        for i, l in enumerate(a):
            if m := re.match(r"^\s*ctx->gpr\[\d+\] = spu_link\(\w+\); \{.*?host_depth\+\+; (\w+)\(ctx\); spu_call_done\(", l):
                t = None if "ctx->pc" in l else where(m[1])
                if t: sites.setdefault(t, []).append((f, i + 1))
                elif "ctx->pc" in l: blind.append((f, i + 1))
            elif "spu_link" in l and (m := re.search(r"g_spu_trampoline_fn = (\w+); return;", l)) and where(m[1]): sites.setdefault(where(m[1]), []).append((f, i + 1))
    seen_by = None if im.aims is None else {where(x) for x in im.aims}
    def back(f, i, ent):
        """Where a return goes when the walk did not see the call; None: to the host, or to another image."""
        if ent is not None: s = sites.get(ent, []); free = not s or seen_by is None or ent in seen_by or "_spu_region_" not in ent[0]
        elif own := sorted(im.own.get((f, i), ())): n = rnd.choice(own); s = [(g.name, k + 1) for g, k in im.after.get(n, [])]; free = n in im.free
        else: return None
        if free: s = s + blind
        return rnd.choice(s) if s and (not free or rnd.random() < .7) else None
    made = {}                               # value -> the text that made it
    ins = re.compile(r"\bspu_ins_([whbd])\((<-?\d+>), (<-?\d+>), <(-?\d+)>\)")
    def control(m):                         # (an insertion stands for a shuffle only if its control was made so)
        e = made.get(int(m[4]), "")
        while c := re.match(r"\s*spu_ori\(<(-?\d+)>, 0\);", e): e = made.get(int(c[1]), "")
        return "spu_shufb(%s, %s, <%s>)" % (m[2], m[3], m[4]) if re.match(r"\s*spu_c%s[dx]\(" % m[1], e) else m[0]
    def plain(l): return re.sub(r"\{ SPU_LS_SYNC\(ctx\); (goto \w+;) \}", r"\1", re.sub(r"SPU_RGOTO_[BF]", "SPU_RGOTO", l))
    entries = im.aims if im.aims else list(wa) + [f for f in A if "_spu_region_" not in f]
    total = sum(len(a) for a in A.values()); starts = [(f, i) for f in A for i in [0] + list(lab[f].values())]; calls = sorted(sites)
    for w in range(part, max(walks, 3) * len(starts), parts):
        f, i = starts[w % len(starts)]; stack = []; left = 400; ent = None
        if calls and w % 3 == 1: f, i = ent = calls[w // 3 % len(calls)]
        stale = set()                       # what a call may have left in r6-r79: no argument of the next one
        lost = set()                        # the r80-r127 that came wrong to where they are stored, or to a return: wrong after it
        ra = [rnd.getrandbits(60) for _ in range(128)]; rb = list(ra); loc = {}; table = False; made.clear()
        while left and i < len(A[f]):
            left = left - 1 if (f, i) in hit else 400
            hit.add((f, i)); steps += 1; la, lb = A[f][i], B[f][i]; undef = []; why = ""
            def get(m, r):
                if m[1]: return "<%d>" % r[int(m[1])]
                if m[2] not in loc: undef.append(m[2]); return "?"
                return "<%d>" % loc[m[2]]
            def leave():
                """A jump to another function, in one whose call the walk did not see: the caller it will return to is chosen here."""
                nonlocal ent
                if not stack: stack.append((*(back(f, i, ent) or (None, 0)), ra[80:], rb[80:], set())); ent = None
            def home():
                """The line a return goes to; r80-r127 as at the call when the walk saw it."""
                nonlocal f, i, ent, loc, lost
                stale.update(range(6, 80)); loc = {}; gone = lost | {x for x in range(80, 128) if ra[x] != rb[x]}; lost = set()
                if stack: g, j, ra[80:], rb[80:], lost = stack.pop(); g = g and (g, j)
                else: g = back(f, i, ent); ent = None
                for x in gone: rb[x] = rnd.getrandbits(60)
                return g
            if table and not re.match(r"case |default: break;|\}|ctx->pc = ctx->gpr\[", la.strip()): table = False
            va = tok.sub(lambda m: get(m, ra), la); vb = plain(tok.sub(lambda m: get(m, rb), lb)); st = la.strip()
            goes = [lab[f][x or y] for x, y in RGOTO.findall(la)]; go = None; to = goes + [i + 1]
            call = re.match(r"^\s*ctx->gpr\[(\d+)\] = spu_link\((\w+)\); \{.*?host_depth\+\+; (\w+)\(ctx\); spu_call_done\(", la)
            tail = re.search(r"ctx->pc = \w+; g_spu_trampoline_fn = (\w+); return;", la)
            rest = safe.sub("", la)
            if call:
                n, link, fn = int(call[1]), call[2], call[3]
                if "ctx->pc" in la: bad = re.search(r"ctx->pc = (\S+)", va)[1] != re.search(r"ctx->pc = (\S+)", vb)[1]; fn = None
                else: bad = la != lb
                ra[n] = rb[n] = hash(link); t = where(fn) if fn else None
                if t and len(stack) < 6 and rnd.random() < .7: stack.append((f, i + 1, ra[80:], rb[80:], lost)); lost = set(); go = t; loc = {}
                else:                       # (not followed: each register written by the callee, or not)
                    if fn and not t: bad = bad or ra != rb
                    elif not fn: bad = bad or any(ra[x] != rb[x] for x in called if x not in stale)
                    elif rnd.random() < .5: stack.append((f, i + 1, ra[80:], rb[80:], lost)); lost = set(); go = t; loc = {}
                    if go is None:
                        for x in range(80 if not fn or rnd.random() < .5 else 128):
                            if rnd.random() < .5: ra[x] = rb[x] = rnd.getrandbits(60)
                        loc = {}; stale.update(range(6, 80))
            elif table and st.startswith("ctx->pc = ctx->gpr["): bad = va != vb; to = []; table = False
            elif st in ("SPU_RET(ctx);",) or re.match(r"if \(.*\) \{ SPU_RET\(ctx\); \}$", st) and "hook" not in st:
                bad = va != vb or ra[0] != rb[0]        # (the macro reads the link)
                if st.startswith("SPU_RET") or rnd.random() < .3:
                    if not (go := home()): bad = bad or any(ra[x] != rb[x] for x in abi); to = []
            elif tail and "spu_link" in la and tail[1] != "spu_indirect_branch":
                n = int(re.search(r"gpr\[(\d+)\]", la)[1]); bad = la != lb; ra[n] = rb[n] = rnd.getrandbits(60); go = where(tail[1])
                stack.append((f, i + 1, ra[80:], rb[80:], lost)); lost = set(); loc = {}
                if not go: bad = bad or ra != rb; to = []
            elif "g_spu_trampoline_fn = spu_indirect_branch; return;" in la and "spu_link" not in la:
                bad = va != vb or any(ra[x] != rb[x] for x in called if x not in stale)
                if not st.startswith("if") or rnd.random() < .3:
                    if rnd.random() < .5:   # (what it goes to gives r80-r127 back to the caller: storing them is no reading)
                        leave(); go = where(rnd.choice(entries)); loc = {}
                        lost |= {x for x in range(80, 128) if ra[x] != rb[x]}       # (it goes back to our caller)
                        rb[80:] = ra[80:]
                    else:
                        for x in range(80): ra[x] = rb[x] = rnd.getrandbits(60)
                        if not (go := home()): bad = bad or any(ra[x] != rb[x] for x in abi); to = []
            elif tail and tail[1] != "spu_indirect_branch" and "spu_link" not in la:
                bad = va != vb
                if not re.match(r"(if|case)\b", st) or rnd.random() < .3:
                    leave(); go = where(tail[1]); loc = {}
                    if not go: bad = bad or ra != rb; to = []
            elif NOP.match(la): bad = la != lb
            elif "spu_bi_switch_on(" in la: bad = va != vb; table = True; to = [i + 1]
            elif st in ("default: break;", "}") and table: bad = la != lb
            elif st == "spu_halt(ctx); return;": bad = la != lb; to = []
            elif (f, i) in none: bad = la != lb
            elif (f, i) in keep:            # (no reading of it, but what is given back at the end)
                bad = la != lb
                if ra[keep[f, i]] != rb[keep[f, i]]: lost.add(keep[f, i])
            elif "spu_stop(ctx); return;" in la or "spu_stop(ctx); if (ctx->status != SPU_STATUS_RUNNING) return;" in la:
                bad = la != lb or any(ra[x] != rb[x] for x in range(6)); ra[3] = rb[3] = rnd.getrandbits(60)
                if "RUNNING)" in la and rnd.random() < .7: pass     # (the runtime served it: the next line)
                elif not (go := home()): bad = bad or any(ra[x] != rb[x] for x in abi); to = []
            elif st.startswith(("if (spu_hook_", "switch (spu_hook_")):
                h = re.search(r"spu_hook_\w+", la)[0]; s = 0 if h in GENERATED else hook_reads(h); bad = la != plain(lb) or any(ra[x] != rb[x] for x in range(128) if s >> x & 1)
                if h in GENERATED: to = [i + 1]     # (it does what the lifted code after it does)
                elif rnd.random() < .5:     # (taken: it wrote some registers)
                    for x in range(128):
                        if rnd.random() < .3: ra[x] = rb[x] = rnd.getrandbits(60)
                    if goes: go = (f, rnd.choice(goes))
                    elif not (go := home()): to = []
                else: to = [i + 1]
            elif "spu_halt(ctx); return; }" in la or chan.search(la) and "ctx" not in chan.sub("", rest):
                m = re.match(r"^\s*ctx->gpr\[(\d+)\] = (.*)$", la)
                bad = (la != lb if m else va != vb) or "spu_halt(" not in la and any(ra[x] != rb[x] for x in range(6))
                if m: ra[int(m[1])] = rb[int(m[1])] = rnd.getrandbits(60); stale.discard(int(m[1]))
            elif "ctx" in rest or "return" in rest or la.count("{") != la.count("}"):
                bad = ra != rb or la != plain(lb); ra = [rnd.getrandbits(60) for _ in range(128)]; rb = list(ra)
                if re.match(r"(return;|.*return;$)", st) and not st.startswith("if"): to = []
            else:
                ma, mb = asg.match(la), asg.match(lb); bad = bool(ma) != bool(mb)
                if ma and mb:
                    ea, eb = tok.sub(lambda m: get(m, ra), ma[4]), tok.sub(lambda m: get(m, rb), mb[4]); d = int(tok.match(ma[1])[1]); mm = tok.match(mb[1])
                    some = ma[2] or ma[3] != "="; undef[:] = [u for u in undef if u != mm[2] or some]
                    eb = ins.sub(control, eb)
                    if some: bad = ra[d] != (rb[int(mm[1])] if mm[1] else loc.get(mm[2]))
                    bad = bad or ea != eb or ma[2] != mb[2] or ma[3] != mb[3]
                    v = hash((ea, ma[2], ma[3], ra[d] if some else 0, steps if "latch" in ea or "ls_read" in ea else 0)); ra[d] = v; stale.discard(d); made[v] = "" if some else ea
                    if mm[1]: rb[int(mm[1])] = v
                    else: loc[mm[2]] = v
                elif not bad: bad = va != vb
            if bad or undef:
                wrong += 1
                if wrong <= 5:
                    k = [x for x in range(128) if ra[x] != rb[x]]
                    print("DIFFERENT %s line %d (from %s line %d; registers %s%s):\n  %s\n  %s" % (f, i, *starts[w % len(starts)], k, "; %s" % undef if undef else "", la.strip()[:150], lb.strip()[:150]))
                break
            if go: f, i = go; continue
            if re.match(r"(SPU_RGOTO\(.*\);|goto loc_\w+;)$", st): to = goes
            if not to: break
            i = rnd.choice([x for x in to if (f, x) not in hit] or to)      # (a line not seen yet first)
    print("%s%s: %d steps, %d of %d lines seen, %d different" % (pathlib.Path(src).parent.name, " (part %d of %d)" % (part + 1, parts) if parts > 1 else "", steps, len(hit), total, wrong))
    return wrong


def main(src, dst):
    text = pathlib.Path(src).read_text(); d = str(pathlib.Path(src).resolve().parent)
    lines = text.replace('#include "spu_recomp.h"', '#include "%s/spu_recomp.h"' % d, 1).split("\n")
    image = Image(lines); o, i, stat = [], 0, dict(defs=0, dead=0, shuf=0, ins=0, stores=0, store1=0, rmw=0, stack=0, load1=0, ints=0)
    if WORDS: words(image)
    while i < len(lines):
        o.append(lines[i])
        if i in image.at: name, j = image.at[i]; o += rewrite(image.fn[name], image, stat); i = j; continue
        i += 1
    tmp = pathlib.Path(dst + ".tmp"); tmp.write_text("\n".join(o)); tmp.replace(dst)
    print("%s: %d of %d values in locals (%d functions; %d registers live at a return, %d at some entry); %d of %d shuffles are insertions, %d on the stack; %d integers, %d loads and %d of %d stores of one word (%d with other stores between)" % (
        pathlib.Path(src).parent.name, stat["dead"], stat["defs"], len(image.fn), bin(image.ret).count("1"), bin(image.any).count("1"), stat["ins"], stat["shuf"], stat["stack"],
        stat["ints"], stat["load1"], stat["store1"], stat["stores"], stat["rmw"]))


if __name__ == "__main__":
    if len(sys.argv) >= 4 and sys.argv[1] == "--check":
        a = [int(x) for x in sys.argv[4:]] + [3, 1, 0, 1][len(sys.argv) - 4:]; sys.exit(1 if check(sys.argv[2], sys.argv[3], *a) else 0)
    if len(sys.argv) != 3: sys.exit(__doc__)
    if sys.argv[1] == "--hooks": hooks(sys.argv[2]); sys.exit()
    main(sys.argv[1], sys.argv[2])
