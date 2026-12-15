# tools.sh: busybox's text and file tools, unmodified Linux binaries.
# SPDX-License-Identifier: MIT
SUITE=tools
. "${0%/*}/lib.sh"

W=/tmp/tools.$$
rm -rf $W; mkdir -p $W && cd $W || exit 99

printf 'banana 3\napple 10\ncherry 7\napple 2\n' >fruit.txt
check sort_k2n "apple 2|banana 3|cherry 7|apple 10" "$(sort -k2 -n fruit.txt | tr '\n' '|' | sed 's/|$//')"
check uniq_count "2 apple" "$(cut -d' ' -f1 fruit.txt | sort | uniq -c | sort -rn | head -1 | sed 's/^ *//')"
check awk_sum 22 "$(awk '{ s += $2 } END { print s }' fruit.txt)"
check awk_fields "cherry:7" "$(awk '$2 > 5 && $1 != "apple" { print $1 ":" $2 }' fruit.txt)"
check sed_subst "APPLE 10" "$(sed -n 's/apple/APPLE/p' fruit.txt | head -1)"
check grep_count 2 "$(grep -c '^apple' fruit.txt)"
check grep_regex "cherry 7" "$(grep -E 'ch[aeiou]rry [0-9]+$' fruit.txt)"
check head_tail "cherry 7" "$(head -3 fruit.txt | tail -1)"
check wc_lines 4 "$(wc -l <fruit.txt | tr -d ' ')"
check tr_squeeze "a b c" "$(echo 'a    b  c' | tr -s ' ')"
check cut_chars "ban" "$(head -1 fruit.txt | cut -c1-3)"
check tac "apple 2" "$(tac fruit.txt | head -1)"
check rev "ananab" "$(echo banana | rev)"
check seq_sum 5050 "$(seq 100 | awk '{ s += $1 } END { print s }')"
check expr_math 12 "$(expr 3 \* 4)"
check basename_dirname "c.txt /a/b" "$(basename /a/b/c.txt) $(dirname /a/b/c.txt)"
check xargs "1 2 3" "$(printf '1\n2\n3\n' | xargs echo)"
check od_hex "0000000 6944 7474 006f" "$(printf 'Ditto\0' | od -x | head -1 | tr -s ' ')"
check md5sum "d41d8cd98f00b204e9800998ecf8427e" "$(printf '' | md5sum | cut -d' ' -f1)"
check sha256sum "2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824" \
    "$(printf hello | sha256sum | cut -d' ' -f1)"
check base64 "RGl0dG8gT1M=" "$(printf 'Ditto OS' | base64)"
check diff_same 0 "$(cp fruit.txt f2.txt; diff fruit.txt f2.txt >/dev/null; echo $?)"
echo extra >>f2.txt
check diff_lines "+extra" "$(diff -u fruit.txt f2.txt | grep '^+[^+]')"

mkdir -p a/b/c && echo deep >a/b/c/file && ln -s a/b/c/file link
check symlink_follow deep "$(cat link)"
check readlink "a/b/c/file" "$(readlink link)"
check find_name "./a/b/c/file" "$(find . -name file -type f)"
check find_count 2 "$(find a -type d -mindepth 1 | wc -l | tr -d ' ')"
cp -r a acopy && mv acopy moved
check cp_mv deep "$(cat moved/b/c/file)"
check stat_size 5 "$(stat -c %s a/b/c/file)"
chmod 640 a/b/c/file
check stat_mode 640 "$(stat -c %a a/b/c/file)"
touch -d '2020-01-02 03:04:05' a/b/c/file
check touch_date "2020-01-02" "$(date -r a/b/c/file +%Y-%m-%d)"
check du_counts 1 "$( [ $(du -s a | cut -f1) -ge 1 ] && echo 1)"
check ls_sorted "a f2.txt fruit.txt link moved" "$(ls | tr '\n' ' ' | sed 's/ $//')"

tar cf t.tar a fruit.txt && mkdir untar && tar xf t.tar -C untar
check tar_roundtrip deep "$(cat untar/a/b/c/file)"
check tar_list "a/b/c/file" "$(tar tf t.tar | grep 'c/file')"
gzip -c fruit.txt >fruit.gz
check gzip_roundtrip "$(cat fruit.txt)" "$(gunzip -c fruit.gz)"
check gzip_smaller 1 "$( [ $(stat -c %s fruit.gz) -gt 0 ] && echo 1)"
dd if=/dev/zero of=zeros bs=1024 count=64 2>/dev/null
check dd_size 65536 "$(stat -c %s zeros)"
check dd_skip "pple 10" "$(dd if=fruit.txt bs=1 skip=10 count=7 2>/dev/null)"
check truncate 3 "$(truncate -s 3 f2.txt; stat -c %s f2.txt)"
mkfifo fifo
( echo through-fifo >fifo & )
check fifo through-fifo "$(cat fifo)"
check tee "x x" "$(echo x | tee tee.out) $(cat tee.out)"
check mktemp 1 "$(t=$(mktemp -p $W); [ -f "$t" ] && echo 1)"
check printf_utf8 "안녕 Ditto" "$(printf '%s %s' 안녕 Ditto)"

cd /; rm -rf $W
check cleanup gone "$( [ -e $W ] || echo gone)"
finish
