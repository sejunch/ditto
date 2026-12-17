#!/bin/sh
# Builds hanlang (github.com/sejunch/hanlang) for Ditto.
#
#     sh ports/hanlang/build.sh HANLANG_SOURCE OUT_DIR HOST_TOOLS_DIR
#
# HOST_TOOLS_DIR holds das, dld and ditto-link built for this machine.
# The result in OUT_DIR:
#     bin/hanc               the compiler, a static musl program made by das and dld
#     lib/hanlang/runtime.s  the runtime, with its C part compiled for musl
#     lib/hanlang/*.han      the standard library
#
# Steps:
#   1. copy the source and apply the patches: hanc-link.patch (hanc
#      links with $HANC_LINK, else /bin/ditto-link when it exists, else
#      gcc) and runtime-musl.patch (regmatch_t is two longs in musl);
#   2. build a hanc for this machine from the source's bootstrap assembly;
#   3. make the runtime for musl (thread.c with musl-gcc -S);
#   4. compile the patched compiler with it and link the result with
#      ditto-link: das and dld, not GNU as and ld;
#   5. check the fixed point: the new hanc compiles itself to the same
#      assembly.
set -eu
SRC=$(cd "${1:?hanlang source}" && pwd)
OUT=$(mkdir -p "${2:?output dir}" && cd "$2" && pwd)
TOOLS=$(cd "${3:?host tools dir}" && pwd)
HERE=$(cd "$(dirname "$0")" && pwd)
MUSL=${MUSL:-/usr/lib/x86_64-linux-musl}
MUSL_GCC=${MUSL_GCC:-musl-gcc}

W="$OUT/work"
rm -rf "$W"
mkdir -p "$W"
# The source without its git history and build products.
(cd "$SRC" && tar cf - --exclude=.git --exclude=./hanc --exclude='*.o' .) | (cd "$W" && tar xf -)
(cd "$W" && patch -s -p1 < "$HERE/hanc-link.patch" && patch -s -p1 < "$HERE/runtime-musl.patch")

echo "  HANC     hanc for the build machine"
# (bootstrap/hanc.s may use .base64, which older GNU as lacks; das has it.)
$MUSL_GCC -O2 -c "$HERE/glibc-compat.c" -o "$W/glibc-compat.o"
DITTO_LIBC="$MUSL" "$TOOLS/ditto-link" "$W/bootstrap/hanc.s" "$W/glibc-compat.o" -o "$W/hanc" -lm -lpthread

echo "  HANC     runtime.s for musl"
(cd "$W" && ./hanc --모듈 runtime/기본.han > runtime/기본.s.tmp)
# musl has no adaptive mutexes; a plain one does the same job there.
(cd "$W" && $MUSL_GCC -O2 -S -fno-asynchronous-unwind-tables -DPTHREAD_MUTEX_ADAPTIVE_NP=PTHREAD_MUTEX_NORMAL \
    -o runtime/thread.s.raw runtime/thread.c)
(cd "$W" && sed -e '/\.note\.GNU-stack/d' -e 's/\.L/.Lth/g' runtime/thread.s.raw > runtime/thread.s.tmp)
(cd "$W" && cat runtime/helpers.s runtime/기본.s.tmp runtime/thread.s.tmp > runtime/runtime.s)

# The optional parts: the debugger link (for hanc --디버그), the stand-in
# for sound, windows on Ditto's window system (window-dwin.c, with
# user/win's dwin.c and gfx.c compiled in) and the GPU part, which runs
# the shaders on the processor (gpu-cpu.c).  None needs another library.
cp "$HERE/window-dwin.c" "$HERE/gpu-cpu.c" "$W/runtime/"
WIN_INC="-I$HERE/../../user/win -I$HERE/../../kernel/include/uapi"
for part in debug:debug.c:db sound:sound_none.c:sn gpu:gpu-cpu.c:gp window:window-dwin.c:wn; do
    name=${part%%:*}; rest=${part#*:}; file=${rest%%:*}; tag=${rest#*:}
    (cd "$W" && $MUSL_GCC -O2 -S -std=gnu11 -D_GNU_SOURCE -fno-asynchronous-unwind-tables $WIN_INC \
        -o runtime/$name.s.raw runtime/$file)
    (cd "$W" && sed -e '/\.note\.GNU-stack/d' -e "s/\.L/.L$tag/g" runtime/$name.s.raw > runtime/runtime-$name.s)
done

echo "  HANC     hanc for Ditto"
(cd "$W" && ./hanc compiler/한랭.han > hanc-ditto.s)
DITTO_LIBC="$MUSL" "$TOOLS/ditto-link" "$W/hanc-ditto.s" -o "$W/hanc-ditto" -lm -lpthread

echo "  HANC     fixed point: hanc for Ditto compiles itself"
(cd "$W" && cp hanc-ditto hanc && ./hanc compiler/한랭.han > hanc-ditto2.s)
cmp "$W/hanc-ditto.s" "$W/hanc-ditto2.s"

mkdir -p "$OUT/bin" "$OUT/lib/hanlang"
cp "$W/hanc-ditto" "$OUT/bin/hanc"
cp "$W/runtime/runtime.s" "$W/runtime/runtime-debug.s" "$W/runtime/runtime-sound.s" \
    "$W/runtime/runtime-gpu.s" "$W/runtime/runtime-window.s" "$W"/lib/*.han "$OUT/lib/hanlang/"
echo "  HANC     $OUT/bin/hanc ($(wc -c < "$OUT/bin/hanc") bytes)"
