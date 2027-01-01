cmake_minimum_required(VERSION 3.24)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE AND DEFINED ENV{DEVKITPRO})
	set(CMAKE_TOOLCHAIN_FILE "$ENV{DEVKITPRO}/cmake/Switch.cmake")
endif()

project(demons-souls-nx VERSION 0.1.2 LANGUAGES C CXX ASM)
set(DESNX_BUILD 147)     # one more for each NRO given to someone: the log and the crash report say it

if(NOT NINTENDO_SWITCH)
	message(FATAL_ERROR "DemonSoulsNX targets the Nintendo Switch: configure it with the devkitA64 toolchain.")
endif()

if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_C_FLAGS_RELEASE "-O2 -DNDEBUG")

# libnx, deko3D, SDL2 and zlib: desnx::libraries
include(cmake/desnx_libraries.cmake)

# frame pointers keep the crash reports readable
add_compile_options(-Wall -Wextra -fno-omit-frame-pointer)
# The process is one static executable: -fPIE in place of the -fPIC devkitPro's cmake asks for every library
# (CMAKE_POSITION_INDEPENDENT_CODE), so GCC may inline a lifted function into its callers and reads a global without
# the GOT; no errno from the math functions (nothing reads it), so sqrtf is one instruction and its loops vectorize;
# no trapping math (the FP exceptions are never enabled). As boku3-nx builds its lifted code.
option(DESNX_FAST_FLAGS "-fPIE, -fno-math-errno, -fno-trapping-math everywhere" ON)
if(DESNX_FAST_FLAGS)
	add_compile_options(-fPIE -fno-math-errno -fno-trapping-math)
endif()

# ---------------------------------------------------------------------------
# Switch platform layer: logs, memory, guest memory, files, the GPU and the cores
# ---------------------------------------------------------------------------
add_library(desnx_platform STATIC
	src/platform/nx_crash.c
	src/platform/nx_data.c
	src/platform/nx_guest.c
	src/platform/nx_install.c
	src/platform/nx_log.c
	src/platform/nx_settings.c
	src/platform/nx_system.c
	src/platform/nx_vfs.c
)
target_include_directories(desnx_platform PUBLIC src)
# nx_settings.c holds assets/settings.txt, which it writes at the first start
set_source_files_properties(src/platform/nx_settings.c PROPERTIES OBJECT_DEPENDS ${CMAKE_SOURCE_DIR}/assets/settings.txt
	COMPILE_DEFINITIONS DESNX_SETTINGS_TEXT="${CMAKE_SOURCE_DIR}/assets/settings.txt")
# ps3recomp's header-only checks on game paths (ps3emu/vfs_path.h)
target_include_directories(desnx_platform PRIVATE third_party/ps3recomp/include)
# The libraries link into whatever uses the platform layer, but their headers stay its own: the
# lifted code keeps the include folders it compiles with (zlib's portlibs folder only), or every
# chunk would compile again, for hours
target_link_libraries(desnx_platform
	PUBLIC ZLIB::ZLIB
	PRIVATE desnx::libraries
	INTERFACE $<LINK_ONLY:desnx::libraries>)

