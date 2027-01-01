#!/usr/bin/env python3
"""Lift Demon's Souls' SPU images and generate the workload-dispatch registration.

Pipeline (run after extracting SPU images):
  1. work/spu_images/*.elf  (from: tools/extract_spu_images.py work/game/EBOOT.ELF --out work/spu_images)
  2. each image -> ps3recomp/work_spu/<img>/spu_recomp.{c,h}   (spu_lifter.py --symbol-prefix <img>_)
  3. ps3recomp/work_spu/_gen/spu_workloads.cpp                 (registration, auto-registered at startup)

SPURS job binaries (jobchain jobs) are raw PIC blobs, not ELFs: put each in
work/spu_jobs/<name>.bin (e.g. from SPU_DUMP_MISS=<dir>, or cut from the EBOOT at the
descriptor's eaBinary). Each is wrapped as an SPU ELF at LS 0 (where spu_run_spurs_job
loads it), lifted the same way, and registered by the FNV of the RAW bytes -- the
fingerprint spu_workload_dispatch_job computes.

port/CMakeLists.txt globs ps3recomp/work_spu/*/spu_recomp.c + that _gen file into des_boot, so
cellSpurs AddWorkload/CreateTask dispatch (spu_workload_dispatch) runs the recompiled SPU code.

Output lives in ps3recomp/work_spu/ — GAME-DERIVED, gitignored in the fork (copyright firewall).
The lifted code is placed there (not work/) only because the SPU lifter emits relative includes
("../../runtime/spu/...") that must resolve to ps3recomp/runtime/spu/.

Usage:  python scripts/build_spu.py            # lift all + regenerate registration
        python scripts/build_spu.py --gen-only # only regenerate the registration (skip lifting)
        python scripts/build_spu.py --eboot work/game/EBOOT.ELF -j 4
                                               # cut the images and jobs out of the EBOOT first

--eboot cuts the SPU images and the two SPURS job blobs out of EBOOT.ELF and checks each by
its fingerprint in scripts/spu_table.json (addresses, sizes and hashes; no game bytes).
--elf-dir, --job-dir, --out-dir and --ps3recomp move the inputs and outputs (setup keeps
them in its data folder); --only lifts single images. The lifted files include
"../../runtime/spu/...": outside ps3recomp/work_spu, compile them with ps3recomp/runtime/spu
on the include path, whose ../.. is ps3recomp.
"""
import argparse, glob, json, os, struct, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ELF_DIR = os.path.join(ROOT, "work", "spu_images")
JOB_DIR = os.path.join(ROOT, "work", "spu_jobs")
PS3RECOMP = os.path.join(ROOT, "ps3recomp")
TABLE = os.path.join(ROOT, "scripts", "spu_table.json")


