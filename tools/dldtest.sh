#!/bin/sh
# dld against GNU ld: build each test program in user/tc/tests/dld with
# musl-gcc several ways, link it once with GNU ld and once with dld, run
# both and compare what they print and their exit status.
#
#     sh tools/dldtest.sh build/host/dld
set -u
DLD=$(readlink -f "${1:?usage: dldtest.sh DLD}")
CC=${CC:-musl-gcc}
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
mkdir "$T/bin"
ln -s "$DLD" "$T/bin/ld"

n=0
bad=0
for src in user/tc/tests/dld/*.c; do
    name=$(basename "$src" .c)
    for mode in "-O0" "-O2" "-O2 -fno-pie -no-pie" "-O2 -fcommon" "-Os -g" "-O2 -fPIE -ffunction-sections"; do
        n=$((n + 1))
        flags="-static -std=gnu11 -D_GNU_SOURCE -pthread $mode"
        # shellcheck disable=SC2086
        if ! $CC $flags "$src" -o "$T/ref" -lm 2>"$T/err"; then
            echo "  기준 빌드 실패: $name ($mode)"; cat "$T/err"; bad=$((bad + 1)); continue
        fi
        # shellcheck disable=SC2086
        if ! $CC -B"$T/bin/" $flags "$src" -o "$T/new" -lm 2>"$T/err"; then
            echo "  다름: $name ($mode): dld 가 링크하지 못함"; cat "$T/err"; bad=$((bad + 1)); continue
        fi
        if ! readelf -S "$T/new" | grep -q '\.got'; then
            echo "  다름: $name ($mode): dld 로 링크되지 않음"; bad=$((bad + 1)); continue
        fi
        (cd "$T" && ./ref > ref.out 2>&1; echo "exit $?" >> ref.out)
        (cd "$T" && ./new > new.out 2>&1; echo "exit $?" >> new.out)
        if ! cmp -s "$T/ref.out" "$T/new.out"; then
            echo "  다름: $name ($mode)"
            diff "$T/ref.out" "$T/new.out" | head -10
            bad=$((bad + 1))
        elif [ "${V:-0}" = 1 ]; then
            echo "  같음: $name ($mode)"
        fi
    done
done
echo "dld: 프로그램 ${n}개 중 $((n - bad))개가 GNU ld 로 링크한 것과 똑같이 동작"
[ "$bad" = 0 ]