# ---------------------------------------------------------------------------
# ps3recomp's runtime, built for Horizon from the vendored sources as they are. src/hos stands
# in for the POSIX pieces Horizon does not have: shim headers searched first, a header forced
# into every source, its implementations, and mbedTLS's platform settings (docs/build.md).
# ---------------------------------------------------------------------------
option(DESNX_RUNTIME "Build ps3recomp's runtime library" ON)
if(DESNX_RUNTIME)
	# the runtime for a game in a module of its own, which the European disc needs (Soulbrandt's docs/132)
	set(PS3RECOMP_GAME_SPLIT ON CACHE BOOL "" FORCE)
	set(PS3RECOMP_UPNP OFF CACHE BOOL "" FORCE)
	add_subdirectory(third_party/ps3recomp EXCLUDE_FROM_ALL)
	target_include_directories(ps3recomp_runtime BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/src/hos/include)
	target_include_directories(ps3recomp_runtime PRIVATE ${DEVKITPRO}/portlibs/switch/include)
	target_compile_options(ps3recomp_runtime PRIVATE "SHELL:-include ${CMAKE_SOURCE_DIR}/src/hos/hos_compat.h")
	target_compile_definitions(ps3recomp_runtime PRIVATE
		"MBEDTLS_USER_CONFIG_FILE=\"${CMAKE_SOURCE_DIR}/src/hos/hos_mbedtls_config.h\"")
	target_sources(ps3recomp_runtime PRIVATE ${CMAKE_SOURCE_DIR}/src/hos/hos_compat.c)
	# mbedTLS and others name their files (__FILE__): without the folder of whoever builds the NRO
	target_compile_options(ps3recomp_runtime PRIVATE -fmacro-prefix-map=${CMAKE_SOURCE_DIR}/=)
	# The portable renderer (libs/video/rsxcore on libs/video/gpu) and its route switch, rsx_out (stage 12).
	# Defined here, PRIVATE to the runtime and the host side: ps3recomp's own PS3RECOMP_RSX_HAL option makes it
	# PUBLIC, which would put it on every lifted chunk's command line and compile them all again, for hours
	target_compile_definitions(ps3recomp_runtime PRIVATE PS3RECOMP_RSX_HAL=1)
	# The SPU runtime's native blocks (the ring, the synth, the waits) at -O3 like the lifted code: at -O2 GCC left
	# spu_helpers.h's four-lane loops (spu_a, spu_shli...) scalar, through the stack, in ring_lazy (20% of image 2);
	# so did -O3 (2026-12-09): the helpers are vectors now (spu_helpers.h), and this stays off
	option(DESNX_SPU_RT_O3 "the SPU runtime's sources at -O3" OFF)
	# -mtp=tpidr_el0 for them too, as the lifted code: their thread-locals were a call to __aarch64_read_tp each
	# (1.2% of SPU image 2, in ring_lazy's every command). They run on SPU threads only, made by pthread_create,
	# which sets TPIDR_EL0 (nx_game_threads.c); the rest of the runtime keeps -mtp=soft for libnx's own threads.
	option(DESNX_SPU_RT_TP "the SPU runtime's sources with -mtp=tpidr_el0" ON)
	file(GLOB DESNX_SPU_RT ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/spu/*.c)
	set(DESNX_SPU_RT_OPTS "")
	if(DESNX_SPU_RT_O3)
		list(APPEND DESNX_SPU_RT_OPTS -O3)
	endif()
	if(DESNX_SPU_RT_TP)
		list(APPEND DESNX_SPU_RT_OPTS -mtp=tpidr_el0)
	endif()
	if(DESNX_SPU_RT_OPTS)
		set_source_files_properties(${DESNX_SPU_RT} TARGET_DIRECTORY ps3recomp_runtime PROPERTIES COMPILE_OPTIONS "${DESNX_SPU_RT_OPTS}")
	endif()
	# newlib hides it, and libnx has no such clock: hos_compat.c answers it (--wrap=clock_gettime)
	target_compile_definitions(ps3recomp_runtime PRIVATE CLOCK_THREAD_CPUTIME_ID=3)
	target_include_directories(ps3recomp_runtime PRIVATE ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/video/gpu)
	# Ring command 33 of SPU image 2 written natively (runtime/spu/spu_draw_hook.c): -O3 as the lifted code it
	# stands for (the runtime's other sources stay at -O2)
	set_property(SOURCE ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/spu/spu_draw_hook.c TARGET_DIRECTORY ps3recomp_runtime
		APPEND PROPERTY COMPILE_OPTIONS -O3)
	# The compile service's spv target, for the game's shaders on the console (stage 12c): glslang and
	# SPIRV-Tools, fetched and built here (cmake/desnx_shader_compilers.cmake), PRIVATE as the rest
	include(cmake/desnx_shader_compilers.cmake)
	target_sources(ps3recomp_runtime PRIVATE
		${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/video/gpu/gpu_shader_spv.cpp
		${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/video/gpu/gpu_shader_spv_edit.cpp)
	target_compile_definitions(ps3recomp_runtime PRIVATE PS3RECOMP_RSX_HAL_SPV=1)
	target_link_libraries(ps3recomp_runtime PRIVATE
		glslang glslang-default-resource-limits SPIRV-Tools-opt SPIRV-Tools-static)
	# The game's movies: FFmpeg's MPEG-2 decoder, linked in
	option(DESNX_MOVIES "play the game's movies (fetches FFmpeg's source and builds its MPEG-2 decoder)" ON)
	if(DESNX_MOVIES)
		include(cmake/desnx_ffmpeg.cmake)
	endif()
	add_custom_target(desnx_runtime ALL DEPENDS ps3recomp_runtime)
endif()

# ---------------------------------------------------------------------------
# The host side of the game's build: everything Soulbrandt's des_boot holds but the lifted code.
# ps3recomp's PPU boot scaffold, the HLE NID table (made from the runtime's own modules, not
# from the game) and Soulbrandt's game-specific code, with the flags Soulbrandt builds them with
# (its port/CMakeLists.txt). docs/build.md.
# ---------------------------------------------------------------------------
option(DESNX_HOST "Build the host side of the game (with DESNX_RUNTIME)" ON)
if(DESNX_RUNTIME AND DESNX_HOST)
	find_package(Python3 REQUIRED COMPONENTS Interpreter)
	set(PS3RECOMP ${CMAKE_SOURCE_DIR}/third_party/ps3recomp)
	set(SOULBRANDT_PORT ${CMAKE_SOURCE_DIR}/third_party/soulbrandt/port)

	add_custom_command(
		OUTPUT ${CMAKE_BINARY_DIR}/host/hle_nid_table.cpp
		COMMAND ${Python3_EXECUTABLE} -I ${PS3RECOMP}/tools/gen_hle_nids.py --all --out ${CMAKE_BINARY_DIR}/host/hle_nid_table.cpp
		DEPENDS ${PS3RECOMP}/tools/gen_hle_nids.py
		WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
		COMMENT "Generating the HLE NID table from the runtime's modules"
		VERBATIM
	)

	# The port functions the lifted code calls by name (Soulbrandt's port/CMakeLists.txt, DES_SPLIT)
	set(DESNX_SPLIT_GEN ${CMAKE_BINARY_DIR}/split_gen)
	execute_process(COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/gen_split.py
		${SOULBRANDT_PORT} ${PS3RECOMP} ${CMAKE_SOURCE_DIR}/work/spu ${DESNX_SPLIT_GEN} COMMAND_ERROR_IS_FATAL ANY)

	# What the SPU hooks read of the registers, from their sources (tools/spu_dead.py, hook_reads): the texts made below depend
	# on it, so that a hook that reads one more register gets it. Written when the registers change only (ninja looks: restat).
	set(DESNX_SPU_HOOKS ${CMAKE_BINARY_DIR}/spu_hooks.txt)
	file(GLOB _spu_hook_files ${PS3RECOMP}/runtime/spu/*.c ${PS3RECOMP}/runtime/spu/*.inc)
	add_custom_command(OUTPUT ${DESNX_SPU_HOOKS}
		COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/spu_dead.py --hooks ${DESNX_SPU_HOOKS}
		DEPENDS ${_spu_hook_files} ${CMAKE_SOURCE_DIR}/tools/spu_dead.py
		COMMENT "The registers the SPU hooks read" VERBATIM)

	# SPU image 5's native blocks (runtime/spu/spu_fx_hook.c): their bodies generated from the lifted code
	# (tools/spu_block_gen.py), -O3 as the lifted code
	set(DESNX_SPU_GEN ${CMAKE_BINARY_DIR}/spu_gen)
	set(_fx_lifted ${CMAKE_SOURCE_DIR}/work/spu/spu_0004_at_0178CC00/spu_recomp.c)
	add_custom_command(OUTPUT ${DESNX_SPU_GEN}/spu_fx_gen.inc
		COMMAND ${CMAKE_COMMAND} -E make_directory ${DESNX_SPU_GEN}
		COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/spu_block_gen.py ${_fx_lifted}
			${DESNX_SPU_GEN}/spu_fx_gen.inc spu_fx_8bc0=8BC0:913C,8DBC=5D40:5D9C,X9780,X9734 spu_fx_89f8=89F8:8B2C,X8B48
			spu_fx_e230=E230:F064 spu_fx_e1d0=E1D0:E22C
		DEPENDS ${_fx_lifted} ${CMAKE_SOURCE_DIR}/tools/spu_block_gen.py ${CMAKE_SOURCE_DIR}/tools/spu_dead.py ${DESNX_SPU_HOOKS}
		COMMENT "Generating SPU image 5's native blocks" VERBATIM)
	add_custom_target(desnx_spu_gen DEPENDS ${DESNX_SPU_GEN}/spu_fx_gen.inc)
	add_dependencies(ps3recomp_runtime desnx_spu_gen)
	set(_fx_hook ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/spu/spu_fx_hook.c)
	set_property(SOURCE ${_fx_hook} TARGET_DIRECTORY ps3recomp_runtime APPEND PROPERTY COMPILE_OPTIONS -O3)
	set_property(SOURCE ${_fx_hook} TARGET_DIRECTORY ps3recomp_runtime APPEND PROPERTY INCLUDE_DIRECTORIES ${DESNX_SPU_GEN})
	set_property(SOURCE ${_fx_hook} TARGET_DIRECTORY ps3recomp_runtime APPEND PROPERTY OBJECT_DEPENDS
		${DESNX_SPU_GEN}/spu_fx_gen.inc)

	# Objects, not an archive: Soulbrandt compiles these into des_boot itself, and from an archive
	# the linker would leave out what nothing asks for by name. ppu_hle.cpp has an empty weak
	# ppu_hle_register_all, so the NID table's real one would never be taken, and missing_stubs.cpp
	# sets its hooks from a static constructor.
	add_library(desnx_host OBJECT
		${CMAKE_BINARY_DIR}/host/hle_nid_table.cpp
		${PS3RECOMP}/runtime/ppu/ppu_loader.cpp
		${PS3RECOMP}/runtime/ppu/ppu_hle.cpp
		${PS3RECOMP}/runtime/ppu/ppu_fs.cpp
		${PS3RECOMP}/runtime/ppu/ppu_sysprx.cpp
		${PS3RECOMP}/runtime/ppu/tests/boot_main.cpp
		${PS3RECOMP}/runtime/ppu/game_host.c        # takes the game's module, linked in
		${SOULBRANDT_PORT}/des_game_title.c         # the port functions the lift calls
		${SOULBRANDT_PORT}/missing_stubs.cpp
		${SOULBRANDT_PORT}/des_heap.cpp
		${SOULBRANDT_PORT}/des_region.cpp
		${SOULBRANDT_PORT}/des_options.cpp
		${SOULBRANDT_PORT}/des_aspect.cpp
		${SOULBRANDT_PORT}/des_hud.cpp
		${SOULBRANDT_PORT}/des_menu_mouse.cpp
		${SOULBRANDT_PORT}/des_menu_sfx.cpp
		${SOULBRANDT_PORT}/des_chrins.cpp
		${SOULBRANDT_PORT}/des_guest_exit.cpp
		${SOULBRANDT_PORT}/des_souls_use.cpp
		${SOULBRANDT_PORT}/des_respec.cpp
		${SOULBRANDT_PORT}/des_dbgmenu.cpp
		${SOULBRANDT_PORT}/des_keybinds.cpp
		${SOULBRANDT_PORT}/des_item_hotkeys.cpp
		${SOULBRANDT_PORT}/des_luagc.cpp
		${SOULBRANDT_PORT}/des_luaheap.cpp
		${SOULBRANDT_PORT}/des_memstat.cpp
		${SOULBRANDT_PORT}/des_vram.cpp
		${SOULBRANDT_PORT}/des_areas.cpp
		${SOULBRANDT_PORT}/des_limits.cpp
		${SOULBRANDT_PORT}/des_sound_banks.cpp
		${SOULBRANDT_PORT}/des_chr_types.cpp
		${SOULBRANDT_PORT}/des_point_lights.cpp
		${SOULBRANDT_PORT}/des_plugins.cpp
		${SOULBRANDT_PORT}/des_pantheon.cpp
		${SOULBRANDT_PORT}/des_prework.cpp
		${SOULBRANDT_PORT}/des_pso_predict.cpp
		${SOULBRANDT_PORT}/des_route.cpp
		${SOULBRANDT_PORT}/des_seamless.cpp
		${SOULBRANDT_PORT}/des_seamless_game.cpp
		${SOULBRANDT_PORT}/des_seamless_scripts.cpp
		${SOULBRANDT_PORT}/des_seamless_save.cpp
		${SOULBRANDT_PORT}/des_seamless_roster.cpp
		${SOULBRANDT_PORT}/des_seamless_notice.cpp
		${SOULBRANDT_PORT}/des_ui_stub.cpp
		${SOULBRANDT_PORT}/des_game_host.cpp
		${CMAKE_SOURCE_DIR}/src/platform/nx_port_glue.c
		${CMAKE_SOURCE_DIR}/src/platform/nx_game_main.c   # the Switch's start, before the boot's main
		${CMAKE_SOURCE_DIR}/src/platform/nx_sdl3.c        # the game's sound and controls
		${CMAKE_SOURCE_DIR}/src/platform/nx_game_threads.c   # detached threads, which libnx lacks
		${CMAKE_SOURCE_DIR}/src/platform/nx_env.c
		${CMAKE_SOURCE_DIR}/src/platform/nx_place.c
		${CMAKE_SOURCE_DIR}/src/platform/nx_display.c   # when the screen shows its images (the frame pacing)
		${CMAKE_SOURCE_DIR}/src/platform/nx_screen.c   # the start's "Preparing the shaders" screen
		${CMAKE_SOURCE_DIR}/src/platform/nx_game_files.c   # the game files compared with the disc's at the first start
		${CMAKE_SOURCE_DIR}/src/platform/nx_vmx_selftest.c   # ppu_vmx_neon.h checked at boot
		${CMAKE_SOURCE_DIR}/src/platform/nx_image.c
		${CMAKE_SOURCE_DIR}/src/platform/nx_salty.c
		${CMAKE_SOURCE_DIR}/src/platform/nx_sync.c
		${CMAKE_SOURCE_DIR}/src/platform/nx_pages.c
		${CMAKE_SOURCE_DIR}/src/platform/nx_des_threads.c    # two of the game's thread splits (tools/thread_patch.py)
		${CMAKE_SOURCE_DIR}/src/platform/nx_des_cull.c       # the models looked at before they are drawn (tools/thread_patch.py)
		${CMAKE_SOURCE_DIR}/src/platform/nx_des_area.cpp      # DES_AREA: an area loaded on demand
		${CMAKE_SOURCE_DIR}/src/platform/nx_des_cheats.cpp    # DES_GOD, DES_ATK, DES_SOULS
		${CMAKE_SOURCE_DIR}/src/platform/nx_switch_bench.c   # what a wait costs (DESNX_SWITCH_BENCH)
		${CMAKE_SOURCE_DIR}/src/platform/nx_waits.c          # who waits, how often (DESNX_WAITS)
		${CMAKE_SOURCE_DIR}/src/platform/nx_game_io.c        # the game's file I/O, counted
		${CMAKE_SOURCE_DIR}/src/platform/nx_cache_mem.c      # the game's cache (/dev_hdd1) in memory
		${CMAKE_SOURCE_DIR}/src/platform/nx_osk.c            # the PS3's on-screen keyboard, the Switch's
		${CMAKE_SOURCE_DIR}/src/platform/nx_button_icons.cpp # the PS3's buttons in the prompts, the Switch's
		${SOULBRANDT_PORT}/ui/src/button_pages.cpp           # their pictures
	)
	dkp_add_embedded_binary_library(desnx_icon_font ${SOULBRANDT_PORT}/ui/res/fonts/AlegreyaSans-Bold.ttf)
	target_link_libraries(desnx_host PRIVATE desnx_icon_font)
	set_property(SOURCE ${CMAKE_SOURCE_DIR}/src/platform/nx_button_icons.cpp ${SOULBRANDT_PORT}/ui/src/button_pages.cpp
		APPEND PROPERTY INCLUDE_DIRECTORIES ${SOULBRANDT_PORT}/ui/src ${PS3RECOMP}/libs/font)
	set_property(SOURCE ${CMAKE_SOURCE_DIR}/src/platform/nx_game_main.c ${CMAKE_SOURCE_DIR}/src/platform/nx_screen.c
		APPEND PROPERTY COMPILE_DEFINITIONS DESNX_VERSION="${PROJECT_VERSION}" DESNX_BUILD="${DESNX_BUILD}")
	set_property(SOURCE ${CMAKE_SOURCE_DIR}/src/platform/nx_screen.c
		APPEND PROPERTY INCLUDE_DIRECTORIES ${PS3RECOMP}/libs/font)   # stb_truetype.h
	set_target_properties(desnx_host PROPERTIES C_STANDARD 17 CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
	target_include_directories(desnx_host BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/src/hos/include)
	target_include_directories(desnx_host PRIVATE
		${PS3RECOMP}/include ${PS3RECOMP}/runtime/ppu ${PS3RECOMP}/libs/video
		${SOULBRANDT_PORT}/ui/include ${CMAKE_SOURCE_DIR}/src/platform ${DESNX_SPLIT_GEN}
		${PS3RECOMP}/third_party/mbedtls/include
		${DEVKITPRO}/portlibs/switch/include)
	target_compile_options(desnx_host PRIVATE
		"SHELL:-include ${CMAKE_SOURCE_DIR}/src/hos/hos_compat.h"
		"SHELL:-include ${PS3RECOMP}/include/ps3emu/game_split.h"
		-fwrapv -fno-strict-aliasing -ffp-contract=off
		-Wno-unused-parameter -Wno-unused-variable -Wno-unused-function -Wno-unused-label
		-Wno-unused-but-set-variable)
	# a lift without a shadow stack, and no developer cheats (Soulbrandt's defaults); the boot and the port reach
	# the renderer through the portable renderer's route switch (PS3RECOMP_RSX_HAL, as for the runtime above)
	target_compile_definitions(desnx_host PRIVATE _GNU_SOURCE DS_NO_SHADOW_STACK PS3RECOMP_RSX_HAL=1
		PS3_GAME_SPLIT PS3_GAME_MODULE_NAME="des_game" PS3_GAME_MODULE_INIT="des_game_init")
	target_include_directories(desnx_host PRIVATE ${PS3RECOMP}/libs/video/gpu)
	set_property(SOURCE ${SOULBRANDT_PORT}/des_options.cpp ${SOULBRANDT_PORT}/des_menu_sfx.cpp
		APPEND PROPERTY COMPILE_DEFINITIONS DES_DEV=0 DESNX_CHEATS)
	target_link_libraries(desnx_host PUBLIC ps3recomp_runtime)

	# The deko3D backend of the portable renderer and the core compiled for it (stage 12,
	# docs/deko3d.md), with the built-in passes' shaders uam compiles here and the NRO embeds
	nx_add_shader_program(blit_vsh src/gpu/shaders/blit_vsh.glsl vert)
	nx_add_shader_program(blit_fsh src/gpu/shaders/blit_fsh.glsl frag)
	nx_add_shader_program(depthfar_fsh src/gpu/shaders/depthfar_fsh.glsl frag)
	dkp_add_embedded_binary_library(desnx_gpu_shaders blit_vsh blit_fsh depthfar_fsh)
	# with the game's shaders compiled on the console: SPIR-V to GLSL (SPIRV-Cross) to DKSH (uam)
	add_subdirectory(third_party/uam EXCLUDE_FROM_ALL)
	# the compile threads' own allocator (src/gpu/nx_thread_alloc.h): rpmalloc, its mapping functions ours
	add_library(desnx_rpmalloc OBJECT third_party/rpmalloc/rpmalloc.c)
	target_include_directories(desnx_rpmalloc PRIVATE third_party/rpmalloc/switch)
	target_compile_definitions(desnx_rpmalloc PRIVATE RPMALLOC_CONFIGURABLE=1 ENABLE_OVERRIDE=0 ENABLE_PRELOAD=0
		sysconf=nx_rpmalloc_sysconf)
	target_compile_options(desnx_rpmalloc PRIVATE -w)
	add_library(desnx_gpu OBJECT src/gpu/gpu_dk.c src/gpu/rsxc_dk.c src/gpu/gpu_dk_sc.cpp src/gpu/nx_thread_alloc.cpp
		src/gpu/dk_store.c src/gpu/dk_ps_memo.c src/gpu/dk_shader_list.c)
	# the shaders the game is known to draw with (tools/shaders/shader_list.cpp): numbers only, in the program
	set_source_files_properties(src/gpu/dk_shader_list.c PROPERTIES
		COMPILE_DEFINITIONS "DESNX_SHADER_LIST=\"${CMAKE_SOURCE_DIR}/assets/shader_list.txt\""
		OBJECT_DEPENDS ${CMAKE_SOURCE_DIR}/assets/shader_list.txt)
	target_include_directories(desnx_gpu PRIVATE third_party/rpmalloc)
	set_target_properties(desnx_gpu PROPERTIES C_STANDARD 17 CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
	target_include_directories(desnx_gpu BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/src/hos/include)
	target_include_directories(desnx_gpu PRIVATE
		${CMAKE_SOURCE_DIR}/src/gpu ${PS3RECOMP}/include ${PS3RECOMP}/libs/video ${PS3RECOMP}/libs/video/gpu
		${PS3RECOMP}/libs/video/rsxcore ${DEVKITPRO}/portlibs/switch/include)
	target_compile_options(desnx_gpu PRIVATE
		"SHELL:-include ${CMAKE_SOURCE_DIR}/src/hos/hos_compat.h"
		"SHELL:-include ${PS3RECOMP}/include/ps3emu/game_split.h"
		-fno-strict-aliasing -ffp-contract=off
		-Wno-unused-parameter -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable)
	target_compile_definitions(desnx_gpu PRIVATE _GNU_SOURCE PS3RECOMP_RSX_HAL=1 PS3_GAME_SPLIT)
	# the shaders' headers for these two files only; their objects go into the game itself (below), as
	# an object library's own objects reach only a target that lists them
	target_link_libraries(desnx_gpu PUBLIC ps3recomp_runtime
		PRIVATE desnx_gpu_shaders spirv-cross-glsl spirv-cross-core uam_lib)
endif()

# ---------------------------------------------------------------------------
# The game: its module (the lifted code, made from your EBOOT) and the host, in one NRO. What this
# makes holds code from your game: it never goes in a repository or a release.
#
# Only a game in a module of its own can be the European disc's (Soulbrandt's docs/132): the host
# finds the lifted functions it calls in the module's table, at that disc's addresses. On a PC the
# module is a shared library; Horizon has none, so it is linked in. Both halves define many of the
# same names, so the module is first made one object (ld -r) whose only global name is des_game_init.
# ---------------------------------------------------------------------------
set(DESNX_LIFT_DIR ${CMAKE_SOURCE_DIR}/work CACHE PATH "the lift's folder")
# The lifted code's optimization: -O3 (2026-12-07: +0.6 frames/s on the Lite, the sound checked; -O2 to compare).
set(DESNX_LIFT_OPT "-O3" CACHE STRING "optimization flags for the lifted PPU and SPU code")
option(DESNX_VM_ALWAYS_INLINE "the guest memory accessors always inlined in the lifted code (ppu_lift.h)" OFF)
file(GLOB DESNX_PPU_CHUNKS CONFIGURE_DEPENDS ${DESNX_LIFT_DIR}/recomp/ppu_recomp_*.cpp)
# The PPU registers (gpr, crf, ctr, lr) in locals of each lifted function, written to ctx only before what reads it
# (tools/ppu_locals.py; 2026-12-09: Lite 109.1/110.6 against 111.3/111.8 ms of CPU an image).
# Each chunk goes through the tool into the build folder; ppu_recomp.h is still found in the lift's folder.
option(DESNX_PPU_LOCALS "the PPU registers in locals of each lifted function (tools/ppu_locals.py)" ON)
if(DESNX_PPU_LOCALS)
	find_package(Python3 REQUIRED COMPONENTS Interpreter)
	# What each function needs of ctx and what its callers read after it, from the whole program (tools/ppu_flow.py): only
	# that is written back. DESNX_PPU_POISON: what is found useless is filled with a wrong value, to check the facts.
	option(DESNX_PPU_FLOW "write back to ctx only the PPU registers the whole program shows are read (tools/ppu_flow.py)" ON)
	option(DESNX_PPU_POISON "fill the PPU registers tools/ppu_flow.py finds useless with a wrong value (a check, slower)" OFF)
	set(_desnx_facts)
	if(DESNX_PPU_FLOW)
		set(_desnx_facts ${CMAKE_BINARY_DIR}/ppu_facts.bin)
		file(GLOB_RECURSE _desnx_hooks CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/*.c ${CMAKE_SOURCE_DIR}/src/*.cpp ${CMAKE_SOURCE_DIR}/src/*.inc
			${CMAKE_SOURCE_DIR}/src/*.h ${CMAKE_SOURCE_DIR}/third_party/soulbrandt/port/*.cpp ${CMAKE_SOURCE_DIR}/third_party/soulbrandt/port/*.h)
		add_custom_command(OUTPUT ${_desnx_facts}
			COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/ppu_flow.py --facts ${_desnx_facts} ${DESNX_PPU_CHUNKS}
			DEPENDS ${DESNX_PPU_CHUNKS} ${_desnx_hooks} ${CMAKE_SOURCE_DIR}/tools/ppu_flow.py ${CMAKE_SOURCE_DIR}/tools/ppu_locals.py
			COMMENT "PPU registers: what the whole program reads" VERBATIM)
	endif()
	set(_desnx_loc)
	foreach(c ${DESNX_PPU_CHUNKS})
		get_filename_component(n ${c} NAME)
		set(o ${CMAKE_BINARY_DIR}/ppu_locals/${n})
		add_custom_command(OUTPUT ${o}
			COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/ppu_locals
			COMMAND ${CMAKE_COMMAND} -E env DESNX_PPU_POISON=$<BOOL:${DESNX_PPU_POISON}>
				${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/ppu_locals.py --file ${c} ${o} ${_desnx_facts}
			DEPENDS ${c} ${_desnx_facts} ${CMAKE_SOURCE_DIR}/tools/ppu_flow.py ${CMAKE_SOURCE_DIR}/tools/ppu_locals.py ${CMAKE_SOURCE_DIR}/tools/ppu_hot.txt ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/include/ps3emu/vm_cards.h
			COMMENT "PPU registers in locals: ${n}" VERBATIM)
		list(APPEND _desnx_loc ${o})
	endforeach()
	set(DESNX_PPU_CHUNKS ${_desnx_loc})
endif()
file(GLOB DESNX_SPU_CHUNKS CONFIGURE_DEPENDS ${DESNX_LIFT_DIR}/spu/*/spu_recomp.c)
# The SPU registers (gpr) and the local store's pointer in locals of each lifted SPU function, as the PPU's
# (tools/spu_locals.py, 2026-12-10). Each image goes through the tool into the build folder.
# OFF: on every function it is much WORSE (Erista walking, c44: 21.6 i/s and 146.9 ms of CPU an image against 30.0 and
# 98.5; SPU image 2 41 % of a core against 27): 128 SPU registers for 32 NEON ones, GCC keeps the locals on the stack,
# and the write-backs before each SPU_RET and channel call run on hot paths.
option(DESNX_SPU_LOCALS "the SPU registers in locals of each lifted SPU function (tools/spu_locals.py)" OFF)
if(DESNX_SPU_LOCALS)
	find_package(Python3 REQUIRED COMPONENTS Interpreter)
	set(_desnx_sloc)
	foreach(c ${DESNX_SPU_CHUNKS})
		get_filename_component(d ${c} DIRECTORY)
		get_filename_component(n ${d} NAME)
		set(o ${CMAKE_BINARY_DIR}/spu_locals/${n}.c)
		add_custom_command(OUTPUT ${o}
			COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/spu_locals
			COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/spu_locals.py ${c} ${o}
			DEPENDS ${c} ${CMAKE_SOURCE_DIR}/tools/spu_locals.py
			COMMENT "SPU registers in locals: ${n}" VERBATIM)
		list(APPEND _desnx_sloc ${o})
	endforeach()
	set(DESNX_SPU_CHUNKS ${_desnx_sloc})
