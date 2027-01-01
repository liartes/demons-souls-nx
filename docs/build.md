# Building the port

These are the steps on Linux. Everything made from your game stays on your computer: `work/` and `build/` are left out by `.gitignore`,
and `tools/check_repo.py` refuses them in a commit.

## What you need

- [devkitPro](https://devkitpro.org/wiki/Getting_Started) with devkitA64 (GCC 15.2 is the version used) and these packages:

  ```sh
  dkp-pacman -S switch-dev deko3d uam switch-sdl2 switch-zlib
  ```

- CMake 3.24 or later, Ninja, Python 3.
- [capstone](https://www.capstone-engine.org) for Python, which reads the game's PowerPC code:

  ```sh
  python3 -m pip install capstone
  ```

- `EBOOT.elf`, the program of the European disc (BLES00932, version 1.00) decrypted with your own RPCS3, as in the
  [README](../README.md#how-to-install). The tools check its SHA-256 and take no other.
- An internet connection the first time: CMake fetches glslang, SPIRV-Tools, SPIRV-Headers, SPIRV-Cross and FFmpeg's source.
- `make`, `xz` and `sha256sum`, for FFmpeg.

## The steps

```sh
export DEVKITPRO=/opt/devkitpro
python3 tools/lift_game.py /path/to/EBOOT.elf
./build.sh
```

1. `tools/lift_game.py` translates the game's program to C and C++ in `work/`: its PowerPC code (58 files), and its 12 SPU programs and 2
   SPU jobs, each checked by its fingerprint. It then puts in the port's own functions (`tools/*_patch.py`). About a minute with ten
   processes (`-j 10`). Run it again after a change to `src/game/ppu_native.cpp`'s list of functions, to a patch or to a lifter.
2. `build.sh` compiles all of it with the runtime, the renderer and the shader compilers, into `build/demonsouls_game.nro`.
   The first build is long, as the game's code is large; then only what changes is compiled again. A large file takes over
   1 GB of memory: use fewer jobs (`JOBS=4 ./build.sh`) if your computer has less than 16 GB.

The game's movies need FFmpeg's MPEG-2 decoder: CMake fetches FFmpeg 8.1.4's source, checks its SHA-256, and builds that decoder alone
(`third_party/ffmpeg/build.sh`, under a minute), under the LGPL. devkitPro's `switch-ffmpeg` package is under the GPL and is not used.
`-DDESNX_FFMPEG_ARCHIVE=<ffmpeg-8.1.4.tar.xz>` takes a copy you have; `-DDESNX_MOVIES=OFF` builds without it, and each movie then ends as
soon as it starts.

Copy `build/demonsouls_game.nro` to `sdmc:/switch/demons-souls/demons-souls.nro`.

`python3 tools/check_nro.py build/demonsouls_game.nro` checks the NRO's header, icon and exception entry.

## The packed NRO

The releases hold a packed NRO: 44 MB on the card instead of 152, for the same program. It needs two more things, the `zstd` program on
your computer and devkitPro's `switch-zstd` (`dkp-pacman -S switch-zstd`), then:

```sh
cmake --build build --target demonsouls_packed_nro
```

`build/demonsouls_packed.nro` is a small loader (`src/pack`) with the program inside, compressed with zstd after its calls and page
addresses are made easier to compress (`tools/pack_nro.py`). The build checks that what comes out is the plain NRO's program, byte for
byte. At the start, the loader unpacks the program into the heap, has the kernel map it as code, and starts it with hbloader's own list;
the log then has a line `program: from a packed NRO`. `-DDESNX_PACK_LEVEL=3` packs in a second instead of a minute, for a file a quarter
larger.

- Ryujinx refuses the mapping: give it the plain `demonsouls_game.nro`.
- If the loader cannot start the program, it says why on the screen, with a number: 2351-0001 no program inside, 0002 no heap or no
  process handle, 0003 too little memory (what the Album's homebrew menu gives), 0004 a damaged file, 0005 not the expected program,
  0006 no free address, 0007 mapping refused, 0008 permissions refused.
- `src/pack/test/test_nx_pack.c` runs the loader on a PC against a small kernel, with each of these failures but 0006.

## The profile

The releases are compiled with a profile (GCC's PGO): a first build counts what the game runs, and the second one is shaped by the
counts. The profile is made from the game, so it is not in this repository, and an NRO built without it is slower: 8 % fewer frames
a second in the port's own test, with no frame limit. To make yours:

1. A first build in a folder of its own (`BUILD_DIR=build-gen ./build.sh -DDESNX_PGO=gen`), and `DESNX_PGO_DUMP=300,60` in `settings.txt`: after
   300 seconds of play, then every 60, the counts are written to `sdmc:/switch/demons-souls/pgo/`.
2. Copy that folder to `pgo/` here, then build with `./build.sh -DDESNX_PGO=use`.

GCC finds a function in the profile by its file, its name and its line: a change that moves a function to another line loses its counts.

## Tests and tools

| | |
|---|---|
| `tools/check_repo.py` | no game data, keys or personal paths in what git holds. Run it before a commit |
| `tools/crash_symbolize.py` | names the functions of a crash report (`SD_LOG/demonsouls_crash.txt`), with the ELF of the same build |
| `tools/profile_report.py` | reads the profiler's files (`DESNX_PROFILE=1` in `settings.txt`, `SD_LOG/profile`) |
| `tools/summarize_log.py` | sums up a log |
| `tools/native_abi.py` | what the callers of a game function read after it, before writing it by hand |
| `tools/liste_fichiers_jeu.py` | makes the list of the game files' sizes and SHA-256 again, from your disc's folder |
| `tools/shaders/make.sh` | makes `assets/shader_list.txt` again |
| `src/platform/tests`, `third_party/ps3recomp/runtime/spu/tests` | tests that run on the computer; each says how to build it |

Some comments in the code name measurement scripts or runs (`tools/chemin.py`, `console/...`) that are not in this repository: they are
where a figure comes from.
