#!/usr/bin/env bash
# Builds the part of FFmpeg that the game's movies need, for the Switch: libavcodec with its MPEG-2 video decoder and
# parser alone, and libavutil. Static, under the LGPL 2.1 or later: neither --enable-gpl nor --enable-nonfree nor
# --enable-version3, and the script fails if the library says another license.
#   third_party/ffmpeg/build.sh <ffmpeg-8.1.4.tar.xz> <folder>     -> <folder>/include, <folder>/lib, <folder>/LICENSE.txt
# CMake runs it (cmake/desnx_ffmpeg.cmake), with the archive it fetched. DEVKITPRO: devkitPro's folder. JOBS: how many files at a time.
# To change FFmpeg itself: put your archive and its SHA-256 below and in cmake/desnx_ffmpeg.cmake, and build the NRO again.
set -euo pipefail
VERSION=8.1.4
SHA256=8155bdaf6640bfcec206d543a152832d1737a225eb64edf7d9e4f912f0f04bac

[ $# = 2 ] || { sed -n 2,9p "$0"; exit 2; }
ARCHIVE="$(realpath "$1")"; mkdir -p "$2"; OUT="$(realpath "$2")"
DEVKITPRO="$(realpath "${DEVKITPRO:-/opt/devkitpro}")"; export DEVKITPRO
export PATH="$DEVKITPRO/devkitA64/bin:$PATH"
echo "$SHA256  $ARCHIVE" | sha256sum -c --quiet - || { echo "$ARCHIVE is not FFmpeg $VERSION's archive"; exit 1; }

rm -rf "$OUT/src" "$OUT/include" "$OUT/lib"; mkdir -p "$OUT/src"
tar -xf "$ARCHIVE" -C "$OUT/src" --strip-components=1
cd "$OUT/src"
# Relative paths only: FFmpeg keeps configure's options as a text in the library, and with it the folder of whoever builds
ln -s "$DEVKITPRO/libnx" libnx

FLAGS="-D__SWITCH__ -D_GNU_SOURCE -mtp=soft -fPIE -ffunction-sections -fdata-sections -fno-omit-frame-pointer"
./configure --prefix=out --enable-cross-compile --cross-prefix=aarch64-none-elf- --target-os=none --arch=aarch64 --cpu=cortex-a57 \
	--extra-cflags="$FLAGS" --extra-ldflags="-specs=libnx/switch.specs -fPIE" \
	--enable-static --disable-shared --disable-autodetect --disable-debug --disable-doc --disable-programs --disable-network \
	--disable-runtime-cpudetect --enable-pthreads \
	--disable-avdevice --disable-avfilter --disable-avformat --disable-swscale --disable-swresample \
	--disable-everything --enable-decoder=mpeg2video --enable-parser=mpegvideo > configure.log 2>&1 \
	|| { tail -20 configure.log ffbuild/config.log; exit 1; }

grep -q '^#define FFMPEG_LICENSE "LGPL version 2.1 or later"$' config.h || { echo "not the LGPL 2.1:"; grep FFMPEG_LICENSE config.h; exit 1; }
for o in CONFIG_GPL CONFIG_NONFREE CONFIG_VERSION3; do
	grep -q "^#define $o 0$" config.h || { echo "$o is on"; exit 1; }
done
sed -i "s/ -fomit-frame-pointer//" ffbuild/config.mak   # (configure adds it after ours: the crash reports read the frames)
make -j"${JOBS:-$(nproc)}" > make.log 2>&1 || { grep -m5 -B2 -A5 "error" make.log; exit 1; }
make install > install.log 2>&1
mv out/include out/lib "$OUT/"
cp COPYING.LGPLv2.1 "$OUT/LICENSE.txt"
cd "$OUT"; rm -rf src
echo "FFmpeg $VERSION for the Switch (MPEG-2 video decoder only, LGPL 2.1 or later): $OUT"
