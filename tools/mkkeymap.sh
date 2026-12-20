#!/bin/sh
# mkkeymap.sh: the XKB keymap dwl gives Wayland programs (rootfs/etc/dwl-keymap.xkb).
# A US layout on evdev key codes, compiled with xkbcomp from xkeyboard-config
# (MIT/X11 licence), so that programs need no keymap files of their own.
#     sh tools/mkkeymap.sh > rootfs/etc/dwl-keymap.xkb
# SPDX-License-Identifier: MIT
set -e
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cat > "$tmp/src.xkb" <<'X'
xkb_keymap {
    xkb_keycodes { include "evdev+aliases(qwerty)" };
    xkb_types    { include "complete" };
    xkb_compat   { include "complete" };
    xkb_symbols  { include "pc+us+inet(evdev)" };
};
X
xkbcomp -w 0 -I/usr/share/X11/xkb -xkb "$tmp/src.xkb" "$tmp/out.xkb"
echo "// US keymap for Wayland programs on Ditto: tools/mkkeymap.sh, from xkeyboard-config (MIT/X11)"
cat "$tmp/out.xkb"
