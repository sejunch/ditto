#!/bin/sh
# Builds ioquake3 (the maintained Quake III Arena engine) and OpenArena's
# game code as 64-bit Windows programs for Ditto's winrun.
#
#     sh ports/ioq3/build.sh OUT_DIR [IOQ3_SOURCE [GAMECODE_SOURCE]]
#
# IOQ3_SOURCE is an ioquake3 checkout and GAMECODE_SOURCE an OpenArena
# gamecode checkout; without them the script clones both from GitHub at
# the commits below.  Run `make build/user/w64/winrun build/host/mkimports`
# in the Ditto tree first: the import libraries are made from winrun's
# export table.
#
# Needs git, patch, clang, lld-link, llvm-nm and llvm-dlltool.
# Results, in OUT_DIR:
#   ioquake3.exe                the engine, with the OpenGL 1 renderer built in
#   baseoa/qagamex86_64.dll     the server game  } OpenArena's rules, bots,
#   baseoa/cgamex86_64.dll      the client game  } HUD and menus, as native
#   baseoa/uix86_64.dll         the menus        } modules (vm_* 0)
#
# Steps:
#   1. compile the engine files in files.txt, the JPEG and zlib copies that
#      ioquake3 carries, sdl_ditto.c (the SDL 2 functions ioquake3 calls,
#      over Win32) and the SDK's crt0.c, with clang for
#      x86_64-pc-windows-msvc against ports/sdk's headers;
#   2. make import libraries for the names they use (tools/mkimports.c) and
#      link ioquake3.exe;
#   3. apply oa-gamecode-ditto.patch (64-bit Windows in q_platform.h, a
#      pointer-sized syscall in the menus) and build the three game modules
#      as DLLs that export dllEntry and vmMain.
#
# The game modules are built natively because the QVM tool chain (q3lcc,
# q3asm) is not part of this build.
#
# The script and sdl_ditto.c are MIT; ioquake3, OpenArena's game code and
# the patch are GPL version 2 or later.
set -eu
IOQ3_REPO=${IOQ3_REPO:-https://github.com/ioquake/ioq3.git}
IOQ3_COMMIT=2d3151f65e23f5959020ba030d68db546b6729f5
GAMECODE_REPO=${GAMECODE_REPO:-https://github.com/OpenArena/gamecode.git}
GAMECODE_COMMIT=5478aad23b12857d265103f6aa2f5258c78799c8

HERE=$(cd "$(dirname "$0")" && pwd)
DITTO=$(cd "$HERE/../.." && pwd)
OUT=$(mkdir -p "${1:?output dir}" && cd "$1" && pwd)
EXPORTS="$DITTO/build/user/w64/exports.inc"
MKIMPORTS="$DITTO/build/host/mkimports"
[ -f "$EXPORTS" ] || { echo "build.sh: $EXPORTS is missing: run make build/user/w64/winrun first" >&2; exit 1; }
[ -x "$MKIMPORTS" ] || { echo "build.sh: $MKIMPORTS is missing: run make build/host/mkimports first" >&2; exit 1; }

fetch() {   # dir repo commit
    if [ ! -d "$1/.git" ]; then
        echo "  GIT      $2"
        git clone -q "$2" "$1"
    fi
    git -C "$1" -c advice.detachedHead=false checkout -q "$3"
}

if [ $# -ge 2 ]; then Q=$(cd "$2" && pwd); else fetch "$OUT/ioq3" "$IOQ3_REPO" "$IOQ3_COMMIT"; Q="$OUT/ioq3"; fi
if [ $# -ge 3 ]; then GSRC=$(cd "$3" && pwd); else fetch "$OUT/gamecode" "$GAMECODE_REPO" "$GAMECODE_COMMIT"; GSRC="$OUT/gamecode"; fi
Q="$Q/code"

BASE="--target=x86_64-pc-windows-msvc -O2 -fno-stack-protector -mno-stack-arg-probe \
 -fno-ms-compatibility -fms-extensions -fcommon -w -I$DITTO/ports/sdk/include"

# ---- the engine ----
rm -rf "$OUT/obj" "$OUT/lib"
mkdir -p "$OUT/obj"
CFLAGS="$BASE -DBOTLIB -DUSE_INTERNAL_JPEG -DNO_GZIP -DNO_VM_COMPILED -DSDL_DISABLE_ANALYZE_MACROS \
 -DPRODUCT_VERSION=\"ditto\" -I$Q/thirdparty/SDL2-2.32.8/include -I$Q/thirdparty/jpeg-9f -I$Q/thirdparty/zlib-1.3.1"
SRCS=""
for f in $(cat "$HERE/files.txt"); do SRCS="$SRCS $Q/$f"; done
SRCS="$SRCS $(ls "$Q"/thirdparty/jpeg-9f/j*.c "$Q"/thirdparty/zlib-1.3.1/*.c) $HERE/sdl_ditto.c $DITTO/ports/sdk/lib/crt0.c"
echo "  CC       $(echo $SRCS | wc -w) engine files"
n=0
pids=""
for f in $SRCS; do
    o=$(echo "$f" | sed "s|^$Q/||; s|^$DITTO/ports/||; s|/|_|g; s|\.c$|.obj|")
    clang $CFLAGS -c "$f" -o "$OUT/obj/$o" &
    pids="$pids $!"
    n=$((n + 1))
    if [ $((n % 16)) = 0 ]; then for p in $pids; do wait $p; done; pids=""; fi
done
for p in $pids; do wait $p; done
"$MKIMPORTS" "$EXPORTS" "$OUT/obj" "$OUT/lib"
echo "  LINK     ioquake3.exe"
lld-link /nologo /entry:WinMainCRTStartup /subsystem:windows /nodefaultlib \
    /map:"$OUT/ioquake3.map" /out:"$OUT/ioquake3.exe" "$OUT"/obj/*.obj "$OUT"/lib/*.lib

# ---- OpenArena's game modules ----
echo "  PATCH    oa-gamecode-ditto.patch"
rm -rf "$OUT/gsrc" "$OUT/gobj"
mkdir -p "$OUT/gsrc" "$OUT/baseoa"
cp -R "$GSRC/code" "$GSRC/ui" "$OUT/gsrc/"
(cd "$OUT/gsrc" && patch -s -p1 < "$HERE/oa-gamecode-ditto.patch")
G="$OUT/gsrc/code"
GAME="g_main ai_chat ai_cmd ai_dmnet ai_dmq3 ai_main ai_team ai_vcmd bg_alloc bg_misc bg_pmove bg_slidemove
 bg_lib g_active g_admin g_arenas g_bot g_client g_cmds g_cmds_ext g_combat g_elimination g_fileops g_items
 g_killspree g_misc g_missile g_mover g_playerstore g_possession g_session g_spawn g_svcmds g_svcmds_ext
 g_target g_team g_trigger g_unlagged g_utils g_vote g_weapon g_syscalls"
CGAME="cg_main cg_challenges cg_consolecmds cg_draw cg_drawtools cg_effects cg_ents cg_event cg_info
 cg_localents cg_marks cg_players cg_playerstate cg_predict cg_scoreboard cg_servercmds cg_snapshot
 cg_unlagged cg_view cg_weapons cg_syscalls"
UI="ui_main ui_addbots ui_atoms ui_cdkey ui_challenges ui_cinematics ui_confirm ui_connect ui_controls2
 ui_credits ui_demo2 ui_display ui_firstconnect ui_gameinfo ui_ingame ui_loadconfig ui_menu ui_mfield
 ui_mods ui_network ui_password ui_playermodel ui_players ui_playersettings ui_preferences ui_qmenu
 ui_removebots ui_saveconfig ui_serverinfo ui_servers2 ui_setup ui_sound ui_sparena ui_specifyserver
 ui_splevel ui_sppostgame ui_spskill ui_startserver ui_team ui_teamorders ui_video ui_votemenu
 ui_votemenu_fraglimit ui_votemenu_timelimit ui_votemenu_gametype ui_votemenu_kick ui_votemenu_map
 ui_votemenu_custom"
echo 'int _fltused = 0x9875;' > "$OUT/gsrc/fltused.c"
module() {  # name define dir:file...
    name=$1 def=$2
    shift 2
    mkdir -p "$OUT/gobj/$name"
    pids=""
    for df in "$@" qcommon:q_math qcommon:q_shared; do
        d=${df%%:*} f=${df#*:}
        case $d in qcommon) dd="" ;; *) dd=$def ;; esac
        clang $BASE $dd -c "$G/$d/$f.c" -o "$OUT/gobj/$name/$f.obj" &
        pids="$pids $!"
    done
    clang $BASE -c "$OUT/gsrc/fltused.c" -o "$OUT/gobj/$name/zz_fltused.obj"
    for p in $pids; do wait $p; done
    "$MKIMPORTS" "$EXPORTS" "$OUT/gobj/$name" "$OUT/gobj/lib_$name"
    lld-link /nologo /dll /noentry /nodefaultlib /export:dllEntry /export:vmMain \
        /out:"$OUT/baseoa/${name}x86_64.dll" "$OUT/gobj/$name"/*.obj "$OUT/gobj/lib_$name"/*.lib
    echo "  LINK     baseoa/${name}x86_64.dll"
}
echo "  CC       game modules"
module qagame -DQAGAME $(for f in $GAME; do echo game:$f; done)
module cgame -DCGAME $(for f in $CGAME; do echo cgame:$f; done) game:bg_misc game:bg_pmove game:bg_slidemove game:bg_lib
module ui -DUI $(for f in $UI; do echo q3_ui:$f; done) game:bg_misc game:bg_lib ui:ui_syscalls
ls -l "$OUT/ioquake3.exe" "$OUT"/baseoa/*.dll
