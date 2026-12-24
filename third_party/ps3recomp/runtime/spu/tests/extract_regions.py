#!/usr/bin/env python3
"""extract_regions.py <spu_recomp.c> <ADDR,ADDR...> : the lifted region functions that start at these addresses (hex),
with their entry wrappers and a prototype for every wrapper, for a host test that runs them as the reference (the
lifted code is the game's, so it is taken from work/spu when the test is built, never kept in the tree). The calls of
native hooks (spu_lifter.py --native-hook) are left out: the reference is the lifted code alone."""
import re, sys
src, addrs = sys.argv[1], [int(a, 16) for a in sys.argv[2].split(",")]
lines = [l for l in open(src).read().split("\n")
         if "/* --native-hook */" not in l and not re.match(r"\s*if \(spu_hook_\w+\(ctx\)\) \{ SPU_RET\(ctx\); \}$", l)]
out, protos = [], []
for a in addrs:
    head = re.compile(r"^static void (\w+)_spu_region_%08X\(spu_context\* ctx, uint32_t entry\) \{$" % a)
    i = next(k for k, l in enumerate(lines) if head.match(l))
    j = i + 1
    while lines[j] != "}":
        j += 1
    out += lines[i:j + 1]
    k = j + 1
    while k < len(lines) and lines[k].startswith("void "):
        out.append(lines[k])
        protos.append(lines[k].split("{")[0].strip() + ";")
        k += 1
for l in out:
    for m in re.finditer(r"\b(\w+_spu_func_[0-9A-F]{8})\b", l):
        p = "void %s(spu_context* ctx);" % m.group(1)
        if p not in protos:
            protos.append(p)
print("\n".join(protos + [""] + out))
