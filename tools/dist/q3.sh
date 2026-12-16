# Quake III 엔진(ioquake3) + OpenArena.  디스크를 붙인 곳에서:  sh /games/q3/q3.sh
# 메뉴 없이 바로 맵으로: sh /games/q3/q3.sh +map oasago2
cd "$(dirname "$0")/q3" && winrun ioquake3.exe +set fs_basepath . +set fs_homepath . +set com_basegame baseoa \
    +set com_standalone 1 +set vm_game 0 +set vm_cgame 0 +set vm_ui 0 +set s_useOpenAL 0 \
    +set sv_pure 0 +set r_fullscreen 0 +set r_mode -1 +set r_customwidth 640 +set r_customheight 480 "$@"
