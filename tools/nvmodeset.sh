#!/bin/sh
# Build the OS-agnostic core of nvidia-modeset (src/nvidia-modeset, NVKMS:
# what NVIDIA ships prebuilt as nv-modeset-kernel.o_binary) into one
# relocatable object, as tools/nvcore.sh does for src/nvidia: Ditto's
# compiler, our own commands, nothing from the source tree run.  The file
# lists come from srcs.mk (C and the DisplayPort library's C++), the flags
# from src/nvidia-modeset/Makefile and utils.mk for x86-64 with clang.
#
#     sh tools/nvmodeset.sh NVSRC OUT     (make nvidia-modeset-core NVSRC=...)
#
# OUT gets modeset/obj/, modeset/build.log, nv-modeset-kernel.o and
# modeset-undef.txt (the symbols the core needs from the glue in
# kernel-open/nvidia-modeset and from nvidia.ko).  See docs/nvidia.md.
#
# SPDX-License-Identifier: MIT
set -u
CC=${CC:-clang}
CXX=${CXX:-clang++}
LD=${LD:-ld.lld}
OBJCOPY=${OBJCOPY:-llvm-objcopy}
NM=${NM:-llvm-nm}
XZ=${XZ:-xz}

if [ "${1:-}" = "-1" ]; then
    # one file: $2 relative to src/nvidia-modeset (environment from the main run)
    src=$2
    obj=$W/obj/$(echo "$src" | sed 's|\.\./||g' | tr / _ | sed 's/\.c$/.o/; s/\.cpp$/.o/')
    case $src in
    *.cpp) $CXX $MSF $MSCXX $MSI -c "$S/$src" -o "$obj" 2> "$obj.err" ;;
    *)     $CC $MSF $MSC $MSI -c "$S/$src" -o "$obj" 2> "$obj.err" ;;
    esac
    st=$?
    [ -s "$obj.err" ] || rm -f "$obj.err"
    if [ $st = 0 ]; then echo "ok $src"; else echo "FAIL $src"; fi
    exit 0
fi

T=$(cd "${1:?usage: nvmodeset.sh NVSRC OUT}" && pwd) || exit 1
mkdir -p "${2:?usage: nvmodeset.sh NVSRC OUT}/modeset/obj"
OUT=$(cd "$2" && pwd)
W=$OUT/modeset
SHOW=${2%/}
S=$T/src/nvidia-modeset
C=$T/src/common
[ -f "$S/srcs.mk" ] || { echo "nvmodeset: $S/srcs.mk not found" >&2; exit 1; }
VER=$(sed -n 's/^NVIDIA_VERSION = //p' "$T/version.mk")

printf 'const char NV_KMS_ID[] = "nvidia id: NVIDIA UNIX Open Kernel Mode Setting Driver for x86_64  %s  Release Build  (Ditto)";\nconst char *const pNV_KMS_ID = NV_KMS_ID + 11;\n' "$VER" > "$W/g_nvid_string.c"

MSI=
for d in ../common/sdk/nvidia/inc ../common/sdk/nvidia/inc/hw ../common/shared/inc ../common/inc \
    ../common/softfloat/nvidia ../common/softfloat/source/include ../common/softfloat/source/8086-SSE \
    ../common/unix/common/utils/interface ../common/unix/common/inc ../common/modeset \
    os-interface/include kapi/interface ../nvidia/arch/nvalloc/unix/include interface include \
    kapi/include generated ../common/displayport/inc ../common/displayport/inc/dptestutil \
    ../common/inc/displayport ../common/unix/nvidia-3d/interface ../common/unix/nvidia-push/interface \
    ../common/unix/nvidia-3d/include ../common/unix/nvidia-push/include \
    ../common/unix/xzminidec/interface ../common/unix/nvidia-headsurface src/shaders; do
    MSI="$MSI -I$S/$d"
done