# Lifted functions replaced by a host call (spu_lifter.py --native-hook): image ->
# (image fingerprint, [ADDR=SYMBOL]). A hook is applied only to the exact image it
# was written for; with another build of the game the image lifts without it.
NATIVE_HOOKS = {
    # Core.Res.Decompressor's SPU task (Edge zlib): its inflate wrapper, run on
    # every 64 KB block of a DCX file. Lifted it is ~3.5 ms a block, most of a
    # level load; the host inflate is ~0.2 ms. SPU_NATIVE_INFLATE=0 turns it off.
    "spu_0000_at_01760280": (0x4F421747C0F7966A, ["0x8700=spu_hook_inflate_ls"]),
    # HighGraphics' ring consumer (image 2): the PUT-and-wait helper it calls
    # after every ring command to store its state. SPU_NATIVE_PUT=0 turns it off.
    # And the steps of ring command 33, a draw (spu_draw_hook.c): each compares a block of render state with its
    # shadow and writes the methods of what changed. SPU_NATIVE_DRAW=0 turns them off.
    "spu_0001_at_0176C200": (0x4FBCAB40231BF72B, ["0xC358=spu_hook_put_wait", "0xC4D8=spu_hook_get_wait", "0x54B8=spu_hook_draw_54b8",
                                                  "0x59C0=spu_hook_draw_59c0", "0x6B30=spu_hook_draw_6b30",
                                                  "0x6840=spu_hook_draw_6840", "0x7140=spu_hook_draw_7140",
                                                  "0x7D70=spu_hook_draw_7d70", "0x8CB8=spu_hook_draw_8cb8",
                                                  "0x5400=spu_hook_draw_5400", "0xCA40=spu_hook_draw_ca40",
                                                  "0x6180=spu_hook_draw_6180", "0x129F0=spu_hook_dma_cut"]),
    # FX ClusterDraw (image 5): an animated value at a time (0x7440, spu_fx_hook.c). SPU_NATIVE_FX=0 turns it off.
    # The image after it has the same function (0x7A10) and its twin for a vector (0x7390).
    # In images 2, 5 and 6, the library's transfers of any size, cut into commands (spu_dma_hook.c). SPU_NATIVE_CUT=0 turns it off.
    "spu_0004_at_0178CC00": (0x24F8EA84D9063298, ["0x7440=spu_hook_fx_7440", "0x7B80=spu_hook_fx_7b80",
                                                  "0x105C0=spu_hook_dma_cut", "0x10680=spu_hook_dma_cut_lsa"]),
    "spu_0005_at_0179CD00": (0xB1059005100BDA7F, ["0x7A10=spu_hook_fx_7a10", "0x7390=spu_hook_fx_7390",
                                                  "0x10678=spu_hook_dma_cut", "0x10738=spu_hook_dma_cut_lsa"]),
    # The audio mixer (cellSurMixer's task, image 12): the inverse FFT and
    # overlap-add that turns each channel's spectrum back into samples, eight
    # calls a round, 76 % of the mixer's time lifted (spu_ifft_hook.c).
    # SPU_NATIVE_IFFT=0 turns it off.
    "spu_0011_at_01822680": (0x3845C2350F6DD071, ["0x57F0=spu_hook_mixer_ifft"]),
    # The synth (image 11): an effect's parameters to its state, twice a round (spu_synth_hook.c).
    "spu_0010_at_01818080": (0x7185893D626B4EFE, ["0x7188=spu_hook_synth_fx"]),
    # Havok's animation sampling (image 10): a compressed block of poses decoded once, not every image and for every
    # character that plays it (spu_anim_hook.c). SPU_ANIM_CACHE=0 turns it off. And the sampled values put in
    # place (0x89C0). SPU_NATIVE_ANIM=0 turns it off.
    "spu_0009_at_0180C600": (0xE10FA13DF02EB687, ["0x5770=spu_hook_anim_add", "0x9B28=spu_hook_anim_unit", "0x8F60=spu_hook_anim_decode", "0xB8C0=spu_hook_anim_unpack",
                                                  "0x89C0=spu_hook_anim_place"]),
}


