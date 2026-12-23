# /etc/rc for check-settings (tools/settingstest.c): /etc and /root on the
# disk /dev/sda, which outlives the machine, the way they are when Ditto's
# root is on its disk.  The first boot copies /etc there; every boot binds
# it over /etc and /root and then runs Ditto's own /etc/rc from it.
if mount /dev/sda /keep 2>/dev/null; then
    if [ ! -e /keep/etc/rc ]; then
        cp -r /etc /keep/etc
        cp /lib/ditto/rc.real /keep/etc/rc
        mkdir -p /keep/root
    fi
    mount --bind /keep/etc /etc
    mount --bind /keep/root /root
    echo "settings-rc: /etc와 /root는 /dev/sda에 있습니다"
else
    echo "settings-rc: /dev/sda를 붙이지 못했습니다"
fi
. /etc/rc