# Ditto's kernel target (as nvcore.sh) with the defines of
# src/nvidia-modeset/Makefile and utils.mk; -DNV_UNIX because
# cpuopsys.h keys UNIX on __unix__, which the bare-metal target lacks.
# No -mfunction-return / -mindirect-branch thunks: Ditto's kernel has no
# retpoline thunks to call (NVIDIA's makefile also drops what the
# compiler refuses).
MSF="--target=x86_64-unknown-elf -O2 -Wall -Wextra -fno-strict-aliasing
 -Wformat -Wreturn-type -Wswitch -Wno-sign-compare -Wno-unused-parameter
 -Wno-missing-field-initializers -Wno-format-zero-length -Wno-cast-qual
 -DNV_UNIX -DNV_LINUX -DNV_X86_64 -DNV_ARCH_BITS=64 -include $C/sdk/nvidia/inc/cpuopsys.h
 -DNDEBUG -D_LANGUAGE_C -D__NO_CTYPE -DNV_CPU_INTRINSICS_KERNEL -DNVHDMIPKT_RM_CALLS_INTERNAL=0
 -DNVHDMIPKT_NVKMS -DSOFTFLOAT_ROUND_ODD -DSOFTFLOAT_FAST_DIV32TO16 -DSOFTFLOAT_FAST_DIV64TO32
 -DNVT_USE_NVKMS -DNV_SMG_IN_NVKMS -DNV_PUSH_IN_KERNEL -DNV_XZ_CUSTOM_MEM_HOOKS
 -DNV_XZ_USE_NVTYPES -DXZ_DEC_SINGLE
 -msoft-float -mno-red-zone -mcmodel=kernel -mno-mmx -mno-sse -mno-sse2 -mno-3dnow
 -fno-pic -fno-common -fomit-frame-pointer -ffreestanding -fno-stack-protector
 -ffunction-sections -fdata-sections -fcf-protection=return -fno-jump-tables"
MSC="-std=gnu11 -Wimplicit -Wstrict-prototypes -Wmissing-prototypes"
MSCXX="-std=gnu++11 -fno-operator-names -fno-rtti -fno-exceptions -fcheck-new"

{ sed -n 's/^SRCS += //p' "$S/srcs.mk"; sed -n 's/^SRCS_CXX += //p' "$S/srcs.mk"; } > "$W/srcs.txt"
rm -f "$W"/obj/*.o "$W"/obj/*.err
export CC CXX W S MSF MSC MSCXX MSI
xargs -P "${JOBS:-4}" -n 1 sh "$0" -1 < "$W/srcs.txt" > "$W/build.log"
$CC $MSF $MSC -c "$W/g_nvid_string.c" -o "$W/obj/g_nvid_string.o"
ok=$(grep -c '^ok' "$W/build.log")
bad=$(grep -c '^FAIL' "$W/build.log")
cxx=$(grep -c '^ok .*\.cpp$' "$W/build.log")
echo "nvmodeset: $VER: $ok files compiled ($cxx of them C++), $bad failed (errors in $SHOW/modeset/obj/*.err)"
[ "$bad" = 0 ] || exit 1

# The 3D engine's shaders, xz-compressed and embedded read-only, as the
# Makefile's COMPRESS_SHADERS and READ_ONLY_OBJECT_FROM_FILE_RULE do:
# symbols _binary_<arch>_shaders_xz_start/_end.
for a in turing ampere hopper blackwell gb20x; do
    $XZ -ce -C none < "$S/src/shaders/g_${a}_shaders" > "$W/${a}_shaders.xz" || exit 1
    (cd "$W" && $LD -r -z noexecstack --format=binary -m elf_x86_64 "${a}_shaders.xz" -o "obj/${a}_shaders.xz.o") || exit 1
    $OBJCOPY --rename-section .data=.rodata,contents,alloc,load,data,readonly "$W/obj/${a}_shaders.xz.o" || exit 1
done

# Without NVIDIA's nvkms.ld: it merges .text.* into one .text, which
# with the C++ COMDAT groups leaves lld 18 (no --force-group-allocation,
# that NVIDIA's makefile wants for it) many relocation sections for one
# section.  The kernel's linker script merges them in the end anyway.
find "$W/obj" -name '*.o' | sort > "$W/objs.txt"
$LD --gc-sections -r -o "$OUT/nv-modeset-kernel.o" \
    @"$W/objs.txt" @"$S/exports_link_command.txt" || exit 1
# On Linux the module keeps its symbols to itself; linked into one kernel
# with nv-kernel.o (which has its own nvstatusToString, for one) only the
# entry points the glue calls (exports_link_command.txt) stay global.
tr " " "\n" < "$S/exports_link_command.txt" | sed -n "s/^--undefined=//p" > "$W/exports.txt"
$OBJCOPY --remove-section=.note.gnu.property \
    --keep-global-symbols="$W/exports.txt" "$OUT/nv-modeset-kernel.o" || exit 1
$NM -u "$OUT/nv-modeset-kernel.o" | awk '{print $2}' > "$OUT/modeset-undef.txt"
echo "nvmodeset: $SHOW/nv-modeset-kernel.o, needs $(wc -l < "$OUT/modeset-undef.txt") symbols from the glue ($SHOW/modeset-undef.txt)"
