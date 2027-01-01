/*
 * registry.c: every setting Ditto has, and what makes each one take effect
 * (settings.h).  Grouped as the Settings app shows them.
 *
 * SPDX-License-Identifier: MIT
 */
#include "settings.h"
#include "conf.h"
#include "users.h"
#include "../../kernel/include/uapi/linux/soundcard.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define KDKBDREP 0x4B52
struct kbd_repeat { int delay, period; };

#define say(...) do { if (err && errlen) snprintf(err, errlen, __VA_ARGS__); } while (0)

/* ================================================================ */
/* categories                                                        */

const struct st_cat st_cats[] = {
    { "display", "화면", "화", 0x3b82f6, "디스플레이 모니터 display screen" },
    { "network", "네트워크", "넷", 0x0ea5e9, "인터넷 와이파이 랜 network internet" },
    { "sound", "소리", "소", 0xec4899, "오디오 스피커 음량 sound audio" },
    { "input", "입력", "입", 0x8b5cf6, "키보드 마우스 한글 input keyboard mouse" },
    { "users", "사용자", "사", 0xf59e0b, "계정 로그인 셸 users account" },
    { "time", "날짜와 시간", "시", 0x10b981, "시계 시간대 날짜 time clock" },
    { "language", "언어", "언", 0x14b8a6, "언어 로케일 language locale" },
    { "power", "전원", "전", 0xef4444, "전원 절전 power" },
    { "apps", "기본 앱과 런처", "앱", 0x6366f1, "기본 프로그램 런처 시작 메뉴 apps default launcher" },
    { "storage", "저장 장치", "저", 0xca8a04, "디스크 파티션 마운트 storage disk" },
    { "packages", "패키지", "패", 0xea580c, "pkg 저장소 업데이트 packages" },
    { "rr", "녹화·재생", "녹", 0xdb2777, "녹화 재생 되감기 record replay rr" },
    { "developer", "개발자", "개", 0x475569, "기록 로그 strace 디버그 developer logs" },
    { "update", "업데이트", "업", 0x2563eb, "업데이트 새 판 버전 다시 시작 update upgrade" },
    { "system", "시스템 정보", "정", 0x059669, "정보 사양 버전 about system" },
};
const int st_ncats = (int)(sizeof st_cats / sizeof st_cats[0]);

/* ================================================================ */
/* small helpers                                                     */

static bool write_text(const char *abs, const char *text, int mode)
{
    char p[512];
    return file_put(st_path(abs, p, sizeof p), text, mode);
}

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == ' ' || s[n - 1] == '\r' || s[n - 1] == '\t')) s[--n] = 0;
    size_t k = 0;
    while (s[k] == ' ' || s[k] == '\t') k++;
    if (k) memmove(s, s + k, n - k + 1);
}

static bool in_test(void) { const char *r = getenv("SETTINGS_ROOT"); return r && *r; }

/* Write a /proc file (the kernel's settings); quietly nothing in tests. */
static bool write_proc(const char *path, const char *v, char *err, size_t errlen)
{
    if (in_test()) return true;
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) { say("%s: %s", path, strerror(errno)); return false; }
    char b[256];
    int n = snprintf(b, sizeof b, "%s\n", v);
    bool ok = write(fd, b, (size_t)n) == n;
    int e = errno;
    close(fd);
    if (!ok) say("%s: %s", path, e == EPERM || e == EACCES ? "관리자(root)만 바꿀 수 있습니다" : strerror(e));
    return ok;
}

static bool valid_ipv4(const char *s)
{
    struct in_addr a;
    return inet_pton(AF_INET, s, &a) == 1;
}

/* ================================================================ */
/* display                                                           */

static const char *const theme_choices[] = {
    "default", "기본 (어두운 틀, 밝은 앱)", "light", "밝게", "dark", "어둡게", NULL,
};
static const char *const accent_choices[] = {
    "blue", "파랑", "violet", "보라", "green", "초록", "orange", "주황", "pink", "분홍", "teal", "청록", NULL,
};
static const char *const scale_choices[] = { "100", "100%", "200", "200% (화면이 큰 노트북)", NULL };
static const char *const night_choices[] = {
    "off", "끔", "on", "늘 켬", "evening", "저녁 7시부터 아침 7시까지", NULL,
};
static const char *const wallpaper_choices[] = {
    "default", "Ditto 기본 (빛 번짐)", "color", "단색", "image", "그림 파일", NULL,
};
static const char *const fit_choices[] = {
    "fill", "꽉 채우기 (잘라냄)", "fit", "맞추기 (여백)", "stretch", "늘이기", "center", "가운데", NULL,
};

static int list_modes(struct st_choice *out, int max)
{
    int n = 0;
    if (max > 0) {
        st_copy(out[0].value, sizeof out[0].value, "");
        st_copy(out[0].label, sizeof out[0].label, "켤 때 그대로");
        n = 1;
    }
    FILE *f = fopen("/proc/ditto/fb_modes", "re");
    if (!f) return n;
    char line[64];
    while (n < max && fgets(line, sizeof line, f)) {
        unsigned w, h;
        if (sscanf(line, "%ux%u", &w, &h) != 2) continue;
        snprintf(out[n].value, sizeof out[n].value, "%ux%u", w, h);
        snprintf(out[n].label, sizeof out[n].label, "%u × %u%s", w, h, strchr(line, '*') ? " (지금)" : "");
        n++;
    }
    fclose(f);
    return n;
}

static bool check_color(const char *v, char *err, size_t errlen)
{
    const char *p = v[0] == '#' ? v + 1 : v;
    bool ok = strlen(p) == 6;
    for (int i = 0; ok && i < 6; i++)
        ok = (p[i] >= '0' && p[i] <= '9') || ((p[i] | 0x20) >= 'a' && (p[i] | 0x20) <= 'f');
    if (!ok) say("색은 #RRGGBB 꼴입니다 (예: #1e3a5f)");
    return ok;
}

static bool check_image(const char *v, char *err, size_t errlen)
{
    if (!v[0]) return true;
    char p[512];
    FILE *f = fopen(st_path(v, p, sizeof p), "re");
    if (!f) { say("%s: 열 수 없습니다 (%s)", v, strerror(errno)); return false; }
    unsigned char m[4] = { 0 };
    size_t n = fread(m, 1, 4, f);
    fclose(f);
    bool ok = n >= 2 && ((m[0] == 'P' && (m[1] == '6' || m[1] == '3')) || (m[0] == 'B' && m[1] == 'M') ||
                         (n == 4 && m[0] == 0x89 && m[1] == 'P' && m[2] == 'N' && m[3] == 'G'));
    if (!ok) say("%s: PPM, BMP, PNG 그림만 쓸 수 있습니다", v);
    return ok;
}

static bool check_mode(const char *v, char *err, size_t errlen)
{
    if (!v[0] || in_test()) return true;
    struct st_choice c[40];
    int n = list_modes(c, 40);
    for (int i = 0; i < n; i++)
        if (!strcmp(c[i].value, v)) return true;
    say("이 화면은 %s 모드를 쓸 수 없습니다", v);
    return false;
}

/* ================================================================ */
/* network                                                           */

static const char *const method_choices[] = {
    "dhcp", "자동 (DHCP)", "static", "직접 입력 (고정 주소)", "off", "끔", NULL,
};

static int list_ifaces(struct st_choice *out, int max)
{
    int n = 0;
    if (max > 1) {                              /* the first card, whichever it is */
        st_copy(out[0].value, sizeof out[0].value, "");
        st_copy(out[0].label, sizeof out[0].label, "첫 번째 카드");
        n = 1;
    }
    FILE *f = fopen("/proc/net/dev", "re");
    if (!f) return 0;
    char line[256];
    while (n < max && fgets(line, sizeof line, f)) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        char *name = line;
        while (*name == ' ') name++;
        if (!strcmp(name, "lo")) continue;
        st_copy(out[n].value, sizeof out[n].value, name);
        snprintf(out[n].label, sizeof out[n].label, "%.32s (유선)", name);
        n++;
    }
    fclose(f);
    return n;
}

static void net_iface(char *out, size_t len)
{
    st_get("net.iface", out, len);
    if (out[0]) return;
    struct st_choice c[8];
    if (list_ifaces(c, 8) > 1) st_copy(out, len, c[1].value);
    else snprintf(out, len, "eth0");
}

static bool check_cidr(const char *v, char *err, size_t errlen)
{
    if (!v[0]) return true;
    char a[64];
    st_copy(a, sizeof a, v);
    char *slash = strchr(a, '/');
    int bits = 24;
    if (slash) {
        *slash = 0;
        char *end;
        bits = (int)strtol(slash + 1, &end, 10);
        if (*end || bits < 1 || bits > 32) { say("주소/길이 꼴입니다 (예: 192.168.0.10/24)"); return false; }
    }
    if (!valid_ipv4(a)) { say("%s: IPv4 주소가 아닙니다 (예: 192.168.0.10/24)", v); return false; }
    return true;
}

static bool check_ip(const char *v, char *err, size_t errlen)
{
    if (!v[0] || valid_ipv4(v)) return true;
    say("%s: IPv4 주소가 아닙니다", v);
    return false;
}

static bool check_ip_list(const char *v, char *err, size_t errlen)
{
    char b[256];
    st_copy(b, sizeof b, v);
    char *sv_s = NULL;
    for (char *s = strtok_r(b, " ,", &sv_s); s; s = strtok_r(NULL, " ,", &sv_s))
        if (!valid_ipv4(s)) { say("%s: IPv4 주소가 아닙니다 (여럿은 띄어 씁니다)", s); return false; }
    return true;
}

static bool check_proxy(const char *v, char *err, size_t errlen)
{
    if (!v[0] || !strncmp(v, "http://", 7) || !strncmp(v, "https://", 8) || !strncmp(v, "socks5://", 9)) {
        if (strchr(v, ' ') || strchr(v, '\'') || strchr(v, '"')) { say("주소에 빈칸이나 따옴표는 안 됩니다"); return false; }
        return true;
    }
    say("http://호스트:포트 꼴입니다 (예: http://proxy.example:3128)");
    return false;
}

static bool check_hostname(const char *v, char *err, size_t errlen)
{
    size_t n = strlen(v);
    bool ok = n > 0 && n <= 63 && v[0] != '-' && v[n - 1] != '-';
    for (size_t i = 0; ok && i < n; i++)
        ok = (v[i] >= 'a' && v[i] <= 'z') || (v[i] >= 'A' && v[i] <= 'Z') || (v[i] >= '0' && v[i] <= '9') ||
             v[i] == '-';
    if (!ok) say("컴퓨터 이름은 영문자, 숫자, -만 쓸 수 있습니다 (63자까지)");
    return ok;
}

