# cmd.sh: Ditto's own commands (ditto-cmd), run with only them on PATH.
# SPDX-License-Identifier: MIT
SUITE=cmd
. "${0%/*}/lib.sh"

W=/tmp/cmd.$$
rm -rf $W; mkdir -p $W && cd $W || exit 99
nl='
'
# join lines with a separator (no sed here: Ditto's own commands only)
joined() {
    _sep=$1 _r= _f=
    while IFS= read -r _l; do
        if [ -n "$_f" ]; then _r="$_r$_sep$_l"; else _r=$_l; _f=1; fi
    done
    echo "$_r"
}
trim() { set -- $(cat); echo "$*"; }

# ---- files ----
mkdir -p a/b/c
check mkdir_p_exists 0 "$(mkdir -p a/b/c; echo $?)"
check_rc mkdir_exists_fails 1 mkdir a
echo deep >a/b/c/file
printf 'banana 3\napple 10\ncherry 7\napple 2\n' >fruit.txt
check ls_plain "a${nl}fruit.txt" "$(ls)"
check ls_all ".${nl}..${nl}a${nl}fruit.txt" "$(ls -a)"
check ls_dir_itself "a" "$(ls -d a)"
check ls_classify "a/${nl}fruit.txt" "$(ls -F)"
check ls_long_mode "-rw-r--r--" "$(chmod 644 fruit.txt; ls -l fruit.txt | cut -d' ' -f1)"
check ls_long_size 35 "$(ls -l fruit.txt | tr -s ' ' | cut -d' ' -f5)"
check ls_recursive "a:${nl}b${nl}${nl}a/b:${nl}c${nl}${nl}a/b/c:${nl}file" "$(ls -R a)"
check ls_missing 2 "$(ls nothing-here 2>/dev/null; echo $?)"
check ls_korean_error "ls: nothing-here: 그런 파일이나 디렉터리가 없습니다" "$(ls nothing-here 2>&1)"
check ls_english_error "ls: nothing-here: No such file or directory" "$(LANG=en_US.UTF-8 ls nothing-here 2>&1)"
touch -d '2020-01-01 00:00:00' old; touch -d '2024-01-01 00:00:00' new
check ls_by_time "new${nl}old" "$(ls -t old new)"
check ls_reverse "old${nl}new" "$(ls -r old new)"

check cat_files "deep${nl}deep" "$(cat a/b/c/file a/b/c/file)"
check cat_stdin "hi" "$(echo hi | cat)"
check cat_dash "x${nl}deep" "$(echo x | cat - a/b/c/file)"
check cat_number "     1	deep" "$(cat -n a/b/c/file)"
check cat_ends 'deep$' "$(cat -E a/b/c/file)"
check cat_squeeze "a${nl}${nl}b" "$(printf 'a\n\n\n\nb\n' | cat -s)"

cp fruit.txt copy.txt
check cp_file "$(cat fruit.txt)" "$(cat copy.txt)"
check cp_into_dir deep "$(cp a/b/c/file a/b; cat a/b/file)"
check_rc cp_dir_needs_r 1 cp a a2
cp -r a a2
check cp_r deep "$(cat a2/b/c/file)"
chmod 600 copy.txt
cp -p copy.txt keep.txt
check cp_p_mode 600 "$(stat -c %a keep.txt)"
check cp_n_keeps "$(cat fruit.txt)" "$(echo new >n.txt; cp -n n.txt copy.txt; cat copy.txt)"
check_rc cp_same_file 1 cp fruit.txt fruit.txt

mv a2 moved
check mv_dir deep "$(cat moved/b/c/file)"
check mv_gone 1 "$([ -e a2 ] || echo 1)"
mv keep.txt moved/
check mv_into_dir 600 "$(stat -c %a moved/keep.txt)"
check mv_rename hello "$(echo hello >r1; mv r1 r2; cat r2)"

check rm_file 1 "$(rm r2; [ -e r2 ] || echo 1)"
check_rc rm_dir_needs_r 1 rm moved
rm -r moved
check rm_r 1 "$([ -e moved ] || echo 1)"
check_rc rm_f_missing 0 rm -f nothing-here
check_rc rm_dot_refused 1 rm -r .
check rmdir_empty 1 "$(mkdir e; rmdir e; [ -e e ] || echo 1)"
check_rc rmdir_not_empty 1 rmdir a
check rmdir_p 1 "$(mkdir -p p1/p2/p3; rmdir -p p1/p2/p3; [ -e p1 ] || echo 1)"

