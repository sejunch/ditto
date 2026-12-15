/*
 * trace.c: loading .drr traces, and small helpers for ditto-rr.
 *
 * SPDX-License-Identifier: MIT
 */
#include "trace.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *const names[1002] = {
#include "../../kernel/sys/syscall_names.inc"
};

const char *sys_name(uint64_t nr)
{
    return nr < sizeof names / sizeof names[0] && names[nr] ? names[nr] : "?";
}

const char *sig_name(int sig)
{
    static const char *const n[] = {
        "0", "SIGHUP", "SIGINT", "SIGQUIT", "SIGILL", "SIGTRAP", "SIGABRT", "SIGBUS", "SIGFPE",
        "SIGKILL", "SIGUSR1", "SIGSEGV", "SIGUSR2", "SIGPIPE", "SIGALRM", "SIGTERM", "SIGSTKFLT",
        "SIGCHLD", "SIGCONT", "SIGSTOP", "SIGTSTP", "SIGTTIN", "SIGTTOU", "SIGURG", "SIGXCPU",
        "SIGXFSZ", "SIGVTALRM", "SIGPROF", "SIGWINCH", "SIGIO", "SIGPWR", "SIGSYS",
    };
    static char buf[24];
    if (sig > 0 && sig < (int)(sizeof n / sizeof n[0])) return n[sig];
    snprintf(buf, sizeof buf, "SIGRT%d", sig - 32);
    return buf;
}

uint32_t crc32c(uint32_t crc, const void *buf, size_t len)
{
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0x82F63B78u : c >> 1;
            table[i] = c;
        }
    const uint8_t *p = buf;
    crc = ~crc;
    while (len--) crc = table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

int file_crc(const char *path, uint32_t *crc, uint64_t *size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    static uint8_t buf[65536];
    uint32_t c = 0;
    uint64_t total = 0;
    ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0) {
        c = crc32c(c, buf, (size_t)n);
        total += (uint64_t)n;
    }
    close(fd);
    if (n < 0) return -1;
    *crc = c;
    *size = total;
    return 0;
}

void fmt_size(char *buf, size_t len, uint64_t n)
{
    if (n < 1024) snprintf(buf, len, "%lluB", (unsigned long long)n);
    else if (n < 1024 * 1024) snprintf(buf, len, "%.1fKiB", n / 1024.0);
    else snprintf(buf, len, "%.1fMiB", n / 1048576.0);
}

void fmt_status(char *buf, size_t len, int st)
{
    if (WIFEXITED(st)) snprintf(buf, len, "종료 코드 %d", WEXITSTATUS(st));
    else if (WIFSIGNALED(st)) snprintf(buf, len, "%s로 끝남%s", sig_name(WTERMSIG(st)),
                                       (st & 0x80) ? " (코어)" : "");
    else snprintf(buf, len, "상태 %#x", st);
}

static size_t event_min(uint32_t type)
{
    switch (type) {
    case DRR_BEGIN: return sizeof(struct drr_begin);
    case DRR_SYSCALL: return sizeof(struct drr_syscall);
    case DRR_SIGNAL: return sizeof(struct drr_signal);
    case DRR_RDTSC: return sizeof(struct drr_rdtsc);
    case DRR_RANDOM: return sizeof(struct drr_random);
    case DRR_START: return sizeof(struct drr_start);
    case DRR_END: return sizeof(struct drr_end);
    }
    return 0;
}

static int bad(const char *file, const char *why)
{
    fprintf(stderr, "ditto-rr: %s: 올바른 녹화 파일이 아닙니다 (%s)\n", file, why);
    return -1;
}

int trace_load(const char *file, struct trace *t)
{
    memset(t, 0, sizeof *t);
    int fd = open(file, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "ditto-rr: %s: %s\n", file, strerror(errno));
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) < 0) { close(fd); return -1; }
    t->size = (size_t)st.st_size;
    t->data = malloc(t->size ? t->size : 1);
    if (!t->data) { close(fd); fprintf(stderr, "ditto-rr: 메모리가 부족합니다\n"); return -1; }
    size_t got = 0;
    while (got < t->size) {
        ssize_t n = read(fd, t->data + got, t->size - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);
    if (got != t->size) return bad(file, "읽기 실패");
    if (t->size < sizeof(struct drr_header)) return bad(file, "너무 짧음");
    t->hdr = (struct drr_header *)t->data;
    if (memcmp(t->hdr->magic, DRR_MAGIC, 8)) return bad(file, "표지가 다름");
    if (t->hdr->version != DRR_VERSION) return bad(file, "판이 다름");
    if (t->hdr->hdr_size > t->size || t->hdr->hdr_size < sizeof *t->hdr || (t->hdr->hdr_size & 7))
        return bad(file, "머리 크기");
    if (t->hdr->argc > 100000 || t->hdr->envc > 100000) return bad(file, "인자 수");
    t->hdr->cwd[sizeof t->hdr->cwd - 1] = 0;

    /* Strings: path, argv, envp. */
    char *p = (char *)(t->hdr + 1), *end = (char *)t->data + t->hdr->hdr_size;
    t->argv = calloc(t->hdr->argc + 1, sizeof(char *));
    t->envp = calloc(t->hdr->envc + 1, sizeof(char *));
    if (!t->argv || !t->envp) return bad(file, "메모리");
    size_t want = 1 + t->hdr->argc + t->hdr->envc;
    for (size_t i = 0; i < want; i++) {
        char *z = memchr(p, 0, (size_t)(end - p));
        if (!z) return bad(file, "문자열");
        if (i == 0) t->path = p;
        else if (i <= t->hdr->argc) t->argv[i - 1] = p;
        else t->envp[i - 1 - t->hdr->argc] = p;
        p = z + 1;
    }

    /* Events. */
    t->first = t->hdr->hdr_size;
    size_t pos = t->first;
    while (pos < t->size) {
        if (t->size - pos < sizeof(struct drr_event)) return bad(file, "잘린 사건");
        const struct drr_event *e = trace_ev(t, pos);
        if (e->size < sizeof *e || (e->size & 7) || e->size > t->size - pos) return bad(file, "사건 크기");
        size_t need = event_min(e->type);
        if (!need || e->size < need) return bad(file, "사건 종류");
        if (pos == t->first && e->type != DRR_BEGIN) return bad(file, "BEGIN이 없음");
        if (e->type == DRR_BEGIN) t->tsc_hz = ((const struct drr_begin *)e)->tsc_hz;
        if (e->type == DRR_END) t->fin = (const struct drr_end *)e;
        if (e->type != DRR_END) t->nevents++;     /* the kernel counts the same way */
        pos += e->size;
    }
    t->end = pos;
    return 0;
}

void trace_free(struct trace *t)
{
    free(t->argv);
    free(t->envp);
    free(t->data);
    memset(t, 0, sizeof *t);
}
