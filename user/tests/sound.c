/*
 * sound: /dev/dsp and /dev/mixer, the Open Sound System interface of the
 * sound cards (AC'97, HD Audio).
 *
 * Without a sound card (plain `make test`) the tests check that there is
 * none and pass.  `make check-sound` boots with QEMU's AC97, and then its
 * HD Audio, recording to a WAV file: these tests then check the calls, and play seven tones the
 * host finds in the recording and measures (tools/soundtest.c):
 *
 *   1. 440 Hz, 48000 Hz 16-bit stereo, written here
 *   2. 300 Hz left and 900 Hz right, 22050 Hz 16-bit stereo, written here
 *   3. 660 Hz, an 11025 Hz 8-bit mono WAV file, by the play command
 *   4. 1000 Hz, by the tone command at 32000 Hz
 *   5. 440 Hz again with the master volume at 50: quieter than tone 1
 *   6. 500 Hz left and 750 Hz right, a 44100 Hz 32-bit float 5.1 WAV by
 *      play, whose LFE and back channels (1200 Hz) play turns away
 *   7. 600 Hz, a 48000 Hz 24-bit mono WAV by play
 *   8. 784 Hz and 9. 392 Hz, by the Windows program wavecheck.exe through
 *      winmm (when the image has it: the build machine had clang)
 *   then a tone through each game sound API, by gamesnd.exe and
 *   gamesnd32.exe (x64 and 32-bit), each saying what it played, and one
 *   more from each while eight of its threads spin ("gamesnd busy"),
 *   with the mixer thread at a real-time priority and then at nice -11
 *
 * Each is 0.4 s long with silence after it.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>

#include "../../kernel/include/uapi/linux/soundcard.h"

static bool have_card(void)
{
    return access("/dev/dsp", F_OK) == 0;
}

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static int open_dsp(int fmt, int ch, int rate)
{
    int fd = open("/dev/dsp", O_WRONLY);
    if (fd < 0) return -1;
    if (ioctl(fd, SNDCTL_DSP_SETFMT, &fmt) < 0 || ioctl(fd, SNDCTL_DSP_CHANNELS, &ch) < 0 ||
        ioctl(fd, SNDCTL_DSP_SPEED, &rate) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool write_all(int fd, const void *buf, size_t n)
{
    const char *b = buf;
    while (n) {
        ssize_t w = write(fd, b, n);
        if (w <= 0) return false;
        b += w;
        n -= (size_t)w;
    }
    return true;
}

/* secs of 16-bit stereo: a sine of fl Hz left and fr Hz right (0: silence) */
static bool write_s16(int fd, int rate, double fl, double fr, double secs, double level)
{
    long n = (long)(secs * rate);
    int16_t *b = malloc((size_t)n * 4);
    if (!b) return false;
    for (long i = 0; i < n; i++) {
        b[2 * i] = fl ? (int16_t)lrint(sin(2 * M_PI * fl * i / rate) * 32767 * level) : 0;
        b[2 * i + 1] = fr ? (int16_t)lrint(sin(2 * M_PI * fr * i / rate) * 32767 * level) : 0;
    }
    bool ok = write_all(fd, b, (size_t)n * 4);
    free(b);
    return ok;
}

static void silence(double secs)
{
    int fd = open_dsp(AFMT_S16_LE, 2, 48000);
    CHECK(fd >= 0);
    if (fd < 0) return;
    CHECK(write_s16(fd, 48000, 0, 0, secs, 0));
    CHECK(ioctl(fd, SNDCTL_DSP_SYNC, 0) == 0);
    close(fd);
}

T(no_card_means_no_device)
{
    if (have_card()) return;
    printf("    (사운드 카드 없음: make check-sound가 카드를 붙여 시험합니다)\n");
    CHECK_ERR(open("/dev/dsp", O_WRONLY), ENOENT);
}

