#!/usr/bin/env python3
"""spu_block_gen.py: a straight run of lifted SPU code (spu_lifter.py's C) as a native block body.

  spu_block_gen.py LIFTED.c OUT.inc NAME=START:END[,ADDR=FSTART:FEND][,XTARGET]...

writes `static int NAME(spu_context* ctx, uint8_t* ls)`: the instructions [START, END) of the lifted code, which must
be straight but for conditional branches to START itself (a loop: it runs every pass, the registers kept in its own,
written back once it leaves) and to the exits given as XTARGET (hex), in the order of the hook's exits: it
returns 1 at END, 2 when it took a branch to the first exit, 3 the second... (the --native-block's @EXITs, in that
order). A `brsl` at ADDR to a leaf function FSTART..FEND, the address of its `bi $r0` being FEND, is put in line. The
caller (a --native-block hook, see spu_ring_hook.c for the contract) checks the knobs and calls it in place of the
lifted instructions.

The body is the lifted text as tools/spu_dead.py rewrites it (the values nothing reads after are gone, the words, insertions
and stores of one word are such), the labels in it left out: nothing jumps there from inside. The registers left are locals,
read from ctx->gpr at the start where the run reads them first, and written back at the end and at each exit where the code
that follows reads them: NAME_live has these registers, an exit a line, then those it reads more than word 0 of, for the check
(SPU_NATIVE_FX=2).
A call in line leaves r0, ctx->pc and drain_ret_pc as spu_call_done does.
Loads and stores go through LQ/STQ/LW/ST32/ST16/ST8 (defined by the includer, on `ls`).
"""
import pathlib
import re
import sys
from types import SimpleNamespace

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import spu_dead as D

LABEL = re.compile(r'^loc_([0-9A-F]{8}):\s*$')
CALL = re.compile(r'^\s*ctx->gpr\[0\] = spu_link\(0x([0-9A-F]+)\); \{ .*_spu_func_([0-9A-F]{8})\(ctx\); '
                  r'spu_call_done\(ctx, 0x([0-9A-F]+), _si\); \}\s*$')
HOOK = re.compile(r'^\s*(if \(spu_hook_[a-z0-9_]+\(ctx\)\) goto loc_[0-9A-F]{8};|switch \(spu_hook_[a-z0-9_]+\(ctx\)\) \{.*\})\s*$')
GOTO = re.compile(r'^\s*if \((.*)\) (?:\{ )?SPU_RGOTO_[BF]\(ctx, 0x([0-9A-F]+)u, \w+, loc_[0-9A-F]{8}\);(?: \})?\s*$')
ACCESS = {'spu_ls_read128(ctx, ': 'LQ(', 'spu_ls_write128(ctx, ': 'STQ(', 'spu_ls_read_w(ctx, ': 'LW(',
          'spu_ls_write_w(ctx, ': 'ST32(', 'spu_ls_write_h(ctx, ': 'ST16(', 'spu_ls_write_b(ctx, ': 'ST8('}


def run(lines, start, n):
    """The n statement lines of the instructions from START on, one a statement, labels and hooks left out. START
    need not be a label: the run then starts at the last label before it, its first lines skipped."""
    labels = [int(m.group(1), 16) for m in map(LABEL.match, lines) if m]
    from_ = max((a for a in labels if a <= start and start - a < 0x1000), default=None)
    if from_ is None:
        sys.exit(f'0x{start:X}: no label before it')
    skip = (start - from_) // 4
    out, on = [], False
    for ln in lines:
        m = LABEL.match(ln)
        if m:
            a = int(m.group(1), 16)
            if a == from_:
                on = True
            elif on and skip:
                sys.exit(f'0x{start:X}: label 0x{a:X} between 0x{from_:X} and it')
            continue
        if on and skip and not HOOK.match(ln):
            skip -= 1
            continue
        if not on or HOOK.match(ln):
            continue
        if ln.startswith('}') or ln.startswith('static ') or ln.startswith('void '):
            sys.exit(f'0x{start:X}: the region ends after {len(out)} of {n} instructions')
        out.append(ln.rstrip('\n'))
        if len(out) == n:
            return out
    sys.exit(f'0x{start:X}: not found')


