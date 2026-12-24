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
#   KERNEL=1    디스크의 부트로더 대신 이 폴더의 ditto.bin과 ditto-initramfs.cpio로
#               켭니다. 새 커널을 디스크에 넣지 않고 한 번 시험해 볼 때.
#               APPEND=...로 커널 명령줄 (예: APPEND=ditto.root=ram)
#   DISK=...    ditto.qcow2 대신 이 디스크 (바뀐 대로 저장)
#   NET=0       네트워크 없이 (HEADLESS=1: 창 없이, 직렬 포트만)
#
#   sh run.sh update
#               이 폴더의 ditto-update.img(새 Ditto)를 ditto.qcow2에 넣습니다. 새
#               커널로 한 번 켜서 디스크의 부트 메뉴에 새 커널을 넣고(전 것은 두 번째
#               칸에 남음) 끕니다. 그다음부터는 그냥 sh run.sh로 새 Ditto가 켜지고,
#               안 되면 부트 메뉴에서 2를 누르면 전 것으로 켜집니다. 디스크에 자리가
#               모자라면 qemu-img로 256 MiB 늘립니다(파일 시스템은 그대로).
#
# ditto.qcow2(리눅스 프로그램이 든 Ditto 디스크)는 pkg install로 깐 것이 남도록
# 바뀐 대로 저장합니다. 처음 상태로 돌리려면 꾸러미의 ditto.qcow2를 다시 복사하면
# 됩니다. ditto.img와 게임 디스크는 snapshot=on이라 끄면 처음으로 돌아갑니다.
# SPDX-License-Identifier: MIT
cd "$(dirname "$0")" || exit 1
QEMU=${QEMU:-qemu-system-x86_64}
if ! command -v "$QEMU" >/dev/null 2>&1; then
    echo "QEMU가 없습니다. 맥: brew install qemu   우분투: sudo apt install qemu-system-x86" >&2
    exit 1
fi
mode=${1:-}
if [ -n "$DISK" ]; then
    case $DISK in *.qcow2) fmt=qcow2 ;; *) fmt=raw ;; esac
    disk=file=$DISK,format=$fmt,if=virtio
elif [ -f ditto.qcow2 ]; then
    DISK=ditto.qcow2 fmt=qcow2
    disk=file=ditto.qcow2,format=qcow2,if=virtio
else
    disk=file=ditto.img,format=raw,if=virtio,snapshot=on
fi
set -- -m "${MEM:-2048M}" -smp "${CPUS:-4}" -no-reboot -drive $disk
if [ "$mode" = update ]; then
    upd=${UPDATE_IMG:-ditto-update.img}
    kbin=${KERNEL_BIN:-ditto.bin} kcpio=${KERNEL_INITRD:-ditto-initramfs.cpio}
    if [ -z "$DISK" ] || [ ! -f "$DISK" ]; then
        echo "update: 바꿀 디스크(ditto.qcow2)가 이 폴더에 없습니다. DISK=경로 로 알려 주세요." >&2
        exit 1
    fi
    for f in "$upd" "$kbin" "$kcpio"; do
        if [ ! -f "$f" ]; then
            echo "update: $f 가 없습니다. 새 꾸러미의 ditto-update.img, ditto.bin, ditto-initramfs.cpio를 이 폴더에 두세요." >&2
            exit 1
        fi
    done
    # Room for the new kernel: a disk whose boot partition 1 is too small
    # for another kernel and initramfs, and that has no partition 4 yet,
    # gets 256 MiB more at its end, where ditto update makes partition 4.
    if command -v qemu-img >/dev/null 2>&1; then
        t=$(mktemp "${TMPDIR:-/tmp}/ditto-mbr.XXXXXX")
        if qemu-img dd -f "$fmt" -O raw bs=512 count=1 if="$DISK" of="$t" >/dev/null 2>&1; then
            p() { od -An -tu4 -j "$1" -N4 "$t" | tr -d ' '; }
            t4=$(od -An -tu1 -j 498 -N1 "$t" | tr -d ' ')
            end=0
            for i in 0 1 2 3; do
                e=$(( $(p $((454 + 16 * i))) + $(p $((458 + 16 * i))) ))
                [ "$e" -gt "$end" ] && end=$e
            done
            set_kib=$(( ($(wc -c < "$kbin") + $(wc -c < "$kcpio")) / 1024 ))
            p1_kib=$(( $(p 458) / 2 ))
            size=$(qemu-img info -f "$fmt" "$DISK" | sed -n 's/^virtual size: .*(\([0-9]*\) bytes).*/\1/p')
            free_kib=$(( ${size:-0} / 1024 - end / 2 ))
            if [ "${t4:-0}" = 0 ] && [ "$p1_kib" -lt $(( set_kib * 3 )) ] && [ "$free_kib" -lt $(( set_kib * 3 + 1024 )) ]; then
                echo "update: 새 커널을 둘 자리를 위해 $DISK 를 256 MiB 늘립니다"
                qemu-img resize -f "$fmt" "$DISK" +256M >/dev/null || { rm -f "$t"; exit 1; }
            fi
        fi
        rm -f "$t"
    fi
    set -- "$@" -kernel "$kbin" -initrd "$kcpio" -append "ditto.update=auto ditto.update.then=poweroff ${APPEND:-}" \
        -drive file="$upd",format=raw,if=virtio,readonly=on
    echo "update: 새 Ditto를 $DISK 에 넣습니다. 끝나면 QEMU가 꺼집니다."
elif [ -n "$KERNEL" ]; then
    if [ ! -f ditto.bin ] || [ ! -f ditto-initramfs.cpio ]; then
        echo "KERNEL=1: 이 폴더에 ditto.bin과 ditto-initramfs.cpio가 있어야 합니다." >&2
        exit 1
    fi
    set -- "$@" -kernel ditto.bin -initrd ditto-initramfs.cpio -append "${APPEND:-}"
fi
# more disks, in this order: GLQuake is /dev/vdb, Quake III /dev/vdc
for g in quake q3; do
    [ "$mode" = update ] && break
    if [ -f $g.qcow2 ]; then set -- "$@" -drive file=$g.qcow2,format=qcow2,if=virtio,snapshot=on
    elif [ -f $g.img ]; then set -- "$@" -drive file=$g.img,format=raw,if=virtio,snapshot=on
    fi
done
[ "${NET:-1}" = 0 ] || set -- "$@" -netdev user,id=n0,hostfwd=tcp:127.0.0.1:8080-:8080 -device virtio-net-pci,netdev=n0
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
[ -z "$HEADLESS" ] || set -- "$@" -display none
if [ "$mode" = update ]; then
    "$QEMU" "$@" -serial stdio || exit 1
    echo "update: 끝났습니다. 이제 sh run.sh 로 켜면 디스크의 부트 메뉴가 새 Ditto를 켭니다 (전 것은 메뉴의 2번)."
    exit 0
fi
exec "$QEMU" "$@" -serial stdio
