# 우분투의 X 프로그램(Firefox, GTK 프로그램)을 Ditto 창에 띄웁니다.
# 우분투 디스크를 /linux에 붙이고, 창 시스템의 터미널에서:
#     sh /linux/ditto/x.sh firefox
#     sh /linux/ditto/x.sh display          (ImageMagick 그림 보기)
# 처음 한 번은 X 서버(우분투의 Xvfb)를 켜고 그 화면을 보여 줄 창(dxview)을 엽니다.
R=$(dirname "$0")/..
R=$(cd "$R" && pwd)
# Ubuntu's programs get an environment of their own, not Ditto's
ENV="PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin HOME=/root LANG=C.UTF-8 TERM=xterm"
[ -e "$R/dev/null" ] || mount --bind /dev "$R/dev"
# Names on the network: Ubuntu's programs ask the name servers Ditto got
# by DHCP (without the file, glibc asks 127.0.0.1, where nothing answers).
if [ -s /etc/resolv.conf ]; then
    rm -f "$R/etc/resolv.conf"
    cp /etc/resolv.conf "$R/etc/resolv.conf"
fi
[ -e "$R/proc/self" ] || mount -t proc proc "$R/proc"
if [ ! -e "$R/tmp/.ditto-tmpfs" ]; then
    mount -t tmpfs tmpfs "$R/tmp" && : > "$R/tmp/.ditto-tmpfs"
fi
if [ ! -e "$R/tmp/.X11-unix/X1" ]; then
    echo "X 서버를 켭니다..."
    # -nocursor: Xvfb would draw its own pointer into the picture, a second
    # one beside Ditto's
    chroot "$R" /usr/bin/env -i $ENV /usr/bin/Xvfb :1 -screen 0 1024x680x24 -fbdir /tmp -nolisten tcp -nocursor > "$R/tmp/Xvfb.log" 2>&1 &
    n=0
    # the socket comes first, the screen file once the screen is set up
    while { [ ! -e "$R/tmp/.X11-unix/X1" ] || [ ! -s "$R/tmp/Xvfb_screen0" ]; } && [ $n -lt 120 ]; do
        sleep 1
        n=$((n + 1))
    done
    sleep 2
    dxview -d "$R/tmp/.X11-unix/X1" "$R/tmp/Xvfb_screen0" &
fi
[ $# -gt 0 ] || exit 0
chroot "$R" /usr/bin/env -i $ENV DISPLAY=:1 MOZ_DISABLE_CONTENT_SANDBOX=1 \
    MOZ_DISABLE_GMP_SANDBOX=1 MOZ_DISABLE_RDD_SANDBOX=1 MOZ_DISABLE_SOCKET_PROCESS_SANDBOX=1 \
    "$@" > "$R/tmp/$(basename "$1").log" 2>&1 &
echo "$1 실행 중 (기록: $R/tmp/$(basename "$1").log)"