static bool get_hostname(char *out, size_t len) { return st_read_line("/etc/hostname", out, len) && out[0]; }

static bool put_hostname(const char *v, char *err, size_t errlen)
{
    char t[80];
    snprintf(t, sizeof t, "%s\n", v);
    if (!write_text("/etc/hostname", t, 0644)) { say("/etc/hostname: %s", strerror(errno)); return false; }
    return true;
}

static bool apply_hostname(const char *v, char *err, size_t errlen)
{
    if (in_test()) return true;
    if (sethostname(v, strlen(v)) < 0) { say("컴퓨터 이름: %s", strerror(errno)); return false; }
    return true;
}

static bool write_resolv(const char *servers)
{
    char text[512];
    int o = snprintf(text, sizeof text, "# 설정 > 네트워크 (settings net.dns)\n");
    char b[256];
    st_copy(b, sizeof b, servers);
    char *sv_s = NULL;
    for (char *s = strtok_r(b, " ,", &sv_s); s && o < (int)sizeof text - 40; s = strtok_r(NULL, " ,", &sv_s))
        o += snprintf(text + o, sizeof text - (size_t)o, "nameserver %s\n", s);
    return write_text("/etc/resolv.conf", text, 0644);
}

/* The interface as the settings say: DHCP, a fixed address, or off. */
static bool apply_net(const char *unused, char *err, size_t errlen)
{
    (void)unused;
    if (in_test()) return true;
    char ifc[32], method[16], addr[64], gw[64], dns[256];
    net_iface(ifc, sizeof ifc);
    st_get("net.method", method, sizeof method);
    st_get("net.address", addr, sizeof addr);
    st_get("net.gateway", gw, sizeof gw);
    st_get("net.dns", dns, sizeof dns);
    char out[512];
    if (!strcmp(method, "off")) {
        const char *a[] = { "ifconfig", ifc, "down", NULL };
        if (st_run(a, out, sizeof out)) { trim(out); say("%s", out); return false; }
        return true;
    }
    if (!strcmp(method, "static")) {
        if (!addr[0]) return true;                      /* not filled in yet */
        if (!strchr(addr, '/')) strncat(addr, "/24", sizeof addr - strlen(addr) - 1);
        const char *a[] = { "ifconfig", ifc, addr, NULL };
        if (st_run(a, out, sizeof out)) { trim(out); say("%s", out); return false; }
        const char *d[] = { "route", "del", "default", NULL };
        st_run(d, NULL, 0);
        if (gw[0]) {
            const char *r[] = { "route", "add", "default", "gw", gw, "dev", ifc, NULL };
            if (st_run(r, out, sizeof out)) { trim(out); say("%s", out); return false; }
        }
    } else {
        const char *a[] = { "dhcp", "-q", "-t", "5", ifc, NULL };
        if (st_run(a, out, sizeof out)) { say("DHCP로 주소를 받지 못했습니다 (%s)", ifc); return false; }
    }
    if (dns[0] && !write_resolv(dns)) { say("/etc/resolv.conf: %s", strerror(errno)); return false; }
    return true;
}

static bool apply_dns(const char *v, char *err, size_t errlen)
{
    if (!v[0]) return true;                     /* the DHCP server's, from the next lease */
    if (!write_resolv(v)) { say("/etc/resolv.conf: %s", strerror(errno)); return false; }
    return true;
}

/* The proxy: /etc/environment, which login shells read (/etc/profile). */
static bool put_environment(void)
{
    char proxy[256], noproxy[256];
    st_get("net.proxy", proxy, sizeof proxy);
    st_get("net.no_proxy", noproxy, sizeof noproxy);
    char p[512];
    struct conf c;
    conf_load(&c, st_path("/etc/environment", p, sizeof p));
    static const char *const keys[] = { "http_proxy", "https_proxy", "HTTP_PROXY", "HTTPS_PROXY", "no_proxy", "NO_PROXY" };
    for (int i = 0; i < 6; i++) conf_set(&c, keys[i], NULL);
    if (proxy[0]) {
        for (int i = 0; i < 4; i++) conf_set(&c, keys[i], proxy);
        if (noproxy[0]) { conf_set(&c, "no_proxy", noproxy); conf_set(&c, "NO_PROXY", noproxy); }
    }
    /* "key = value" is not shell: environment files say key=value. */
    char text[2048];
    int o = 0;
    for (int i = 0; i < c.n && o < (int)sizeof text - 300; i++) {
        if (c.v[i].key) o += snprintf(text + o, sizeof text - (size_t)o, "%s=%s\n", c.v[i].key, c.v[i].value);
        else o += snprintf(text + o, sizeof text - (size_t)o, "%s\n", c.v[i].value);
    }
    text[o] = 0;
    conf_free(&c);
    return write_text("/etc/environment", text, 0644);
}

static bool apply_proxy(const char *v, char *err, size_t errlen)
{
    (void)v;
    if (!put_environment()) { say("/etc/environment: %s", strerror(errno)); return false; }
    return true;
}

static bool info_net(char *out, size_t len)
{
    char ifc[32];
    net_iface(ifc, sizeof ifc);
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    st_copy(r.ifr_name, sizeof r.ifr_name, ifc);
    bool up = s >= 0 && ioctl(s, SIOCGIFFLAGS, &r) == 0 && (r.ifr_flags & IFF_UP);
    char addr[INET_ADDRSTRLEN] = "", mask[INET_ADDRSTRLEN] = "";
    if (s >= 0 && ioctl(s, SIOCGIFADDR, &r) == 0)
        inet_ntop(AF_INET, &((struct sockaddr_in *)&r.ifr_addr)->sin_addr, addr, sizeof addr);
    int bits = -1;
    if (s >= 0 && ioctl(s, SIOCGIFNETMASK, &r) == 0) {
        inet_ntop(AF_INET, &((struct sockaddr_in *)&r.ifr_netmask)->sin_addr, mask, sizeof mask);
        bits = __builtin_popcount(((struct sockaddr_in *)&r.ifr_netmask)->sin_addr.s_addr);
    }
    if (s >= 0) close(s);
    if (!strcmp(addr, "0.0.0.0")) addr[0] = 0;
    char dns[128] = "";
    FILE *f = fopen("/etc/resolv.conf", "re");
    if (f) {
        char line[128];
        while (fgets(line, sizeof line, f)) {
            char a[64];
            if (sscanf(line, "nameserver %63s", a) == 1 && strlen(dns) + strlen(a) + 3 < sizeof dns) {
                if (dns[0]) strcat(dns, ", ");
                strcat(dns, a);
            }
        }
        fclose(f);
    }
    char b[8] = "";
    if (addr[0] && bits >= 0) snprintf(b, sizeof b, "/%d", bits);
    snprintf(out, len, "%s: %s%s%s%s%s%s", ifc, !up ? "꺼짐" : addr[0] ? "연결됨" : "연결 안 됨", addr[0] ? ", 주소 " : "",
             addr, b, dns[0] ? ", DNS " : "", dns);
    return true;
}

/* ================================================================ */
/* sound                                                             */

static int list_outputs(struct st_choice *out, int max)
{
    char line[160] = "";
    FILE *f = fopen("/proc/ditto/sound", "re");
    if (f) {
        if (!fgets(line, sizeof line, f)) line[0] = 0;
        fclose(f);
    }
    trim(line);
    if (max < 1) return 0;
    snprintf(out[0].value, sizeof out[0].value, "default");
    if (!strncmp(line, "card: ", 6)) {
        char *comma = strchr(line, ',');
        if (comma) *comma = 0;
        st_copy(out[0].label, sizeof out[0].label, line + 6);
    } else {
        snprintf(out[0].label, sizeof out[0].label, "소리 장치 없음");
    }
    return 1;
}

static bool mixer(unsigned long req, int level, char *err, size_t errlen)
{
    if (in_test()) return true;
    int fd = open("/dev/mixer", O_RDWR | O_CLOEXEC);
    if (fd < 0) { say("소리 장치가 없습니다 (/dev/mixer)"); return false; }
    int v = level | level << 8;
    bool ok = ioctl(fd, req, &v) == 0;
    int e = errno;
    close(fd);
    if (!ok) say("/dev/mixer: %s", strerror(e));
    return ok;
}

static bool apply_volume(const char *v, char *err, size_t errlen)
{
    (void)v;
    bool mute = st_get_bool("sound.mute");
    return mixer(SOUND_MIXER_WRITE_VOLUME, mute ? 0 : st_get_int("sound.volume"), err, errlen) &&
           mixer(SOUND_MIXER_WRITE_PCM, st_get_int("sound.app_volume"), err, errlen);
}

static bool do_test_tone(const char *v, char *err, size_t errlen)
{
    (void)v;
    if (in_test()) return true;
    if (access("/dev/dsp", F_OK) < 0) { say("소리 장치가 없습니다 (/dev/dsp)"); return false; }
    const char *a[] = { "tone", "-t", "1", "-v", "60", "440", NULL };
    if (!st_spawn(a)) { say("tone을 켜지 못했습니다"); return false; }
    return true;
}

/* ================================================================ */
/* input                                                             */

static const char *const layout_choices[] = {
    "us", "미국식 (QWERTY, 한국 키보드와 같음)", "dvorak", "드보락", "colemak", "콜맥", NULL,
};
static const char *const ime_choices[] = { "2", "두벌식 (표준)", NULL };

static bool apply_repeat(const char *v, char *err, size_t errlen)
{
    (void)v;
    if (in_test()) return true;
    int rate = st_get_int("input.repeat_rate");
    struct kbd_repeat r = { st_get_int("input.repeat_delay"), rate > 0 ? 1000 / rate : 33 };
    int fd = open("/dev/tty1", O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) { say("/dev/tty1: %s", strerror(errno)); return false; }
    bool ok = ioctl(fd, KDKBDREP, &r) == 0;
    int e = errno;
    close(fd);
    if (!ok) say("키 반복: %s", e == EPERM ? "관리자(root)만 바꿀 수 있습니다" : strerror(e));
    return ok;
}

/* ================================================================ */
/* users                                                             */

static int list_autologin(struct st_choice *out, int max)
{
    struct account a[32];
    int n = users_list(a, 32), k = 0;
    if (max > 0) {
        st_copy(out[0].value, sizeof out[0].value, "");
        snprintf(out[0].label, sizeof out[0].label, "끔 (이름과 비밀번호를 묻기)");
        k = 1;
    }
    for (int i = 0; i < n && k < max; i++, k++) {
        st_copy(out[k].value, sizeof out[k].value, a[i].name);
        snprintf(out[k].label, sizeof out[k].label, "%s%s%s%s", a[i].name, a[i].full[0] ? " (" : "", a[i].full,
                 a[i].full[0] ? ")" : "");
    }
    return k;
}

