/*
 * usbtest: USB keyboards, mice, tablets, hubs and memory sticks, end to end.
 *
 *   usbtest build/ditto.bin build/ditto-initramfs.cpio build/host
 *
 * QEMU's xHCI controller (1b36:000d) is the USB 3 controller of every PC of
 * the last ten years, and its devices answer the same requests real ones
 * do.  The machine has no PS/2 controller at all (i8042=off), so the only
 * keyboard and mice are on USB.
 *
 * 1. A "pc" machine with a keyboard, a mouse and a tablet on the root
 *    ports, a memory stick on a USB 3 port (SuperSpeed), a USB 1.1 hub with
 *    a second stick and a mouse behind it, and a SCSI disk with 4096-byte
 *    blocks behind a bulk-only bridge (as in an external SSD case):
 *    - every device is found at its speed, and the hub's port is named 1-N.M;
 *    - keys pressed through the QEMU monitor reach the screen console:
 *      letters, Shift, Caps Lock, Hangul typed after the 한/영 switch (right
 *      Alt; QEMU's USB keyboard has no 한/영 key of its own), and a key held
 *      down for 1.5 seconds repeating;
 *    - the mouse's movement and buttons come out of /dev/input/mice as PS/2
 *      packets, and the tablet's absolute positions as movements that add
 *      up to the position (from the top left corner);
 *    - Ditto's cksum of the sticks equals the host's, a partition shows up
 *      as sdX1, a DittoFS made there holds files that the host reads back
 *      with tools/dfs.c, and dd writes inside 4096-byte blocks land on the
 *      4K disk where they were written;
 *    - a stick pulled out (device_del) goes away, and one plugged in
 *      (device_add) comes up as a new disk.
 * 2. q35 with four CPUs and NEC's xHCI controller (as on older laptops).
 * 3. usb=off on the command line leaves the controller alone.
 *
 * The keys, the mice and the tablet are worked through QEMU's human monitor
 * and QMP, each on a socket.
 *
 * SPDX-License-Identifier: MIT
 */
#include "dfs.h"
#include "disks.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static const char *KERNEL, *INITRD, *HOST;
#define check disk_check

/* ---- QEMU's human monitor (keys, mice) and QMP (tablet, hot plugging) ---- */

struct monitors {
    int hmp, qmp;
    struct buf qbuf;
};

static int connect_unix(const char *path)
{
    struct sockaddr_un sa = {.sun_family = AF_UNIX};
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
    for (int i = 0; i < 100; i++) {
        int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (connect(s, (struct sockaddr *)&sa, sizeof sa) == 0) {
            struct timeval tv = {10, 0};
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            return s;
        }
        close(s);
        sleep_s(0.1);
    }
    die("no QEMU monitor at %s", path);
}

static void send_str(int fd, const char *s)
{
    size_t n = strlen(s);
    while (n) {
        ssize_t w = send(fd, s, n, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) die_errno("the QEMU monitor");
        s += w, n -= w;
    }
}

static char *hmp_read(struct monitors *m)
{
    struct buf b = {0};
    buf_reserve(&b, 0);
    while (!strstr((char *)b.data, "(qemu)")) {
        char tmp[65536];
        ssize_t n = recv(m->hmp, tmp, sizeof tmp, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) die("the QEMU monitor did not answer");
        for (ssize_t i = 0; i < n; i++)
            if (!tmp[i]) tmp[i] = ' ';
        buf_add(&b, tmp, n);
    }
    return (char *)b.data;
}

static char *hmp_cmd(struct monitors *m, const char *c)
{
    char *line = xasprintf("%s\n", c);
    send_str(m->hmp, line);
    free(line);
    return hmp_read(m);
}

