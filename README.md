<p align=center><img src="assets/icon.jpg" alt="" width=160></p>

<h1 align=center>demons-souls-nx</h1>

<p align=center><b>An unofficial, fan-made Nintendo Switch port of the PlayStation 3 version of Demon's Souls (2009).</b></p>

> [!IMPORTANT]
> demons-souls-nx is a free, non-commercial fan project. It is not affiliated with, endorsed by or supported by FromSoftware, Sony
> Interactive Entertainment, Bandai Namco or Nintendo. It contains no game files: it runs only with your own copy of the game. Please
> don't ask the game's publishers for help with it.

It's not an emulator. The PowerPC and SPU code of the game's program is statically recompiled to C and C++ with
[ps3recomp](https://github.com/sp00nznet/ps3recomp) and compiled for the Switch, and the game is drawn on deko3D, the Switch's native
graphics API.

demons-souls-nx is based on [DemonSoulsNX](https://github.com/hazevauks/DemonSoulsNX) by hazevauks, who started this Switch port, and on
[Soulbrandt](https://github.com/JonathanDC64/Soulbrandt) by JonathanDC64, the PC port of the game.

> [!NOTE]
> You need your own copy of the **European disc of Demon's Souls for PlayStation 3: BLES00932, version 1.00**. The American, Japanese and
> Asian discs do not work, and neither does the PlayStation 5 game.

> [!WARNING]
> **This is a pre-release: some graphical glitches may remain.** If you see one, please
> [open an issue](https://github.com/liartes/demons-souls-nx/issues) with screenshots and a description, so that it can be reproduced and
> fixed. [What to put in it](#something-is-wrong).

## What you need

- A Nintendo Switch with custom firmware ([Atmosphère](https://github.com/Atmosphere-NX/Atmosphere)) and
  [Sphaira](https://github.com/NaGaa95/sphaira), in a recent version: the game needs a Home menu icon (a forwarder) made by it, with 4 CPU cores.
- About 9 GB free on the SD card. FAT32 is enough: no file is over 700 MB.
- **Your own European disc, copied to your computer**: a folder with `PS3_GAME` in it, or a **decrypted** disc image (`.iso`).
  [RPCS3's guide](https://rpcs3.net/quickstart) says how to make one from your disc.
- [RPCS3](https://rpcs3.net) on your computer (Windows, Linux or macOS), to decrypt one file: the game's program.
- Only if you have an `.iso`: [Python 3](https://www.python.org/downloads/).

## How to install

It takes a few minutes, plus the time to copy 8.5 GB to the SD card.

**1. The port.** Download `demons-souls-nx-<version>.zip` from the [releases](https://github.com/liartes/demons-souls-nx/releases)
and extract it to the root of your SD card. The card now has `switch/demons-souls/demons-souls.nro`.

**2. The game's files.**

- *You have a folder with `PS3_GAME` in it:* there is nothing to extract, go to step 3.
- *You have an `.iso`:* download `extract_game.py` from the same page and put it in the same folder as your `.iso`.
  - Windows: double-click `extract_game.py`.
  - Linux and macOS: open a terminal in that folder and type `python3 extract_game.py`.

  It checks that the disc is the right one, then writes a folder `game` next to the `.iso`, with `PS3_GAME` in it.

**3. The game's program.** In RPCS3, choose **Utilities > Decrypt PS3 Binaries** and pick `PS3_GAME/USRDIR/EBOOT.BIN`. RPCS3 writes
`EBOOT.elf` in the same folder.

**4. Copy to the SD card.** In `switch/demons-souls`, make a folder `game`, and copy the whole `PS3_GAME` folder into it. Then copy
`EBOOT.elf` next to `demons-souls.nro`. Check that you have this:

```text
SD card
└── switch
    └── demons-souls
        ├── demons-souls.nro
        ├── LICENSES.txt
        ├── EBOOT.elf
        └── game
            └── PS3_GAME
                ├── PARAM.SFO
                └── USRDIR
                    └── ...
```

**5. The icon.** On the console, open Sphaira, select **Demon's Souls** in the homebrew list, press **X** and choose **Install Forwarder**
(Sphaira may first ask you to allow installations). Set **CPU Cores** to **4 (Advanced)**, leave the rest as it is, and choose
**Create Forwarder**.

> [!IMPORTANT]
> **The game needs an icon (forwarder) made with 4 CPU cores to run well.** Sphaira's default is 3: the game starts, but it runs slower.
> If you already made the icon with 3, delete it and make it again with 4.

**6. Play.** Start the game from its new Home menu icon, not from the homebrew menu. The first time only, it checks your game files (about
three minutes) and prepares the shaders (about one), behind a progress bar. Please do not turn the console off meanwhile.

If something is missing or misplaced, the game says what on the screen, and where it goes. It also warns you if its icon has only 3 cores.

The game adds these to its folder:

```text
settings.txt         your settings (optional)
gamedata/            your saves
shader_cache/        the prepared shaders
files_checked.txt    the game files found right
SD_LOG/              the log files
```

**Updating:** replace `demons-souls.nro` with the new one. Your game files, saves and settings stay where they are.

## Performance

The game was tested **in handheld mode**, on a first-model Switch and on a Switch Lite, with clocks that the system itself gives to handheld games:

| CPU | GPU | RAM |
|---|---|---|
| 1020 MHz | 460 MHz | 1600 MHz |

The port asks the system for them itself: no overclock is needed. The Home menu icon must give the
game 4 CPU cores ([step 5](#how-to-install)). The port aims at 30 frames a second, as on the PlayStation 3, and holds them
most of the time. Short drops remain, mostly when a new part of the level comes in, when many objects break at once, or when many enemies
are close together. An overclock of the RAM to 2400 MHz (for example with sys-clk-OC), which is your choice, makes them rarer.

One effect is off by default to get there: the camera's motion blur. [Settings](#settings) has it.

Docked mode has not been tested.

## Playing

- The game uses your console's language when the disc has it, else English. To choose it yourself, set `DES_LANGUAGE` in
  `settings.txt`: `en`, `fr`, `de`, `es`, `it`, `ja`, `zh-tw` or `ko`.
- The buttons are by position: B is ✕, A is ◯, Y is ▢, X is △; ZL and ZR are L2 and R2. The game's prompts show the Switch's buttons.
- Every controller plays the one player: the Joy-Cons and a Bluetooth controller can be used together.
- **There is no online play.** The game starts offline, without its connection messages.
- Your saves are the PlayStation 3's own, in `gamedata/`: copy this folder to keep them safe.

## Settings

Everything has its value in the game already: `settings.txt` is optional. The game writes one at its first start, next to
`demons-souls.nro`, with the settings you may want to change, all of them behind a `#`. Take the `#` off the start of a line to use it.

| Setting | What it does |
|---|---|
| `DES_LANGUAGE=fr` | the game's language, instead of the console's |
| `DES_SKIP_INTRO=1` | no logos at the start |
| `DES_SKIP_INTRO_MOVIE=1` | no opening movie |
| `DES_MOTION_BLUR=1` | the camera's motion blur, as on the PlayStation 3 |
| `DES_DOF=0` | no depth of field: less work for the GPU |
| `DES_CHR_NEAR=30` | the characters more than 30 metres away move 15 times a second instead of 30: less work for the CPU |
| `PAD_MAP=cross=circle,circle=cross` | A confirms and B cancels |
| `DES_GLYPHS=playstation` | the game's own button pictures |
| `DES_DEBRIS_KEEP=0` | every piece of a broken object stays: by default, in a very big explosion, the pieces past 64 fall through the ground and disappear |
| `DES_DEBRIS_FAR=0` | what breaks far from you leaves as many pieces as what breaks near you: by default, past 15 metres, a quarter of them |
| `DES_HIT_FX_KEEP=0` | every spark on a character that is hit many times at once, for example by a dragon's fire: by default, 4 of the same ones at a time |
| `DES_GOD=1` | easier: your health, magic and stamina no longer go down; a fall into the void still kills |
| `DES_ATK=2` | easier: the damage of your hits, times this number (0 to 1000) |
| `DES_SOULS=100000` | easier: at the start, the souls you hold are made up to this number |
| `DESNX_LOG=all` | every line in the log; without it, the warnings only |

The game saves by itself: before you use one of the three "easier" settings, copy `gamedata/` if you want to keep your game as it is.
A `settings.txt` written by an older version does not have the newer settings: add the line yourself.

## Known issues

- **The frame rate can drop for a moment where many breakable objects and many characters are together.** For example, on the bridge of
  the Boletarian Palace, the first time that the dragon flies over it.

## Something is wrong?

- **A message at the start** says what is missing, misplaced or wrong, and what to do: follow it first. It covers the game's folder, the
  disc's version, `EBOOT.elf`, damaged files and the number of CPU cores.
- **It is slow all the time, or it says that it has only 3 CPU cores:** delete the Home menu icon and make it again with 4 CPU cores
  ([step 5](#how-to-install)). Your saves are not in the icon: they stay on the SD card.
- **"The game was started as an applet":** start the game from its Home menu icon, not from the homebrew menu.
- **"... game files are not the same as on the disc":** copy the files it names to the SD card again. If the message comes back, extract
  them again from your disc, or test the SD card. Each file is checked until it is right, then no more; to check them all again, delete
  `files_checked.txt`, next to `demons-souls.nro`.

For anything else, a graphical glitch included, [open an issue](https://github.com/liartes/demons-souls-nx/issues), one for each problem,
with:

- **screenshots** (the Switch's Capture button), or a short video if it flickers or moves;
- **where it is**: the level, and the place in it;
- **how to see it again**: what you were doing, and if it happens each time;
- your demons-souls-nx version and build (the log's first line), your console's model, and if it was handheld or docked;
- the log, from `switch/demons-souls/SD_LOG/` on the SD card: `demonsouls_log.txt`, or `demonsouls_log_previous.txt` if you started the game again since;
- if the game closed: `demonsouls_crash.txt`, or `demonsouls_fatal.txt`, whichever is there.

If you can make it happen again, do it with `DESNX_LOG=all` in `settings.txt`: the log then says much more.

Please never attach game files.

## Building it

[docs/build.md](docs/build.md) has the steps, on Linux. You need your own copy of the game: nothing from it, nor the code made from it, is
in this repository.

```text
src/          the port's own code: the Switch layer, the deko3D renderer, the game's functions written by hand
third_party/  ps3recomp, Soulbrandt, uam and rpmalloc, with this port's changes
tools/        extraction, recompilation and checks
assets/       the icon, the settings file and the shader list
docs/         technical notes
```

## I want to port a PS3 game to Switch, can this project help?

Yes, as a base to take parts from and as a method. It is not a tool that takes any game: the build accepts the European Demon's Souls only
(`tools/lift_game.py` checks the program's SHA-256), and nobody has tried these parts with another game yet.

| What | Where | For another game |
|---|---|---|
| The recompiler and the PlayStation 3 runtime | `third_party/ps3recomp` | Made for any game. Start with its [porting guide](third_party/ps3recomp/docs/GAME_PORTING_GUIDE.md) and its project template. This copy has the changes for the Switch |
| The Switch layer: the game's 4 GB of memory, files, threads, pacing, logs, crash reports, profiler | `src/platform`, `src/hos` | Mostly reusable. The `nx_des_*` files, the start's checks and the file list are for this game |
| The deko3D renderer, with shaders compiled on the console | `src/gpu`, `third_party/uam` ([docs/deko3d.md](docs/deko3d.md)) | Mostly reusable: it is a backend of ps3recomp's GPU layer. The shader list has to be made again |
| The passes that make the translated code lighter | `tools/ppu_flow.py`, `ppu_locals.py`, `spu_dead.py`, `spu_const.py` | They read ps3recomp's output, not this game's logic. Check their assumptions on your game: each one starts by saying what they are |
| The functions written by hand | `src/game`, `third_party/ps3recomp/runtime/spu/*_hook.c` | For this game only. What you can keep is the way each one is compared with the original (`DESNX_NATIVE_CHECK=1`) |

What to know before you start:

- **[PROJECT-LOG.md](PROJECT-LOG.md) says how this port was made**, what each optimisation gave in CPU, GPU and RAM, and what did not work. Its
  [critical path](PROJECT-LOG.md#the-critical-path-of-a-port) gives the order in which we would do it again.
- **Expect the CPU to be the wall.** The PlayStation 3 spreads its work over two PowerPC threads and six SPUs. The Switch has three cores for it, and a
  part of a fourth, at 1020 MHz. The first versions of this port needed twice what those offer for 30 frames a second.
- **A PC port of your game is a big head start.** This one stands on [Soulbrandt](https://github.com/JonathanDC64/Soulbrandt), which had already found
  the game's functions and corrected what recompilation breaks.
- Some of our measurement scripts are not in the repository, the one that finds the critical path in a trace among them.
- You need your own copy of the game. Never publish its files, nor the code translated from it.
- The port's own code is under the MIT license. The parts in `third_party` keep theirs: see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Credits

- [DemonSoulsNX](https://github.com/hazevauks/DemonSoulsNX) by hazevauks: the port demons-souls-nx is based on, with the first deko3D
  renderer and Horizon layer.
- [Soulbrandt](https://github.com/JonathanDC64/Soulbrandt) by JonathanDC64: the PC port, whose corrections of the game are used here.
- [ps3recomp](https://github.com/sp00nznet/ps3recomp) by sp00nznet and its contributors, in
  [JonathanDC64's version](https://github.com/JonathanDC64/ps3recomp): the recompiler and the PlayStation 3 runtime.
- [uam](https://github.com/devkitPro/uam) by fincs, with SwitchWakerHD's and banjo-nx's corrections, and
  [Mesa](https://mesa3d.org): the shader compiler that runs on the console.
- [deko3D](https://github.com/devkitPro/deko3d) by fincs, [libnx](https://github.com/switchbrew/libnx) and devkitPro.
- glslang, SPIRV-Tools and SPIRV-Cross by Khronos and their contributors, SDL2, mbedTLS and rpmalloc.
- [ds2-nx](https://github.com/liartes/ds2-nx): the start's screens and the method of its shader list.

[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) has the whole list: what comes from where, and under which license.

## License

MIT ([LICENSE](LICENSE)), except for the parts that keep their own license ([THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).

Demon's Souls is a trademark of its owners. The game's name is used here only to say what this port is for.
