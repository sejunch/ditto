#!/bin/sh
# lqbuild: the steps of LibreQuake's own build (its build.py and
# lq1/maps/compile_maps.py) in shell, for data.sh, which runs the maps
# several at once where compile_maps.py does one after another.
#
#     sh lqbuild.sh progs                     in the LibreQuake checkout
#     sh lqbuild.sh wads                      the same
#     sh lqbuild.sh map MAP_FILE LOG_DIR      in its lq1/maps
#     sh lqbuild.sh release NAME              in the checkout
#
# progs   progs.dat and qwprogs.dat with fteqcc;
# wads    the texture wads of texture-wads/ with qpakman;
# map     one map: qbsp, vis and light with the map's own flags (its file
#         under src/-buildconfigs-, else compile_maps.py's defaults); the
#         .bsp (and .lit) is written next to the .map, data.sh moves it;
# release one release of build_releases.json (the components of
#         build_components.json copied into releases/NAME, the pak files
#         made with qpakman).  Reads the JSON with jq.
#
# Needs fteqcc, qpakman, qbsp, vis, light and jq on PATH.
#
# SPDX-License-Identifier: MIT
set -eu

progs() {
    echo "Compiling progs.dat..."
    fteqcc qcsrc/progs.src -D__LIBREQUAKE__ -O3
    echo "Compiling qwprogs.dat..."
    fteqcc qcsrc/progs.src -D__LIBREQUAKE__ -D__QW__ -O3
}

# the list in texture-wads/compile_wads.py
WADS="lq_dev lq_dev_legacy lq_flesh lq_greek lq_health_ammo lq_legacy lq_liquidsky lq_mayan lq_medieval
lq_palette lq_metal lq_props lq_tech lq_terra lq_utility lq_wood lq_conc"

wads() {
    cd texture-wads
    for wad in $WADS; do
        echo "Compiling $wad.wad..."
        qpakman "$wad"/* -o "$wad.wad"
    done
}

# white space off both ends
trim() {
    printf '%s' "$1" | sed -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//'
}

# compile_maps.py's flags: the map's .conf (KEY="VALUE" lines) or the defaults
map_flags() {
    rel=${1#./}
    rel=${rel#src/}
    conf="src/-buildconfigs-/${rel%.map}.conf"
    BSP_FLAGS="" VIS_FLAGS="" LIG_FLAGS="-bounce -dirt"
    if [ -f "$conf" ]; then
        while IFS= read -r line || [ -n "$line" ]; do
            line=$(trim "$line")
            case $line in "" | "#"*) continue ;; esac
            key=$(trim "${line%%=*}")
            value=$(printf '%s' "${line#*=}" | sed -e 's/^"*//' -e 's/"*$//')
            value=$(trim "$value")
            case $key in
            LQ_BSP_FLAGS) BSP_FLAGS=$value ;;
            LQ_VIS_FLAGS) VIS_FLAGS=$value ;;
            LQ_LIG_FLAGS) LIG_FLAGS=$value ;;
            esac
        done < "$conf"
    else
        echo "No config file found at $conf. Using default values."
    fi
    BSP_FLAGS="$BSP_FLAGS -bspx"
}

map() {
    mapfile=$1 logdir=$2
    map_flags "$mapfile"
    where=$(dirname "$mapfile")
    name=$(basename "$mapfile" .map)
    log="$logdir/$name.log"
    : > "$log"
    run() {
        echo "\$ $*" >> "$log"
        (cd "$where" && "$@") >> "$log" 2>&1
    }
    # the flags are split at blanks, as compile_maps.py does
    # shellcheck disable=SC2086
    run qbsp $BSP_FLAGS "$name.map" || { echo "lqbuild: qbsp failed on $name" >&2; exit 1; }
    # A map that leaks has no portal file and vis gives up on it; it is
    # still playable, only drawn without visibility data (slower).
    case $VIS_FLAGS in
    *LQ_SKIP*) ;;
    *) run vis $VIS_FLAGS "$name.bsp" || echo "  MAP      $name: vis failed (the map leaks?), going on without it" ;;
    esac
    case $LIG_FLAGS in
    *LQ_SKIP*) ;;
    *) run light $LIG_FLAGS "$name.bsp" || { echo "lqbuild: light failed on $name" >&2; exit 1; } ;;
    esac
    echo "  MAP      $name"
}

# copy one file of a component: SRC to DST, or the component's stand-in
# when SRC is missing (none needed for a .lit: not every map has one)
build_file() {
    mkdir -p "$(dirname "$2")"
    if [ -f "$1" ]; then
        cp "$1" "$2"
    elif [ -n "$3" ]; then
        cp "$3" "$2"
    else
        case $2 in
        *.lit) ;;
        *) echo "!!! Error: Missing file with no substitute: $1" >&2; exit 1 ;;
        esac
    fi
}

component() {
    cbase=$(jq -r --arg c "$1" '.[$c].base_dir' build_components.json)
    sim=$(jq -r --arg c "$1" '.[$c].source_if_missing' build_components.json)
    [ -z "$sim" ] || sim="lq1/$sim"
    # one line per file: where it goes, its source and its name there
    jq -r --arg c "$1" '.[$c] | (["pak0", .files_pak0[]], ["pak1", .files_pak1[]], ["unpacked", .files_unpacked[]])
        | .[0] as $to | .[1:][] | (if type == "array" then . else [., .] end) | [$to, .[0], .[1]] | @tsv' \
        build_components.json |
    while IFS="	" read -r to src dst; do
        build_file "${cbase:+$cbase/}$src" "working/$to/$dst" "$sim"
    done
}

pak() {
    if [ -n "$(ls -A "working/$1")" ]; then
        echo "Creating $1.pak..."
        (cd "working/$1" && qpakman * -o "../$1.pak") > "working/$1.log" 2>&1 ||
            { echo "!!! Command failed:"; cat "working/$1.log"; exit 1; } >&2
        cp "working/$1.pak" "releases/$2/$3/$1.pak"
    fi
}

release() {
    echo "Building release $1..."
    rm -rf working
    mkdir -p working/pak0 working/pak1 working/unpacked releases
    rm -rf "releases/$1"
    base=$(jq -r --arg r "$1" '.[$r].base_dir' build_releases.json)
    for c in $(jq -r --arg r "$1" '.[$r].components[]' build_releases.json); do
        echo "Building component $c..."
        component "$c"
    done
    mkdir -p "releases/$1"
    if [ -n "$base" ]; then
        cp -R working/unpacked "releases/$1/$base"
    else
        cp -R working/unpacked/. "releases/$1/"
    fi
    pak pak0 "$1" "$base"
    pak pak1 "$1" "$base"
}

case ${1:-} in
progs) progs ;;
wads) wads ;;
map) map "${2:?map file}" "${3:?log dir}" ;;
release) release "${2:?release name}" ;;
*) echo "usage: lqbuild.sh progs|wads|map MAP_FILE LOG_DIR|release NAME" >&2; exit 2 ;;
esac