static void shell_label(const char *path, char *out, size_t len)
{
    const char *b = strrchr(path, '/');
    b = b ? b + 1 : path;
    const char *what = !strcmp(b, "fish") ? "fish" : !strcmp(b, "bash") ? "bash" : !strcmp(b, "zsh") ? "zsh"
                     : !strcmp(b, "dsh") ? "dsh (Ditto 셸)" : !strcmp(b, "sh") ? "sh (dsh)" : b;
    char p[512];
    bool there = access(st_path(path, p, sizeof p), X_OK) == 0;
    snprintf(out, len, "%.40s — %.80s%s", what, path, there ? "" : " (설치 안 됨)");
}

static int list_shells(struct st_choice *out, int max)
{
    char sh[24][128];
    int n = users_shells(sh, 24, false), k = 0;
    for (int i = 0; i < n && k < max; i++, k++) {
        st_copy(out[k].value, sizeof out[k].value, sh[i]);
        shell_label(sh[i], out[k].label, sizeof out[k].label);
    }
    return k;
}

static int list_term_shells(struct st_choice *out, int max)
{
    if (max < 1) return 0;
    st_copy(out[0].value, sizeof out[0].value, "");
    snprintf(out[0].label, sizeof out[0].label, "로그인 셸을 따름");
    return 1 + list_shells(out + 1, max - 1);
}

static bool check_shell(const char *v, char *err, size_t errlen)
{
    if (!v[0]) return true;
    char p[512];
    if (access(st_path(v, p, sizeof p), X_OK) < 0) { say("%s: 설치되어 있지 않습니다", v); return false; }
    return true;
}

static bool check_autologin(const char *v, char *err, size_t errlen)
{
    struct account a;
    if (v[0] && !users_get(v, &a)) { say("%s: 그런 사용자가 없습니다", v); return false; }
    return true;
}

static bool get_my_shell(char *out, size_t len)
{
    char me[64];
    st_user_name(me, sizeof me);
    struct account a;
    if (!users_get(me, &a)) return false;
    st_copy(out, len, a.shell);
    return true;
}

static bool put_my_shell(const char *v, char *err, size_t errlen)
{
    char me[64];
    st_user_name(me, sizeof me);
    return users_set_shell(me, v, err, errlen);
}

/* ================================================================ */
/* time                                                              */

static const char *const zones[] = {
    "Asia/Seoul", "서울", "Asia/Pyongyang", "평양", "Asia/Tokyo", "도쿄", "Asia/Shanghai", "베이징, 상하이",
    "Asia/Hong_Kong", "홍콩", "Asia/Taipei", "타이베이", "Asia/Manila", "마닐라", "Asia/Ho_Chi_Minh", "호찌민",
    "Asia/Bangkok", "방콕", "Asia/Jakarta", "자카르타", "Asia/Singapore", "싱가포르", "Asia/Kolkata", "인도",
    "Asia/Dubai", "두바이", "Asia/Vladivostok", "블라디보스토크", "Australia/Sydney", "시드니",
    "Pacific/Auckland", "오클랜드", "Pacific/Honolulu", "호놀룰루", "America/Anchorage", "앵커리지",
    "America/Los_Angeles", "로스앤젤레스", "America/Denver", "덴버", "America/Chicago", "시카고",
    "America/New_York", "뉴욕", "America/Toronto", "토론토", "America/Mexico_City", "멕시코시티",
    "America/Sao_Paulo", "상파울루", "Europe/London", "런던", "Europe/Paris", "파리", "Europe/Berlin", "베를린",
    "Europe/Madrid", "마드리드", "Europe/Rome", "로마", "Europe/Istanbul", "이스탄불", "Europe/Moscow", "모스크바",
    "Africa/Cairo", "카이로", "Africa/Johannesburg", "요하네스버그", "UTC", "협정 세계시 (UTC)", NULL,
};

#define ZONEINFO "/usr/share/zoneinfo/"

static int list_zones(struct st_choice *out, int max)
{
    int n = 0;
    for (int i = 0; zones[i] && n < max; i += 2) {
        char p[512], z[256];
        snprintf(z, sizeof z, ZONEINFO "%s", zones[i]);
        /* Seoul always: without its file Ditto keeps KST itself. */
        if (strcmp(zones[i], "Asia/Seoul") && access(st_path(z, p, sizeof p), R_OK) < 0) continue;
        st_copy(out[n].value, sizeof out[n].value, zones[i]);
        snprintf(out[n].label, sizeof out[n].label, "%s — %s", zones[i + 1], zones[i]);
        n++;
    }
    return n;
}

static bool get_zone(char *out, size_t len)
{
    if (st_read_line("/etc/timezone", out, len) && out[0]) return true;
    char p[512], l[512];
    ssize_t n = readlink(st_path("/etc/localtime", p, sizeof p), l, sizeof l - 1);
    if (n <= 0) return false;
    l[n] = 0;
    const char *z = strstr(l, "zoneinfo/");
    if (!z) return false;
    st_copy(out, len, z + 9);
    return true;
}

static bool put_zone(const char *v, char *err, size_t errlen)
{
    char t[128], p[512], z[256], zp[512];
    snprintf(t, sizeof t, "%s\n", v);
    if (!write_text("/etc/timezone", t, 0644)) { say("/etc/timezone: %s", strerror(errno)); return false; }
    snprintf(z, sizeof z, ZONEINFO "%s", v);
    st_path("/etc/localtime", p, sizeof p);
    unlink(p);
    if (access(st_path(z, zp, sizeof zp), R_OK) == 0 && symlink(z, p) < 0) {
        say("/etc/localtime: %s", strerror(errno));
        return false;
    }
    return true;
}

static bool apply_zone(const char *v, char *err, size_t errlen)
{
    (void)err; (void)errlen;
    char z[256], p[512];
    snprintf(z, sizeof z, ZONEINFO "%s", v);
    if (access(st_path(z, p, sizeof p), R_OK) == 0) {
        snprintf(z, sizeof z, ":%s", v);
        setenv("TZ", z, 1);
    } else {
        setenv("TZ", "KST-9", 1);
    }
    tzset();
    return true;
}

static bool info_now(char *out, size_t len)
{
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    static const char *const wd[] = { "일", "월", "화", "수", "목", "금", "토" };
    snprintf(out, len, "%d년 %d월 %d일 (%s) %02d:%02d:%02d %s", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             wd[tm.tm_wday], tm.tm_hour, tm.tm_min, tm.tm_sec, tm.tm_zone ? tm.tm_zone : "");
    return true;
}

/* The ntp daemon (settings ntpd): its pid in this file while it runs. */
#define NTPD_PID "/tmp/.ditto-ntpd.pid"

static void ntpd_stop(void)
{
    char b[32];
    if (!st_read_line(NTPD_PID, b, sizeof b)) return;
    pid_t p = (pid_t)atoi(b);
    if (p > 1) kill(p, SIGTERM);
    unlink(NTPD_PID);
}

static bool apply_ntp(const char *v, char *err, size_t errlen)
{
    (void)err; (void)errlen;
    if (in_test()) return true;
    ntpd_stop();
    if (!strcmp(v, "on")) {
        const char *a[] = { "settings", "ntpd", NULL };
        st_spawn(a);
    }
    return true;
}

static bool do_sync(const char *v, char *err, size_t errlen)
{
    (void)v;
    char server[128];
    st_get("time.ntp_server", server, sizeof server);
    double off;
    return st_ntp_sync(server, &off, err, errlen);
}

/* "2026-12-24 15:30" (or with :ss) in local time. */
static bool parse_when(const char *v, time_t *out)
{
    struct tm tm = { 0 };
    int n = sscanf(v, "%d-%d-%d %d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min, &tm.tm_sec);
    if (n < 5) return false;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    tm.tm_isdst = -1;
    if (tm.tm_year < 100 || tm.tm_mon < 0 || tm.tm_mon > 11 || tm.tm_mday < 1 || tm.tm_mday > 31 ||
        tm.tm_hour > 23 || tm.tm_min > 59 || tm.tm_sec > 60)
        return false;
    *out = mktime(&tm);
    return *out != (time_t)-1;
}

static bool do_set_time(const char *v, char *err, size_t errlen)
{
    time_t t;
    if (!parse_when(v, &t)) { say("'2026-12-24 15:30' 꼴로 적습니다"); return false; }
    if (st_get_bool("time.ntp")) { say("자동으로 맞추기(NTP)를 끈 뒤에 직접 맞출 수 있습니다"); return false; }
    if (in_test()) return true;
    struct timespec ts = { t, 0 };
    if (clock_settime(CLOCK_REALTIME, &ts) < 0) {
        say("시계를 바꾸지 못했습니다: %s", errno == EPERM ? "관리자(root)만 바꿀 수 있습니다" : strerror(errno));
        return false;
    }
    return true;
}

/* ================================================================ */
/* language                                                          */

static const char *const locale_choices[] = {
    "ko_KR.UTF-8", "한국어", "en_US.UTF-8", "English (US)", "C.UTF-8", "기본 (C, 영어 메시지)", NULL,
};

static bool get_locale(char *out, size_t len)
{
    char p[512];
    struct conf c;
    conf_load(&c, st_path("/etc/locale.conf", p, sizeof p));
    const char *v = conf_get(&c, "LANG");
    bool ok = v && *v;
    if (ok) st_copy(out, len, v);
    conf_free(&c);
    return ok;
}

static bool put_locale(const char *v, char *err, size_t errlen)
{
    char t[128];
    snprintf(t, sizeof t, "LANG=%s\n", v);
    if (!write_text("/etc/locale.conf", t, 0644)) { say("/etc/locale.conf: %s", strerror(errno)); return false; }
    return true;
}

/* ================================================================ */
/* power                                                             */

static const char *const blank_choices[] = {
    "0", "끄지 않음", "1", "1분", "2", "2분", "5", "5분", "10", "10분", "15", "15분", "30", "30분", "60", "1시간", NULL,
};
static const char *const button_choices[] = {
    "poweroff", "전원 끄기", "reboot", "다시 시작", "ignore", "아무것도 안 함", NULL,
};

static bool apply_button(const char *v, char *err, size_t errlen)
{
    if (access("/proc/ditto/power_button", F_OK) < 0 && !in_test()) return true;
    return write_proc("/proc/ditto/power_button", v, err, errlen);
}

static bool info_suspend(char *out, size_t len)
{
    snprintf(out, len, "이 컴퓨터에서는 아직 대기 모드(절전)를 쓸 수 없습니다. 화면 끄기는 됩니다.");
    return true;
}

/* ================================================================ */
/* default apps                                                      */

struct app_kind {
    const char *key;
    const char *mimes;          /* the first is what mimeapps.list keeps it under */
    const char *def;            /* the desktop id */
};
static const struct app_kind kinds[] = {
    { "apps.browser", "x-scheme-handler/http x-scheme-handler/https text/html", "ditto-firefox.desktop" },
    { "apps.editor", "text/plain text/x-csrc text/x-chdr text/markdown application/x-shellscript", "ditto-dedit.desktop" },
    { "apps.files", "inode/directory", "ditto-dfiles.desktop" },
    { "apps.image", "image/x-portable-pixmap image/png image/bmp image/jpeg", "ditto-dpaint.desktop" },
    { "apps.terminal", "x-scheme-handler/terminal", "ditto-dterm.desktop" },
};

static const struct app_kind *kind_of(const char *key)
{
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++)
        if (!strcmp(kinds[i].key, key)) return &kinds[i];
    return NULL;
}