ln -s a/b/c/file sym
ln fruit.txt hard
check ln_s deep "$(cat sym)"
check readlink a/b/c/file "$(readlink sym)"
check readlink_f "$W/a/b/c/file" "$(readlink -f sym)"
check realpath "$W/a/b/c/file" "$(realpath sym)"
check ln_hard_links 2 "$(stat -c %h fruit.txt)"
check ln_f deep "$(ln -sf a/b/c/file fruit.link; ln -sf a/b/c/file fruit.link; cat fruit.link)"

check touch_creates 0 "$(touch t1; stat -c %s t1)"
check touch_date 1577836800 "$(TZ=UTC0 touch -d '2020-01-01 00:00:00' t1; stat -c %Y t1)"
check touch_ref "$(stat -c %Y t1)" "$(touch -r t1 t2; stat -c %Y t2)"
check_rc touch_c_no_create 1 test -e "$(touch -c t3; echo t3)"

chmod 640 t1
check chmod_octal 640 "$(stat -c %a t1)"
chmod u+x,g-r t1
check chmod_symbolic 700 "$(stat -c %a t1)"
chmod a=r t1
check chmod_equals 444 "$(stat -c %a t1)"
chmod go+w t1
check chmod_go 466 "$(stat -c %a t1)"
chmod -R 755 a
check chmod_R 755 "$(stat -c %a a/b/c/file)"

check stat_format "fruit.txt 35 regular file" "$(LANG=en_US.UTF-8 stat -c '%n %s %F' fruit.txt)"
check stat_korean_type "디렉터리" "$(stat -c %F a)"
check basename "c.txt" "$(basename /x/y/c.txt)"
check basename_suffix "c" "$(basename /x/y/c.txt .txt)"
check basename_slash "y" "$(basename /x/y/)"
check dirname "/x/y" "$(dirname /x/y/c.txt)"
check dirname_bare "." "$(dirname c.txt)"
check dirname_root "/" "$(dirname /c)"
check du_s 1 "$([ "$(du -s a | cut -f1)" -ge 1 ] && echo 1)"
check du_name "a" "$(du -s a | cut -f2)"

check find_name "a/b/c/file${nl}a/b/file" "$(find a -name file -type f | sort)"
check find_type_d "a${nl}a/b${nl}a/b/c" "$(find a -type d | sort)"
check find_maxdepth "a${nl}a/b" "$(find a -maxdepth 1 | sort)"
check find_not "a/b/c/file${nl}a/b/file" "$(find a ! -type d | sort)"
check find_or "a/b/c${nl}a/b/c/file${nl}a/b/file" "$(find a -name c -o -name file -type f | sort)"
check find_exec "deep${nl}deep" "$(find a -type f -exec cat {} \;)"
check find_size 1 "$(find . -maxdepth 1 -name fruit.txt -size +10c | wc -l | tr -d ' ')"
check find_empty "./e2" "$(mkdir e2; find . -maxdepth 1 -empty -type d)"
find . -name e2 -delete
check find_delete 1 "$([ -e e2 ] || echo 1)"

# ---- text ----
check head_n "banana 3${nl}apple 10" "$(head -n 2 fruit.txt)"
check head_dash_num "banana 3" "$(head -1 fruit.txt)"
check head_negative "banana 3" "$(head -n -3 fruit.txt)"
check head_c "bana" "$(head -c 4 fruit.txt)"
check head_two_files "==> fruit.txt <==${nl}banana 3${nl}${nl}==> a/b/c/file <==${nl}deep" "$(head -n 1 fruit.txt a/b/c/file)"
check tail_n "apple 2" "$(tail -n 1 fruit.txt)"
check tail_plus "cherry 7${nl}apple 2" "$(tail -n +3 fruit.txt)"
check tail_c "2" "$(tail -c 2 fruit.txt)"
check tail_dash_num "cherry 7${nl}apple 2" "$(tail -2 fruit.txt)"
: > follow.txt
tail -f follow.txt > follow.out & p=$!
sleep 0.2; echo appended >> follow.txt; sleep 0.6
kill $p; wait $p 2>/dev/null
check tail_follow "appended" "$(cat follow.out)"
check wc_all "4 8 35 fruit.txt" "$(wc fruit.txt | trim)"
check wc_l 4 "$(wc -l <fruit.txt)"
check wc_m_hangul 6 "$(echo 안녕하세요 | wc -m)"
check wc_c_hangul 16 "$(echo 안녕하세요 | wc -c)"
check wc_L 10 "$(echo 안녕하세요 | wc -L)"
check wc_total "합계" "$(wc -l fruit.txt fruit.txt | tail -1 | tr -s ' ' | cut -d' ' -f3)"

