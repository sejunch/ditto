/*
 * jobs.c: the job table.
 *
 * A job is one pipeline (or one background list) and the processes in
 * it.  Jobs sit in a deck with the current job (%+) at the front and the
 * previous one (%-) behind it: starting or stopping a job pushes it to
 * the front, the way Ditto's decks put the most urgent item first.
 *
 * With job control on, each job has its own process group, and the
 * terminal is handed to a foreground job and taken back when it stops or
 * ends.  Without it (scripts), the processes stay in the shell's group
 * and are signalled one by one.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include "sh.h"

enum jstate { J_RUNNING, J_STOPPED, J_DONE };

struct proc {
    pid_t pid;
    int status;             /* wait status */
    bool done, stopped;
};

struct job {
    struct deck_node node;
    int id;
    char *text;
    pid_t pgid;
    struct proc *procs;
    int nprocs;
    bool background;
    bool foreground_now;    /* being waited for in the foreground */
    enum jstate state;
    bool changed;           /* state changed since the user was told */
    struct termios tmodes;  /* the job's terminal modes when it stopped */
    bool have_tmodes;
};

static struct deck jobs = DECK_INIT(jobs);

int status_of(int w)
{
    if (WIFEXITED(w)) return WEXITSTATUS(w);
    if (WIFSIGNALED(w)) return 128 + WTERMSIG(w);
    if (WIFSTOPPED(w)) return 128 + WSTOPSIG(w);
    return 0;
}

void jobs_init(void)
{
    deck_init(&jobs);
}

static int next_id(void)
{
    for (int id = 1;; id++) {
        bool used = false;
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &jobs) {
            if (deck_entry(pos, struct job, node)->id == id) { used = true; break; }
        }
        if (!used) return id;
    }
}

struct job *job_new(const char *text, bool background)
{
    struct job *j = xzalloc(sizeof *j);
    j->id = next_id();
    j->text = xstrdup(text ? text : "");
    j->background = background;
    j->state = J_RUNNING;
    deck_push_front(&jobs, &j->node);
    return j;
}

void job_add_proc(struct job *j, pid_t pid)
{
    j->procs = xrealloc(j->procs, (size_t)(j->nprocs + 1) * sizeof *j->procs);
    memset(&j->procs[j->nprocs], 0, sizeof j->procs[0]);
    j->procs[j->nprocs].pid = pid;
    j->nprocs++;
    if (!j->pgid) j->pgid = pid;
}

pid_t job_pgid(struct job *j)
{
    return j->pgid;
}

static void job_free(struct job *j)
{
    if (deck_node_linked(&j->node)) deck_remove(&jobs, &j->node);
    free(j->text);
    free(j->procs);
    free(j);
}

void jobs_forget_all(void)
{
    struct deck_node *n;
    while ((n = deck_pop_front(&jobs))) {
        struct job *j = deck_entry(n, struct job, node);
        free(j->text);
        free(j->procs);
        free(j);
    }
}

static void update_state(struct job *j)
{
    bool all_done = true, any_stopped = false;
    for (int i = 0; i < j->nprocs; i++) {
        if (!j->procs[i].done) all_done = false;
        if (j->procs[i].stopped && !j->procs[i].done) any_stopped = true;
    }
    enum jstate s = all_done ? J_DONE : any_stopped ? J_STOPPED : J_RUNNING;
    if (s != j->state) {
        j->state = s;
        j->changed = true;
    }
}

/* Record a wait status for pid in whichever job owns it. */
static void record(pid_t pid, int w)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &jobs) {
        struct job *j = deck_entry(pos, struct job, node);
        for (int i = 0; i < j->nprocs; i++) {
            struct proc *p = &j->procs[i];
            if (p->pid != pid) continue;
            if (WIFSTOPPED(w)) {
                p->stopped = true;
                p->status = w;
            } else if (WIFCONTINUED(w)) {
                p->stopped = false;
            } else {
                p->done = true;
                p->stopped = false;
                p->status = w;
            }
            update_state(j);
            return;
        }
    }
}

void jobs_reap(bool block)
{
    for (;;) {
        int w;
        pid_t pid = waitpid(-1, &w, (block ? 0 : WNOHANG) | WUNTRACED | WCONTINUED);
        if (pid <= 0) return;
        record(pid, w);
        block = false;
    }
}

static int job_status(struct job *j)
{
    if (j->nprocs == 0) return 0;
    int st = status_of(j->procs[j->nprocs - 1].status);
    if (sh.opt_pipefail)
        for (int i = j->nprocs - 1; i >= 0; i--) {
            int s = status_of(j->procs[i].status);
            if (s) { st = s; break; }
        }
    return st;
}

static char mark(struct job *j)
{
    struct deck_node *f = deck_front(&jobs);
    if (f == &j->node) return '+';
    if (f && f->next == &j->node) return '-';
    return ' ';
}

