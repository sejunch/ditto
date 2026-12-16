# GLQuake (LibreQuake 데이터).  dwin의 터미널에서:  sh /mnt/quake.sh
# 다른 맵: sh /mnt/quake.sh +map lq_e1m2     더 작은 창: -width 320 -height 240
cd /mnt/quake && winrun glquake.exe -window -width 640 -height 480 "$@"
