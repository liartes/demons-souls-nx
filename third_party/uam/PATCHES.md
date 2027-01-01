# uam in SwitchWakerHD

uam 1.1.0, https://github.com/devkitPro/uam at `5a5afc2` (LICENSE: zlib for uam's own files, MIT for
mesa-imported/). Built by `CMakeLists.txt` (no meson) as the static library `uamlib`; the renderer uses
it through `uam_api.h` (init / compile, one thread only). `generated/` holds what meson would produce
with bison, flex and mako: rerun `tools/generate.sh` (bison, flex, python3-mako; e.g. the `uam-host`
Docker image) after editing a `.yy`, `.ll`, `.y`, `.l` or `ir_expression_operation.py`.

Every change to upstream files is marked `SwitchWakerHD patch N`.

1. **Real mutexes** (`mesa-imported/c11/threads.h`). Upstream's header is a single-threaded stub; it
   now maps to pthread mutexes. uam is still NOT reentrant (static `gl_context` in
   `source/glsl_frontend.cpp`; three threads crash even with these mutexes): compile on one thread.
2. **DKSH in memory**: `DekoCompiler::WriteDksh(std::vector<uint8_t>&)` next to `OutputDksh`, same
   bytes without a file (`source/compiler_iface.*`).
3. **Log callback** (`source/uam_log.h`, `source/mini-os.c`): the frontend's and the compiler
   interface's `fprintf(stderr)`, Mesa's `_mesa_warning` / out-of-memory messages, `os_log_message`
   and nv50_ir's `ERROR()` (a no-op in release builds before) go to `uam_set_log_callback` (stderr
   when unset). `uam::compile` collects them in `Result::log`.
4. **No exit()/abort() from CompileGlsl**: the `exit(1)` in `st_glsl_to_tgsi.cpp`, the `abort()` in
   `lower_mat_op_to_vec.cpp` and `nv50_ir_from_tgsi.cpp`, nv50_ir's `FATAL()` and flex's
   `YY_FATAL_ERROR` (both lexers) call `uam_fatal()`, which logs and `longjmp`s back to
   `DekoCompiler::CompileGlsl`; the compile returns false and what it had allocated is leaked.
   Mesa's `assert`/`unreachable` stay compiled out (`NDEBUG` is always defined for `uamlib`); the
   `abort()`s in `ir_validate.cpp` exist only in `DEBUG` builds.
5. **Resident frontend** (`DekoCompiler::SetFrontendResident`, `uam::init(true)`): Mesa's built-in
   GLSL function library and type tables are built on the first compile and kept, instead of being
   rebuilt and freed around every `DekoCompiler` as the uam tool does. Same bytes; about 20 % less
   compile time on the host.
6. **Deterministic scheduling data** (`mesa-imported/codegen/nv50_ir.cpp`, `Instruction::init`):
   `sched` starts at 0x7e0. `SchedDataCalculatorGM107::setDelay` reads the wait mask of the next
   block's first instruction before that block is visited, i.e. uninitialised heap memory (valgrind:
   "Conditional jump or move depends on uninitialised value(s)" in `setDelay`). Upstream uam's stall
   counts therefore depend on what the heap held: compiled in one process after other shaders, 89 of
   the prototype's 1561 Cemu shaders came out different from the uam tool's files, and a fresh run of
   the prototype's own uam binary no longer reproduces 5 of the reference files it wrote. 0x7e0 (no
   barrier, nothing to wait on) is what the scheduler gives every instruction before it runs.

7. **No dual issue** (`mesa-imported/codegen/nv50_ir_emit_gm107.cpp`, `SchedDataCalculatorGM107::setDelay`):
   uam's Maxwell dual-issue scheduling (README: "enhanced with new experimental findings"; Mesa 20.1,
   which gfx/gl runs on, never dual-issues) made 4x8-pixel blocks (one 32-thread fragment warp) of
   sunlit surfaces flicker with wrong lighting on Outset and in Dragon Roost Cavern. Bisected on the
   console (2026-10-07) with the renderer's load-time patch of the scheduling words: as compiled =
   specks, no dual issue = clean, same fps. Every instruction now gets its normal stall count instead
   of a zero-delay pair.

