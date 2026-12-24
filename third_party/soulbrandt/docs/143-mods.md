# 143. Mods

Players can put mods in a folder and turn each one on or off in the Mods window. The game then reads a mod's files in
place of its own. Nothing is copied into the game's files, so turning a mod off gives the game back as it was.

**The Mods window** opens from the menu bar (F1, or the pad's menu buttons), beside Settings and Trophies, and from
the start screen's Mods button. It is made for players who have never used a mod, top to bottom:

- **A summary:** how many mods are on, "Restart the game to use your changes" when the list differs from what this
  session runs with, and "Playing offline" when a gameplay mod is on (in seamless co-op: that the party should have
  the same mods).
- **Restart now,** while the list differs from what this session runs with (section 2b): the game starts again with
  the mods as the list has them.
- **Two buttons:** Open the mods folder, and Refresh the list (after you add, remove or rename a mod's folder).
- **Your mods:** one card per mod, in their order, with arrows to move it, a big check box, its name, a sentence on
  what it changes ("Changes how the game looks or sounds", or "Changes how the game plays. You play offline while
  it's on.") and On or Off.
  - Pressing a card (Cross, Enter or a click) turns it on or off.
  - Its arrows, the shoulder buttons (L1 and R1) or Page Up and Page Down move it up or down. The higher mod wins
    when two change the same file.
  - A card that is on is green, and one that differs from this session says "after a restart".
  - When a mod higher in the list replaces some of this one's files, the card says so: "Move this mod up to use its
    own."
- **Needs attention:** the folders the game can't use as they are (below), each saying what is wrong and what to do.
- **Good to know:** a few lines on saves, online play, the order and big texture mods.

Everything is in one list, so Up and Down reach it all with a pad.

## 1. The mods folder

- **Where:** `mods` in the data folder, beside `settings.ini`. In a portable install that is `data\mods` beside the
  program. Mods > Open the mods folder creates it and opens it.
- **One folder per mod.** The folder's name is the mod's name in the list.
- **What goes in a mod's folder:** the game's folders it changes (`menu`, `param`, `parts`...), laid out as on the
  disc below `PS3_GAME\USRDIR`. A mod's folder can also hold:
  - a `USRDIR` or `PS3_GAME\USRDIR` (as many PS3 and RPCS3 mods ship);
  - one wrapper folder, as archives often unpack (`My Mod\My Mod v1.2\menu\...`).

  The game looks up to five folders deep for a `USRDIR`, else for the shallowest folder that holds one of the game's
  folders. Folders whose names start with `Original`, `Backup`, `Vanilla`, `Uninstall` or `Unmodded` are passed over:
  mods ship the game's own files in them to undo the mod. Two candidates at the same depth (two versions of the mod)
  is a problem, and the card names both.
- **Left out:** the mod's notes and pictures, wherever they are (`.txt`, `.md`, `.pdf`, `.jpg`...; the game has no
  file of those kinds), and what file managers leave (`desktop.ini`, `Thumbs.db`, `.DS_Store`, `__MACOSX`).
- **Loose files.** Some mods ship their files without the game's folders: a lone `c0000.anibnd.dcx`, a
  `mapstudio\m01_00_00_00.msb`, drawparam files in a wrapper folder. The game's own files (in the game folder the
  game reads) say where each one goes: the file's name, and the folders it is in when two of the game's files share
  the name. The card is then listed under Needs attention with **Fix it**; pressing it moves the files inside the
  mod's folder and removes the folders left empty, and the mod moves up to Your mods. A file the game doesn't have,
  or one that could go in more than one place (a font each language has, with no folder to tell which), stops this,
  and the card names the file.
- **Needs attention.** A folder the game can't use as it is goes in its own part of the list, below the mods that
  can be turned on. Its card says what is wrong and what to do, and on the right:

  | The card says | Why | What to do |
  |---|---|---|
  | Fix it | Loose files, and the game's own files show where each goes | Press it |
  | No game files | None of the game's folders, and its files can't be put in place (the card names the file) | Lay its files out as its notes say, as below `PS3_GAME\USRDIR` |
  | Two versions | The game's folders in two places: usually two versions or options in one download | Keep one; move the other into a folder of its own, where it becomes a mod of its own |
  | Fix it (changes the program) | A changed program (`EBOOT.BIN`), or an xdelta or bsdiff of it, that setup hasn't read yet (section 4g) | Press it: setup keeps what it changes as a patch file, in a few seconds |
  | Changed program file | Setup read the mod's changed program and couldn't use it; the card gives setup's reason (section 4g) | A version of the mod without it may work |
  | Locked files | Files locked as on the PS3 (an `NPD` `.sdat` or `.edat`). Setup unlocks the game's own files, not a mod's. An unchanged copy of one of the game's files in that folder is fine: the runtime reads the game's file in its place | A copy of the mod with the files unlocked, if there is one |
  | Empty | Its folders hold no files | |
  | Too many files | More than 200,000 | Check it is one mod |
  | Rename its folder | A `\|` in the name of its folder, or of a folder or file in it that the game reads (a root subfolder, a patch's or a plugin's path): the list of mods that are on uses `\|` between names. Linux and Mac only; Windows names can't have one | Rename it without the `\|`, then refresh the list |

## 2. On, off and the order

- **New mods are off,** at the bottom of the list. Turning one on, or moving it, takes effect the next time the game
  starts. A card that differs from this session says "after a restart" until then, and the summary says to restart
  (also when only the order changed), with **Restart now** (section 2b).
- **The order file:** `mods\load_order.txt` holds the order and which mods are on (section 2a). The Mods window writes
  it at every change; the game reads it at start. A mod manager may give a profile in me3's format in its place
  (section 2c).
- **The order:** the file's, then the folders it doesn't name, A to Z. When two mods that are on have the same file,
  the higher one gives it. Param files, text and equipment pieces are the exception: they are merged (section 4d).
- **Same files:** when mods that are on share files, the card of each mod that loses some says which mod is higher in
  the list and wins for those (`mods::overlaps`).
- **Refresh the list** reads the folder again after you add, remove or rename a mod.
- **From before the order file:** `DES_MODS` in `settings.ini` named the mods that were on. At the first start with a
  mods folder and no order file, those mods go into a new order file (on, the folders A to Z as before), and
  `DES_MODS` is emptied. A `DES_MODS` in the environment still sets the mods for a test run (section 6).

## 2a. For mod managers: the mods folder is the contract

A mod manager (issue #404) installs, updates, removes, orders and turns mods on or off by changing the mods folder
alone. The game never writes anywhere else for mods, and never changes a mod's files, except when the player presses
**Fix it** on a mod with loose files.

- **Where:** `<data folder>\mods`, where `<data folder>` holds `settings.ini`: the one data folder (docs/164),
  `%LOCALAPPDATA%\Soulbrandt` on Windows, `$XDG_DATA_HOME/Soulbrandt` (else `~/.local/share/Soulbrandt`) on Linux
  and `~/Library/Application Support/Soulbrandt` on a Mac;
  an earlier version's settings folder when it holds anything (`%APPDATA%\DemonsSoulsRecomp\DemonsSouls`, on Linux
  `$XDG_DATA_HOME/DemonsSoulsRecomp/DemonsSouls`); and `data` beside the program in a portable install.
  `DES_MODS_DIR` points the game elsewhere.
- **A mod:** one folder, its name the mod's name. Inside, the game's folders as below the disc's `PS3_GAME\USRDIR`
  (section 1 lists what else is found). Installing is unpacking into a new folder; updating is replacing that
  folder; rolling back is putting the old folder back.
- **The order file,** `mods\load_order.txt`, UTF-8 (a byte order mark is allowed), one line per mod, the first one
  first:

  ```
  # The mods, the first one first. When two mods that are on change the same file, the higher one wins.
  on HD Textures
  off Old Fonts
  on Rebalanced Weapons
  ```

  - Each line is `on` or `off` (any case), spaces or a tab, then the folder's name exactly as on disk. Spaces inside
    the name are kept; spaces at the end of a line are not.
  - Lines starting with `#`, blank lines and lines that start with any other word are passed over.
  - A name with no folder is passed over (and dropped the next time the game writes the file). A name listed twice
    counts once, at its first line.
  - Folders the file doesn't name come after, A to Z, off.
  - The game writes the file whole, through `load_order.txt.new` renamed over it, with three `#` lines at the top.
    It keeps only `on` and `off` lines, so a manager's own comments or extra lines don't survive the Mods window.
- **When:** the game reads the file at start, so change it while the game is closed. The Mods window writes it at
  every change.
- **Online play** is decided from the files, not from anything a mod says about itself (section 3). A mod that changes
  how the game plays keeps the session offline, whatever the manager or the mod's own notes say.
- **Not read:** a manager's manifest or any other file in the mods folder (other than mod folders, the order file
  and a mod profile, section 2c).