check sort_plain "apple 10|apple 2|banana 3|cherry 7" "$(sort fruit.txt | joined '|')"
check sort_k2n "apple 2|banana 3|cherry 7|apple 10" "$(sort -k2 -n fruit.txt | joined '|')"
check sort_rn "10 7 3 2" "$(cut -d' ' -f2 fruit.txt | sort -rn | joined ' ')"
check sort_u "apple banana cherry" "$(cut -d' ' -f1 fruit.txt | sort -u | joined ' ')"
check sort_hangul "가 나 다 하" "$(printf '하\n다\n가\n나\n' | sort | joined ' ')"
check sort_t "b,1 a,2" "$(printf 'a,2\nb,1\n' | sort -t, -k2 | joined ' ')"
check sort_f "a B c" "$(printf 'c\nB\na\n' | sort -f | joined ' ')"
check sort_h "512 2K 1M" "$(printf '1M\n2K\n512\n' | sort -h | joined ' ')"
check_rc sort_c_sorted 0 sort -c a/b/c/file
check sort_o "apple 10" "$(sort -o sorted fruit.txt; head -1 sorted)"
check uniq_c "2 apple" "$(cut -d' ' -f1 fruit.txt | sort | uniq -c | sort -rn | head -1 | trim)"
check uniq_d "apple" "$(cut -d' ' -f1 fruit.txt | sort | uniq -d)"
check uniq_u "banana cherry" "$(cut -d' ' -f1 fruit.txt | sort | uniq -u | joined ' ')"
check uniq_i "A" "$(printf 'A\na\n' | uniq -i)"

check grep_plain "apple 10${nl}apple 2" "$(grep apple fruit.txt)"
check grep_count 2 "$(grep -c '^apple' fruit.txt)"
check grep_v "banana 3${nl}cherry 7" "$(grep -v apple fruit.txt)"
check grep_i "apple 10" "$(echo 'APPLE 10' | grep -i apple | tr A-Z a-z)"
check grep_n "3:cherry 7" "$(grep -n cherry fruit.txt)"
check grep_E "cherry 7" "$(grep -E 'ch[aeiou]rry [0-9]+$' fruit.txt)"
check grep_F "a.b" "$(printf 'a.b\naxb\n' | grep -F a.b)"
check grep_w "the cat" "$(printf 'the cat\nconcatenate\n' | grep -w cat)"
check grep_x "cat" "$(printf 'cat\ncats\n' | grep -x cat)"
check grep_o "10${nl}7${nl}2" "$(grep -oE '[0-9]{2,}|7|2$' fruit.txt | grep -v 3)"
check grep_l "fruit.txt" "$(grep -l cherry fruit.txt a/b/c/file)"
check grep_r "a/b/c/file:deep" "$(grep -r deep a | grep 'c/file')"
check grep_H "fruit.txt:cherry 7" "$(grep -H cherry fruit.txt)"
check_rc grep_q_found 0 grep -q cherry fruit.txt
check_rc grep_q_missing 1 grep -q durian fruit.txt
check_rc grep_bad_file 2 grep x nothing-here
check grep_e_multi "banana 3${nl}cherry 7" "$(grep -e banana -e cherry fruit.txt)"
check grep_hangul "가나다" "$(printf '가나다\nabc\n' | grep 나)"
check grep_m "apple 10" "$(grep -m 1 apple fruit.txt)"

