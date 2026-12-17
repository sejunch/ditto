# dsh.sh: what dsh, the Ditto shell, does beyond what lang.sh checks:
# Korean messages, builtins with help, read, printf, getopts, traps,
# local variables and the more unusual expansions.
# SPDX-License-Identifier: MIT
SUITE=dsh
. "${0%/*}/lib.sh"
DSH=${DSH:-/bin/dsh}

# ---- messages: Korean unless the locale says English ----
out=$(LANG= $DSH -c 'nosuchcmd' 2>&1); rc=$?
check notfound_ko "dsh: nosuchcmd: 명령을 찾을 수 없습니다" "$out"
check notfound_rc 127 "$rc"
out=$(LANG=en_US.UTF-8 $DSH -c 'nosuchcmd' 2>&1)
check notfound_en "dsh: nosuchcmd: command not found" "$out"
out=$(LANG= $DSH -c 'cd /no/such/dir' 2>&1)
check cd_error_ko "dsh: cd: /no/such/dir: 그런 파일이나 디렉터리가 없습니다" "$out"
out=$(LANG= $DSH -c 'echo "abc' 2>&1); rc=$?
check syntax_rc 2 "$rc"
check version_credit 1 "$($DSH --version | grep -c Ditto)"

# ---- help ----
check help_lists "$(help | grep -c '^  cd ')" 1
check help_one "사용법: shift [n]" "$(LANG= help shift | head -n 1)"
check help_korean_name "$(help read)" "$(도움말 read)"
check dash_help "$(help umask)" "$(umask --help)"
check echo_help_literal "--help" "$(echo --help)"
check type_builtin "cd: 셸 내장 명령입니다" "$(LANG= type cd)"
check command_v "echo" "$(command -v echo)"

# ---- printf, echo ----
check printf_fmt " 3.14|ab |ff|010" "$(printf '%5.2f|%-3s|%x|%03d' 3.14159 ab 255 10)"
check printf_reuse "a-b-c-" "$(printf '%s-' a b c)"
check printf_b "x
y" "$(printf '%b' 'x\ny')"
check printf_char "65" "$(printf '%d' "'A")"
check echo_e "a	b" "$(echo -e 'a\tb')"
check echo_n "ab" "$(echo -n a; echo b)"

# ---- read ----
check read_split "a|b c" "$(echo 'a b c' | { read x y; echo "$x|$y"; })"
check read_raw 'a\b' "$(echo 'a\b' | { read -r x; echo "$x"; })"
check read_escape 'ab' "$(echo 'a\b' | { read x; echo "$x"; })"
check read_ifs "1,2|3" "$(echo '1,2:3' | { IFS=: read p q; echo "$p|$q"; })"
check read_reply "  keep  " "$(echo '  keep  ' | { read; echo "$REPLY"; })"
check read_eof 1 "$(printf 'no newline' | { read x; echo $?; })"
lines=0
while read -r l; do lines=$((lines + 1)); done <<END
one
two
three
END
check read_loop 3 "$lines"

# ---- getopts ----
parse() {
    OPTIND=1
    res=
    while getopts ab:c opt; do
        case $opt in
        b) res="$res b=$OPTARG" ;;
        \?) res="$res bad" ;;
        *) res="$res $opt" ;;
        esac
    done
    shift $((OPTIND - 1))
    echo "$res | $*"
}
check getopts_basic " a b=x c | rest" "$(parse -a -b x -c rest)"
check getopts_group " a c b=y | z" "$(parse -acby z)"
check getopts_end " a | -c" "$(parse -a -- -c)"
check getopts_bad " bad | " "$(parse -q 2>/dev/null)"

# ---- functions and local ----
v=out
f() { local v=in; echo "$v"; }
check local_inner in "$(f)"
f >/dev/null
check local_outer out "$v"
fact() { if [ "$1" -le 1 ]; then echo 1; else echo $(($1 * $(fact $(($1 - 1))))); fi; }
check recursion 720 "$(fact 6)"
g() { return 7; }
g; check return_status 7 "$?"
h() { for i in 1 2 3; do [ $i = 2 ] && return $i; done; echo never; }
h; check return_in_loop 2 "$?"

