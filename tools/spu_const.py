#!/usr/bin/env python3
"""spu_const.py: shuffles of a lifted SPU image whose control is a constant of the program, written with that constant.

  spu_const.py LIFTED.c IMAGE.elf OUT.c [--check]

A `shufb` takes the 16 bytes it picks from a register: some ten instructions here, for one or two when they are known. The
title's compiler loads them once, before the loops, from the constants that follow the code (a segment the program cannot
write) or makes them (ila, ilhu + iohl), so the C compiler, which sees a register of ctx, cannot know them. This follows the
constants forwards through the whole image, calls and jumps included, and writes SPU_SHUFK (spu_helpers.h) with the bytes.

The same way for addresses: where the last four bits of one are known (the stack pointer, always on a quadword; a constant;
an index times 16 or more; sums of these), `rotqby` by it is a rotation by a number, and an insertion's control made from it
(cwd, cbd...) is one made from the stack pointer, which tools/spu_dead.py knows to be at a known place.

And the divisions of whole numbers, which the SPU has no instruction for: the title's compiler writes a loop, a bit of the
quotient a turn, after the shifts that line the two numbers up. spu_quot and spu_rem (spu_helpers.h) give the same first word,
by zero too; only where nothing reads the loop's other registers, nor the other words of these two (tools/spu_dead.py's
analysis).

What it takes to be true:
  - at a label, a register is a constant when it is on every way there: the gotos, the falls, the calls and tail calls of the
    other functions. A label whose address is in the image's data or is made by an instruction, the image's entry, and a label
    no way was found to: anything may come there, nothing is known;
  - a jump through a register goes to such a label (the jump tables are all known: BI_SWITCH, build_spu.py). An image with
    another kind of jump left is not changed;
  - a call keeps r80-r127 (ABI) and may change every other register; a stop, the same;
  - a native hook that takes over goes on with the registers the lifted code would have.
--check writes spu_shufb_known instead: the shuffle as it was, and a word in the log ([spu-const]) if the control is not the
constant found: a build to try the game with after a change here.
"""
import pathlib, re, struct, sys
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import spu_dead as D

M = 0xFFFFFFFF
SHUF = re.compile(r"spu_shufb\((ctx->gpr\[\d+\]), (ctx->gpr\[\d+\]), ctx->gpr\[(\d+)\]\)")
TURN = re.compile(r"spu_rotqby\((ctx->gpr\[\d+\]), ctx->gpr\[(\d+)\]\)")
READ = re.compile(r"^spu_ls_read128\(ctx, (.*)\)$")
OP = re.compile(r"^spu_(\w+)\((.*)\)$")
KEPT = 80
CTL = {"w": (4, 0x00010203, 4), "h": (2, 0x0203, 2), "b": (1, 0x03, 1), "d": (8, 0x0001020304050607, 8)}


def al(v):
    """The last four bits of word 0 of a value: a constant (its words, "ins" after them if it is an insertion's control) or ("A", k)."""
    return v[1] if v[0] == "A" else v[0] & 15


def control(kind, pos):
    """The control cwd, chd, cbd or cdd makes for the place pos."""
    n, slot, _ = CTL[kind]; c = list(range(16, 32)); pos &= 16 - n
    c[pos:pos + n] = list(slot.to_bytes(n, "big"))
    return tuple(int.from_bytes(bytes(c[4 * w:4 * w + 4]), "big") for w in range(4)) + ("ins",)


def image(path):
    """The words of the read-only segments, every word there is, and the entry."""
    e = pathlib.Path(path).read_bytes(); entry, po = struct.unpack(">II", e[24:32]); n, = struct.unpack(">H", e[44:46]); ro, every = {}, {}
    for k in range(n):
        t, off, va, _, fs, _, fl, _ = struct.unpack(">8I", e[po + 32 * k:po + 32 * k + 32])
        if t != 1: continue
        for o in range(0, fs & ~3, 4):
            every[va + o] = struct.unpack(">I", e[off + o:off + o + 4])[0]
            if not fl & 2: ro[va + o] = every[va + o]
    return ro, every, entry