check tr_upper "HELLO" "$(echo hello | tr a-z A-Z)"
check tr_class "HELLO" "$(echo hello | tr '[:lower:]' '[:upper:]')"
check tr_delete "hll" "$(echo hello | tr -d eo)"
check tr_squeeze "a b c" "$(echo 'a    b  c' | tr -s ' ')"
check tr_complement "123" "$(echo 'a1b2c3' | tr -cd 0-9)"
check tr_newline "a b c" "$(printf 'a\nb\nc' | tr '\n' ' ')"
check cut_f "3${nl}10${nl}7${nl}2" "$(cut -d' ' -f2 fruit.txt)"
check cut_f_range "a,b" "$(echo a,b,c | cut -d, -f-2)"
check cut_c "ban" "$(head -1 fruit.txt | cut -c1-3)"
check cut_c_hangul "안녕" "$(echo 안녕하세요 | cut -c1-2)"
check cut_b "abc" "$(echo abcdef | cut -b1-3)"
check cut_s "a:b" "$(printf 'a:b\nnone\n' | cut -d: -f1- -s)"
check tee_both "x${nl}x" "$(echo x | tee t.out; cat t.out)"
check tee_append "x${nl}y" "$(echo y | tee -a t.out >/dev/null; cat t.out)"
check seq_1 "1 2 3" "$(seq 3 | joined ' ')"
check seq_step "2 4 6" "$(seq 2 2 6 | joined ' ')"
check seq_down "3 2 1" "$(seq 3 -1 1 | joined ' ')"
check seq_w "08 09 10" "$(seq -w 8 10 | joined ' ')"
check seq_s "1,2,3" "$(seq -s, 3)"
check seq_float "0.5 1.0 1.5" "$(seq 0.5 0.5 1.5 | joined ' ')"
check seq_sum 5050 "$(s=0; for i in $(seq 100); do s=$((s + i)); done; echo $s)"
check yes_head "y${nl}y${nl}y" "$(yes | head -3)"
check yes_word "네${nl}네" "$(yes 네 | head -2)"
check rev "ananab" "$(echo banana | rev)"
check rev_hangul "요세하녕안" "$(echo 안녕하세요 | rev)"
check more_pipe "$(cat fruit.txt)" "$(more fruit.txt)"

# ---- system ----
check uname_s "Linux" "$(uname)"
check uname_v_names_ditto 1 "$(uname -v | grep -c Ditto)"
check uname_a "Linux ditto-test" "$(hostname ditto-test; uname -a | cut -d' ' -f1,2)"
# the test an install script makes (Claude Code's install.sh, rustup's)
check uname_as_installers_see_it "linux-x64" "$(case "$(uname -s)" in Linux) os=linux ;; *) os=unsupported ;; esac; case "$(uname -m)" in x86_64 | amd64) arch=x64 ;; *) arch=other ;; esac; echo $os-$arch)"
check uname_o "Ditto" "$(uname -o)"
check uname_m "x86_64" "$(uname -m)"
check hostname_set ditto-test "$(hostname ditto-test; hostname)"
check date_epoch "1970-01-01" "$(date -u -d @0 +%Y-%m-%d)"
check date_korean "1970년 1월 1일 (목) 오전 12:00:00 UTC" "$(date -u -d @0)"
check date_english "Thu Jan  1 00:00:00 UTC 1970" "$(LANG=en_US.UTF-8 date -u -d @0)"
check date_weekday "목요일" "$(date -u -d @0 +%A)"
check date_iso "2020-01-02" "$(date -u -d '2020-01-02 03:04:05' -I)"
check date_ref "2020" "$(date -r old +%Y)"
check sleep_short 0 "$(sleep 0.1; echo $?)"
check_rc sleep_bad 1 sleep soon
check env_list "DITTO_X=1" "$(DITTO_X=1 env | grep '^DITTO_X=')"
check env_run "hello" "$(env GREETING=hello printenv GREETING)"
check env_i "" "$(env -i printenv PATH)"
check printenv_missing 1 "$(printenv NO_SUCH_VAR_HERE; echo $?)"
check id_u 0 "$(id -u)"
check id_un root "$(id -un)"
check whoami root "$(whoami)"
check which "$(command -v ls)" "$(which ls)"
check_rc which_missing 1 which no-such-command
check nproc 1 "$([ "$(nproc)" -ge 1 ] && echo 1)"
# hwinfo: the processor, memory and PCI devices, each with a line of its own
hw=$(hwinfo)
check hwinfo_cpu 1 "$(echo "$hw" | grep -c '^CPU ')"
check hwinfo_memory 1 "$(echo "$hw" | grep -c '^메모리 ')"
check hwinfo_pci_heading 1 "$(echo "$hw" | grep -c '^PCI 장치')"
check hwinfo_has_devices 1 "$([ "$(echo "$hw" | grep -c '^  [0-9a-f][0-9a-f]:')" -ge 1 ] && echo 1)"
check hwinfo_cpu_only 0 "$(hwinfo -c | grep -c 'PCI')"
check_rc hwinfo_bad_option 2 hwinfo -x
check true_rc 0 "$(/bin/true; echo $?)"
check false_rc 1 "$(/bin/false; echo $?)"
check tty_not "터미널이 아닙니다" "$(tty </dev/null)"
check kill_l_9 "KILL" "$(kill -l 9)"
check kill_l_name 15 "$(kill -l TERM)"
sleep 10 & p=$!
/bin/kill -s TERM $p
wait $p
check kill_term 143 "$?"
sleep 10 & p=$!
/bin/kill -9 $p
wait $p
check kill_9 137 "$?"
check ps_self 1 "$(ps -e | grep -c ' ps$')"
check ps_header "PID" "$(LANG=en_US.UTF-8 ps | head -1 | tr -s ' ' | cut -d' ' -f2)"
check ps_init "1" "$(ps -ef | tr -s ' ' | cut -d' ' -f2 | grep -x 1)"
check free_rows 3 "$(free | wc -l | tr -d ' ')"
check free_mem "메모리:" "$(free | head -2 | tail -1 | cut -d' ' -f1)"
check uptime_p "켜진" "$(uptime -p | cut -d' ' -f1)"
check df_root "/" "$(df / | tail -1 | tr -s ' ' | cut -d' ' -f6)"
check mount_list 1 "$(mount | grep -c ' → /proc ')"
mkdir -p mnt
mount -t tmpfs tmpfs mnt
echo inside >mnt/f
check mount_tmpfs inside "$(cat mnt/f)"
check mount_shows 1 "$(mount | grep -c "→ $W/mnt ")"
check umount_busy "umount: ../mnt: 사용 중이라 뗄 수 없습니다 (그 안의 파일이나 디렉터리를 쓰는 프로그램이 있습니다)" \
    "$(cd mnt && umount ../mnt 2>&1)"