# Lifted instruction ranges replaced by a host call (spu_lifter.py --native-block,
# --regions images only): image -> (image fingerprint, [ADDR-END=SYMBOL]), applied
# only to the exact image they were written for, like NATIVE_HOOKS.
NATIVE_BLOCKS = {
    # HighGraphics' ring consumer (image 2): the step that takes each ring
    # command, its GETLLAR and unchanged PUTLLC as one read when the ring
    # already holds a command. SPU_NATIVE_RING=0 turns it off. And the end of
    # each command, the call to 0x3C90 that stores the next output position,
    # while the buffer has room. SPU_NATIVE_POST=0 turns it off. And the table
    # compare-and-copy loop of ring commands 31-34 (0x8E18-0x8F60, 32 passes
    # over two pairs of 2 KB tables), the largest block of the image's lifted
    # code. SPU_NATIVE_DIFF=0 turns it off. And the 16-entry scan of the same
    # commands (0x7348-0x7440), up to the next entry that goes to a handler.
    # SPU_NATIVE_SCAN=0 turns it off. And a loop that appends 132-byte records
    # to a list (0xB6F0-0xBA94, a header word and 32 words a pass): every pass
    # but the last as plain copies (spu_copy_hook.c). SPU_NATIVE_COPY=0 turns it off.
    "spu_0001_at_0176C200": (0x4FBCAB40231BF72B, ["0x4618-0x4730=spu_hook_ring_fetch", "0x4808-0x4818=spu_hook_ring_post",
                                                  "0x8E18-0x8F60=spu_hook_state_diff",
                                                  "0x7348-0x7440=spu_hook_entry_scan",
                                                  "0xB6F0-0xBA98=spu_hook_record_copy"]),
    # FX ClusterDraw (image 5): the hot straight runs of regions 0x7DF8 and 0xE008 (spu_fx_hook.c, their bodies
    # generated by tools/spu_block_gen.py; @: the exits of a block). SPU_NATIVE_FX=0 turns them off.
    "spu_0004_at_0178CC00": (0x24F8EA84D9063298, ["0x8BC0-0x913C=spu_hook_fx_8bc0@0x9780@0x9734",
                                                  "0x89F8-0x8B2C=spu_hook_fx_89f8@0x8B48",
                                                  "0xE230-0xF064=spu_hook_fx_e230",
                                                  "0xE1D0-0xE22C=spu_hook_fx_e1d0"]),
    # libsynth2's synth (SPU_RATE=11 at run time), the one SPU thread that
    # mixes every sound: its four hot loops, 99% of its lifted time with the
    # game at its voice limit. The resampler (0x1090), a 112-byte clear
    # (0xAC4), the pan (0x63C8) and a gain ramp (0x2C20). On a slower CPU
    # with many sounds at once the synth fell behind, and the game's stream
    # mixer played its last 85 ms again and again. SPU_NATIVE_SYNTH=0 turns
    # them off.
    "spu_0010_at_01818080": (0x7185893D626B4EFE, ["0x1090-0x1260=spu_hook_synth_resample",
                                                  "0xE18-0xE38=spu_hook_synth_words",
                                                  "0xAC4-0xAE0=spu_hook_synth_fill",
                                                  "0x63C8-0x6408=spu_hook_synth_pan",
                                                  "0x2C20-0x2C50=spu_hook_synth_gain",
                                                  "0x6308-0x6408=spu_hook_synth_voice",
                                                  "0x1DE8-0x1E08=spu_hook_synth_env1",
                                                  "0x1E28-0x1E48=spu_hook_synth_env2",
                                                  "0x1EB8-0x1ED8=spu_hook_synth_env3",
                                                  "0x1F08-0x1F28=spu_hook_synth_env4",
                                                  "0x62B8-0x62D0=spu_hook_synth_sumclr",
                                                  "0x68F8-0x6930=spu_hook_synth_sumadd",
                                                  "0x69B0-0x6A20=spu_hook_synth_out",
                                                  "0x5B18-0x5B78=spu_hook_synth_reg",
                                                  "0x75B8-0x75BC=spu_hook_synth_vskip",
                                                  "0x468-0x9E8=spu_hook_synth_dec",
                                                  "0x7F50-0x7F98=spu_hook_synth_render",
                                                  "0x8050-0x8054=spu_hook_synth_wb",
                                                  "0x84E8-0x84EC=spu_hook_synth_lvl"]),
}


