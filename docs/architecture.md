# How the port is put together

Demon's Souls has no source code. [ps3recomp](https://github.com/sp00nznet/ps3recomp) translates the game's own program, instruction by
instruction, to C and C++, and gives it the PlayStation 3's system libraries, written again.
[Soulbrandt](https://github.com/JonathanDC64/Soulbrandt) makes a PC game of it, with the corrections this game needs.
demons-souls-nx takes the same code to the Switch, with a layer for its system and a renderer on deko3D.

```text
your disc ── tools/extract_game.py ──> game/                            copied to the SD card
                                         │ EBOOT.BIN
                        your RPCS3 ──> EBOOT.elf ─────────────────────> copied to the SD card
                                         │ tools/lift_game.py
                                       work/   the game's code in C and C++
                                         │ devkitA64, with src/ and third_party/
                                       demonsouls_game.nro
```

## The parts

| Part | Where | On the Switch |
|---|---|---|
| The game's PowerPC code | `work/recomp`, made from your `EBOOT.elf` | compiled by devkitA64. The functions that cost most are written again by hand in `src/game`, and each can be compared with the translated one (`DESNX_NATIVE_CHECK=1`) |
| The game's SPU programs: sound, animation, particles, culling, decompression | `work/spu` | they run on ordinary threads. The hot parts are written again in `third_party/ps3recomp/runtime/spu/*_hook.c` |
| The PlayStation 3's libraries | `third_party/ps3recomp/libs`, `runtime` | the same code as on a PC, with what Horizon lacks in `src/hos` |
| The PlayStation 3's GPU | `third_party/ps3recomp/libs/video` | it reads the game's commands; `src/gpu` draws them with deko3D ([deko3d.md](deko3d.md)) |
| The corrections of the game | `third_party/soulbrandt/port` | kept, without the PC launcher and its windows |
| The console: memory, files, threads, clocks, logs, screens | `src/platform` | the port's own |

## Memory

The game uses 32-bit addresses in one space of 4 GB. The port keeps a free window of 4 GB, on a 4 GB boundary, and maps heap memory where
the game's memory is (`src/platform/nx_guest.c`, by `svcMapProcessCodeMemory` on the process's own handle). A fault anywhere else in the
window maps a piece there (`nx_guest_fault.s`). The game's numbers are big-endian: each read and write of the translated code swaps the
bytes.

## Threads

The PlayStation 3 has two PowerPC threads and six SPUs; the Switch gives a game three cores, and a part of a fourth. The game's threads
and its SPU programs share them. What counts is the chain of threads that make an image one after the other: they have the first
priorities (`nx_place.c`), and some of the game's hand-overs from a thread to another are made in the same thread
(`tools/thread_patch.py`, `nx_des_threads.c`), as each one costs a wait for a core.

## Images

The game's clock runs on every second refresh of the screen (30 images a second), and its step is a whole number of refreshes
(`nx_display.c`). The images are kept a little ahead of their turn on the screen, which hides a late one.

## Shaders

The game's shaders are translated and compiled on the console, from your own files: at the first start for those of
`assets/shader_list.txt`, then in the background when a new one comes ([deko3d.md](deko3d.md)).

## The game's files

The first start compares the 12,568 files of the disc with a list of sizes and SHA-256 (`nx_game_files.c`). The disc has 26 encrypted
files (`.sdat`), each beside the same file in clear: the port opens the second, so it needs no key, and has none.
