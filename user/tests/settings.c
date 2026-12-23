/*
 * settings: the settings store and its files (user/settings): reading and
 * writing "key = value" files without losing comments, checking values by
 * type, per-user and machine-wide files, the system files kept the
 * standard way (hostname, time zone, locale, proxy, default apps) and
 * accounts with SHA-512 password hashes in /etc/shadow.  Everything under
 * a scratch SETTINGS_ROOT, so nothing of the machine is touched.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "../settings/conf.c"
#include "../settings/store.c"
#include "../settings/registry.c"
#include "../settings/users.c"

#include <sys/stat.h>

static char root[128];

static void put(const char *rel, const char *text)
{
    char p[512];
    snprintf(p, sizeof p, "%s%s", root, rel);
    make_parent(p);
    FILE *f = fopen(p, "w");
    fputs(text, f);
    fclose(f);
}

static char *get(const char *rel)
{
    static char buf[4096];
    char p[512];
    snprintf(p, sizeof p, "%s%s", root, rel);
    char *t = file_get(p, NULL);
    if (!t) return NULL;
    snprintf(buf, sizeof buf, "%s", t);
    free(t);
    return buf;
}

static void setup(void)
{
    snprintf(root, sizeof root, "/tmp/settings-test-%d", (int)getpid());
    const char *const argv[] = { "rm", "-rf", root, NULL };
    st_run(argv, NULL, 0);
    mkdir(root, 0755);
    setenv("SETTINGS_ROOT", root, 1);
    char home[256];
    snprintf(home, sizeof home, "%s/home/me", root);
    setenv("HOME", home, 1);
    unsetenv("XDG_CONFIG_HOME");
    put("/etc/passwd", "root:x:0:0:root:/root:/bin/sh\nuser:x:1000:1000:Ditto user:/home/user:/bin/sh\n"
                       "nobody:x:65534:65534:nobody:/:/bin/false\n");
    put("/etc/group", "root:x:0:\naudio:x:29:user\nvideo:x:44:user\nuser:x:1000:\n");
    put("/etc/shells", "# shells\n/bin/sh\n/bin/dsh\n/usr/bin/fish\n");
    put("/bin/sh", "");
    put("/bin/dsh", "");
    char p[512];
    snprintf(p, sizeof p, "%s/bin/sh", root);
    chmod(p, 0755);
    snprintf(p, sizeof p, "%s/bin/dsh", root);
    chmod(p, 0755);
    st_reload();
}

static void cleanup(void)
{
    const char *const argv[] = { "rm", "-rf", root, NULL };
    st_run(argv, NULL, 0);
}

T(conf_files_keep_comments_and_order)
{
    setup();
    put("/a.conf", "# 주석\nb = 2\n\nc=3\n");
    char p[512];
    snprintf(p, sizeof p, "%s/a.conf", root);
    struct conf c;
    CHECK(conf_load(&c, p));
    CHECK(!strcmp(conf_get(&c, "b"), "2"));
    CHECK(!strcmp(conf_get(&c, "c"), "3"));
    conf_set(&c, "b", "두");
    conf_set(&c, "d", "4");
    conf_set(&c, "c", NULL);
    CHECK(conf_save(&c, p, 0644));
    conf_free(&c);
    CHECK(!strcmp(get("/a.conf"), "# 주석\nb = 두\n\nd = 4\n"));
    snprintf(p, sizeof p, "%s/none/x.conf", root);
    CHECK(conf_load(&c, p) && c.n == 0);
    cleanup();
}

T(values_are_checked_by_type)
{
    setup();
    char v[256], err[512];
    st_get("display.theme", v, sizeof v);
    CHECK(!strcmp(v, "default"));
    CHECK(st_set("display.theme", "dark", err, sizeof err));
    st_get("display.theme", v, sizeof v);
    CHECK(!strcmp(v, "dark"));
    CHECK(st_set("display.theme", "밝게", err, sizeof err));     /* by its label */
    st_get("display.theme", v, sizeof v);
    CHECK(!strcmp(v, "light"));
    CHECK(!st_set("display.theme", "purple", err, sizeof err));
    CHECK(strstr(err, "고를 수 있는 값") != NULL);
    CHECK(!st_set("input.pointer_speed", "11", err, sizeof err));
    CHECK(!st_set("input.pointer_speed", "x", err, sizeof err));
    CHECK(st_set("input.pointer_speed", "8", err, sizeof err));
    CHECK_EQ(st_get_int("input.pointer_speed"), 8);
    CHECK(st_set("time.24h", "켬", err, sizeof err));
    CHECK(st_get_bool("time.24h"));
    CHECK(!st_set("time.24h", "maybe", err, sizeof err));
    CHECK(!st_set("display.wallpaper_color", "blue", err, sizeof err));
    CHECK(st_set("display.wallpaper_color", "#102030", err, sizeof err));
    CHECK(!st_set("net.address", "300.1.1.1/24", err, sizeof err));
    CHECK(st_set("net.address", "192.168.0.10/24", err, sizeof err));
    CHECK(!st_set("sys.cpu", "fast", err, sizeof err));
    CHECK(!st_set("no.such", "1", err, sizeof err));
    CHECK(st_reset("input.pointer_speed", err, sizeof err));
    CHECK_EQ(st_get_int("input.pointer_speed"), 5);
    cleanup();
}