static const char *const app_dirs[] = {
    "/usr/lib/ditto/applications", "/usr/share/applications", "/usr/local/share/applications",
    "/.linux/usr/share/applications", "/.linux/usr/local/share/applications",
};

struct dentry {
    char name[96], exec[256], mimes[512], cats[128];
    bool terminal, linux_app;
};

static bool read_desktop(const char *path, struct dentry *d)
{
    char p[512];
    char *text = file_get(st_path(path, p, sizeof p), NULL);
    if (!text) return false;
    memset(d, 0, sizeof *d);
    char name_ko[96] = "";
    bool in = false, hidden = false;
    char *sv_l = NULL;
    for (char *l = strtok_r(text, "\n", &sv_l); l; l = strtok_r(NULL, "\n", &sv_l)) {
        trim(l);
        if (l[0] == '[') { in = !strcmp(l, "[Desktop Entry]"); continue; }
        if (!in) continue;
        char *eq = strchr(l, '=');
        if (!eq) continue;
        *eq = 0;
        const char *k = l, *v = eq + 1;
        if (!strcmp(k, "Name")) st_copy(d->name, sizeof d->name, v);
        else if (!strcmp(k, "Name[ko]")) st_copy(name_ko, sizeof name_ko, v);
        else if (!strcmp(k, "Exec")) st_copy(d->exec, sizeof d->exec, v);
        else if (!strcmp(k, "MimeType")) st_copy(d->mimes, sizeof d->mimes, v);
        else if (!strcmp(k, "Categories")) st_copy(d->cats, sizeof d->cats, v);
        else if (!strcmp(k, "Terminal")) d->terminal = !strcmp(v, "true");
        else if (!strcmp(k, "Hidden") && !strcmp(v, "true")) hidden = true;
    }
    free(text);
    if (name_ko[0]) st_copy(d->name, sizeof d->name, name_ko);
    return !hidden && d->name[0] && d->exec[0];
}

/* Where the desktop file of an id is. */
static bool find_desktop(const char *id, struct dentry *d)
{
    if (!id[0] || strchr(id, '/')) return false;
    for (size_t i = 0; i < sizeof app_dirs / sizeof *app_dirs; i++) {
        char path[512];
        snprintf(path, sizeof path, "%s/%s", app_dirs[i], id);
        if (read_desktop(path, d)) {
            d->linux_app = strstr(app_dirs[i], "/ditto/applications") == NULL;
            return true;
        }
    }
    return false;
}

static bool handles(const struct dentry *d, const struct app_kind *k)
{
    if (!strcmp(k->key, "apps.terminal")) return strstr(d->cats, "TerminalEmulator") != NULL;
    char m[256];
    st_copy(m, sizeof m, k->mimes);
    char *sv_t = NULL;
    for (char *t = strtok_r(m, " ", &sv_t); t; t = strtok_r(NULL, " ", &sv_t)) {
        char want[96];
        snprintf(want, sizeof want, "%s;", t);
        if (strstr(d->mimes, want) || !strcmp(d->mimes, t)) return true;
    }
    return false;
}

static int list_apps_for(const char *key, struct st_choice *out, int max)
{
    const struct app_kind *k = kind_of(key);
    int n = 0;
    if (!k) return 0;
    for (size_t i = 0; i < sizeof app_dirs / sizeof *app_dirs && n < max; i++) {
        char p[512];
        DIR *dir = opendir(st_path(app_dirs[i], p, sizeof p));
        if (!dir) continue;
        struct dirent *e;
        while ((e = readdir(dir)) && n < max) {
            size_t l = strlen(e->d_name);
            if (l < 9 || strcmp(e->d_name + l - 8, ".desktop")) continue;
            char path[512];
            snprintf(path, sizeof path, "%s/%s", app_dirs[i], e->d_name);
            struct dentry d;
            if (!read_desktop(path, &d) || !handles(&d, k)) continue;
            bool dup = false;
            for (int j = 0; j < n; j++) dup |= !strcmp(out[j].value, e->d_name);
            if (dup) continue;
            st_copy(out[n].value, sizeof out[n].value, e->d_name);
            snprintf(out[n].label, sizeof out[n].label, "%s%s", d.name,
                     strstr(app_dirs[i], "/ditto/applications") == NULL ? " (리눅스 프로그램)" : "");
            n++;
        }
        closedir(dir);
    }
    return n;
}

#define LIST_APPS(name, key) \
    static int name(struct st_choice *o, int m) { return list_apps_for(key, o, m); }
LIST_APPS(list_browser, "apps.browser")
LIST_APPS(list_editor, "apps.editor")
LIST_APPS(list_files, "apps.files")
LIST_APPS(list_image, "apps.image")
LIST_APPS(list_terminal, "apps.terminal")

static void mimeapps_path(char *out, size_t len)
{
    char h[256];
    st_home(h, sizeof h);
    snprintf(out, len, "%s/.config/mimeapps.list", h);
}

/* [Default Applications] of ~/.config/mimeapps.list; key=value lines. */
static bool mime_default(const char *mime, char *out, size_t len)
{
    char p[512];
    mimeapps_path(p, sizeof p);
    char *text = file_get(p, NULL);
    if (!text) return false;
    bool in = false, found = false;
    char *sv_l = NULL;
    for (char *l = strtok_r(text, "\n", &sv_l); l && !found; l = strtok_r(NULL, "\n", &sv_l)) {
        trim(l);
        if (l[0] == '[') { in = !strcmp(l, "[Default Applications]"); continue; }
        char *eq = strchr(l, '=');
        if (!in || !eq) continue;
        *eq = 0;
        if (strcmp(l, mime)) continue;
        char *v = eq + 1, *semi = strchr(v, ';');
        if (semi) *semi = 0;
        st_copy(out, len, v);
        found = out[0] != 0;
    }
    free(text);
    return found;
}

static bool put_mime_defaults(const struct app_kind *k, const char *id, char *err, size_t errlen)
{
    char p[512];
    mimeapps_path(p, sizeof p);
    char *text = file_get(p, NULL);
    /* Keep every other line; the kind's types go into [Default Applications]. */
    size_t cap = (text ? strlen(text) : 0) + 2048;
    char *out = malloc(cap);
    if (!out) return false;
    size_t o = 0;
    bool in = false, wrote = false;
    char types[256];
    snprintf(types, sizeof types, " %s ", k->mimes);
    if (text) {
        char *sv_l = NULL;
        for (char *l = strtok_r(text, "\n", &sv_l); l; l = strtok_r(NULL, "\n", &sv_l)) {
            char line[1024];
            st_copy(line, sizeof line, l);
            trim(line);
            if (line[0] == '[') {
                if (in && !wrote) {
                    for (char *t = types + 1; *t;) {
                        char *sp = strchr(t, ' ');
                        if (!sp) break;
                        o += (size_t)snprintf(out + o, cap - o, "%.*s=%s;\n", (int)(sp - t), t, id);
                        t = sp + 1;
                    }
                    wrote = true;
                }
                in = !strcmp(line, "[Default Applications]");
            } else if (in) {
                char *eq = strchr(line, '=');
                if (eq) {
                    char key[160];
                    snprintf(key, sizeof key, " %.*s ", (int)(eq - line), line);
                    if (strstr(types, key)) continue;
                }
            }
            o += (size_t)snprintf(out + o, cap - o, "%s\n", l);
        }
    }
    if (!wrote) {
        if (!in) o += (size_t)snprintf(out + o, cap - o, "%s[Default Applications]\n", o ? "\n" : "");
        for (char *t = types + 1; *t;) {
            char *sp = strchr(t, ' ');
            if (!sp) break;
            o += (size_t)snprintf(out + o, cap - o, "%.*s=%s;\n", (int)(sp - t), t, id);
            t = sp + 1;
        }
    }
    out[o] = 0;
    bool ok = file_put(p, out, 0644);
    free(out);
    free(text);
    if (!ok) say("%s: %s", p, strerror(errno));
    return ok;
}

#define APP_KEYS(kname, key)                                                                   \
    static bool get_##kname(char *o, size_t l)                                                 \
    {                                                                                          \
        const struct app_kind *k = kind_of(key);                                               \
        char first[96];                                                                        \
        sscanf(k->mimes, "%95s", first);                                                       \
        return mime_default(first, o, l);                                                      \
    }                                                                                          \
    static bool put_##kname(const char *v, char *err, size_t errlen)                           \
    {                                                                                          \
        return put_mime_defaults(kind_of(key), v, err, errlen);                                \
    }
APP_KEYS(browser, "apps.browser")
APP_KEYS(editor, "apps.editor")
APP_KEYS(files, "apps.files")
APP_KEYS(image, "apps.image")
APP_KEYS(terminal, "apps.terminal")

bool st_default_app(const char *mime, char *cmd, size_t len)
{
    char id[160] = "";
    if (!mime_default(mime, id, sizeof id)) {
        for (size_t i = 0; i < sizeof kinds / sizeof *kinds && !id[0]; i++) {
            char m[256];
            snprintf(m, sizeof m, " %s ", kinds[i].mimes);
            char want[100];
            snprintf(want, sizeof want, " %s ", mime);
            if (strstr(m, want)) {
                char first[96];
                sscanf(kinds[i].mimes, "%95s", first);
                if (!mime_default(first, id, sizeof id)) st_copy(id, sizeof id, kinds[i].def);
            }
        }
    }
    struct dentry d;
    if (!id[0] || !find_desktop(id, &d)) return false;
    if (d.linux_app) snprintf(cmd, len, "/lib/ditto/linux-app %s %s", d.terminal ? "terminal" : "window", d.exec);
    else st_copy(cmd, len, d.exec);
    return true;
}

