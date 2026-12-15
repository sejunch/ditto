/*
 * random.h: the kernel's random number generator.
 *
 * A ChaCha20 stream keyed from the CPU's hardware generator (RDSEED or
 * RDRAND when present) mixed with TSC jitter, re-keyed after every
 * request (fast key erasure), so earlier output cannot be recovered from
 * the current state.
 *
 * Note for record/replay: user programs only ever see these bytes through
 * copy_to_user (getrandom, /dev/urandom), so a recording captures them
 * and a replay feeds the same bytes back.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_RANDOM_H
#define KERNEL_RANDOM_H

#include <kernel/types.h>

void random_init(void);
void get_random_bytes(void *buf, size_t len);
uint64_t get_random_u64(void);
/* Mix event data (interrupt timing, device data) into the pool. */
void random_mix(const void *data, size_t len);
/* ChaCha20 block function, exposed for tests (RFC 8439 2.3.2 vector). */
void chacha20_block(const uint32_t key[8], uint32_t counter, const uint32_t nonce[3],
                    uint8_t out[64]);

#endif
