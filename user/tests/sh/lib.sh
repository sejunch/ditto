# lib.sh: tiny helpers for the shell test scripts (sourced, not run).
#
#   check NAME EXPECTED ACTUAL     compare two strings
#   check_rc NAME EXPECTED CMD...  run CMD, compare its exit status
#   finish                         print the tally, exit with the failures
#
# SPDX-License-Identifier: MIT
SUITE=${SUITE:-sh}
fails=0
checks=0
check() {
    checks=$((checks + 1))
    if [ "$2" = "$3" ]; then
        echo "    ok   $SUITE.$1"
    else
        echo "    FAIL $SUITE.$1"
        echo "         expected: [$2]"
        echo "         got:      [$3]"
        fails=$((fails + 1))
    fi
}
check_rc() {
    name=$1 want=$2
    shift 2
    "$@" >/dev/null 2>&1
    check "$name" "$want" "$?"
}
finish() {
    echo "    $SUITE: $checks checks, $fails failed"
    exit $fails
}