/* ================================================================ */
/* packages                                                          */

static const char *const mirror_choices[] = {
    "kakao", "카카오 미러 (한국, 빠름)", "main", "기본 저장소", "custom", "직접 입력", NULL,
};

static const char *const mirror_urls[] = { "kakao", "http://mirror.kakao.com/ubuntu", "main", "http://archive.ubuntu.com/ubuntu" };

/* The mirror list apt goes down: in the one tree, or the Linux partition. */
static bool mirror_file(char *out, size_t len)
{
    static const char *const at[] = { "/etc/apt/ditto-mirrors.txt", "/.linux/etc/apt/ditto-mirrors.txt" };
    char p[512];
    for (int i = 0; i < 2; i++)
        if (access(st_path(at[i], p, sizeof p), F_OK) == 0) { st_copy(out, len, p); return true; }
    return false;
}

static bool apply_mirror(const char *v, char *err, size_t errlen)
{
    (void)v;
    char which[32], url[256], path[512];
    st_get("pkg.mirror", which, sizeof which);
    st_get("pkg.mirror_url", url, sizeof url);
    if (!mirror_file(path, sizeof path)) return true;      /* no Linux programs yet: kept for later */
    char text[600];
    const char *first = !strcmp(which, "custom") ? url : !strcmp(which, "main") ? mirror_urls[3] : mirror_urls[1];
    const char *second = !strcmp(which, "main") ? mirror_urls[1] : mirror_urls[3];
    if (!first[0]) return true;
    snprintf(text, sizeof text, "%s\n%s\n", first, second);
    if (!file_put(path, text, 0644)) { say("저장소 목록: %s", strerror(errno)); return false; }
    return true;
}

static bool check_url(const char *v, char *err, size_t errlen)
{
    if (!v[0] || !strncmp(v, "http://", 7) || !strncmp(v, "https://", 8)) {
        if (strchr(v, ' ')) { say("주소에 빈칸은 안 됩니다"); return false; }
        return true;
    }
    say("http:// 또는 https://로 시작하는 주소입니다");
    return false;
}

static bool do_pkg_update(const char *v, char *err, size_t errlen)
{
    (void)v;
    if (in_test()) return true;
    const char *a[] = { "dterm", "/bin/sh", "-c", "pkg update; echo; echo '끝났습니다. 창을 닫아도 됩니다.'; sleep 600", NULL };
    if (!st_spawn(a)) { say("터미널을 켜지 못했습니다"); return false; }
    return true;
}

/* ================================================================ */
/* update: what `ditto update` (user/sbin/bundle.h) is doing, read from  */
/* the status file it keeps; the buttons run that same command          */

#define UPD_STATUS "/run/ditto/update/status"

/* One key of the status file ("" when there is none). */
static void upd_get(const char *key, char *out, size_t len)
{
    char p[512], line[700];
    out[0] = 0;
    FILE *f = fopen(st_path(UPD_STATUS, p, sizeof p), "re");
    if (!f) return;
    size_t kl = strlen(key);
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, kl) && line[kl] == '=') {
            snprintf(out, len, "%s", line + kl + 1);
            trim(out);
            break;
        }
    fclose(f);
}

/* A ditto update still at work: a state part way, written by a process
   that is still there (one that was stopped half way does not hold the
   buttons back). */
static bool upd_dead(void)
{
    char pid[16];
    upd_get("pid", pid, sizeof pid);
    return pid[0] && kill((pid_t)atoi(pid), 0) < 0 && errno == ESRCH;
}

static bool upd_busy(void)
{
    char s[32];
    upd_get("state", s, sizeof s);
    bool part_way = !strcmp(s, "checking") || !strcmp(s, "downloading") || !strcmp(s, "verifying") || !strcmp(s, "installing");
    char pid[16];
    upd_get("pid", pid, sizeof pid);
    return part_way && pid[0] && !upd_dead();
}

static bool info_upd_current(char *out, size_t len)
{
    char rel[256] = "", commit[96] = "", p[512], line[90];
    st_read_line("/etc/ditto-release", rel, sizeof rel);
    FILE *f = fopen(st_path("/usr/lib/ditto/build", p, sizeof p), "re");
    if (!f) f = fopen(st_path("/lib/ditto/build", p, sizeof p), "re");
    while (f && fgets(line, sizeof line, f))
        if (!strncmp(line, "commit=", 7)) { snprintf(commit, sizeof commit, "%s", line + 7); trim(commit); }
    if (f) fclose(f);
    if (rel[0]) snprintf(out, len, "%s%s", rel, strstr(commit, "-dirty") ? ", 고친 채로 빌드" : "");
    else snprintf(out, len, "%s", commit[0] ? commit : "알 수 없음");
    return true;
}

static bool info_upd_state(char *out, size_t len)
{
    char s[32], label[96], pc[16];
    upd_get("state", s, sizeof s);
    upd_get("label", label, sizeof label);
    upd_get("progress", pc, sizeof pc);
    bool part_way = !strcmp(s, "checking") || !strcmp(s, "downloading") || !strcmp(s, "verifying") || !strcmp(s, "installing");
    if (!s[0]) snprintf(out, len, "아직 찾아보지 않았습니다");
    else if (part_way && upd_dead()) snprintf(out, len, "중간에 멈췄습니다. 다시 찾아 보세요 (디스크는 그대로입니다)");
    else if (!strcmp(s, "checking")) snprintf(out, len, "찾는 중...");
    else if (!strcmp(s, "downloading")) snprintf(out, len, "받는 중 %s%% (%s)", pc[0] ? pc : "0", label);
    else if (!strcmp(s, "verifying")) snprintf(out, len, "확인하는 중 (서명, SHA-256)");
    else if (!strcmp(s, "installing")) snprintf(out, len, "디스크에 넣는 중 (%s)", label);
    else if (!strcmp(s, "ready")) snprintf(out, len, "%s를 넣었습니다. 다시 시작하면 켜집니다", label);
    else if (!strcmp(s, "latest")) snprintf(out, len, "최신입니다 (%s)", label);
    else if (!strcmp(s, "found")) snprintf(out, len, "새 판이 있습니다: %s", label);
    else if (!strcmp(s, "error")) snprintf(out, len, "실패했습니다 (아래 마지막 오류)");
    else snprintf(out, len, "%s", s);
    return true;
}

static bool info_upd_source(char *out, size_t len)
{
    upd_get("source", out, len);
    if (!out[0]) snprintf(out, len, "-");
    return true;
}

static bool info_upd_error(char *out, size_t len)
{
    upd_get("error", out, len);
    if (!out[0]) snprintf(out, len, "없음");
    return true;
}

/* `ditto update ARG`, away from the app (its state shows in the rows). */
static bool upd_run(const char *arg, char *err, size_t errlen)
{
    if (in_test()) return true;
    if (upd_busy()) {
        say("업데이트를 이미 하고 있습니다");
        return false;
    }
    /* the state at once, so the page does not show the last run's */
    mkdir("/run/ditto/update", 0755);
    FILE *f = fopen(UPD_STATUS, "we");
    if (f) { fprintf(f, "state=checking\n"); fclose(f); }
    const char *a[] = { "/usr/lib/ditto/bin/ditto", "update", arg, NULL };
    if (access(a[0], X_OK)) a[0] = "/bin/ditto";
    if (!st_spawn(a)) { say("ditto update를 켜지 못했습니다"); return false; }
    return true;
}

static bool do_upd_find(const char *v, char *err, size_t errlen) { (void)v; return upd_run("--find", err, errlen); }
static bool do_upd_install(const char *v, char *err, size_t errlen) { (void)v; return upd_run("--later", err, errlen); }

static bool do_upd_reboot(const char *v, char *err, size_t errlen)
{
    (void)v;
    char s[32];
    upd_get("state", s, sizeof s);
    if (strcmp(s, "ready")) { say("다시 시작해서 켤 새 판이 아직 없습니다"); return false; }
    if (in_test()) return true;
    const char *a[] = { "reboot", NULL };
    if (!st_spawn(a)) { say("다시 시작하지 못했습니다"); return false; }
    return true;
}

static bool do_upd_later(const char *v, char *err, size_t errlen)
{
    (void)v;
    char s[32];
    upd_get("state", s, sizeof s);
    if (strcmp(s, "ready")) { say("기다리는 새 판이 없습니다"); return false; }
    say("나중에: 다음에 켤 때 새 판으로 켜집니다. 열린 창은 그대로입니다");
    return true;
}

/* ================================================================ */
/* developer                                                         */

static const char *const strace_choices[] = {
    "off", "끔", "on", "모든 프로그램", "some", "고른 프로그램만", NULL,
};

static bool apply_strace(const char *v, char *err, size_t errlen)
{
    (void)v;
    char mode[16], progs[200];
    st_get("dev.strace", mode, sizeof mode);
    st_get("dev.strace_programs", progs, sizeof progs);
    for (char *p = progs; *p; p++)
        if (*p == ' ') *p = ',';
    const char *w = !strcmp(mode, "on") ? "on" : !strcmp(mode, "some") && progs[0] ? progs : "off";
    if (access("/proc/ditto/strace", F_OK) < 0 && !in_test()) return true;
    return write_proc("/proc/ditto/strace", w, err, errlen);
}

/* ================================================================ */
/* system information                                                */

static bool info_cpu(char *out, size_t len)
{
    FILE *f = fopen("/proc/cpuinfo", "re");
    char line[256], model[160] = "";
    int cpus = 0;
    if (f) {
        while (fgets(line, sizeof line, f)) {
            if (!strncmp(line, "processor", 9)) cpus++;
            if (!model[0] && !strncmp(line, "model name", 10)) {
                char *c = strchr(line, ':');
                if (c) { st_copy(model, sizeof model, c + 1); trim(model); }
            }
        }
        fclose(f);
    }
    snprintf(out, len, "%s, %d개", model[0] ? model : "알 수 없음", cpus ? cpus : 1);
    return true;
}

static const char *pci_vendor(unsigned v)
{
    switch (v) {
    case 0x10de: return "NVIDIA";
    case 0x1002: return "AMD";
    case 0x8086: return "Intel";
    case 0x1234: return "QEMU 표준 VGA";
    case 0x1af4: return "virtio GPU";
    case 0x80ee: return "VirtualBox";
    case 0x15ad: return "VMware";
    }
    return NULL;
}

