/*
 * rr: record a program with ditto-rr and replay it exactly.
 *
 * Run as "/test/rr demo <mode>" this program is also the thing being
 * recorded: each mode prints what it saw (times, random bytes, pids,
 * signals, thread order), which differs from run to run, so a replay
 * that prints the same lines as its recording really was replayed.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "../../kernel/include/uapi/ditto/rr.h"

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>

/* ---- the demo program ---- */

static uint64_t rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
    const uint8_t *c = p;
    for (size_t i = 0; i < n; i++) h = (h ^ c[i]) * 0x100000001b3ull;
    return h;
}

static void demo_basic(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    printf("time %lld.%09ld\n", (long long)ts.tv_sec, ts.tv_nsec);
    clock_gettime(CLOCK_MONOTONIC, &ts);
    printf("mono %lld.%09ld\n", (long long)ts.tv_sec, ts.tv_nsec);
    struct timeval tv;
    gettimeofday(&tv, NULL);
    printf("tod %lld.%06ld\n", (long long)tv.tv_sec, (long)tv.tv_usec);
    printf("pid %d ppid %d\n", getpid(), getppid());
    uint8_t r[16];
    getrandom(r, sizeof r, 0);
    printf("random");
    for (int i = 0; i < 16; i++) printf(" %02x", r[i]);
    printf("\n");
    uint64_t a = rdtsc(), b = rdtsc();
    printf("tsc %llu %llu\n", (unsigned long long)a, (unsigned long long)b);
    printf("heap %p stack %p\n", malloc(100), (void *)&a);

    /* A file read, a file map and a file that changes under the replay. */
    int fd = open("/etc/passwd", O_RDONLY);
    char buf[64] = "";
    ssize_t n = read(fd, buf, sizeof buf - 1);
    printf("read %zd %.10s\n", n, buf);
    struct stat st;
    fstat(fd, &st);
    void *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    printf("map %llx\n", (unsigned long long)fnv(1469598103934665603ull, m, (size_t)st.st_size));
    munmap(m, (size_t)st.st_size);
    close(fd);
    fd = open("/tmp/rr-stamp", O_RDWR | O_CREAT, 0644);
    long count = 0;
    if (read(fd, buf, sizeof buf - 1) > 0) count = atol(buf);
    lseek(fd, 0, SEEK_SET);
    dprintf(fd, "%ld\n", count + 1);
    close(fd);
    printf("stamp %ld\n", count);
    struct utsname u;
    uname(&u);
    printf("uname %s\n", u.sysname);
}

static volatile sig_atomic_t got[4];

static void on_sig(int sig)
{
    if (sig == SIGALRM) got[0]++;
    if (sig == SIGUSR1) got[1]++;
    if (sig == SIGCHLD) got[2]++;
}

static void demo_signals(void)
{
    struct sigaction sa = { .sa_handler = on_sig };
    sigaction(SIGALRM, &sa, NULL);
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGCHLD, &sa, NULL);
    kill(getpid(), SIGUSR1);
    printf("usr1 %d\n", got[1]);
    struct itimerval it = { .it_value = { 0, 20000 } };
    setitimer(ITIMER_REAL, &it, NULL);
    long spins = 0;
    while (!got[0]) {
        getppid();      /* signals arrive at syscall exits in a recording */
        spins++;
    }
    printf("alarm after some spins %d\n", spins > 0);
    printf("spins %ld\n", spins);

    /* A child that sends us a signal at its own pace. */
    pid_t parent = getpid();
    pid_t c = fork();
    if (c == 0) {
        struct timespec d = { 0, 5000000 };
        nanosleep(&d, NULL);
        kill(parent, SIGUSR1);
        _exit(7);
    }
    sigset_t none;
    sigemptyset(&none);
    while (got[1] < 2) sigsuspend(&none);
    int st;
    waitpid(c, &st, 0);
    printf("child %d status %d usr1 %d chld %d\n", c > 0, WEXITSTATUS(st), got[1], got[2] > 0);
}

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char order[256];
static int norder;
static uint64_t mix;

static void *worker(void *arg)
{
    long id = (long)arg;
    for (int i = 0; i < 12; i++) {
        uint32_t r;
        getrandom(&r, sizeof r, 0);
        pthread_mutex_lock(&lock);
        if (norder < (int)sizeof order - 1) order[norder++] = (char)('a' + id);
        mix = fnv(mix, &r, sizeof r);
        pthread_mutex_unlock(&lock);
        if (r & 1) sched_yield();
    }
    return NULL;
}

static void demo_threads(void)
{
    enum { N = 4 };
    pthread_t t[N];
    mix = 1469598103934665603ull;
    for (long i = 0; i < N; i++) pthread_create(&t[i], NULL, worker, (void *)i);
    for (int i = 0; i < N; i++) pthread_join(t[i], NULL);
    printf("order %s\n", order);
    printf("mix %llx\n", (unsigned long long)mix);
}