endif()
# The lifted SPU code's short-lived values in locals, where nothing outside can see them (tools/spu_dead.py, 2026-12-22), and
# the local store accessed with a type of its own (SPU_LS_TYPED, spu_context.h) so that GCC tells it from the registers:
# a third fewer instructions, a third fewer loads and half the stores in SPU image 2, 14 % fewer instructions and a third
# fewer stores in the particles' images; 129.6 -> 123.2 ms of CPU a picture in the Palace. Checked by spu_dead.py --check
# (random paths through the text) and tools/spu_banc/banc.py (both versions run on this PC from the same random state).
# Not with YZ_LOCKSTEP: registers that are written again before they are read are not up to date in ctx.
option(DESNX_SPU_DEAD "the lifted SPU code's short-lived values in locals, the local store typed (tools/spu_dead.py)" ON)
if(DESNX_SPU_DEAD AND NOT DESNX_SPU_LOCALS)
	find_package(Python3 REQUIRED COMPONENTS Interpreter)
	set(_desnx_sdead)
	foreach(c ${DESNX_SPU_CHUNKS})
		get_filename_component(d ${c} DIRECTORY)
		get_filename_component(n ${d} NAME)
		set(o ${CMAKE_BINARY_DIR}/spu_dead/${n}.c)
		add_custom_command(OUTPUT ${o}
			COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/spu_dead
			COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/spu_dead.py ${c} ${o}
			DEPENDS ${c} ${CMAKE_SOURCE_DIR}/tools/spu_dead.py ${DESNX_SPU_HOOKS}
			COMMENT "SPU short-lived values in locals: ${n}" VERBATIM)
		list(APPEND _desnx_sdead ${o})
	endforeach()
	set(DESNX_SPU_CHUNKS ${_desnx_sdead})
