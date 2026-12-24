#!/bin/sh
# mkdist.sh: a folder someone can boot Ditto from without building it.
#
#   dist/ditto.img      the disk image: QEMU boots it like a PC (BIOS, MBR,
#                       Ditto's loader), and written to a USB stick it boots
#                       a PC with a BIOS or with UEFI (its EFI partition)
#   dist/ditto.bin      the kernel and its initramfs, for QEMU's -kernel or
#   dist/ditto-initramfs.cpio   GRUB (docs/booting.md)
#   dist/run.sh, run.bat        start QEMU with the screen, network and sound
#   dist/ditto-update.img (with --update) the same kernel and initramfs as an
#                       update file: `sh run.sh update` puts them on a Ditto
#                       disk that is already in use (docs/booting.md)
#   dist/quake.qcow2    (when given the games) ext4 disks, compressed, with
#   dist/q3.qcow2       GLQuake, and the Quake III engine with OpenArena,
#                       each with the script that starts it
#   dist/ditto.qcow2    (with --linux, in place of ditto.img) the same disk with
#                       partition 2 holding the files Linux programs use, taken
#                       from the build host (mkrootfs --with-x): bash, python3,
#                       git, apt and dpkg for pkg install, Xvfb, GTK 3,
#                       ImageMagick, with --firefox TAR Mozilla's Firefox; QEMU
#                       writes to it, so what pkg installs stays
#   dist/ditto-usb.img.xz   that disk raw and compressed, to write to a USB
#                       stick (Rufus and balenaEtcher take .xz)
#   dist/시작하기.md     docs/quickstart.md
#   dist/버전.txt        the commit and the date it was made
#
# usage: sh tools/mkdist.sh OUT KERNEL INITRD DISK [--update IMG] [--quake EXE GAME] [--q3 OUT GAME]
#                  [--linux --boot MBR LOADER EFI|- [--firefox TAR]]
#
# TOOLS names the folder of the build tools (build/host: mkdisk, mkrootfs).
#
# SPDX-License-Identifier: MIT
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
TOOLS=${TOOLS:-$root/build/host}

[ $# -ge 4 ] || { sed -n '2,29s/^# \{0,1\}//p' "$0" >&2; exit 2; }
out=$1 kernel=$2 initrd=$3 disk=$4
shift 4
quake_exe= quake_game= q3_build= q3_game= linux= mbr= loader= efi= firefox= update=
while [ $# -gt 0 ]; do
    case $1 in
    --quake) quake_exe=$2 quake_game=$3; shift 3 ;;
    --q3) q3_build=$2 q3_game=$3; shift 3 ;;
    --linux) linux=1; shift ;;
    --boot) mbr=$2 loader=$3 efi=$4; shift 4 ;;
    --firefox) firefox=$2; shift 2 ;;
    --update) update=$2; shift 2 ;;
    *) echo "mkdist: unknown argument $1" >&2; exit 2 ;;
    esac
done

tmp=
cleanup() { [ -z "$tmp" ] || rm -rf "$tmp"; }
trap cleanup EXIT INT TERM
newtmp() { cleanup; tmp=$(mktemp -d "${TMPDIR:-/tmp}/mkdist.XXXXXX"); }
mb() { echo $(( $(stat -c %s "$1") >> 20 )); }

# game_disk NAME FILL: an ext4 disk OUT/NAME.qcow2 (NAME.img without
# qemu-img) whose root holds what the function FILL puts in the folder it
# is given.  qcow2 because it is compressed: the project folder takes
# files under 500 MB, and QEMU reads it as is.
game_disk() {
    name=$1
    newtmp
    mkdir "$tmp/disk"
    "$2" "$tmp/disk"
    size=$(find -L "$tmp/disk" -type f -printf '%s\n' | awk '{ s += $1 } END { printf "%d\n", s }')
    img=$tmp/$name.img
    m=$(( (size >> 20) * 9 / 8 + 64 ))
    mke2fs -q -t ext4 -L "$name" -d "$tmp/disk" "$img" "${m}M" >/dev/null
    rm -f "$out/$name.img" "$out/$name.qcow2"
    if command -v qemu-img >/dev/null 2>&1; then
        dst=$out/$name.qcow2
        qemu-img convert -c -O qcow2 "$img" "$dst"
    else
        dst=$out/$name.img
        mv "$img" "$dst"
    fi
    echo "mkdist: $(basename "$dst") $(mb "$dst") MB (파일 $(( size >> 20 )) MB)"
    cleanup
}

