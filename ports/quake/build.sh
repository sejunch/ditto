#!/bin/sh
# Builds GLQuake (id Software, 1997) as a 64-bit Windows program for
# Ditto's winrun.
#
#     sh ports/quake/build.sh OUT_DIR [WINQUAKE_SOURCE]
#
# WINQUAKE_SOURCE is the WinQuake directory of id Software's Quake source
# release; without it the script clones github.com/id-Software/quake at
# the commit below.  Run `make build/user/w64/winrun` in the Ditto tree
# and `make build/host/mkimports` first: the import libraries are made
# from winrun's export table.
#
# Needs git, patch, clang, lld-link, llvm-nm and llvm-dlltool.
# The result is OUT_DIR/glquake.exe (with OUT_DIR/glquake.map).
#
# Steps:
#   1. copy the source and apply glquake-ditto.patch (64-bit fixes, larger
#      limits, FitzQuake protocol 666 and RMQ 999, fog, -benchmark);
#   2. compile the files in files.txt with clang for x86_64-pc-windows-msvc
#      against ports/sdk's headers;
#   3. make import libraries for the names the objects use (tools/mkimports.c);
#   4. link with lld-link.
#
# The script is MIT; the patch, like Quake, is GPL version 2 or later.
set -eu
QUAKE_REPO=${QUAKE_REPO:-https://github.com/id-Software/quake.git}
QUAKE_COMMIT=bf4ac424ce754894ac8f1dae6a3981954bc9852d

HERE=$(cd "$(dirname "$0")" && pwd)
DITTO=$(cd "$HERE/../.." && pwd)
OUT=$(mkdir -p "${1:?output dir}" && cd "$1" && pwd)
EXPORTS="$DITTO/build/user/w64/exports.inc"
[ -f "$EXPORTS" ] || { echo "build.sh: $EXPORTS is missing: run make build/user/w64/winrun first" >&2; exit 1; }
MKIMPORTS="$DITTO/build/host/mkimports"
[ -x "$MKIMPORTS" ] || { echo "build.sh: $MKIMPORTS is missing: run make build/host/mkimports first" >&2; exit 1; }

if [ $# -ge 2 ]; then
    SRC=$(cd "$2" && pwd)
else
    if [ ! -d "$OUT/quake/.git" ]; then
        echo "  GIT      $QUAKE_REPO"
        git clone -q "$QUAKE_REPO" "$OUT/quake"
    fi
    git -C "$OUT/quake" -c advice.detachedHead=false checkout -q "$QUAKE_COMMIT"
    SRC="$OUT/quake/WinQuake"
fi

echo "  PATCH    glquake-ditto.patch"
rm -rf "$OUT/src" "$OUT/obj" "$OUT/lib"
mkdir -p "$OUT/src" "$OUT/obj"
for f in "$SRC"/*.c "$SRC"/*.h "$SRC"/progdefs.q1 "$SRC"/progdefs.q2 "$SRC"/../gnu.txt; do
    if [ -f "$f" ]; then cp "$f" "$OUT/src/"; fi
done
(cd "$OUT/src" && patch -s -p1 < "$HERE/glquake-ditto.patch")

CFLAGS="--target=x86_64-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe \
 -fno-ms-compatibility -fms-extensions -fcommon -w -DGLQUAKE \
 -I$DITTO/ports/sdk/include -I$DITTO/user/w64/test/inc"
echo "  CC       $(wc -w < "$HERE/files.txt") files"
pids=""
for f in $(cat "$HERE/files.txt"); do
    clang $CFLAGS -c "$OUT/src/$f" -o "$OUT/obj/${f%.c}.obj" &
    pids="$pids $!"
done
clang $CFLAGS -c "$DITTO/ports/sdk/lib/crt0.c" -o "$OUT/obj/crt0.obj" &
pids="$pids $!"
for p in $pids; do wait $p; done

"$MKIMPORTS" "$EXPORTS" "$OUT/obj" "$OUT/lib"
echo "  LINK     glquake.exe"
lld-link /nologo /entry:WinMainCRTStartup /subsystem:windows /nodefaultlib \
    /map:"$OUT/glquake.map" /out:"$OUT/glquake.exe" "$OUT"/obj/*.obj "$OUT"/lib/*.lib
ls -l "$OUT/glquake.exe"