T(user_settings_go_to_the_users_file)
{
    setup();
    char err[256];
    CHECK(st_set("display.theme", "dark", err, sizeof err));       /* ST_USER */
    CHECK(st_set("power.button", "reboot", err, sizeof err));       /* the machine's */
    CHECK(strstr(get("/home/me/.config/ditto/settings.conf"), "display.theme = dark") != NULL);
    CHECK(strstr(get("/etc/ditto/settings.conf"), "power.button = reboot") != NULL);
    CHECK(!strstr(get("/etc/ditto/settings.conf"), "display.theme"));
    /* a machine-wide value is the default of a user setting */
    put("/etc/ditto/settings.conf", "time.24h = on\n");
    st_reload();
    CHECK(st_get_bool("time.24h"));
    uint64_t s0 = st_stamp();
    CHECK(st_set("time.24h", "off", err, sizeof err));
    CHECK(!st_get_bool("time.24h"));
    CHECK(st_stamp() != s0);
    cleanup();
}

T(system_files_the_standard_way)
{
    setup();
    char v[256], err[256];
    put("/etc/hostname", "ditto\n");
    st_get("net.hostname", v, sizeof v);
    CHECK(!strcmp(v, "ditto"));
    CHECK(!st_set("net.hostname", "my box", err, sizeof err));
    CHECK(st_set("net.hostname", "my-box", err, sizeof err));
    CHECK(!strcmp(get("/etc/hostname"), "my-box\n"));
    put("/usr/share/zoneinfo/Asia/Tokyo", "TZif");
    CHECK(st_set("time.zone", "Asia/Tokyo", err, sizeof err));
    CHECK(!strcmp(get("/etc/timezone"), "Asia/Tokyo\n"));
    char p[512], l[256] = "";
    snprintf(p, sizeof p, "%s/etc/localtime", root);
    ssize_t n = readlink(p, l, sizeof l - 1);
    CHECK(n > 0 && !strncmp(l, "/usr/share/zoneinfo/Asia/Tokyo", (size_t)n));
    CHECK(!st_set("time.zone", "Mars/Olympus", err, sizeof err));
    CHECK(st_set("lang.locale", "en_US.UTF-8", err, sizeof err));
    CHECK(!strcmp(get("/etc/locale.conf"), "LANG=en_US.UTF-8\n"));
    put("/etc/environment", "EDITOR=dedit\n");
    CHECK(st_set("net.proxy", "http://proxy.example:3128", err, sizeof err));
    char *env = get("/etc/environment");
    CHECK(strstr(env, "EDITOR=dedit") && strstr(env, "https_proxy=http://proxy.example:3128") &&
          strstr(env, "no_proxy=localhost,127.0.0.1"));
    CHECK(st_set("net.proxy", "", err, sizeof err));
    CHECK(!strstr(get("/etc/environment"), "proxy"));
    CHECK(st_set("net.dns", "1.1.1.1 8.8.8.8", err, sizeof err));
    CHECK(strstr(get("/etc/resolv.conf"), "nameserver 1.1.1.1\nnameserver 8.8.8.8\n") != NULL);
    cleanup();
}