8. **Stall 2 before a new block** (`mesa-imported/codegen/nv50_ir_emit_gm107.cpp`,
   `SchedDataCalculatorGM107::setDelay`; found in SwitchWaker, its patch 8, devkitPro/uam#7): Mesa
   20.1's rule restored. A dependency barrier becomes active one clock after the instruction that
   sets it, so Mesa gives an instruction that sets one stall 2 when the next instruction is in another
   block (whose waits are not known yet). uam asked the next block's entry instead, and that entry's
   "wait on every barrier" is only added when the block is visited: the last instruction of a block
   got stall 1 and the next block's first one could pass the barrier before it was active. On
   SwitchWaker's console (2026-10-08) the light volumes' fragment epilogue `MOV R0, 1.0` overwrote
   `IPA.SAT R3 = a[0x8c] * R0` (R0 = 1/w) before the IPA read it: flickering 4x8-pixel specks on every
   torch halo. Not seen here yet (latent: same uam, same pattern possible in any shader whose block
   ends on a barrier-setting instruction). The DKSH compiler name gains "patch 8", so every cached
   DKSH is rebuilt.

9. **Multiplies where 0 wins, on request** (`source/compiler_iface.h`, `source/compiler_iface.cpp`,
   `DekoCompiler::SetMulZeroWins`; Demon's Souls NX, 2026-12-22): sets nv50_ir's `io.mul_zero_wins`, so
   every float multiply (and multiply-add) gets Maxwell's FMZ mode: 0 times anything is 0, INF and NaN
   too. TGSI has a property for it and GLSL has no word for it. The RSX's vertex programs multiply that
   way; written out in the shader it took two comparisons and a selection a component. Off unless asked
   for: the code of the other programs is unchanged. Ryujinx does not know the mode (plain product).

10. **Several compiles at the same time** (Demon's Souls NX, 2026-12-23): what a compile writes outside its own
   objects is the thread's now: the log callback and the fatal-error jump (`source/mini-os.c`, `uam_log.h`),
   `SetMulZeroWins`, `SetOptimizeConservatively` (`source/glsl_frontend.cpp`: two contexts written once, one
   for each choice, then only read), the passes' flags, which `CompileBest` changes between its tries
   (`nv50_ir_peephole.cpp`), the constants' `in_array` (`st_glsl_to_tgsi.cpp`) and `tgsi_ureg.c`'s
   `error_tokens`. The setters are therefore for the compiles of the calling thread. Mesa locks the rest (types,
   built-ins). Checked on a PC: 726 programs compiled on four threads, the same DKSH to the byte as one at a
   time (293 differed before the flags were per thread); ThreadSanitizer finds nothing in uam.

    In the game its malloc, calloc, realloc and free are renamed too (`uam_rename.cmake`), to an allocator with a
    cache for each thread (`src/gpu/nx_thread_alloc.cpp`): newlib's has one lock, and with it three threads at 97 % of
    the CPU compiled no faster than one.

11. **Factors of chained multiplies add up** (`nv50_ir_peephole.cpp`, `tryCollapseChainedMULs`; Demon's Souls NX,
   2026-12-30): a multiply by a power of two becomes the factor (`postFactor`) of the multiply before or after it. With one on
   each side, `((x / 2) * c) / 8`, the second factor was written over the first, and the result was twice too large. They add
   up now, and past what the instruction can hold (1/8 to 8) the multiply stays. Demon's Souls ends the average luminance of
   its image this way, so it read the square of it and kept its exposure at the maximum (issue 11: white walls in the Nexus).
   (lp3-nx found and fixed the same fault before: patch 9 of the Dark Souls II port's uam.)

12. **An inverted zero test of a SET_AND / SET_OR / SET_XOR** (from wwe2k14-nx, by the Dark Souls II port's uam patch 10;
   `ConstantFolding::opnd`, `case OP_SET`): `!(a && p)` was folded to `!a && p`; such an origin now folds only for `> 0` and
   `!= 0`. No fault seen in Demon's Souls from it.

Check: `uam_dksh_test` (`-DWWHD_UAM_TEST=ON`) compiles a directory of GLSL files in one process and
compares the DKSH bytes with reference files written by the `uam` tool (target `uam_tool`), one
process per shader.
