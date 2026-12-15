/* crc32c.c: CRC-32C with a 256-entry table built on first use.
 * crc32c(0, "123456789", 9) == 0xE3069283.
 * SPDX-License-Identifier: MIT */
#include <lib/crc32c.h>

static uint32_t table[256];
static int table_ready;

static void build(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1) ? (c >> 1) ^ 0x82F63B78u : c >> 1;
        table[i] = c;
    }
    table_ready = 1;
}

uint32_t crc32c(uint32_t crc, const void *p, size_t n)
{
    if (!table_ready) build();
    const uint8_t *s = p;
    crc = ~crc;
    while (n--) crc = table[(crc ^ *s++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}
