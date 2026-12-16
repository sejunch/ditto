/*
 * sound.c: play, tone, volume: sound through /dev/dsp and /dev/mixer.
 *
 *   play   WAV files (unsigned 8-bit or signed 16-bit PCM, mono or
 *          stereo, any rate the card takes), or raw samples with -r -c -b
 *   tone   a sine tone, for checking the speakers (and the tests)
 *   volume shows or sets the master and PCM levels
 *
 * SPDX-License-Identifier: MIT
 */
#include "cmd.h"
#include <fcntl.h>
#include <math.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "../../kernel/include/uapi/linux/soundcard.h"

#define DSP "/dev/dsp"
#define MIXER "/dev/mixer"

struct pcm {
    int rate, channels, bits;
    bool is_float;              /* 32-bit IEEE float samples */
};

/* What the card takes as it is; anything else play turns into 16-bit
 * stereo itself. */
static bool native(const struct pcm *p)
{
    return !p->is_float && (p->bits == 8 || p->bits == 16) && p->channels >= 1 && p->channels <= 2;
}

/* One sample of frame f, channel c, as a 16-bit value. */
static int sample16(const struct pcm *p, const unsigned char *f, int c)
{
    const unsigned char *s = f + c * (p->bits / 8);
    if (p->is_float) {
        float v;
        memcpy(&v, s, 4);
        if (!(v == v)) v = 0;   /* NaN */
        v *= 32767.0f;
        return v > 32767 ? 32767 : v < -32768 ? -32768 : (int)v;
    }
    switch (p->bits) {
    case 8: return (s[0] - 128) << 8;
    case 16: return (int16_t)(s[0] | s[1] << 8);
    case 24: return (int16_t)(s[1] | s[2] << 8);
    default: return (int16_t)(s[2] | s[3] << 8);
    }
}

/* Turn whole frames of p into 16-bit stereo: channel 0 left, 1 right (a
 * mono file on both), the centre (channel 2 of 3 or more) half to each
 * side, the rest left out. */
