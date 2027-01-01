#!/bin/bash
# linux-check.sh: Ubuntu's own programs, unmodified, run on Ditto (tools/linuxtest.c).
# SPDX-License-Identifier: MIT
export LANG=C.UTF-8 PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin HOME=/root
pass=0; fail=0
t() { local name="$1"; shift; local out; out=$("$@" 2>&1); local rc=$?
  if [ $rc -eq 0 ]; then pass=$((pass+1)); echo "ok   $name: $(echo "$out" | tail -n1 | cut -c1-70)";
  else fail=$((fail+1)); echo "FAIL $name (rc=$rc): $(echo "$out" | tail -n3 | tr '\n' '|' | cut -c1-200)"; fi; }
cd /tmp
t "bash" bash -c 'echo ${BASH_VERSION}; a=(1 2 3); echo ${#a[@]}'
t "os-release" grep PRETTY_NAME /etc/os-release
t "uname" uname -a
t "id" id
t "ls" ls -la /usr/bin/python3
t "ps" ps -eo pid,comm
t "free" free -m
t "coreutils" sh -c 'seq 1 1000 | sort -rn | head -3 | tr "\n" " "; echo; printf "%s\n" b a c | sort | uniq | wc -l'
t "sha256sum" sh -c 'echo hello | sha256sum'
t "grep/sed/awk" sh -c 'printf "a 1\nb 2\nc 3\n" | grep -v b | sed s/a/A/ | awk "{s+=\$2} END {print s}"'
t "find" sh -c 'find /usr/lib/python3.12 -name "*.py" | wc -l'
t "tar+gzip" sh -c 'mkdir -p d && seq 1 5000 > d/f && tar czf d.tgz d && rm -r d && tar xzf d.tgz && wc -l d/f'
t "xz" sh -c 'seq 1 20000 | xz -9 | xz -d | tail -1'
t "bzip2" sh -c 'seq 1 20000 | bzip2 | bunzip2 | tail -1'
t "diff" sh -c 'seq 1 5 > a; seq 1 6 > b; diff a b; true'
t "file" file /bin/bash
t "bc" sh -c 'echo "scale=30; 4*a(1)" | bc -l'
t "jq" sh -c 'echo "{\"a\":[1,2,3]}" | jq ".a | add"'
t "python3" python3 -c 'import sys,json,hashlib,re,zlib,datetime; print(sys.version.split()[0], json.dumps({"k":[1,2]}), hashlib.sha256(b"x").hexdigest()[:8])'
t "python3 sqlite3" python3 -c 'import sqlite3; c=sqlite3.connect(":memory:"); c.execute("create table t(x)"); c.executemany("insert into t values(?)",[(i,) for i in range(100)]); print(c.execute("select sum(x) from t").fetchone()[0])'
t "python3 subprocess" python3 -c 'import subprocess; print(subprocess.run(["echo","from child"],capture_output=True,text=True).stdout.strip())'
t "python3 threads" python3 -c 'import threading; r=[]; ts=[threading.Thread(target=lambda i=i: r.append(i*i)) for i in range(8)]; [t.start() for t in ts]; [t.join() for t in ts]; print(sum(r))'
t "python3 files" python3 -c 'import os,tempfile,shutil; d=tempfile.mkdtemp(); open(d+"/f","w").write("x"*100000); print(os.path.getsize(d+"/f")); shutil.rmtree(d)'
t "python3 socket" python3 -c 'import socket; a,b=socket.socketpair(); a.send(b"ping"); print(b.recv(4))'
t "python3 multiprocessing" python3 -c 'import multiprocessing as m; print(m.Pool(2).map(abs,[-1,-2,-3]))'
t "python3 asyncio" python3 -c 'import asyncio; print(asyncio.run(asyncio.sleep(0.01, result="async ok")))'
t "perl" perl -e 'use strict; use POSIX qw(floor); my %h=(a=>1,b=>2); print join(",", map {"$_=$h{$_}"} sort keys %h), " ", floor(3.7), "\n"'
t "perl regex" sh -c 'echo "2026-12-16" | perl -ne "print \"\$3/\$2/\$1\n\" if /(\d+)-(\d+)-(\d+)/"'
t "git" sh -c 'rm -rf repo && git init -q repo && cd repo && git config user.email t@example.invalid && git config user.name T && echo hi > f && git add f && git commit -qm first && echo more >> f && git commit -qam second && git log --oneline | wc -l && git diff HEAD~1 --stat | tail -1'
t "make" sh -c 'mkdir -p mk && cd mk && printf "all: out\nout: in\n\tcp in out\n" > Makefile && echo x > in && make -s && make -s && cat out'
t "gcc" sh -c 'printf "#include <stdio.h>\n#include <math.h>\nint main(void){printf(\"%%.3f\\\\n\", sqrt(2.0)); return 0;}\n" > h.c && gcc -O2 -o h h.c -lm && ./h'
t "gcc threads" sh -c 'printf "#include <pthread.h>\n#include <stdio.h>\nstatic int n; static pthread_mutex_t m=PTHREAD_MUTEX_INITIALIZER;\nvoid*f(void*a){for(int i=0;i<100000;i++){pthread_mutex_lock(&m);n++;pthread_mutex_unlock(&m);}return 0;}\nint main(void){pthread_t t[4];for(int i=0;i<4;i++)pthread_create(&t[i],0,f,0);for(int i=0;i<4;i++)pthread_join(t[i],0);printf(\"%%d\\\\n\",n);}\n" > p.c && gcc -O2 -pthread -o p p.c && ./p'
t "vim (ex mode)" sh -c 'printf "apple\nbanana\n" > v.txt && vim -es -u NONE -c "%s/a/A/g" -c wq v.txt && cat v.txt | tr "\n" " "'
t "nano version" nano --version
t "vim (ex mode) again" sh -c 'vim -es -u NONE -c "normal Gyyp" -c wq v.txt && wc -l < v.txt'
t "less (not a terminal)" sh -c 'seq 1 3 | less | tail -1'
t "top" sh -c 'top -bn1 | head -3 | tail -1'
t "df/mount" sh -c 'df -h / | tail -1; grep -c . /proc/mounts'
t "python3 tcp" python3 -c '
import socket, threading
s = socket.socket(); s.bind(("127.0.0.1", 0)); s.listen(1); port = s.getsockname()[1]
def serve():
    c, _ = s.accept(); c.sendall(c.recv(100).upper()); c.close()
