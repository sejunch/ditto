/*
 * soundtest: Ditto's sound, heard from outside.
 *
 *   soundtest KERNEL TEST_INITRD   (QEMU and QEMU_FLAGS from the environment)
 *
 * QEMU gets a sound card whose output goes to a WAV file instead of
 * speakers: an AC'97 (-device AC97) or an HD Audio controller with an
 * output codec (-device intel-hda -device hda-output).  Ditto boots the
 * test image and runs /test/sound, which checks the /dev/dsp and
 * /dev/mixer calls and plays seven tones, and two more from a Windows
 * program through winmm when the image has wavecheck.exe, then those of
 * the game sound programs (gamesnd.exe, gamesnd32.exe), whose "소리" lines
 * in the log say what to expect
 * (user/tests/sound.c says which).  Then this program reads the
 * recording, cuts it at the silences and measures each tone: its length,
 * the pitch of each channel (by counting zero crossings) and how loud it
 * is.
 *
 * It runs four times:
 *   - AC'97 as it is: the card changes its sample rate (Variable Rate Audio)
 *   - AC'97 with ac97=novra: the card stays at 48000 Hz and the driver
 *     converts every rate itself
 *   - HD Audio: the codec plays 16000-48000 Hz as they are, and 8000 and
 *     11025 Hz are converted to 48000; the volume goes to its amplifiers
 *   - HD Audio with a codec that has no amplifiers (mixer=off) and verbs
 *     through the immediate command registers (hda=imm): the volume is
 *     done on the samples
 *
 * A tone at the wrong pitch or length means a wrong sample rate or a
 * format the driver turned into stereo wrongly; a gap inside a tone means
 * the card ran dry while the program was still writing.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *kernel, *initrd;
static char *out_dir;
static int passed, failed;

static void check(const char *name, bool ok, const char *detail)
{
    if (ok) {
        passed++;
        printf("  ok   %s\n", name);
    } else {
        failed++;
        printf("  FAIL %s%s%s\n", name, detail && *detail ? ": " : "", detail && *detail ? detail : "");
    }
}

static double pitch(const int16_t *x, size_t n, int rate)
{
    size_t ups = 0;
    for (size_t i = 1; i < n; i++) ups += x[i - 1] < 0 && 0 <= x[i];
    return (double)ups * rate / n;
}

static double rms(const int16_t *x, size_t n)
{
    double s = 0;
    for (size_t i = 0; i < n; i++) s += (double)x[i] * x[i];
    return sqrt(s / n);
}

/* the fmt and data chunks of a WAV file */
static bool read_wav(const char *path, int *rate, int *ch, int *width, int16_t **samples, size_t *nframes)
{
    size_t len;
    uint8_t *d = try_read_file(path, &len);
    if (!d || len < 12 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "WAVE", 4)) return false;
    bool fmt = false;
    for (size_t p = 12; p + 8 <= len;) {
        uint32_t size = get32(d + p + 4);
        if (!memcmp(d + p, "fmt ", 4) && p + 24 <= len) {
            *ch = get16(d + p + 10), *rate = get32(d + p + 12), *width = get16(d + p + 22) / 8;
            fmt = true;
        } else if (!memcmp(d + p, "data", 4) && fmt) {
            size_t n = size;
            if (p + 8 + n > len) n = len - p - 8;
            size_t frame = (size_t)*ch * *width;
            *nframes = frame ? n / frame : 0;
            *samples = xmalloc(n + 2);
            memcpy(*samples, d + p + 8, n);
            free(d);
            return true;
        }
        p += 8 + size + (size & 1);
    }
    free(d);
    return false;
}

static const struct {
    const char *card, *found;
    const char *dev[4];
} DEVICES[] = {
    {"ac97", "ac97: 8086:2415", {"-device", "AC97,audiodev=snd0"}},
    {"hda", "hda: 8086:2668 HD Audio", {"-device", "intel-hda", "-device", "hda-output,audiodev=snd0"}},
    {"hda-plain", "hda: 8086:2668 HD Audio", {"-device", "intel-hda", "-device", "hda-output,audiodev=snd0,mixer=off"}},
};

struct tone {
    int fl, fr;
    const char *what;
};

/* the tones /test/sound plays itself, then wavecheck.exe's; the game
 * sound programs' follow, as their lines in the log say */
static const struct tone BASE[] = {
    {440, 440, "48000 Hz 16-bit stereo"},
    {300, 900, "22050 Hz stereo, channels apart"},
    {660, 660, "11025 Hz 8-bit mono WAV by play"},
    {1000, 1000, "tone at 32000 Hz"},
    {440, 440, "master volume 50"},
    {500, 750, "44100 Hz float 5.1 WAV by play"},
    {600, 600, "48000 Hz 24-bit mono WAV by play"},
    {784, 784, "Windows waveOut, 44100 Hz float"},
    {392, 392, "Windows waveOut, 8000 Hz 8-bit"},
};

