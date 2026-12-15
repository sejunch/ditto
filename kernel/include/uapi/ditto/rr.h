/*
 * ditto/rr.h: the record/replay interface shared by the kernel and the
 * ditto-rr tool.  Kernel and user space both include this one file, so the
 * trace format cannot drift between them.
 *
 * A trace (.drr) is a header written by ditto-rr, then a stream of events
 * written by the kernel while the program runs.  Every value is little
 * endian and every event is a multiple of 8 bytes long.
 *
 *   struct drr_header, then the program path, argv and envp strings
 *   (each NUL terminated), padded to 8 bytes: hdr_size bytes in all.
 *   struct drr_event ... (kernel), ending with DRR_END.
 *
 * The full description is in docs/record-replay.md.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_UAPI_RR_H
#define DITTO_UAPI_RR_H

#if !__STDC_HOSTED__          /* the kernel is built freestanding */
#include <kernel/types.h>
#else
#include <stdint.h>
#endif

#define DRR_MAGIC       "DITTORR1"
#define DRR_VERSION     1

struct drr_header {
    char magic[8];          /* DRR_MAGIC, no NUL */
    uint32_t version;       /* DRR_VERSION */
    uint32_t hdr_size;      /* this struct + strings, multiple of 8 */
    uint32_t argc, envc;
    uint32_t flags;         /* DRR_HF_* */
    uint32_t exe_crc;       /* crc32c of the program file when recorded */
    uint64_t exe_size;
    uint64_t start_ns;      /* wall-clock time the recording began */
    char cwd[256];          /* working directory of the recording */
    /* char path[], argv[argc][], envp[envc][] follow */
};

/* Event types. */
enum {
    DRR_BEGIN = 1,      /* first event: the recorded thread's id */
    DRR_SYSCALL = 2,    /* a system call, its result and what it wrote */
    DRR_SIGNAL = 3,     /* a signal handed to the program */
    DRR_RDTSC = 4,      /* a time-stamp counter read */
    DRR_RANDOM = 5,     /* the 16 AT_RANDOM bytes of an execve */
    DRR_START = 6,      /* a new thread starts running */
    DRR_END = 7,        /* last event: how the program ended */
};

struct drr_event {
    uint32_t type;
    uint32_t tid;           /* recorded thread id */
    uint32_t size;          /* whole event, header included, multiple of 8 */
    uint32_t flags;
};

struct drr_begin {
    struct drr_event h;
    uint64_t tsc_hz;        /* time-stamp counter rate when recorded (0: unknown) */
};

/* DRR_SYSCALL, followed by nwrites records. */
struct drr_syscall {
    struct drr_event h;
    uint64_t nr;
    uint64_t args[6];
    int64_t ret;
    uint32_t nwrites;
    uint32_t pad;
};

/* One stretch of user memory the kernel wrote during a system call;
 * len bytes of data follow, padded to 8. */
struct drr_write {
    uint64_t addr;
    uint32_t len;
    uint32_t pad;
};

#define DRR_SIGINFO_SIZE 128

/* DRR_SYSCALL: h.flags says a write went to the recording's own standard
 * output or error, which a replay shows again (ditto-rr replay). */
#define DRR_SYS_OUT 1u
#define DRR_SYS_ERR 2u

/* DRR_SIGNAL: h.flags & DRR_SIG_SYNC means the program caused it itself
 * (a fault); replay expects the same fault rather than injecting it. */
#define DRR_SIG_SYNC 1u
struct drr_signal {
    struct drr_event h;
    uint32_t sig;
    uint32_t pad;
    uint8_t info[DRR_SIGINFO_SIZE];
};

/* DRR_RDTSC: h.flags & DRR_TSC_P means RDTSCP (aux in ECX). */
#define DRR_TSC_P 1u
struct drr_rdtsc {
    struct drr_event h;
    uint64_t value;
    uint64_t rip;
};

struct drr_random {
    struct drr_event h;
    uint8_t bytes[16];
};

/* DRR_START: h.flags & DRR_START_PROC means a new process, not a thread. */
#define DRR_START_PROC 1u
struct drr_start {
    struct drr_event h;
    uint32_t parent_tid;
    uint32_t pad;
};

/* DRR_END: how the recorded process ended. */
#define DRR_END_EXITED  0       /* status is the wait status */
#define DRR_END_KILLED  1       /* stopped from outside before it finished */
struct drr_end {
    struct drr_event h;
    int32_t status;         /* wait status (as wait4 reports it) */
    uint32_t how;
    uint64_t events;        /* events before this one */
};

/* ditto_rr(op, arg1, arg2, arg3): system call 1000. */
enum {
    DRR_OP_RECORD = 1,      /* (fd, flags): record from the next execve, append to fd */
    DRR_OP_REPLAY = 2,      /* (fd, flags): replay the trace read from fd at the next execve */
    DRR_OP_RESULT = 3,      /* (buf, len): the last replay's result as text */
    DRR_OP_TSC_HZ = 4,      /* (): the time-stamp counter rate */
};

/* DRR_OP_REPLAY flags */
#define DRR_REPLAY_ECHO 1u      /* also write the program's output to fds 1 and 2 */

/* Exit status of a replay that stopped because the program did something
 * the recording did not: 125, as a wait status (125 << 8). */
#define DRR_DIVERGED_EXIT 125

/* ---- debugging a replay (ptrace extensions, kernel/proc/ptrace.c) ---- */

/* PTRACE_DITTO_STATE: data points to a struct drr_state, filled with the
 * replay's position (events replayed so far), the stopped thread's id in
 * the recording and a hash of its whole user state.  Between two events,
 * (rip, hash) names one moment of the replay.  addr DRR_STATE_NOHASH
 * skips the hash, which reads all of the program's memory. */
#define PTRACE_DITTO_STATE  0x4d00
struct drr_state {
    uint64_t event;
    uint64_t hash;
    uint32_t tid;           /* recorded thread id; 0 if not a replay */
    uint32_t pad;
};
#define DRR_STATE_NOHASH 1
/* PTRACE_DITTO_STOPAT: stop (SIGTRAP, si_code DRR_TRAP_EVENT) as soon as
 * the replay has replayed `data` events; 0 cancels. */
#define PTRACE_DITTO_STOPAT 0x4d01
/* PTRACE_DITTO_WATCH: stop (SIGTRAP, si_code DRR_TRAP_WRITE, si_addr the
 * address) when a replayed system call writes into [addr, addr + data);
 * data 0 cancels.  Writes by the program itself are watched with the
 * debug registers. */
#define PTRACE_DITTO_WATCH  0x4d02
/* PTRACE_DITTO_ECHO: show recorded output (as DRR_REPLAY_ECHO does) only
 * for events from index `data` on, so that a debugger going back and forth
 * shows each line once; ~0 shows none. */
#define PTRACE_DITTO_ECHO   0x4d03

#define DRR_TRAP_EVENT 0x4401
#define DRR_TRAP_WRITE 0x4402

#endif