threading.Thread(target=serve).start()
c = socket.create_connection(("127.0.0.1", port)); c.sendall(b"over tcp"); print(c.recv(100).decode())'
t "python3 http" python3 -c '
import http.server, threading, urllib.request
srv = http.server.HTTPServer(("127.0.0.1", 0), http.server.SimpleHTTPRequestHandler)
threading.Thread(target=srv.serve_forever, daemon=True).start()
print(urllib.request.urlopen("http://127.0.0.1:%d/" % srv.server_port).status)'
t "python3 ssl/ctypes/decimal" python3 -c 'import ssl, ctypes, decimal, curses, hashlib; print(ssl.OPENSSL_VERSION.split()[1], ctypes.CDLL(None).getpid() > 0, decimal.Decimal(1)/7, hashlib.sha3_256(b"").hexdigest()[:6])'
t "python3 compileall" sh -c 'python3 -m compileall -q /usr/lib/python3.12/json && echo compiled'
t "perl JSON::PP" perl -MJSON::PP -e 'print JSON::PP->new->canonical->encode({b=>[1,2],a=>"x"}), "\n"'
t "System V shm" python3 -c '
import ctypes, os
c = ctypes.CDLL(None, use_errno=True)
c.shmat.restype = ctypes.c_void_p; c.shmat.argtypes = [ctypes.c_int, ctypes.c_void_p, ctypes.c_int]
c.shmdt.argtypes = [ctypes.c_void_p]
i = c.shmget(0, 100000, 0o1600); assert i >= 0, ctypes.get_errno()
a = c.shmat(i, None, 0); ctypes.memset(a, 0, 16)
st = (ctypes.c_ubyte * 112)(); c.shmctl(i, 2, st)
nat = lambda: int.from_bytes(bytes(st[88:96]), "little")
n1 = nat()
if os.fork() == 0:
    b = c.shmat(i, None, 0); ctypes.memmove(b, b"from child", 10); os._exit(0)
os.wait()
c.shmctl(i, 0, None)
b = c.shmat(i, None, 0)
c.shmctl(i, 2, st)
print(ctypes.string_at(b, 10).decode(), n1, nat(), c.shmdt(a), c.shmdt(b), c.shmget(0x5eed, 4096, 0) < 0)'
# GNU tail -F follows a file by inotify (on the file and its directory) and
# finds it again after it is renamed away and made anew.
t "tail -F (inotify)" sh -c 'rm -f tf tf.old out; : > tf
(sleep 1; echo one >> tf; sleep 1; mv tf tf.old; echo two > tf; sleep 2) & w=$!
tail -n0 -F --pid=$w tf > out 2>/dev/null & tp=$!
sleep 0.5; ino=$(ls -l /proc/$tp/fd | grep -c inotify)
wait $tp; r=$(tr "\n" " " < out); echo "inotify fds: $ino, read: $r"; [ "$ino" = 1 ] && [ "$r" = "one two " ]'
t "git clone" sh -c 'rm -rf clone && git clone -q repo clone && git -C clone log --oneline | wc -l'
mj() { rm -rf mj && mkdir mj && cd mj || return 1
  for i in 1 2 3 4 5 6 7 8; do echo "int f$i(void){return $i;}" > f$i.c; done
  { echo '#include <stdio.h>'; for i in 1 2 3 4 5 6 7 8; do echo "int f$i(void);"; done
    echo 'int main(void){printf("%d\n",f1()+f2()+f3()+f4()+f5()+f6()+f7()+f8());return 0;}'; } > m.c
  printf 'OBJ=m.o f1.o f2.o f3.o f4.o f5.o f6.o f7.o f8.o\nprog: $(OBJ)\n\t$(CC) -o $@ $(OBJ)\n' > Makefile
  make -s -j4 && ./prog; local rc=$?; cd ..; return $rc; }
t "make -j4" mj
t "tar xz" sh -c 'tar cJf py.tar.xz -C /usr/lib/python3.12 json && tar tJf py.tar.xz | wc -l'
# quotactl as Firefox's cache asks it: no quotas is ESRCH (as Linux with
# quotas off), a character device ENOTBLK, no such path ENOENT, Q_SYNC of all 0
t "quotactl" perl -e 'my $b = "\0" x 72; my @r; for my $p ("/dev/vda", "/dev/null", "/nonexistent") { my $q = $p; $! = 0; my $r = syscall(179, 0x80000700, $q, 0, $b); push @r, "$r:" . ($! + 0) } push @r, syscall(179, 0x80000100, 0, 0, 0); print "@r\n"; exit("@r" eq "-1:3 -1:15 -1:2 0" ? 0 : 1)'
echo "check.sh: $pass passed, $fail failed"