# Jump-table `bi`s lifted as a switch of region gotos (spu_lifter.py --bi-switch,
# --regions images only): image -> (image fingerprint, [ADDR=TABLE:COUNT]), applied
# only to the exact image they were written for, like NATIVE_HOOKS.
BI_SWITCH = {
    # HighGraphics' ring consumer (image 2): the dispatch on each ring command's
    # number (37 handlers, 0x47F0-0x5094) and the one in 0x7D70 (16 words, 7
    # targets). SPU_BI_SWITCH=0 turns them off.
    "spu_0001_at_0176C200": (0x4FBCAB40231BF72B, ["0x4758=0x475C:37", "0x81A8=0x81AC:16"]),
    # libsynth2's synth (image 11): the envelope's two dispatches on a voice's ADSR phase (0x2520, 5 entries each),
    # the block volume's on its mode (0x1D90) and a voice parameter's (0x5B18, behind spu_hook_synth_reg): each a
    # trampoline hop a voice a round before (2026-12-18).
    "spu_0010_at_01818080": (0x7185893D626B4EFE, ["0x25F0=0x25F4:5", "0x2878=0x287C:5", "0x1EE0=0x1EE4:5",
                                                  "0x5B40=0x5B44:12", "0x6FF8=0x6FFC:4", "0x7998=0x799C:7", "0x8D40=0x8D44:7"]),
    # The particles' images (5, FX ClusterDraw, and 6): a curve's kind (0-3), looked at for each parameter of each particle.
    # Each was a trampoline hop: 1.4 ms of CPU an image at the Palace in the dispatch alone (k37).
    "spu_0004_at_0178CC00": (0x24F8EA84D9063298, ["0x7488=0x748C:4", "0x8248=0x824C:4", "0x8520=0x8524:4", "0x9A38=0x9A3C:4",
                                                  "0x9D10=0x9D14:4", "0xC5E8=0xC5EC:4", "0xC820=0xC824:4",
                                                  "0xCDE8=0xCDEC:4", "0xD370=0xD374:4", "0xDE08=0xDE0C:4"]),
    "spu_0005_at_0179CD00": (0xB1059005100BDA7F, ["0x73D8=0x73DC:4", "0x7A58=0x7A5C:4", "0x9298=0x929C:4", "0x9F18=0x9F1C:4",
                                                  "0xC3A8=0xC3AC:4", "0xC5E0=0xC5E4:4", "0xCBA0=0xCBA4:4",
                                                  "0xD128=0xD12C:4", "0xDBD0=0xDBD4:4"]),
    # Animation sampling (image 10): the kind of a track's curve (0x7BF8, 0-3), of a job (0x6B48) and of 0x3150's argument
    # (2026-12-22: known targets, so that tools/spu_dead.py knows which registers a return may leave to be read).
    "spu_0009_at_0180C600": (0xE10FA13DF02EB687, ["0x3170=0x3174:5", "0x6B48=0x6B4C:5", "0x7BF8=0x7BFC:4"]),
    # Every other table of the title's images (a `bi` with its table right after it, as long as the bound the code tests
    # before): with none left out, an indirect jump is a return or a call by pointer, and tools/spu_dead.py need not take it
    # to go anywhere in the image, which kept nearly every value in ctx (2026-12-22).
    "spu_0000_at_01760280": (0x4F421747C0F7966A, ["0x56D0=0x56D4:29", "0x57E0=0x57E4:4"]),
    "spu_0002_at_0177CF00": (0x9522A1820DE43EDD, ["0x3490=0x3494:4", "0x3778=0x377C:4"]),
    "spu_0003_at_01784E00": (0xFFD0F5182FABB119, ["0x3490=0x3494:4", "0x3778=0x377C:4"]),
    "spu_0006_at_017AE200": (0xD27E3E22C3977ACB, ["0x3328=0x332C:11", "0x4E50=0x4E54:16", "0x52F0=0x52F4:15", "0x87D0=0x87D4:10",
                                                  "0x8CD0=0x8CD4:10", "0x9A08=0x9A0C:28", "0xECB0=0xECB4:4", "0xF130=0xF134:4",
                                                  "0xF260=0xF264:4", "0xF878=0xF87C:25", "0x11EA8=0x11EAC:25"]),
    "spu_0007_at_017C5900": (0xF4176505865CFC9E, ["0x7888=0x788C:16", "0x7D28=0x7D2C:15", "0x14858=0x1485C:7", "0x150A0=0x150A4:7",
                                                  "0x16A68=0x16A6C:7", "0x18F80=0x18F84:17", "0x1A9C8=0x1A9CC:25",
                                                  "0x1FDB8=0x1FDBC:9", "0x21128=0x2112C:5", "0x23038=0x2303C:108"]),
    "spu_0008_at_017E9A00": (0xBB0E3E356C9D7FE2, ["0x38E8=0x38EC:7", "0x11598=0x1159C:7", "0x116D8=0x116DC:7", "0x18DB8=0x18DBC:25",
                                                  "0x1AA40=0x1AA44:5", "0x1C990=0x1C994:108", "0x1E7E8=0x1E7EC:108",
                                                  "0x20428=0x2042C:108"]),
}


