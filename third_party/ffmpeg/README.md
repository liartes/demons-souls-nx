# FFmpeg, for the game's movies

The disc's six movies (`PS3_GAME/USRDIR/movie/*.pam`) are MPEG-2 pictures, 1280x720 at 29.97 a second, with uncompressed sound.
`third_party/ps3recomp/libs/codec/sail_movie.cpp` reads them and gives the game its pictures and sound; the pictures are decoded by
[FFmpeg](https://ffmpeg.org)'s libavcodec.

FFmpeg's source is not copied here. `build.sh` takes the archive of its release 8.1.4, unchanged, checks its SHA-256, and builds
libavcodec with its MPEG-2 decoder and parser alone, and libavutil. CMake fetches the archive and runs it (`cmake/desnx_ffmpeg.cmake`).

- The archive: <https://ffmpeg.org/releases/ffmpeg-8.1.4.tar.xz>, SHA-256
  `8155bdaf6640bfcec206d543a152832d1737a225eb64edf7d9e4f912f0f04bac`. Its signature (`.asc`, beside it) is FFmpeg's release key's,
  `FCF9 86EA 15E6 E293 A564 4F10 B432 2F04 D676 58D8`.
- The license: GNU LGPL 2.1 or later (`COPYING.LGPLv2.1`). Neither `--enable-gpl`, `--enable-version3` nor `--enable-nonfree`: the script
  stops if one is on. devkitPro's own `switch-ffmpeg` package has `--enable-gpl` on: it is not used, even when it is installed.
- To play with an FFmpeg you changed: make an archive of it, put its name and SHA-256 in `build.sh` and `cmake/desnx_ffmpeg.cmake` (or
  `-DDESNX_FFMPEG_ARCHIVE=<file>`), and build the NRO again by the steps of [docs/build.md](../../docs/build.md).
