#!/bin/sh
# nvglue.sh: compile NVIDIA's Linux glue (kernel-open/nvidia/*.c, or
# kernel-open/nvidia-modeset/*.c) against the linuxkpi headers, to see
# which files the linuxkpi can already carry (docs/nvidia.md).  NVIDIA's own scripts (conftest.sh, nv-compiler.sh)
# are never run: the conftest answers are kernel/linux/nvidia/conftest/*.h.
#
#   sh tools/nvglue.sh <open-gpu-kernel-modules checkout> <out dir> [cc] [ditto.elf] [module]
#
# module is nvidia (the default) or nvidia-modeset (docs/nvidia.md step 6).
#
# Writes <out>/<file>.o or <out>/<file>.err for each file and a summary
# (<out>/summary.txt): the files that compile, and for the others the
# first missing header or error.  The flags are those of NVIDIA's Kbuild
# and <module>.Kbuild for x86-64 (as tools/nvcore.sh does for the core),
# with the kernel's code generation and the linuxkpi's include paths.
#
# Given the kernel (build/ditto.elf), the symbols each compiled file
# needs are looked up in it, in the other compiled files and in NVIDIA's
# core (<out>/../nv-kernel.o from tools/nvcore.sh, if there): "ok" then
# means the file compiles and would link.  For nvidia-modeset they are
# also looked up in its core (<out>/../nv-modeset-kernel.o, from
# tools/nvmodeset.sh) and in nvidia's glue (<out>/../glue/*.o): the
# modules are linked into one kernel, so their exports are plain calls.
#
# SPDX-License-Identifier: MIT
set -eu

src=${1:?usage: nvglue.sh <open-gpu-kernel-modules> <out> [cc] [ditto.elf] [module]}
out=${2:?usage: nvglue.sh <open-gpu-kernel-modules> <out> [cc] [ditto.elf] [module]}
cc=${3:-clang}
elf=${4:-}
mod=${5:-nvidia}
ko=$src/kernel-open
here=$(cd "$(dirname "$0")/.." && pwd)
[ -f "$ko/nvidia/nv.c" ] || { echo "nvglue: $ko/nvidia/nv.c not found" >&2; exit 1; }
case $mod in
nvidia)
    # nvidia/nvidia.Kbuild
    modflags="-DKBUILD_MODNAME=\"nvidia\" -DNVIDIA_UNDEF_LEGACY_BIT_MACROS -DLIBSPDM_CONFIG=\"nvspdm_rmconfig.h\"" ;;
nvidia-modeset)
    # nvidia-modeset/nvidia-modeset.Kbuild (Kbuild names the module
    # nvidia_modeset)
    modflags="-DKBUILD_MODNAME=\"nvidia_modeset\" -DNV_BUILD_MODULE_INSTANCES=0 -DNVKMS_CONFIG_FILE_SUPPORTED=1" ;;
*) echo "nvglue: unknown module $mod" >&2; exit 1 ;;
esac
version=$(sed -n 's/^NVIDIA_VERSION = //p' "$src/version.mk" 2>/dev/null || true)
[ -n "$version" ] || version=$(basename "$src")
mkdir -p "$out"

# The kernel's code generation (Makefile KERNEL_CFLAGS, as LKPI_CFLAGS) ...
set -- --target=x86_64-unknown-elf -std=gnu11 -ffreestanding -nostdlib \
    -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mno-80387 -mcmodel=kernel \
    -fno-pic -fno-pie -fno-stack-protector -fno-omit-frame-pointer \
    -fno-asynchronous-unwind-tables -fno-common -O2 \
    -nostdinc -isystem "$("$cc" -print-resource-dir)/include" \
    -I"$here/kernel/linux/nvidia" -I"$here/kernel/linux/include" \
    -include linux/kconfig.h -include linux/compiler.h