endif()
list(LENGTH DESNX_PPU_CHUNKS DESNX_N_PPU)
list(LENGTH DESNX_SPU_CHUNKS DESNX_N_SPU)
message(STATUS "Game: ${DESNX_N_PPU} lifted PPU chunks, ${DESNX_N_SPU} lifted SPU images")

# The lifted code alone: its flags change only when every chunk should compile again.
add_library(desnx_lift OBJECT ${DESNX_PPU_CHUNKS} ${DESNX_SPU_CHUNKS} ${DESNX_SPLIT_GEN}/spu_workloads.cpp
	${CMAKE_SOURCE_DIR}/src/game/ppu_native.cpp)   # the hand-written PPU functions (tools/native_patch.py)
add_library(desnx_glue OBJECT ${PS3RECOMP}/runtime/ppu/game_module.c ${SOULBRANDT_PORT}/des_game_module.cpp)
target_compile_definitions(desnx_glue PRIVATE PS3_GAME_MODULE)
foreach(t desnx_lift desnx_glue)
	set_target_properties(${t} PROPERTIES C_STANDARD 17 CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
	target_include_directories(${t} BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/src/hos/include)
	target_include_directories(${t} PRIVATE
		${DESNX_LIFT_DIR}/recomp ${PS3RECOMP}/include ${PS3RECOMP}/runtime/ppu ${PS3RECOMP}/runtime/spu
		${PS3RECOMP}/libs/video ${DESNX_SPLIT_GEN})
	# No debug information (-g0): crash reports name functions from the symbol table, and GCC's variable
	# tracking takes hours on the longest lifted functions. -mtp=tpidr_el0: thread-locals without a call;
	# every thread sets it as it starts (src/platform/nx_game_threads.c).
	target_compile_options(${t} PRIVATE
		-include ${CMAKE_SOURCE_DIR}/src/hos/hos_compat.h
		${DESNX_LIFT_OPT} -g0 -fwrapv -fno-strict-aliasing -ffp-contract=off -mtp=tpidr_el0 -w)
	target_compile_definitions(${t} PRIVATE _GNU_SOURCE DS_NO_SHADOW_STACK)
	if(DESNX_VM_ALWAYS_INLINE)
		target_compile_definitions(${t} PRIVATE PPU_VM_ALWAYS_INLINE)
	endif()
endforeach()
if(DESNX_SPU_DEAD AND NOT DESNX_SPU_LOCALS)
	set_property(SOURCE ${DESNX_SPU_CHUNKS} TARGET_DIRECTORY desnx_lift APPEND PROPERTY COMPILE_OPTIONS -fstrict-aliasing -DSPU_LS_TYPED=1)
endif()
# The SPU code's vector constants after the function that reads them, read by one instruction (ldr q, label), in place of
# the pool the linker merges for the whole program: there SPU image 5's largest function had its 44 constants on 27 cache
# lines of 9 pages, and took two instructions for each. 680 adrp of that function become 356, and at the Palace such
# loads and their addresses were 1 ms of the SPU threads' 15 an image (profile of 2026-12-23). The runtime's hooks too.
option(DESNX_SPU_NEAR_LITERALS "the SPU code's constants next to each function" ON)
if(DESNX_SPU_NEAR_LITERALS)
	set_property(SOURCE ${DESNX_SPU_CHUNKS} TARGET_DIRECTORY desnx_lift APPEND PROPERTY COMPILE_OPTIONS -mpc-relative-literal-loads)
	foreach(f fx draw ring diff anim copy ifft scan synth put)
		set_property(SOURCE ${PS3RECOMP}/runtime/spu/spu_${f}_hook.c TARGET_DIRECTORY ps3recomp_runtime APPEND PROPERTY
			COMPILE_OPTIONS -mpc-relative-literal-loads)
	endforeach()
endif()
# Diagnostic (2026-12-16): the lifted SPU images count the infinities, NaNs and denormals of their float ops
# (SPU_FLOAT_COUNT, runtime/spu/spu_helpers.h), logged with DESNX_CPU_REPORT=1 as "spuf:" lines. Slow.
option(DESNX_SPU_FLOAT_COUNT "the lifted SPU images count their infinities, NaNs and denormals" OFF)
if(DESNX_SPU_FLOAT_COUNT)
	set_source_files_properties(${DESNX_SPU_CHUNKS} TARGET_DIRECTORY desnx_lift PROPERTIES COMPILE_DEFINITIONS SPU_FLOAT_COUNT)
endif()
# Profile-guided optimization of the lifted code (PPU and SPU), in two builds. DESNX_PGO=gen: counters in each
# function (-fprofile-update=single: plain adds, a race loses a count now and then), linked with libgcov; a run with
# DESNX_PGO_DUMP=<seconds> in settings.txt writes them to sdmc:/switch/demons-souls/pgo/ (src/platform/nx_game_main.c).
# DESNX_PGO=use: the files fetched into DESNX_PGO_DIR shape the code; a function the run never reached is optimized as
# without a profile (-fprofile-partial-training), not as cold. The files are named after each object's path below the
# build folder (-fprofile-prefix-path), so the two builds may live in different folders. -fprofile-correction: the
# counters of threads that raced, and a dump while the game ran, leave a few counts that do not add up.
set(DESNX_PGO "" CACHE STRING "profile-guided optimization of the lifted code: empty, gen or use")
set(DESNX_PGO_DIR ${CMAKE_SOURCE_DIR}/pgo CACHE PATH "the profile files for DESNX_PGO=use")
# A function changed since the training loses its counts (a warning), and the static ones below it if its lines moved.
# DESNX_PGO_RUNTIME: the runtime, the renderer and the host side too, 35 % of the CPU at Boletaria's start (2026-12-13). Never
# src/platform and src/hos: the fault handler and the move of the program's image run there, before or beside everything else.
option(DESNX_PGO_RUNTIME "DESNX_PGO for the runtime, the renderer and the host side too" ON)
set(_desnx_pgo_targets desnx_lift)
if(DESNX_PGO_RUNTIME)
	list(APPEND _desnx_pgo_targets ps3recomp_runtime desnx_gpu desnx_host)
endif()
if(DESNX_PGO STREQUAL "gen")
	foreach(t ${_desnx_pgo_targets})
		target_compile_options(${t} PRIVATE -fprofile-generate=/pgo -fprofile-update=single
			-fprofile-prefix-path=${CMAKE_BINARY_DIR})
	endforeach()
elseif(DESNX_PGO STREQUAL "use")
	foreach(t ${_desnx_pgo_targets})
		target_compile_options(${t} PRIVATE -fprofile-use=${DESNX_PGO_DIR} -fprofile-partial-training -fprofile-correction
			-Wno-missing-profile -Wno-error=coverage-mismatch -fprofile-prefix-path=${CMAKE_BINARY_DIR})
	endforeach()
elseif(NOT DESNX_PGO STREQUAL "")
	message(FATAL_ERROR "DESNX_PGO: empty, gen or use, not ${DESNX_PGO}")
endif()
# DESNX_PGO_AGAIN=<sources of the runtime, the renderer or the host side, from the top folder>: in a build that uses the profile,
# these get counters in place of theirs, to train again the few files that changed: the rest stays as fast as it is, and a dump
# (DESNX_PGO_DUMP) holds these files only, to put in DESNX_PGO_DIR over the old ones. Then empty again. A whole new profile on
# 2026-12-30 gave nothing to see (0.5 % of the CPU at the Palace); six files with new functions, trained again: 2 % on 2027-01-01.
set(DESNX_PGO_AGAIN "" CACHE STRING "with DESNX_PGO=use: the sources that get counters, to train them again")
if(DESNX_PGO_AGAIN)
	if(NOT DESNX_PGO STREQUAL "use")
		message(FATAL_ERROR "DESNX_PGO_AGAIN goes with DESNX_PGO=use")
	endif()
	list(TRANSFORM DESNX_PGO_AGAIN PREPEND ${CMAKE_SOURCE_DIR}/ OUTPUT_VARIABLE _desnx_again)
	set_property(SOURCE ${_desnx_again} TARGET_DIRECTORY ps3recomp_runtime desnx_gpu desnx_host APPEND PROPERTY COMPILE_OPTIONS
		-fno-profile-use -fprofile-generate=/pgo -fprofile-update=single)
	foreach(t ps3recomp_runtime desnx_gpu desnx_host)   # (after them on the link line: only their objects ask for its functions)
		target_link_libraries(${t} PUBLIC gcov)
	endforeach()
endif()
# src/platform has sources in desnx_host too, and some run before libnx is set up (nx_image.c moves the whole program): a
# counter there reads a thread-local that does not exist yet, and the NRO dies at its first instructions (2026-12-14).
if(DESNX_PGO AND DESNX_PGO_RUNTIME)
	get_target_property(_desnx_host_src desnx_host SOURCES)
	list(FILTER _desnx_host_src INCLUDE REGEX "src/platform/")
	set_property(SOURCE ${_desnx_host_src} TARGET_DIRECTORY desnx_host APPEND PROPERTY COMPILE_OPTIONS
		-fno-profile-arcs -fno-profile-values -fno-branch-probabilities)
	set_property(SOURCE ${CMAKE_SOURCE_DIR}/src/hos/hos_compat.c TARGET_DIRECTORY ps3recomp_runtime APPEND PROPERTY COMPILE_OPTIONS
		-fno-profile-arcs -fno-profile-values -fno-branch-probabilities)
endif()
if(DESNX_PGO STREQUAL "gen")
	set_property(SOURCE ${CMAKE_SOURCE_DIR}/src/platform/nx_image.c TARGET_DIRECTORY desnx_host APPEND PROPERTY COMPILE_DEFINITIONS DESNX_NO_IMAGE_COPY)
endif()
# A test build: DES_TOUR=<file> takes the player through areas the save has not opened (src/platform/nx_des_area.cpp), for
# the shader list. Never in a build to play with.
option(DESNX_TOUR "DES_TOUR: the player taken through the areas, to meet their shaders" OFF)
if(DESNX_TOUR)
	set_property(SOURCE ${CMAKE_SOURCE_DIR}/src/platform/nx_des_area.cpp TARGET_DIRECTORY desnx_host APPEND PROPERTY COMPILE_DEFINITIONS DESNX_TOUR)
endif()
# vm_base const and hidden in the lifted PPU chunks (ps3emu/ppu_lift.h): read once per function, not after each
# guest store through the GOT (an idea from gow-collection-nx). The SPU images include spu_dma.h, whose declaration
# is not const: they stay as they were.
option(DESNX_VM_CONST "vm_base const and hidden in the lifted PPU code" ON)
# Guest loads without a range test, stores without the limit and the armed flag (ps3emu/ppu_lift.h, PPU_VM_DIRECT).
option(DESNX_VM_DIRECT "guest loads as plain loads in the lifted PPU code" ON)
set(_desnx_ppu_defs)
if(DESNX_VM_CONST)
	list(APPEND _desnx_ppu_defs PS3_LIFT_VM_CONST)
endif()
if(DESNX_VM_DIRECT)
	if(NOT DESNX_PPU_LOCALS)
		message(FATAL_ERROR "DESNX_VM_DIRECT needs DESNX_PPU_LOCALS: the tool names the loads of the GCM reference")
	endif()
	list(APPEND _desnx_ppu_defs PPU_VM_DIRECT)
	# The same way in the runtime's and the port's busiest places (ps3emu/vm_rt_direct.h).
	set_property(SOURCE ${PS3RECOMP}/runtime/ppu/ppu_sysprx.cpp ${PS3RECOMP}/runtime/ppu/ppu_hle.cpp
		${SOULBRANDT_PORT}/des_options.cpp TARGET_DIRECTORY desnx_host APPEND PROPERTY COMPILE_DEFINITIONS PPU_RT_DIRECT)
endif()
# A test build, with DESNX_NATIVE_CHECK=1: every store of the lift is told of, so that one a native function forgets shows.
option(DESNX_STORE_LOG "the lift's stores told of, for the native functions' check" OFF)
if(DESNX_STORE_LOG)
	list(APPEND _desnx_ppu_defs DESNX_STORE_LOG)
endif()
set_source_files_properties(${DESNX_PPU_CHUNKS} ${CMAKE_SOURCE_DIR}/src/game/ppu_native.cpp TARGET_DIRECTORY desnx_lift PROPERTIES COMPILE_DEFINITIONS "${_desnx_ppu_defs}")
if(DESNX_TOUR AND NOT DESNX_PGO)   # its self-check with made-up contacts (ppu_native_simplex.inc); not with a profile: its branches would cost the solver its counts
	set_property(SOURCE ${CMAKE_SOURCE_DIR}/src/game/ppu_native.cpp TARGET_DIRECTORY desnx_lift APPEND PROPERTY COMPILE_DEFINITIONS DESNX_TOUR)
endif()
# The lifted SPU images address the local store as the context's own ls_store, not through the pointer `ls` that
# GCC read again after each guest store (third_party/ps3recomp/runtime/spu/spu_context.h, SPU_LS(ctx)). Only the
# lifted images: the runtime's interpreter runs the hooks' checks on copies whose `ls` points elsewhere; it gets
# the check alone (spu_run_with_halt stops if a context running lifted code points `ls` away from ls_store).
# OFF: no gain seen (Erista walking, c52: 93.8 ms of CPU an image against 94.8 for c50, within the noise; the hot regions
# of SPU image 2 the same in the profile, 59C0 2.31 against 2.29 % of a core): the pointer's load was not the cost.
option(DESNX_SPU_LS_EMBEDDED "the lifted SPU code reads the context's own local store, not ctx->ls" OFF)
if(DESNX_SPU_LS_EMBEDDED)
	set_property(SOURCE ${DESNX_SPU_CHUNKS} TARGET_DIRECTORY desnx_lift APPEND PROPERTY COMPILE_DEFINITIONS SPU_LS_EMBEDDED)
	set_property(SOURCE ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/spu/spu_channels.c
		TARGET_DIRECTORY ps3recomp_runtime APPEND PROPERTY COMPILE_DEFINITIONS SPU_LS_EMBEDDED_CHECK)
endif()

# hos_compat.h says what this does. Not the lifted PPU code: PS3_LIFT_VM_CONST hides what it reads (0.06 % of the CPU left).
option(DESNX_HIDDEN "the program's symbols hidden: no table of addresses in front of another file's variables" ON)
if(DESNX_HIDDEN)
	foreach(t ps3recomp_runtime desnx_gpu desnx_host)
		target_compile_definitions(${t} PRIVATE DESNX_HIDDEN)
	endforeach()
	set_property(SOURCE ${DESNX_SPU_CHUNKS} TARGET_DIRECTORY desnx_lift APPEND PROPERTY COMPILE_DEFINITIONS DESNX_HIDDEN)
endif()

set(DESNX_MODULE ${CMAKE_BINARY_DIR}/des_game.o)
file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/des_game.rsp
	CONTENT "$<JOIN:$<TARGET_OBJECTS:desnx_lift>,\n>\n$<JOIN:$<TARGET_OBJECTS:desnx_glue>,\n>\n")
