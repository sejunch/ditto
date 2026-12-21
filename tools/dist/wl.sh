# 리눅스 Wayland 프로그램(Firefox, GTK 프로그램)을 X 서버 없이 Ditto 창에 띄웁니다.
# 보통은 firefox 명령이 부릅니다. 직접 쓸 때는 창 시스템의 터미널에서:
#     sh $(sh /lib/ditto/linux-disk)/ditto/wl.sh 프로그램
# 처음 한 번은 Wayland 합성기(dwl)를 켭니다. 프로그램의 창 하나가 Ditto 창 하나가 됩니다.
R=$(dirname "$0")/..
R=$(cd "$R" && pwd)
ENV="PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin HOME=/root LANG=C.UTF-8 TERM=xterm"
[ -e "$R/dev/null" ] || mount --bind /dev "$R/dev"
[ -e "$R/proc/self" ] || mount -t proc proc "$R/proc"
if [ ! -e "$R/tmp/.ditto-tmpfs" ]; then
    mount -t tmpfs tmpfs "$R/tmp" && : > "$R/tmp/.ditto-tmpfs"
fi
# Names on the network: the name servers Ditto got by DHCP.
if [ -s /etc/resolv.conf ]; then
    rm -f "$R/etc/resolv.conf"
    cp /etc/resolv.conf "$R/etc/resolv.conf"
fi
if [ ! -S "$R/tmp/wayland-0" ]; then
    echo "Wayland 합성기를 켭니다..."
    dwl "$R/tmp/wayland-0" > "$R/tmp/dwl.log" 2>&1 &
    n=0
    while [ ! -S "$R/tmp/wayland-0" ] && [ $n -lt 50 ]; do
        sleep 0.2
        n=$((n + 1))
    done
fi
[ $# -gt 0 ] || exit 0
chroot "$R" /usr/bin/env -i $ENV WAYLAND_DISPLAY=/tmp/wayland-0 XDG_RUNTIME_DIR=/tmp \
    GDK_BACKEND=wayland MOZ_ENABLE_WAYLAND=1 MOZ_DISABLE_CONTENT_SANDBOX=1 \
    MOZ_DISABLE_GMP_SANDBOX=1 MOZ_DISABLE_RDD_SANDBOX=1 MOZ_DISABLE_SOCKET_PROCESS_SANDBOX=1 \
    "$@" > "$R/tmp/$(basename "$1").log" 2>&1 &
echo "$1 실행 중 (기록: $R/tmp/$(basename "$1").log)"
