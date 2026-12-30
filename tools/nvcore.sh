#!/bin/sh
# Build the OS-agnostic core of NVIDIA's open kernel modules (src/nvidia,
# what NVIDIA ships prebuilt as nv-kernel.o_binary) into one relocatable
# object, with Ditto's compiler and our own commands.  NVIDIA's makefiles
# call shell scripts of their own (nv-compiler.sh) through $(shell); this
# does not run them, nor anything else from the source tree: it reads the
# file list from srcs.mk and openspdm.mk and uses the flags that
# src/nvidia/Makefile and utils.mk give for x86-64 with clang.
#
#     sh tools/nvcore.sh NVSRC OUT        (make nvidia-core NVSRC=...)
#
# NVSRC is a checkout of github.com/NVIDIA/open-gpu-kernel-modules; OUT
# gets obj/, build.log, nv-kernel.o and undef.txt (the symbols the core
# needs from the glue in kernel-open/).  See docs/nvidia.md.
#
# SPDX-License-Identifier: MIT
set -u
CC=${CC:-clang}
LD=${LD:-ld.lld}
OBJCOPY=${OBJCOPY:-llvm-objcopy}
NM=${NM:-llvm-nm}

if [ "${1:-}" = "-1" ]; then
    # one file: $2 relative to src/nvidia (environment from the main run)
    src=$2
    obj=$OUT/obj/$(echo "$src" | tr / _ | sed 's/\.c$/.o/')
    if grep -qxF "$src" "$OUT/spdm.txt"; then
        $CC $NVF $NVI $NVSPDM '-DLIBSPDM_CONFIG=<nvspdm_rmconfig.h>' -c "$S/$src" -o "$obj" 2> "$obj.err"
    else
        $CC $NVF $NVI -c "$S/$src" -o "$obj" 2> "$obj.err"
    fi
    st=$?
    [ -s "$obj.err" ] || rm -f "$obj.err"
    if [ $st = 0 ]; then echo "ok $src"; else echo "FAIL $src"; fi
    exit 0
fi

T=$(cd "${1:?usage: nvcore.sh NVSRC OUT}" && pwd) || exit 1
mkdir -p "${2:?usage: nvcore.sh NVSRC OUT}/obj"
OUT=$(cd "$2" && pwd)
SHOW=${2%/}
S=$T/src/nvidia
C=$T/src/common
[ -f "$S/srcs.mk" ] || { echo "nvcore: $S/srcs.mk not found" >&2; exit 1; }
VER=$(sed -n 's/^NVIDIA_VERSION = //p' "$T/version.mk")

printf '#define NVIDIA_VERSION "%s"\n' "$VER" > "$OUT/version.h"
printf 'const char NVRM_ID[] = "nvidia id: NVIDIA UNIX Open Kernel Module for x86_64  %s  Release Build  (Ditto)";\nconst char *const pNVRM_ID = NVRM_ID + 11;\n' "$VER" > "$OUT/g_nvid_string.c"

NVI=
for d in kernel/inc interface ../common/sdk/nvidia/inc ../common/sdk/nvidia/inc/hw \
    arch/nvalloc/common/inc arch/nvalloc/common/inc/gsp arch/nvalloc/common/inc/deprecated \
    arch/nvalloc/unix/include inc inc/os ../common/shared/inc ../common/inc \
    ../common/uproc/os/libos-v2.0.0/include ../common/uproc/os/common/include \
    ../common/inc/swref ../common/inc/swref/published generated \
    ../common/nvswitch/kernel/inc ../common/nvswitch/interface ../common/nvswitch/common/inc \
    ../common/inc/displayport ../common/nvlink/interface ../common/nvlink/inband/interface \
    src/mm/uvm/interface inc/libraries src/libraries inc/kernel \
    ../common/mbedtls/3.6.2/include ../common/mbedtls/3.6.2/nvidia; do
    NVI="$NVI -I$S/$d"
done
NVI="$NVI -I$OUT"