# DESNX_PGO=gen: each function's counters are sections of their own, two thirds of the 735 000, and objcopy's time grows with
# their number's square (13 minutes and more; 99 s with the counters in two sections, 2026-12-23).
set(_desnx_module_ld "")
if(DESNX_PGO STREQUAL "gen")
	file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/des_game_gcov.ld CONTENT "SECTIONS
{
  .bss.__gcov 0 (NOLOAD) : { *(.bss.__gcov*) }
  .data.rel.local.__gcov 0 : { *(.data.rel.local.__gcov*) }
}
")
	set(_desnx_module_ld -T ${CMAKE_BINARY_DIR}/des_game_gcov.ld)
endif()
add_custom_command(OUTPUT ${DESNX_MODULE}
	COMMAND ${CMAKE_LINKER} -r --force-group-allocation ${_desnx_module_ld} -o ${DESNX_MODULE}.r @${CMAKE_BINARY_DIR}/des_game.rsp
	COMMAND ${CMAKE_OBJCOPY} --keep-global-symbol=des_game_init ${DESNX_MODULE}.r ${DESNX_MODULE}
	COMMAND ${CMAKE_COMMAND} -E rm ${DESNX_MODULE}.r
	DEPENDS $<TARGET_OBJECTS:desnx_lift> $<TARGET_OBJECTS:desnx_glue> ${CMAKE_BINARY_DIR}/des_game.rsp
	COMMENT "The game's module: one object, one global name" VERBATIM)

