#!/bin/sh
# Ditto를 QEMU로 켭니다 (리눅스, macOS).   sh run.sh
#
#   CPUS=4      CPU 수 (기본 4)
#   MEM=2048M   메모리 (기본 2048M, 게임을 하려면 2048M 넘게)
#   FAST=1      하드웨어 가상화(리눅스 KVM, 인텔 맥 HVF)를 씁니다. 아직 시험하지
#               못한 길이라, 이상하면 FAST 없이 켜 주세요.
#   QEMU=...    qemu-system-x86_64가 다른 곳에 있으면
#   UEFI=1      BIOS 대신 UEFI 펌웨어(OVMF)로 켭니다. 요즘 PC처럼 EFI 파티션의
#               Ditto UEFI 로더로 부팅합니다. OVMF.fd가 다른 곳에 있으면
#               UEFI=/경로/OVMF.fd (우분투: sudo apt install ovmf)
#   TABLET=0    USB 태블릿을 빼고 PS/2 마우스만 씁니다. 기본은 USB 태블릿이라
#               마우스가 QEMU 창에 잡히지 않고 그대로 드나듭니다.
#
# 디스크는 snapshot=on이라 Ditto 안에서 무엇을 바꿔도 파일은 그대로입니다. 리눅스
# 프로그램 디스크(linux.qcow2)만은 pkg install로 깐 것이 남도록 바뀐 대로 저장합니다
# (처음 상태로 돌리려면 꾸러미의 linux.qcow2를 다시 복사하면 됩니다).
# SPDX-License-Identifier: MIT
cd "$(dirname "$0")" || exit 1
QEMU=${QEMU:-qemu-system-x86_64}
if ! command -v "$QEMU" >/dev/null 2>&1; then
    echo "QEMU가 없습니다. 맥: brew install qemu   우분투: sudo apt install qemu-system-x86" >&2
    exit 1
fi
set -- -m "${MEM:-2048M}" -smp "${CPUS:-4}" -no-reboot \
    -drive file=ditto.img,format=raw,if=virtio,snapshot=on
# more disks, in this order: GLQuake is /dev/vdb, Quake III /dev/vdc, the Linux programs' disk /dev/vdd
for g in quake q3 linux; do
    snap=,snapshot=on
    [ $g = linux ] && snap=
    if [ -f $g.qcow2 ]; then set -- "$@" -drive file=$g.qcow2,format=qcow2,if=virtio$snap
    elif [ -f $g.img ]; then set -- "$@" -drive file=$g.img,format=raw,if=virtio$snap
    fi
done
set -- "$@" -netdev user,id=n0,hostfwd=tcp:127.0.0.1:8080-:8080 -device virtio-net-pci,netdev=n0
# a USB tablet: the pointer goes where the host's is, with no grabbing
[ "${TABLET:-1}" = 0 ] || set -- "$@" -device qemu-xhci,id=xhci -device usb-tablet,bus=xhci.0
case "$(uname -s)" in
Darwin) set -- "$@" -audiodev coreaudio,id=snd0 -device AC97,audiodev=snd0 ;;
*) set -- "$@" -device AC97 ;;
esac
if [ -n "$UEFI" ]; then
    fw=$UEFI
    if [ "$fw" = 1 ]; then
        fw=
        for f in /usr/share/ovmf/OVMF.fd /usr/share/qemu/OVMF.fd /usr/share/edk2/ovmf/OVMF.fd \
                 /usr/share/edk2-ovmf/x64/OVMF.fd /usr/share/OVMF/OVMF.fd; do
            if [ -f "$f" ]; then fw=$f; break; fi
        done
    fi
    if [ -z "$fw" ] || [ ! -f "$fw" ]; then
        echo "UEFI 펌웨어(OVMF.fd)를 찾지 못했습니다. UEFI=/경로/OVMF.fd 로 알려 주세요." >&2
        exit 1
    fi
    set -- "$@" -bios "$fw"
fi
if [ -n "$FAST" ]; then
    case "$(uname -s)" in
    Darwin) set -- "$@" -accel hvf -accel tcg ;;
    *) set -- "$@" -accel kvm -accel tcg ;;
    esac
fi
exec "$QEMU" "$@" -serial stdio
