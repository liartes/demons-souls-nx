# Third-party sources

Copies of the projects the port is built on, at one exact commit each: a change of theirs never breaks the build, and a plain diff
against that commit shows every change of this port. Their git history is not included.

| Folder | Project | Commit | License |
| --- | --- | --- | --- |
| `ps3recomp/` | [JonathanDC64/ps3recomp](https://github.com/JonathanDC64/ps3recomp), Soulbrandt's fork of [sp00nznet/ps3recomp](https://github.com/sp00nznet/ps3recomp) | `29c7ffdbda9358d8c0cf93339b781c4560a28de2` (the one `soulbrandt/ps3recomp.pin` names), and since then `017106e1` alone | MIT |
| `soulbrandt/` | [JonathanDC64/Soulbrandt](https://github.com/JonathanDC64/Soulbrandt) | `9a76fea` (2026-12-02: 0.2.1 and 240 commits, on the way to 0.2.2) | MIT |
| `uam/` | [devkitPro/uam](https://github.com/devkitPro/uam), deko3D's shader compiler, with a selection of Mesa's sources | `5a5afc2bae8b55409ab36ba45be63fcb73f68993` (1.1.0) | zlib-style for its own files, MIT for Mesa's (its `LICENSE`) |
| `ffmpeg/` | [FFmpeg](https://ffmpeg.org), its MPEG-2 decoder for the game's movies: a build script and the license, the source is fetched | 8.1.4 | LGPL-2.1 or later |
| `rpmalloc/` | [mjansson/rpmalloc](https://github.com/mjansson/rpmalloc), the memory of the shader compile threads (`src/gpu/nx_thread_alloc.h`) | 1.4.5 | public domain, or MIT |

Each folder keeps its own `LICENSE` and `README.md`.

The letters of the buttons drawn in the game's prompts are Alegreya Sans Bold's, in the NRO: SIL Open Font License 1.1
(`soulbrandt/port/ui/res/fonts/OFL-AlegreyaSans.txt`).

Fetched at configure time, not copied, at the pins ps3recomp's `cmake/gpu_deps.cmake` names (Vulkan
SDK 1.4.363.0), for the game's shaders on the console (`cmake/desnx_shader_compilers.cmake`):
[SPIRV-Headers](https://github.com/KhronosGroup/SPIRV-Headers) (MIT),
[SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools) (Apache-2.0),
[glslang](https://github.com/KhronosGroup/glslang) (BSD-3-Clause and others) and
[SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) (Apache-2.0).

## What was left out

| What | Why |
| --- | --- |
| **Keys**: `ps3recomp/libs/filesystem/edat_decrypt.c`, `tools/pkg_extract.py`, `extract_jobmods.py`, `triage_protos.py` and their tests | they hold or need the PS3's SDATA/EDAT and PKG keys. The port needs none: the disc has each of its encrypted files in clear too, and `libs/filesystem/edat.c` opens that one |
| `ps3recomp/runtime/spu/tests/test_spu_copy_hook.c` | it held a loop of the game's code, translated |
| `ps3recomp/scratch/`, `ps3recomp/.github/`, `soulbrandt/.github/`, `.claude/`, `.trail/`, `website/`, `tools/release/tests/test_package_downloads.py` | notes, website and tests of the original projects, which the port does not use |

## What was changed

| Where | What |
| --- | --- |
| `ps3recomp/tools/ppu_lifter.py`, `spu_lifter.py`; `include/ps3emu/ppu_*.h` | the code made for ARM64: vector loads and stores in NEON, direct calls, native functions in place of a translated one (`--native-hook`) |
| `ps3recomp/runtime/spu/` | the SPU's arithmetic in NEON; the hot parts of this game's SPU programs written again (`spu_*_hook.c`: sound, animation, culling, draws, particles, copies), each compared with the translated code by a setting; the threads that run them; the DMA lists |
| `ps3recomp/runtime/ppu/`, `runtime/syscalls/`, `runtime/platform/` | direct locks, events and semaphores with fewer calls to the system; the game's files read at once; on `__SWITCH__`, no signals (Horizon has none) and the boot on the deko3D route |
| `ps3recomp/libs/video/` | the renderer's core: smaller shaders, draws and textures recognized without being read again, memory given back when the GPU layer refuses more, the `deko3d` route (`rsx_out.c`) |
| `ps3recomp/libs/spurs/cellSpurs.c` | a job chain started again while its last walk ends is walked again, instead of being lost |
| `ps3recomp/libs/system/cellSaveData.c` | on `__SWITCH__`, a save file is replaced in two steps: Horizon renames onto no file that exists |
| `ps3recomp/libs/codec/` | the movies on `__SWITCH__`: FFmpeg linked in instead of loaded at run time (`PS3RECOMP_FFMPEG_LINKED`), the file read 16 MB ahead by a thread of its own, three threads to decode a picture, its colours converted in NEON, and the pages it is written to marked as written, for the renderer |
| `ps3recomp/libs/audio/`, `libs/input/cellPad.c` | the sound's queue on the Switch's SDL2; the Joy-Cons |
| `soulbrandt/port/insn_hooks.txt`, `scripts/build_spu.py`, `port/des_*.cpp` | the hooks of the above; the shaders' preparation before the start |
| `soulbrandt/port/ui/src/button_pages.*` | the Switch's buttons in the game's prompts |
| `uam/` | the generated parsers beside their inputs and a `CMakeLists.txt`, so that no bison, flex or meson is needed; a compile into memory, inside the game, with what it can keep from one to the next; the corrections of `uam/PATCHES.md` (SwitchWakerHD's and banjo-nx's); Mesa's DomCSE pass left out, which broke a few of the game's shaders |
| `rpmalloc/` | its two files and its license, with `switch/sys/mman.h` beside them (newlib has none) |

What the runtime needs from Horizon comes from `src/hos/`, outside these folders.
