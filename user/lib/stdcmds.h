/*
 * stdcmds.h: echo, printf and test, shared by dsh and ditto-cmd.
 *
 * The program that links stdcmds.c provides the two hooks: which
 * language to speak (dsh reads its own variables, ditto-cmd the
 * environment) and how to print an error (dsh adds "dsh: ").
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_STDCMDS_H
#define DITTO_STDCMDS_H

#include <stdbool.h>

bool stdcmd_korean(void);
void stdcmd_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Each takes argv[0] as its name; test checks for "[" and a final "]". */
int stdcmd_echo(int argc, char **argv);
int stdcmd_printf(int argc, char **argv);
int stdcmd_test(int argc, char **argv);

#endif
