/*
 * linux-glibc.h: included before anything else into every file of
 * winrun-linux (the Makefile's -include), so that the program runs on the
 * glibc of Ditto's root disk, whichever newer glibc it was built against.
 *
 * strtol and the scanf family keep their names of old: since glibc 2.38
 * _GNU_SOURCE asks for C23's (__isoc23_strtol and the like, GLIBC_2.38),
 * which differ only in reading a 0b prefix, and nothing here reads one.
 *
 * Every other call is bound to the newest version of its function at or
 * below the root's glibc (DITTO_ROOT_GLIBC in the Makefile): GLIBC_PINS_H,
 * made by tools/glibcver.c from the build machine's own libc.so.6 and
 * libm.so.6.  The Makefile checks the linked program the same way.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_LINUX_GLIBC_H
#define DITTO_LINUX_GLIBC_H

#include <features.h>

#undef __GLIBC_USE_C2X_STRTOL
#define __GLIBC_USE_C2X_STRTOL 0
#undef __GLIBC_USE_C23_STRTOL
#define __GLIBC_USE_C23_STRTOL 0

#include GLIBC_PINS_H

#endif
