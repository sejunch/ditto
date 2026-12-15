/*
 * tool.h: pieces of ditto-rr shared between its commands.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_RR_TOOL_H
#define DITTO_RR_TOOL_H

#include "trace.h"
#include <stdint.h>
#include <sys/types.h>

/* Start the recorded program under replay; returns the child's pid. */
int start_replay(const struct trace *t, const char *file, uint32_t flags);
/* Refuse (unless force) when the program file changed since recording. */
int check_program(const struct trace *t, int force);
/* One line for the event at pos. */
void print_event(const struct trace *t, size_t pos, uint64_t index);

int cmd_debug(int argc, char **argv);

#endif