/* the expected tones: BASE, then one for each "소리 L/R: what" line of
 * the log (0 Hz: that side is silent) */
static size_t expected(const char *log, struct tone *t, size_t max)
{
    static const char mark[] = "    소리 ";
    size_t n = 0, base = has(log, "wavecheck.exe:") ? 9 : 7;
    for (size_t i = 0; i < base; i++) t[n++] = BASE[i];
    for (const char *p = log; n < max && (p = strstr(p, mark)); p++) {
        const char *s = p + strlen(mark);
        int l, r, k = 0;
        if (sscanf(s, "%d/%d: %n", &l, &r, &k) < 2 || !k) continue;
        size_t len = strcspn(s + k, "\r\n");
        t[n++] = (struct tone){ l, r, xstrndup(s + k, len) };
    }
    return n;
}

/* a measured pitch against the expected one (0: a silent side) */
static bool pitch_ok(double got, int want)
{
    return want ? fabs(got - want) <= want * 0.02 : got < 5;
}

static void run(int card, const char *mode, const char *title)
{
    const char *cname = DEVICES[card].card;
    char *name = *mode ? xasprintf("%s-%s", cname, strchr(mode, '=') + 1) : xstrdup(cname);
    char *wav_path = xasprintf("%s/sound-%s.wav", out_dir, name), *log_path = xasprintf("%s/soundtest-%s.log", out_dir, name);
    unlink(wav_path);
    struct argv a = {0};
    argv_add(&a, env_or("QEMU", "qemu-system-x86_64"));
    argv_split(&a, getenv("QEMU_FLAGS") ? getenv("QEMU_FLAGS") : "-m 512M -no-reboot");
    argv_add(&a, "-kernel");
    argv_add(&a, kernel);
    argv_add(&a, "-initrd");
    argv_add(&a, initrd);
    argv_add(&a, "-append");
    argv_addf(&a, "panic=exit console=ttyS0 initarg=sound %s", mode);
    argv_add(&a, "-audiodev");
    argv_addf(&a, "wav,id=snd0,path=%s", wav_path);
    for (int i = 0; i < 4 && DEVICES[card].dev[i]; i++) argv_add(&a, DEVICES[card].dev[i]);
    argv_add(&a, "-display");
    argv_add(&a, "none");
    argv_add(&a, "-serial");
    argv_addf(&a, "file:%s", log_path);
    struct vm vm;
    vm_spawn(&vm, argv_get(&a));
    int st = vm_wait_exit(&vm, 240);
    if (st < 0) vm_close(&vm);
    else {
        while (vm_pump(&vm, 0.1))
            ;
        vm_close(&vm);
    }
    {
        char *c = xstrdup((char *)vm.seen.data);
        bool first = true;
        for (char *line = c, *next; line && *line; line = next) {
            next = strchr(line, '\n');
            if (next) *next++ = 0;
            if (strstr(line, "Could not create a backend")) continue;
            printf("%s%s", first ? "" : "\n", line);
            first = false;
        }
        if (!first) printf("\n");
        free(c);
    }
    char *log = (char *)try_read_file(log_path, NULL);
    if (!log) log = xstrdup("");
    printf("soundtest (%s): Ditto 안에서\n", title);
    {
        char *c = xstrdup(log);
        for (char *line = c, *next; line; line = next) {
            next = strpbrk(line, "\r\n");
            if (next) {
                if (*next == '\r' && next[1] == '\n') *next++ = 0;
                *next++ = 0;
            }
            if (starts_with(line, "  ok") || starts_with(line, "  FAIL") || starts_with(line, "    ")) printf("  %s\n", line);
        }
        free(c);
    }
    check("Ditto found the card", has(log, DEVICES[card].found), NULL);
    if (!strcmp(mode, "ac97=novra")) check("the driver plays at 48000 Hz", has(log, "가변 샘플레이트 없음"), NULL);
    if (!strcmp(mode, "hda=imm")) check("verbs go through the immediate registers", has(log, "명령 즉시"), NULL);
    else if (starts_with(cname, "hda")) check("verbs go through the command rings", has(log, "명령 링,"), NULL);
    {
        const char *u = log, *q;
        if ((q = strstr(log, "utest:"))) u = q + 6;
        char *d = xasprintf("QEMU exit %d, see %s", st, log_path);
        check("/test/sound passed", st == 1 && !has(u, "FAIL"), d);
    }

    printf("soundtest: 녹음 분석\n");
    struct stat sb;
    if (stat(wav_path, &sb)) {
        check("QEMU wrote the recording", false, NULL);
        return;
    }
    int rate = 0, ch = 0, width = 0;
    int16_t *s = NULL;
    size_t n = 0;
    if (!read_wav(wav_path, &rate, &ch, &width, &s, &n)) die("%s: not a WAV file", wav_path);
    char *d = xasprintf("%d channels, %d bits", ch, width * 8);
    check("recording is 16-bit stereo", ch == 2 && width == 2, d);
    if (ch != 2 || width != 2) return;
    int16_t *left = xmalloc((n + 1) * sizeof *left), *right = xmalloc((n + 1) * sizeof *right);
    for (size_t i = 0; i < n; i++) left[i] = s[2 * i], right[i] = s[2 * i + 1];

    /* Cut at silences of 50 ms or more. */
    size_t quiet = rate / 20, (*tones)[2] = xcalloc(n / (rate / 20 ? rate / 20 : 1) + 2, sizeof *tones), nt = 0;
    ssize_t start = -1;
    size_t runlen = 0, last = 0;
    for (size_t i = 0; i < n; i++) {
        bool loud = abs(left[i]) > 300 || abs(right[i]) > 300;
        if (loud) {
            if (start < 0) start = i;
            runlen = 0;
            last = i;
        } else if (start >= 0) {
            runlen++;
            if (runlen >= quiet) {
                tones[nt][0] = start, tones[nt++][1] = last + 1;
                start = -1, runlen = 0;
            }
        }
    }
    if (start >= 0) tones[nt][0] = start, tones[nt++][1] = last + 1;
    size_t k = 0;
    for (size_t i = 0; i < nt; i++)        /* ignore clicks */
        if (tones[i][1] - tones[i][0] > (size_t)(rate / 20)) tones[k][0] = tones[i][0], tones[k++][1] = tones[i][1];
    nt = k;
    struct tone exp[64];
    size_t want = expected(log, exp, sizeof exp / sizeof *exp);
    {
        struct buf b = {0};
        buf_printf(&b, "found %zu: ", nt);
        for (size_t i = 0; i < nt; i++)
            buf_printf(&b, "%s%.3fs", i ? ", " : "", (double)(tones[i][1] - tones[i][0]) / rate);
        char *nm = xasprintf("%zu tones in the recording", want);
        check(nm, nt == want, (char *)b.data);
    }
    double levels[64];
    size_t nl = 0;
    for (size_t t = 0; t < nt && t < want; t++) {
        size_t a0 = tones[t][0], b0 = tones[t][1];
        double secs = (double)(b0 - a0) / rate;
        /* measure away from the edges, where the tone fades in and out */
        size_t m = rate / 50;
        size_t lo = a0 + m, hi = b0 > m ? b0 - m : 0, len = hi > lo ? hi - lo : 0;
        double pl = len ? pitch(left + lo, len, rate) : 0, pr = len ? pitch(right + lo, len, rate) : 0;
        const int16_t *side = exp[t].fl ? left : right;     /* a side that sounds */
        levels[nl++] = len ? rms(side + lo, len) : 0;
        char *nm = xasprintf("tone %zu (%s): %.0f/%.0f Hz, %.3f s", t + 1, exp[t].what, pl, pr, secs);
        check(nm, pitch_ok(pl, exp[t].fl) && pitch_ok(pr, exp[t].fr) && fabs(secs - 0.4) <= 0.03,
              NULL);
        /* no hole inside: every 10 ms window carries sound */
        size_t win = rate / 100, holes = 0;
        for (size_t i = a0; i + win < b0; i += win)
            if (rms(side + i, win) < 0.2 * levels[nl - 1]) holes++;
        nm = xasprintf("tone %zu has no gaps", t + 1);
        char *dd = xasprintf("%zu quiet 10 ms windows", holes);
        check(nm, holes == 0, dd);
    }
    if (nl >= 5) {
        char *nm = xasprintf("volume 50 is quieter (%.2f of full)", levels[4] / levels[0]);
        check(nm, levels[4] < 0.7 * levels[0], NULL);
    }
}

int main(int argc, char **argv)
{
    tool_name = "soundtest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) die("usage: soundtest KERNEL TEST_INITRD");
    kernel = argv[1], initrd = argv[2];
    out_dir = dir_of(kernel);
    /* SOUND_ONLY=N runs only the N-th (1-4), while working on one */
    const char *only = getenv("SOUND_ONLY");
    int o = only ? atoi(only) : 0;
    if (!o || o == 1) run(0, "", "AC'97, 카드가 샘플레이트를 바꿈");
    if (!o || o == 2) run(0, "ac97=novra", "AC'97, 가변 샘플레이트 없이 드라이버가 48000 Hz로 맞춤");
    if (!o || o == 3) run(1, "", "HD Audio");
    if (!o || o == 4) run(2, "hda=imm", "HD Audio, 증폭기 없는 코덱, 즉시 명령");
    printf("check-sound: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
