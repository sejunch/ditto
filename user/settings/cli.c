/*
 * settings: Ditto's settings from the command line, the same ones the
 * Settings app (dsettings) shows, kept in the same files (settings.h).
 *
 *   settings                      the categories
 *   settings list [분류]          every setting and its value
 *   settings get 키               the value
 *   settings set 키 값            check, keep and apply it
 *   settings reset 키             back to the default
 *   settings choices 키           what it can be
 *   settings search 낱말          find settings
 *   settings apply boot           what /etc/rc runs at boot
 *   settings user ...             accounts (list, add, rename, delete, passwd, shell)
 *   settings ntp                  set the clock from the time server now
 *
 * SPDX-License-Identifier: MIT
 */
#include "settings.h"
#include "users.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

static void usage(FILE *o)
{
    fprintf(o,
            "사용법: settings [list [분류] | get 키 | set 키 값 | reset 키 | choices 키 | search 낱말]\n"
            "       settings apply boot|키\n"
            "       settings user list | add 이름 [표시이름] | rename 이름 새이름 | delete 이름 [--home]\n"
            "       settings user passwd 이름 [--stdin | --none] | shell 이름 셸\n"
            "       settings ntp\n"
            "Ditto의 설정을 보거나 바꿉니다. 설정 앱(dsettings)과 같은 설정, 같은 파일입니다.\n"
            "  /etc/ditto/settings.conf (컴퓨터 전체), ~/.config/ditto/settings.conf (사용자마다)\n");
}

static const char *type_name(enum st_type t)
{
    switch (t) {
    case ST_BOOL: return "on|off";
    case ST_CHOICE: return "고르기";
    case ST_INT: return "숫자";
    case ST_TEXT: return "글";
    case ST_ACTION: return "동작";
    case ST_INFO: return "정보";
    }
    return "";
}

static void show(const struct setting *s, bool verbose)
{
    char v[512], label[512];
    if (s->type == ST_ACTION) {
        printf("%-26s (%s) %s\n", s->key, type_name(s->type), s->label);
        return;
    }
    st_get(s->key, v, sizeof v);
    st_get_label(s, label, sizeof label);
    if (s->type == ST_CHOICE && strcmp(v, label)) printf("%-26s = %s  (%s)", s->key, v, label);
    else printf("%-26s = %s", s->key, v);
    if (verbose) printf("    # %s", s->label);
    putchar('\n');
}

static int cmd_list(const char *cat)
{
    if (cat && !st_cat(cat)) {
        for (int i = 0; i < st_ncats; i++)
            if (!strcmp(st_cats[i].label, cat)) cat = st_cats[i].id;
        if (!st_cat(cat)) {
            fprintf(stderr, "settings: %s: 그런 분류가 없습니다\n", cat);
            return 2;
        }
    }
    for (int c = 0; c < st_ncats; c++) {
        if (cat && strcmp(cat, st_cats[c].id)) continue;
        printf("[%s] %s\n", st_cats[c].id, st_cats[c].label);
        for (int i = 0; i < st_count; i++)
            if (!strcmp(st_table[i].cat, st_cats[c].id)) show(&st_table[i], true);
        if (!cat && c + 1 < st_ncats) putchar('\n');
    }
    return 0;
}

static int cmd_choices(const char *key)
{
    const struct setting *s = st_find(key);
    if (!s) {
        fprintf(stderr, "settings: %s: 그런 설정이 없습니다\n", key);
        return 1;
    }
    if (s->type == ST_BOOL) { puts("on\t켬\noff\t끔"); return 0; }
    if (s->type == ST_INT) { printf("%d..%d %s\n", s->min, s->max, s->unit ? s->unit : ""); return 0; }
    if (s->type != ST_CHOICE) { printf("(%s)\n", type_name(s->type)); return 0; }
    struct st_choice c[96];
    int n = st_choices(s, c, 96);
    for (int i = 0; i < n; i++) printf("%s\t%s\n", c[i].value[0] ? c[i].value : "\"\"", c[i].label);
    return 0;
}

/* A password typed with the echo off (twice when asked to confirm). */
static bool read_password(const char *prompt, char *out, size_t len)
{
    struct termios t, old;
    bool tty = tcgetattr(0, &old) == 0;
    if (tty) {
        t = old;
        t.c_lflag &= (tcflag_t)~ECHO;
        tcsetattr(0, TCSAFLUSH, &t);
        fputs(prompt, stderr);
    }
    bool ok = fgets(out, (int)len, stdin) != NULL;
    if (tty) {
        tcsetattr(0, TCSAFLUSH, &old);
        fputc('\n', stderr);
    }
    if (ok) out[strcspn(out, "\r\n")] = 0;
    return ok;
}