static void demo_pipes(void)
{
    int p[2];
    pipe(p);
    pid_t c = fork();
    if (c == 0) {
        close(p[0]);
        uint8_t r[32];
        getrandom(r, sizeof r, 0);
        write(p[1], r, sizeof r);
        _exit(0);
    }
    close(p[1]);
    uint8_t got_[32];
    size_t have = 0;
    ssize_t n;
    while (have < sizeof got_ && (n = read(p[0], got_ + have, sizeof got_ - have)) > 0) have += (size_t)n;
    waitpid(c, NULL, 0);
    printf("pipe %zu %llx\n", have, (unsigned long long)fnv(1469598103934665603ull, got_, have));
}

/* A few small events, then one read bigger than half the recorder's
 * buffer: the big event must land after the small ones in the trace. */
static void demo_big(void)
{
    uint8_t r[8];
    getrandom(r, sizeof r, 0);
    printf("random %02x%02x%02x%02x\n", r[0], r[1], r[2], r[3]);
    static uint8_t buf[160 << 10];   /* between half the buffer and all of it */
    for (size_t i = 0; i < sizeof buf; i++) buf[i] = (uint8_t)(i * 7 + r[i % 8]);
    int fd = open("/tmp/rr-big", O_RDWR | O_CREAT | O_TRUNC, 0644);
    write(fd, buf, sizeof buf);
    lseek(fd, 0, SEEK_SET);
    memset(buf, 0, sizeof buf);
    size_t have = 0;
    ssize_t n;
    while (have < sizeof buf && (n = read(fd, buf + have, sizeof buf - have)) > 0) have += (size_t)n;
    close(fd);
    unlink("/tmp/rr-big");
    printf("big %zu %llx\n", have, (unsigned long long)fnv(1469598103934665603ull, buf, have));
}

/* A process tree: fork and exec, a pipeline in a shell, posix_spawn
 * (which is vfork underneath). */
static void demo_tree(void)
{
    pid_t c = fork();
    if (c == 0) {
        execl("/bin/dsh", "dsh", "-c", "echo child; ls /etc | wc -l; exit 3", (char *)NULL);
        _exit(127);
    }
    int st;
    waitpid(c, &st, 0);
    printf("child exited %d\n", WEXITSTATUS(st));
    pid_t s;
    char *argv[] = { "dsh", "-c", "echo spawned; sleep 0", NULL };
    extern char **environ;
    printf("spawn %d\n", posix_spawn(&s, "/bin/dsh", NULL, NULL, argv, environ));
    waitpid(s, &st, 0);
    printf("spawned exited %d\n", WEXITSTATUS(st));
    uint8_t r[4];
    getrandom(r, sizeof r, 0);
    printf("random %02x%02x%02x%02x\n", r[0], r[1], r[2], r[3]);
}

/* A client of a server that exists only while recording: the replay
 * gets every byte the server sent from the trace, with no server. */
#define NET_PORT 7307

static void demo_net(void)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(NET_PORT) };
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) {
        printf("connect failed %d\n", errno);
        return;
    }
    struct sockaddr_in me;
    socklen_t ml = sizeof me;
    getsockname(s, (struct sockaddr *)&me, &ml);
    printf("my port %d\n", ntohs(me.sin_port));
    char line[64];
    uint8_t r[8];
    getrandom(r, sizeof r, 0);
    int n = snprintf(line, sizeof line, "hello %02x%02x%02x%02x\n", r[0], r[1], r[2], r[3]);
    write(s, line, (size_t)n);
    shutdown(s, SHUT_WR);
    char buf[4096];
    size_t have = 0;
    for (;;) {
        struct pollfd p = { s, POLLIN, 0 };
        poll(&p, 1, 5000);
        ssize_t k = read(s, buf + have, sizeof buf - 1 - have);
        if (k <= 0) break;
        have += (size_t)k;
    }
    buf[have] = 0;
    printf("got %zu bytes:\n%s", have, buf);
    close(s);
    /* and a datagram round trip on a socketpair-free UDP pair */
    int u1 = socket(AF_INET, SOCK_DGRAM, 0), u2 = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in b = { .sin_family = AF_INET };
    b.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(u2, (struct sockaddr *)&b, sizeof b);
    socklen_t bl = sizeof b;
    getsockname(u2, (struct sockaddr *)&b, &bl);
    sendto(u1, r, sizeof r, 0, (struct sockaddr *)&b, sizeof b);
    uint8_t back[8] = { 0 };
    ssize_t k = recv(u2, back, sizeof back, 0);
    printf("udp %zd %s\n", k, memcmp(back, r, sizeof r) ? "different" : "same");
}

