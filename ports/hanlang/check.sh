#!/bin/sh
# Runs hanlang's own test suite (tests/run.sh) with the compiler that
# ports/hanlang/build.sh made, linking with das, dld and musl.
#
#     sh ports/hanlang/check.sh OUT_DIR HOST_TOOLS_DIR
#
# A few results differ from a glibc machine for known reasons (listed in
# ports/hanlang/known-differences, one pattern per line, with why); those
# are reported but not counted.  Anything else fails the check.
set -u
OUT=$(cd "${1:?output dir}" && pwd)
TOOLS=$(cd "${2:?host tools dir}" && pwd)
HERE=$(cd "$(dirname "$0")" && pwd)
log="$OUT/check.log"
(cd "$OUT/work" && HANC_LINK="$TOOLS/ditto-link" DITTO_LIBC="${MUSL:-/usr/lib/x86_64-linux-musl}" \
    bash tests/run.sh) > "$log" 2>&1
grep '^  실패: ' "$log" | sed 's/^  실패: //' > "$OUT/check.failures"
total=$(grep -c . "$OUT/check.failures")
unknown=0
while IFS= read -r f; do
    known=no
    while IFS= read -r line; do
        case $line in ''|'#'*) continue ;; esac
        pat=${line%%	*}
        case $f in *"$pat"*) known=yes; break ;; esac
    done < "$HERE/known-differences"
    if [ $known = yes ]; then echo "  (알려진 차이) $f"
    else echo "  실패: $f"; unknown=$((unknown + 1)); fi
done < "$OUT/check.failures"
tail -1 "$log"
if [ $unknown -ne 0 ]; then
    echo "한랭 시험: 알려지지 않은 실패 $unknown 개 (기록: $log)"
    exit 1
fi
echo "한랭 시험: 통과 (알려진 차이 $total 개, 기록: $log)"
