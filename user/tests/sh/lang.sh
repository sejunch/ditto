# lang.sh: the shell language itself (busybox ash, run unmodified).
# SPDX-License-Identifier: MIT
SUITE=lang
. "${0%/*}/lib.sh"

check arithmetic "42 7 1" "$((6 * 7)) $((15 / 2)) $((7 % 2 == 1))"
x=5; x=$((x << 2 | 1))
check arith_assign 21 "$x"

f() { echo "f:$#:$1:$2"; return 3; }
out=$(f "a b" c); rc=$?
check function_args "f:2:a b:c" "$out"
check function_status 3 "$rc"

for w in one two three; do last=$w; done
check for_loop three "$last"
i=0; while [ $i -lt 10 ]; do i=$((i + 1)); [ $i -eq 7 ] && break; done
check while_break 7 "$i"
n=0; until [ $n -ge 3 ]; do n=$((n + 1)); done
check until_loop 3 "$n"

case "hello.tar.gz" in
    *.zip) kind=zip ;;
    *.tar.*) kind=tarball ;;
    *) kind=other ;;
esac
check case_pattern tarball "$kind"

s="/usr/local/lib/libdeck.so.1"
check param_strip_suffix "/usr/local/lib/libdeck.so" "${s%.*}"
check param_strip_prefix "libdeck.so.1" "${s##*/}"
check param_length 27 "${#s}"
unset nothing
check param_default fallback "${nothing:-fallback}"
check param_replace "/usr/local/lib/libDECK.so.1" "${s/deck/DECK}"

check command_subst "3" "$(echo a b c | wc -w | tr -d ' ')"
check nested_subst "x-y" "$(echo "$(echo x)-$(echo y)")"

v=outer
( v=inner; exit 4 ); rc=$?
check subshell_isolated outer "$v"
check subshell_status 4 "$rc"
{ v=group; }
check brace_group group "$v"

cat > /tmp/heredoc.out <<END
line $((1 + 1))
literal \$HOME
END
check heredoc "line 2
literal \$HOME" "$(cat /tmp/heredoc.out)"
check heredoc_quoted 'no $expansion' "$(cat <<'END'
no $expansion
END
)"

echo out >/tmp/r.txt; echo more >>/tmp/r.txt
check redirect_append "out
more" "$(cat /tmp/r.txt)"
check redirect_stderr "err" "$( (echo err 1>&2) 2>&1)"
exec 3>/tmp/fd3.txt; echo via3 >&3; exec 3>&-
check redirect_fd3 via3 "$(cat /tmp/fd3.txt)"
check stdin_redirect 2 "$(wc -l </tmp/r.txt | tr -d ' ')"

check pipeline "C B A" "$(printf 'a\nb\nc\n' | sort -r | tr a-z A-Z | tr '\n' ' ' | sed 's/ $//')"
false | true; check pipeline_status 0 $?
true && r=and || r=or; check and_list and "$r"
false && r=and || r=or; check or_list or "$r"
! false; check negate 0 $?

set -- p q r
check positional "3 q" "$# $2"
shift; check shift "q r" "$*"
IFS=:; set -- $(echo "a:b:c"); IFS=' 	
'
check ifs_split "3" "$#"

check glob "$(echo ${0%/*}/lang.s?)" "${0%/*}/lang.sh"
check_rc test_file 0 test -f "${0%/*}/lib.sh"
check_rc test_dir 0 [ -d /proc ]
check_rc test_string 1 [ -z "nonempty" ]
check_rc test_numbers 0 [ 10 -gt 9 ]

trap 'trapped=yes' USR1
kill -USR1 $$
check trap_signal yes "$trapped"
check trap_exit "bye" "$(sh -c 'trap "echo bye" EXIT; exit 0')"

check eval "7" "$(a=3; b=4; eval 'echo $((a + b))')"
check printf_format "00042|  hi|3.14" "$(printf '%05d|%4s|%.2f' 42 hi 3.14159)"
check read_builtin "k=v" "$(echo 'k v' | { read a b; echo "$a=$b"; })"
check local_vars "1 0" "$(g() { local z=1; echo -n "$z "; }; z=0; g; echo $z)"
check exit_status_127 127 "$(nosuchcommand_xyz 2>/dev/null; echo $?)"

finish
