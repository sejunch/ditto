/*
 * rtc.c: the CMOS real-time clock, read once at boot for the wall clock.
 * SPDX-License-Identifier: MIT
 */
#include <kernel/time.h>
#include <kernel/acpi.h>
#include <kernel/spinlock.h>
#include <arch/io.h>

static spinlock_t cmos_lock = SPINLOCK_INIT("cmos");

static uint8_t cmos_read(uint8_t reg)
{
    outb(0x70, reg | 0x80);         /* keep NMI disabled while selecting */
    return inb(0x71);
}

static bool update_in_progress(void) { return cmos_read(0x0A) & 0x80; }

static void read_raw(uint8_t r[8])
{
    static const uint8_t regs[7] = { 0x00, 0x02, 0x04, 0x07, 0x08, 0x09, 0x32 };
    for (int i = 0; i < 6; i++) r[i] = cmos_read(regs[i]);
    r[6] = acpi.century_reg ? cmos_read(acpi.century_reg) : 0;
    r[7] = cmos_read(0x0B);
}

static int bcd(uint8_t v) { return (v & 0x0F) + (v >> 4) * 10; }

bool rtc_read(struct rtc_time *t)
{
    uint8_t a[8], b[8];
    uint64_t f = spin_lock_irqsave(&cmos_lock);
    /* Read until two consecutive reads agree, outside an update. */
    int tries = 0;
    do {
        while (update_in_progress() && tries < 100000) tries++;
        read_raw(a);
        while (update_in_progress() && tries < 100000) tries++;
        read_raw(b);
    } while (__builtin_memcmp(a, b, sizeof a) != 0 && ++tries < 100000);
    spin_unlock_irqrestore(&cmos_lock, f);

    uint8_t status_b = b[7];
    bool binary = status_b & 0x04, h24 = status_b & 0x02;
    bool pm = b[2] & 0x80;
    uint8_t hour = b[2] & 0x7F;
    int century = b[6];
    if (!binary) {
        t->sec = bcd(b[0]); t->min = bcd(b[1]); t->hour = bcd(hour);
        t->day = bcd(b[3]); t->mon = bcd(b[4]); t->year = bcd(b[5]);
        century = century ? bcd((uint8_t)century) : 0;
    } else {
        t->sec = b[0]; t->min = b[1]; t->hour = hour;
        t->day = b[3]; t->mon = b[4]; t->year = b[5];
    }
    if (!h24) {
        t->hour %= 12;
        if (pm) t->hour += 12;
    }
    t->year += century ? century * 100 : (t->year < 70 ? 2000 : 1900);
    return t->mon >= 1 && t->mon <= 12 && t->day >= 1 && t->day <= 31 &&
           t->hour < 24 && t->min < 60 && t->sec < 61;
}

/* Days from 1970-01-01 to y-m-d (proleptic Gregorian), Howard Hinnant's algorithm. */
static int64_t days_from_civil(int64_t y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

int64_t rtc_to_unix(const struct rtc_time *t)
{
    return days_from_civil(t->year, t->mon, t->day) * 86400 +
           t->hour * 3600 + t->min * 60 + t->sec;
}

void unix_to_rtc(int64_t s, struct rtc_time *t)
{
    int64_t z = (s >= 0 ? s : s - 86399) / 86400;
    int64_t secs = s - z * 86400;
    t->hour = (int)(secs / 3600);
    t->min = (int)(secs / 60 % 60);
    t->sec = (int)(secs % 60);
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    t->day = (int)(doy - (153 * mp + 2) / 5 + 1);
    t->mon = (int)(mp < 10 ? mp + 3 : mp - 9);
    t->year = (int)(yoe + era * 400 + (t->mon <= 2));
}

static void cmos_write(uint8_t reg, uint8_t v)
{
    outb(0x70, reg | 0x80);
    outb(0x71, v);
}

static uint8_t to_bcd(int v) { return (uint8_t)((v / 10) << 4 | (v % 10)); }

/* Set the RTC to t (UTC), in whatever format it keeps: BCD or binary,
 * 12- or 24-hour, as status register B says. */
void rtc_write(const struct rtc_time *t)
{
    uint64_t f = spin_lock_irqsave(&cmos_lock);
    uint8_t b = cmos_read(0x0B);
    bool binary = b & 0x04, h24 = b & 0x02;
    int hour = t->hour;
    uint8_t pm = 0;
    if (!h24) {
        pm = hour >= 12 ? 0x80 : 0;
        hour %= 12;
        if (!hour) hour = 12;
    }
    int year = t->year % 100, century = t->year / 100;
#define ENC(v) (binary ? (uint8_t)(v) : to_bcd(v))
    cmos_write(0x0B, b | 0x80);             /* SET: hold updates while writing */
    cmos_write(0x00, ENC(t->sec));
    cmos_write(0x02, ENC(t->min));
    cmos_write(0x04, (uint8_t)(ENC(hour) | pm));
    cmos_write(0x07, ENC(t->day));
    cmos_write(0x08, ENC(t->mon));
    cmos_write(0x09, ENC(year));
    if (acpi.century_reg) cmos_write(acpi.century_reg, ENC(century));
#undef ENC
    cmos_write(0x0B, b & ~0x80);
    spin_unlock_irqrestore(&cmos_lock, f);
}