static const char *state_text(struct job *j)
{
    if (j->state == J_RUNNING) return TR("실행 중", "Running");
    if (j->state == J_STOPPED) return TR("정지됨", "Stopped");
    int w = j->procs[j->nprocs - 1].status;
    if (WIFSIGNALED(w)) return sig_describe(WTERMSIG(w));
    static char buf[64];
    int st = job_status(j);
    if (st == 0) return TR("완료", "Done");
    snprintf(buf, sizeof buf, TR("종료(%d)", "Exit %d"), st);
    return buf;
}

/* Spaces that make s fill `cols` terminal columns (Hangul is two wide). */
static int pad_to(const char *s, int cols)
{
    int w = str_width(s, strlen(s));
    return w < cols ? cols - w : 0;
}

static void print_job(struct job *j, bool long_fmt)
{
    if (long_fmt) {
        for (int i = 0; i < j->nprocs; i++) {
            if (i == 0) printf("[%d]%c %5d %s%*s %s\n", j->id, mark(j), (int)j->procs[i].pid, state_text(j),
                               pad_to(state_text(j), 10), "", j->text);
            else printf("      %5d\n", (int)j->procs[i].pid);
        }
    } else {
        printf("[%d]%c  %s%*s %s%s\n", j->id, mark(j), state_text(j), pad_to(state_text(j), 10), "", j->text,
               j->state == J_RUNNING ? " &" : "");
    }
}

static void take_terminal_back(struct job *j)
{
    if (!sh.opt_monitor || sh.tty_fd < 0) return;
    if (j && j->state == J_STOPPED && tcgetattr(sh.tty_fd, &j->tmodes) == 0) j->have_tmodes = true;
    tcsetpgrp(sh.tty_fd, sh.pgid);
}

int job_wait_fg(struct job *j)
{
    j->foreground_now = true;
    j->background = false;
    while (j->state == J_RUNNING) {
        int w;
        pid_t pid = waitpid(sh.opt_monitor ? -j->pgid : -1, &w, WUNTRACED);
        if (pid < 0) {
            if (errno == EINTR) continue;
            if (errno == ECHILD) {
                /* nothing left: everything we started has been reaped */
                for (int i = 0; i < j->nprocs; i++) j->procs[i].done = true;
                update_state(j);
                break;
            }
            break;
        }
        record(pid, w);
    }
    j->foreground_now = false;
    take_terminal_back(j);
    if (j->state == J_STOPPED) {
        /* the current job is the front of the deck */
        if (deck_node_linked(&j->node)) deck_remove(&jobs, &j->node);
        deck_push_front(&jobs, &j->node);
        if (sh.interactive) {
            fputc('\n', stderr);
            fflush(stderr);
            print_job(j, false);
            fflush(stdout);
        }
        j->changed = false;
        int stopsig = SIGTSTP;
        for (int i = 0; i < j->nprocs; i++)
            if (j->procs[i].stopped && WIFSTOPPED(j->procs[i].status)) stopsig = WSTOPSIG(j->procs[i].status);
        return 128 + stopsig;
    }
    int st = job_status(j);
    if (sh.interactive) {
        int w = j->procs[j->nprocs - 1].status;
        if (WIFSIGNALED(w)) {
            int sig = WTERMSIG(w);
            if (sig == SIGINT) fputc('\n', stderr);
            else if (sig != SIGPIPE) fprintf(stderr, "%s%s\n", sig_describe(sig), WCOREDUMP(w) ? TR(" (코어 덤프)", " (core dumped)") : "");
        }
    }
    job_free(j);
    return st;
}

void job_background(struct job *j)
{
    j->background = true;
    if (sh.interactive) {
        fprintf(stderr, "[%d] %d\n", j->id, (int)j->procs[j->nprocs - 1].pid);
        fflush(stderr);
    }
}

void jobs_notify(void)
{
    jobs_reap(false);
    struct deck_node *pos, *tmp;
    deck_for_each_reverse(pos, tmp, &jobs) {
        struct job *j = deck_entry(pos, struct job, node);
        if (j->foreground_now) continue;
        if (j->state == J_DONE) {
            if (sh.interactive && j->background) print_job(j, false);
            job_free(j);
        } else if (j->changed && sh.interactive) {
            print_job(j, false);
            j->changed = false;
        }
    }
    fflush(stdout);
}

