# The game's six movies (movie/*.pam: MPEG-2 pictures, uncompressed sound) are played by ps3recomp's libs/codec/sail_movie.cpp,
# with FFmpeg's MPEG-2 decoder. On a PC FFmpeg is loaded as the program runs, which Horizon cannot do: here it is linked in.
#
# Not devkitPro's switch-ffmpeg, which is built with --enable-gpl: FFmpeg's own release, checked by its SHA-256, with its
# MPEG-2 decoder alone, under the LGPL 2.1 or later (third_party/ffmpeg/build.sh, THIRD_PARTY_NOTICES.md).
#   -DDESNX_FFMPEG_ARCHIVE=<ffmpeg-8.1.4.tar.xz>   a copy you have, for a build without a network
#   -DDESNX_MOVIES=OFF                             no FFmpeg: each movie ends as soon as it starts

set(DESNX_FFMPEG_VERSION 8.1.4)
set(DESNX_FFMPEG_SHA256 8155bdaf6640bfcec206d543a152832d1737a225eb64edf7d9e4f912f0f04bac)
set(DESNX_FFMPEG_ARCHIVE "" CACHE FILEPATH "FFmpeg ${DESNX_FFMPEG_VERSION}'s .tar.xz (empty: fetched from ffmpeg.org)")
if(DESNX_FFMPEG_ARCHIVE)
	set(_ff_archive ${DESNX_FFMPEG_ARCHIVE})
else()
	set(_ff_archive ${CMAKE_BINARY_DIR}/ffmpeg-${DESNX_FFMPEG_VERSION}.tar.xz)
	if(NOT EXISTS ${_ff_archive})
		message(STATUS "Fetching FFmpeg ${DESNX_FFMPEG_VERSION}")
		file(DOWNLOAD https://ffmpeg.org/releases/ffmpeg-${DESNX_FFMPEG_VERSION}.tar.xz ${_ff_archive}.part
			EXPECTED_HASH SHA256=${DESNX_FFMPEG_SHA256} TLS_VERIFY ON)
		file(RENAME ${_ff_archive}.part ${_ff_archive})
	endif()
endif()

set(_ff ${CMAKE_BINARY_DIR}/ffmpeg)
set(_ff_libs ${_ff}/lib/libavcodec.a ${_ff}/lib/libavutil.a)
add_custom_command(OUTPUT ${_ff_libs}
	COMMAND ${CMAKE_COMMAND} -E env DEVKITPRO=${DEVKITPRO} JOBS=4
		${CMAKE_SOURCE_DIR}/third_party/ffmpeg/build.sh ${_ff_archive} ${_ff}
	DEPENDS ${CMAKE_SOURCE_DIR}/third_party/ffmpeg/build.sh ${_ff_archive}
	COMMENT "FFmpeg ${DESNX_FFMPEG_VERSION}: its MPEG-2 decoder, for the movies" VERBATIM)
add_custom_target(desnx_ffmpeg DEPENDS ${_ff_libs})

# For the movies alone: cellVdec and the sound's files stay as in a build without FFmpeg
add_dependencies(ps3recomp_runtime desnx_ffmpeg)
set(_ff_codec ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/codec)
set(_ff_users ${_ff_codec}/ffmpeg_runtime.c ${_ff_codec}/sail_movie.cpp)
set_property(SOURCE ${_ff_users} TARGET_DIRECTORY ps3recomp_runtime APPEND PROPERTY COMPILE_DEFINITIONS
	PS3RECOMP_FFMPEG_RUNTIME PS3RECOMP_FFMPEG_LINKED)
set_property(SOURCE ${_ff_users} TARGET_DIRECTORY ps3recomp_runtime APPEND PROPERTY INCLUDE_DIRECTORIES ${_ff}/include)
target_link_libraries(ps3recomp_runtime PUBLIC ${_ff_libs})