SPDMK=$S/src/libraries/libspdm/nvidia/openspdm.mk
SPDMV=$(sed -n 's/^LIBSPDM_VERSION *:= *//p' "$SPDMK")
spdm_path() { sed "s|\$(LIBSPDM_SOURCE_DIR)|src/libraries/libspdm|; s|\$(LIBSPDM_VERSION)|$SPDMV|"; }
NVSPDM=
for d in $(sed -n 's/^LIBSPDM_INCLUDES += //p' "$SPDMK" | spdm_path); do NVSPDM="$NVSPDM -I$S/$d"; done
sed -n 's/^LIBSPDM_SOURCES += //p' "$SPDMK" | spdm_path > "$OUT/spdm.txt"
sed -n 's/^SRCS += //p' "$S/srcs.mk" > "$OUT/srcs.txt"

# Ditto's kernel target plus NV_UNIX (cpuopsys.h keys UNIX on __unix__,
# which the bare-metal target does not define).
NVF="--target=x86_64-unknown-elf -std=gnu11 -O2 -Wall -fno-strict-aliasing
 -fno-omit-frame-pointer -Wformat=2 -Wno-unused-parameter -Wno-format-zero-length
 -DNV_UNIX -DNV_LINUX -DNV_X86_64 -DNV_ARCH_BITS=64 -include $C/sdk/nvidia/inc/cpuopsys.h
 -D_LANGUAGE_C -D__NO_CTYPE -DNVRM -DLOCK_VAL_ENABLED=0 -DPORT_ATOMIC_64_BIT_SUPPORTED=1
 -DPORT_IS_KERNEL_BUILD=1 -DPORT_IS_CHECKED_BUILD=0 -DPORT_MODULE_atomic=1 -DPORT_MODULE_core=1
 -DPORT_MODULE_cpu=1 -DPORT_MODULE_crypto=1 -DPORT_MODULE_debug=1 -DPORT_MODULE_memory=1
 -DPORT_MODULE_safe=1 -DPORT_MODULE_string=1 -DPORT_MODULE_sync=1 -DPORT_MODULE_thread=1
 -DPORT_MODULE_time=1 -DPORT_MODULE_util=1 -DPORT_MODULE_example=0 -DPORT_MODULE_mmio=0
 -DRS_STANDALONE=0 -DRS_STANDALONE_TEST=0 -DRS_COMPATABILITY_MODE=1 -DRS_PROVIDES_API_STATE=0
 -DNV_CONTAINERS_NO_TEMPLATES -DINCLUDE_NVLINK_LIB -DINCLUDE_NVSWITCH_LIB
 -DNV_PRINTF_STRINGS_ALLOWED=1 -DNV_ASSERT_FAILED_USES_STRINGS=1 -DPORT_ASSERT_FAILED_USES_STRINGS=1
 -DMBEDTLS_USER_CONFIG_FILE=<nvrm_mbedtls_config.h>
 -Werror-implicit-function-declaration -Wwrite-strings -Wundef -fno-common -ffreestanding
 -fno-stack-protector -msoft-float -mno-red-zone -mcmodel=kernel -mno-mmx -mno-sse -mno-sse2
 -fno-pic -ffunction-sections -fdata-sections -fcf-protection=return -fno-jump-tables
 -Wstrict-prototypes -Wold-style-definition"

export CC OUT S NVF NVI NVSPDM
xargs -P "${JOBS:-4}" -n 1 sh "$0" -1 < "$OUT/srcs.txt" > "$OUT/build.log"
$CC $NVF $NVI -c "$OUT/g_nvid_string.c" -o "$OUT/obj/g_nvid_string.o"
ok=$(grep -c '^ok' "$OUT/build.log")
bad=$(grep -c '^FAIL' "$OUT/build.log")
echo "nvcore: $VER: $ok files compiled, $bad failed (errors in $SHOW/obj/*.err)"
[ "$bad" = 0 ] || exit 1

find "$OUT/obj" -name '*.o' | sort > "$OUT/objs.txt"
$LD --gc-sections -T "$S/nv-kernel.ld" -r -o "$OUT/nv-kernel.o" \
    @"$OUT/objs.txt" @"$S/exports_link_command.txt" || exit 1
$OBJCOPY --localize-symbol=memset --localize-symbol=memcpy \
    --remove-section=.note.gnu.property "$OUT/nv-kernel.o" || exit 1
$NM -u "$OUT/nv-kernel.o" | awk '{print $2}' > "$OUT/undef.txt"
echo "nvcore: $SHOW/nv-kernel.o, needs $(wc -l < "$OUT/undef.txt") symbols from the glue ($SHOW/undef.txt)"
