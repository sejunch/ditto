/*
 * ditto-rr: record a program once, replay it exactly, rewind it.
 *
 *   ditto-rr record [-o 파일] 프로그램 [인자...]
 *   ditto-rr replay [-q] [-f] 파일
 *   ditto-rr info 파일
 *   ditto-rr dump [-n 개수] 파일
 *   ditto-rr debug 파일
 *
 * The kernel does the recording and replaying (kernel/rr/rr.c); this tool
 * writes the trace header, starts the program under the kernel's eye, and
 * reads traces back.
 *
 * SPDX-License-Identifier: MIT
 */
#include "trace.h"
#include "tool.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "../settings/settings.h"

extern char **environ;

static void usage(FILE *o)
{
    fprintf(o,
        "사용법: ditto-rr 명령 [옵션] ...\n"
        "\n"
        "프로그램 실행을 한 번 녹화해 두면, 그 실행을 몇 번이든 똑같이 다시 돌려 볼 수\n"
        "있습니다.  시간, 난수, 파일 내용, 시그널, 스레드 순서까지 녹화된 그대로입니다.\n"
        "\n"
        "명령:\n"
        "  record [-o 파일] 프로그램 [인자...]   프로그램을 실행하며 녹화합니다\n"
        "                                      (기본 파일: 프로그램이름.drr)\n"
        "  replay [-q] [-f] 파일               녹화를 다시 실행합니다\n"
        "                                      -q  프로그램 출력을 보이지 않음\n"
        "                                      -f  프로그램 파일이 바뀌었어도 진행\n"
        "  info 파일                           녹화 요약을 봅니다\n"
        "  dump [-n 개수] 파일                  녹화된 사건을 하나씩 봅니다\n"
        "  debug 파일                          되감기 디버거로 엽니다\n"
        "  help                                이 도움말\n"
        "\n"
        "녹화 중에는 시그널이 시스템 호출이 끝나는 때에만 전달되고, 스레드는 한 번에\n"
        "하나씩 돌아갑니다.  자세한 내용: docs/record-replay.md\n");
}

/* ---- record ---- */

static int find_program(const char *name, char *out, size_t len)
{
    if (strchr(name, '/')) {
        snprintf(out, len, "%s", name);
        return access(out, X_OK);
    }
    const char *path = getenv("PATH");
    if (!path) path = "/bin:/sbin:/usr/bin";
    while (*path) {
        const char *c = strchr(path, ':');
        size_t n = c ? (size_t)(c - path) : strlen(path);
        snprintf(out, len, "%.*s/%s", (int)n, path, name);
        if (access(out, X_OK) == 0) return 0;
        path += n + (c ? 1 : 0);
    }
    return -1;
}

static int put(int fd, const void *p, size_t n)
{
    const char *c = p;
    while (n) {
        ssize_t w = write(fd, c, n);
        if (w <= 0) return -1;
        c += w;
        n -= (size_t)w;
    }
    return 0;
}

static int write_header(int fd, const char *path, char **argv, char **envp)
{
    struct drr_header h;
    memset(&h, 0, sizeof h);
    memcpy(h.magic, DRR_MAGIC, 8);
    h.version = DRR_VERSION;
    size_t strs = strlen(path) + 1;
    for (char **a = argv; *a; a++, h.argc++) strs += strlen(*a) + 1;
    for (char **e = envp; *e; e++, h.envc++) strs += strlen(*e) + 1;
    h.hdr_size = (uint32_t)((sizeof h + strs + 7) & ~(size_t)7);
    if (file_crc(path, &h.exe_crc, &h.exe_size) < 0) return -1;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    h.start_ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    if (!getcwd(h.cwd, sizeof h.cwd)) strcpy(h.cwd, "/");
    if (put(fd, &h, sizeof h) || put(fd, path, strlen(path) + 1)) return -1;
    for (char **a = argv; *a; a++) if (put(fd, *a, strlen(*a) + 1)) return -1;
    for (char **e = envp; *e; e++) if (put(fd, *e, strlen(*e) + 1)) return -1;
    static const char zeros[8];
    size_t pad = h.hdr_size - sizeof h - strs;
    return put(fd, zeros, pad);
}