def straight(lines, start, end, calls):
    """The lines of [start, end), the calls in line, and the numbers of those that are not the SPU's."""
    out, raw = [], []
    for s in run(lines, start, (end - start) // 4):
        m = CALL.match(s)
        if not m:
            out.append(s)
            continue
        link, fn = int(m.group(1), 16), int(m.group(2), 16)
        if fn not in calls:
            sys.exit(f'call to 0x{fn:X} not given in line')
        fs, fe = calls[fn]
        out.append(f'        ctx->gpr[0] = spu_link(0x{link:X});')
        if 'SPU_RET(ctx)' not in run(lines, fs, (fe - fs) // 4 + 1)[-1]:
            sys.exit(f'0x{fn:X}: does not end with a return at 0x{fe:X}')
        body, inner = straight(lines, fs, fe, calls)
        raw += [len(out) + k for k in inner]
        out += body
        raw.append(len(out))
        out.append(f'        ctx->pc = 0x{link:X}u; ctx->drain_ret_pc = 0; '
                   f'if (ctx->module_img_a00) ctx->image_id = ctx->module_img_a00;')
    return out, raw


def label(a):
    return f'loc_{a:08X}'


def block(image, lines, name, start, end, calls, exits):
    f = next((f for f in image.fn.values() if label(start) in f.lab), None)
    if f is None or any(label(a) not in f.lab for a in [end] + exits):
        sys.exit(f'{name}: its start, its end and its exits must be labels of one region')
    code, raw = straight(lines, start, end, calls)
    body = [label(start) + ':'] + code
    raw = {k + 1 for k in raw}
    outs = {}                                   # line of the way out -> (what the hook returns, the label it goes to)
    for k, a in enumerate([end] + exits):
        body += [label(a) + ':', f'        SPU_BLOCK_OUT({k + 1});']
        outs[len(body) - 1] = (k + 1, a)
    g = D.Func(name, body)
    for i in raw:
        g.own[i] = g.seen[i] = 0
        g.succ[i] = (i + 1,)
    for i, (_, a) in outs.items():
        g.seen[i], g.wide[i], g.own[i], g.succ[i] = f.inn[f.lab[label(a)]], f.two[f.lab[label(a)]], 0, ()
    g.pred = [[] for _ in range(g.n + 1)]
    for i, s in enumerate(g.succ):
        for j in s:
            g.pred[j].append(i)
    if bad := [body[i] for i in range(g.n) if i not in outs and i not in raw and
               (g.seen[i] == D.ALL or g.to[i] or g.call[i] or g.jump[i] or g.ret[i] or (g.hook[i]))]:
        sys.exit(f'{name}: not a plain instruction: {bad[0].strip()}')
    alone = SimpleNamespace(fn={name: g}, wrap={}, entries=[], ret=0, any=0, said=(), aims=[], count=0, returns=lambda live, host: [])
    g.work = list(range(g.n))
    g.solve(alone)
    D.words(alone)
    stat = dict(defs=0, dead=0, shuf=0, ins=0, stores=0, store1=0, rmw=0, stack=0, load1=0, ints=0)
    new = D.rewrite(g, alone, stat)
    text, wrote, back = [], [], {}
    loop = any(0 in g.succ[i] for i in range(1, g.n))
    last = min(outs)                            # (the end's way out: the code before it)
    for i in range(1, last - 1):
        l = new[i]
        if D.NOP.match(l) or l == D.GONE:
            continue
        if m := GOTO.match(l):
            a = int(m.group(2), 16)
            if a == start:
                text.append(f'    if ({m.group(1)}) {{ ctx->steps++; goto top; }}')
                continue
            k = exits.index(a) + 2
            text.append((k, m.group(1), list(wrote)))
            continue
        if m := D.DEF.match(l) or D.PART.match(l):
            r = int(m[2] if len(m.groups()) > 1 else m[1])
            if r not in wrote:
                wrote.append(r)
        text.append('    ' + l.strip())
    def leave(k, a, regs):
        live = f.inn[f.lab[label(a)]]
        return ' '.join(f'ctx->gpr[{r}] = r{r};' for r in sorted(wrote if loop else regs) if live >> r & 1) + f' return {k};'
    text = [t if isinstance(t, str) else f'    if ({t[1]}) {{ ctx->steps++; {leave(t[0], exits[t[0] - 2], t[2])} }}' for t in text]
    text.append('    ' + leave(1, end, wrote))
    regs = {int(r) for t in text for r in re.findall(r'(?<!gpr\[)\bctx->gpr\[(\d+)\](?! = r\d+;)', t)} | set(wrote)
    first = sorted(r for r in regs if g.inn[0] >> r & 1)
    def local(t):
        for a, b in ACCESS.items():
            t = t.replace(a, b)
        return re.sub(r'ctx->gpr\[(\d+)\](?! = r\d+;)', r'r\1', t)
    text = [local(t) for t in text]
    used = sorted({int(r) for t in text for r in re.findall(r'\br(\d+)\b', t)})
    first = [r for r in first if r in used]
    ways = [f.inn[f.lab[label(a)]] for a in [end] + exits]
    rest = [f.two[f.lab[label(a)]] >> 128 for a in [end] + exits]    # (more than word 0 of them)
    out = [f'static const unsigned long long {name}_live[][4] = {{ '
           + ', '.join(f'{{ 0x{m & (1 << 64) - 1:X}ull, 0x{m >> 64:X}ull, 0x{w & (1 << 64) - 1:X}ull, 0x{w >> 64:X}ull }}'
                       for m, w in zip(ways, rest)) + ' };',
           f'static int {name}(spu_context* ctx, uint8_t* ls)', '{']
    if used:
        out.append('    u128 ' + ', '.join(f'r{r}' for r in used) + ';')
    out += [f'    r{r} = ctx->gpr[{r}];' for r in first]
    if loop:
        out.append('top:;')
    ends = [sum(1 for r in wrote if m >> r & 1) for m in ways]
    say = (f'{name}: 0x{start:X}-0x{end:X}, {len(code)} lines, {stat["dead"]} of {stat["defs"]} values gone or in locals of their own, '
           f'{stat["ints"]} integers, {stat["store1"]} stores and {stat["load1"]} loads of one word; {len(first)} registers read, {ends[0]} of {len(wrote)} written back')
    print(say, file=sys.stderr)
    return [f'/* {say} */'] + out + text + ['}']


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    lines = pathlib.Path(sys.argv[1]).read_text().split('\n')
    image = D.Image(lines)
    D.words(image)
    res = ['/* Generated by tools/spu_block_gen.py from the lifted SPU code: do not edit. */']
    for spec in sys.argv[3:]:
        name, rest = spec.split('=', 1)
        parts = rest.split(',')
        s, e = (int(x, 16) for x in parts[0].split(':'))
        calls, exits = {}, []
        for c in parts[1:]:
            if c.startswith('X'):
                exits.append(int(c[1:], 16))
                continue
            at, rng = c.split('=')
            fs, fe = (int(x, 16) for x in rng.split(':'))
            calls[fs] = (fs, fe)
        res += block(image, lines, name, s, e, calls, exits)
    pathlib.Path(sys.argv[2]).write_text('\n'.join(res) + '\n')


if __name__ == '__main__':
    main()