static bool info_gpu(char *out, size_t len)
{
    FILE *f = fopen("/proc/ditto/pci", "re");
    char line[256];
    out[0] = 0;
    if (f) {
        while (fgets(line, sizeof line, f)) {
            unsigned b, s, fn, ven, dev, cls;
            char drv[64] = "-";
            if (sscanf(line, "%x:%x.%x %x:%x %4x", &b, &s, &fn, &ven, &dev, &cls) != 6) continue;
            if (cls >> 8 != 0x03) continue;
            char *last = strrchr(line, ' ');
            if (last) { st_copy(drv, sizeof drv, last + 1); trim(drv); }
            const char *name = pci_vendor(ven);
            char one[160];
            if (name) snprintf(one, sizeof one, "%s (%04x:%04x)", name, ven, dev);
            else snprintf(one, sizeof one, "%04x:%04x", ven, dev);
            if (strlen(out) + strlen(one) + 4 < len) {
                if (out[0]) strcat(out, ", ");
                strcat(out, one);
            }
        }
        fclose(f);
    }
    char mode[64] = "";
    FILE *m = fopen("/proc/ditto/fb_modes", "re");
    if (m) {
        while (fgets(line, sizeof line, m))
            if (strchr(line, '*')) { sscanf(line, "%63s", mode); break; }
        fclose(m);
    }
    if (!out[0]) snprintf(out, len, "알 수 없음");
    if (mode[0] && strlen(out) + strlen(mode) + 12 < len) {
        strcat(out, ", 화면 ");
        strcat(out, mode);
    }
    return true;
}

static bool info_memory(char *out, size_t len)
{
    FILE *f = fopen("/proc/meminfo", "re");
    long total = 0, avail = 0;
    char line[128];
    if (f) {
        while (fgets(line, sizeof line, f)) {
            sscanf(line, "MemTotal: %ld", &total);
            sscanf(line, "MemAvailable: %ld", &avail);
        }
        fclose(f);
    }
    snprintf(out, len, "%.1f GiB 중 %.1f GiB 사용 중", total / 1048576.0, (total - avail) / 1048576.0);
    return true;
}

static bool info_kernel(char *out, size_t len)
{
    char r[64] = "", v[128] = "";
    st_read_line("/proc/sys/kernel/osrelease", r, sizeof r);
    st_read_line("/proc/sys/kernel/version", v, sizeof v);
    snprintf(out, len, "Ditto 커널 %s (%s)", r, v);
    return true;
}

static bool info_ditto(char *out, size_t len)
{
    char v[128] = "", rel[256] = "";
    st_read_line("/proc/ditto/version", v, sizeof v);
    st_read_line("/etc/ditto-release", rel, sizeof rel);
    snprintf(out, len, "%s%s%s", v[0] ? v : "Ditto", rel[0] ? ", " : "", rel);
    return true;
}

static bool info_uptime(char *out, size_t len)
{
    char b[64] = "";
    st_read_line("/proc/uptime", b, sizeof b);
    long s = atol(b);
    if (s >= 86400) snprintf(out, len, "%ld일 %ld시간 %ld분", s / 86400, s / 3600 % 24, s / 60 % 60);
    else if (s >= 3600) snprintf(out, len, "%ld시간 %ld분", s / 3600, s / 60 % 60);
    else snprintf(out, len, "%ld분 %ld초", s / 60, s % 60);
    return true;
}

static bool info_disk(char *out, size_t len)
{
    struct statvfs v;
    if (statvfs("/", &v) < 0) return false;
    double total = (double)v.f_blocks * v.f_frsize, freeb = (double)v.f_bavail * v.f_frsize;
    snprintf(out, len, "/ : %.1f GiB 중 %.1f GiB 남음", total / 1073741824.0, freeb / 1073741824.0);
    return true;
}

/* ================================================================ */
/* the table                                                         */

#define CHOICE(c) .type = ST_CHOICE, .choices = (c)
#define LIST(f) .type = ST_CHOICE, .list = (f)
#define INT(lo, hi, st, u) .type = ST_INT, .min = (lo), .max = (hi), .step = (st), .unit = (u)