T(defaults_are_the_oss_ones)
{
    if (!have_card()) return;
    int fd = open("/dev/dsp", O_WRONLY);
    CHECK(fd >= 0);
    int v = AFMT_QUERY;
    CHECK(ioctl(fd, SNDCTL_DSP_SETFMT, &v) == 0);
    CHECK_EQ(v, AFMT_U8);
    CHECK(ioctl(fd, SOUND_PCM_READ_RATE, &v) == 0);
    CHECK_EQ(v, 8000);
    CHECK(ioctl(fd, SOUND_PCM_READ_CHANNELS, &v) == 0);
    CHECK_EQ(v, 1);
    CHECK(ioctl(fd, SNDCTL_DSP_GETFMTS, &v) == 0);
    CHECK((v & AFMT_U8) && (v & AFMT_S16_LE));
    CHECK(ioctl(fd, OSS_GETVERSION, &v) == 0);
    CHECK(v >= 0x030000);
    /* one player at a time */
    CHECK_ERR(open("/dev/dsp", O_WRONLY), EBUSY);
    /* no recording */
    CHECK_ERR(read(fd, &v, sizeof v), EBADF);
    close(fd);
    CHECK_ERR(open("/dev/dsp", O_RDONLY), EINVAL);
}

T(format_and_rate_are_kept)
{
    if (!have_card()) return;
    int fd = open_dsp(AFMT_S16_LE, 2, 44100);
    CHECK(fd >= 0);
    int v;
    CHECK(ioctl(fd, SOUND_PCM_READ_RATE, &v) == 0);
    CHECK_EQ(v, 44100);
    CHECK(ioctl(fd, SOUND_PCM_READ_BITS, &v) == 0);
    CHECK_EQ(v, 16);
    v = 1;
    CHECK(ioctl(fd, SNDCTL_DSP_STEREO, &v) == 0);
    CHECK_EQ(v, 1);
    /* the card's buffers are 1024 frames at its own rate: 4096 bytes when
     * it plays 44100 Hz itself, fewer when the driver converts to 48000 */
    CHECK(ioctl(fd, SNDCTL_DSP_GETBLKSIZE, &v) == 0);
    CHECK(v % 4 == 0 && v >= 3700 && v <= 4096);
    /* smaller fragments: 1 KiB is 256 frames */
    v = 8 << 16 | 10;
    CHECK(ioctl(fd, SNDCTL_DSP_SETFRAGMENT, &v) == 0);
    v = 48000;
    CHECK(ioctl(fd, SNDCTL_DSP_SPEED, &v) == 0);
    CHECK(ioctl(fd, SNDCTL_DSP_GETBLKSIZE, &v) == 0);
    CHECK_EQ(v, 1024);
    audio_buf_info bi;
    CHECK(ioctl(fd, SNDCTL_DSP_GETOSPACE, &bi) == 0);
    CHECK_EQ(bi.fragstotal, 8);
    v = 96000;
    CHECK(ioctl(fd, SNDCTL_DSP_SPEED, &v) == 0);
    CHECK_EQ(v, 48000);         /* the most Ditto plays */
    v = 2000;
    CHECK(ioctl(fd, SNDCTL_DSP_SPEED, &v) == 0);
    CHECK_EQ(v, 8000);
    close(fd);
}

T(a_full_queue_blocks_and_drains_in_real_time)
{
    if (!have_card()) return;
    int fd = open_dsp(AFMT_S16_LE, 2, 44100);
    CHECK(fd >= 0);
    if (fd < 0) return;
    int frag = 4 << 16 | 12;    /* at most four fragments of 4096 bytes */
    CHECK(ioctl(fd, SNDCTL_DSP_SETFRAGMENT, &frag) == 0);
    audio_buf_info bi;
    CHECK(ioctl(fd, SNDCTL_DSP_GETOSPACE, &bi) == 0);
    int blk = 0;
    CHECK(ioctl(fd, SNDCTL_DSP_GETBLKSIZE, &blk) == 0);
    CHECK_EQ(bi.fragsize, blk);
    CHECK_EQ(bi.fragstotal, 4);
    CHECK_EQ(bi.bytes, 4 * blk);

    /* fill it without blocking */
    CHECK(ioctl(fd, SNDCTL_DSP_NONBLOCK, 0) == 0);
    static char zero[4096];
    int wrote = 0;
    for (int i = 0; i < 64; i++) {
        ssize_t w = write(fd, zero, sizeof zero);
        if (w < 0) {
            CHECK_EQ(errno, EAGAIN);
            break;
        }
        wrote += (int)w;
    }
    errno = 0;
    CHECK(wrote >= bi.fragstotal * blk && wrote <= (bi.fragstotal + 2) * blk + 4096);
    CHECK(ioctl(fd, SNDCTL_DSP_GETOSPACE, &bi) == 0);
    CHECK(bi.bytes < 4096);
    int delay = 0;
    CHECK(ioctl(fd, SNDCTL_DSP_GETODELAY, &delay) == 0);
    CHECK(delay > 0 && delay <= wrote);

    /* poll says when there is room again */
    struct pollfd p = { fd, POLLOUT, 0 };
    double t0 = now();
    CHECK(poll(&p, 1, 2000) == 1);
    CHECK(p.revents & POLLOUT);
    CHECK(now() - t0 < 1.0);

    /* everything plays out at 44100 frames a second */
    t0 = now();
    CHECK(ioctl(fd, SNDCTL_DSP_SYNC, 0) == 0);
    double took = now() - t0;
    CHECK(ioctl(fd, SNDCTL_DSP_GETODELAY, &delay) == 0);
    CHECK_EQ(delay, 0);
    count_info ci;
    CHECK(ioctl(fd, SNDCTL_DSP_GETOPTR, &ci) == 0);
    CHECK_EQ(ci.bytes, wrote);
    CHECK(took < 1.0);
    close(fd);
}