T(default_apps_in_mimeapps_list)
{
    setup();
    put("/usr/share/ditto/applications/ditto-dedit.desktop",
        "[Desktop Entry]\nType=Application\nName=Text\nName[ko]=텍스트 편집기\nExec=dedit %f\nMimeType=text/plain;\n");
    put("/usr/share/applications/gedit.desktop",
        "[Desktop Entry]\nType=Application\nName=gedit\nExec=gedit %U\nMimeType=text/plain;text/x-csrc;\n");
    put("/home/me/.config/mimeapps.list", "[Added Associations]\ntext/plain=gedit.desktop;\n");
    char cmd[512], err[256];
    CHECK(st_default_app("text/plain", cmd, sizeof cmd));
    CHECK(!strcmp(cmd, "dedit %f"));                        /* nothing chosen: Ditto's own */
    struct st_choice c[16];
    int n = st_choices(st_find("apps.editor"), c, 16);
    CHECK_EQ(n, 2);
    CHECK(st_set("apps.editor", "gedit.desktop", err, sizeof err));
    char *m = get("/home/me/.config/mimeapps.list");
    CHECK(strstr(m, "[Added Associations]\ntext/plain=gedit.desktop;\n") != NULL);
    CHECK(strstr(m, "[Default Applications]\n") && strstr(m, "text/plain=gedit.desktop;\ntext/x-csrc=gedit.desktop;"));
    CHECK(st_default_app("text/x-csrc", cmd, sizeof cmd));
    CHECK(!strcmp(cmd, "/lib/ditto/linux-app window gedit %U"));
    CHECK(st_set("apps.editor", "ditto-dedit.desktop", err, sizeof err));
    m = get("/home/me/.config/mimeapps.list");
    CHECK(!strstr(m, "x-csrc=gedit"));
    CHECK(st_default_app("text/plain", cmd, sizeof cmd) && !strcmp(cmd, "dedit %f"));
    CHECK(!st_set("apps.editor", "nothing.desktop", err, sizeof err));
    cleanup();
}

T(accounts_and_shadow_passwords)
{
    setup();
    char err[256];
    struct account a[8];
    CHECK_EQ(users_list(a, 8), 2);
    CHECK(users_add("sejun", "세준", NULL, err, sizeof err));
    CHECK(!users_add("sejun", "", NULL, err, sizeof err));
    CHECK(!users_add("Bad Name", "", NULL, err, sizeof err));
    struct account s;
    CHECK(users_get("sejun", &s) && s.uid == 1001 && !strcmp(s.home, "/home/sejun") && s.locked);
    CHECK(strstr(get("/etc/group"), "audio:x:29:user,sejun") != NULL);
    char p[512];
    snprintf(p, sizeof p, "%s/home/sejun", root);
    struct stat st;
    CHECK(stat(p, &st) == 0 && S_ISDIR(st.st_mode));

    CHECK(users_set_password("sejun", "비밀 pass", err, sizeof err));
    char *sh = get("/etc/shadow");
    CHECK(sh && strstr(sh, "sejun:$6$") && !strstr(sh, "비밀"));
    snprintf(p, sizeof p, "%s/etc/shadow", root);
    CHECK(stat(p, &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(users_check_password("sejun", "비밀 pass"));
    CHECK(!users_check_password("sejun", "비밀"));
    CHECK(users_get("sejun", &s) && s.has_password && !s.locked);

    CHECK(users_rename("sejun", "cheon", err, sizeof err));
    CHECK(users_get("cheon", &s) && !strcmp(s.home, "/home/cheon"));
    CHECK(users_check_password("cheon", "비밀 pass"));
    CHECK(strstr(get("/etc/group"), "audio:x:29:user,cheon") && strstr(get("/etc/group"), "cheon:x:"));
    snprintf(p, sizeof p, "%s/home/cheon", root);
    CHECK(stat(p, &st) == 0);

    CHECK(!users_set_shell("cheon", "/usr/bin/fish", err, sizeof err));   /* not installed */
    CHECK(users_set_shell("cheon", "/bin/dsh", err, sizeof err));
    CHECK(users_get("cheon", &s) && !strcmp(s.shell, "/bin/dsh"));
    char sh_list[8][128];
    CHECK_EQ(users_shells(sh_list, 8, false), 3);
    CHECK_EQ(users_shells(sh_list, 8, true), 2);

    CHECK(!users_delete("root", false, err, sizeof err));
    CHECK(users_delete("cheon", true, err, sizeof err));
    CHECK(!users_get("cheon", &s));
    CHECK(!strstr(get("/etc/group"), "cheon"));
    CHECK(stat(p, &st) < 0);
    cleanup();
}

T(search_finds_settings_by_korean_words)
{
    int dark = 0, shell = 0, all = 0;
    for (int i = 0; i < st_count; i++) {
        const struct setting *s = &st_table[i];
        if (st_matches(s, "다크")) dark += !strcmp(s->key, "display.theme");
        if (st_matches(s, "셸")) shell++;
        all += st_cat(s->cat) != NULL;
        CHECK(st_cat(s->cat) != NULL);
    }
    CHECK_EQ(dark, 1);
    CHECK(shell >= 2);
    CHECK_EQ(all, st_count);
}

T_MAIN("settings",
       TCASE(conf_files_keep_comments_and_order),
       TCASE(values_are_checked_by_type),
       TCASE(user_settings_go_to_the_users_file),
       TCASE(system_files_the_standard_way),
       TCASE(default_apps_in_mimeapps_list),
       TCASE(accounts_and_shadow_passwords),
       TCASE(search_finds_settings_by_korean_words))