def tables(every):
    """The addresses of the words of the jump tables: right after a `bi`."""
    out = set()
    for a, w in every.items():
        if w >> 21 != 0x1A8 or not w >> 7 & 127: continue
        a += 4
        while (x := every.get(a)) and not x & 3 and 0x80 <= x < 0x40000 and x in every: out.add(a); a += 4
    return out


def at_place(kind, v):
    """The place of the control v (as control() makes it)."""
    c = b"".join(w.to_bytes(4, "big") for w in v[:4]); return next(k for k in range(16) if c[k] < 16)


def value(e, st, ro):
    """What expression e makes from what is known of the registers, st, or None."""
    def reg(x):
        m = re.match(r"^ctx->gpr\[(\d+)\]$", x)
        return None if not m else ("A", 0) if m[1] == "1" else st.get(int(m[1]))
    if m := READ.match(e):
        a = 0
        for x in m[1].split(" + "):
            if r := re.match(r"^ctx->gpr\[(\d+)\]\._u32\[0\]$", x):
                v = st.get(int(r[1]))
                if v is None or v[0] == "A": return None
                a += v[0]
            elif re.match(r"^-?(0x[0-9A-Fa-f]+|\d+)$", x): a += int(x, 0)
            else: return None
        a &= 0x3FFF0
        return tuple(ro[a + k] for k in (0, 4, 8, 12)) if all(a + k in ro for k in (0, 4, 8, 12)) else None
    if not (m := OP.match(e)): return None
    op, a = m[1], m[2].split(", ")
    def imm(k): return int(a[k], 0)
    try:
        if op == "il": return (imm(0) & M,) * 4
        if op == "ila": return (imm(0) & 0x3FFFF,) * 4
        if op == "ilhu": return ((imm(0) & 0xFFFF) << 16,) * 4
        if op == "ilh": return ((imm(0) & 0xFFFF) * 0x10001,) * 4
        if op == "fsmbi": v = imm(0); return tuple(sum(0xFF << (24 - 8 * k) for k in range(4) if v >> (15 - 4 * w - k) & 1) for w in range(4))
        x = reg(a[0])
        if m := re.match(r"^c([wbhd])([dx])$", op):
            y = None if x is None else imm(1) if m[2] == "d" else None if (z := reg(a[1])) is None else al(z)
            return None if y is None else control(m[1], al(x) + y)
        if op == "shli" and (x is None or x[0] == "A"):
            k = imm(1) & 63; return ("A", 0) if k >= 4 else None if x is None else ("A", al(x) << k & 15)
        if op in ("mpyi", "mpyui") and not imm(1) & 15: return ("A", 0)
        if op == "andi" and (x is None or x[0] == "A"): return ("A", al(x) & imm(1) & 15 if x else 0) if x or not imm(1) & 15 else None
        if x is None: return None
        if op in ("ori", "shlqbyi", "rotqbyi") and imm(1) == 0: return x
        if x[0] == "A" or (op in ("a", "sf") and (y := reg(a[1])) is not None and y[0] == "A"):
            if op == "ai": return ("A", al(x) + imm(1) & 15)
            if op in ("a", "sf") and (y := reg(a[1])) is not None: return ("A", (al(y) + al(x) if op == "a" else al(y) - al(x)) & 15)
            return None
        if len(x) == 5: return None
        if op == "iohl": return tuple(w | imm(1) & 0xFFFF for w in x)
        if op == "ori": return tuple(w | imm(1) & M for w in x)
        if op == "ai": return tuple(w + imm(1) & M for w in x)
        if op == "andi": return tuple(w & imm(1) & M for w in x)
        if op == "shli": return tuple(w << (imm(1) & 63) & M if imm(1) & 63 < 32 else 0 for w in x)
        if op in ("or", "and", "a"):
            y = reg(a[1])
            return None if y is None or y[0] == "A" or len(y) == 5 else tuple({"or": p | q, "and": p & q, "a": p + q & M}[op] for p, q in zip(x, y))
    except ValueError: pass
    return None