fill_quake() {
    q=$1/quake
    mkdir -p "$q/id1"
    cp "$quake_exe" "$q/"
    for src in "$quake_game"/id1/*; do
        [ -e "$src" ] || continue
        n=$(basename "$src")
        case $(printf '%s' "$n" | tr '[:upper:]' '[:lower:]') in
        *.pak) cp "$src" "$q/id1/" ;;
        maps) if [ -d "$src" ]; then cp -pR "$src" "$q/id1/maps"; fi ;;
        esac
    done
    cp "$here/dist/quake.sh" "$1/"
}

fill_q3() {
    q=$1/q3
    base=$q/baseoa
    mkdir -p "$base"
    cp "$q3_build/ioquake3.exe" "$q/"
    # the data, without what the test runs left behind
    for src in "$q3_game"/baseoa/* "$q3_game"/baseoa/.[!.]*; do
        [ -e "$src" ] || [ -L "$src" ] || continue
        n=$(basename "$src")
        case $n in
        screenshots | demos | qconsole.log | games.log | q3config.cfg | challenges.dat | *.dll) continue ;;
        default.cfg) ;;
        *.cfg) continue ;;
        esac
        cp -R "$src" "$base/"
    done
    for src in "$q3_build"/baseoa/*.dll; do
        if [ -e "$src" ]; then cp "$src" "$base/"; fi
    done
    cp "$here/dist/q3.sh" "$1/"
}

# ditto.qcow2 and ditto-usb.img.xz: the Ditto disk with an 8 GiB
# partition 2 (room for pkg install) holding X and GTK (mkrootfs
# --with-x), /ditto/x.sh and wl.sh, the GTK example
# /usr/local/bin/gtkhello and, given its tarball, Firefox.
linux_disk() {
    newtmp
    img=$tmp/linux.img
    if [ -n "$firefox" ]; then
        ff=$(cd "$(dirname "$firefox")" && pwd)/$(basename "$firefox")
        "$TOOLS/mkrootfs" "$img" 8192 --with-x "--firefox=$ff"
    else
        "$TOOLS/mkrootfs" "$img" 8192 --with-x
    fi
    dfs() { debugfs -w -R "$1" "$img" >/dev/null 2>&1; }
    dfs "mkdir /ditto"
    dfs "write $here/dist/x.sh /ditto/x.sh"
    dfs "write $here/dist/wl.sh /ditto/wl.sh"
    gtk=/usr/lib/x86_64-linux-gnu/libgtk-3.so.0
    if command -v gcc >/dev/null 2>&1 && [ -e "$gtk" ]; then
        gcc -O2 -o "$tmp/gtkhello" "$here/x11/gtkhello.c" "$gtk" /usr/lib/x86_64-linux-gnu/libgobject-2.0.so.0
        dfs "mkdir /usr/local" || true
        dfs "mkdir /usr/local/bin" || true
        dfs "write $tmp/gtkhello /usr/local/bin/gtkhello"
        dfs "sif /usr/local/bin/gtkhello mode 0100755"
    fi
    full=$tmp/ditto-full.img
    if [ "$efi" != "-" ]; then
        "$TOOLS/mkdisk" --mbr "$mbr" --loader "$loader" --kernel "$kernel" --initrd "$initrd" --timeout 3 \
            --data "$img" -o "$full" --efi "$efi"
    else
        "$TOOLS/mkdisk" --mbr "$mbr" --loader "$loader" --kernel "$kernel" --initrd "$initrd" --timeout 3 \
            --data "$img" -o "$full"
    fi
    rm -f "$img"
    # One Ditto disk now: the old separate pieces go.  A ditto.qcow2 that
    # was used holds the owner's root (everything installed and saved):
    # it is kept under another name, never deleted.
    if [ -f "$out/ditto.qcow2" ]; then
        kept=ditto-$(date +%Y%m%d-%H%M%S).qcow2
        mv "$out/ditto.qcow2" "$out/$kept"
        echo "mkdist: 쓰던 ditto.qcow2는 $kept로 남겨 두었습니다 (그 안의 파일과 깐 프로그램이 그대로 있습니다)"
    fi
    for old in linux.img linux.qcow2 ditto.img ditto-usb.img.xz; do rm -f "$out/$old"; done
    qemu-img convert -c -O qcow2 "$full" "$out/ditto.qcow2"
    echo "mkdist: ditto.qcow2 $(mb "$out/ditto.qcow2") MB"
    xz -T0 -6 -c "$full" > "$out/ditto-usb.img.xz"
    echo "mkdist: ditto-usb.img.xz $(mb "$out/ditto-usb.img.xz") MB"
    cleanup
}

mkdir -p "$out"
cp "$kernel" "$initrd" "$disk" "$out/"
cp "$here/dist/run.sh" "$out/"
[ -z "$update" ] || cp "$update" "$out/ditto-update.img"
chmod 755 "$out/run.sh"
# Windows wants CRLF
perl -pe 's/\r\n/\n/g; s/\n/\r\n/g' "$here/dist/run.bat" > "$out/run.bat"
cp "$root/docs/quickstart.md" "$out/시작하기.md"
[ -z "$quake_exe" ] || game_disk quake fill_quake
[ -z "$q3_build" ] || game_disk q3 fill_q3
[ -z "$linux" ] || linux_disk
rev=$(git -c safe.directory='*' -C "$root" log -1 --format='%h %s' 2>/dev/null || true)
printf 'Ditto, 커밋 %s\n만든 때 %s\n' "$rev" "$(date '+%Y-%m-%d %H:%M %Z')" > "$out/버전.txt"
echo "mkdist: $out 에 만듦"