# ... and NVIDIA's flags (Kbuild, <module>/<module>.Kbuild; release build).
set -- "$@" -I"$ko/common/inc" -I"$ko" -I"$ko/$mod" \
    -Wall -Wno-cast-qual -Wno-format-extra-args -Wno-unused-function -Wuninitialized \
    -fno-strict-aliasing -Werror=undef \
    -D__KERNEL__ -DMODULE -DNVRM $modflags \
    -DNV_VERSION_STRING="\"$version\"" -DNV_FILESYSTEM_ACCESS_AVAILABLE=1 \
    -DNV_UVM_ENABLE -DNV_SPECTRE_V2=0 -DNV_KERNEL_INTERFACE_LAYER \
    -DNV_UNIX -DNV_LINUX \
    -UDEBUG -U_DEBUG -DNDEBUG

# The common/inc headers of the base, each after the NVIDIA types it
# assumes (as the files that use it include them).
[ "$mod" != nvidia ] || for h in nv-time.h nv-timer.h nv-lock.h nv-list-helpers.h nv-kref.h nv-kthread-q.h nv-hash.h; do
    printf '#include "nvtypes.h"\n#include "nvstatus.h"\n#include "%s"\n' "$h" > "$out/probe.c"
    if "$cc" "$@" -fsyntax-only "$out/probe.c" 2> "$out/probe-$h.err"; then
        rm -f "$out/probe-$h.err"
        echo "header  ok      $h"
    else
        echo "header  FAILED  $h: $(grep -m 1 'error' "$out/probe-$h.err" | sed 's/^[^ ]* //')"
    fi
done
rm -f "$out/probe.c"

ok=0; bad=0; built=
: > "$out/summary.txt"
for f in "$ko/$mod"/*.c; do
    name=$(basename "$f" .c)
    # nvidia-modeset carries its own copy of nvidia's nv-kthread-q.c (the
    # same file); in one kernel nvidia's serves both.
    [ "$mod.$name" != nvidia-modeset.nv-kthread-q ] || continue
    if "$cc" "$@" -c "$f" -o "$out/$name.o" 2> "$out/$name.err"; then
        rm -f "$out/$name.err"
        built="$built $name"
    else
        rm -f "$out/$name.o"
        # The first missing header, else the first error.
        why=$(sed -n 's/.*fatal error: \(.*\) file not found/missing \1/p' "$out/$name.err" | head -n 1)
        [ -n "$why" ] || why=$(grep -m 1 'error:' "$out/$name.err" | sed 's/^[^ ]* //')
        echo "FAILED  $name: $why" >> "$out/summary.txt"
        bad=$((bad + 1))
    fi
done

if [ -n "$elf" ]; then
    { llvm-nm --defined-only "$elf"
      [ ! -f "$out/../nv-kernel.o" ] || llvm-nm --defined-only "$out/../nv-kernel.o"
      if [ "$mod" = nvidia-modeset ]; then
          [ ! -f "$out/../nv-modeset-kernel.o" ] || llvm-nm --defined-only "$out/../nv-modeset-kernel.o"
          for o in "$out"/../glue/*.o; do [ ! -f "$o" ] || llvm-nm --defined-only "$o"; done
      fi
      for name in $built; do llvm-nm --defined-only "$out/$name.o"; done
    } | awk '{ print " " $3 }' | sort -u > "$out/defined.syms"
fi
for name in $built; do
    missing=
    if [ -n "$elf" ]; then
        for s in $(llvm-nm -u "$out/$name.o" | awk '{ print $2 }'); do
            grep -q " $s\$" "$out/defined.syms" || missing="$missing $s"
        done
    fi
    if [ -n "$missing" ]; then
        echo "FAILED  $name: compiles; unresolved:$missing" >> "$out/summary.txt"
        bad=$((bad + 1))
    else
        echo "ok      $name" >> "$out/summary.txt"
        ok=$((ok + 1))
    fi
done
sort -o "$out/summary.txt" "$out/summary.txt"
cat "$out/summary.txt"
echo "nvglue: $version: $ok of $((ok + bad)) files of kernel-open/$mod compile${elf:+ and link} against the linuxkpi (errors in $out/*.err)"