static int cmd_record(int argc, char **argv)
{
    const char *out = NULL;
    int i = 0;
    while (i < argc && argv[i][0] == '-') {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) { out = argv[i + 1]; i += 2; }
        else if (!strcmp(argv[i], "--")) { i++; break; }
        else { usage(stderr); return 2; }
    }
    if (i >= argc) { usage(stderr); return 2; }
    char path[4096];
    if (find_program(argv[i], path, sizeof path) < 0) {
        fprintf(stderr, "ditto-rr: %s: 실행할 수 있는 프로그램을 찾지 못했습니다\n", argv[i]);
        return 127;
    }
    char defname[4200];
    if (!out) {
        /* in the folder Settings names for recordings (rr.dir), else here */
        const char *b = strrchr(path, '/');
        char dir[1024];
        st_get("rr.dir", dir, sizeof dir);
        if (dir[0]) snprintf(defname, sizeof defname, "%.1000s/%.255s.drr", dir, b ? b + 1 : path);
        else snprintf(defname, sizeof defname, "%s.drr", b ? b + 1 : path);
        out = defname;
    }
    int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        fprintf(stderr, "ditto-rr: %s: %s\n", out, strerror(errno));
        return 1;
    }
    if (write_header(fd, path, argv + i, environ) < 0) {
        fprintf(stderr, "ditto-rr: %s: 머리를 쓰지 못했습니다: %s\n", out, strerror(errno));
        return 1;
    }
    fprintf(stderr, "ditto-rr: %s 녹화를 시작합니다 → %s\n", path, out);
    pid_t pid = fork();
    if (pid < 0) { perror("ditto-rr: fork"); return 1; }
    if (pid == 0) {
        if (syscall(SYS_ditto_rr, DRR_OP_RECORD, fd, 0, 0) < 0) {
            fprintf(stderr, "ditto-rr: 녹화를 켤 수 없습니다: %s\n", strerror(errno));
            _exit(126);
        }
        execve(path, argv + i, environ);
        fprintf(stderr, "ditto-rr: %s: %s\n", path, strerror(errno));
        _exit(127);
    }
    signal(SIGINT, SIG_IGN);
    signal(SIGQUIT, SIG_IGN);
    int st;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    close(fd);

    struct trace t;
    if (trace_load(out, &t) < 0) return 1;
    char sz[32], how[64];
    fmt_size(sz, sizeof sz, t.size);
    fmt_status(how, sizeof how, st);
    if (!t.nevents) {
        fprintf(stderr, "ditto-rr: 프로그램이 시작되지 않아 녹화된 것이 없습니다 (%s)\n", how);
        trace_free(&t);
        return 1;
    }
    fprintf(stderr, "ditto-rr: 녹화 끝: 사건 %llu개, %s, 프로그램은 %s\n",
            (unsigned long long)t.nevents, sz, how);
    if (!t.fin) fprintf(stderr, "ditto-rr: 주의: 녹화가 끝까지 쓰이지 않았습니다\n");
    trace_free(&t);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

/* ---- replay ---- */

int start_replay(const struct trace *t, const char *file, uint32_t flags)
{
    int fd = open(file, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    if (lseek(fd, t->hdr->hdr_size, SEEK_SET) < 0) { close(fd); return -1; }
    pid_t pid = fork();
    if (pid < 0) { close(fd); return -1; }
    if (pid == 0) {
        if (chdir(t->hdr->cwd) < 0) { /* the replay does not depend on it */ }
        if (syscall(SYS_ditto_rr, DRR_OP_REPLAY, fd, flags, 0) < 0) {
            fprintf(stderr, "ditto-rr: 재생을 켤 수 없습니다: %s\n", strerror(errno));
            _exit(126);
        }
        execve(t->path, t->argv, t->envp);
        fprintf(stderr, "ditto-rr: %s: %s\n", t->path, strerror(errno));
        _exit(127);
    }
    close(fd);
    return pid;
}

int check_program(const struct trace *t, int force)
{
    uint32_t crc;
    uint64_t size;
    if (file_crc(t->path, &crc, &size) < 0) {
        fprintf(stderr, "ditto-rr: %s: 프로그램을 읽을 수 없습니다: %s\n", t->path, strerror(errno));
        return -1;
    }
    if (crc != t->hdr->exe_crc || size != t->hdr->exe_size) {
        fprintf(stderr, "ditto-rr: %s: 녹화한 뒤로 프로그램 파일이 바뀌었습니다%s\n", t->path,
                force ? " (-f: 그래도 진행)" : "");
        if (!force) return -1;
    }
    return 0;
}

static int cmd_replay(int argc, char **argv)
{
    /* Settings > 녹화·재생: quiet and forced replays by default */
    uint32_t flags = st_get_bool("rr.replay_quiet") ? 0 : DRR_REPLAY_ECHO;
    int force = st_get_bool("rr.replay_force"), i = 0;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-q")) flags &= ~DRR_REPLAY_ECHO;
        else if (!strcmp(argv[i], "-f")) force = 1;
        else { usage(stderr); return 2; }
    }
    if (i + 1 != argc) { usage(stderr); return 2; }
    struct trace t;
    if (trace_load(argv[i], &t) < 0) return 1;
    if (check_program(&t, force) < 0) { trace_free(&t); return 1; }
    fprintf(stderr, "ditto-rr: %s 재생을 시작합니다 (사건 %llu개)\n", t.path,
            (unsigned long long)t.nevents);
    signal(SIGINT, SIG_IGN);
    signal(SIGQUIT, SIG_IGN);
    pid_t pid = start_replay(&t, argv[i], flags);
    if (pid < 0) { perror("ditto-rr"); trace_free(&t); return 1; }
    int st;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    char res[512] = "";
    if (syscall(SYS_ditto_rr, DRR_OP_RESULT, res, sizeof res, 0) < 0) res[0] = 0;
    char how[64];
    fmt_status(how, sizeof how, st);
    int rc = 0;
    if (WIFEXITED(st) && WEXITSTATUS(st) == DRR_DIVERGED_EXIT && !strncmp(res, "불일치", 9)) {
        fprintf(stderr, "ditto-rr: 재생 실패: %s\n", res);
        rc = 1;
    } else if (WIFEXITED(st) && (WEXITSTATUS(st) == 126 || WEXITSTATUS(st) == 127) && t.fin &&
               t.fin->status != st) {
        rc = 1;
    } else {
        char rec[64] = "?";
        if (t.fin) fmt_status(rec, sizeof rec, t.fin->status);
        bool same = !t.fin || t.fin->status == st || t.fin->how == DRR_END_KILLED;
        fprintf(stderr, "ditto-rr: 재생 끝: %s; 프로그램은 %s (녹화: %s)\n", res, how, rec);
        if (!same || strncmp(res, "일치", 6)) rc = 1;
    }
    trace_free(&t);
    return rc;
}