def pick(a, b, k):
    """The shuffle of a and b by the constant control k: the bytes in the host's order (SPU byte P is byte P ^ 3 of a u128)."""
    c = [k[t >> 2] >> (24 - 8 * (t & 3)) & 255 for t in range(16)]
    at = [c[j ^ 3] for j in range(16)]; idx = ", ".join(str((s & 16 | (s & 15) ^ 3) if s < 0x80 else 0) for s in at)
    if max(c) < 0x80: return "SPU_SHUFK(%s, %s, %s)" % (a, b, idx)
    keep = ["0x%08Xu" % sum(0xFF << (24 - 8 * t) for t in range(4) if c[4 * w + t] < 0x80) for w in range(4)]
    put = ["0x%08Xu" % sum((0 if s < 0xC0 else 0xFF if s < 0xE0 else 0x80) << (24 - 8 * t) for t in range(4) if (s := c[4 * w + t]) >= 0x80) for w in range(4)]
    if max(c) == min(c): return "spu_k4(%s)" % ", ".join(put)
    return "SPU_SHUFKS(%s, %s, %s, %s, %s)" % (a, b, ", ".join(keep), ", ".join(put), idx)


LOOP = [re.compile(x) for x in (
    r"(?P<T>\d+) = or\((?P<Q>\d+), (?P<B>\d+)\)$", r"(?P<B>\d+) = rotqmbii\((?P<b>\d+), -1\)$", r"(?P<C>\d+) = clgt\((?P<S>\d+), (?P<R>\d+)\)$",
    r"(?P<D>\d+) = sf\((?P<S>\d+), (?P<R>\d+)\)$", r"(?P<S>\d+) = rotqmbii\((?P<s>\d+), -1\)$",
    r"(?P<Q>\d+) = selb\((?P<T>\d+), (?P<q>\d+), (?P<C>\d+)\)$", r"(?P<R>\d+) = selb\((?P<D>\d+), (?P<r>\d+), (?P<C>\d+)\)$")]
G = r"ctx->gpr\[(\d+)\]"


def division(f, k):
    """The registers of the division whose loop starts at the label of line k, and the line after it; None if it is not one."""
    i, w = k + 1, {}
    for x in LOOP:
        while i < f.n and D.NOP.match(f.body[i]): i += 1
        m = D.DEF.match(f.body[i]) if i < f.n else None
        m = m and x.match(re.sub(G, r"\1", "%s = %s" % (m[2], m[3][len("spu_"):-1])))
        if not m: return None
        for a, r in m.groupdict().items():
            if w.setdefault(a.upper(), r) != r: return None
        i += 1
    while D.NOP.match(f.body[i]): i += 1
    m = re.match(r"^\s*if \(%s\._u32\[0\] != 0\) (?:SPU_RGOTO\(ctx, \w+, \w+, |goto )(loc_\w+)\)?;\s*$" % G, f.body[i])
    if not m or m[1] != w["B"] or f.lab.get(m[2]) != k or len(set(w.values())) != 7: return None
    # what the straight run before it leaves in them
    a = k - 1
    while a >= 0 and not (D.LABEL.match(f.body[a]) or f.call[a] or f.hook[a] or f.seen[a] == D.ALL): a -= 1
    v = {}; get = lambda r: v.get(r, ("reg", r))
    for l in f.body[a + 1:k]:
        if m := D.PART.match(l): v[m[1]] = ("line", l, len(v)); continue
        if not (m := D.DEF.match(l)): continue
        o = OP.match(m[3][:-1]); x = o[2].split(", ") if o else []; x = [get(re.match(G, y)[1]) if re.match(G + "$", y) else y for y in x]
        if o and o[1] in ("ori", "shlqbyi", "rotqbyi") and x[1] == "0": t = x[0]
        elif o and o[1] in ("il", "ila", "fsmbi"): t = ("k", 0 if int(x[0], 0) == 0 else x[0])
        elif o and o[1] in ("clz", "shl", "sf"): t = (o[1],) + tuple(x)
        else: t = ("line", l, object())
        v[m[2]] = t
    s = get(w["S"]); n = get(w["R"])
    if s[0] != "shl" or s[2] != ("sf", ("clz", n), ("clz", s[1])) or get(w["B"]) != ("shl", ("k", "1"), s[2]) or get(w["Q"]) != ("k", 0): return None
    d = [r for r in list(v) + [s[1][1]] if get(r) == s[1] and r not in (w["Q"], w["R"])]
    if not d: return None
    return w, d[0], i + 1


