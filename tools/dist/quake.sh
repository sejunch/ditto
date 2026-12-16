# GLQuake (LibreQuake 데이터).  디스크를 붙인 곳에서:  sh /games/quake/quake.sh
# 다른 맵: sh /games/quake/quake.sh +map lq_e1m2     더 작은 창: -width 320 -height 240
cd "$(dirname "$0")/quake" && winrun glquake.exe -window -width 640 -height 480 "$@"