const struct setting st_table[] = {
    /* ---- 화면 ---- */
    { "display.resolution", "display", "해상도", "화면의 가로 × 세로 점 수", "해상도 resolution 크기 모드",
      LIST(list_modes), .def = "", .flags = ST_ADMIN, .when = ST_NOW, .check = check_mode },
    { "display.refresh", "display", "화면 주사율", "가상 기계와 지금 드라이버의 화면은 60Hz로 정해져 있습니다",
      "주사율 refresh hz", .type = ST_CHOICE, .choices = (const char *const[]){ "60", "60Hz", NULL }, .def = "60" },
    { "display.scale", "display", "배율", "글자와 창을 두 배로 크게 (1920 × 1080 이상인 화면에서)", "배율 크기 scale hidpi",
      CHOICE(scale_choices), .def = "100", .flags = ST_USER, .when = ST_NOW },
    { "display.theme", "display", "테마", "창 틀, 작업 표시줄, 앱의 밝기", "다크 모드 라이트 모드 밝게 어둡게 theme dark light",
      CHOICE(theme_choices), .def = "default", .flags = ST_USER, .when = ST_NOW },
    { "display.accent", "display", "강조 색", "눌린 단추, 고른 것, 켜진 창의 색", "색 accent color",
      CHOICE(accent_choices), .def = "blue", .flags = ST_USER, .when = ST_NOW },
    { "display.wallpaper", "display", "배경", NULL, "배경 화면 바탕 wallpaper background",
      CHOICE(wallpaper_choices), .def = "default", .flags = ST_USER, .when = ST_NOW },
    { "display.wallpaper_color", "display", "배경 색", "#RRGGBB", "배경 색 wallpaper color",
      .type = ST_TEXT, .def = "#1e2a3a", .flags = ST_USER, .when = ST_NOW, .needs = "display.wallpaper=color",
      .check = check_color },
    { "display.wallpaper_file", "display", "배경 그림", "PPM, BMP, PNG 파일", "배경 그림 사진 wallpaper image",
      .type = ST_TEXT, .def = "", .flags = ST_USER, .when = ST_NOW, .needs = "display.wallpaper=image",
      .check = check_image },
    { "display.wallpaper_fit", "display", "그림 맞추기", NULL, "배경 맞추기 fit",
      CHOICE(fit_choices), .def = "fill", .flags = ST_USER, .when = ST_NOW, .needs = "display.wallpaper=image" },
    { "display.night_light", "display", "야간 모드", "화면의 푸른 빛을 줄여 눈이 덜 피곤하게", "야간 모드 블루라이트 night light",
      CHOICE(night_choices), .def = "off", .flags = ST_USER, .when = ST_NOW },
    { "display.night_strength", "display", "야간 모드 세기", NULL, "야간 세기",
      INT(10, 90, 10, "%"), .def = "50", .flags = ST_USER, .when = ST_NOW, .needs = "display.night_light=on|evening" },

    /* ---- 네트워크 ---- */
    { "net.status", "network", "상태", NULL, "연결 상태 주소 status", .type = ST_INFO, .get = info_net },
    { "net.iface", "network", "유선 연결", "설정할 네트워크 카드", "인터페이스 이더넷 interface ethernet",
      LIST(list_ifaces), .def = "", .flags = ST_ADMIN, .when = ST_NOW, .apply = apply_net },
    { "net.method", "network", "주소 받기", NULL, "dhcp 고정 ip static",
      CHOICE(method_choices), .def = "dhcp", .flags = ST_ADMIN, .when = ST_NOW, .apply = apply_net },
    { "net.address", "network", "IP 주소", "주소/길이 (예: 192.168.0.10/24)", "ip 주소 마스크 address netmask",
      .type = ST_TEXT, .def = "", .flags = ST_ADMIN, .when = ST_NOW, .needs = "net.method=static",
      .check = check_cidr, .apply = apply_net },
    { "net.gateway", "network", "게이트웨이", "예: 192.168.0.1", "게이트웨이 라우터 gateway router",
      .type = ST_TEXT, .def = "", .flags = ST_ADMIN, .when = ST_NOW, .needs = "net.method=static",
      .check = check_ip, .apply = apply_net },
    { "net.dns", "network", "DNS 서버", "비우면 DHCP가 알려 준 것. 여럿은 띄어서", "dns 네임서버 nameserver",
      .type = ST_TEXT, .def = "", .flags = ST_ADMIN, .when = ST_NOW, .check = check_ip_list, .apply = apply_dns },
    { "net.proxy", "network", "프록시", "http://호스트:포트, 비우면 쓰지 않음", "프록시 proxy",
      .type = ST_TEXT, .def = "", .flags = ST_ADMIN, .when = ST_LOGIN, .check = check_proxy, .apply = apply_proxy },
    { "net.no_proxy", "network", "프록시를 거치지 않을 곳", "쉼표로 (예: localhost,127.0.0.1)", "no_proxy 예외",
      .type = ST_TEXT, .def = "localhost,127.0.0.1", .flags = ST_ADMIN, .when = ST_LOGIN, .apply = apply_proxy },
    { "net.hostname", "network", "컴퓨터 이름", "네트워크와 터미널에 보이는 이름", "호스트 이름 hostname",
      .type = ST_TEXT, .def = "ditto", .flags = ST_ADMIN, .when = ST_NOW, .get = get_hostname, .put = put_hostname,
      .check = check_hostname, .apply = apply_hostname },

    /* ---- 소리 ---- */
    { "sound.output", "sound", "출력 장치", NULL, "스피커 출력 output speaker",
      LIST(list_outputs), .def = "default", .when = ST_NOW },
    { "sound.input", "sound", "입력 장치", NULL, "마이크 입력 녹음 microphone input",
      .type = ST_INFO, .get = NULL, .def = "아직 녹음은 되지 않습니다 (마이크 없음)" },
    { "sound.volume", "sound", "전체 음량", NULL, "음량 볼륨 소리 크기 volume",
      INT(0, 100, 5, "%"), .def = "100", .flags = ST_ADMIN, .when = ST_NOW, .apply = apply_volume },
    { "sound.app_volume", "sound", "프로그램 소리", "프로그램이 내는 소리(PCM)의 크기", "pcm 앱 음량",
      INT(0, 100, 5, "%"), .def = "100", .flags = ST_ADMIN, .when = ST_NOW, .apply = apply_volume },
    { "sound.mute", "sound", "소리 끄기", NULL, "음소거 mute",
      .type = ST_BOOL, .def = "off", .flags = ST_ADMIN, .when = ST_NOW, .apply = apply_volume },
    { "sound.test", "sound", "소리 시험", "440Hz 소리를 1초 냅니다", "테스트 시험 test", .type = ST_ACTION,
      .apply = do_test_tone },

    /* ---- 입력 ---- */
    { "input.layout", "input", "키보드 배열", NULL, "자판 배열 keyboard layout dvorak",
      CHOICE(layout_choices), .def = "us", .flags = ST_USER, .when = ST_NOW },
    { "input.ime", "input", "한글 자판", "세벌식은 입력기에 아직 없습니다", "두벌식 세벌식 한글 자판 ime",
      CHOICE(ime_choices), .def = "2", .flags = ST_USER, .when = ST_NOW },
    { "input.hangul_key", "input", "한/영 키로 바꾸기", NULL, "한영 전환 hangul",
      .type = ST_BOOL, .def = "on", .flags = ST_USER, .when = ST_NOW },
    { "input.hangul_ralt", "input", "오른쪽 Alt로 바꾸기", "한/영 키가 없는 노트북에서", "한영 전환 오른쪽 alt",
      .type = ST_BOOL, .def = "on", .flags = ST_USER, .when = ST_NOW },
    { "input.hangul_shift_space", "input", "Shift+Space로 바꾸기", NULL, "한영 전환 shift space",
      .type = ST_BOOL, .def = "on", .flags = ST_USER, .when = ST_NOW },
    { "input.start_hangul", "input", "한글로 시작", "창 시스템을 켤 때 한글 입력으로", "한글 시작",
      .type = ST_BOOL, .def = "off", .flags = ST_USER, .when = ST_LOGIN },
    { "input.repeat_delay", "input", "키 반복 시작", "키를 누르고 있으면 반복하기까지", "키 반복 지연 repeat delay",
      INT(250, 1000, 250, "ms"), .def = "500", .flags = ST_ADMIN, .when = ST_NOW, .apply = apply_repeat },
    { "input.repeat_rate", "input", "키 반복 빠르기", "1초에 몇 번", "키 반복 속도 repeat rate",
      INT(2, 30, 1, "번/초"), .def = "30", .flags = ST_ADMIN, .when = ST_NOW, .apply = apply_repeat },
    { "input.pointer_speed", "input", "마우스 빠르기", NULL, "마우스 포인터 속도 감도 mouse speed",
      INT(1, 10, 1, ""), .def = "5", .flags = ST_USER, .when = ST_NOW },
    { "input.natural_scroll", "input", "자연스러운 스크롤", "휠을 굴리는 쪽으로 내용이 움직임", "스크롤 방향 natural scroll",
      .type = ST_BOOL, .def = "off", .flags = ST_USER, .when = ST_NOW },
    { "input.left_handed", "input", "왼손잡이 마우스", "왼쪽과 오른쪽 단추를 바꿈", "왼손 단추 left handed",
      .type = ST_BOOL, .def = "off", .flags = ST_USER, .when = ST_NOW },
    { "input.tap_to_click", "input", "터치패드 두드려 누르기",
      "Ditto는 터치패드를 PS/2·USB 마우스로 읽어서, 두드리기는 터치패드 자체 설정을 따릅니다",
      "터치패드 탭 tap click touchpad", .type = ST_BOOL, .def = "on", .flags = ST_USER, .when = ST_BOOT },

    /* ---- 사용자 ---- */
    { "users.autologin", "users", "자동 로그인", "켤 때 이 사용자로 바로 들어갑니다", "자동 로그인 autologin",
      LIST(list_autologin), .def = "root", .flags = ST_ADMIN, .when = ST_BOOT, .check = check_autologin },
    { "user.shell", "users", "내 기본 셸", "로그인할 때 켜지는 셸 (/etc/passwd)", "셸 shell chsh fish bash zsh dsh",
      LIST(list_shells), .def = "/bin/sh", .when = ST_LOGIN, .get = get_my_shell, .put = put_my_shell,
      .check = check_shell },
    { "terminal.shell", "users", "터미널의 셸", "터미널 창에서 켜는 셸", "터미널 셸 terminal shell fish",
      LIST(list_term_shells), .def = "", .flags = ST_USER, .when = ST_NEW_APPS, .check = check_shell },

    /* ---- 날짜와 시간 ---- */
    { "time.now", "time", "지금", NULL, "날짜 시각 now", .type = ST_INFO, .get = info_now },
    { "time.zone", "time", "시간대", NULL, "시간대 표준시 timezone zone",
      LIST(list_zones), .def = "Asia/Seoul", .flags = ST_ADMIN, .when = ST_NOW, .get = get_zone, .put = put_zone,
      .apply = apply_zone },
    { "time.ntp", "time", "인터넷 시간으로 맞추기", "NTP로 켤 때와 한 시간마다", "ntp 자동 시간 동기화",
      .type = ST_BOOL, .def = "on", .flags = ST_ADMIN, .when = ST_NOW, .apply = apply_ntp },
    { "time.ntp_server", "time", "시간 서버", NULL, "ntp 서버", .type = ST_TEXT, .def = "pool.ntp.org",
      .flags = ST_ADMIN, .when = ST_NOW, .needs = "time.ntp=on" },
    { "time.sync", "time", "지금 맞추기", NULL, "동기화 sync", .type = ST_ACTION, .flags = ST_ADMIN, .needs = "time.ntp=on",
      .apply = do_sync },
    { "time.set", "time", "직접 맞추기", "'2026-12-24 15:30' 꼴로 적고 Enter", "시각 바꾸기 set time",
      .type = ST_ACTION, .flags = ST_ADMIN, .needs = "time.ntp=off", .apply = do_set_time },
    { "time.24h", "time", "24시간제", "작업 표시줄의 시계", "24시간 오전 오후 clock",
      .type = ST_BOOL, .def = "off", .flags = ST_USER, .when = ST_NOW },
    { "time.seconds", "time", "시계에 초 보이기", NULL, "초 seconds", .type = ST_BOOL, .def = "off",
      .flags = ST_USER, .when = ST_NOW },

    /* ---- 언어 ---- */
    { "lang.locale", "language", "언어", "명령과 프로그램의 메시지 언어 (LANG)", "언어 한국어 영어 locale lang",
      CHOICE(locale_choices), .def = "ko_KR.UTF-8", .flags = ST_ADMIN, .when = ST_LOGIN, .get = get_locale,
      .put = put_locale },

    /* ---- 전원 ---- */
    { "power.blank", "power", "화면 끄기", "아무것도 하지 않으면", "화면 보호기 절전 blank screen",
      CHOICE(blank_choices), .def = "0", .flags = ST_USER, .when = ST_NOW },
    { "power.button", "power", "전원 단추를 누르면", NULL, "전원 단추 power button",
      CHOICE(button_choices), .def = "poweroff", .flags = ST_ADMIN, .when = ST_NOW, .apply = apply_button },
    { "power.suspend", "power", "대기 모드", NULL, "절전 대기 suspend sleep", .type = ST_INFO, .get = info_suspend },

    /* ---- 기본 앱과 런처 ---- */
    { "apps.browser", "apps", "웹 브라우저", NULL, "브라우저 browser 웹", LIST(list_browser),
      .def = "ditto-firefox.desktop", .flags = ST_USER, .when = ST_NOW, .get = get_browser, .put = put_browser },
    { "apps.editor", "apps", "텍스트 편집기", NULL, "편집기 editor 메모장", LIST(list_editor),
      .def = "ditto-dedit.desktop", .flags = ST_USER, .when = ST_NOW, .get = get_editor, .put = put_editor },
    { "apps.files", "apps", "파일 관리자", NULL, "파일 file manager", LIST(list_files),
      .def = "ditto-dfiles.desktop", .flags = ST_USER, .when = ST_NOW, .get = get_files, .put = put_files },
    { "apps.image", "apps", "그림 보기", NULL, "그림 image viewer", LIST(list_image),
      .def = "ditto-dpaint.desktop", .flags = ST_USER, .when = ST_NOW, .get = get_image, .put = put_image },
    { "apps.terminal", "apps", "터미널", NULL, "터미널 terminal", LIST(list_terminal),
      .def = "ditto-dterm.desktop", .flags = ST_USER, .when = ST_NOW, .get = get_terminal, .put = put_terminal },
    { "launcher.pinned", "apps", "시작 메뉴 앞쪽", "이 차례로 맨 앞에 (이름을 쉼표로)", "고정 순서 pin order launcher",
      .type = ST_TEXT, .def = "", .flags = ST_USER, .when = ST_NOW },
    { "launcher.hidden", "apps", "시작 메뉴에서 숨기기", "이름을 쉼표로", "숨기기 hide launcher",
      .type = ST_TEXT, .def = "", .flags = ST_USER, .when = ST_NOW },

    /* ---- 패키지 ---- */
    { "pkg.mirror", "packages", "저장소", "pkg가 리눅스 프로그램을 받는 곳", "저장소 미러 mirror repository",
      CHOICE(mirror_choices), .def = "kakao", .flags = ST_ADMIN, .when = ST_NOW, .apply = apply_mirror },
    { "pkg.mirror_url", "packages", "저장소 주소", NULL, "미러 주소 url", .type = ST_TEXT, .def = "",
      .flags = ST_ADMIN, .when = ST_NOW, .needs = "pkg.mirror=custom", .check = check_url, .apply = apply_mirror },
    { "pkg.auto_check", "packages", "업데이트 자동 확인", "켤 때 하루에 한 번 목록을 새로 받습니다", "자동 업데이트 auto update",
      .type = ST_BOOL, .def = "off", .flags = ST_ADMIN, .when = ST_BOOT },
    { "pkg.update", "packages", "지금 업데이트 확인", "터미널에서 pkg update를 합니다", "업데이트 update",
      .type = ST_ACTION, .apply = do_pkg_update },

    /* ---- 녹화·재생 ---- */
    { "rr.dir", "rr", "녹화 파일을 둘 곳", "비우면 지금 폴더 (ditto-rr record)", "녹화 폴더 record dir",
      .type = ST_TEXT, .def = "", .flags = ST_USER, .when = ST_NEW_APPS },
    { "rr.replay_quiet", "rr", "재생할 때 출력 숨기기", "ditto-rr replay -q를 늘", "재생 조용히 quiet",
      .type = ST_BOOL, .def = "off", .flags = ST_USER, .when = ST_NEW_APPS },
    { "rr.replay_force", "rr", "바뀐 프로그램도 재생", "프로그램 파일이 바뀌었어도 (-f)", "강제 force",
      .type = ST_BOOL, .def = "off", .flags = ST_USER, .when = ST_NEW_APPS },

    /* ---- 개발자 ---- */
    { "dev.strace", "developer", "시스템 호출 기록 (strace)", "커널 기록에 남깁니다. 켤 때부터 다시 켭니다",
      "strace 시스템 호출 추적", CHOICE(strace_choices), .def = "off", .flags = ST_ADMIN, .when = ST_NOW,
      .apply = apply_strace },
    { "dev.strace_programs", "developer", "기록할 프로그램", "이름을 쉼표로 (예: firefox,dwl)", "strace 프로그램",
      .type = ST_TEXT, .def = "", .flags = ST_ADMIN, .when = ST_NOW, .needs = "dev.strace=some",
      .apply = apply_strace },

    /* ---- 업데이트 (ditto update, user/sbin/bundle.h) ---- */
    { "update.current", "update", "지금 판", NULL, "버전 커밋 version", .type = ST_INFO, .get = info_upd_current },
    { "update.state", "update", "상태", NULL, "업데이트 상태 진행", .type = ST_INFO, .get = info_upd_state },
    { "update.source", "update", "찾은 곳", "USB 메모리나 업데이트 서버 (/etc/ditto/update.conf의 url=)", "서버 USB 주소",
      .type = ST_INFO, .get = info_upd_source },
    { "update.error", "update", "마지막 오류", NULL, "오류 실패 error", .type = ST_INFO, .get = info_upd_error },
    { "update.find", "update", "새 판 찾기", "찾아서 서명만 확인합니다 (넣지 않음)", "찾기 확인 check",
      .type = ST_ACTION, .flags = ST_ADMIN, .apply = do_upd_find },
    { "update.install", "update", "찾아서 넣기", "받고 확인한 뒤 디스크에 넣습니다. 쓰던 창은 그대로입니다", "설치 install",
      .type = ST_ACTION, .flags = ST_ADMIN, .apply = do_upd_install },
    { "update.reboot", "update", "지금 다시 시작", "넣은 새 판으로 켭니다", "재부팅 reboot",
      .type = ST_ACTION, .flags = ST_ADMIN, .apply = do_upd_reboot },
    { "update.later", "update", "나중에", "다음에 켤 때 새 판으로 켜집니다", "나중 later", .type = ST_ACTION, .apply = do_upd_later },

    /* ---- 시스템 정보 ---- */
    { "sys.ditto", "system", "Ditto", NULL, "버전 커밋 version", .type = ST_INFO, .get = info_ditto },
    { "sys.kernel", "system", "커널", NULL, "커널 kernel", .type = ST_INFO, .get = info_kernel },
    { "sys.cpu", "system", "CPU", NULL, "cpu 프로세서", .type = ST_INFO, .get = info_cpu },
    { "sys.gpu", "system", "그래픽", NULL, "gpu 그래픽 카드", .type = ST_INFO, .get = info_gpu },
    { "sys.memory", "system", "메모리", NULL, "메모리 램 memory ram", .type = ST_INFO, .get = info_memory },
    { "sys.disk", "system", "디스크", NULL, "디스크 용량", .type = ST_INFO, .get = info_disk },
    { "sys.uptime", "system", "켜진 지", NULL, "가동 시간 uptime", .type = ST_INFO, .get = info_uptime },
};
const int st_count = (int)(sizeof st_table / sizeof st_table[0]);