# The most instructions in one body (spu_lifter.py --region-max; 2048 by default) where the default cuts a hot function: every
# branch from one piece to another is a trampoline hop. The particles' two biggest functions (0x7DF8 and 0xBFE8 of image 5,
# their twins in image 6) are 4,300 instructions long.
REGION_MAX = { "spu_0004_at_0178CC00": 4608, "spu_0005_at_0179CD00": 4608 }


# Instruction words changed before the lift (the lifted code only: the image in
# local store stays the game's): image -> (image fingerprint, [ADDR=OLD:NEW]),
# applied only to the exact image they were written for, like NATIVE_HOOKS, and
# only where the word at ADDR is still OLD.
LIFT_PATCHES = {
    # HighGraphics' ring consumer (image 2) writes a fragment program's command
    # (method 0x8E4) and the index array's (0x181C) with the video memory
    # offset ANDed with 0x1FFFFFFF (`ilhu 0x1FFF`, `iohl 0xFFFF`), so with video
    # memory past 512 MB (des_vram.cpp's DES_VRAM_MB) an offset past 512 MB
    # wraps into the first 512 MB and draws with whatever is there. These five
    # masks, the image's only ones, keep 30 bits instead (0x3FFFFFFF: 1 GB, the
    # most video memory can be). Each register is the mask of one `and` and
    # nothing else. With 512 MB or less an offset has no 30th bit, so nothing
    # changes. (docs/187 stage 2f)
    "spu_0001_at_0176C200": (0x4FBCAB40231BF72B, ["0x6258=0x410FFF8B:0x411FFF8B",
                                                  "0xCD30=0x410FFF8A:0x411FFF8A",
                                                  "0xD83C=0x410FFF87:0x411FFF87",
                                                  "0xFCF0=0x410FFFAF:0x411FFFAF",
                                                  "0x118A8=0x410FFFB5:0x411FFFB5"]),
}


def patched_elf(b, patches):
    """A copy of SPU ELF bytes `b` with each ADDR=OLD:NEW word changed, the
    address found through the program headers; None when a word isn't OLD."""
    phoff, phsize, phnum = be32(b, 0x1C), be16(b, 0x2A), be16(b, 0x2C)
    out = bytearray(b)
    for p in patches:
        addr, words = p.split("=")
        old, new = (int(w, 0) for w in words.split(":"))
        addr = int(addr, 0)
        at = None
        for i in range(phnum):
            h = phoff + i * phsize
            if be32(b, h) == 1 and be32(b, h + 8) <= addr < be32(b, h + 8) + be32(b, h + 16):
                at = be32(b, h + 4) + addr - be32(b, h + 8)
        if at is None or be32(b, at) != old:
            return None
        out[at:at + 4] = new.to_bytes(4, "big")
    return bytes(out)


# Every image is lifted with spu_lifter.py --regions: the functions between two
# call targets become one C body, so a direct branch among them is a goto rather
# than a trampoline hop. Same entries and semantics; much less per-branch overhead.
# (docs/28-in-game.md, "SPU regions for every image".)


def be16(b, o): return (b[o] << 8) | b[o + 1]
def be32(b, o): return (b[o] << 24) | (b[o + 1] << 16) | (b[o + 2] << 8) | b[o + 3]


def img_size(b):
    """On-disk extent (matches the runtime fingerprint); see gen_spu_workloads.py."""
    e_phoff, e_shoff = be32(b, 0x1C), be32(b, 0x20)
    e_phentsize, e_phnum = be16(b, 0x2A), be16(b, 0x2C)
    e_shentsize, e_shnum = be16(b, 0x2E), be16(b, 0x30)
    end = e_shoff + e_shnum * e_shentsize
    for k in range(e_phnum):
        po = e_phoff + k * e_phentsize
        if po + 0x14 > len(b): break
        end = max(end, be32(b, po + 0x04) + be32(b, po + 0x10))
    for k in range(e_shnum):
        so = e_shoff + k * e_shentsize
        if so + 0x18 > len(b): break
        if be32(b, so + 0x04) != 8:  # not NOBITS
            end = max(end, be32(b, so + 0x10) + be32(b, so + 0x14))
    return min(end, len(b))