# ---- traps ----
check trap_exit "hi
bye" "$( (trap 'echo bye' EXIT; echo hi) )"
check trap_usr1 "got
after" "$($DSH -c 'trap "echo got" USR1; kill -USR1 $$; echo after')"
check trap_ignore 0 "$($DSH -c 'trap "" TERM; kill -TERM $$; echo $?')"
check trap_list "trap -- 'echo x' INT" "$(trap 'echo x' INT; trap)"

# ---- options ----
( set -e; false; echo no ) >/dev/null; check errexit 1 "$?"
check errexit_if ok "$( set -e; if false; then :; fi; echo ok )"
check pipefail 1 "$( set -o pipefail; false | true; echo $? )"
check no_pipefail 0 "$( false | true; echo $? )"
check nounset 1 "$( $DSH -c 'set -u; echo $nope' 2>/dev/null; echo $? )"
cd /tmp
rm -f dsh_clobber
check noclobber 1 "$( (set -C; echo a > dsh_clobber; echo b > dsh_clobber; echo $?) 2>/dev/null )"
check clobber_force b "$( set -C; echo b >| dsh_clobber; cat dsh_clobber )"
rm -f dsh_clobber
check xtrace "+ echo hi" "$( (set -x; echo hi) 2>&1 >/dev/null )"

# ---- expansions ----
x=archive.tar.gz
check len 14 "${#x}"
check suffix archive.tar "${x%.*}"
check long_suffix archive "${x%%.*}"
check prefix tar.gz "${x#*.}"
check basename b.c "$(p=/a/b.c; echo ${p##*/})"
check replace arch1ve.tar.gz "${x/i/1}"
check replace_all a-b-c "$(y=a.b.c; echo ${y//./-})"
check replace_anchor Xb "$(y=ab; echo ${y/#a/X})"
check substring hiv "${x:3:3}"
check substring_neg gz "${x: -2}"
check default d "${unset_var:-d}"
check assign_default "set set" "${new_var:=set} $new_var"
check alt yes "${x:+yes}"
check arith_base 255 "$((16#ff))"
check arith_ternary 7 "$((3 > 2 ? 7 : 9))"
n=5; : $((n += 3)); check arith_assign_op 8 "$n"
check arith_incr "6 6" "$(m=5; echo $((++m)) $m)"
set -- "a b" c "" d
check args_count 4 "$#"
check args_quoted "[a b][c][][d]" "$(for i in "$@"; do printf '[%s]' "$i"; done)"
check args_star "a b-c--d" "$(IFS=-; echo "$*")"
check brace_group 2 "$({ echo a; echo b; } | wc -l | tr -d ' ')"
check case_fall "one two" "$(case 1 in 1) printf one;& 2) printf ' two';; 3) echo three;; esac)"
check case_in_subst yes "$(case abc in a*) echo yes;; *) echo no;; esac)"
check heredoc_tabs "x" "$(cat <<-END
	x
	END
)"
check heredoc_quoted '$HOME' "$(cat <<'END'
$HOME
END
)"
check tilde "/" "$(HOME=/; echo ~)"
check cmdsub_nested "a b" "$(echo $(echo a) $(echo $(echo b)))"
check umask_set 0027 "$(umask 027; umask)"
check pwd_logical /tmp "$(cd /tmp && pwd)"
check cd_dash "/" "$(cd /; cd /tmp; cd - )"
check shift_n "c" "$(set -- a b c; shift 2; echo $1)"
check eval_ok "3" "$(eval 'x=3'; echo $x)"
check source_args "s:1:q" "$(echo 'echo "s:$#:$1"' > /tmp/dsh_src; . /tmp/dsh_src q; rm -f /tmp/dsh_src)"
finish
