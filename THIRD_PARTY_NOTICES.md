# Third-party notices

This port is built on the work of other projects. Their licenses apply to their code and to the parts of this repository derived from
it. Each folder of `third_party/` keeps its own license file.

## Projects this port is derived from

| Project | Used for | License |
|---|---|---|
| [DemonSoulsNX](https://github.com/hazevauks/DemonSoulsNX) by hazevauks | **The repository demons-souls-nx comes from**, up to its commit `0621ef8`: the first Horizon layer (`src/platform`, `src/hos`), the first deko3D renderer (`src/gpu`), the build and the tools | MIT (`LICENSE`) |
| [Soulbrandt](https://github.com/JonathanDC64/Soulbrandt) by Jonathan Del Corpo, at `9a76fea` | `third_party/soulbrandt`: the PC port of Demon's Souls, with its corrections of the game and its lift scripts | MIT (`third_party/soulbrandt/LICENSE`) |
| [ps3recomp](https://github.com/sp00nznet/ps3recomp) by Ned Heller (sp00nznet) and its contributors, in [JonathanDC64's version](https://github.com/JonathanDC64/ps3recomp) at `29c7ffd` | `third_party/ps3recomp`: the PowerPC and SPU translators, the PlayStation 3 runtime, the renderer's core | MIT (`third_party/ps3recomp/LICENSE`) |
| [uam](https://github.com/devkitPro/uam) 1.1.0 by fincs, with a part of [Mesa](https://mesa3d.org), and the patches of SwitchWakerHD and banjo-nx (`third_party/uam/PATCHES.md`) | `third_party/uam`: the shader compiler, in the NRO | zlib (uam), MIT (Mesa's files), MPL-2.0 (SwitchWakerHD's patches) |
| [rpmalloc](https://github.com/mjansson/rpmalloc) 1.4.5 by Mattias Jansson | `third_party/rpmalloc`: the memory of the threads that compile shaders | public domain, or MIT |

[third_party/README.md](third_party/README.md) says what was changed in them.

## Libraries carried by ps3recomp

| Library | License |
|---|---|
| at3_standalone, the ATRAC3 decoder taken from FFmpeg (`third_party/ps3recomp/third_party/at3_standalone`) | LGPL-2.1 (`COPYING.LGPLv2.1`). Its whole source is here, and the NRO can be linked again with a changed one by the steps of [docs/build.md](docs/build.md) |
| [mbedTLS](https://github.com/Mbed-TLS/mbedtls) | Apache-2.0 |
| [Monocypher](https://monocypher.org) | BSD-2-Clause or CC0 |
| [MiniUPnPc](https://github.com/miniupnp/miniupnp) | BSD-3-Clause |
| [sse2neon](https://github.com/DLTcollab/sse2neon) | MIT |
| [SMAA](https://github.com/iryoku/smaa) | MIT |

`third_party/ps3recomp/third_party/volk` (MIT) is for the PC only.

## Libraries fetched or installed when building, in the NRO

| Library | License |
|---|---|
| [glslang](https://github.com/KhronosGroup/glslang) | BSD-3-Clause and others (see its LICENSE.txt) |
| [SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools), [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) | Apache-2.0 |
| [SPIRV-Headers](https://github.com/KhronosGroup/SPIRV-Headers) | MIT |
| [libnx](https://github.com/switchbrew/libnx) and the devkitA64 runtime (newlib, libstdc++) | ISC; newlib's and GCC's runtime licenses |
| [deko3D](https://github.com/devkitPro/deko3d) | zlib |
| [SDL2](https://www.libsdl.org) and [zlib](https://zlib.net) | zlib |
| [FFmpeg](https://ffmpeg.org) 8.1.4, its MPEG-2 video decoder alone (libavcodec, libavutil), for the game's movies | LGPL-2.1 or later (`third_party/ffmpeg/COPYING.LGPLv2.1`). [Its source](https://ffmpeg.org/releases/ffmpeg-8.1.4.tar.xz) is used unchanged, built by `third_party/ffmpeg/build.sh` with none of its GPL or non-free parts, and the NRO can be linked again with a changed one by the steps of [docs/build.md](docs/build.md) |
| [Mesa](https://mesa3d.org), which SDL2's package links | MIT |
| [Zstandard](https://github.com/facebook/zstd), its decompressor, in the packed NRO's loader | BSD-3-Clause |

## Fonts

- The start's screen: DejaVu Sans Mono, as pictures of its letters (`src/platform/nx_screen_font.h`), under the
  [DejaVu fonts license](https://dejavu-fonts.github.io/License.html) (Bitstream Vera's).
- The letters of the buttons in the game's prompts: Alegreya Sans Bold, under the SIL Open Font License 1.1
  (`third_party/soulbrandt/port/ui/res/fonts/OFL-AlegreyaSans.txt`).
- The other fonts of `third_party/soulbrandt/port/ui/res/fonts` are the PC launcher's, with their licenses beside them; they are not in the
  NRO.

## Ideas taken from other ports

No code of these is here: [ds2-nx](https://github.com/liartes/ds2-nx) (the start's screens, a shader list prepared at the first start) and
boku3-nx (the compiler flags of the translated code). The packed NRO follows an idea of mf2_nx and renut_nx_ultimate_base; its loader and its
tool were written for this port.

## The game

Demon's Souls and its files belong to their owners. This repository holds none of them, nor any code made from them: only names, sizes and
SHA-256 of the disc's files, to check yours, and fingerprints of shaders, to prepare them.