static int demo(const char *mode)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!strcmp(mode, "basic")) demo_basic();
    else if (!strcmp(mode, "signals")) demo_signals();
    else if (!strcmp(mode, "threads")) demo_threads();
    else if (!strcmp(mode, "pipes")) demo_pipes();
    else if (!strcmp(mode, "tree")) demo_tree();
    else if (!strcmp(mode, "net")) demo_net();
    else if (!strcmp(mode, "big")) demo_big();
    else if (!strcmp(mode, "exit")) return 42;
    else return 2;
    return 0;
}

/* ---- the tests ---- */

/* Run argv with stdout and stderr in files; returns the wait status. */
static int run(char *const argv[], const char *out, const char *err)
{
    pid_t c = fork();
    if (c == 0) {
        int o = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        int e = open(err, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        dup2(o, 1);
        dup2(e, 2);
        char *envp[] = { "PATH=/bin:/test", "HOME=/", NULL };
        execve(argv[0], argv, envp);
        _exit(127);
    }
    int st = -1;
    waitpid(c, &st, 0);
    return st;
}

static char *slurp(const char *path, size_t *len)
{
    static char bufs[4][16384];
    static int k;
    char *b = bufs[k++ & 3];
    int fd = open(path, O_RDONLY);
    ssize_t n = fd < 0 ? -1 : read(fd, b, sizeof bufs[0] - 1);
    if (fd >= 0) close(fd);
    if (n < 0) n = 0;
    b[n] = 0;
    if (len) *len = (size_t)n;
    return b;
}

static void show(const char *what, const char *file)
{
    printf("    --- %s ---\n%s", what, slurp(file, NULL));
}

/* Called between the recording and the replay, when set. */
static void (*between)(void);

/* Record "/test/rr demo mode", replay it, and compare the two outputs. */
static bool record_and_replay(const char *mode, int want_exit)
{
    char trace[64];
    snprintf(trace, sizeof trace, "/tmp/%s.drr", mode);
    char *rec[] = { "/bin/ditto-rr", "record", "-o", trace, "/test/rr", "demo", (char *)mode, NULL };
    int st = run(rec, "/tmp/rec.out", "/tmp/rec.err");
    bool ok = true;
    if (!WIFEXITED(st) || WEXITSTATUS(st) != want_exit) {
        printf("    record %s: status %#x\n", mode, st);
        show("record stderr", "/tmp/rec.err");
        return false;
    }
    if (between) between();
    char *rep[] = { "/bin/ditto-rr", "replay", trace, NULL };
    st = run(rep, "/tmp/rep.out", "/tmp/rep.err");
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        printf("    replay %s: status %#x\n", mode, st);
        ok = false;
    }
    size_t a, b;
    char *ro = slurp("/tmp/rec.out", &a), *po = slurp("/tmp/rep.out", &b);
    if ((a == 0 && want_exit == 0) || a != b || memcmp(ro, po, a) != 0) {
        printf("    replay %s printed something else\n", mode);
        ok = false;
    }
    if (!strstr(slurp("/tmp/rep.err", NULL), "일치")) ok = false;
    if (!ok) {
        show("recorded", "/tmp/rec.out");
        show("replayed", "/tmp/rep.out");
        show("record stderr", "/tmp/rec.err");
        show("replay stderr", "/tmp/rep.err");
    }
    return ok;
}

T(basic)
{
    CHECK(record_and_replay("basic", 0));
    /* The replay saw the recorded file, not today's: the stamp moved on
     * only once.  A second recording sees different time and randomness. */
    char *s = slurp("/tmp/rr-stamp", NULL);
    CHECK_EQ(atol(s), 1);
    char first[16384];
    strcpy(first, slurp("/tmp/rec.out", NULL));
    CHECK(record_and_replay("basic", 0));
    CHECK(strcmp(first, slurp("/tmp/rec.out", NULL)) != 0);
}

T(signals) { CHECK(record_and_replay("signals", 0)); }
T(threads) { CHECK(record_and_replay("threads", 0)); }
T(pipes) { CHECK(record_and_replay("pipes", 0)); }
T(process_tree)
{
    CHECK(record_and_replay("tree", 0));
    /* The children's output came back too, in the same order. */
    char *o = slurp("/tmp/rep.out", NULL);
    CHECK(strstr(o, "child\n") != NULL);
    CHECK(strstr(o, "spawned\n") != NULL);
    CHECK(strstr(o, "child exited 3\n") != NULL);
}
T(big_event_after_small_ones) { CHECK(record_and_replay("big", 0)); }
T(exit_status) { CHECK(record_and_replay("exit", 42)); }

