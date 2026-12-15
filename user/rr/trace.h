/*
 * trace.h: reading and writing .drr traces in user space (ditto-rr).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_RR_TRACE_H
#define DITTO_RR_TRACE_H

#include <stddef.h>
#include <stdint.h>
#include <ditto/rr.h>

#define SYS_ditto_rr 1000

struct trace {
    uint8_t *data;              /* the whole file */
    size_t size;
    struct drr_header *hdr;
    const char *path;           /* program */
    char **argv, **envp;        /* NULL terminated */
    size_t first, end;          /* offsets of the first event and past the last */
    const struct drr_end *fin;  /* DRR_END, or NULL if the recording was cut */
    uint64_t nevents;
    uint64_t tsc_hz;
};

/* Load and check a trace; prints a Korean message and returns -1 on error. */
int trace_load(const char *file, struct trace *t);
void trace_free(struct trace *t);

/* The event at off (no checks beyond trace_load's). */
static inline const struct drr_event *trace_ev(const struct trace *t, size_t off)
{
    return (const struct drr_event *)(t->data + off);
}

uint32_t crc32c(uint32_t crc, const void *buf, size_t len);
int file_crc(const char *path, uint32_t *crc, uint64_t *size);

const char *sys_name(uint64_t nr);
const char *sig_name(int sig);

/* Human sizes and wait statuses, in Korean. */
void fmt_size(char *buf, size_t len, uint64_t n);
void fmt_status(char *buf, size_t len, int status);

#endif
