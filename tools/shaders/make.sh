#!/bin/bash
# make.sh <PS3_GAME/USRDIR> <decrypted EBOOT.ELF> [folder of kept texts, or shaders.pak]... : makes assets/shader_list.txt again
# (shader_list.cpp says what it holds). The kept texts come from the consoles' shader_cache/dk; without any, only the pipeline
# index's shaders are listed. Needs gcc; the texts made from your game stay in a temporary folder, removed at the end.
set -eu
R=$(cd "$(dirname "$0")/../.." && pwd); [ $# -ge 2 ] || { sed -n 2,4p "$0"; exit 2; }
U=$1; E=$2; shift 2; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; P=$R/third_party/ps3recomp
I="-I$P/libs/video -I$P/include -I$P/runtime -I$P/libs -I$P"
for f in rsxcore/rsxc_shader rsx_vp_decompiler rsx_fp_decompiler; do gcc -O2 -w -DPS3RECOMP_RSX_HAL $I -c "$P/libs/video/$f.c" -o "$T/$(basename $f).o"; done
g++ -O2 -w -std=c++17 $I "$R/tools/shaders/shader_list.cpp" "$T"/*.o -o "$T/shader_list"
n=0; D=()
for k in "$@"; do
  if [ -d "$k" ]; then D+=("$k"); continue; fi
  n=$((n + 1)); mkdir "$T/pak$n"; D+=("$T/pak$n")
  python3 - "$k" "$T/pak$n" <<'P'
import struct, sys   # src/gpu/dk_store.c's records
b = open(sys.argv[1], "rb").read(); at = 16
while at + 40 <= len(b):
    magic, size, _, name = struct.unpack_from("<IIQ24s", b, at)
    if magic != 0x4B505344 or at + 40 + size > len(b): break
    name = name.split(b"\0")[0].decode("ascii")
    if len(name) == 19 and name[16:] in (".vs", ".ps"): open(f"{sys.argv[2]}/{name}", "wb").write(b[at + 40:at + 40 + size])
    at += 40 + size
P
done
"$T/shader_list" "$U" "$E" "$R/third_party/soulbrandt/port/data/pso_index/BLUS30443-01.00.tsv" "$R/assets/shader_list.txt" "${D[@]}"