T(reset_throws_away_what_is_queued)
{
    if (!have_card()) return;
    int fd = open_dsp(AFMT_S16_LE, 2, 48000);
    CHECK(fd >= 0);
    if (fd < 0) return;
    CHECK(ioctl(fd, SNDCTL_DSP_NONBLOCK, 0) == 0);
    static char zero[16384];
    CHECK(write(fd, zero, sizeof zero) > 0);
    int delay = 0;
    CHECK(ioctl(fd, SNDCTL_DSP_GETODELAY, &delay) == 0);
    CHECK(delay > 0);
    double t0 = now();
    CHECK(ioctl(fd, SNDCTL_DSP_RESET, 0) == 0);
    CHECK(ioctl(fd, SNDCTL_DSP_GETODELAY, &delay) == 0);
    CHECK_EQ(delay, 0);
    close(fd);
    CHECK(now() - t0 < 0.05);
}

T(the_mixer_keeps_levels)
{
    if (!have_card()) return;
    int fd = open("/dev/mixer", O_RDWR);
    CHECK(fd >= 0);
    if (fd < 0) return;
    int v = 0, mask = 0;
    CHECK(ioctl(fd, SOUND_MIXER_READ_DEVMASK, &mask) == 0);
    CHECK(mask & SOUND_MASK_VOLUME);
    CHECK(mask & SOUND_MASK_PCM);
    CHECK(ioctl(fd, SOUND_MIXER_READ_VOLUME, &v) == 0);
    CHECK_EQ(v, 100 | 100 << 8);
    v = 30 | 70 << 8;
    CHECK(ioctl(fd, SOUND_MIXER_WRITE_PCM, &v) == 0);
    CHECK(ioctl(fd, SOUND_MIXER_READ_PCM, &v) == 0);
    CHECK_EQ(v, 30 | 70 << 8);
    v = 100 | 100 << 8;
    CHECK(ioctl(fd, SOUND_MIXER_WRITE_PCM, &v) == 0);
    mixer_info mi;
    CHECK(ioctl(fd, SOUND_MIXER_INFO, &mi) == 0);
    CHECK(!strcmp(mi.id, "AC97") || !strcmp(mi.id, "HDA"));
    close(fd);
}