umount mnt
check umount_gone 1 "$([ -e mnt/f ] || echo 1)"
check_rc umount_not_mounted 1 umount mnt
check dmesg_has_ditto 1 "$([ "$(dmesg | grep -c Ditto)" -ge 1 ] && echo 1)"
# ---- sed ----
printf 'alpha 1\nbeta 2\n# note\ngamma 3\n\ndelta 4\n' >s.txt
check sed_subst_g "Alphà" "$(echo alpha | sed 's/a/A/g; s/A$/à/')"
check sed_nth "abcaBc" "$(echo abcabc | sed 's/b/B/2')"
check sed_empty_match "XaXcX" "$(echo abc | sed 's/b*/X/g')"
check sed_print_range "beta 2${nl}# note${nl}gamma 3" "$(sed -n '/beta/,/gamma/p' s.txt)"
check sed_plus "beta 2${nl}# note" "$(sed -n '2,+1p' s.txt)"
check sed_step "alpha 1${nl}# note" "$(sed -n '1~2p' s.txt)"
check sed_delete "alpha 1${nl}beta 2${nl}gamma 3${nl}delta 4" "$(sed '/^#/d; /^$/d' s.txt)"
check sed_last "delta 4" "$(sed -n '$p' s.txt)"
check sed_not "# note" "$(sed -n '/[0-9]/!p' s.txt)"
check sed_ere "1:alpha" "$(sed -nE '1s/([a-z]+) ([0-9])/\2:\1/p' s.txt)"
check sed_bre_group "[a]lpha 1" "$(sed -n '1s/^\(.\)/[\1]/p' s.txt)"
check sed_amp "<alpha> 1" "$(sed -n '1s/[a-z]*/<&>/p' s.txt)"
check sed_icase "X 1" "$(sed -n '1s/ALPHA/X/Ip' s.txt)"
check sed_join_loop "a,b,c" "$(printf 'a\nb\nc\n' | sed ':x;N;$!bx;s/\n/,/g')"
check sed_reverse "c${nl}b${nl}a" "$(printf 'a\nb\nc\n' | sed '1!G;h;$!d')"
check sed_nd "a${nl}b c${nl}d" "$(printf 'a\nb\nc\nd\n' | sed '2{N;s/\n/ /}')"
check sed_y "HELLO" "$(echo hello | sed 'y/ehlo/EHLO/')"
check sed_append "a${nl}new${nl}b" "$(printf 'a\nb\n' | sed '1a new')"
check sed_insert "new${nl}a" "$(echo a | sed 'i\
new')"
check sed_change "a${nl}C" "$(printf 'a\nb\nc\n' | sed '2,3c C')"
check sed_line_number "3" "$(sed -n '/note/=' s.txt)"
check sed_quit "alpha 1${nl}beta 2" "$(sed 2q s.txt)"
check_rc sed_quit_code 5 sed q5 s.txt
check sed_t "x!" "$(echo x | sed 's/x/x/;t done;s/$/?/;:done;s/$/!/')"
check sed_l 'a\tb$' "$(printf 'a\tb\n' | sed -n l)"
check sed_newline_repl "a${nl}b" "$(echo a-b | sed 's/-/\n/')"
check sed_hangul "한국어" "$(echo 한글어 | sed 's/글/국/')"
printf 's/beta/BETA/\n/^#/d\n' >s.sed
check sed_script_file "BETA 2" "$(sed -f s.sed s.txt | grep BETA)"
check sed_two_e "1 b" "$(echo a b | sed -e 's/a/1/' -e 's/c/3/')"
cp s.txt e.txt; chmod 640 e.txt
sed -i.bak 's/alpha/ALPHA/' e.txt
check sed_in_place "ALPHA 1" "$(head -1 e.txt)"
check sed_in_place_backup "alpha 1" "$(head -1 e.txt.bak)"
check sed_in_place_mode 640 "$(stat -c %a e.txt)"
sed -n '/a/w w.txt' s.txt
check sed_w_file "alpha 1${nl}beta 2${nl}gamma 3${nl}delta 4" "$(cat w.txt)"
check sed_error_korean "sed: 스크립트 6번째 글자: 끝나지 않은 명령입니다" "$(sed 's/a/b' s.txt 2>&1)"
check_rc sed_error_rc 1 sed 's/a/b' s.txt
check sed_bad_label "sed: 이름표를 찾을 수 없습니다: nope" "$(sed 'bnope' s.txt 2>&1)"
# ---- echo printf test [ pwd xargs (the programs, not the builtins) ----
B=${BINDIR:-/bin}
check ext_echo "a b" "$($B/echo a b)"
check ext_echo_e "a${nl}b" "$($B/echo -e 'a\nb')"
check ext_echo_help "--help" "$($B/echo --help)"
check ext_printf "x=005" "$($B/printf 'x=%03d' 5)"
check ext_printf_repeat "a1b2" "$($B/printf '%s%d' a 1 b 2)"
check_rc ext_test_dir 0 $B/test -d .
check_rc ext_test_false 1 $B/test 3 -lt 2
check_rc ext_bracket 0 $B/[ abc = abc ]
check_rc ext_bracket_missing 2 $B/[ abc = abc
check_rc ext_test_help 0 $B/test --help
check ext_test_same_as_builtin "$(test 1 -gt x 2>&1 | cut -d: -f3-)" "$($B/test 1 -gt x 2>&1 | cut -d: -f2-)"
check ext_pwd "$(pwd -P)" "$($B/pwd)"
check xargs_default "a b c" "$(printf 'a\nb c\n' | xargs)"
check xargs_n "a b${nl}c" "$(echo a b c | xargs -n 2 echo)"
check xargs_quotes "x y|z|" "$(echo "'x y' z" | xargs printf '%s|')"
check xargs_I "<p>${nl}<q r>" "$(printf 'p\nq r\n' | xargs -I{} echo '<{}>')"
check xargs_0 "p q r" "$(printf 'p\0q r\0' | xargs -0 echo)"
check xargs_r "" "$(true | xargs -r echo ran)"
check xargs_empty_runs "ran" "$(true | xargs echo ran)"
check xargs_L "a b c${nl}d" "$(printf 'a b\nc\nd\n' | xargs -L 2 echo)"
check_rc xargs_fail 123 sh -c 'echo a | xargs false'
check_rc xargs_missing 127 sh -c 'echo a | xargs no-such-command 2>/dev/null'
check xargs_find "2" "$(find . -name 's.*' -type f | sort | xargs wc -l | grep -c 's\.')"
check find_exec_test "./a" "$(find . -maxdepth 1 -exec test -d {} \; -name a -print)"
check help_korean "사용법: wc [-lwcmL] [파일...]" "$(wc --help | head -1)"
check help_english "usage: wc [-lwcmL] [파일...]" "$(LANG=en_US.UTF-8 wc --help | head -1)"
check help_dohum "사용법: rev [파일...]" "$(rev --도움말 | head -1)"
check bad_option "ls: 알 수 없는 옵션입니다: -Z" "$(ls -Z 2>&1 | head -1)"
check list_has_grep 1 "$(ditto-cmd --list | grep -c '^  grep ')"

cd /
rm -rf $W
finish