struct job *job_find(const char *spec, bool quiet)
{
    struct job *found = NULL;
    struct deck_node *pos, *tmp;
    if (!spec || strcmp(spec, "%%") == 0 || strcmp(spec, "%+") == 0 || strcmp(spec, "%") == 0) {
        struct deck_node *f = deck_front(&jobs);
        found = f ? deck_entry(f, struct job, node) : NULL;
    } else if (strcmp(spec, "%-") == 0) {
        struct deck_node *f = deck_front(&jobs);
        if (f && f->next != &jobs.head) found = deck_entry(f->next, struct job, node);
    } else if (spec[0] == '%' && spec[1] >= '0' && spec[1] <= '9') {
        int id = atoi(spec + 1);
        deck_for_each(pos, tmp, &jobs) {
            struct job *j = deck_entry(pos, struct job, node);
            if (j->id == id) found = j;
        }
    } else if (spec[0] == '%') {
        bool contains = spec[1] == '?';
        const char *want = spec + 1 + contains;
        deck_for_each(pos, tmp, &jobs) {
            struct job *j = deck_entry(pos, struct job, node);
            bool hit = contains ? strstr(j->text, want) != NULL : strncmp(j->text, want, strlen(want)) == 0;
            if (hit && !found) found = j;
        }
    } else {
        pid_t pid = (pid_t)atoi(spec);
        deck_for_each(pos, tmp, &jobs) {
            struct job *j = deck_entry(pos, struct job, node);
            for (int i = 0; i < j->nprocs; i++)
                if (j->procs[i].pid == pid) found = j;
        }
    }
    if (!found && !quiet)
        sh_error(TR("%s: 그런 작업이 없습니다", "%s: no such job"), spec ? spec : "%%");
    return found;
}

int job_kill(struct job *j, int sig)
{
    if (sh.opt_monitor && j->pgid) return kill(-j->pgid, sig);
    int r = 0;
    for (int i = 0; i < j->nprocs; i++)
        if (!j->procs[i].done && kill(j->procs[i].pid, sig) < 0) r = -1;
    return r;
}

static void continue_job(struct job *j)
{
    for (int i = 0; i < j->nprocs; i++) j->procs[i].stopped = false;
    j->state = J_RUNNING;
    j->changed = false;
    job_kill(j, SIGCONT);
}

int job_fg(struct job *j)
{
    if (!sh.opt_monitor) {
        sh_error(TR("fg: 작업 제어가 꺼져 있습니다", "fg: no job control"));
        return 1;
    }
    printf("%s\n", j->text);
    fflush(stdout);
    if (sh.tty_fd >= 0) {
        if (j->have_tmodes) tcsetattr(sh.tty_fd, TCSADRAIN, &j->tmodes);
        tcsetpgrp(sh.tty_fd, j->pgid);
    }
    continue_job(j);
    return job_wait_fg(j);
}

int job_bg(struct job *j)
{
    if (!sh.opt_monitor) {
        sh_error(TR("bg: 작업 제어가 꺼져 있습니다", "bg: no job control"));
        return 1;
    }
    continue_job(j);
    j->background = true;
    printf("[%d]%c %s &\n", j->id, mark(j), j->text);
    fflush(stdout);
    return 0;
}

void jobs_print(bool long_fmt, bool pids_only, const char *spec)
{
    jobs_reap(false);
    struct deck_node *pos, *tmp;
    deck_for_each_reverse(pos, tmp, &jobs) {
        struct job *j = deck_entry(pos, struct job, node);
        if (j->foreground_now) continue;
        if (spec && job_find(spec, true) != j) continue;
        if (pids_only) printf("%d\n", (int)j->pgid);
        else print_job(j, long_fmt);
        j->changed = false;
        if (j->state == J_DONE) job_free(j);
    }
    fflush(stdout);
}

int jobs_count_running(void)
{
    int n = 0;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &jobs) {
        struct job *j = deck_entry(pos, struct job, node);
        if (j->state != J_DONE) n++;
    }
    return n;
}

/* Wait for every background job.  A trapped signal interrupts the wait. */
int jobs_wait_all(void)
{
    for (;;) {
        bool left = false;
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &jobs) {
            struct job *j = deck_entry(pos, struct job, node);
            if (j->state == J_RUNNING) left = true;
        }
        if (!left) break;
        int w;
        pid_t pid = waitpid(-1, &w, 0);
        if (pid < 0) {
            if (errno == EINTR) {
                if (any_pending) {
                    for (int s = 1; s < NSIG; s++)
                        if (pending_sigs[s]) return 128 + s;
                }
                continue;
            }
            break;
        }
        record(pid, w);
    }
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &jobs) {
        struct job *j = deck_entry(pos, struct job, node);
        if (j->state == J_DONE) job_free(j);
    }
    return 0;
}

int jobs_wait_spec(const char *spec, bool *found)
{
    struct job *j = job_find(spec, true);
    *found = j != NULL;
    if (!j) return 127;
    while (j->state == J_RUNNING) {
        int w;
        pid_t pid = waitpid(-1, &w, 0);
        if (pid < 0) {
            if (errno == EINTR) {
                if (any_pending)
                    for (int s = 1; s < NSIG; s++)
                        if (pending_sigs[s]) return 128 + s;
                continue;
            }
            break;
        }
        record(pid, w);
    }
    int st = j->state == J_STOPPED ? 128 + SIGTSTP : job_status(j);
    if (spec[0] != '%') {
        /* `wait pid`: the status of that process */
        pid_t pid = (pid_t)atoi(spec);
        for (int i = 0; i < j->nprocs; i++)
            if (j->procs[i].pid == pid && j->procs[i].done) st = status_of(j->procs[i].status);
    }
    if (j->state == J_DONE) job_free(j);
    return st;
}