static size_t to_stereo16(const struct pcm *p, const unsigned char *in, size_t frames, int16_t *out)
{
    size_t fb = (size_t)p->channels * (size_t)(p->bits / 8);
    for (size_t i = 0; i < frames; i++, in += fb) {
        int l = sample16(p, in, 0), r = p->channels > 1 ? sample16(p, in, 1) : l;
        if (p->channels >= 3) {
            int c = sample16(p, in, 2) / 2;
            l += c;
            r += c;
        }
        out[2 * i] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
        out[2 * i + 1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
    }
    return frames * 4;
}

/* Open /dev/dsp and set it to p; the card may round the rate. */
static int dsp_open(struct pcm *p)
{
    int fd = open(DSP, O_WRONLY);
    if (fd < 0) {
        if (errno == ENOENT || errno == ENODEV || errno == ENXIO)
            warnx("%s", TR("사운드 카드가 없습니다 (/dev/dsp)", "no sound card (/dev/dsp)"));
        else
            warne("%s", DSP);
        return -1;
    }
    int fmt = p->bits == 8 ? AFMT_U8 : AFMT_S16_LE, ch = p->channels, rate = p->rate;
    if (ioctl(fd, SNDCTL_DSP_SETFMT, &fmt) < 0 || ioctl(fd, SNDCTL_DSP_CHANNELS, &ch) < 0 ||
        ioctl(fd, SNDCTL_DSP_SPEED, &rate) < 0) {
        warne("%s", TR("형식을 정할 수 없음", "cannot set the format"));
        close(fd);
        return -1;
    }
    if (ch != p->channels || fmt != (p->bits == 8 ? AFMT_U8 : AFMT_S16_LE)) {
        warnx(TR("이 형식은 재생할 수 없습니다: %d비트 %d채널", "cannot play %d-bit %d-channel sound"),
              p->bits, p->channels);
        close(fd);
        return -1;
    }
    p->rate = rate;
    return fd;
}

static bool write_all(int fd, const void *buf, size_t n)
{
    const char *b = buf;
    while (n) {
        ssize_t w = write(fd, b, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            warne("%s", DSP);
            return false;
        }
        b += w;
        n -= (size_t)w;
    }
    return true;
}

static uint32_t le32(const unsigned char *b) { return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24; }
static uint16_t le16(const unsigned char *b) { return (uint16_t)(b[0] | b[1] << 8); }

/* Read a RIFF/WAVE header up to the data chunk.  Returns the data size
 * (or UINT32_MAX when it says "to the end"), -1 if not a WAV file. */
static long long wav_header(int fd, struct pcm *p, unsigned char *first, size_t nfirst)
{
    if (nfirst < 12 || memcmp(first, "RIFF", 4) || memcmp(first + 8, "WAVE", 4)) return -1;
    bool have_fmt = false;
    for (;;) {
        unsigned char ch[8];
        if (read(fd, ch, 8) != 8) return -2;
        uint32_t size = le32(ch + 4);
        if (!memcmp(ch, "fmt ", 4)) {
            unsigned char f[40];
            uint32_t take = size < sizeof f ? size : sizeof f;
            if (read(fd, f, take) != (ssize_t)take || take < 16) return -2;
            if (size > take && lseek(fd, size - take, SEEK_CUR) < 0) return -2;
            unsigned tag = le16(f);
            if (tag == 0xFFFE && take >= 26) tag = le16(f + 24);    /* WAVE_FORMAT_EXTENSIBLE */
            if (tag != 1 && tag != 3) return -3;      /* PCM, IEEE float */
            p->channels = le16(f + 2);
            p->rate = (int)le32(f + 4);
            p->bits = le16(f + 14);
            p->is_float = tag == 3;
            if (p->is_float && p->bits != 32) return -3;
            have_fmt = true;
        } else if (!memcmp(ch, "data", 4)) {
            return have_fmt ? (long long)size : -2;
        } else {
            char skip[512];
            uint32_t left = size + (size & 1);
            while (left) {
                ssize_t r = read(fd, skip, left < sizeof skip ? left : sizeof skip);
                if (r <= 0) return -2;
                left -= (uint32_t)r;
            }
        }
        if (size & 1 && !memcmp(ch, "fmt ", 4)) lseek(fd, 1, SEEK_CUR);
    }
}

static int play_one(const char *path, struct pcm raw, bool quiet)
{
    int in = strcmp(path, "-") ? open(path, O_RDONLY) : 0;
    if (in < 0) {
        warne("%s", path);
        return 1;
    }
    unsigned char buf[16384];
    struct pcm p = raw;
    size_t have = 0;
    long long left = -1;
    ssize_t r = read(in, buf, 12);
    if (r == 12 && !memcmp(buf, "RIFF", 4)) {
        long long d = wav_header(in, &p, buf, 12);
        if (d == -3) {
            warnx(TR("%s: PCM이 아닌 WAV는 재생할 수 없습니다", "%s: only PCM WAV files can be played"), path);
            goto fail;
        }
        if (d < 0) {
            warnx(TR("%s: 잘못된 WAV 파일", "%s: bad WAV file"), path);
            goto fail;
        }
        left = d == 0xFFFFFFFFll || d == 0 ? -1 : d;
    } else if (r > 0) {
        have = (size_t)r;
    }
    if ((p.bits != 8 && p.bits != 16 && p.bits != 24 && p.bits != 32) || p.channels < 1 || p.channels > 8) {
        warnx(TR("%s: %d비트 %d채널은 재생할 수 없습니다", "%s: cannot play %d-bit %d channels"), path, p.bits,
              p.channels);
        goto fail;
    }
    bool convert = !native(&p);
    struct pcm card = convert ? (struct pcm){ p.rate, 2, 16, false } : p;
    size_t fb = (size_t)p.channels * (size_t)(p.bits / 8);
    int want = p.rate;
    int dsp = dsp_open(&card);
    if (dsp < 0) goto fail;
    if (!quiet) {
        char ch[24];
        if (p.channels <= 2)
            snprintf(ch, sizeof ch, "%s", p.channels == 2 ? TR("스테레오", "stereo") : TR("모노", "mono"));
        else
            snprintf(ch, sizeof ch, TR("%d채널", "%d channels"), p.channels);
        fprintf(stderr, TR("재생: %s, %d Hz, %d비트%s, %s\n", "playing %s, %d Hz, %d-bit%s, %s\n"), path, want,
                p.bits, p.is_float ? TR(" 실수", " float") : "", ch);
    }
    static int16_t conv[sizeof buf / 2];
    bool eof = false;
    for (;;) {
        size_t cap = sizeof buf;
        if (left >= 0 && (long long)cap > left + (long long)have) cap = (size_t)(left + (long long)have);
        if (have < cap) {
            r = read(in, buf + have, cap - have);
            if (r < 0) {
                warne("%s", path);
                break;
            }
            if (left >= 0) left -= r;
            have += (size_t)r;
            if (r == 0 || left == 0) eof = true;
            if (r == 0 && have == 0) break;
        } else if (left == 0) {
            eof = true;
        }
        if (!have) break;
        if (convert) {
            size_t frames = have / fb;
            if (frames > sizeof conv / 4) frames = sizeof conv / 4;
            if (!frames) {
                if (eof) break;         /* a broken last frame */
                continue;
            }
            if (!write_all(dsp, conv, to_stereo16(&p, buf, frames, conv))) break;
            memmove(buf, buf + frames * fb, have - frames * fb);
            have -= frames * fb;
            continue;
        }
        if (!write_all(dsp, buf, have)) break;
        have = 0;
        if (left == 0) break;
    }
    ioctl(dsp, SNDCTL_DSP_SYNC, 0);
    close(dsp);
    if (in) close(in);
    return 0;
fail:
    if (in) close(in);
    return 1;
}

static int play_main(int argc, char **argv)
{
    struct opts o;
    struct pcm raw = { 44100, 2, 16, false };
    bool quiet = false;
    opts_init(&o, argc, argv, "r:c:b:fq");
    int c;
    while ((c = next_opt(&o)) != -1) {
        switch (c) {
        case 'r': raw.rate = (int)parse_long(o.val, TR("샘플레이트", "rate")); break;
        case 'c': raw.channels = (int)parse_long(o.val, TR("채널 수", "channels")); break;
        case 'b': raw.bits = (int)parse_long(o.val, TR("비트 수", "bits")); break;
        case 'f': raw.is_float = true; raw.bits = 32; break;
        case 'q': quiet = true; break;
        default: usage();
        }
    }
    int st = 0;
    if (o.ind >= argc) return play_one("-", raw, quiet);
    for (int i = o.ind; i < argc; i++) st |= play_one(argv[i], raw, quiet);
    return st;
}

static int tone_main(int argc, char **argv)
{
    struct opts o;
    double freq = 440, secs = 1, level = 0.5;
    struct pcm p = { 48000, 2, 16, false };
    opts_init(&o, argc, argv, "f:t:r:v:");
    int c;
    while ((c = next_opt(&o)) != -1) {
        switch (c) {
        case 'f': freq = atof(o.val); break;
        case 't': secs = atof(o.val); break;
        case 'r': p.rate = (int)parse_long(o.val, TR("샘플레이트", "rate")); break;
        case 'v': level = atof(o.val) / 100.0; break;
        default: usage();
        }
    }
    if (o.ind < argc) freq = atof(argv[o.ind]);
    if (freq <= 0 || freq > 20000 || secs <= 0 || secs > 3600 || level < 0 || level > 1) usage();
    int dsp = dsp_open(&p);
    if (dsp < 0) return 1;
    long total = (long)(secs * p.rate);
    int16_t buf[2048];
    double ph = 0, step = 2 * M_PI * freq / p.rate;
    for (long done = 0; done < total;) {
        int n = 0;
        while (n < 1024 && done < total) {
            /* 5 ms fade at both ends, so the tone starts and stops without a click */
            double fade = 1;
            long edge = p.rate / 200;
            if (done < edge) fade = (double)done / edge;
            if (total - done < edge) fade = (double)(total - done) / edge;
            int16_t s = (int16_t)lrint(sin(ph) * 32767.0 * level * fade);
            buf[2 * n] = buf[2 * n + 1] = s;
            ph += step;
            if (ph > 2 * M_PI) ph -= 2 * M_PI;
            n++;
            done++;
        }
        if (!write_all(dsp, buf, (size_t)n * 4)) {
            close(dsp);
            return 1;
        }
    }
    ioctl(dsp, SNDCTL_DSP_SYNC, 0);
    close(dsp);
    return 0;
}

static void show_level(const char *name, int v)
{
    int l = v & 0xFF, r = (v >> 8) & 0xFF;
    if (l == r) printf("%s: %d%%\n", name, l);
    else printf("%s: %d%% / %d%%\n", name, l, r);
}

/* "80", "+10", "-10" against the current level */
static int new_level(const char *s, int cur)
{
    int now = cur & 0xFF;
    long v = parse_long(s[0] == '+' ? s + 1 : s, TR("음량", "volume"));
    if (s[0] == '+' || s[0] == '-') v = now + v;
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    return (int)(v | v << 8);
}

static int volume_main(int argc, char **argv)
{
    int fd = open(MIXER, O_RDWR);
    if (fd < 0) {
        warnx("%s", TR("사운드 카드가 없습니다 (/dev/mixer)", "no sound card (/dev/mixer)"));
        return 1;
    }
    int master = 0, pcm = 0;
    ioctl(fd, SOUND_MIXER_READ_VOLUME, &master);
    ioctl(fd, SOUND_MIXER_READ_PCM, &pcm);
    int st = 0;
    if (argc == 1) {
        show_level(TR("전체", "master"), master);
        show_level("PCM", pcm);
    } else if (argc == 2) {
        int v = new_level(argv[1], master);
        if (ioctl(fd, SOUND_MIXER_WRITE_VOLUME, &v) < 0) { warne("%s", MIXER); st = 1; }
        else show_level(TR("전체", "master"), v);
    } else if (argc == 3 && (!strcmp(argv[1], "pcm") || !strcmp(argv[1], "PCM"))) {
        int v = new_level(argv[2], pcm);
        if (ioctl(fd, SOUND_MIXER_WRITE_PCM, &v) < 0) { warne("%s", MIXER); st = 1; }
        else show_level("PCM", v);
    } else {
        close(fd);
        usage();
    }
    close(fd);
    return st;
}

const struct command sound_commands[] = {
    { "play", play_main, "[-q] [-r 샘플레이트 -c 채널 -b 비트 | -f] [파일.wav|-]...",
      "WAV 파일을 사운드 카드로 재생합니다. WAV가 아니면 -r -c -b의 날 샘플로 읽습니다 (기본 44100 Hz, 2채널, 16비트).\n  8·16·24·32비트 정수와 32비트 실수, 1~8채널.\n  -f  날 샘플이 32비트 실수    -q  조용히",
      "Play WAV files on the sound card; other input is raw samples as -r -c -b say (default 44100 Hz, 2 channels, 16 bits).\n  8, 16, 24 and 32-bit integers and 32-bit float, 1 to 8 channels.\n  -f raw samples are 32-bit float  -q quiet" },
    { "tone", tone_main, "[-t 초] [-v 크기] [-r 샘플레이트] [-f] [주파수]",
      "사인파 소리를 냅니다 (기본 440 Hz, 1초, 크기 50).\n  -t  길이(초)    -v  크기 0-100    -r  샘플레이트 (기본 48000)",
      "Play a sine tone (default 440 Hz for 1 second at level 50).\n  -t seconds  -v level 0-100  -r rate (default 48000)" },
    { "volume", volume_main, "[[pcm] 값|+값|-값]",
      "음량을 보여 주거나 바꿉니다 (0-100).\n  volume        보기\n  volume 70     전체 음량을 70으로\n  volume +10    10 올리기\n  volume pcm 80 PCM 음량",
      "Show or set the volume (0-100).\n  volume 70  set the master level\n  volume +10  raise it\n  volume pcm 80  set the PCM level" },
    { NULL, NULL, NULL, NULL, NULL },
};