def divisions(lines, taken, check):
    image = D.Image(lines); D.words(image); out, i, done, total = [], 0, 0, 0
    while i < len(lines):
        out.append(lines[i])
        if i not in image.at: i += 1; continue
        name, j = image.at[i]; f = image.fn[name]; body = [[l] for l in f.body]
        for l, k in f.lab.items():
            g = division(f, k)
            if not g: total += any("spu_rotqmbii(" in x for x in f.body[k:k + 12]) and any("!= 0)" in x and l in x for x in f.body[k:k + 12]); continue
            w, d, e = g; total += 1; live = f.two[e]
            q, r = int(w["Q"]), int(w["R"])
            if int(l[4:], 16) in taken or any(p not in (k - 1, e - 1) and not re.match(r"\s*case 0x\w+: goto ", f.body[p]) for p in f.pred[k]): continue      # (another way in)
            if any((live | live >> 128) >> int(w[x]) & 1 for x in "TBCSD") or live >> 128 >> q & 1 or live >> 128 >> r & 1: continue
            done += 1
            if check:
                body[k].insert(0, "        spu_div_note(ctx, ctx->gpr[%d], ctx->gpr[%s]);" % (r, d))
                body[e - 1].append("        spu_div_same(ctx, ctx->gpr[%d], ctx->gpr[%d], __LINE__);" % (q, r)); continue
            # (the shifts before it go with it: nothing reads them any more)
            for x in range(k + 1, e): body[x] = []
            body[k] += ["        ctx->gpr[%d] = spu_quot(ctx->gpr[%d], ctx->gpr[%s]);" % (q, r, d), "        ctx->gpr[%d] = spu_rem(ctx->gpr[%d], ctx->gpr[%s]);" % (r, r, d)]
        for b in body: out += b
        i = j
    return out, done, total


