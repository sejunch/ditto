/*
 * ulimits.h: a user's resource limits from /etc/security/limits.conf and
 * the .conf files in /etc/security/limits.d, as pam_limits sets them at a
 * login, for Ditto's own programs that start a user's session without
 * PAM (the desktop, login, chroot --user).
 *
 * Lines are "domain type item value": the domain a user name, @group or
 * *, the type soft, hard or - (both), the item one of nice, rtprio,
 * memlock, nofile, nproc, core and stack.  As pam_limits, a line for the
 * user comes before one for a group, which comes before *; among equals
 * the last one read counts.  Call it while still root, before dropping to
 * the user: raising a hard limit needs CAP_SYS_RESOURCE.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_ULIMITS_H
#define DITTO_ULIMITS_H

#include <dirent.h>
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/resource.h>

struct ulimit_item {
    const char *name;
    int res;
    int kind;                       /* 0: a number, 1: nice (20 - value), 2: kilobytes */
};

static const struct ulimit_item ulimit_items[] = {
    { "nice", RLIMIT_NICE, 1 },     { "rtprio", RLIMIT_RTPRIO, 0 }, { "memlock", RLIMIT_MEMLOCK, 2 },
    { "nofile", RLIMIT_NOFILE, 0 }, { "nproc", RLIMIT_NPROC, 0 },   { "core", RLIMIT_CORE, 2 },
    { "stack", RLIMIT_STACK, 2 },
};
#define ULIMIT_N (sizeof ulimit_items / sizeof *ulimit_items)

struct ulimit_set {
    int rank[ULIMIT_N][2];          /* soft, hard: 0 none, 1 *, 2 @group, 3 the user */
    rlim_t val[ULIMIT_N][2];
};

static int ulimit_in_group(const char *grp, const gid_t *groups, int ngroups)
{
    struct group *g = getgrnam(grp);
    if (!g) return 0;
    for (int i = 0; i < ngroups; i++)
        if (groups[i] == g->gr_gid) return 1;
    return 0;
}

static void ulimit_file(struct ulimit_set *s, const char *path, const char *user, const gid_t *groups, int ngroups)
{
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char dom[64], type[16], item[32], value[32];
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        if (sscanf(line, "%63s %15s %31s %31s", dom, type, item, value) != 4) continue;
        int rank = !strcmp(dom, "*") ? 1 : dom[0] == '@' ? (ulimit_in_group(dom + 1, groups, ngroups) ? 2 : 0)
                 : !strcmp(dom, user) ? 3 : 0;
        if (!rank) continue;
        int soft = !strcmp(type, "soft") || !strcmp(type, "-"), hard = !strcmp(type, "hard") || !strcmp(type, "-");
        size_t k = 0;
        while (k < ULIMIT_N && strcmp(ulimit_items[k].name, item)) k++;
        if (k == ULIMIT_N || (!soft && !hard)) continue;
        rlim_t v;
        if (ulimit_items[k].kind != 1 &&
            (!strcasecmp(value, "unlimited") || !strcasecmp(value, "infinity") || !strcmp(value, "-1"))) {
            v = RLIM_INFINITY;
        } else {
            char *end;
            long n = strtol(value, &end, 10);
            if (*end) continue;
            if (ulimit_items[k].kind == 1) {
                if (n < -20) n = -20;
                if (n > 19) n = 19;
                v = (rlim_t)(20 - n);
            } else {
                if (n < 0) continue;
                v = ulimit_items[k].kind == 2 ? (rlim_t)n * 1024 : (rlim_t)n;
            }
        }
        for (int w = 0; w < 2; w++)
            if ((w ? hard : soft) && rank >= s->rank[k][w]) {
                s->rank[k][w] = rank;
                s->val[k][w] = v;
            }
    }
    fclose(f);
}

static int ulimit_conf(const struct dirent *e)
{
    size_t n = strlen(e->d_name);
    return e->d_name[0] != '.' && n > 5 && !strcmp(e->d_name + n - 5, ".conf");
}

/* Set the limits the files give `user` (in `groups`); 0, or -1 if one of
 * them could not be set (the others are). */
static int apply_user_limits(const char *user, const gid_t *groups, int ngroups)
{
    struct ulimit_set s;
    memset(&s, 0, sizeof s);
    ulimit_file(&s, "/etc/security/limits.conf", user, groups, ngroups);
    struct dirent **names;
    int n = scandir("/etc/security/limits.d", &names, ulimit_conf, alphasort);
    for (int i = 0; i < n; i++) {
        char path[300];
        snprintf(path, sizeof path, "/etc/security/limits.d/%s", names[i]->d_name);
        ulimit_file(&s, path, user, groups, ngroups);
        free(names[i]);
    }
    if (n >= 0) free(names);
    int r = 0;
    for (size_t k = 0; k < ULIMIT_N; k++) {
        if (!s.rank[k][0] && !s.rank[k][1]) continue;
        struct rlimit rl;
        if (getrlimit(ulimit_items[k].res, &rl) < 0) continue;
        if (s.rank[k][1]) rl.rlim_max = s.val[k][1];
        if (s.rank[k][0]) rl.rlim_cur = s.val[k][0];
        if (rl.rlim_cur > rl.rlim_max) rl.rlim_cur = rl.rlim_max;
        if (setrlimit(ulimit_items[k].res, &rl) < 0) r = -1;
    }
    return r;
}

/* The same for a user by name and primary group, its groups from
 * /etc/group (as initgroups finds them). */
static int apply_user_limits_for(const char *user, gid_t gid)
{
    gid_t groups[64];
    int ngroups = 64;
    if (getgrouplist(user, gid, groups, &ngroups) < 0) ngroups = 64;
    return apply_user_limits(user, groups, ngroups);
}

#endif
