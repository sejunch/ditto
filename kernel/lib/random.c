/*
 * random.c: ChaCha20-based random number generator.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/random.h>
#include <kernel/spinlock.h>
#include <kernel/time.h>
#include <arch/cpu.h>
#include <lib/string.h>

#define ROTL(a, b) (((a) << (b)) | ((a) >> (32 - (b))))
#define QR(a, b, c, d) (a += b, d ^= a, d = ROTL(d, 16), \
                        c += d, b ^= c, b = ROTL(b, 12), \
                        a += b, d ^= a, d = ROTL(d, 8),  \
                        c += d, b ^= c, b = ROTL(b, 7))

void chacha20_block(const uint32_t key[8], uint32_t counter, const uint32_t nonce[3],
                    uint8_t out[64])
{
    uint32_t in[16] = {
        0x61707865, 0x3320646e, 0x79622d32, 0x6b206574,
        key[0], key[1], key[2], key[3], key[4], key[5], key[6], key[7],
        counter, nonce[0], nonce[1], nonce[2],
    };
    uint32_t x[16];
    memcpy(x, in, sizeof x);
    for (int i = 0; i < 10; i++) {
        QR(x[0], x[4], x[8], x[12]);
        QR(x[1], x[5], x[9], x[13]);
        QR(x[2], x[6], x[10], x[14]);
        QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]);
        QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8], x[13]);
        QR(x[3], x[4], x[9], x[14]);
    }
    for (int i = 0; i < 16; i++) {
        uint32_t v = x[i] + in[i];
        out[4 * i + 0] = (uint8_t)v;
        out[4 * i + 1] = (uint8_t)(v >> 8);
        out[4 * i + 2] = (uint8_t)(v >> 16);
        out[4 * i + 3] = (uint8_t)(v >> 24);
    }
}

static spinlock_t rng_lock = SPINLOCK_INIT("random");
static uint32_t rng_key[8];
static uint32_t rng_nonce[3];
static uint64_t rng_generation;

static bool hw_random(uint64_t *v)
{
    for (int tries = 0; tries < 10; tries++) {
        uint8_t ok;
        if (cpu_features.rdseed)
            __asm__ volatile("rdseed %0; setc %1" : "=r"(*v), "=qm"(ok));
        else if (cpu_features.rdrand)
            __asm__ volatile("rdrand %0; setc %1" : "=r"(*v), "=qm"(ok));
        else
            return false;
        if (ok) return true;
    }
    return false;
}

/* key ^= first 32 bytes of ChaCha20(key, data) — a one-way mix. */
static void mix_locked(const void *data, size_t len)
{
    const uint8_t *p = data;
    while (len) {
        uint32_t block[16] = { 0 };
        size_t n = len < 32 ? len : 32;
        memcpy(block, p, n);
        uint32_t nonce[3] = { block[0] ^ rng_nonce[0], block[1] ^ rng_nonce[1],
                              block[2] ^ rng_nonce[2] };
        uint32_t k[8];
        for (int i = 0; i < 8; i++) k[i] = rng_key[i] ^ block[i];
        uint8_t out[64];
        chacha20_block(k, (uint32_t)rng_generation++, nonce, out);
        memcpy(rng_key, out, 32);
        memcpy(rng_nonce, out + 32, 12);
        memset(out, 0, sizeof out);
        p += n;
        len -= n;
    }
}

void random_mix(const void *data, size_t len)
{
    uint64_t f = spin_lock_irqsave(&rng_lock);
    mix_locked(data, len);
    spin_unlock_irqrestore(&rng_lock, f);
}

void random_init(void)
{
    uint64_t seed[8];
    for (int i = 0; i < 8; i++) {
        if (!hw_random(&seed[i])) seed[i] = 0;
        seed[i] ^= rdtsc() * 0x9E3779B97F4A7C15ull;
        /* Jitter: the low bits of how long a short busy loop takes. */
        uint64_t t0 = rdtsc();
        for (volatile int j = 0; j < 100 + (int)(t0 & 63); j++) { }
        seed[i] ^= (rdtsc() - t0) << 32;
    }
    struct timespec_k ts;
    clock_realtime(&ts);
    uint64_t f = spin_lock_irqsave(&rng_lock);
    mix_locked(seed, sizeof seed);
    mix_locked(&ts, sizeof ts);
    spin_unlock_irqrestore(&rng_lock, f);
    memset(seed, 0, sizeof seed);
}

void get_random_bytes(void *buf, size_t len)
{
    uint8_t *p = buf;
    uint64_t f = spin_lock_irqsave(&rng_lock);
    uint32_t counter = 1;
    while (len) {
        uint8_t out[64];
        chacha20_block(rng_key, counter++, rng_nonce, out);
        size_t n = len < 64 ? len : 64;
        memcpy(p, out, n);
        memset(out, 0, sizeof out);
        p += n;
        len -= n;
    }
    /* Fast key erasure: block 0 becomes the next key, never output. */
    uint8_t next[64];
    chacha20_block(rng_key, 0, rng_nonce, next);
    memcpy(rng_key, next, 32);
    memcpy(rng_nonce, next + 32, 12);
    memset(next, 0, sizeof next);
    spin_unlock_irqrestore(&rng_lock, f);
}

uint64_t get_random_u64(void)
{
    uint64_t v;
    get_random_bytes(&v, sizeof v);
    return v;
}