add_executable(demonsouls_game ${DESNX_MODULE} src/platform/nx_guest_fault.s src/platform/nx_image_start.s
	$<TARGET_OBJECTS:desnx_rpmalloc> $<TARGET_OBJECTS:desnx_gpu_shaders>
	$<TARGET_OBJECTS:desnx_icon_font> ${UAM_OBJECT})
set_source_files_properties(${DESNX_MODULE} ${UAM_OBJECT} PROPERTIES EXTERNAL_OBJECT ON GENERATED ON)
add_dependencies(demonsouls_game uam_link)
set_target_properties(demonsouls_game PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(demonsouls_game PRIVATE desnx_host desnx_gpu desnx_platform nx m)
if(DESNX_PGO STREQUAL "gen" OR DESNX_PGO_AGAIN)
	# nx_game_main.c names __gcov_dump and __gcov_reset weakly (a build without counters has none), and a weak
	# reference does not pull an archive member: -u does.
	target_link_options(demonsouls_game PRIVATE -Wl,-u,__gcov_dump -Wl,-u,__gcov_reset)
	target_link_libraries(demonsouls_game PRIVATE gcov)
endif()
# libnx's start code calls nx_game_main.c's __wrap_main, which sets up the Switch and then runs the
# boot's main; host stacks are capped, as libnx takes a whole stack from the heap.
target_link_options(demonsouls_game PRIVATE -Wl,-Map=${CMAKE_BINARY_DIR}/demonsouls_game.map -Wl,--gc-sections
	-Wl,--wrap=main -Wl,--wrap=pthread_attr_setstacksize -Wl,--wrap=setvbuf -Wl,--wrap=pthread_create -Wl,--wrap=pthread_join -Wl,--wrap=pthread_attr_init -Wl,--wrap=virtmemFindStack
	-Wl,--wrap=abort -Wl,--wrap=__assert_func -Wl,--wrap=clock_gettime
	-Wl,--wrap=condvarWaitTimeout -Wl,--wrap=svcSleepThread -Wl,--wrap=svcSignalProcessWideKey
	-Wl,--wrap=svcArbitrateLock -Wl,--wrap=svcArbitrateUnlock -Wl,--wrap=svcWaitSynchronization
	-Wl,--wrap=svcSendSyncRequest -Wl,--wrap=viOpenDisplay
	-Wl,--wrap=nvGpuChannelKickoff -Wl,--wrap=nvGpuChannelAppendEntry -Wl,--wrap=diagAbortWithResult
	-Wl,--wrap=__libnx_init -Wl,--wrap=getenv -Wl,--wrap=setenv -Wl,--wrap=unsetenv -Wl,--wrap=putenv
	-Wl,--wrap=_open_r -Wl,--wrap=_read_r -Wl,--wrap=_write_r -Wl,--wrap=_close_r)
nx_generate_nacp(demonsouls_game.nacp NAME "Demon's Souls" AUTHOR "Liartes, Soulbrandt" VERSION "${PROJECT_VERSION}")
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/demonsouls_game.nro
	COMMAND ${NX_ELF2NRO_EXE} $<TARGET_FILE:demonsouls_game> ${CMAKE_BINARY_DIR}/demonsouls_game.nro
		--icon=${CMAKE_SOURCE_DIR}/assets/icon.jpg --nacp=${CMAKE_BINARY_DIR}/demonsouls_game.nacp
	DEPENDS demonsouls_game ${CMAKE_SOURCE_DIR}/assets/icon.jpg ${CMAKE_BINARY_DIR}/demonsouls_game.nacp
	COMMENT "The game's NRO" VERBATIM)