/* An 11025 Hz unsigned 8-bit mono WAV with secs of f Hz. */
static bool make_wav(const char *path, double f, double secs)
{
    int rate = 11025;
    uint32_t n = (uint32_t)(secs * rate);
    unsigned char h[44];
    memcpy(h, "RIFF", 4);
    uint32_t v = 36 + n;
    memcpy(h + 4, &v, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    v = 16;
    memcpy(h + 16, &v, 4);
    uint16_t s = 1;
    memcpy(h + 20, &s, 2);          /* PCM */
    memcpy(h + 22, &s, 2);          /* mono */
    v = (uint32_t)rate;
    memcpy(h + 24, &v, 4);
    memcpy(h + 28, &v, 4);          /* bytes a second */
    memcpy(h + 32, &s, 2);          /* block align */
    s = 8;
    memcpy(h + 34, &s, 2);
    memcpy(h + 36, "data", 4);
    memcpy(h + 40, &n, 4);
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    fwrite(h, 1, 44, fp);
    for (uint32_t i = 0; i < n; i++) fputc(128 + (int)lrint(sin(2 * M_PI * f * i / rate) * 100), fp);
    return fclose(fp) == 0;
}

/* A WAV file in any of play's formats: freq[c] Hz on channel c (0 for
 * silence), secs long, then 0.2 s of silence. */
static bool make_wav_as(const char *path, int rate, int bits, bool is_float, int ch, const double *freq,
                        double secs)
{
    uint32_t n = (uint32_t)((secs + 0.2) * rate), tone = (uint32_t)(secs * rate);
    uint16_t align = (uint16_t)(ch * bits / 8);
    unsigned char h[44];
    memcpy(h, "RIFF", 4);
    uint32_t v = 36 + n * align;
    memcpy(h + 4, &v, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    v = 16;
    memcpy(h + 16, &v, 4);
    uint16_t s = is_float ? 3 : 1;
    memcpy(h + 20, &s, 2);
    s = (uint16_t)ch;
    memcpy(h + 22, &s, 2);
    v = (uint32_t)rate;
    memcpy(h + 24, &v, 4);
    v = (uint32_t)rate * align;
    memcpy(h + 28, &v, 4);
    memcpy(h + 32, &align, 2);
    s = (uint16_t)bits;
    memcpy(h + 34, &s, 2);
    memcpy(h + 36, "data", 4);
    v = n * align;
    memcpy(h + 40, &v, 4);
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    fwrite(h, 1, 44, fp);
    for (uint32_t i = 0; i < n; i++) {
        for (int c = 0; c < ch; c++) {
            double x = i < tone && freq[c] ? sin(2 * M_PI * freq[c] * i / rate) * 0.5 : 0;
            if (is_float) {
                float f = (float)x;
                fwrite(&f, 4, 1, fp);
            } else {
                int32_t q = (int32_t)lrint(x * 8388607);       /* 24-bit */
                unsigned char b[3] = { (unsigned char)q, (unsigned char)(q >> 8), (unsigned char)(q >> 16) };
                fwrite(b, 3, 1, fp);
            }
        }
    }
    return fclose(fp) == 0;
}

/* A Windows program of game sounds (user/w64/test/gamesnd.c): run it and
 * pass on its indented lines (the tones it played, its latency); all of
 * its output when it fails.  True when it is not in the image. */
static bool game_sounds(const char *env, const char *exe, const char *args)
{
    if (access(exe, F_OK) != 0) return true;
    char cmd[200];
    snprintf(cmd, sizeof cmd, "%swinrun %s%s >/tmp/gamesnd.log 2>&1", env, exe, args);
    int st = system(cmd);
    FILE *f = fopen("/tmp/gamesnd.log", "r");
    char line[256];
    while (f && fgets(line, sizeof line, f))
        if (st != 0 || !strncmp(line, "    ", 4)) fputs(line, stdout);
    if (f) fclose(f);
    unlink("/tmp/gamesnd.log");
    printf("    %s: %s\n", strrchr(exe, '/') + 1, st == 0 ? "게임 소리 API 재생" : "실패");
    return st == 0;
}

T(tones_for_the_host_to_measure)
{
    if (!have_card()) return;
    silence(0.2);

    /* 1. 440 Hz, 48000 Hz stereo */
    int fd = open_dsp(AFMT_S16_LE, 2, 48000);
    CHECK(fd >= 0);
    if (fd < 0) return;
    double t0 = now();
    CHECK(write_s16(fd, 48000, 440, 440, 0.4, 0.5));
    CHECK(write_s16(fd, 48000, 0, 0, 0.2, 0));
    CHECK(ioctl(fd, SNDCTL_DSP_SYNC, 0) == 0);
    double took = now() - t0;
    printf("    0.6초 분량이 %.2f초에 재생됨\n", took);
    CHECK(took > 0.4 && took < 1.5);
    close(fd);

    /* 2. 300 Hz left, 900 Hz right, 22050 Hz */
    fd = open_dsp(AFMT_S16_LE, 2, 22050);
    CHECK(fd >= 0);
    if (fd < 0) return;
    CHECK(write_s16(fd, 22050, 300, 900, 0.4, 0.5));
    CHECK(write_s16(fd, 22050, 0, 0, 0.2, 0));
    CHECK(ioctl(fd, SNDCTL_DSP_SYNC, 0) == 0);
    close(fd);

    /* 3. the play command, an 8-bit mono WAV file */
    CHECK(make_wav("/tmp/t660.wav", 660, 0.4));
    CHECK_EQ(system("play -q /tmp/t660.wav"), 0);
    silence(0.2);

    /* 4. the tone command */
    CHECK_EQ(system("tone -r 32000 -t 0.4 -v 50 1000"), 0);
    silence(0.2);

    /* 5. quieter: master volume 50 */
    CHECK_EQ(system("volume 50 >/dev/null"), 0);
    fd = open_dsp(AFMT_S16_LE, 2, 48000);
    CHECK(fd >= 0);
    if (fd >= 0) {
        CHECK(write_s16(fd, 48000, 440, 440, 0.4, 0.5));
        CHECK(write_s16(fd, 48000, 0, 0, 0.2, 0));
        CHECK(ioctl(fd, SNDCTL_DSP_SYNC, 0) == 0);
        close(fd);
    }
    CHECK_EQ(system("volume 100 >/dev/null"), 0);
    unlink("/tmp/t660.wav");

    /* 6. play turns 5.1 float into stereo: front left and right kept,
     * LFE and the back channels left out */
    static const double f51[6] = { 500, 750, 0, 1200, 1200, 1200 };
    CHECK(make_wav_as("/tmp/t51.wav", 44100, 32, true, 6, f51, 0.4));
    CHECK_EQ(system("play -q /tmp/t51.wav"), 0);
    unlink("/tmp/t51.wav");

    /* 7. 24-bit mono */
    static const double f24[1] = { 600 };
    CHECK(make_wav_as("/tmp/t24.wav", 48000, 24, false, 1, f24, 0.4));
    CHECK_EQ(system("play -q /tmp/t24.wav"), 0);
    unlink("/tmp/t24.wav");

    /* 8 and 9: a Windows program through winmm's waveOut */
    if (access("/bin/wavecheck.exe", F_OK) == 0) {
        int st = system("winrun /bin/wavecheck.exe >/tmp/wavecheck.log 2>&1");
        if (st != 0) system("cat /tmp/wavecheck.log");
        else printf("    wavecheck.exe: 윈도우 waveOut 소리 두 개 재생\n");
        CHECK_EQ(st, 0);
        unlink("/tmp/wavecheck.log");
    }

    /* then a tone through each game sound API, from x64 and 32-bit
     * programs; each says what it played in a "소리 L/R: what" line, which
     * the host reads (with the latency lines) to know what to expect */
    CHECK(game_sounds("", "/bin/gamesnd.exe", ""));
    CHECK(game_sounds("", "/bin/gamesnd32.exe", ""));

    /* a game that keeps every CPU busy: its sound must still come out
     * whole, from a mixer thread that runs at real-time priority (as root
     * may) and from one that only has a better nice value */
    CHECK(game_sounds("DITTO_AUDIO_LOG=1 ", "/bin/gamesnd32.exe", " busy"));
    CHECK(game_sounds("DITTO_AUDIO_LOG=1 DITTO_AUDIO_RT=0 ", "/bin/gamesnd.exe", " busy"));
}

T(the_commands_say_when_there_is_no_card)
{
    if (have_card()) return;
    CHECK(system("tone -t 0.1 2>/dev/null") != 0);
    CHECK(system("volume 2>/dev/null") != 0);
}

T_MAIN("sound",
       TCASE(no_card_means_no_device),
       TCASE(defaults_are_the_oss_ones),
       TCASE(format_and_rate_are_kept),
       TCASE(a_full_queue_blocks_and_drains_in_real_time),
       TCASE(reset_throws_away_what_is_queued),
       TCASE(the_mixer_keeps_levels),
       TCASE(tones_for_the_host_to_measure),
       TCASE(the_commands_say_when_there_is_no_card))