static int cmd_user(int argc, char **argv)
{
    char err[300];
    if (argc < 1 || !strcmp(argv[0], "list")) {
        struct account a[64];
        int n = users_list(a, 64);
        for (int i = 0; i < n; i++)
            printf("%-16s uid %-5d %-28s %-18s %s\n", a[i].name, a[i].uid, a[i].home, a[i].shell,
                   a[i].has_password ? "비밀번호 있음" : a[i].locked ? "잠김" : "비밀번호 없음");
        return 0;
    }
    const char *v = argv[0];
    bool ok = false;
    if (!strcmp(v, "add") && argc >= 2) ok = users_add(argv[1], argc >= 3 ? argv[2] : "", NULL, err, sizeof err);
    else if (!strcmp(v, "rename") && argc == 3) ok = users_rename(argv[1], argv[2], err, sizeof err);
    else if (!strcmp(v, "delete") && argc >= 2) ok = users_delete(argv[1], argc >= 3 && !strcmp(argv[2], "--home"), err, sizeof err);
    else if (!strcmp(v, "shell") && argc == 3) ok = users_set_shell(argv[1], argv[2], err, sizeof err);
    else if (!strcmp(v, "passwd") && argc >= 2) {
        char a[300], b[300];
        if (argc >= 3 && !strcmp(argv[2], "--none")) {
            ok = users_set_password(argv[1], "", err, sizeof err);
        } else if (argc >= 3 && !strcmp(argv[2], "--stdin")) {
            if (!fgets(a, sizeof a, stdin)) return 1;
            a[strcspn(a, "\r\n")] = 0;
            ok = users_set_password(argv[1], a, err, sizeof err);
        } else {
            if (!read_password("새 비밀번호: ", a, sizeof a) || !read_password("한 번 더: ", b, sizeof b)) return 1;
            if (strcmp(a, b)) {
                fprintf(stderr, "settings: 두 비밀번호가 다릅니다\n");
                explicit_bzero(a, sizeof a);
                explicit_bzero(b, sizeof b);
                return 1;
            }
            ok = users_set_password(argv[1], a, err, sizeof err);
        }
        explicit_bzero(a, sizeof a);
        explicit_bzero(b, sizeof b);
    } else {
        usage(stderr);
        return 2;
    }
    if (!ok) {
        fprintf(stderr, "settings: %s\n", err);
        return 1;
    }
    return 0;
}

/* settings ntpd: set the clock at once and then every hour, while
 * time.ntp is on (Settings switches it off by ending this). */
static int cmd_ntpd(void)
{
    FILE *f = fopen("/tmp/.ditto-ntpd.pid", "w");
    if (f) { fprintf(f, "%d\n", (int)getpid()); fclose(f); }
    sleep(15);                                  /* the network first */
    for (int tries = 0;; tries++) {
        if (!st_get_bool("time.ntp")) break;
        char server[128], err[256];
        double off = 0;
        st_get("time.ntp_server", server, sizeof server);
        bool ok = st_ntp_sync(server, &off, err, sizeof err);
        /* The network may come up a little after boot: soon again at first. */
        sleep(ok ? 3600 : tries < 10 ? 30 : 600);
    }
    unlink("/tmp/.ditto-ntpd.pid");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        for (int i = 0; i < st_ncats; i++) printf("%-10s %s\n", st_cats[i].id, st_cats[i].label);
        printf("\n자세히: settings list [분류], 바꾸기: settings set 키 값, 앱: dsettings\n");
        return 0;
    }
    const char *c = argv[1];
    char err[1024] = "";
    if (!strcmp(c, "--help") || !strcmp(c, "-h") || !strcmp(c, "help")) { usage(stdout); return 0; }
    if (!strcmp(c, "list")) return cmd_list(argc > 2 ? argv[2] : NULL);
    if (!strcmp(c, "get") && argc == 3) {
        if (!st_find(argv[2])) { fprintf(stderr, "settings: %s: 그런 설정이 없습니다\n", argv[2]); return 1; }
        char v[1024];
        st_get(argv[2], v, sizeof v);
        puts(v);
        return 0;
    }
    if (!strcmp(c, "set") && argc >= 3) {
        /* the rest of the line is the value, so "set net.dns 1.1.1.1 8.8.8.8" works */
        char v[1024] = "";
        for (int i = 3; i < argc; i++) {
            if (i > 3) strncat(v, " ", sizeof v - strlen(v) - 1);
            strncat(v, argv[i], sizeof v - strlen(v) - 1);
        }
        if (!st_set(argv[2], v, err, sizeof err)) { fprintf(stderr, "settings: %s\n", err); return 1; }
        const struct setting *s = st_find(argv[2]);
        if (s && s->when != ST_NOW && s->type != ST_ACTION) fprintf(stderr, "settings: %s\n", st_when_text(s->when));
        return 0;
    }
    if (!strcmp(c, "reset") && argc == 3) {
        if (!st_reset(argv[2], err, sizeof err)) { fprintf(stderr, "settings: %s\n", err); return 1; }
        return 0;
    }
    if (!strcmp(c, "choices") && argc == 3) return cmd_choices(argv[2]);
    if (!strcmp(c, "search") && argc >= 3) {
        char q[256] = "";
        for (int i = 2; i < argc; i++) {
            if (i > 2) strncat(q, " ", sizeof q - strlen(q) - 1);
            strncat(q, argv[i], sizeof q - strlen(q) - 1);
        }
        int n = 0;
        for (int i = 0; i < st_count; i++)
            if (st_matches(&st_table[i], q)) { show(&st_table[i], true); n++; }
        return n ? 0 : 1;
    }
    if (!strcmp(c, "apply") && argc == 3) {
        if (!strcmp(argv[2], "boot")) {
            signal(SIGCHLD, SIG_DFL);
            st_apply_boot();
            return 0;
        }
        const struct setting *s = st_find(argv[2]);
        if (!s || !s->apply) { fprintf(stderr, "settings: %s: 적용할 것이 없습니다\n", argv[2]); return 1; }
        char v[1024];
        st_get(argv[2], v, sizeof v);
        if (!s->apply(v, err, sizeof err)) { fprintf(stderr, "settings: %s\n", err); return 1; }
        return 0;
    }
    if (!strcmp(c, "user")) return cmd_user(argc - 2, argv + 2);
    if (!strcmp(c, "ntpd")) return cmd_ntpd();
    if (!strcmp(c, "ntp")) {
        char server[128];
        double off = 0;
        st_get("time.ntp_server", server, sizeof server);
        if (!st_ntp_sync(server, &off, err, sizeof err)) { fprintf(stderr, "settings: %s\n", err); return 1; }
        printf("시계를 %+.3f초 맞췄습니다 (%s)\n", off, server);
        return 0;
    }
    usage(stderr);
    return 2;
}
