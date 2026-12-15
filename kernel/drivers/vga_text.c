/*
 * vga_text.c: the 80x25 VGA text screen as a term backend.
 *
 * Used when the loader left the machine in text mode (QEMU -kernel, or
 * GRUB without a graphics mode).  Cells hold code page 437 glyphs, so
 * Unicode is narrowed to the characters CP437 has; anything else (Hangul
 * included) shows as a box.  The framebuffer screen has no such limit.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/term.h>
#include <kernel/mm.h>
#include <arch/io.h>
#include <lib/string.h>

#define VGA_COLS 80
#define VGA_ROWS 25
#define VGA_PHYS 0xB8000

/* ANSI color order -> VGA palette order. */
static const uint8_t ansi_to_vga[16] = {
    0, 4, 2, 6, 1, 5, 3, 7, 8, 12, 10, 14, 9, 13, 11, 15,
};

/* Unicode -> CP437 for the 128 high glyphs. */
static const uint16_t cp437_high[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7,
    0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
    0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9,
    0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
    0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA,
    0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
    0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
    0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B,
    0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4,
    0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
    0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248,
    0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0,
};

static uint8_t to_cp437(uint32_t ch)
{
    if (ch >= 0x20 && ch < 0x7F) return (uint8_t)ch;
    for (int i = 0; i < 128; i++)
        if (cp437_high[i] == ch) return (uint8_t)(0x80 + i);
    if (ch >= 0xAC00 && ch <= 0xD7A3) return 0xFE;  /* Hangul: a box */
    return '?';
}

static volatile uint16_t *cells(void)
{
    return (volatile uint16_t *)phys_to_virt(VGA_PHYS);
}

static void vga_put(struct screen *s, int x, int y, uint32_t ch, struct cell_attr a, int width)
{
    (void)s;
    uint8_t attr = (uint8_t)(ansi_to_vga[a.bg & 15] << 4 | ansi_to_vga[a.fg & 15]);
    /* Bright backgrounds would mean "blink" on real VGA: clamp them. */
    attr &= 0x7F;
    cells()[y * VGA_COLS + x] = (uint16_t)(attr << 8 | to_cp437(ch));
    if (width == 2) cells()[y * VGA_COLS + x + 1] = (uint16_t)(attr << 8 | ' ');
}

static void vga_move_rows(struct screen *s, int dst, int src, int n)
{
    (void)s;
    volatile uint16_t *c = cells();
    memmove((void *)(c + dst * VGA_COLS), (const void *)(c + src * VGA_COLS),
            (size_t)n * VGA_COLS * sizeof(uint16_t));
}

static void vga_cursor(struct screen *s, int x, int y, bool visible, int width)
{
    (void)width;
    if (!visible) {
        outb(0x3D4, 0x0A);
        outb(0x3D5, 0x20);  /* cursor disable bit */
        return;
    }
    outb(0x3D4, 0x0A);
    outb(0x3D5, s->cursor_tall ? 8 : 14);   /* 14..15 an underline, 8..15 tall */
    outb(0x3D4, 0x0B);
    outb(0x3D5, 15);
    uint16_t pos = (uint16_t)(y * VGA_COLS + x);
    outb(0x3D4, 0x0F);
    outb(0x3D5, (uint8_t)pos);
    outb(0x3D4, 0x0E);
    outb(0x3D5, (uint8_t)(pos >> 8));
}

static struct screen vga_screen = {
    .cols = VGA_COLS,
    .rows = VGA_ROWS,
    .put = vga_put,
    .move_rows = vga_move_rows,
    .cursor = vga_cursor,
};

struct screen *vga_text_screen(void)
{
    return &vga_screen;
}