/* ================================================================ */
/* at boot                                                           */

/* Mount what /etc/fstab lists and is not mounted yet. */
static void mount_fstab(void)
{
    FILE *f = fopen("/etc/fstab", "re");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char dev[128], dir[256], type[32] = "auto", opts[128] = "defaults";
        if (line[0] == '#' || sscanf(line, "%127s %255s %31s %127s", dev, dir, type, opts) < 2) continue;
        if (strstr(opts, "noauto") || !strcmp(dir, "/") || !strcmp(type, "swap")) continue;
        char mounts[8192] = "";
        FILE *m = fopen("/proc/mounts", "re");
        bool there = false;
        if (m) {
            while (fgets(mounts, sizeof mounts, m)) {
                char d2[128], p2[256];
                if (sscanf(mounts, "%127s %255s", d2, p2) == 2 && !strcmp(p2, dir)) there = true;
            }
            fclose(m);
        }
        if (there) continue;
        mkdir(dir, 0755);
        if (!strcmp(type, "auto")) {
            const char *a[] = { "mount", dev, dir, NULL };
            st_run(a, NULL, 0);
        } else {
            const char *a[] = { "mount", "-t", type, dev, dir, NULL };
            st_run(a, NULL, 0);
        }
    }
    fclose(f);
}

void st_apply_boot(void)
{
    char v[512], err[256];
    /* The network first: rc has already asked DHCP. */
    st_get("net.method", v, sizeof v);
    if (strcmp(v, "dhcp")) apply_net(v, err, sizeof err);
    st_get("net.dns", v, sizeof v);
    if (v[0]) write_resolv(v);
    st_get("net.hostname", v, sizeof v);
    if (v[0]) apply_hostname(v, err, sizeof err);
    apply_volume("", err, sizeof err);
    apply_repeat("", err, sizeof err);
    st_get("power.button", v, sizeof v);
    apply_button(v, err, sizeof err);
    /* tracing only when asked for: the strace= boot option stays as it was */
    st_get("dev.strace", v, sizeof v);
    if (strcmp(v, "off")) apply_strace("", err, sizeof err);
    mount_fstab();
    apply_mirror("", err, sizeof err);
    if (st_get_bool("time.ntp")) apply_ntp("on", err, sizeof err);
    /* pkg: a list a day old or more is fetched again, in the background. */
    if (st_get_bool("pkg.auto_check")) {
        char stamp[64] = "";
        st_read_line("/etc/ditto/pkg-checked", stamp, sizeof stamp);
        time_t now = time(NULL);
        if (!stamp[0] || now - atol(stamp) > 86400) {
            char t[32];
            snprintf(t, sizeof t, "%ld\n", (long)now);
            write_text("/etc/ditto/pkg-checked", t, 0644);
            const char *a[] = { "pkg", "update", NULL };
            st_spawn(a);
        }
    }
}

/* ================================================================ */
/* NTP (SNTP, RFC 4330)                                              */

#define NTP_EPOCH 2208988800ull         /* 1900 to 1970 */

static double now_real(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

static double ntp_time(const unsigned char *p)
{
    uint32_t s = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    uint32_t f = (uint32_t)p[4] << 24 | (uint32_t)p[5] << 16 | (uint32_t)p[6] << 8 | p[7];
    return (double)s - (double)NTP_EPOCH + f / 4294967296.0;
}

bool st_ntp_sync(const char *server, double *offset, char *err, size_t errlen)
{
    if (!server || !*server) server = "pool.ntp.org";
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *res;
    if (getaddrinfo(server, "123", &hints, &res)) { say("%s: 이름을 찾지 못했습니다", server); return false; }
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) { freeaddrinfo(res); say("socket: %s", strerror(errno)); return false; }
    bool ok = false;
    for (int attempt = 0; attempt < 3 && !ok; attempt++) {
        unsigned char pkt[48] = { 0x23 };               /* LI 0, version 4, client */
        double t1 = now_real();
        if (sendto(s, pkt, sizeof pkt, 0, res->ai_addr, res->ai_addrlen) != (ssize_t)sizeof pkt) continue;
        struct pollfd p = { s, POLLIN, 0 };
        if (poll(&p, 1, 2000) <= 0) continue;
        unsigned char in[48];
        if (recv(s, in, sizeof in, 0) < 48) continue;
        double t4 = now_real();
        if ((in[0] & 7) != 4 || in[1] == 0) continue;    /* a server, synchronised */
        double t2 = ntp_time(in + 32), t3 = ntp_time(in + 40);
        *offset = ((t2 - t1) + (t3 - t4)) / 2;
        ok = true;
    }
    close(s);
    freeaddrinfo(res);
    if (!ok) { say("%s: 시간 서버가 답하지 않습니다", server); return false; }
    if (*offset > -0.5 && *offset < 0.5) return true;   /* close enough: leave it */
    if (in_test()) return true;
    double want = now_real() + *offset;
    struct timespec ts = { (time_t)want, (long)((want - (double)(time_t)want) * 1e9) };
    if (clock_settime(CLOCK_REALTIME, &ts) < 0) {
        say("시계를 바꾸지 못했습니다: %s", strerror(errno));
        return false;
    }
    return true;
}

/* ================================================================ */
/* for the terminal                                                  */

void st_terminal_shell(char *out, size_t len)
{
    char p[512];
    st_get("terminal.shell", out, len);
    if (out[0] && access(st_path(out, p, sizeof p), X_OK) == 0) return;
    char me[64];
    st_user_name(me, sizeof me);
    struct account a;
    if (users_get(me, &a) && a.shell[0] && access(st_path(a.shell, p, sizeof p), X_OK) == 0 &&
        strcmp(a.shell, "/bin/false") && strcmp(a.shell, "/sbin/nologin")) {
        st_copy(out, len, a.shell);
        return;
    }
    snprintf(out, len, "%s", access("/usr/lib/ditto/bin/dsh", X_OK) == 0 ? "/usr/lib/ditto/bin/dsh" : "/bin/dsh");
}

/* ================================================================ */
/* /etc/fstab: disks mounted at every boot                           */

bool st_fstab(const char *dev, const char *dir, const char *type, bool on, char *err, size_t errlen)
{
    if (!dev[0] || dev[0] != '/' || !dir[0] || dir[0] != '/' || !strcmp(dir, "/") || strchr(dev, ' ') || strchr(dir, ' ')) {
        say("장치와 폴더는 / 로 시작하고 빈칸이 없어야 합니다 (/는 안 됩니다)");
        return false;
    }
    char p[512];
    st_path("/etc/fstab", p, sizeof p);
    char *old = file_get(p, NULL);
    size_t cap = (old ? strlen(old) : 0) + 1024, n = 0;
    char *text = malloc(cap);
    if (!text) { free(old); return false; }
    text[0] = 0;
    if (old) {
        char *sv = NULL;
        for (char *l = strtok_r(old, "\n", &sv); l; l = strtok_r(NULL, "\n", &sv)) {
            char d[128];
            if (l[0] != '#' && sscanf(l, "%127s", d) == 1 && !strcmp(d, dev)) continue;
            n += (size_t)snprintf(text + n, cap - n, "%s\n", l);
        }
    }
    if (!n) n += (size_t)snprintf(text, cap, "# /etc/fstab: 켤 때 붙일 디스크 (설정 > 저장 장치)\n");
    if (on) n += (size_t)snprintf(text + n, cap - n, "%s %s %s defaults 0 0\n", dev, dir, type && type[0] ? type : "auto");
    bool ok = file_put(p, text, 0644);
    if (!ok) say("/etc/fstab: %s", strerror(errno));
    free(text);
    free(old);
    return ok;
}
