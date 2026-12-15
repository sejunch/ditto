/* format.h: printf-style formatting into a sink.  SPDX-License-Identifier: MIT */
#ifndef LIB_FORMAT_H
#define LIB_FORMAT_H

#include <kernel/types.h>

typedef void (*format_sink)(void *ctx, const char *s, size_t n);

/* Supports %d %i %u %x %X %o %p %s %c %% with flags -+ 0#, width and
 * precision (also *), and length modifiers hh h l ll z t j.  Returns the
 * number of characters produced. */
int vformat(format_sink sink, void *ctx, const char *fmt, va_list ap);

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
int snprintf(char *buf, size_t size, const char *fmt, ...) __printf(3, 4);

#endif