T(info_and_dump)
{
    char *info[] = { "/bin/ditto-rr", "info", "/tmp/basic.drr", NULL };
    int st = run(info, "/tmp/info.out", "/tmp/info.err");
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    char *o = slurp("/tmp/info.out", NULL);
    CHECK(strstr(o, "/test/rr") != NULL);
    CHECK(strstr(o, "시스템 호출") != NULL);
    char *dump[] = { "/bin/ditto-rr", "dump", "-n", "5", "/tmp/basic.drr", NULL };
    st = run(dump, "/tmp/dump.out", "/tmp/dump.err");
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    CHECK(strstr(slurp("/tmp/dump.out", NULL), "#0") != NULL);
}

/* The server: answers each connection with a random token and what it
 * was sent, upper-cased.  It is gone before the replay starts. */
static pid_t net_server;

static void stop_server(void)
{
    kill(net_server, SIGKILL);
    waitpid(net_server, NULL, 0);
}

T(network_replays_offline)
{
    int l = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(NET_PORT) };
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(bind(l, (struct sockaddr *)&a, sizeof a) == 0);
    CHECK(listen(l, 4) == 0);
    net_server = fork();
    if (net_server == 0) {
        for (;;) {
            int c = accept(l, NULL, NULL);
            if (c < 0) continue;
            char in[256];
            ssize_t n = 0, k;
            while ((k = read(c, in + n, sizeof in - 1 - (size_t)n)) > 0) n += k;
            for (ssize_t i = 0; i < n; i++)
                if (in[i] >= 'a' && in[i] <= 'z') in[i] = (char)(in[i] - 32);
            uint8_t r[6];
            getrandom(r, sizeof r, 0);
            dprintf(c, "token %02x%02x%02x%02x%02x%02x\n%.*s", r[0], r[1], r[2], r[3], r[4], r[5], (int)n, in);
            close(c);
        }
    }
    close(l);
    between = stop_server;
    CHECK(record_and_replay("net", 0));
    between = NULL;
    char *o = slurp("/tmp/rep.out", NULL);
    CHECK(strstr(o, "token ") != NULL);
    CHECK(strstr(o, "HELLO ") != NULL);
    CHECK(strstr(o, "udp 8 same") != NULL);
    /* and the server really is gone: a live run cannot connect */
    char *live[] = { "/test/rr", "demo", "net", NULL };
    run(live, "/tmp/live.out", "/tmp/live.err");
    CHECK(strstr(slurp("/tmp/live.out", NULL), "connect failed") != NULL);
}

/* Change one syscall's number in a trace: the replay must notice. */
T(divergence)
{
    int fd = open("/tmp/basic.drr", O_RDONLY);
    CHECK(fd >= 0);
    static uint8_t data[1 << 20];
    ssize_t n = read(fd, data, sizeof data);
    close(fd);
    CHECK(n > 0 && n < (ssize_t)sizeof data);
    struct drr_header *h = (void *)data;
    size_t pos = h->hdr_size;
    int seen = 0;
    while (pos + sizeof(struct drr_event) <= (size_t)n) {
        struct drr_event *e = (void *)(data + pos);
        if (e->type == DRR_SYSCALL && ++seen == 5) {
            ((struct drr_syscall *)e)->nr = 999;     /* no such call */
            break;
        }
        pos += e->size;
    }
    CHECK_EQ(seen, 5);
    fd = open("/tmp/bad.drr", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK_EQ(write(fd, data, (size_t)n), n);
    close(fd);
    char *rep[] = { "/bin/ditto-rr", "replay", "-q", "/tmp/bad.drr", NULL };
    int st = run(rep, "/tmp/bad.out", "/tmp/bad.err");
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 1);
    char *e = slurp("/tmp/bad.err", NULL);
    CHECK(strstr(e, "불일치") != NULL);
    if (!strstr(e, "불일치")) show("replay stderr", "/tmp/bad.err");
}

/* Not a trace at all. */
T(bad_file)
{
    int fd = open("/tmp/junk.drr", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    write(fd, "hello, world\n", 13);
    close(fd);
    char *rep[] = { "/bin/ditto-rr", "replay", "/tmp/junk.drr", NULL };
    int st = run(rep, "/tmp/junk.out", "/tmp/junk.err");
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 1);
    CHECK(strstr(slurp("/tmp/junk.err", NULL), "녹화 파일") != NULL);
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "demo")) return demo(argv[2]);
    unlink("/tmp/rr-stamp");
    static const struct t_case cases[] = {
        TCASE(basic), TCASE(signals), TCASE(threads), TCASE(pipes), TCASE(process_tree), TCASE(big_event_after_small_ones), TCASE(exit_status), TCASE(network_replays_offline),
        TCASE(info_and_dump), TCASE(divergence), TCASE(bad_file),
    };
    return t_run("rr", cases, (int)(sizeof cases / sizeof cases[0]));
}
