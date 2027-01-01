# Project log: how the port was made, checked and made faster

demons-souls-nx runs the PlayStation 3 version of Demon's Souls (2009) on the Nintendo Switch, without an emulator. This document is for
people who work on ports of their own. It says how this one was developed, how each change was checked, and what each optimisation cost or
gave back in CPU, GPU and RAM.

**The result: a third of the CPU work per frame, on the same console at the same clocks.**

| Per frame, entrance of the Boletarian Palace | Before (14 Dec) | After (23 Dec) | Change |
|---|--:|--:|--:|
| CPU, all threads added up | 211.7 ms | 68.9 ms | −67% |
| GPU | 35.3 ms | 16.7 ms | −53% |
| RAM traffic | 286 MB | 172 MB | −40% |
| Frames per second, with the cap lifted | 15.9 | 44.9 | 2.8 times |

- [Eleven versions, one view](#eleven-versions-one-view)
- [Development environment](#development-environment)
- [How a change is checked](#how-a-change-is-checked)
- [What made it faster](#what-made-it-faster)
- [Stutters](#stutters)
- [RAM](#ram)
- [What did not work](#what-did-not-work)
- [Since the first release](#since-the-first-release)
- [The critical path of a port](#the-critical-path-of-a-port)
- [Limits, and where the figures come from](#limits-and-where-the-figures-come-from)

## Eleven versions, one view

The character stands still at the entrance of the Boletarian Palace, with the same camera each time. The console is a first-generation
Switch in handheld mode, at its stock clocks: CPU 1020 MHz, GPU 460 MHz, RAM 1600 MHz. All dates are in December 2026.

CPU time is the computing time of all threads added up. At 30 frames per second, three cores offer 100 ms of it per frame, and a little
more with the port's share of the fourth. The first versions needed twice that.

| Version | What changed since the previous one | CPU ms/frame | GPU ms/frame | RAM traffic MB/frame | Frames/s |
|---|---|--:|--:|--:|--:|
| 1, 14 Dec | Starting point: translated code, already compiled with a first profile | 211.7 | 35.3 | 286 | 15.9 |
| 2, 14 Dec | Compilation profile extended to the renderer and to the Palace | 195.8 | 36.0 | 276 | 17.2 |
| 3, 15 Dec | Objects hidden behind a wall are no longer drawn | 173.7 | 29.9 | 311 | 19.3 |
| 4, 19 Dec | Sound and the draw command in native code, profile made again | 143.0 | not recorded | 289 | 22.5 |
| 5, 22 Dec (a) | Animations decoded only once. Compiled without a profile from here on | 140.2 | not recorded | 297 | 22.4 |
| 6, 22 Dec (b) | Whole-program analysis, three images in the swapchain | 112.4 | 33.2 | 283 | 29.0 |
| 7, 22 Dec (c) | Shaders rewritten for the Switch's GPU | 105.5 | 17.1 | 210 | 30.9 |
| 8, 22 Dec (d) | Lighter SPU operations and lighter reading of the draw commands | 97.7 | 16.9 | not recorded | 33.2 |
| 9, 23 Dec (a) | Native draw loops, SPU constants known in advance | 82.5 | 16.9 | 185 | 37.4 |
| 10, 23 Dec (b) | Distant characters at 15 Hz, copies avoided | 74.6 | 16.6 | 177 | 41.4 |
| 11, 23 Dec (c) | Final compilation profile | 68.9 | 16.7 | 172 | 44.9 |

How to read it:

- The frame rates cannot all be compared with each other: the game was capped at 31 up to version 7, then uncapped for the measurements.
  The released version aims at 30.
- Versions 5 to 10 are compiled without a profile (PGO), which explains the small step from 4 to 5.
- RAM traffic is the bandwidth that Status Monitor shows on two screenshots per run, divided by the frame rate. It is an order of
  magnitude, not a counter.

Before the Palace came the start of the game. On 4 December, the tutorial level ran at 10.4 real frames per second on a Switch Lite. On
9 December, it held 30.

## Development environment

The game has no source code. [ps3recomp](https://github.com/sp00nznet/ps3recomp) translates its program to C and C++, instruction by
instruction: 94,087 PowerPC functions, plus the programs of the SPUs, the PS3's compute processors. All of it is compiled for the Switch
with a system layer and a deko3D renderer. The port starts from [DemonSoulsNX](https://github.com/hazevauks/DemonSoulsNX) by hazevauks and
[Soulbrandt](https://github.com/JonathanDC64/Soulbrandt) by JonathanDC64. [docs/architecture.md](docs/architecture.md) says how the parts
fit together.

**Machines**

- A Linux PC for the code, the analysis of the measurements and the work journal.
- A second Linux PC, with an AMD Ryzen processor, to compile and to run the Ryujinx emulator.
- A first-generation Switch and a Switch Lite, with Atmosphère, always in handheld mode.

**Software**

- devkitA64 (GCC 15.2), CMake, Ninja, Python 3, deko3D and the uam shader compiler.
- [nx-autodev](https://github.com/SebasKitten/nx-autodev) by SebasKitten, from 19 December on: it sends files, presses buttons and fetches
  screenshots and logs, without anyone touching the console. Before it, sys-botbase and FTP.
- Status Monitor for the clocks, the RAM bandwidth and the battery.

**Instruments written for the project**

- A sampling **profiler** with full call stacks, which runs on the console.
- A **trace** of every thread's waits and wake-ups, and a tool that finds the **critical path** in it: the chain of threads that sets how
  long a frame takes.
- GPU time per render target and per shader, and the number of pixels each draw produces.
- A log that dates late frames and says what was being loaded at that moment.

**Who did what**

- **An AI, Claude Code**, wrote the code and the tools, ran the builds, drove the consoles and went through the measurements.
- **A person, Liartes**, set the goals and the limits, decided everything that can be seen or heard, played and listened: between one and
  three hours a day.

**What made this way of working possible**

- **A work journal** of 2,860 lines. An AI session does not remember the previous one, so each session ends with a restart point: the state
  of the machines, what is not proven, what comes next and in which order, and the traps met on the way.
- **Labelled facts.** A first attempt, made with another AI agent, had got stuck: guesses were written down as measurements, and the real
  risk, the CPU, was left for the end. The restart of 4 December checked everything again and sorted it into verified, reported and bet.
- **Limits that do not move.** No overclock in game. No visible change without approval on screenshots. No version on a console without a
  clean run in the emulator. An exact change that reduces the work is kept, even when its gain is lost in the noise.
- **Human eyes and ears.** Liartes saw that a test character was stuck against a post, that another was walking through a fire, and that only
  the dragon's first pass slowed the game down. That is three false trails avoided.

## How a change is checked

From 4 to 24 December: 238 commits in the working tree (this repository has one commit per version), more than 1,100 logged runs on the
consoles and nearly 450 in the emulator. The loop grew along the way, often after a mistake. This is its final form:

1. **Measure.** Profile and trace first. The target is what really weighs, not what looks slow in the code.
2. **Keep the old path.** A setting turns the new code off, so the same binary is its own reference.
3. **Test on a PC.** The rewrite runs against the original on random inputs. Deliberate mistakes check that the test bench sees them.
4. **Pass the emulator.** A scripted scenario: 28 records of 10 seconds, no freeze, and a final picture that matches the reference.
5. **Run it twice.** In game, the native function writes to a buffer, the original runs, and the results are compared bit for bit, over
   thousands to millions of calls.
6. **Measure on the console.** Reference, new, reference, new. The character stands still for 60 seconds, with the camera aligned on a
   reference picture.
7. **Show it.** For sound, debris and effects, Liartes listens, compares the pictures and decides.
8. **Keep or remove.** Less work: commit. Otherwise the code goes, and the journal says why, so that nobody tries it again.

The mistakes behind these rules:

| What happened | The rule that came out of it |
|---|---|
| The counter said 23.4 frames per second. The game was inserting skipped frames: about 11.5 were real. | Count the real frames, and judge by CPU and GPU milliseconds. |
| A 7% CPU gain added no frames per second. The swapchain had only two images and was waiting for the screen. | Distrust a figure that has stopped moving: it is often a plateau, not a limit. |
| Ten degrees of difference in the camera changed the measurement by about 14 ms. | Align the view by script, and reject the run if the picture differs. |
| A version with "0 differences" gave a black screen. The check had the same blind spot as the analysis it was checking. Once corrected, it found 648 differences. | A check must not share the assumptions of the code it checks, and nothing goes to a console without passing the emulator. |
| The native contact solver was right in every scene played. Out of 60,000 made-up calls, 2,195 velocities were wrong, in a rare branch. | Make up the cases that the game does not show, and check that every branch is reached. |
| A fountain and some debris flickered on the console, never in the emulator. A pass of the shader compiler (DomCSE, in uam) produced wrong code for the real GPU. | The emulator judges whether the code is right, the console judges everything else. The pass was found by bisection, then removed. |
| A run without a freeze had in fact never entered the game. | "No error" is not enough: ask for proof that the game ran. |
| A trial that had been taken out stayed in seven builds. Its source had gone back to an older date than the compiled file, so nothing was compiled again. It hid a gain of 2%. | Send the sources by their content, not their date, and compare two builds function by function before measuring: only the expected ones may differ. |

## What made it faster

The profile says which remedy to use. When a few functions hold most of a thread's work (55 to 86% for the first nine, in rendering and
effects), they are rewritten. When the work is spread over hundreds of small functions (19 to 24%, in the game's logic), it is the
compiler's job.

Unless stated otherwise, each row compares the same place with and without the change. Between two series, the noise is about 1 ms of CPU and
0.4 frames per second. **The gains do not add up:** they were measured on different versions and in different scenes. Where a row does not
name the Switch Lite, the console is the first-generation Switch.

### Rendering: the GPU was doing an interpreter's work

The game's shaders are translated on the fly. The translation was right but very generic. All of the gain comes from what is already known
at the time of compiling.

| Change | Before → after | Measured |
|---|---|---|
| **Shaders written for the chip.** The PS3's rule "zero times anything is zero" was redone by hand at each multiplication; the Switch's GPU has a hardware mode for it. The vertex descriptions move to a constant buffer, and only one colour is produced when there is only one target. Median: 1,459 → 457 instructions per vertex shader. | GPU 29.1 → 17.1 ms (−41%)<br>CPU 107.3 → 105.5 ms (−2%)<br>RAM traffic 283 → 210 MB (−26%) | Palace, 22 Dec. RAM traffic measured together with the next row |
| **Depth reads and copies avoided.** The test for hidden objects read the depth 64 times per block: 16 grouped reads are enough. The full-screen copy is made only if a draw uses it. | GPU 33.8 → 29.1 ms (−14%)<br>CPU 112.1 → 107.3 ms (−4%)<br>Frames/s 28.9 → 30.7 (+6%) | Palace, 22 Dec |
| **Specialised vertex decoding.** The shader could decode any vertex format. It is now compiled for the draw's exact format. The clue: dividing the pixels by four changed nothing in the cost of the materials. | GPU 43.7 → 32.8 ms (−25%)<br>CPU 141.2 → 138.1 ms (−2%)<br>Frames/s 20.0 → 21.0 (+5%) | Tutorial, Switch Lite, 7 Dec |
| **Minimum and maximum without a NaN test.** Each min or max hid two useless tests. The GPU went under the 33 ms of a 30 Hz frame, which removed dips to 20 frames per second. | GPU 32.9 → 29.6 ms (−10%)<br>CPU 110.9 → 107.7 ms (−3%)<br>Frames/s 23.0 → 27.5 (+20%) | Tutorial, Switch Lite, 9 Dec, two runs each |
| **Fused multiply-adds.** Allowed in the shaders: one instruction instead of two, same pictures. | GPU 29.7 → 27.1 ms (−9%) | Tutorial, Switch Lite, 9 Dec, two runs each |
| **Motion blur off.** Liartes's choice, and it can be turned back on. The depth of field, also off, gives back another 1.4 ms. | GPU 26.1 → 24.3 ms (−7%) | Tutorial, 10 Dec |

### Drawing: do not redo what has not changed

Three threads prepare the draws. Each draw removed relieves all three.

| Change | Before → after | Measured |
|---|---|---|
| **Hidden objects left out.** A reduced picture of the depth says which objects are behind a wall. The check allows no visible object to be judged hidden: 0 in 13,500 frames in the emulator. | CPU 193.9 → 171.2 ms (−12%)<br>GPU 36.1 → 29.9 ms (−17%)<br>Frames/s 17.2 → 19.5 (+13%) | Palace, 15 Dec, two runs each |
| **Vertices kept from one frame to the next.** Three quarters of the bytes copied were the same as in the frame before. Cost: a 24 MB buffer. | CPU 102.9 → 96.5 ms (−6%)<br>Copies 7.0 → 1.4 MB (−80%)<br>RAM traffic 236 → 220 MB (−7%) | Tutorial, Switch Lite, 9 Dec, two runs each |
| **Pages marked when written.** One byte per 4 KB page notes each write by the game. A texture whose pages have not moved is not checked again: 86% of the checks disappear. | CPU 107.8 → 103.1 ms (−4%) | Tutorial, Switch Lite, 9 Dec, two runs each |
| **One object, one draw.** Objects arrived cut into slices of 256 indices. Joined again, they go from 513 to 289 draws per frame. | CPU 84.2 → 80.9 ms (−4%)<br>GPU 23.0 → 22.5 ms (−2%) | Tutorial, 13 Dec, two runs each |
| **Distant characters at 15 Hz.** The game already has this level of detail. Past 30 metres, it now also applies to the ten nearest characters. | CPU 77.9 → 76.0 ms (−2%)<br>Frames/s 38.8 → 40.9 (+5%) | Palace, 23 Dec, one run each |

### Native rewrites: where the work is concentrated

81 PowerPC functions and the hot loops of the SPU programs were rewritten in C++ and NEON, exact to the bit except where an exception was
accepted.

| Change | Before → after | Measured |
|---|---|---|
| **Sound engine.** The synthesiser was mostly mixing silence: 98.6% of the samples were zero. Silent voices skipped; envelopes, decoding and rendering in native code; a silent mixer woken once in sixteen times. The result was judged by ear. | Synthesiser 245 → 54 ms/s (−78%)<br>Mixer 35 → 3 ms/s (−91%) | Palace, Switch Lite, work finished on 18 Dec. In milliseconds of computing per second of play |
| **Reverb off.** It took more than half of the synthesiser's work, with 4-byte reads scattered over the RAM. Liartes's choice, after listening. | CPU 132.9 → 112.3 ms (−16%)<br>Frames/s 25.3 → 28.2 (+11%) | Tutorial's tunnel, 11 Dec, one run each |
| **The SPU's draw command.** Just one of the 37 commands: 2% of their number, 36% of the thread's time. Ten functions written by hand. | CPU 186.2 → 170.7 ms (−8%)<br>Frames/s 17.7 → 19.2 (+8%) | Palace, 19 Dec, two runs each |
| **Animations decoded once.** The game unpacked a whole block of poses to read a single one, at each frame and for each character. The blocks are kept and shared, in 12 MB at most. Measured together with the removal of repeated commands. | CPU 153.9 → 140.2 ms (−9%)<br>Frames/s 21.0 → 22.4 (+7%) | Palace, 22 Dec, one run each |
| **State machines, small maths, locks.** The scripts of characters and events, and short system calls. | CPU 142.0 → 133.9 ms (−6%)<br>Frames/s 22.3 → 24.0 (+8%) | Palace, 22 Dec, one run each |
| **SPU operations for ARM.** Divisions, roots, conversions and shifts rewritten and checked on the console, over all 2³² possible inputs for those with one operand. Measured together with the merging of index ranges on the display thread. | CPU 103.3 → 97.7 ms (−5%)<br>Frames/s 32.0 → 33.2 (+4%) | Palace, 22 Dec |

### Compiler: the gain that is spread out

Hundreds of tiny functions that would not be worth rewriting one by one.

| Change | Before → after | Measured |
|---|---|---|
| **Profile-guided optimisation (PGO).** One version counts what the game runs, and the next is compiled from these counts. Final profile: a scripted run in the emulator, one on a console, and a session played by Liartes. A first PGO at the Palace had given 169.1 → 144.0 ms: 17 to 21% less on the characters' threads, but only 0 to 9% on the three rendering threads. Those were the ones to rewrite by hand. | CPU 74.6 → 68.9 ms (−8%)<br>Frames/s 41.4 → 44.9 (+8%) | Palace, 23 Dec, one run each |
| **Whole-program analysis.** A tool reads the 94,087 functions and says which registers the caller really uses. The others are no longer stored to memory: 42 → 31 million instructions. | CPU 120.9 → 112.9 ms (−7%)<br>Code 195.6 → 152.5 MB (−22%) | Palace, 22 Dec, two runs each. The frame rate was held back by the screen |
| **Direct access to the game's memory.** An aligned 4 GB window replaces the bounds test at each read. | CPU 80.5 → 74.0 ms (−8%) | Tutorial, 13 Dec |
| **Vector registers in local variables.** The translated code read each PowerPC register from memory again. Kept in locals, they use the real registers. | CPU 167.0 → 162.0 ms (−3%)<br>Frames/s 19.6 → 20.1 (+3%) | Palace, 20 Dec, two runs each |

### Threads and pacing: spend at the right moment

The game's 22 threads, those that replace the SPUs and the port's own share three cores and a part of the fourth.

| Change | Before → after | Measured |
|---|---|---|
| **Three images in the swapchain.** With two, the GPU waited for the screen to give back the previous one. The amount of computing is the same, but no time is lost any more. | CPU 112.7 → 112.1 ms (−1%)<br>Frames/s 24.5 → 28.9 (+18%) | Palace, 22 Dec, two runs each |
| **A true 30 frames per second.** The game's clock follows one screen refresh out of two. 300 frames out of 300 last two refreshes, and the console gets some rest. | CPU use 303 → 231% of a core (−24%)<br>RAM bandwidth 7.1 → 5.6 GB/s (−21%) | Palace, 23 Dec, against a free frame rate |
| **Fewer threads, fewer relays.** A relay thread merged into the drawing thread, two physics tasks instead of four. The frame rate did not move. | CPU 112.5 → 107.0 ms (−5%) | Tutorial's tunnel, 12 Dec |

## Stutters

Holding 30 on average is not enough. From 23 December on, the average was good, and short drops came first. The most useful explanation came
from the trace: the game's logic is a chain of four threads (main, physics, characters, characters' bodies) that hand over to each other. It
takes about 30 ms of the 33 available, so any extra work spills over.

| Scene | Cause | Remedy | Before → after |
|---|---|---|---|
| **Route at the Palace's entrance** | A random reserve of frames, and a chain interrupted by other threads | Priority for the chain, a constant reserve of 38 ms | 14 → 0 or 1 refresh lost |
| **Dragon on the bridge** | 411 "hit" effects created in 48 frames, on about 8 soldiers | 4 identical effects at a time, less distant debris | 47 → 8 to 11 long frames |
| **Exploding barrels** | 175 pieces with predictive collision | Simple debris collision; past 64, the pieces fall through the ground | 583 → 68 ms lost; worst frame 73 → 41 ms |
| **Broken shelves** | The pieces hit each other | No collision between pieces | Worst frame 82 to 90 → 50 ms |
| **Arrival on the rampart** | A loading thread was spinning; slow decompression | A real pause, decompression rewritten, one 256 KB copy per task removed | 291 to 309 → 157 refreshes lost |
| **First hit of a session** | Shaders read from the SD card at their first draw | Shaders kept in RAM from the start | First frame 58 → 36 ms |
| **Phalanx, surrounded** | The AI's sorting, ray casts and the contact solver | Three native rewrites | 261 → 52 frames over 34 ms |

A fight never plays out the same way twice: the Phalanx row comes from a fixed position, with one run per version, and another run was
heavier. The reserve of frames has a price: a constant delay of about 38 ms between the controller and the screen, instead of a random 5 to
55 ms. The visible changes can be turned off in `settings.txt` ([README](README.md#settings)).

**The first start.** The shaders are translated and compiled on the console, from the player's own files. Preparing 744 programs went from 122
to 62 seconds on the Switch Lite, and later starts take 0.3 seconds. The brake was not the computing: every thread was waiting for the memory
allocator's single lock. With one allocator per thread, a batch of 75 shaders fell from 98.9 to 10.7 seconds.

## RAM

Two measurements that should not be confused:

- **Traffic** is what the console reads and writes at each frame. It went down by 40%: 286 → 172 MB per frame at the Palace, between versions
  1 and 11.
- **Occupancy** is the space taken. It went up by about 200 MB, by choice, because keeping a result avoids computing it again: 1,565 →
  1,771 MB of heap at the same place. Most of it came with the work on the shaders, which are kept in memory.

GPU memory reached 1,087 MB, with 1,055 textures, after 52 minutes of play on the Switch Lite, against 585 MB on arrival at the Palace.

**What freed space**

- **Thread stacks from 16 to 4 MB.** The real depth, measured, was never over 274 KB. The reserve that is never used went from about 480 to
  1,084 MB.
- **Machine code from 195.6 to 152.5 MB**, thanks to the whole-program analysis.
- **Unused textures given back** when memory runs short. Before that, a 14-minute session on a measurement build ended in a crash.
- **A file cache that gives up its oldest copies.** It used to refuse a write when memory was full, and the game waited forever.

**Why traffic matters so much.** One test showed it. On the same Switch Lite, with the same version, taking the RAM from 1600 to 2400 MHz gave
19% more frames (37.2 → 44.3 per second), with 13% less CPU and 8% less GPU time per frame. So the processor was spending a good part of its
time waiting for memory. The released version stays at 1600 MHz. The test served to choose what came next: hunt down avoidable reads and
copies, rather than instructions.

**And the battery?** It was never measured properly. The screenshots at the Palace still give an idea: 5.3 to 5.6 W for 16 frames per second on
14 December, 6.2 to 6.9 W for 45 on the 23rd. That is about 0.34, then 0.15 joules per frame. With the 30 frames per second cap, other views
show 4.4 to 5.0 W. The screen's brightness was not controlled.

## What did not work

**Slower than before**

- **The SPU's registers in local variables.** An SPU has 128 of them, ARM has 32: the compiler sends them back to the stack. From 98.5 to
  146.9 ms of CPU per frame. The same idea works very well for the PowerPC code.
- **Automatically generated native code** for the draw command: exact, but 17% of a core against 14% for the translated code. Written by hand,
  it became one of the best gains.
- **The GPU's tiled cache.** From 16.7 to 18.2 ms at best.
- **Avoiding a write by testing first.** The read misses the cache and blocks, while the write went off on its own: 158.6 → 161.2 ms.
- **Splitting the large particle list** over two threads: from 3 to 8 refreshes lost, up to 15 to 22.

**No measurable effect**

- **Changing only the priorities** when the cores are full: the wait moves elsewhere. It helped only once the work had been reduced.
- **A second physics thread.** Removed.
- **Fibers instead of threads.** Ruled out after a simple benchmark: all the waits together cost 1.1% of a core.
- **Memory prefetch** in the checksums and the indices. It is useful on the lists of characters, though.
- **Drawing the shadows every other frame.** No gain, and a black flicker on the character.

## Since the first release

From 25 December to 1 January, for 0.1.1 and 0.1.2. Same console, same clocks, the frame cap lifted.

| Change | Before → after | Measured |
|---|---|---|
| **The image chain first.** Four threads make an image one after the other: together 21.2 of its 21.7 ms. They now go before the others when the game is allowed 60 frames per second, as they already did at 30. | Frames/s 46.3 → 48.2 (+4%)<br>Phalanx 36.2 → 39.1 (+8%) | Palace and Phalanx, 31 Dec, both settings in turn in one run, 10 s each |
| **Shorter drawing commands.** Each vertex program was sent whole at every change: 46% of the words of a frame. Now only its number is sent, and a draw is one packet instead of about ten. | Display thread 11.3 → 10.9 ms (−3%)<br>Drawing thread 10.7 → 10.4 ms (−3%)<br>Total CPU: within the noise | Palace, 30 Dec, two runs each |
| **Direct drawing commands.** The constants of the shaders travel in one packet instead of many register writes, and the drawing thread copies them without the emulated SPU transfers. | CPU 69.9 → 67.4 ms (−4%)<br>Frames/s 45.9 → 46.8 (+2%) | Palace, 31 Dec, two runs each |
| **Waiting commands taken together.** The drawing thread fetched and checked its 5,800 commands per frame one by one. Those that only set a state now run in groups of up to 32. | Drawing thread 9.8 → 8.3 ms (−15%)<br>CPU 67.8 → 67.1 ms (−1%)<br>Frames/s: no change alone; 47.7 → 48.7 (+2%) once the image chain goes first | Palace, 31 Dec, four runs each. Nothing more at Phalanx |
| **A new profile for six files only**, those with new functions that the old profile did not know. Three minutes to build the version that counts, instead of 38. | CPU 72.2 → 70.6 ms (−2%)<br>Frames/s 46.6 → 47.5 (+2%) | Palace, 1 Jan, two runs each, with the two effects below |
| **Depth of field and distant characters back**, as in the original game. Paid with the gains above. | GPU about +1.5 ms<br>Frames/s 48.3 → 46.9 for the characters | Palace, 31 Dec. At 30 frames per second, no more late frames than without |
| **A packed program.** A small loader unpacks it at the start, in 0.9 s. | 152 → 44 MB on the card<br>The same speed | Palace, 31 Dec, two runs each |

**Two settings in one run.** Each start of the game has its own pace: 45.3 to 46.9 frames per second with nothing changed. Separate runs cannot
see a gain of 1 or 2% through that. Changing the setting every 10 seconds, inside one run, can.

**Kept, with no visible gain.** Three exact changes reduce the work, but the frame rate does not show it:

- **Long SPU transfers cut up in C**, instead of by the translated routine: 0.12 → 0.01 ms per frame for the two routines of the particles.
- **Vector permutations of a single register** read one register instead of two copies of it: 5,762 of the game's 8,037.
- **Return addresses that nothing reads** are no longer written: 68,297 of 222,940. With the permutations, the program is 1.6 MB smaller, and
  the CPU time is the same (75.0 and 74.9 ms).

**What did not work: removing the drawing thread.** The game's own thread often waits for it, so it was given the work. The frame rate fell
from 45.3 to 38.9: the same functions took a third longer there, probably because the two large programs push each other out of the caches.

**Nor did putting the game's graphics thread first too.** With the same priority as the image chain, it cost 1.85 frames per second.

**What players found**

- **The picture was too bright.** uam, the shader compiler, replaced a factor instead of adding it when it merged two multiplications. The
  brightness that the game measures came out squared, and the exposure stayed at its maximum.
- **No sky in one area, and the wrong fog on some objects.** One of the fog's settings no longer reached the vertex programs.
- **Only the first trophy was saved.** The PS3 lets a file take the name of another one, and the Switch refuses. The log of a play session
  showed it, not a player.

## The critical path of a port

This is not the order in which the work was done. It is the order we would follow if we started again, with one rule: **each step must make the
next one measurable, or save doing it twice.** It is a judgement made afterwards, and nobody has tested it on another port.

| | Step | Why here | Go on when |
|--:|---|---|---|
| 1 | **Choose the base** that already goes furthest on the console | Everything else is grafted onto it | The whole game compiles |
| 2 | **Run right, even if slowly**: freezes, crash reports, a mandatory pass in the emulator | A game that freezes cannot be optimised | A level can be played without a freeze |
| 3 | **Make the measurement reliable**: real frames, no frame cap, three images in the swapchain, a busy scene, a fixed camera | A plateau set by the screen hides the gains | Two identical runs give the same figure |
| 4 | **Find the wall**: tests at another RAM clock and at another resolution, a trace, a first PGO trial | It says what to rewrite, and what to leave to the compiler | The chain of threads that sets the frame time is known |
| 5 | **Mechanical gains over all of the code**: registers in local variables, direct memory access, whole-program analysis | They change the profile, and so the list of rewrites | The profile stops moving |
| 6 | **Do less**: hidden objects, copies, animations, silent voices | No point in speeding up what can be removed | The profile shows no more repeated work |
| 7 | **Rewrite in native code** what is still concentrated | It costs the most and carries the most risk | The work that remains is spread out |
| 8 | **Pacing and priorities** | No effect while the cores are full | A stable 30 frames per second |
| 9 | **Stutters and long sessions** | An average does not show them | An hour of play without an incident |
| 10 | **Final PGO** | Any change to the code makes the profile out of date | The code is frozen |
| 11 | **The "new player" test**, with an empty SD card, then the release | It is the only run that starts from what players will have | |

**Beside the path, in parallel:** the shaders, the sound and the first start. The shaders are still urgent: above 33 ms of GPU time per frame,
CPU gains no longer show.

**What we did too late**

- **The swapchain.** The plateau was noticed on 5 December, but the third image only came on the 22nd. In between, the frame rates were
  misleading.
- **The whole-program analysis.** Done on 22 December, after a large part of the native rewrites.
- **The RAM test at 2400 MHz.** Done on 23 December, although it showed that the CPU mostly waits for memory.
- **PGO.** Done five times. Twice would have been enough: once to diagnose, once at the end.
- **The mandatory pass in the emulator.** Imposed on 23 December, after a black screen on a console.
- **Long play sessions.** In two days, Liartes's sessions revealed faults that the fixed scenes did not show. They belong from step 6 on.

If only one step were to be remembered, it would be the third.

## Limits, and where the figures come from

**Limits of 0.1.2**

- Drops of a few seconds remain with large explosions and many particles, and when many breakable objects and characters meet.
- Docked mode has not been tried.
- The motion blur and the reverb are off by default. The first can be turned back on in `settings.txt`.
- What comes next: native versions of the particle programs, and less work for the thread that prepares the drawing.

**Method**

- The Palace tables were computed again from the consoles' raw logs, over the 10-second windows where the character stands still. The other
  values come from the work journal kept during the project.
- Some rows rest on a single run each; they say so.
- One flattering comparison was left out: two measurements in the tutorial's tunnel, 78 then 31 ms of CPU, did not show the same place.
- This document was written by Claude Code, from these logs, for Liartes.

The projects this port is made from, and their licenses, are in the [README](README.md#credits) and in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