add_custom_target(demonsouls_game_nro DEPENDS ${CMAKE_BINARY_DIR}/demonsouls_game.nro)

# The packed NRO, the one for the card and the releases (152 MB in 45): a small loader with the program packed inside (src/pack). The
# plain one above stays: an emulator cannot run the packed one. Needs the zstd program and devkitPro's switch-zstd; without them, or
# with the counters of DESNX_PGO=gen, there is no such target.
#   cmake --build build --target demonsouls_packed_nro
set(DESNX_PACK_LEVEL 19 CACHE STRING "zstd's level for the packed NRO: 19 takes a minute, 3 a second and a quarter more bytes")
find_program(DESNX_ZSTD_EXE zstd NO_CMAKE_FIND_ROOT_PATH)
find_library(DESNX_ZSTD_LIB zstd)
find_package(Python3 COMPONENTS Interpreter QUIET)
if(DESNX_ZSTD_EXE AND DESNX_ZSTD_LIB AND Python3_Interpreter_FOUND AND NOT DESNX_PGO STREQUAL "gen")
	add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/pack/nx_pack.bin
		COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/pack
		COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/pack_nro.py ${CMAKE_BINARY_DIR}/demonsouls_game.nro
			${CMAKE_BINARY_DIR}/pack/nx_pack.bin --level ${DESNX_PACK_LEVEL}
		DEPENDS ${CMAKE_BINARY_DIR}/demonsouls_game.nro ${CMAKE_SOURCE_DIR}/tools/pack_nro.py
		COMMENT "The program, packed" VERBATIM)
	add_executable(demonsouls_pack EXCLUDE_FROM_ALL src/pack/nx_pack_main.c src/pack/nx_pack_start.s)
	set_source_files_properties(src/pack/nx_pack_start.s PROPERTIES OBJECT_DEPENDS ${CMAKE_BINARY_DIR}/pack/nx_pack.bin
		COMPILE_OPTIONS "-Wa,-I${CMAKE_BINARY_DIR}/pack")
	get_filename_component(_desnx_zstd_dir ${DESNX_ZSTD_LIB} DIRECTORY)
	target_include_directories(demonsouls_pack PRIVATE ${_desnx_zstd_dir}/../include)
	target_link_libraries(demonsouls_pack PRIVATE ${DESNX_ZSTD_LIB} nx)
	target_link_options(demonsouls_pack PRIVATE -Wl,--gc-sections -Wl,--wrap=__libnx_init)
	add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/demonsouls_packed.nro
		COMMAND ${NX_ELF2NRO_EXE} $<TARGET_FILE:demonsouls_pack> ${CMAKE_BINARY_DIR}/demonsouls_packed.nro
			--icon=${CMAKE_SOURCE_DIR}/assets/icon.jpg --nacp=${CMAKE_BINARY_DIR}/demonsouls_game.nacp
		COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/pack_nro.py --compare
			${CMAKE_BINARY_DIR}/demonsouls_packed.nro ${CMAKE_BINARY_DIR}/demonsouls_game.nro
		DEPENDS demonsouls_pack ${CMAKE_BINARY_DIR}/demonsouls_game.nro ${CMAKE_SOURCE_DIR}/assets/icon.jpg
			${CMAKE_BINARY_DIR}/demonsouls_game.nacp
		COMMENT "The packed NRO" VERBATIM)
	add_custom_target(demonsouls_packed_nro DEPENDS ${CMAKE_BINARY_DIR}/demonsouls_packed.nro)
endif()