def main():
    a = [x for x in sys.argv[1:] if not x.startswith("--")]
    if len(a) != 3: sys.exit(__doc__)
    check = "--check" in sys.argv; src, elf, dst = a; name = pathlib.Path(src).parent.name
    lines = pathlib.Path(src).read_text().split("\n"); ro, every, start = image(elf); wrap, fn, at, i = {}, {}, {}, 0
    # what may come from anywhere: a label whose address is a word of the image but in a jump table, or an instruction's
    skip = tables(every); taken = {w for x, w in every.items() if x not in skip} | {start}
    for l in lines:
        for m in re.finditer(r"\bspu_(?:ila|il)\((-?\w+)\)", l): taken.add(int(m[1], 0) & 0x3FFFF)
    names = {m[1][-8:] for l in lines if (m := D.WRAP.match(l) or D.FUNC.match(l)) and "_spu_region_" not in m[1]}
    k = next(i for i, l in enumerate(lines) if l.startswith("#include"))        # (tools/spu_dead.py reads this line)
    lines.insert(k, "/* functions whose address is taken: %s */" % " ".join(sorted(x for x in names if int(x, 16) in taken - skip)))
    while i < len(lines):
        if m := D.WRAP.match(lines[i]): wrap[m[1]] = (m[2], "loc_%08X" % int(m[3], 16))
        elif m := D.FUNC.match(lines[i]):
            j = i + 1
            while lines[j] != "}": j += 1
            fn[m[1]] = D.Func(m[1], lines[i + 1:j]); at[m[1]] = i + 1; i = j
        i += 1
    if left := sum(sum(f.jump) for f in fn.values()):
        pathlib.Path(dst).write_text("\n".join(lines)); print("%s: %d jumps to an unknown place: left as it is" % (name, left)); return
    inn = {f: [None] * (x.n + 1) for f, x in fn.items()}; work = []
    def meet(f, i, st):
        if i >= fn[f].n: return
        was = inn[f][i]
        if was is None: inn[f][i] = dict(st)
        else:
            new = {}
            for r, v in was.items():
                w = st.get(r)
                if w == v: new[r] = v
                elif w is not None and al(w) == al(v): new[r] = ("A", al(v))
            if new == was: return
            inn[f][i] = new
        work.append((f, i))
    def entry(x):
        if x in wrap: f, l = wrap[x]; return (f, fn[f].lab[l]) if f in fn and l in fn[f].lab else None
        return (x, 0) if x in fn else None
    def run():
        while work:
            f, i = work.pop(); F = fn[f]; l = F.body[i]; st = inn[f][i]; out = st
            if F.site[i]:
                if F.to[i] and (e := entry(F.to[i])): meet(*e, st)
                out = {r: v for r, v in st.items() if r >= KEPT}
            elif F.hook[i]:
                if i + 1 in F.succ[i]: meet(f, i + 1, st)
                continue
            elif F.to[i]:
                if e := entry(F.to[i]): meet(*e, st)
            elif D.STOP.match(l): out = {r: v for r, v in st.items() if r >= KEPT}
            elif m := D.PART.match(l): out = {r: v for r, v in st.items() if r != int(m[1])}
            elif F.seen[i] == D.ALL: out = {}
            elif F.full[i]:
                r = F.full[i].bit_length() - 1; m = D.DEF.match(l); v = None if r == 1 else value(m[3][:-1], st, ro) if m and not F.seen[i] else None
                out = {q: w for q, w in st.items() if q != r}
                if v is not None: out[r] = v
            for j in F.succ[i]: meet(f, j, out)
    where = {x: int(x.rsplit("_", 1)[1], 16) for x in list(wrap) + [f for f in fn if "_spu_region_" not in f]}
    for x, w in where.items():
        if w in taken and (e := entry(x)): meet(*e, {})
    run()
    lost = 0
    while True:                                 # (from the lowest address: a function's start before the labels in it)
        x = next((x for x in sorted(where, key=where.get) if (e := entry(x)) and inn[e[0]][e[1]] is None), None)
        if x is None: break
        lost += 1; meet(*entry(x), {}); run()
    done = total = turns = made = 0; known = ("spu_shufb_known(%s, %s, ctx->gpr[%s], %s)", "spu_rotqby_known(%s, ctx->gpr[%s], %d)")
    for f, F in fn.items():
        near = set()                            # the registers with an insertion's control made since the last label
        for i, l in enumerate(F.body):
            st = inn[f][i]
            if D.LABEL.match(l) or F.call[i] or F.hook[i] or F.seen[i] == D.ALL: near = set(); continue
            new = l
            for m in SHUF.finditer(l):
                total += 1; k = (st or {}).get(int(m[3]))
                if not k or k[0] == "A": continue
                if len(k) == 5:
                    if not check and int(m[3]) in near: continue        # (tools/spu_dead.py does better with it)
                    made += 1
                else: done += 1
                new = new.replace(m[0], known[0] % (m[1], m[2], m[3], ", ".join("0x%08Xu" % w for w in k[:4])) if check else pick(m[1], m[2], k[:4]), 1)
            if m := TURN.search(new):
                k = ("A", 0) if m[2] == "1" else (st or {}).get(int(m[2]))
                if k: turns += 1; new = new.replace(m[0], known[1] % (m[1], m[2], al(k)) if check else "spu_rotqbyi(%s, %d)" % (m[1], al(k)), 1)
            if (m := D.DEF.match(new)) and F.full[i]:
                r = int(m[2]); near.discard(r); c = re.match(r"^spu_c([wbhd])[dx]\((ctx->gpr\[(\d+)\]), .*\);$", m[3])
                if c:
                    near.add(r); v = value(m[3][:-1], st or {}, ro)
                    if v and not check: new = "%sctx->gpr[%d] = spu_c%sd(ctx->gpr[1], %d);" % (m[1], r, c[1], at_place(c[1], v))
                elif (c := D.COPY.match(m[3])) and int(c[1]) in near: near.add(r)
            lines[at[f] + i] = new
    lines, divs, loops = divisions(lines, taken, check)
    pathlib.Path(dst).write_text("\n".join(lines))
    print("%s: %d of %d shuffles by a known control, %d insertions at a known place made before a label, %d rotations by a known number, %d of %d divisions (%d labels no way was found to)"
          % (name, done, total, made, turns, divs, loops, lost))


if __name__ == "__main__": main()