## 2b. Restart now

While the list differs from what this session runs with, **Restart now** shows with the summary's note: the game
closes and starts again by itself, with the mods as the list has them (and any setting that waits for a restart). It
is the same restart as Settings' (`menu_pages.cpp`'s `restart_now`), so a second press can't start two games.

- **In the game:** it asks first ("Restart the game now?", Restart now or Later, Later chosen first), as Settings does
  when the menu closes with a restart-only setting changed. The new game skips the start screen.
- **On the start screen:** nothing has been played yet, so it restarts at once, and the start screen comes back.
- **Closing the F1 menu** with the list changed (and not restarted) asks the same question, as for a restart-only
  setting: one question names both when a setting waits too ("Your mod changes and Renderer take effect after a
  restart."). Later keeps it for the next start, and the menu asks again only when what waits changes.
- **In seamless co-op:** it always asks, and says what happens: a host's friends go back to their own worlds and the
  invite code changes; a guest's game leaves the host's world, then joins it again. When the mods on at the next start
  are another set than this session's (order alone doesn't count), co-op's mods warning comes first, as at Host or
  Join (Back: no restart), and the new game is told what was accepted (`DES_SEAMLESS_MODS_OK`), not the old set; with
  every mod off, nothing is. A restart for a setting does the same (`coop_window.hpp`'s `before_restart`).
- **Where it is:** DeS UI shows it under the note in the summary box; Right moves the focus from the list to it (Up
  and Down then reach the two buttons under it), and Left or Back goes back to the list. While it shows, the prompts
  under the page say so ("→ Restart now", the pad's or the keyboard's Right) while the list has the focus. Alpha UI
  shows it first among the buttons at the top of the list.
- **Not shown** when the mods were set when the game started (`DES_MODS` from the environment or pinned in
  `settings.ini`), or come from a mod profile (section 2c), as nothing can be changed then.

## 2c. A mod profile in me3's format

Mod managers for the later PC games of this series write a mod profile for me3, their mod loader: a small TOML file
that lists the mods (packages) and their order. Soulbrandt reads the same format, so a manager can give it a profile
in place of `load_order.txt`.

- **Where:** `mods\soulbrandt.me3`, or the file `DES_MODS_PROFILE` names. When it is there and can be used, it decides
  which mods are on and their order; `load_order.txt` is not read (and not changed).
- **The format,** me3's `v1` profile:

  ```toml
  profileVersion = "v1"

  [[supports]]
  game = "demonssouls"

  [[packages]]
  id = "armour"
  path = 'Armour'      # relative to the profile's folder, or a full path

  [[packages]]
  id = "textures"
  path = 'D:\Mods\Textures'
  load_after = [{ id = "armour", optional = true }]

  [[packages]]
  path = 'Old Fonts'
  enabled = false

  [[natives]]
  path = 'plugins\something.dll'
  ```

  - **The order is me3's** (the same steps as its code): packages load in the file's order, moved by `load_after` and
    `load_before`. Each of those names an `id`, with `optional = true` when the other may be missing. A package that
    is off still takes part in the order, as in me3. Where two packages have the same file, the one that loads
    **later** gives it, as in me3. The Mods window lists them the other way round, the one that gives a file first, as
    it does for the order file.
  - A package without an `id` is named by its full path, as in me3, so another package's `load_after` names it by that
    path. `enabled = false` keeps it off.
  - A package may be a folder of the mods folder, or any folder elsewhere. The Mods window shows a folder of the mods
    folder by its own name, and a folder elsewhere by its `id` (or its folder's name when it has none). Two mods with
    the same name are told apart with "(2)", "(3)".
  - A package whose folder isn't there is passed over before the order is worked out, as in me3. The log names it.
  - The mods folder's folders the profile doesn't name come after, off.
  - me3's other spellings work too: `[[package]]` for `[[packages]]`, `[[native]]` for `[[natives]]`, and `source` for
    a package's `path`.
- **Read once, at the start.** A profile written or changed while the game runs is used from the next start.
- **Natives** are native plugins (section 8): they load when the player has allowed the file. Keys me3 has for its
  own games (`savefile`, `start_online`, `disable_arxan`, `mem_patch`, `debug_properties` and others) are named in the
  log and passed over.
- **When it isn't used:**
  - the profile can't be read: it isn't UTF-8, or it isn't TOML (a key given twice, an escape that isn't one, ...);
  - it has another `profileVersion`, or lists only other games under `[[supports]]`;
  - a package has no `path`;
  - a package must load after or before one that isn't in the profile or whose folder isn't there (not optional);
  - `load_after` and `load_before` go round in a circle.

  The log says why, and the order file is used as before.
- **The Mods window** shows the mods as the profile has them, and can't change them: the note says they come from the
  profile and to change the profile (or remove it) instead. **Restart now** isn't shown.
- **`DES_MODS` or `PS3_VFS_MODS`** given for a test run (section 6) still win over a profile. With `DES_MODS`, the Mods
  window lists the mods in the order file's order.
- **`DES_MODS_PROFILE` naming no file:** the log says so, and the mods folder's `soulbrandt.me3` is used if there is one.
- **Online play** is decided from the files, as for any mod (section 3).
- The reader takes the TOML a profile needs: comments, bare, quoted and dotted keys, basic and literal strings,
  booleans, integers, arrays (over several lines too), inline tables, `[table]` and `[[array of tables]]` (with dotted
  names too). Not multi-line strings, floats or dates (me3's profile has none).

## 3. Mods and online play

A mod that changes how the game plays keeps the whole session offline, so that players with and without such mods
never meet. Mods that only change how the game looks or sounds keep online play.

Seamless co-op is not held off by mods: its games talk only to the friends' games, never to the server, so any mod
plays (settings.cpp's `apply_seamless`; Host and Join warn first, docs/146). The Mods screens say so: a gameplay
mod's line reads "Online play is off while it's on (seamless co-op still works)", and in co-op the summary asks for
the same mods in the party in place of "Playing offline".

**Look only** (the rest is gameplay):

| Files | Why |
|---|---|
| Textures anywhere (`.tpf`, `.tpf.dcx`, `.dds`, `.png`) | pictures only |
| `facegen`, `font`, `item`, `menu`, `movie`, `msg`, `mtd`, `parts`, `remo`, `sfx`, `shader`, `sound` | faces, fonts, item and equipment models, menus, movies, text, materials, effects, cutscenes, sound |
| `param/drawparam/` | lighting, fog and depth of field |
| `map/` models (`.flver`) | how the maps look |

**Gameplay:** the game's parameters (`param/gameparam`...), the maps' layouts (`map/mapstudio`), collision and
navigation, characters (`chr`, except textures), objects (`obj`), scripts (`script`), and any file the list does not
know, including loose files beside the game's folders.

**Files the game never opens don't count.** The game gets a mod's file only when it opens that path, so a file at a
path it never opens changes nothing, whatever it holds. Mods often ship such a file: a copy of the game's own file,
kept to undo the mod (`backup/facegen/facegen.fgbnd` inside a face texture mod). No folder names are listed; the
game's own files decide (`game_opens` in `mods.cpp`):
- A file in a folder at the top that the game doesn't have (`backup/...`, `Untouched/...`) is never opened.
- With the game's folder known (it always is in the game), so is a file at a path the game doesn't have whose name
  ends in a way none of the game's files does (`gameparamna.parambnd.dcx.bak`).
- A new file in one of the game's folders, named as the game's files are (`param/gameparam/x.parambnd`), still
  counts: the game might open it.
- Files beside the game's folders still count as gameplay, as above.

Such files don't make a mod a gameplay mod and aren't counted in its files. The Mods window names the first few
("The game never opens one of its files (...), so it changes nothing. Most likely it's a copy of the game's own
files, kept to undo the mod."), and the log has a `[mods]` line for each mod that has them. A mod with no other files
can't be turned on ("No game files").

**Loose files with a copy.** When two of a loose mod's files would go to the same place, the message names both and
says the likely reason: one is a copy of the game's own file, to move out of the mod's folder.

**What happens when a gameplay mod is on:**
- Online stays off for the session, whatever Settings > Network says, and the runtime's network is locked off (also
  for network settings given in the environment). Not in seamless co-op (above).
- If Online is on in the settings, a notice says so at start: "Playing offline: gameplay mods are on", with the mods'
  names and how to play online again.
- Settings > Network > Online says why in its help, and This session > Network reads "Off: gameplay mods are on".
- The Mods window's summary says "Playing offline", with the mods' names, and that seamless co-op still works; in
  co-op, that everyone in the party should have the same mods.

**What this protects, and what it doesn't.** The check keeps honest players apart. It does not stop someone who edits
the game's own files in place, or changes the program. That is the server's job: reports, bans and server-side checks.

**Planned:**
- A check at start of the gameplay folders against the disc's known checksums, to catch files changed in place.
- A separate online world for modded players on the project's server (rule "c"), so modded players can still play
  together.

## 4. Which mods work

- **Mods for the PS3 game or for RPCS3 that replace the game's files** work as they are: textures, fonts, text, models,
  parameters.
- **Mods that change the game's program:** RPCS3 patches (`patch.yml`) work when they change only the program's data
  (section 4c). A changed `EBOOT.BIN`, or an xdelta or bsdiff of it, becomes such a patch file when **Fix it** is
  pressed (section 4g).
- **Script mods** (`.luabnd.dcx.sdat` and the talk scripts): a plain script file works. A published mod's
  replacement for the tutorial's script loaded and the level ran as usual. A script locked again for the PS3
  can't be read (section 1).
- **Bigger mods** get more memory than a PS3 has. With any mod on, the game starts with:
  - **Up to 512 MB of video memory**, twice a PS3's, so the game's heap for textures and models is 504 MB instead
    of 248. The PC pays RAM only for what the mods fill: the runtime commits the first 256 MB up front, as on a PS3,
    and the rest as the game uses it. `DES_VRAM_MB` goes up to 1 GB, the most video memory can be. The game's
    graphics code keeps 29 bits of an offset in two commands (a fragment program's and the index array's), and
    setup lifts it keeping 30 (`scripts/build_spu.py`'s LIFT_PATCHES), so data past 512 MB draws as it should.
  - **A memory window over four times a PS3's,** 511 MB in place of 256 where the game's heaps come from, and a
    second range of 608 MB for a block that doesn't fit there. Nine of them are
    bigger with mods: the main heap (86 to 256 MB), the graphics system's (13 to 64), Havok's (20 to 64), effects
    (9 to 32), sound (4 to 32), Lua (2.4 to 12), menus (2 to 8), TEMP (1 to 4) and the debug heap (2 to 8), which a
    large overhaul's new region needs. That is room for heavier models, areas, effects and sounds.
  - **A bigger file loader heap.** The game loads each file whole into a 12.25 MB heap, so a texture file bigger
    than that never finishes loading (the loading screen stays up). With mods it is 64 MB, or the mods' largest file
    plus 8 MB, up to 608 MB (the window's second range).
  - **Twice the sound engine's limits** (800 cues, 60 bank sets and 800 emitters at once), and **sound for 46 kinds
    of character at once** in place of 16. In the game a 17th kind of character in an area has no sound effects, and
    a mod that adds enemies reaches that soon (1-3 has 11 with no mods). The port adds 30 slots past the game's 16,
    used only when those are full; the log names each bank that takes one. The game loads sound for character IDs up
    to 8999 only; with mods, a character from 9000 to 9999 gets its bank too when a mod gives the file
    (`sound/ds_se_cNNNN`, the log names it).
  - **128 kinds of character loaded at once** in place of 64 (a kind is one model: its files, textures and
    animations). In the game a 65th kind in an area isn't made, the game reports an error, and the area can stay on
    its loading screen (a test that fills the table does). The port adds 64
    slots past the game's 64, used only when those are full (the log says when a kind takes one); what bounds the
    count after that is the heaps above, which the kinds' files go in. Only with the heaps at these sizes
    (`DES_MODS_HEAPS=0` keeps the game's 64).
  - **1,024 point lights at once** in place of 512. In the game a 513th light in an area isn't made, so it doesn't
    light anything. The port makes the lights past 512 in a second table of 512 beside the game's, built and read by
    the game's own code, used only when the game's is full (the log names the first lights that take one, and the
    session's summary how many were there at most). Only with the heaps at these sizes (`DES_MODS_HEAPS=0` keeps the
    game's 512).

  A texture mod with every map texture at twice the disc's size loads and draws in every world. A single file that
  needs more than about 600 MB unpacked still can't load; the log names it. Without mods, the game has a PS3's sizes.

- **What the Mods screens check in a mod.** Two things in a mod that the game can't take are named on its card (in
  the list, and in full below it when it's selected) and in the log. The mod can still be turned on.
  - **An old NPC param.** A param archive (`param/gameparam/*.parambnd`, `*.parambnd.dcx`) whose `NpcParam.param`
    is version 2 or less: the 16 bits at 0x08 of the param. The disc's is 3, and on the PS3 the game stops when it
    loads an older one. Here it goes on, but it reads the NPCs' values with a layout they weren't written for. Save
    the archive with a tool that keeps the disc's version.
  - **A load list line too long.** Each line of a `.arealoadlist` names a file the game loads with the area
    (`map:/MapStudio/m02_00_00_00.msb`). The game builds each one in a buffer of 64 wide characters, so a line can
    be 63 characters at most; the disc's longest is 36. They are counted in characters, not bytes. A mod's other
    files have the disc's names (the game makes each name from a number, and never lists a folder), so a load list
    is the one place a mod names a file the game builds a path for.
  - **Map layouts** (`.msb`) have no such limit: the game reads the parts, regions, events and models from the file
    as they are, however many there are (the disc's largest map has 1,887 parts). A bigger layout needs only memory
    (above).
- **When a mod reaches a limit,** the player is told, the first time each limit is reached in a session: a toast
  over the game ("A mod reached one of the game's limits"), and the same line on the Mods screens until the game
  restarts, and in a problem report. It says which limit (a full heap, 1,024 point lights, 128 character types, the
  sound banks, a file too big for the file loader), what the game does then (the light isn't drawn, the character
  isn't made, the game may stop), and the mod with the largest share of the area: the most bytes of the files the
  mods served since the area began, plus those from before the first area (menus, the start), which stay
  loaded (or the file's own mod, for a file too big). Without mods there are no toasts;
  the log's `[limits]` lines are always there.
- **The memory meter.** With mods on, the Mods screens' summary shows "Memory in this area": the four limits this
  area came closest to, each as a bar with its share (the most use since the area began), and the most of the rest.
  It measures the heaps a mod can fill (main, physics, graphics, effects, sound, scripts, menus, scratch), the file
  loader's heap, video memory and the point lights. An area is a world: it begins when the game opens another
  world's map files. A problem report lists every one of them. Modders can watch it to see a limit coming before a
  player reaches it.
- **Frame rate follows the draw count.** The game prepares every draw on one CPU thread, so a map's frame rate depends
  more on how many draws a frame has than on its textures or vertices. The disc's Boletaria (1-1) has about 800 draws
  a frame: 476 for the scene and 304 for the shadow map. An overhaul's 1-1 with 2,300 scene draws ran at 135 fps where
  the disc's runs near 300 (on a fast desktop CPU). Its draw params (`param/drawparam/`) also made the shadow map draw
  almost all of them again (2,331 draws), which took it to 110 fps. Each scene draw costs that thread about 2 µs, a
  shadow draw about 1 µs. The GPU isn't the limit there: a lower render scale gave the same frame rate. To see a map's
  count, set the environment variable `RSX_TITLE_STATS=1` before starting the game: the window's title (in a window,
  not full screen) shows the frame rate and the draws.

## 4a. Music in an open format

The game's music is ATRAC3plus, in banks (`sound/<bank>.mowb`, one track per entry from 1 up). A mod can put a track
there in an open format, with no converting:

- **The file:** `sound/<bank>/<entry>.wav` in the mod's game-file folder, beside where the bank would be. For
  example, `sound/ds_bgm_m01/1.wav` plays in place of the bank `ds_bgm_m01`'s first track. A file can be named by
  the track's cue instead, as voice lines are (section 4f): `sound/ds_bgm_m01/m010000000.wav`, or
  `sound/<bank>/v111400100.wav` for a voice line; the cue is looked up in the bank's `.mosb`.
- **Formats:** WAV (16-bit, 24-bit or 32-bit PCM, or 32-bit float; 8 to 384 kHz; mono to 8 channels, the first two
  played), FLAC, Ogg Vorbis and Opus. FLAC, Ogg and Opus play through FFmpeg's readers, `avformat-62.dll` and
  `swresample-6.dll` beside the game (`libavformat.so.62` and `libswresample.so.6` on Linux,
  `libavformat.62.dylib` and `libswresample.6.dylib` in the Mac app's `Contents/Frameworks`). Every download
  carries them, the Mac's too.
- **A file that can't play** (another kind of WAV, such as 8-bit or ADPCM; FLAC, Ogg or Opus without FFmpeg's
  readers) gets no stand-in: the game's own track plays, and the log says why.
- **The loop:** `sound/<bank>/<entry>.loop` or `<cue>.loop` (any case, also on Linux and Mac), one line: `none`, or `<start> <end>` in the
  file's own samples, the end included. Without one, the track loops whole if the game's track looped.
- **The rate:** the file is resampled to the track's (48 kHz for the game's music). A file whose sound changes part
  way (a chained Ogg) is resampled anew for each part.

At each start, every bank with such a file is written again, with a stand-in for each track: the game's own track
header with the new length and loop, and the file's name. The bank is the first mod's that has it, else the game
update's (the Japanese and Asian discs' 1.04), else the disc's; it keeps the disc's layout (each file at a 16-byte
boundary). The game plays the stand-in as its own track; the runtime (ps3recomp `cellAtrac.c`, `atrac_host.c`) reads
the file in its place. The log has a `[mods] music:` line for each track, and one for each file it can't use, with
the reason.

- **Where:** `<data folder>\mod_sound\files-<process id>`, read ahead of the mods. Each running game has its own
  folder, so two games started from one data folder (a local co-op test) don't write over each other's banks. At
  each start the folders of games no longer running are removed, and with mods or their music off, this game's too:
  only the banks and the `.part` files they are written through, never anything else.
- **`DES_MODS_MUSIC_DIR`:** a folder of its own. It is used when it is empty or was made by the port before (it holds
  `mod_sound.txt`); a folder with other files in it isn't used at all, and the game's tracks play.

## 4f. Voices in an open format

The game's voice lines are in the same banks as its music (`sound/ds_bgm_m01.mowb` to `ds_bgm_m06.mowb`, a few in
`ds_bgm_m08` and `ds_bgm_other`): about 1,350 lines, almost all mono ATRAC3plus at 48 kHz, most of them 1 to 10
seconds. The Nexus's bank alone has 751. They play like the music, through the game's ATRAC decoder, so a mod
replaces one the way it replaces a track (section 4a), with these differences:

- **The name:** the line's cue, a letter and nine digits, for example `sound/ds_bgm_m01/v111400100.wav`. Each line
  is a cue `v` and nine digits in the bank's `.mosb`; the port finds the bank entry the cue plays there (the entry
  numbers don't follow the cues' order). An entry number (`sound/ds_bgm_m01/241.wav`) works too; when a mod has both
  for one line, the number is used, and the log says so. A music track has a cue as well (`m010000000`).
- **Mono:** the game's line is mono. A mono file plays as it is; a stereo file is mixed down to one channel. Other
  rates are resampled to 48 kHz, as for music.
- **The length:** any; the stand-in has the file's length. A stand-in that doesn't loop has only its frames' place-holder
  bytes (a looping music track's has at least 512 KB, section 4a), so a mod with every line of the Nexus's bank
  replaced, 751 one-second lines, writes a bank of about 28 MB, not 400 MB.
- **The loop:** voice lines don't loop; a `.loop` file isn't needed.
- **The log:** a `[mods] voice:` line for each line used (and for each it can't use, with the reason), beside the
  `[mods] music:` lines. A cue the bank doesn't have gives `the bank has no cue <name>`.

Where the stand-ins are written, and `DES_MODS_MUSIC` and `DES_MODS_MUSIC_DIR`, are the same as for music.

**Memory.** A voice line is read from its bank when it plays, into the sound engine's stream buffer, and decoded
there; the bank itself stays on disk. A line in an open format is decoded on the PC from its file, outside the
game's memory, and the game reads only the stand-in's place-holder data into the same buffer. So a mod's voice
lines cost the game no more memory than its own lines of the same length: the game's ATRAC3plus mono is about 4 KB a
second, and the sound itself is decoded outside game memory. (Seen from the banks and the music route; a voice
line's `[cellAtrac] SetData` line hasn't been read in a run yet.)

## 4b. Movies in an open format

A mod can put a movie in place of one of the game's (`movie/<name>.pam`) with no converting: `movie/<name>.webm`
beside where the game's would be, for example `movie/ds_title.webm` for the one behind the title menu.

- **Formats:** WebM with VP9 or VP8 pictures and Opus or Vorbis sound. No H.264, AAC or MP4.
- **The name's case** doesn't matter, on Linux and Mac too: the runtime finds a mod's files whatever their case
  (section 7).
- **Size:** any. Each picture is scaled to the game's movie's size (1280x720), so the game's buffers fit; a
  1280x720 file is shown as it is.
- **Sound:** made 48 kHz stereo; a file with no sound plays silence with its pictures. The movie ends once its
  sound has played too.
- **Timing:** each picture shows when its timestamp says, so a file with a varying frame rate, or no frame rate in
  its header, keeps in step with its sound. Full-range pictures keep their blacks and whites.
- **What it needs:** FFmpeg's readers beside the game, as for music in an open format (section 4a). Without them, or
  when the file can't be played, the game's movie plays, and the log says why.

The log has `[cellSail] ... in its place` and a `[sail_movie]` line with the file's size and the size it is shown at.

## 4c. Program patches

A mod can carry patches for the game's program in RPCS3's format: a `patch.yml`, or a file whose name ends in
`_patch.yml` (`imported_patch.yml`, `BLUS30443_patch.yml`). It goes at the top of the mod's folder or beside its game
folders. A mod can be only a patch file. A mod of loose files (section 1) can have one too: **Fix it** puts the
loose files in place and leaves the patch file where it is.

- **When they apply:** at start, before the game runs, for the disc the patch was made for. As in RPCS3, each patch
  names its program by a hash, and its game by the disc's title ID and version (`Games:`, such as
  `BLUS30443: [ 01.00 ]`, or `All`). A patch for another disc, or one that names no game, is left alone, and the log
  says why.
- **Which ones:** every patch for the disc. In RPCS3 the player turns each patch on in its patch manager; here a mod
  that is on turns on all of its patches. Patches with the same `Group:` are alternatives, such as two aspect ratios:
  only one applies, the first in the file (one made for the disc's own version comes before one for `All`
  versions). The log names the others.
- **What applies:** a patch that changes the program's data (numbers, text, tables) at once. A patch that changes
  its code needs the game built again with it, which the next start does (below). A patch for the programs the game
  runs on the PS3's other processors (the SPUs), which sit among the program's data, doesn't apply. The log says so
  for each patch: `[patch] ... not applied: it changes the program's code at ...`.
- **Patches the port already does:** a patch that writes where the port's own code reads or changes the program is
  not applied either. RPCS3's aspect ratio patch is one: Settings > Display > Aspect ratio does the same.
- **Gameplay:** a mod with a patch file counts as a gameplay mod (section 3), since a patch can change anything. That
  holds even when none of its patches turns out to apply, because that is only known once the game starts. The card
  says "Has patches for the game's program". `PS3_PATCHES` set by hand (section 6) counts as a gameplay mod too.
- **Several mods:** every patch file of every mod that is on is read. Where two mods' patches write the same bytes,
  or both have a patch in the same group, the higher mod's is used, as with files.

The log has a `[patch]` line for each patch: applied, with its number of writes, or not, and why.

### Patches that change the program's code

This PC version's program was translated from the game's code once, at setup, so a patch that changes the code
(`be32`, `be16`, `bef32`... into an executable section, `.text`) needs that translation done again. When such a
mod is on, the start finds it and setup builds the game again with the mod's code patches, the same way it built the
game the first time, only the main processor's part:

- **Once for each set of patches.** The game built with them is kept, under the setup folder's `program_mods/`,
  named by a hash of the program, the game's build, setup's tools and every write of the patches. The next start
  with the same mods on uses it at once. Turning the mods off starts the game as before; turning them on again uses
  the kept build. A change to any of the patches, or a new version of the PC port, builds again.
- **Old builds.** Each set is about 1 GB, and nothing removes one on its own. When `program_mods/` holds sets
  other than the one this start uses, the Mods window shows "Delete old builds" with how many there are and how much
  room they take ("3 old builds, 2.9 GB"). It removes only the folders named as setup names a set (16 lowercase hex
  digits), never the set in use and never anything else in that folder; a link is removed itself, not what it points
  to. A set it removes is built again if the mods that need it are turned on later.
- **How long:** about as long as the main processor's part of the first setup (a few minutes on a fast PC). The
  setup window shows the estimate for this PC, from its first setup's times.
- **The Mods window** calls such a mod "Changes the program", once a start has found its code patches. It counts as
  a gameplay mod (section 3): online play is off while it's on. Seamless co-op works, but every player in the party
  needs the same code patches: the co-op mods warning lists them as `program changes <id>`, where `<id>` is a hash
  of the program and the patches' writes. Players with the same code patches see the same id, whatever their PC.
- **If the build fails,** setup's window says why and offers "Play without them": the game starts with its own build
  and the mods' code patches left out (their data patches and files still apply).
- **Data patches** in the same files still apply at start, as before.

**For modders.** Write the patch as for RPCS3: its key is the `PPU-` hash RPCS3 shows for the program (the US
disc's 1.00 is `PPU-83681f6110d33442329073b72b8dc88a2f677172`), with `Games:` naming the disc. Rules for code
patches:

- **Only the program's own code**, changed in place. A patch that needs new code somewhere else, a *code cave*, is
  left out, with the reason in the log and in setup's window: the types `alloc`, `calloc`, `jump`, `jumpl` and
  `jumpf`, and a written branch (`b`, `bl`, `bc`...) to anywhere but the start of a function or a place in the same
  function. Caves are stage 5c of docs/184, not built yet.
- **Not where the port has its own code.** The port hooks the program in some places and replaces some functions
  whole (its own camera, frame rate and menu fixes). A patch that writes there, or at an address the port's code reads
  or changes, is left out: `it changes the instruction at 0x00217E70, where the port hooks the program
  (des_motion_blur)`. Often a setting already does what such a patch does.
- **A patch is all or nothing**, as with data patches: one write left out leaves the whole patch out.
- **Test it** with `run_setup.py program-mods --data <setup folder> --patches <list> --check`, where `<list>` is a
  text file naming the patch files, one a line: it says, without building, which patches would be built in and
  why each other one is left out. The game's log at start has the same, as `[mods]` lines.

The European, Japanese and Asian discs' programs have their own keys, and the clash check uses the port's addresses
for that disc.

## 4g. Changed programs, xdelta and bsdiff files

Some PS3 mods change the game's program itself: they ship a patched `EBOOT.BIN`, or a difference that makes one from
the disc's (an xdelta file, or a bsdiff file). This PC version runs its own program, translated from the game's at
setup, so it can't run a changed one. It can make the same changes, though, the way it makes a patch file's
(section 4c).

- **What setup reads:** `EBOOT.BIN`, `EBOOT.ELF` or `EBOOT.SELF`, or a file ending in `.xdelta`, `.xdelta3`,
  `.vcdiff`, `.bsdiff`, `.bsdiff4`, `.bsdiff40` or `.bsdiff43`, at the top of the mod's folder or one folder down.
  One per mod.
- **How:** the card shows **Fix it**. Pressing it runs setup's `eboot-mods` step on that mod (a few seconds, longer when
  RPCS3 decrypts; the card says "Reading the mod's program..." meanwhile, and the window stays usable). Setup
  makes the mod's program (an xdelta is checked against both your disc's `EBOOT.BIN` and the decrypted program
  setup made, by xdelta's own checksums), compares it with your decrypted program, and writes each changed 4-byte
  word as a row of `soulbrandt_eboot_patch.yml` at the top of the mod's folder. From then on the mod is a mod with
  a patch file (section 4c): its card says "Has patches for the game's program", and the rows apply at start.
- **Which rows apply:** rows in the program's data apply. Rows in its code are kept in a patch of their own, which
  the runtime leaves out with a log line, as it does any code patch (section 4c).
- **Rows the port already does:** rows that only change how big one of the game's memory heaps is (a `lis`
  instruction's number at the places the port sizes the heaps itself) are left out, with a comment line in the
  file: with mods on, the port gives those heaps more room than such a mod asks for (section 5). One large
  overhaul's xdelta is all such rows (the DEBUG heap 2 to 8 MB, CORERES 12.25 to 14.25 MB), so it needs nothing
  more. A patch file left with no rows doesn't make the mod a gameplay mod: on its own it doesn't keep a session
  out of seamless co-op.
- **An encrypted program:** setup has the player's RPCS3 decrypt it, the same way the RPCS3 route decrypts the
  game's own program (`rpcs3 --decrypt`, in setup's own folder; docs/90). Setup ships no keys, and the decrypted
  copy is deleted once its rows are written. Without an RPCS3 chosen in setup, it is refused by name.
- **What setup refuses, by name:** an encrypted program with no RPCS3 to decrypt it, a difference made from another
  version of the game or from an already changed program, a program laid out differently (segments moved or
  grown), a damaged file, and more than 256 KB of changes. The reason goes in `soulbrandt_eboot_problem.txt` beside
  it, and the card shows it with **Fix it** still there (some reasons pass, such as RPCS3 being open).
- **When the mod changes:** the patch file's first lines name the mod's file, its checksum, your program's and the
  port's heap-size places. A new version of the file makes the card show **Fix it** again. A patch file whose
  program is gone or changed is not applied.
- **Mods on:** a mod that is only such a patch file still counts as a mod in use, so the port's sizes for mods
  (section 5: heaps, video memory, the file loader's heap) apply with it as with any other.
- **From the command line:** `python -m des_setup eboot-mods [MOD]... [--mods DIR] [--rpcs3 PATH] [--data DIR]` (in
  `tools/setup`) reads every mod in the mods folder, or the ones named.

Nothing of the game is kept beyond the rows themselves, which are the mod's own changes; setup needs no keys.

## 4e. Textures bigger than the disc's

- **What happens:** at each start, a mod's texture that is bigger than the disc's texture of the same name goes to
  the game at the disc's size: the mod's own smaller levels, copied. The renderer draws the mod's full texture in its
  place. So the game's video memory and file loader need only what the disc's textures need. This covers DXT1, DXT3
  and DXT5 textures (not cube maps) in a `.tpf`, or in an archive of them: equipment pieces, characters, objects,
  cutscenes and effects.
- **Where:** `<data folder>\mod_textures`. `files\` holds the game's copies of those files with the smaller textures,
  `store\` the full textures as DDS files, and `list.txt` notes what was read, so a later start reads only the files
  that changed. That is a second copy of each texture it covers: a big texture mod takes about twice its own size on
  the disk. Files no mod in use needs any more are removed at the next start.
- **Not with:**
  - the legacy renderer (`RSX_BACKEND=legacy`, or Renderer D3D12 on Linux): it can't draw the full textures, so the
    game loads the mods' textures whole, as before;
  - `RSX_TEXTURE_PACK` set to another texture pack;
  - `DES_MODS_SPLIT=0`.
- **A start whose renderer fails to start** and falls back to the legacy one draws the smaller textures.
- The file loader's heap stays sized for the mods' whole files (section 4), so they load on either renderer.
- An equipment piece that two mods change is merged first (section 4d), and the merged piece's textures go the same
  way: `files\` has its copy with the smaller textures, still with every mod's change, and the mods' own copies of
  it are left alone.
- A file that can't be read or written (a full disk, a file another program holds) goes to the game whole, and the
  next start tries again.
- Two full textures with the same smaller levels get one name in the store, as the renderer finds a texture by its
  smaller levels: the first one is drawn for both, and the log says so.

## 4d. Mods that change the same file

Many gameplay mods ship the whole param archive (`param/gameparam/gameparamna.parambnd.dcx`) even when they change a
few weapons, and the whole item text archive (`msg/na_english/item.msgbnd.dcx`) for a few names. Two such mods used to
clash: the higher one gave the whole file, so the other's changes were lost. Now the game gets one file with the
changes of both.

- **Which files:** files the game has that two or more mods that are on have too:
  - param archives and loose param files: `param/.../*.parambnd`, `*.parambnd.dcx` and `*.param`;
  - text archives: `msg/.../*.msgbnd`, `*.msgbnd.dcx`;
  - equipment pieces (a model and its textures): `parts/*.partsbnd`, `*.partsbnd.dcx`.
- **Params:** each mod's file is compared with the disc's. Inside an archive, each param in it is compared row by row
  (a row found by its ID) and value by value, with the layouts of the disc's own param definitions
  (`paramdef/paramdef.paramdefbnd.dcx`). The merged file has every value a mod changes, every row a mod adds, and not
  the rows a mod removes. A param a mod laid out differently from the disc's is taken whole. Row names are taken from
  the higher mod that changes them, with no clash: the game doesn't read them, and mods made with other tools often
  name every row their own way. So a row a mod only renames counts as unchanged (a lower mod can still remove it),
  and a row two mods add with the same values but other names is one row. Rows stay in the disc's order; a row a mod
  adds goes where its ID sorts, when the disc's rows are sorted (the game may look a row up by halving).
- **Params in an archive:** each has a name and a number (its ID), and a mod's is found by its name. A param a mod
  has under another name, with the ID of one of the disc's that the mod lacks, is that param renamed: it is merged as
  that one, under the disc's name. (One published mod built its NA archive from the disc's other one, so its talk
  param has the other archive's name.) A file a mod adds with an ID another file in the archive has is left out,
  with a log line: with two files of one ID, which one the game gets isn't known.
- **Text:** each text file in the archive is merged by text ID: a name or description from the mod that changes it,
  added or removed as the mods do.
- **Equipment pieces:** each part (the model, the textures) from the mod that changes it, so one mod's model and
  another's textures can go together. Only when that is safe: when a mod adds or removes parts (one that swaps a
  model for another does), or two change the same part, the higher mod that changes the piece gives all of it.
- **When two change the same value or text:** the higher mod's is used, as with a whole file. The log names each one:
  `ItemLotParam.param row 320120 lotItemBasePoint06: <higher mod>'s kept, <lower mod>'s left out`, and the lower
  mod's card says some of its changes are replaced by the higher one (from the last start).
- **A copy of the disc's own file** in a mod, as it is or packed another way, changes nothing, so it no longer hides
  a lower mod's file, and the lower mod's card doesn't count it as replaced. One published armour mod carries 30 of
  the disc's equipment pieces unchanged: above a texture mod it hid that mod's textures for them, and now they show.
- **A file that can't be merged** (a mod's copy that can't be unpacked or read, or isn't laid out as the disc's):
  the higher mod gives the whole file, as before, with a log line, and the lower mods' cards say that file of theirs
  is replaced. A mod's file is read only as far as its sizes add up, so a broken or made-up one can't stall the start
  or use up the memory.
- **Where:** `<data folder>\mod_merged\files`, laid out and named as the game's folder (whatever case the mods use),
  read ahead of the mods. A DCX is written as a DFLT DCX, which the game reads. `list.txt` beside it keeps what each
  file came to, with its files' sizes and times, so only a file that changed is read again: about 2 s the first time
  for three large mods, 0.13 s after. A file that couldn't be read or written (a full disk, a file another program
  holds open), or that was merged without the disc's param layouts, isn't kept there, so the next start tries it
  again. Turning mods off removes the files.
- **Scripts and maps** aren't merged: the higher mod gives the whole file. A Lua script has no safe automatic merge.
- The log has a line per file merged, one for the files given whole as before (and why), and one per mod whose files
  are used under copies of the disc's.

Tested with published mods:
- Two that change the same param archive (11 and 154 values, 7 of them in a param one renamed) get all of them, in
  either order, and the file is the same either way, with the disc's 33 params. With a large overhaul on as well, 2
  values clash and the higher mod's is used.
- An armour mod and an overhaul both change the item and menu text: 163 and 3,062 texts, no clash.
- A separate reader checked every value and text of the merged files. The game loads the merged archives and plays as
  usual.

## 4f. New worlds and new blocks

The game names a place by its map number, `mWW_BB`: WW the world (the map files' number: m01 is the Nexus, m02
Boletarian Palace) and BB the block. A mod can add both. Scripts take the player there (`WarpNextStage`).

- **A new block of a world (1 to 7):** the game loads all of a world's blocks at once, from the world's load list
  (`map/mWW_00_00_00/mWW_00_00_00.arealoadlist`; block 1 for world 3). A mod adds its block's map layout and navmesh
  lines to that list. Nothing else is needed. A block needs its own entity IDs: a copy of a block's layout with the
  same IDs makes the game fail.
- **A new world, numbered 9 to 97:** the game loads its map, layout, navmesh, collision, textures, drawparam, music,
  scripts and sound effects by its number. Three files it loads only for the disc's worlds, so the port lets the game
  load them for a new world when a mod has them: its effects bank (`sfx/ds_sfxbnd_mWW.ffxbnd.dcx`), its collision
  archive (`map/mWW_BB_00_00/mWW_BB_00_00.hkxfilebnd.dcx`) and its NPC talk scripts
  (`script/talk/mWW.talkesdbnd.dcx.sdat`). Each block of a new world has its own load list
  (`map/mWW_BB_00_00/mWW_BB_00_00.arealoadlist`), as world 8's do.
- **Numbers that don't work:** 1 to 8 are the disc's. 98 and 99 are special cases in the game's script loader. A
  world past 99 doesn't fit the file names' two digits.
- **Names in menus:** the area's name in the menus and on screen comes from the message files, which a mod changes as
  for any area.

### Another world's banks: `soulbrandt/areas.toml`

A new world can use the banks of a world it is made from instead of copies under its own number. The mod names them
in `soulbrandt/areas.toml`, in the same folder as its `chr`, `map` and `sfx` folders (in a mod laid out as the disc,
that is `PS3_GAME/USRDIR/soulbrandt/areas.toml`, not beside `PS3_GAME`):

```toml
# World 9 uses the Nexus's effects, sound effects and music.
[[area]]
world = 9        # the new world: 9 to 97
effects = 1      # sfx/ds_sfxbnd_m01.ffxbnd.dcx
sounds = 1       # sound/ds_se_m01 (.mowb, .moib, .mosb)
music = 1        # sound/ds_bgm_m01 (.mowb, .moib, .mosb)
```

- One `[[area]]` per new world. A key left out means the world's own file, by its own number. Each number is 1 to 97.
- **What it changes:** only the world number in those three banks' names, when the game loads and releases them. The
  world's map, scripts, talk scripts and other files keep its own number.
- **Several mods:** each mod's file is read. When two give the same world, the higher mod's is used, as with files.
- **A bank that isn't there** (no file by that number on the disc or in a mod, such as `effects = 7`) is not used:
  the world loads its own, and the log says so. A number always means that world's own file, even when that world
  is a new one with its own `[[area]]`.
- **A file the game can't use** (a misspelt key, a number out of range, a world given twice) is not used at all, and
  the log says why: `[des] areas.toml of <mod> not used: area 1: "effect" is not a key of an area (...)`.
- The log has one line per world it reads: `[des] areas.toml: world 9's effects bank m01, sound effects m01, music m01`.

### A save in a mod's world

The save keeps the area the character was last in. Two kinds of world have a map only while a mod gives it: a new
world (9 to 99), and world 7, the cut Northern Limit, which a mod can restore (the disc's own world 7 stops the game
on its loading screen).

- **With the mod on:** the character loads where it was saved. The game itself starts any save outside worlds 1 to 8
  in the Tutorial; the port lets a save in a new world load there when a mod gives that world's load list
  (`map/mWW_00_00_00/mWW_00_00_00.arealoadlist`).
- **With the mod off:** the character starts in the Nexus, and a message says why ("Started in the Nexus"). The log
  says `[des] the save is in mWW_BB, which no mod in use gives: the character starts in the Nexus`. The save itself
  isn't changed until the game next saves, which it does soon after the Nexus loads; from then on the character is
  in the Nexus, even after the mod is turned back on.
- **In the Mods window:** turning off a mod that gives such a world shows a warning on its card when the character in
  play is in that world (or before any area has loaded): with the mod off, it starts in the Nexus.
- **What counts as giving a world:** for a new world, its load list in any mod in use; for world 7, its map layout
  (`map/MapStudio/m07_00_00_00.msb`).

## 5. How it works

- **At start** (`port/ui/src/mods.cpp`): the mods that are on and usable become `PS3_VFS_MODS`, their game-file
  folders separated by `|`, the first one first. The log says which mods are on, which of their files make them
  gameplay mods, and which were left out and why. This runs before the game's memory is laid out, because the mods
  decide its size (`port/des_vram.cpp`, from `ps3_title_launch` through `settings.cpp`'s `apply_mods_early`). The
  one exception is a settings.ini from before the order file: its `DES_MODS` moves to the order file in
  `load_and_apply_env`, and that first start keeps a PS3's sizes.
- **Patch files** (section 4c): the mods' patch files become `PS3_PATCHES`, the lowest mod's first, because the
  runtime (ps3recomp `runtime/patch/ppu_patch.cpp`, its `docs/PATCHES.md`) applies them in that order and a later
  file wins. The boot reads the game's `PARAM.SFO` first, for the title ID and version the patches' `Games:` name.
  The port's guard (`port/des_region.cpp`) refuses writes over what the port's own code reads or changes: each
  address in `port/regions/` (four bytes, or a known wider span), and the TOC slot the port reads the param tables
  through.
- **Memory** (`port/des_vram.cpp`): with mods on, ps3recomp's `PS3_LOCAL_MB` makes RSX local memory 512 MB and its
  `PS3_SYSMEM_MB` the memory window 511 MB (from 0x30100000), and its `PS3_SYSMEM_HIGH_MB` a second range of
  608 MB (from 0x5A000000) for a block too big for the first: the file loader's heap for a mod with a file of more
  than about 200 MB (docs/187 stage 2c). Instruction hooks give the game's video memory heap
  local memory's size less 8 MB, eight of its other heaps their bigger sizes, and the file loader's heap (CORERES)
  its size. Each hook changes a size only if it is the game's own. While walking the mods' files, `mods.cpp` notes
  the largest one the loader must hold: a `.dcx` file's unpacked size from its header, another file's own size.
  Problem reports have "Video memory:" and "Game memory window:" lines (the second range as "+ 608 MB").
- **In the runtime** (ps3recomp `runtime/syscalls/sys_fs.c`, `ps3_vfs_ps3game_fallback`): every path the game opens
  below the game's folder (`PS3_VFS_ROOT`) or its update (`PS3_VFS_UPDATE`) is looked up in each mod folder in order.
  The first mod that has the file gives it; otherwise the update, then the disc. Paths outside the game's folder (saves,
  the system cache) are never redirected. The log names each file a mod gives, up to 100.
- **The game's cache** (`/dev_hdd1`) is emptied at every start, so a mod turned on or off applies at the next start.
- **Not merged:** folder listings. The game opens its files by name and was not seen listing folders, so a mod can
  replace files but not add files the game would have to find by listing.
- **Not through the mods:** what the port itself reads from the game's files outside the game: the cursor's sword
  model, the window's icon, and the button icons' pages. The button icons find the game's button page by its
  contents, so a mod that redraws that page keeps its own buttons, and the Xbox, Nintendo and keyboard icons don't
  replace them.
- **Problem reports** have a "Mods:" line with the mods in use, each with its kind and file count.

## 6. For tests

| Variable | What it does |
|---|---|
| `DES_MODS=<name>\|<name>` | The mods that are on, in place of the order file's on and off (the order stays the file's). The Mods cards can't change them then, and the summary says so. |
| `DES_MODS_DIR=<folder>` | Another mods folder (a test's), with its own order file. |
| `DES_MODS_PROFILE=<file>` | That mod profile (section 2c), in place of the mods folder's `soulbrandt.me3`. |
| `DES_PLUGINS=<file>[\|<file>..]` | These native plugins (section 8), in place of the profile's, without the allowed list (tests). The session stays offline, as with a gameplay mod. |
| `PS3_VFS_MODS=<folder>\|<folder>` | The mods' game-file folders, given directly, in that order. Neither `DES_MODS` nor the order file is read, and the Mods window says so. |
| `PS3_FSLOG=1` | Logs every file the game opens, to see what a mod would need to replace. |
| `DES_MODS_SPLIT=0` | Mod textures go to the game as they are, full size (section 4e). |
| `DES_MODS_SPLIT_DIR=<folder>` | The smaller textures and the store go there (a test's), not in `<data folder>\mod_textures`. |
| `PS3_PATCHES=<file>\|<file>` | Patch files (section 4c), given directly, the one that wins last. The mods' patch files aren't read then, and the session stays offline as with a gameplay mod. |
| `DES_PROGRAM_MODS=0` | Code patches don't build the game again (section 4c): the game starts with its own build, and the runtime leaves the code patches out, each with its log line. |
| `PS3_GAME_MODULE=<file>` | That game module, as it is: the start doesn't look for code patches then. |
| `PS3_PATCHES_BUILT=<file>` | The code patches the game module was built with (`<patch file>` TAB `<patch name>` a line; the start sets it from the build's `patches.txt`): their writes go into memory too, so the program's bytes match its translated code. |
| `DES_MODS_MERGE=0` | Shared files aren't merged (section 4d): the higher mod gives the whole file, and the Mods window shows them as any other shared file (no "(merged)"; the lower mod's card says it's covered). |
| `DES_MODS_MERGE_DIR=<folder>` | The merged files go there (a test's), not in `<data folder>\mod_merged`. |
| `DES_VRAM_MB=<256-1024>` | Video memory of that size, with or without mods (256: a PS3's, to compare). |
| `DES_SYSMEM_MB=<256-511>` | The game's memory window of that size, with or without mods (256: a PS3's). |
| `DES_MODS_HEAPS=0` | The game's own heap sizes with mods on (the window, video memory and the file loader's heap still grow). The sound engine's limits and the 64 kinds of character stay the game's too. |
| `DES_MODS_SOUND=0` | The sound engine's own limits with mods on (400 cues, 30 bank sets, 400 emitters at once, not twice that), and 16 kinds of character with sound. |
| `DES_CHR_TYPES_FILL=<1-63>` | Tests: that many of the game's 64 character type slots (the last ones) count as taken, so the slots past 64 are used with fewer kinds of character, and each kind that moves past 64 is logged (`[chrtypes]`). With mods off it shows what a full table does: the game's error report, the limit's line, and an area that stays on its loading screen. |
| `DES_POINT_LIGHTS_FILL=<1-511>` | Tests: the game's table of 512 point lights counts as full at 512 less that many, so the lights past it go in the port's second table with fewer lights in the area (`[lights]` lines). With mods off it shows what a full table does: the lights past it aren't made, and the limit's line. |
| `DES_SOUND_BANKS_FILL=<1-16>` | Tests: stand-ins take that many of the game's 16 character sound bank slots at the first load, so the slots past 16 are used with fewer characters (with them off, it shows what a full table does). |
| `DES_CORERES_MB=<12-...>` | The file loader's heap of that size, with or without mods (12: the game's own; the most is what the window has left). |
| `DES_MEMSTAT=1` | Logs how full the game's heaps get, the video memory heap (LOCAL) and the file loader's (CORERES) among them. |
| `DES_MODS_MUSIC=0` | The mods' banks as they are: no stand-ins for their music in an open format (section 4a). |
| `DES_MODS_MUSIC_DIR=<folder>` | Writes the banks with stand-ins there in place of `<data folder>\mod_sound`: an empty folder, or one the port made (section 4a). |
| `DES_UI_OPEN=mods` | Opens the Mods window at start (for screenshots, with `DES_UI_KEYS` and `DES_UI_SHOT`). |

`port/ui/tests/mods_check.cpp` (CI, Windows and Linux) checks the look and gameplay rules, where a mod's files are
found, the unusable cases and their reasons (locked files among them), every reason's card text and advice, loose
files planned and put in place (against a made-up game folder), the order file (read with a byte order mark, CRLF,
comments, unknown lines and missing folders; written over itself; `DES_MODS` taken over once), shared files and which
mod covers which (merged param files not counted), `PS3_VFS_MODS` in the order file's order, mod profiles (read,
ordered by `load_after` and `load_before`, the cases that can't be used, packages elsewhere and missing, and a list
given for a test winning), and patch files (a mod of only a patch file, one beside game folders, one beside loose
files, `PS3_PATCHES` in the mods' order and given by hand). ps3recomp's `runtime/patch/tests/test_ppu_patch.cpp`
checks reading and applying them.
`port/ui/tests/mods_merge_check.cpp` (CI, Windows and Linux) merges made-up files from made-up mods: param values in
different places, the same value, rows added, removed and renamed, other entries and other layouts taken whole, an
EDGE DCX written back as DFLT, rows with the same ID; texts by ID; an equipment piece's parts, and the cases taken
whole; a copy of the disc's file above another mod's, as it is and packed another way; a param renamed, and one whose
ID is taken; rows only renamed; made-up files that would loop or copy the same bytes over and over. It also runs
starts in made-up folders: a mod's names in another case than the disc's, a file that couldn't be written and one
merged without the param layouts (both tried again at the next start), `DES_MODS_MERGE=0`, a file that can't be
merged, and a repacked copy of the disc's file (what the Mods window's notes come from).
`port/ui/tests/mods_sound_check.cpp` (CI, Windows and Linux) writes a made-up bank again with a stand-in for a made-up
WAV and checks its header, loop, length, the bank's index and its layout; the WAVs and FLAC with no stand-in; the
folders kept and removed (a given folder with other files left alone, a running game's kept); and a movie's name in a
case Linux doesn't find.
`port/ui/tests/mods_split_check.cpp` (CI, Windows and Linux) splits made-up files: the texture pack's hash against
ps3recomp's values, a bigger texture cut to the disc's size with its own smaller levels, the textures left as they
are (the disc's size, cube maps, not DXT, not on the disc), the store's DDS, an archive's entries at 16-byte
boundaries, a store file written again, and a file that can't be read.
ps3recomp's `libs/filesystem/tests/test_vfs_path.c` checks the path parts the runtime uses.

## 7. Known limits

- **Linux and Mac:** a mod's folders and files are found whatever the case of their names, as on Windows: the
  runtime tries the exact path first, then the same path in any case (ps3recomp `libs/filesystem/vfs_any_case.c`).
  Merged files (section 4d) are named as the game's own.
- **Native plugins** (section 8) are Windows and Linux only; a Mac doesn't load them. Every other kind of mod,
  music, voice lines and movies in open formats included, works on a Mac.
- **Memory** for very large texture mods: more than a PS3's, but not without end (section 4).
- **Folder listings** are not merged (section 5).

## 8. Native plugins

A native plugin is a `.dll` (`.so` on Linux) with new code for the game, as PC game mods have: a frame counter, a new
rule, a fix. A mod profile lists it (`[[natives]]`, section 2c). It runs on the PC with the player's rights, like any
program, so **it loads only after the player allows that file**.

- **Allowing a plugin:** the Mods screens list the profile's plugins under "Plugins", each with where it stands: not
  allowed yet, allowed (it loads after a restart), running, changed since it was allowed, or not there. Selecting one
  that isn't allowed asks first, with a warning: a plugin is a program that runs with the player's rights and can
  read, change or delete their files, so allow it only from people you trust; online play is off while it's on. The
  focus starts on "Don't allow", and "I trust it" is the acknowledgement. Selecting an allowed one asks
  whether to stop allowing it. Either answer changes `<data folder>\plugins_allowed.txt` (`<SHA-256> <file name>`, one
  line a plugin, `#` for comments; the player's own lines stay), and Restart now shows until a restart applies it.
  A changed file has another sum, so it must be allowed again: its row says so. The first start with a plugin not
  allowed also logs its SHA-256 and the line to add by hand.
- **When it loads:** at start, once the game's program is in memory and before any of its code runs. The game calls
  the plugin's `des_plugin_init` with a table of functions (`port/plugin/des_plugin.h`, the interface for plugin
  authors, versioned). Through it a plugin:
  - finds a game function's native code by its PS3 address (`find`);
  - hooks it, keeping the original callable (`hook`, `unhook`), with Dobby, an inline hook library;
  - reads and writes the PS3's memory (`guest`) and a hooked function's registers (`gpr`, `fpr`);
  - gets a call each frame (`on_frame`), and writes log lines (`log`).
- **Addresses are per disc:** the table says which disc runs (`disc`), and a plugin for one disc does nothing on
  another.
- **Online play:** a plugin that loads keeps the session offline, as a gameplay mod does (section 3), since native
  code can change anything. The notices name it ("the plugin <file name>"); `DES_PLUGINS` set by hand does the same.
- **Sample:** `port/plugin/sample/sample_plugin.c` logs each character sound bank the game loads (CMake target
  `des_sample_plugin`).
- **Test:** `port/plugin/tests/` (CMake target `plugin_load_check_run`; CI runs it on Linux): the loader with Dobby
  and the Allow step, the sample as a `.so`, on made-up game functions in a library of their own: not allowed, not
  loaded; allowed, loaded and its hook called; unhook; a file the loader can't use passed over with its reason.
- **The game's module is linked without identical-code folding** (`/OPT:NOICF` on Windows), so a hook on one
  function never lands on another with the same code.
- **Limits:**
  - a small game function the compiler copied into its callers (inlining) isn't called there, so a hook on it
    misses those callers;
  - hook in `des_plugin_init`, not later from another thread;
  - Windows and Linux on x86-64 only (the build turns Dobby off elsewhere, macOS included): there
    `DES_PLUGINS` is logged and nothing loads. The site's plugin page says so.
- **Dobby's own files for Windows and Linux** don't compile at the pinned commit: they predate the rest of it.
  `port/plugin/dobby_windows/` and `port/plugin/dobby_linux/` have this project's versions, built in their place
  (`port/plugin/dobby.cmake`). Its assembly (only for `DobbyInstrument`, which the interface doesn't offer) isn't
  built on any system: clang-cl doesn't take its syntax, and its CMake would assemble the arm64 files on x86-64 Linux
  too. Hook, call and unhook are tested on both. Its licence (Apache 2.0) and TinySTL's go in the release's
  `licenses/dobby`.
