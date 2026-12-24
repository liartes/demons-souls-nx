#!/usr/bin/env bash
# Builds the NRO: build/demonsouls_game.nro. The game's code must be in work/ first (tools/lift_game.py, docs/build.md).
#   ./build.sh [options for CMake]     JOBS=4 ./build.sh: at most 4 files at a time     BUILD_DIR=other ./build.sh: another folder
set -e
cd "$(dirname "$0")"
export DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"
BUILD_DIR="${BUILD_DIR:-build}"
[ -d work/recomp ] || { echo "work/ holds no code yet: python3 tools/lift_game.py <EBOOT.elf> first (docs/build.md)"; exit 1; }
cmake -S . -B "$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/Switch.cmake" "$@"
cmake --build "$BUILD_DIR" --target demonsouls_game_nro ${JOBS:+-j "$JOBS"}
ls -l "$BUILD_DIR/demonsouls_game.nro"
