#!/bin/sh
# Builds the game data GLQuake plays on Ditto: LibreQuake, a free
# (BSD-3-Clause) replacement for Quake's maps, models, sounds and game
# code, compiled from its sources with free tools.
#
#     sh ports/quake/data.sh WORK_DIR
#
# The result is WORK_DIR/game: id1/pak0.pak, id1/pak1.pak (with the
# demos demo1-3) and id1/maps (the deathmatch maps), the files GLQuake
# looks for next to glquake.exe.
#
# Needs git, cmake, ninja, make, a C and C++ compiler and jq.  It
# takes hours: vis and light on 75 maps (all processors are used).
# MAPS=REGEX compiles only the maps whose path matches (for trying it out;
# the release step then wants the rest from an earlier run).
#
# Steps, each skipped when its result is already there:
#   1. clone the sources at the commits below;
#   2. build Embree 2.17.7 (the ray tracer light uses), ericw-tools
#      (qbsp, vis, light), fteqcc (QuakeC) and qpakman;
#   3. the game code (progs.dat) and the texture wads, as LibreQuake's
#      own build does them (lqbuild.sh);
#   4. every map: qbsp, full vis and light with Embree, with the flags of
#      LibreQuake's map build, several at once (lqbuild.sh map);
#   5. the "full" release with its two paks (lqbuild.sh release).
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
W=$(mkdir -p "${1:?work dir}" && cd "$1" && pwd)
JOBS=${JOBS:-$(nproc)}

fetch() {   # fetch NAME URL COMMIT
    if [ ! -d "$W/src/$1/.git" ]; then
        echo "  GIT      $2"
        git clone -q "$2" "$W/src/$1"
    fi
    git -C "$W/src/$1" -c advice.detachedHead=false checkout -q "$3"
}
mkdir -p "$W/src" "$W/bin" "$W/logs"
fetch librequake https://github.com/lavenderdotpet/librequake.git b8a85baa94629a5acf5f1b81aa61a1eb3f39812f
fetch ericw-tools https://github.com/ericwa/ericw-tools.git   b6e2431f29a1f5763d4aa5fa37cb06838580f41a
fetch embree      https://github.com/embree/embree.git         8b2ad69f899ca0710f94d10303a2f02d7426faaf
fetch fteqw       https://github.com/fte-team/fteqw.git        f09ac7cccd2d713ddf881d3f1324703082c2cfe4
fetch qpakman     https://github.com/bunder/qpakman.git        d8a0014bacb462d21b52d3bf66d01875a30ce9ab

if [ ! -f "$W/embree/lib/libembree.so" ]; then
    echo "  BUILD    Embree"
    cmake -S "$W/src/embree" -B "$W/build/embree" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$W/embree" -DEMBREE_ISPC_SUPPORT=OFF -DEMBREE_TUTORIALS=OFF \
        -DEMBREE_TASKING_SYSTEM=INTERNAL -DEMBREE_MAX_ISA=SSE4.2 -DBUILD_TESTING=OFF \
        -DCMAKE_CXX_FLAGS=-Wno-everything > "$W/logs/embree.log" 2>&1
    ninja -C "$W/build/embree" install >> "$W/logs/embree.log" 2>&1
fi
if [ ! -x "$W/build/ericw/light/light" ]; then
    echo "  BUILD    ericw-tools"
    cmake -S "$W/src/ericw-tools" -B "$W/build/ericw" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -Dembree_DIR="$W/embree/lib/cmake/embree-2.17.7" -DENABLE_LIGHTPREVIEW=OFF > "$W/logs/ericw.log" 2>&1
    ninja -C "$W/build/ericw" qbsp vis light >> "$W/logs/ericw.log" 2>&1
fi
if [ ! -x "$W/src/fteqw/engine/qclib/fteqcc.bin" ]; then
    echo "  BUILD    fteqcc"
    make -C "$W/src/fteqw/engine/qclib" qcc > "$W/logs/fteqcc.log" 2>&1
fi
if [ ! -x "$W/build/qpakman/qpakman" ]; then
    echo "  BUILD    qpakman"
    cmake -S "$W/src/qpakman" -B "$W/build/qpakman" -G Ninja -DCMAKE_BUILD_TYPE=Release > "$W/logs/qpakman.log" 2>&1
    ninja -C "$W/build/qpakman" >> "$W/logs/qpakman.log" 2>&1
fi
ln -sf "$W/build/ericw/qbsp/qbsp" "$W/build/ericw/vis/vis" "$W/build/ericw/light/light" \
    "$W/build/qpakman/qpakman" "$W/bin/"
ln -sf "$W/src/fteqw/engine/qclib/fteqcc.bin" "$W/bin/fteqcc"
PATH="$W/bin:$PATH"; export PATH

LQ="$W/src/librequake"
cd "$LQ"
echo "  LQ       progs.dat and textures"
sh "$HERE/lqbuild.sh" progs > "$W/logs/progs.log" 2>&1
sh "$HERE/lqbuild.sh" wads > "$W/logs/wads.log" 2>&1

cd "$LQ/lq1/maps"
find ./src -name '*.map' | grep -v -e skip -e archive -e autosave | grep -e "${MAPS:-.}" | sort > "$W/maps.txt"
echo "  MAPS     $(wc -l < "$W/maps.txt") maps, $JOBS at a time"
xargs -P "$JOBS" -I{} sh "$HERE/lqbuild.sh" map {} "$W/logs" < "$W/maps.txt"
find ./src \( -name '*.bsp' -o -name '*.lit' \) -exec mv -f {} ./ \;

cd "$LQ"
echo "  LQ       releases/full"
sh "$HERE/lqbuild.sh" release full > "$W/logs/release.log" 2>&1
rm -rf "$W/game"
cp -r "$LQ/releases/full" "$W/game"
ls -l "$W/game/id1"