/* ---- info and dump ---- */

static int cmd_info(int argc, char **argv)
{
    if (argc != 1) { usage(stderr); return 2; }
    struct trace t;
    if (trace_load(argv[0], &t) < 0) return 1;
    uint64_t count[8] = { 0 }, writes = 0, wbytes = 0, threads = 1, procs = 1;
    static uint64_t calls[1002];
    for (size_t pos = t.first; pos < t.end;) {
        const struct drr_event *e = trace_ev(&t, pos);
        if (e->type < 8) count[e->type]++;
        if (e->type == DRR_START) {
            if (e->flags & DRR_START_PROC) procs++;
            else threads++;
        }
        if (e->type == DRR_SYSCALL) {
            const struct drr_syscall *s = (const void *)e;
            if (s->nr < 1002) calls[s->nr]++;
            const uint8_t *p = (const uint8_t *)(s + 1);
            for (uint32_t k = 0; k < s->nwrites; k++) {
                const struct drr_write *w = (const void *)p;
                writes++;
                wbytes += w->len;
                p += sizeof *w + ((w->len + 7) & ~7u);
            }
        }
        pos += e->size;
    }
    char sz[32], wb[32];
    fmt_size(sz, sizeof sz, t.size);
    fmt_size(wb, sizeof wb, wbytes);
    time_t sec = (time_t)(t.hdr->start_ns / 1000000000ull);
    struct tm tm;
    gmtime_r(&sec, &tm);
    printf("녹화 파일   %s (%s)\n", argv[0], sz);
    printf("프로그램    %s (%llu바이트, crc32c %08x)\n", t.path,
           (unsigned long long)t.hdr->exe_size, t.hdr->exe_crc);
    printf("인자       ");
    for (char **a = t.argv; *a; a++) printf(" %s", *a);
    printf("\n환경 변수   %u개\n", t.hdr->envc);
    printf("작업 폴더   %s\n", t.hdr->cwd);
    printf("녹화 시각   %04d-%02d-%02d %02d:%02d:%02d UTC\n", tm.tm_year + 1900, tm.tm_mon + 1,
           tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    printf("프로세스    %llu개 (스레드 %llu개)\n", (unsigned long long)procs,
           (unsigned long long)(procs + threads - 1));
    printf("사건        %llu개: 시스템 호출 %llu, 시그널 %llu, RDTSC %llu, 기타 %llu\n",
           (unsigned long long)t.nevents, (unsigned long long)count[DRR_SYSCALL],
           (unsigned long long)count[DRR_SIGNAL], (unsigned long long)count[DRR_RDTSC],
           (unsigned long long)(t.nevents - count[DRR_SYSCALL] - count[DRR_SIGNAL] - count[DRR_RDTSC]));
    printf("메모리 쓰기 %llu번, %s\n", (unsigned long long)writes, wb);
    if (t.fin) {
        char how[64];
        fmt_status(how, sizeof how, t.fin->status);
        printf("끝          %s%s\n", how, t.fin->how == DRR_END_KILLED ? " (밖에서 멈춤)" : "");
    } else {
        printf("끝          (녹화가 끝까지 쓰이지 않음)\n");
    }
    /* The most frequent calls. */
    printf("많이 부른 시스템 호출:\n");
    for (int k = 0; k < 8; k++) {
        uint64_t best = 0;
        int bi = -1;
        for (int nr = 0; nr < 1002; nr++)
            if (calls[nr] > best) { best = calls[nr]; bi = nr; }
        if (bi < 0) break;
        printf("  %-18s %llu\n", sys_name((uint64_t)bi), (unsigned long long)best);
        calls[bi] = 0;
    }
    trace_free(&t);
    return 0;
}

void print_event(const struct trace *t, size_t pos, uint64_t index)
{
    const struct drr_event *e = trace_ev(t, pos);
    printf("#%-6llu [%u] ", (unsigned long long)index, e->tid);
    switch (e->type) {
    case DRR_BEGIN:
        printf("시작 (TSC %llu Hz)\n", (unsigned long long)((const struct drr_begin *)e)->tsc_hz);
        break;
    case DRR_SYSCALL: {
        const struct drr_syscall *s = (const void *)e;
        printf("%s(%#llx, %#llx, %#llx, ...) = %lld", sys_name(s->nr),
               (unsigned long long)s->args[0], (unsigned long long)s->args[1],
               (unsigned long long)s->args[2], (long long)s->ret);
        if (s->ret < 0 && s->ret > -4096) printf(" (%s)", strerror((int)-s->ret));
        const uint8_t *p = (const uint8_t *)(s + 1);
        uint64_t bytes = 0;
        for (uint32_t k = 0; k < s->nwrites; k++) {
            const struct drr_write *w = (const void *)p;
            bytes += w->len;
            p += sizeof *w + ((w->len + 7) & ~7u);
        }
        if (s->nwrites) printf("  쓰기 %u번 %llu바이트", s->nwrites, (unsigned long long)bytes);
        printf("\n");
        break;
    }
    case DRR_SIGNAL: {
        const struct drr_signal *s = (const void *)e;
        printf("시그널 %s%s\n", sig_name((int)s->sig), (e->flags & DRR_SIG_SYNC) ? " (스스로 일으킴)" : "");
        break;
    }
    case DRR_RDTSC: {
        const struct drr_rdtsc *r = (const void *)e;
        printf("%s = %llu (rip %#llx)\n", (e->flags & DRR_TSC_P) ? "RDTSCP" : "RDTSC",
               (unsigned long long)r->value, (unsigned long long)r->rip);
        break;
    }
    case DRR_RANDOM:
        printf("execve 난수 16바이트\n");
        break;
    case DRR_START:
        printf("%s 시작 (%u번이 만듦)\n", (e->flags & DRR_START_PROC) ? "프로세스" : "스레드",
               ((const struct drr_start *)e)->parent_tid);
        break;
    case DRR_END: {
        char how[64];
        fmt_status(how, sizeof how, ((const struct drr_end *)e)->status);
        printf("끝: %s%s\n", how, ((const struct drr_end *)e)->how == DRR_END_KILLED ? " (밖에서 멈춤)" : "");
        break;
    }
    }
}

static int cmd_dump(int argc, char **argv)
{
    long limit = -1;
    int i = 0;
    if (i + 1 < argc && !strcmp(argv[i], "-n")) { limit = atol(argv[i + 1]); i += 2; }
    if (i + 1 != argc) { usage(stderr); return 2; }
    struct trace t;
    if (trace_load(argv[i], &t) < 0) return 1;
    uint64_t idx = 0;
    for (size_t pos = t.first; pos < t.end && (limit < 0 || (long)idx < limit); idx++) {
        print_event(&t, pos, idx);
        pos += trace_ev(&t, pos)->size;
    }
    trace_free(&t);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2 || !strcmp(argv[1], "help") || !strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) {
        usage(argc < 2 ? stderr : stdout);
        return argc < 2 ? 2 : 0;
    }
    const char *cmd = argv[1];
    if (!strcmp(cmd, "record")) return cmd_record(argc - 2, argv + 2);
    if (!strcmp(cmd, "replay")) return cmd_replay(argc - 2, argv + 2);
    if (!strcmp(cmd, "info")) return cmd_info(argc - 2, argv + 2);
    if (!strcmp(cmd, "dump")) return cmd_dump(argc - 2, argv + 2);
    if (!strcmp(cmd, "debug")) return cmd_debug(argc - 2, argv + 2);
    fprintf(stderr, "ditto-rr: 모르는 명령 '%s'\n\n", cmd);
    usage(stderr);
    return 2;
}
