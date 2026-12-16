#!/bin/sh
# Puts OpenArena's game data next to an ioquake3 build from build.sh.
#
#     sh ports/ioq3/data.sh OUT_DIR
#
# OpenArena (openarena.ws) is a free game made for the Quake III engine:
# maps, models, textures, sounds and music under the GPL and free content
# licences (see its COPYING and CREDITS).  The script takes them from a
# mirror of OpenArena's own Subversion repository on GitHub, at the
# commit below, fetching only the data directories (about 1.2 GB; the
# artists' source files such as .psd and .blend are left out), and links
# them into OUT_DIR/baseoa next to the game modules.
#
# Run the game with:
#     winrun ioquake3.exe +set com_basegame baseoa +set com_standalone 1 \
#         +set vm_game 0 +set vm_cgame 0 +set vm_ui 0 +set s_useOpenAL 0
#
# MIT licence, like the rest of Ditto's port scripts.
set -eu
OA_REPO=${OA_REPO:-https://github.com/jacobo-mc/openarena.git}
OA_COMMIT=5e0a080bee9b8854ae3ec814b333a512a84a57a8
DIRS="botfiles env gfx icons levelshots maps menu models music scripts sound sprites textures video demos"

OUT=$(mkdir -p "${1:?output dir}" && cd "$1" && pwd)
SRC="$OUT/openarena"
if [ ! -d "$SRC/.git" ]; then
    echo "  GIT      $OA_REPO (data directories only)"
    git clone -q --filter=blob:none --no-checkout "$OA_REPO" "$SRC"
    git -C "$SRC" sparse-checkout init --no-cone
    {
        for d in $DIRS; do echo "/$d/"; done
        printf '/default.cfg\n/COPYING\n/CREDITS\n/README\n!*.psd\n!*.xcf\n!*.blend\n!*.svg\n!*.ase\n'
    } | git -C "$SRC" sparse-checkout set --no-cone --stdin
fi
git -C "$SRC" -c advice.detachedHead=false checkout -q "$OA_COMMIT"
mkdir -p "$OUT/baseoa"
for d in $DIRS default.cfg; do
    rm -rf "$OUT/baseoa/$d"
    # hard links where the file system allows them, copies where not
    cp -al "$SRC/$d" "$OUT/baseoa/" 2>/dev/null || cp -R "$SRC/$d" "$OUT/baseoa/"
done
echo "  DATA     $(du -sh "$OUT/baseoa" | cut -f1) in $OUT/baseoa"