static void hmp_cmdf(struct monitors *m, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void hmp_cmdf(struct monitors *m, const char *fmt, ...)
{
    va_list ap;
    char *s;
    va_start(ap, fmt);
    if (vasprintf(&s, fmt, ap) < 0) die("out of memory");
    va_end(ap);
    free(hmp_cmd(m, s));
    free(s);
}

/* one line of QMP (one JSON message) */
static char *qmp_msg(struct monitors *m)
{
    for (;;) {
        char *nl = m->qbuf.len ? memchr(m->qbuf.data, '\n', m->qbuf.len) : NULL;
        if (nl) {
            char *line = xstrndup((char *)m->qbuf.data, nl - (char *)m->qbuf.data);
            size_t used = nl + 1 - (char *)m->qbuf.data;
            memmove(m->qbuf.data, m->qbuf.data + used, m->qbuf.len - used);
            m->qbuf.len -= used;
            return rstrip(line);
        }
        char tmp[65536];
        ssize_t n = recv(m->qmp, tmp, sizeof tmp, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) die("QMP did not answer");
        buf_add(&m->qbuf, tmp, n);
    }
}

/* the first key of a JSON object */
static bool first_key_is(const char *json, const char *key)
{
    const char *p = json;
    while (*p == ' ' || *p == '{') p++;
    size_t n = strlen(key);
    return *p == '"' && !strncmp(p + 1, key, n) && p[1 + n] == '"';
}

/* a QMP command (JSON arguments, or NULL); the answer, as its JSON */
static char *qmp_cmd(struct monitors *m, const char *name, const char *args)
{
    char *line = args ? xasprintf("{\"execute\": \"%s\", \"arguments\": %s}\n", name, args)
                      : xasprintf("{\"execute\": \"%s\", \"arguments\": {}}\n", name);
    send_str(m->qmp, line);
    free(line);
    for (;;) {
        char *msg = qmp_msg(m);
        if (first_key_is(msg, "return") || first_key_is(msg, "error")) return msg;
        free(msg);
    }
}

static bool qmp_error(const char *answer) { return strstr(answer, "\"error\"") != NULL; }

static void monitors_open(struct monitors *m, const char *hmp, const char *qmp)
{
    memset(m, 0, sizeof *m);
    m->hmp = connect_unix(hmp);
    free(hmp_read(m));
    m->qmp = connect_unix(qmp);
    free(qmp_msg(m));                       /* the greeting */
    free(qmp_cmd(m, "qmp_capabilities", NULL));
}

static void keys(struct monitors *m, const char *k)
{
    hmp_cmdf(m, "sendkey %s", k);
    sleep_s(0.04);
}

static void type(struct monitors *m, const char *text)
{
    for (const char *p = text; *p; p++) {
        char k[16];
        switch (*p) {
        case ' ': keys(m, "spc"); continue;
        case '\n': keys(m, "ret"); continue;
        case '-': keys(m, "minus"); continue;
        case '.': keys(m, "dot"); continue;
        case '/': keys(m, "slash"); continue;
        }
        if (*p >= 'A' && *p <= 'Z') snprintf(k, sizeof k, "shift-%c", *p - 'A' + 'a');
        else snprintf(k, sizeof k, "%c", *p);
        keys(m, k);
    }
}

/* A key held down: pressed, and let go after seconds (QMP, not sendkey's timer). */
static void hold(struct monitors *m, const char *key, double seconds)
{
    for (int down = 1; down >= 0; down--) {
        char *args = xasprintf("{\"events\": [{\"type\": \"key\", \"data\": {\"down\": %s, \"key\": "
                               "{\"type\": \"qcode\", \"data\": \"%s\"}}}]}",
                               down ? "true" : "false", key);
        free(qmp_cmd(m, "input-send-event", args));
        free(args);
        if (down) sleep_s(seconds);
    }
}

static void tablet(struct monitors *m, int x, int y)
{
    char *args = xasprintf("{\"events\": [{\"type\": \"abs\", \"data\": {\"axis\": \"x\", \"value\": %d}}, "
                           "{\"type\": \"abs\", \"data\": {\"axis\": \"y\", \"value\": %d}}]}",
                           x, y);
    free(qmp_cmd(m, "input-send-event", args));
    free(args);
}

/* ---- Ditto ---- */

static struct vm vm;

static char *run(const char *cmd, double t, int *st)
{
    int s;
    char *r = ditto_run(&vm, cmd, t, &s);
    if (st) *st = s;
    return r;
}

static void runq(const char *cmd) { free(run(cmd, 300, NULL)); }

/* PS/2 packets from /dev/input/mice */
struct packet {
    int b, dx, dy;
};

static size_t packets(const uint8_t *raw, size_t n, struct packet *out, size_t max)
{
    size_t k = 0;
    for (size_t i = 0; i + 2 < n && k < max; i += 3, k++) {
        int b0 = raw[i], b1 = raw[i + 1], b2 = raw[i + 2];
        out[k] = (struct packet){b0 & 7, b1 - ((b0 << 4) & 0x100), b2 - ((b0 << 3) & 0x100)};
    }
    return k;
}

static char *packets_str(const struct packet *p, size_t n)
{
    struct buf b = {0};
    buf_adds(&b, "[");
    for (size_t i = 0; i < n; i++) buf_printf(&b, "%s(%d, %d, %d)", i ? ", " : "", p[i].b, p[i].dx, p[i].dy);
    buf_adds(&b, "]");
    return (char *)b.data;
}

/* A small binary file from Ditto, through od. */
static uint8_t *ditto_file(const char *path, size_t *len)
{
    char *cmd = xasprintf("od -A n -t u1 -v %s", path);
    int st;
    char *out = run(cmd, 300, &st);
    struct buf b = {0};
    buf_reserve(&b, 0);
    if (st == 0)
        for (char *p = out, *e; *p; p = e) {
            long v = strtol(p, &e, 10);
            if (e == p) {
                e = p + 1;
                continue;
            }
            buf_addc(&b, v);
        }
    free(cmd), free(out);
    *len = b.len;
    return b.data;
}

/* What Ditto printed by itself (no command running) for a while. */
static char *drain(double seconds)
{
    double end = now() + seconds;
    while (now() < end) vm_pump(&vm, end - now());
    char *s = xstrndup((char *)vm.seen.data + vm.pos, vm.seen.len - vm.pos);
    vm.pos = vm.seen.len;
    return s;
}

static char *wait_dmesg(const char *pattern, double timeout)
{
    double end = now() + timeout;
    char *out = xstrdup("");
    while (now() < end) {
        free(out);
        out = run("dmesg", 300, NULL);
        if (re_find(pattern, out, NULL, 0)) return out;
        sleep_s(0.5);
    }
    return out;
}

/* a regex's group as a new string, NULL when it does not match */
static char *re_group(const char *ere, const char *s, int i)
{
    regmatch_t m[10];
    if (!re_find(ere, s, m, 10) || m[i].rm_so < 0) return NULL;
    return xstrndup(s + m[i].rm_so, m[i].rm_eo - m[i].rm_so);
}

/* the last "dwin: pointer X Y" places in text; their count */
static int pointers(const char *text, int (*at)[2], int max)
{
    int n = 0;
    for (const char *p = text; (p = strstr(p, "dwin: pointer ")); p++) {
        int x, y;
        if (sscanf(p + 14, "%d %d", &x, &y) != 2) continue;
        if (n == max) memmove(at, at + 1, (max - 1) * sizeof *at), n--;
        at[n][0] = x, at[n][1] = y;
        n++;
    }
    return n;
}

static char *tail_of(const char *s, size_t n)
{
    size_t l = strlen(s);
    return xstrdup(l > n ? s + l - n : s);
}

static void write_random(const char *path, uint64_t seed, size_t n)
{
    uint8_t *d = random_bytes(seed, n);
    write_file(path, d, n);
    free(d);
}

int main(int argc, char **argv)
{
    tool_name = "usbtest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) die("usage: usbtest KERNEL INITRD HOST_TOOLS_DIR");
    KERNEL = argv[1], INITRD = argv[2], HOST = argv[3];
    char *tmp = make_temp_dir("usbtest-");
    char *stick = xasprintf("%s/stick.img", tmp), *hubstick = xasprintf("%s/hubstick.img", tmp),
         *ssd4k = xasprintf("%s/ssd4k.img", tmp), *spare = xasprintf("%s/spare.img", tmp);
    uint64_t part_start, part_len;
    make_partitioned(stick, 64, 5, &part_start, &part_len);
    write_random(hubstick, 6, 8 << 20);
    write_random(ssd4k, 7, 32 << 20);
    write_random(spare, 8, 4 << 20);
    char *hmp = xasprintf("%s/hmp.sock", tmp), *qmp = xasprintf("%s/qmp.sock", tmp);
    char *d, *out;
    int st;

    printf("1. pc without PS/2: keyboard, mouse, tablet, hub and three disks on xHCI\n");
    struct argv x = {0};
    argv_add(&x, "-machine"), argv_add(&x, "pc,i8042=off");
    argv_add(&x, "-chardev"), argv_addf(&x, "socket,id=hmp,path=%s,server=on,wait=off", hmp);
    argv_add(&x, "-mon"), argv_add(&x, "chardev=hmp,mode=readline");
    argv_add(&x, "-qmp"), argv_addf(&x, "unix:%s,server=on,wait=off", qmp);
    static const char *const devs[] = {
        "qemu-xhci,id=xhci,p2=8,p3=8", "usb-kbd,bus=xhci.0,port=1", "usb-mouse,bus=xhci.0,port=2",
        "usb-tablet,bus=xhci.0,port=3"};
    for (int i = 0; i < 4; i++) argv_add(&x, "-device"), argv_add(&x, devs[i]);
    argv_add(&x, "-drive"), argv_addf(&x, "file=%s,if=none,id=stick,format=raw", stick);
    argv_add(&x, "-device"), argv_add(&x, "usb-storage,bus=xhci.0,port=4,drive=stick,id=stick,serial=DITTOSTICK1");
    argv_add(&x, "-device"), argv_add(&x, "usb-hub,bus=xhci.0,port=5");
    argv_add(&x, "-drive"), argv_addf(&x, "file=%s,if=none,id=hubstick,format=raw", hubstick);
    argv_add(&x, "-device"), argv_add(&x, "usb-storage,bus=xhci.0,port=5.2,drive=hubstick,id=hubstick");
    argv_add(&x, "-device"), argv_add(&x, "usb-mouse,bus=xhci.0,port=5.3");
    argv_add(&x, "-drive"), argv_addf(&x, "file=%s,if=none,id=ssd4k,format=raw", ssd4k);
    argv_add(&x, "-device"), argv_add(&x, "usb-bot,bus=xhci.0,port=6,id=bot");
    argv_add(&x, "-device"), argv_add(&x, "scsi-hd,bus=bot.0,drive=ssd4k,logical_block_size=4096,physical_block_size=4096");
    argv_add(&x, "-drive"), argv_addf(&x, "file=%s,if=none,id=spare,format=raw", spare);
    struct ditto_opts o = {.kernel = KERNEL, .initrd = INITRD, .mem = "512M", .extra = (const char *const *)argv_get(&x)};
    if (!ditto_boot(&vm, &o)) die("Ditto did not boot to a shell");
    struct monitors mon;
    monitors_open(&mon, hmp, qmp);
    char *dmesg = wait_dmesg("sdc: [0-9]+ sectors", 20);
    check("controller_found",
          re_find("xhci0: 1b36:000d xHCI 1\\.[0-9]+, 포트 16개 \\(USB 3 8개\\)", dmesg, NULL, 0) && has(dmesg, "irq 있음"),
          dmesg);
    check("keyboard_found", re_find("usb 1-[0-9]+: 키보드 준비됨 \\(QEMU USB Keyboard\\)", dmesg, NULL, 0), dmesg);
    check("mouse_found", has(dmesg, "마우스 (휠 있음) 준비됨"), dmesg);
    check("tablet_found", has(dmesg, "절대 좌표 포인터 (태블릿) 준비됨"), dmesg);
    check("stick_at_superspeed",
          re_find("usb 1-[0-9]+: 46f4:0001 QEMU USB HARDDRIVE, 저장 장치, 슈퍼스피드", dmesg, NULL, 0), dmesg);
    check("hub_found", re_find("usb 1-([0-9]+): 허브, 포트 8개", dmesg, NULL, 0), dmesg);
    check("device_behind_hub", re_find("usb 1-[0-9]+\\.2: [^\n]*저장 장치, 풀스피드", dmesg, NULL, 0), dmesg);
    free(dmesg);
    dmesg = wait_dmesg("usb 1-[0-9]+\\.3: [^\n]*QEMU USB Mouse", 20);      /* after the stick, on the same hub */
    check("mouse_behind_hub", re_find("usb 1-[0-9]+\\.3: [^\n]*QEMU USB Mouse", dmesg, NULL, 0), dmesg);
    check("controller_told_of_hub", !has(dmesg, "허브를 알리지 못했습니다"), dmesg);
    check("disk_with_4k_blocks", re_find("sd[a-c]: QEMU QEMU HARDDISK, 32 MiB, 4096바이트 블록", dmesg, NULL, 0), dmesg);
    /* the disks by their size in MiB */
    char *s64 = xstrdup("/dev/missing"), *s8 = xstrdup("/dev/missing"), *s32 = xstrdup("/dev/missing");
    {
        regmatch_t m[3];
        for (const char *p = dmesg; re_find("(sd[a-z]+): QEMU QEMU HARDDISK, ([0-9]+) MiB", p, m, 3); p += m[0].rm_eo) {
            char *name = xstrndup(p + m[1].rm_so, m[1].rm_eo - m[1].rm_so);
            int mib = atoi(p + m[2].rm_so);
            char **slot = mib == 64 ? &s64 : mib == 8 ? &s8 : mib == 32 ? &s32 : NULL;
            if (slot) free(*slot), *slot = xasprintf("/dev/%s", name);
            free(name);
        }
    }
    free(dmesg);
    char *parts = run("cat /proc/partitions", 300, NULL), *p1 = xasprintf("%s1", s64 + 5);
    check("partition_listed", has_word(parts, p1), parts);
    free(parts), free(p1);

    /* ---- the keyboard, read from the screen console's terminal ---- */
    out = run("cat /dev/tty1 > /tmp/keys & echo pid=$!; sleep 0.5", 300, NULL);
    char *keys_pid = re_group("pid=([0-9]+)", out, 1);
    free(out);
    type(&mon, "echo Hello-USB.\n");
    keys(&mon, "caps_lock");
    type(&mon, "abc");
    keys(&mon, "caps_lock");
    type(&mon, "d\n");
    keys(&mon, "alt_r");                    /* 한/영 (right Alt, as on many keyboards) */
    type(&mon, "gksrmf\n");
    keys(&mon, "alt_r");
    hold(&mon, "x", 1.5);
    sleep_s(0.2);
    type(&mon, "\n");
    sleep_s(1);
    size_t kl;
    char *kt = (char *)ditto_file("/tmp/keys", &kl);
    char *kv[8] = {"", "", "", "", "", "", "", ""};
    {
        int n = 0;
        for (char *line = kt, *next; line && n < 8; line = next) {
            next = strchr(line, '\n');
            if (next) *next++ = 0;
            kv[n++] = line;
        }
    }
    char *kr = xasprintf("[%s, %s, %s, %s]", py_repr(kv[0]), py_repr(kv[1]), py_repr(kv[2]), py_repr(kv[3]));
    check("letters_and_shift", !strcmp(kv[0], "echo Hello-USB."), kr);
    check("caps_lock", !strcmp(kv[1], "ABCd"), kr);
    check("hangul_after_hangul_key", !strcmp(kv[2], "한글"), kr);
    size_t hl = strlen(kv[3]);
    bool all_x = hl > 0 && strspn(kv[3], "x") == hl;
    check("held_key_repeats", all_x && hl >= 10 && hl <= 60, kr);
    free(kr), free(kt);
    char *c = xasprintf("kill %s", keys_pid ? keys_pid : "");
    runq(c);
    free(c), free(keys_pid);

    /* ---- the mouse and the tablet, as /dev/input/mice packets ---- */
    out = run("dd if=/dev/input/mice of=/tmp/mice bs=3 status=none & echo pid=$!; sleep 0.5", 300, NULL);
    char *mice_pid = re_group("pid=([0-9]+)", out, 1);
    free(out);
    char *mice = hmp_cmd(&mon, "info mice"), *idx = re_group("Mouse #([0-9]+): QEMU HID Mouse", mice, 1);
    free(mice);
    hmp_cmdf(&mon, "mouse_set %s", idx ? idx : "0");
    hmp_cmdf(&mon, "mouse_move 10 -5");
    sleep_s(0.3);
    hmp_cmdf(&mon, "mouse_button 1");
    sleep_s(0.3);
    hmp_cmdf(&mon, "mouse_button 0");
    sleep_s(0.5);
    size_t rl;
    uint8_t *raw = ditto_file("/tmp/mice", &rl);
    struct packet got[256];
    size_t ng = packets(raw, rl, got, 256);
    free(raw);
    d = packets_str(got, ng);
    check("mouse_moves_and_clicks",
          ng == 3 && got[0].b == 0 && got[0].dx == 10 && got[0].dy == 5 && got[1].b == 1 && !got[1].dx && !got[1].dy &&
              !got[2].b && !got[2].dx && !got[2].dy,
          d);
    free(d);
    size_t n_mouse = ng;
    tablet(&mon, 16384, 8192);
    sleep_s(0.3);
    tablet(&mon, 32767, 32767);
    sleep_s(0.5);
    raw = ditto_file("/tmp/mice", &rl);
    ng = packets(raw, rl, got, 256);
    free(raw);
    c = xasprintf("kill %s", mice_pid ? mice_pid : "");
    runq(c);
    free(c), free(mice_pid);
    /* The first position goes from the top left corner (1024x768 screen) */
    const int w = 1024, h = 768;
    int sx = 16384 * (w - 1) / 32767, sy = 8192 * (h - 1) / 32767, dx = 0, dy = 0;
    for (size_t i = n_mouse; i < ng; i++) dx += got[i].dx, dy += got[i].dy;
    char *ps = packets_str(got + (ng > n_mouse ? n_mouse : ng), ng > n_mouse ? (ng - n_mouse < 6 ? ng - n_mouse : 6) : 0);
    d = xasprintf("(%d, %d, %s)", dx, dy, ps);
    check("tablet_positions_as_movements", ng > n_mouse && dx == -2 * w + w - 1 && dy == 2 * h - (h - 1) && sx > 0 && sy > 0,
          d);
    free(d), free(ps);

    /* ---- the same pointers in the window system ----
       dwin asks for 2:1 scaling (pointer acceleration): the mouse's
       movements are scaled, the tablet's positions are not, so dwin's
       pointer lands where the host's is. */
    out = run("DWIN_DEBUG=/dev/ttyS0 dwin -e /bin/dclock > /dev/null 2>&1 & echo pid=$!; sleep 4", 300, NULL);
    char *dwin_pid = re_group("pid=([0-9]+)", out, 1);
    free(out);
    free(drain(0.5));
    tablet(&mon, 8192, 24576);
    out = drain(1.0);
    int want[2] = {8192 * (w - 1) / 32767, 24576 * (h - 1) / 32767}, at[3][2], at2[3][2];
    int na = pointers(out, at, 3);
    free(out);
    d = na ? xasprintf("((%d, %d), (%d, %d))", want[0], want[1], at[na - 1][0], at[na - 1][1])
           : xasprintf("((%d, %d), [])", want[0], want[1]);
    check("tablet_puts_dwin_pointer_there", na && at[na - 1][0] == want[0] && at[na - 1][1] == want[1], d);
    free(d);
    hmp_cmdf(&mon, "mouse_set %s", idx ? idx : "0");
    hmp_cmdf(&mon, "mouse_move 10 0");
    struct buf both = {0};
    out = drain(0.5);
    buf_adds(&both, out);
    free(out);
    hmp_cmdf(&mon, "mouse_move 0 1");
    out = drain(0.8);
    buf_adds(&both, out);
    free(out);
    int na2 = pointers((char *)both.data, at2, 3);
    buf_free(&both);
    int lx = na ? at[na - 1][0] : 0, ly = na ? at[na - 1][1] : 0;
    d = xasprintf("(%d pointer places before, %d after; last before (%d, %d), last after (%d, %d))", na, na2, lx, ly,
                  na2 ? at2[na2 - 1][0] : -1, na2 ? at2[na2 - 1][1] : -1);
    check("mouse_is_accelerated_in_dwin",
          na && na2 >= 2 && at2[na2 - 2][0] == lx + 20 && at2[na2 - 2][1] == ly && at2[na2 - 1][0] == lx + 20 &&
              at2[na2 - 1][1] == ly + 1,
          d);
    free(d);
    if (dwin_pid) {
        c = xasprintf("kill %s; sleep 1", dwin_pid);
        runq(c);
        free(c), free(dwin_pid);
    }
    free(idx);

    /* ---- the disks ---- */
    char *a = ditto_cksum(&vm, s64, true), *b = host_cksum(stick, 0, -1);
    check("stick_reads_right", !strcmp(a, b), NULL);
    free(a), free(b);
    char *dev = xasprintf("%s1", s64);
    a = ditto_cksum(&vm, dev, true), b = host_cksum(stick, part_start, part_len);
    check("partition_reads_right", !strcmp(a, b), NULL);
    free(a), free(b);
    a = ditto_cksum(&vm, s8, true), b = host_cksum(hubstick, 0, -1);
    check("stick_behind_hub_reads_right", !strcmp(a, b), NULL);
    free(a), free(b);
    a = ditto_cksum(&vm, s32, true), b = host_cksum(ssd4k, 0, -1);
    check("4k_disk_reads_right", !strcmp(a, b), NULL);
    free(a), free(b);
    c = xasprintf("dd if=%s of=/dev/null bs=1M", s64);
    out = run(c, 300, &st);
    char *speed = re_group("([0-9.]+ [MG]B/s)", out, 1);
    check("big_reads", st == 0, out);
    free(c), free(out);

    c = xasprintf("mkfs.dittofs %s", dev);
    out = run(c, 120, &st);
    check("mkfs_on_stick", st == 0, out);
    free(c), free(out);
    c = xasprintf("mount -t dittofs %s /mnt && mkdir /mnt/usb && seq 1 100000 > /mnt/usb/numbers && "
                  "cp /bin/ditto-cmd /mnt/usb/prog && echo 'USB 메모리에 썼습니다' > /mnt/usb/한글.txt && "
                  "sync && cksum /mnt/usb/prog && umount /mnt",
                  dev);
    out = run(c, 300, &st);
    check("files_written_and_unmounted", st == 0, out);
    char *prog_sum = NULL;
    {
        char *copy = xstrdup(out);
        for (char *line = copy, *next; line && !prog_sum; line = next) {
            next = strchr(line, '\n');
            if (next) *next++ = 0;
            if (ends_with(line, "/mnt/usb/prog")) {
                char f1[64] = "", f2[64] = "";
                sscanf(line, "%63s %63s", f1, f2);
                prog_sum = xasprintf("%s %s", f1, f2);
            }
        }
        free(copy);
    }
    free(c), free(out), free(dev);
    static const struct {
        long off;
        const char *data;
    } writes[] = {{4090, "USB-RMW!"}, {3 * 4096 + 100, "한글 바이트"}, {5 * 4096 - 3, "edge"}};
    st = 0;
    out = xstrdup("");
    for (int i = 0; i < 3; i++) {
        struct buf oct = {0};
        for (const uint8_t *q = (const uint8_t *)writes[i].data; *q; q++) buf_printf(&oct, "\\%03o", *q);
        c = xasprintf("printf '%s' | dd of=%s bs=1 seek=%ld conv=notrunc,fsync status=none", (char *)oct.data, s32,
                      writes[i].off);
        free(out);
        out = run(c, 300, &st);
        free(c);
        buf_free(&oct);
        if (st) break;
    }
    check("dd_writes_inside_4k_blocks", st == 0, out);
    free(out);

    /* ---- pulling a stick out and plugging one in ---- */
    char *r = qmp_cmd(&mon, "device_del", "{\"id\": \"hubstick\"}");
    out = wait_dmesg("빠졌습니다", 20);
    char *t = tail_of(out, 600);
    d = xasprintf("(%s, %s)", r, t);
    check("unplugged_stick_goes_away", !qmp_error(r) && re_find("usb 1-[0-9]+\\.2: 빠졌습니다", out, NULL, 0), d);
    free(d), free(t), free(out), free(r);
    c = xasprintf("dd if=%s of=/dev/null bs=4096 count=1 status=none", s8);
    out = run(c, 300, &st);
    check("unplugged_disk_fails_to_read", st != 0, out);
    free(c), free(out);
    r = qmp_cmd(&mon, "device_add",
                "{\"driver\": \"usb-storage\", \"bus\": \"xhci.0\", \"port\": \"7\", \"drive\": \"spare\", \"id\": \"spare\"}");
    out = wait_dmesg("QEMU QEMU HARDDISK, 4 MiB", 20);
    char *newdisk = re_group("(sd[a-z]+): QEMU QEMU HARDDISK, 4 MiB", out, 1);
    t = tail_of(out, 600);
    d = xasprintf("(%s, %s)", r, t);
    check("plugged_in_stick_appears", !qmp_error(r) && newdisk, d);
    free(d), free(t), free(out), free(r);
    if (newdisk) {
        c = xasprintf("/dev/%s", newdisk);
        a = ditto_cksum(&vm, c, true), b = host_cksum(spare, 0, -1);
        check("plugged_in_stick_reads_right", !strcmp(a, b), NULL);
        free(a), free(b), free(c), free(newdisk);
    }
    ditto_poweroff(&vm, 60);
    vm_close(&vm);
    if (speed) printf("       (read speed of the SuperSpeed stick under TCG: %s)\n", speed);
    free(speed);

    /* the partition alone, for the host tools */
    char *part = xasprintf("%s/part.img", tmp);
    {
        size_t n;
        uint8_t *all = read_file(stick, &n);
        write_file(part, all + part_start, part_len);
        free(all);
    }
    struct argv f = {0};
    argv_addf(&f, "%s/fsck.dittofs", HOST);
    argv_add(&f, part);
    struct buf fo = {0};
    int fr = run_prog(argv_get(&f), &fo, ERR_MERGE);
    check("fsck_clean", fr == 0, (char *)fo.data);
    buf_free(&fo);
    struct dfs img;
    if (!dfs_open(&img, part)) die_errno("%s", part);
    {
        struct buf want = {0};
        for (int i = 1; i <= 100000; i++) buf_printf(&want, "%d\n", i);
        size_t n;
        uint8_t *num = dfs_read(&img, "/usb/numbers", &n);
        check("host_reads_numbers", num && n == want.len && !memcmp(num, want.data, n), NULL);
        free(num);
        buf_free(&want);
        uint8_t *prog = dfs_read(&img, "/usb/prog", &n);
        if (!prog) n = 0;
        char *sum = host_cksum_bytes(prog ? prog : (uint8_t *)"", n);
        d = xasprintf("(%s, %zu)", prog_sum ? prog_sum : "None", n);
        check("host_reads_program", prog_sum && !strcmp(sum, prog_sum), d);
        free(d), free(sum), free(prog);
        static const char hangul[] = "USB 메모리에 썼습니다\n";
        uint8_t *hg = dfs_read(&img, "/usb/한글.txt", &n);
        check("host_reads_hangul_name", hg && n == strlen(hangul) && !memcmp(hg, hangul, n), NULL);
        free(hg);
    }
    dfs_close(&img);
    {
        size_t n;
        uint8_t *rawd = read_file(ssd4k, &n), *rnd = random_bytes(7, 32 << 20);
        bool ok = true;
        for (int i = 0; i < 3; i++) {
            long off = writes[i].off;
            size_t l = strlen(writes[i].data);
            ok &= !memcmp(rawd + off, writes[i].data, l);
            ok &= !memcmp(rawd + off - 16, rnd + off - 16, 16);
            ok &= !memcmp(rawd + off + l, rnd + off + l, 16);
        }
        check("host_sees_dd_bytes", ok, NULL);
        free(rawd), free(rnd);
    }

    printf("2. q35, four CPUs, NEC's xHCI controller\n");
    struct argv x2 = {0};
    argv_add(&x2, "-machine"), argv_add(&x2, "q35");
    argv_add(&x2, "-device"), argv_add(&x2, "nec-usb-xhci,id=xhci");
    argv_add(&x2, "-device"), argv_add(&x2, "usb-kbd,bus=xhci.0");
    argv_add(&x2, "-device"), argv_add(&x2, "usb-tablet,bus=xhci.0");
    argv_add(&x2, "-drive"), argv_addf(&x2, "file=%s,if=none,id=d,format=raw", hubstick);
    argv_add(&x2, "-device"), argv_add(&x2, "usb-storage,bus=xhci.0,drive=d");
    o = (struct ditto_opts){.kernel = KERNEL, .initrd = INITRD, .mem = "512M", .cpus = 4,
                            .extra = (const char *const *)argv_get(&x2)};
    if (!ditto_boot(&vm, &o)) die("Ditto did not boot to a shell");
    dmesg = wait_dmesg("sda: [0-9]+ sectors", 20);
    check("nec_controller_found", re_find("xhci0: 1033:0194 xHCI", dmesg, NULL, 0), dmesg);
    check("nec_keyboard_found", has(dmesg, "키보드 준비됨"), dmesg);
    free(dmesg);
    a = ditto_cksum(&vm, "/dev/sda", true), b = host_cksum(hubstick, 0, -1);
    d = xasprintf("(%s, %s)", a, b);
    check("nec_stick_reads_right", !strcmp(a, b), d);
    free(a), free(b), free(d);
    out = run("(cksum /dev/sda > /tmp/a &); cksum /dev/sda > /tmp/b; wait; sleep 1; cat /tmp/a /tmp/b", 300, &st);
    {
        /* the first words of the lines that are not blank, all the same */
        char *copy = xstrdup(out), *first = NULL;
        bool same = true;
        for (char *line = copy, *next; line; line = next) {
            next = strchr(line, '\n');
            if (next) *next++ = 0;
            char w0[64] = "";
            if (sscanf(line, "%63s", w0) != 1) continue;
            if (!first) first = xstrdup(w0);
            else if (strcmp(first, w0)) same = false;
        }
        check("two_readers_on_four_cpus", st == 0 && first && same, out);
        free(first), free(copy);
    }
    free(out);
    ditto_poweroff(&vm, 60);
    vm_close(&vm);

    printf("3. usb=off\n");
    static const char *const x3[] = {"-device", "qemu-xhci", "-device", "usb-kbd", NULL};
    o = (struct ditto_opts){.kernel = KERNEL, .initrd = INITRD, .mem = "256M", .append = "console=ttyS0 usb=off",
                            .extra = x3};
    if (!ditto_boot(&vm, &o)) die("Ditto did not boot to a shell");
    dmesg = run("dmesg | grep -E 'xhci|usb ' ; true", 300, NULL);
    check("usb_off_leaves_it_alone", !has(dmesg, "xhci0:") && !has(dmesg, "키보드 준비됨"), dmesg);
    free(dmesg);
    ditto_poweroff(&vm, 60);
    vm_close(&vm);

    remove_tree(tmp);
    printf("usbtest: %d passed, %d failed\n", disk_passed, disk_failed);
    return disk_failed ? 1 : 0;
}
