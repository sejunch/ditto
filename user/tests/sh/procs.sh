# procs.sh: processes, jobs and signals from the shell, and the system
# tools that read /proc.
# SPDX-License-Identifier: MIT
SUITE=procs
. "${0%/*}/lib.sh"

sleep 0.2 & p=$!
check bg_pid_set 1 "$( [ "$p" -gt 1 ] && echo 1)"
wait $p; check wait_status 0 $?
(exit 9) & wait $!; check wait_exit_code 9 $?
sleep 5 & p=$!
kill $p; wait $p; check killed_status 143 $?
sleep 5 & p=$!
kill -9 $p; wait $p; check sigkill_status 137 $?

start=$(date +%s)
sleep 1 & sleep 1 & sleep 1 &
wait
el=$(( $(date +%s) - start ))
check parallel_sleeps 1 "$( [ $el -le 2 ] && echo 1)"

timeout 1 sleep 5; check timeout_kills 143 $?
timeout 2 true; check timeout_passes 0 $?

check pipe_children "3" "$(echo a b c | tr ' ' '\n' | wc -l | tr -d ' ')"
sh -c 'echo $PPID' >/tmp/ppid.$$
check child_ppid "$$" "$(cat /tmp/ppid.$$)"; rm -f /tmp/ppid.$$
check self_ps 1 "$(ps -o pid,comm | grep -q " ps$\| ps " && echo 1)"
check ps_has_init 1 "$(ps | awk '$1 == 1' | grep -c .)"
sh -c 'exec sleep 3' & p=$!
sleep 0.2
check pidof_finds 1 "$(pidof sleep | tr ' ' '\n' | grep -c "^$p\$")"
kill $p; wait $p 2>/dev/null
check kill_l "TERM" "$(kill -l 15)"
check trap_child "caught" "$(sh -c 'trap "echo caught; exit 0" TERM; kill -TERM $$; sleep 1')"
check xargs_parallel "1 2 3 4" "$(seq 4 | xargs -P 4 -n 1 sh -c 'sleep 0.$1; echo $1' x | sort | tr '\n' ' ' | sed 's/ $//')"
check setsid_new_session 1 "$(setsid sh -c 'ps -o pid,sid | awk -v p=$$ "\$1 == p && \$2 == p"' | grep -c .)"
check env_passing "v=42" "$(V=42 sh -c 'echo v=$V')"
check exec_replaces "replaced" "$(sh -c 'exec echo replaced; echo not')"

check uname_s Linux_or_Ditto "$(case $(uname -s) in Linux|Ditto) echo Linux_or_Ditto;; *) uname -s;; esac)"
check hostname_set 1 "$( [ -n "$(hostname)" ] && echo 1)"
check id_root "uid=0(root)" "$(id | cut -d' ' -f1 | sed 's/(.*)/(root)/')"
check free_mem 1 "$(free | awk '/^Mem:/ { print ($2 > 0) }')"
check uptime_runs 1 "$(uptime | grep -c 'load average')"
check proc_self 1 "$( [ -r /proc/self/status ] && grep -c '^Pid:' /proc/self/status)"
check cpuinfo 1 "$( [ $(grep -c '^processor' /proc/cpuinfo) -ge 1 ] && echo 1)"
check meminfo 1 "$(grep -c '^MemTotal:' /proc/meminfo)"
check nproc 1 "$( [ $(nproc) -ge 1 ] && echo 1)"
check df_runs 1 "$(df / >/dev/null 2>&1; echo $(( $? == 0 )))"
check top_batch 1 "$(top -b -n 1 | grep -c '^Mem:')"
check date_epoch 1 "$( [ $(date +%s) -gt 1700000000 ] && echo 1)"

finish