def fnv(b):  # FNV-1a-64, matching the runtime spu_workload_fingerprint
    h = 1469598103934665603
    for x in b:
        h = ((h ^ x) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def _write_if_changed(path, data):
    """Write data to path through a temporary file, leaving an identical file
    (and its time stamp) alone."""
    try:
        if open(path, "rb").read() == data:
            return
    except OSError:
        pass
    tmp = path + ".tmp"
    open(tmp, "wb").write(data)
    os.replace(tmp, path)


def _load_segments(buf):
    """(vaddr, file offset, file size) of each PT_LOAD of a 64-bit big-endian ELF."""
    phoff = struct.unpack_from(">Q", buf, 0x20)[0]
    phentsize, phnum = struct.unpack_from(">HH", buf, 0x36)
    segs = []
    for k in range(phnum):
        t, _fl, off, va, _pa, fs = struct.unpack_from(">IIQQQQ", buf, phoff + k * phentsize)
        if t == 1:
            segs.append((va, off, fs))
    return segs


def cut(eboot, elf_dir, job_dir, ps3recomp, table=TABLE):
    """Cut the SPU images and the SPURS job blobs out of EBOOT.ELF into elf_dir
    and job_dir, each checked against the table. Returns the problems, one line
    each (none: everything matched).

    An image is the table's by its fingerprint and keeps the table's name, the
    US EBOOT's index and offset: the other EBOOTs have the same images at other
    offsets, so every disc lifts them alike. A job is looked for at its vaddr,
    then at the other discs' (vaddr_eu, vaddr_jp, vaddr_asia)."""
    sys.path.insert(0, os.path.join(ps3recomp, "tools"))
    from extract_spu_images import find_spu_images
    t = json.load(open(table, encoding="utf-8"))
    buf = open(eboot, "rb").read()
    os.makedirs(elf_dir, exist_ok=True)
    os.makedirs(job_dir, exist_ok=True)
    by_fnv = {int(v["fnv"], 16): name for name, v in t["images"].items()}
    bad, found = [], set()
    for idx, (off, size) in enumerate(find_spu_images(buf)):
        b = buf[off:off + size]
        name = by_fnv.get(fnv(b[:img_size(b)]))
        if name is None:
            bad.append(f"spu_{idx:04d}_at_{off:08X}: not an SPU image the table lists")
            continue
        found.add(name)
        _write_if_changed(os.path.join(elf_dir, name + ".elf"), b)
    bad += [f"{name}: not found in the EBOOT" for name in t["images"] if name not in found]
    segs = _load_segments(buf)
    for name, j in t["jobs"].items():
        size, raw = j["size"], None
        for key in ("vaddr", "vaddr_eu", "vaddr_jp", "vaddr_asia"):
            if key not in j:
                continue
            va = int(j[key], 16)
            fo = next((off + va - sva for sva, off, fs in segs if sva <= va and va + size <= sva + fs), None)
            got = buf[fo:fo + size] if fo is not None else b""
            if fnv(got) == int(j["fnv"], 16):
                raw = got
                break
        if raw is None:
            bad.append(f"{name}: the bytes at {j['vaddr']} are not the job the table lists")
            continue
        _write_if_changed(os.path.join(job_dir, name + ".bin"), raw)
    return bad


def _lift(name, cmd):
    print(f"lifting {name} ...", flush=True)
    # The lifter prints its paths, in UTF-8 mode (main's py), so its output is read as UTF-8. In the code page, a
    # folder named in other letters (a Cyrillic or Japanese user name) ended the lifter, and this lost its output.
    r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if r.returncode != 0:
        return f"{name}: the lifter failed\n{r.stdout[-2000:]}\n{r.stderr[-2000:]}"
    return None


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--gen-only", action="store_true",
                    help="only regenerate the registration (skip lifting)")
    ap.add_argument("--eboot", metavar="ELF",
                    help="first cut the SPU images and jobs out of this EBOOT.ELF (checked against "
                         "scripts/spu_table.json)")
    ap.add_argument("--elf-dir", default=ELF_DIR, help="the SPU images (default work/spu_images)")
    ap.add_argument("--job-dir", default=JOB_DIR, help="the SPURS job blobs (default work/spu_jobs)")
    ap.add_argument("--ps3recomp", default=PS3RECOMP, help="the ps3recomp checkout (its tools/)")
    ap.add_argument("--out-dir", help="the lifted code (default <ps3recomp>/work_spu)")
    ap.add_argument("--only", action="append", default=[], metavar="NAME",
                    help="lift only this image or job (repeatable); the registration still lists all")
    ap.add_argument("-j", "--jobs", type=int, default=1, help="lifts to run at once (default 1)")
    a = ap.parse_args(argv)
    lifter = os.path.join(a.ps3recomp, "tools", "spu_lifter.py")
    py = [sys.executable, "-X", "utf8"]   # the lifter in UTF-8 mode, as setup runs this script (des_setup/lift.py)
    out_dir = a.out_dir or os.path.join(a.ps3recomp, "work_spu")
    gen_only = a.gen_only

    if a.eboot:
        bad = cut(a.eboot, a.elf_dir, a.job_dir, a.ps3recomp)
        for line in bad:
            print(f"ERROR: {line}", file=sys.stderr)
        if bad:
            return 1

    # (glob.escape: a build folder named "Games [PS3]" is a character class otherwise)
    elfs = sorted(glob.glob(os.path.join(glob.escape(a.elf_dir), "*.elf")))
    if not elfs:
        print(f"ERROR: no SPU images in {a.elf_dir}\n"
              f"  run: python scripts/build_spu.py --eboot work/game/EBOOT.ELF",
              file=sys.stderr)
        return 1
    jobs = sorted(glob.glob(os.path.join(glob.escape(a.job_dir), "*.bin")))
    names = [os.path.splitext(os.path.basename(f))[0] for f in elfs + jobs]
    unknown = [n for n in a.only if n not in names]
    if unknown:
        print(f"ERROR: no image or job named {', '.join(unknown)}", file=sys.stderr)
        return 1

    def wanted(name):
        return not gen_only and (not a.only or name in a.only)

    imgs, tasks = [], []
    for f in elfs:
        img = os.path.splitext(os.path.basename(f))[0]
        b = open(f, "rb").read()
        imgs.append((img, fnv(b[:img_size(b)]), be32(b, 0x18)))  # name, fingerprint, e_entry

        if wanted(img):
            out = os.path.join(out_dir, img)
            os.makedirs(out, exist_ok=True)
            hooks, blocks, tables = [], [], []
            if img in NATIVE_HOOKS:
                want, hooks = NATIVE_HOOKS[img]
                if want is not None and want != imgs[-1][1]:
                    print(f"  {img}: fingerprint 0x{imgs[-1][1]:016X} is not the one its "
                          f"native hooks were written for; lifting without them")
                    hooks = []
            if img in NATIVE_BLOCKS:
                want, blocks = NATIVE_BLOCKS[img]
                if want != imgs[-1][1]:
                    print(f"  {img}: fingerprint 0x{imgs[-1][1]:016X} is not the one its "
                          f"native blocks were written for; lifting without them")
                    blocks = []
            src = f
            if img in LIFT_PATCHES:
                want, patches = LIFT_PATCHES[img]
                pb = patched_elf(b, patches) if want == imgs[-1][1] else None
                if pb is None:
                    print(f"  {img}: fingerprint 0x{imgs[-1][1]:016X} is not the one its "
                          f"patches were written for; lifting without them")
                else:
                    src = os.path.join(out, img + ".patched.elf")
                    open(src, "wb").write(pb)
            if img in BI_SWITCH:
                want, tables = BI_SWITCH[img]
                if want != imgs[-1][1]:
                    print(f"  {img}: fingerprint 0x{imgs[-1][1]:016X} is not the one its "
                          f"jump tables were written for; lifting without them")
                    tables = []
            tasks.append((img, py + [lifter, "--auto-functions", src,
                                "--symbol-prefix", img + "_", "-o", out] +
                               ["--regions"] +
                               (["--region-max", str(REGION_MAX[img])] if img in REGION_MAX else []) +
                               [x for h in hooks for x in ("--native-hook", h)] +
                               [x for h in blocks for x in ("--native-block", h)] +
                               [x for h in tables for x in ("--bi-switch", h)]))

    # Raw SPURS job binaries: wrap at LS 0 (entry 0), fingerprint the raw bytes.
    sys.path.insert(0, os.path.join(a.ps3recomp, "tools"))
    from wrap_spu_elf import wrap
    for f in jobs:
        img = os.path.splitext(os.path.basename(f))[0]
        raw = open(f, "rb").read()
        imgs.append((img, fnv(raw), 0))
        if wanted(img):
            out = os.path.join(out_dir, img)
            os.makedirs(out, exist_ok=True)
            elf = os.path.join(out, img + ".elf")
            open(elf, "wb").write(wrap(raw, base=0, entry=0))
            tasks.append((img, py + [lifter, "--auto-functions", elf,
                                "--symbol-prefix", img + "_", "-o", out]))

    with ThreadPoolExecutor(max_workers=max(1, a.jobs)) as ex:
        errors = [e for e in ex.map(lambda t: _lift(*t), tasks) if e]
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1

    # The shuffles whose control is a constant of the image, written with it (desnx, tools/spu_const.py). SPU_CONST=0: left as
    # lifted; 2: each control compared with the constant found, at run time.
    known = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "tools", "spu_const.py")
    how = os.environ.get("SPU_CONST", "1")
    if how != "0" and os.path.exists(known):
        def constants(f):
            img = os.path.splitext(os.path.basename(f))[0]
            c = os.path.join(out_dir, img, "spu_recomp.c")
            r = subprocess.run(py + [known, c, f, c] + (["--check"] if how == "2" else []), capture_output=True, text=True)
            return (r.stdout + r.stderr).strip(), r.returncode
        with ThreadPoolExecutor(max_workers=max(1, a.jobs)) as ex:
            res = list(ex.map(constants, [f for f in elfs if wanted(os.path.splitext(os.path.basename(f))[0])]))
        print("\n".join("  " + x for x, _ in res))
        if any(k for _, k in res):
            return 1

    # Registration TU (compiled as C++: extern "C" bridges to the C-lifted symbols).
    L = ['/* GENERATED by scripts/build_spu.py — registers DeS lifted SPU images with the',
         ' * workload-dispatch registry (by FNV-1a-64 image fingerprint) at startup. */',
         '#include "../../runtime/spu/spu_workload.h"', '',
         'extern "C" void spu_begin_image(int image_id);', '']
    for img, fp, ent in imgs:
        L.append(f'extern "C" void {img}_spu_func_{ent:08X}(spu_context*);')
        L.append(f'extern "C" void {img}_spu_recomp_register(void);')
    L.append('')
    L.append('extern "C" void des_spu_register_all(void)')
    L.append('{')
    for i, (img, fp, ent) in enumerate(imgs, 1):
        L.append(f'    spu_begin_image({i}); {img}_spu_recomp_register();')
        L.append(f'    spu_workload_register_img(0x{fp:016X}ULL, {img}_spu_func_{ent:08X}, {i}, "{img}");')
    L.append('    spu_begin_image(0);')
    L.append('}')
    L.append('')
    L.append('__attribute__((constructor)) static void des_spu_autoreg(void) { des_spu_register_all(); }')
    gen_dir = os.path.join(out_dir, "_gen")
    os.makedirs(gen_dir, exist_ok=True)
    open(os.path.join(gen_dir, "spu_workloads.cpp"), "w", newline="").write("\n".join(L) + "\n")
    print(f"wrote {gen_dir}/spu_workloads.cpp for {len(imgs)} images")
    for img, fp, ent in imgs:
        print(f"  {img}: fp=0x{fp:016X} entry=0x{ent:08X}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
