/* crc32c.h: CRC-32C (Castagnoli), the checksum of DittoFS.  The same
 * source builds in the kernel and in the user tools.
 * SPDX-License-Identifier: MIT */
#ifndef LIB_CRC32C_H
#define LIB_CRC32C_H

#include <stddef.h>
#include <stdint.h>

/* crc32c(0, p, n) is the standard CRC-32C of p; pass a previous result
 * as crc to continue over more data. */
uint32_t crc32c(uint32_t crc, const void *p, size_t n);

#endif
