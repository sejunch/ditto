/*
 * claudetest: Claude Code's installer through Ditto's claude and pkg, and
 * Node.js and Claude Code, unmodified, run on Ditto.
 *
 *   claudetest build/ditto.bin build/ditto-initramfs.cpio MBR LOADER [NODE_DIR]
 *
 * First the installer (installer_tests below): a Ditto disk whose root
 * has curl boots, and claude, pkg install claude and claude-install run
 * stand-ins for Anthropic's install.sh served from this machine.  The
 * good stand-in checks uname as the real script does, so a kernel that
 * stops telling Linux programs "Linux" fails here; the others fail the
 * ways the real one can, and each must be named for what it is.
 *
 * NODE_DIR is a Node.js folder (bin/node, lib/node_modules) with the npm
 * package @anthropic-ai/claude-code installed in it (CLAUDE_NODE, or
 * /opt/node22 when that has it).  tools/mkrootfs.c copies it onto a
 * small Ubuntu disk (--node), which is for this test only: Claude Code is
 * not part of Ditto and is not shipped with it.  Ditto boots with the
 * disk mounted, and checks inside chroot: node runs a script, reads a
 * file with fs.promises, fires a timer, runs a child process; `claude
 * --version` answers; and `claude` started on Ditto's terminal draws its
 * welcome screen ("Welcome to Claude Code").  The test machine has no
 * network, so the screen then says it cannot reach Anthropic, which is
 * expected here.
 *
 * Skipped when there is no such Node folder.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PKG "lib/node_modules/@anthropic-ai/claude-code"

static const char SCRIPT[] =
    "export HOME=/root PATH=/usr/bin:/bin TERM=xterm-256color\n"
    "node -e 'console.log(\"node\", 1 + 2)'\n"
    "node -e 'require(\"fs\").promises.readFile(\"/etc/os-release\", \"utf8\").then(t => console.log(\"fsread\", t.length > 0))'\n"
    "node -e 'setTimeout(() => console.log(\"timer fired\"), 50)'\n"
    "node -e 'console.log(\"child\", require(\"child_process\").execSync(\"echo hi\").toString().trim())'\n"
    "claude --version\n"
    "mkdir -p /root/proj && cd /root/proj\n"
    "timeout --foreground -s KILL 120 claude\n"
    "echo \"claude ended\"\n";

static bool is_dir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool is_file(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static void must(char *const argv[])
{
    struct buf out = {0};
    if (run_prog(argv, &out, true)) die("%s failed: %s", argv[0], out.data);
    buf_free(&out);
}

/* the text without terminal escape sequences (CSI and OSC) */
static char *plain_text(const char *s)
{
    struct buf b = {0};
    buf_reserve(&b, strlen(s));
    for (const char *p = s; *p;) {
        if (p[0] == 0x1b && p[1] == '[') {
            const char *q = p + 2;
            while (*q && strchr("0123456789;?<>=", *q)) q++;
            if ((*q >= 'A' && *q <= 'Z') || (*q >= 'a' && *q <= 'z') || *q == '~') {
                p = q + 1;
                continue;
            }
        }
        if (p[0] == 0x1b && p[1] == ']') {
            const char *q = p + 2;
            while (*q && *q != 0x07 && *q != 0x1b) q++;
            if (*q == 0x07) {
                p = q + 1;
                continue;
            }
            if (q[0] == 0x1b && q[1] == '\\') {
                p = q + 2;
                continue;
            }
        }
        buf_addc(&b, *p++);
    }
    return (char *)b.data;
}

/* ---- Claude Code's installer, through Ditto's claude and pkg ----
 *
 * Stand-ins for Anthropic's install.sh, served from this machine
 * (DITTO_CLAUDE_INSTALLER points claude-install at them; the real script
 * is never fetched).  The good one makes the real script's checks: it
 * refuses unless uname -s says Linux and uname -m x86_64 (a kernel that
 * named itself "Ditto" there failed exactly so), needs curl, and puts a
 * program in ~/.local/bin.  The others fail the ways the real one can,
 * and claude-install must name the cause. */
static const char GOOD_SH[] =
    "#!/bin/bash\nset -e\n"
    "case \"$(uname -s)\" in\n"
    "    Linux) os=linux ;;\n    Darwin) os=darwin ;;\n"
    "    *) echo \"Unsupported operating system: $(uname -s). See https://code.claude.com/docs for supported platforms.\" >&2; exit 1 ;;\n"
    "esac\n"
    "case \"$(uname -m)\" in\n"
    "    x86_64 | amd64) arch=x64 ;;\n    arm64 | aarch64) arch=arm64 ;;\n"
    "    *) echo \"Unsupported architecture: $(uname -m)\" >&2; exit 1 ;;\n"
    "esac\n"
    "command -v curl > /dev/null || { echo 'Either curl or wget is required but neither is installed' >&2; exit 1; }\n"
    "mkdir -p \"$HOME/.local/bin\"\n"
    "printf '#!/bin/sh\\necho \"9.9.9 (Claude Code stand-in, %s-%s)\"\\n' \"$os\" \"$arch\" > \"$HOME/.local/bin/claude\"\n"
    "chmod +x \"$HOME/.local/bin/claude\"\n"
    "echo 'Claude Code successfully installed!'\n";
static const char OTHER_OS_SH[] =
    "#!/bin/bash\necho 'Unsupported operating system: Plan9. See https://code.claude.com/docs for supported platforms.' >&2\nexit 1\n";
static const char NOSPACE_SH[] =
    "#!/bin/bash\necho 'Downloading Claude Code...'\n"
    "echo \"cp: error writing '$HOME/.local/bin/claude': No space left on device\" >&2\nexit 1\n";
static const char ODD_SH[] = "#!/bin/bash\necho 'step one'\necho 'the installer gave up here' >&2\nexit 3\n";

static int ifails;

static void icheck(const char *name, bool ok, const char *out)
{
    printf("claudetest: %s %s\n", ok ? "ok   " : "FAIL:", name);
    if (!ok) {
        ifails++;
        print_last_lines("         | ", out, 12);
    }
}

static int installer_tests(const char *kernel, const char *initrd, const char *mbr, const char *loader)
{
    const char *tools = env_or("DITTO_TOOLS", "build/host");
    char *tmp = make_temp_dir("claudetest-inst-"), *www = xasprintf("%s/www", tmp);
    if (mkdir(www, 0755)) die_errno("%s", www);
    static const struct { const char *name, *text; } scripts[] = {
        {"install.sh", GOOD_SH}, {"other-os.sh", OTHER_OS_SH}, {"nospace.sh", NOSPACE_SH}, {"odd.sh", ODD_SH},
    };
    for (size_t i = 0; i < sizeof scripts / sizeof scripts[0]; i++) {
        char *p = xasprintf("%s/%s", www, scripts[i].name);
        write_file(p, scripts[i].text, strlen(scripts[i].text));
        free(p);
    }
    int port = http_serve_dir(www, false);
    char *img = xasprintf("%s/linux.img", tmp), *disk = xasprintf("%s/ditto.img", tmp);
    char *mkrootfs = xasprintf("%s/mkrootfs", tools), *mkdisk = xasprintf("%s/mkdisk", tools);
    char *mk[] = {mkrootfs, img, "1024", "--with=curl,ca-certificates", NULL};
    struct buf o = {0};
    if (run_prog(mk, &o, false)) die("mkrootfs failed");
    char *md[] = {mkdisk, "--mbr", (char *)mbr, "--loader", (char *)loader, "--kernel", (char *)kernel,
                  "--initrd", (char *)initrd, "--data", img, "-o", disk, NULL};
    if (run_prog(md, &o, true)) die("mkdisk failed");
    unlink(img);

    struct vm vm;
    const char *disks[] = {disk, NULL};
    struct ditto_opts opts = {.kernel = kernel, .initrd = initrd, .disks = disks};
    if (!ditto_boot(&vm, &opts)) {
        remove_tree(tmp);
        die("Ditto did not boot to a shell");
    }
    int st;
    /* apt's archive out of reach at once (the tests have no network) */
    free(ditto_run(&vm, "rm -f /etc/apt/sources.list.d/ditto.sources; "
                        "echo 'deb [trusted=yes] http://10.0.2.2:1 ./' > /etc/apt/sources.list.d/dead.list", 60, &st));
    char *r = ditto_run(&vm, "uname -s; uname -m; uname -a; cat /proc/sys/kernel/ostype; head -c 14 /proc/version; echo", 60, &st);
    icheck("uname: Linux to Linux programs, x86_64, Ditto named in the version",
           has(r, "Linux\nx86_64\nLinux ") && has(r, "#1 Ditto") && has(r, "\nLinux\nLinux version"), r);
    free(r);
    char *base = xasprintf("DITTO_CLAUDE_INSTALLER=http://10.0.2.2:%d", port);
#define INST(script, rest) xasprintf("%s/%s %s; echo st=$?", base, script, rest)
    char *c = INST("install.sh", "claude --version < /dev/null");
    r = ditto_run(&vm, c, 300, &st);
    icheck("claude with no answer to its question installs nothing", has(r, "[Y/n]") && has(r, "st=1") && !has(r, "9.9.9"), r);
    free(c), free(r);
    c = xasprintf("echo y | %s/install.sh claude --version; echo st=$?", base);
    r = ditto_run(&vm, c, 300, &st);
    icheck("claude: yes, the installer's checks pass (uname says Linux, x86_64), it runs",
           has(r, "Claude Code successfully installed!") && has(r, "9.9.9 (Claude Code stand-in, linux-x64)") &&
               has(r, "st=0") && !has(r, "Unsupported"), r);
    free(c), free(r);
    r = ditto_run(&vm, "pkg install claude; echo st=$?", 120, &st);
    icheck("pkg install claude: already there", has(r, "이미 깔려 있습니다") && has(r, "st=0"), r);
    free(r);
    c = xasprintf("rm -f /root/.local/bin/claude; %s/install.sh pkg install -y claude-code; echo st=$?; /root/.local/bin/claude", base);
    r = ditto_run(&vm, c, 300, &st);
    icheck("pkg install claude-code takes the official installer's path, not apt",
           has(r, "설치 스크립트를 받습니다") && has(r, "Claude Code를 깔았습니다") && has(r, "st=0") &&
               has(r, "9.9.9 (Claude Code stand-in") && !has(r, "Unable to locate") && !has(r, "기본 저장소에 없는 것"), r);
    free(c), free(r);
    r = ditto_run(&vm, "pkg search claude", 300, &st);
    icheck("pkg search claude points there", has(r, "ditto claude - Claude Code") && has(r, "pkg install claude"), r);
    free(r);
    r = ditto_run(&vm, "pkg show claude", 60, &st);
    icheck("pkg show claude", has(r, "Claude Code") && has(r, "install.sh") && st == 0, r);
    free(r);

    /* what goes wrong, named */
    free(ditto_run(&vm, "rm -f /root/.local/bin/claude", 60, &st));
    c = INST("other-os.sh", "sh /lib/ditto/claude-install -y");
    r = ditto_run(&vm, c, 300, &st);
    icheck("a system the script refuses: its own line shown, then named with what uname says",
           has(r, "Unsupported operating system: Plan9") && has(r, "운영체제를 지원하지 않는다고") &&
               has(r, "uname -s: Linux, uname -m: x86_64") && has(r, "st=1") && !has(r, "인터넷 연결을 확인하세요"), r);
    free(c), free(r);
    c = INST("nospace.sh", "sh /lib/ditto/claude-install -y");
    r = ditto_run(&vm, c, 300, &st);
    icheck("a full disk", has(r, "No space left on device") && has(r, "디스크 자리가 모자랍니다") && has(r, "st=1") &&
           !has(r, "인터넷 연결을 확인하세요"), r);
    free(c), free(r);
    c = INST("odd.sh", "sh /lib/ditto/claude-install -y");
    r = ditto_run(&vm, c, 300, &st);
    icheck("any other failure: the exit code and the script's last line",
           has(r, "step one") && has(r, "종료 코드 3") && has(r, "끝 줄: the installer gave up here") && has(r, "st=1") &&
               !has(r, "인터넷 연결을 확인하세요"), r);
    free(c), free(r);
    c = INST("missing.sh", "sh /lib/ditto/claude-install -y");
    r = ditto_run(&vm, c, 300, &st);
    icheck("the script not there: HTTP 404", has(r, "HTTP 404") && has(r, "st=1"), r);
    free(c), free(r);
    r = ditto_run(&vm, "DITTO_CLAUDE_INSTALLER=http://10.0.2.2:1/install.sh sh /lib/ditto/claude-install -y; echo st=$?", 300, &st);
    icheck("no server: the connection named", has(r, "서버에 연결하지 못했습니다") && has(r, "st=1"), r);
    free(r);
    c = xasprintf("mv /usr/bin/curl /usr/bin/curl.off; %s/install.sh sh /lib/ditto/claude-install -y < /dev/null; echo st=$?; "
                  "mv /usr/bin/curl.off /usr/bin/curl", base);
    r = ditto_run(&vm, c, 300, &st);
    icheck("no curl and no archive: pkg's reason, then claude's",
           has(r, "꾸러미 목록을 받지 못했습니다") && has(r, "curl이 없고 깔지도 못했습니다") && has(r, "st=1") &&
               !has(r, "기본 저장소에 없는 것"), r);
    free(c), free(r);
#undef INST
    ditto_poweroff(&vm, 60);
    remove_tree(tmp);
    return ifails;
}

int main(int argc, char **argv)
{
    tool_name = "claudetest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 5) die("usage: claudetest KERNEL INITRD MBR LOADER [NODE_DIR]");
    const char *kernel = argv[1], *initrd = argv[2];
    const char *src = argc > 5 ? argv[5] : env_or("CLAUDE_NODE", "/opt/node22");
    int ifailed = 0;
    if (have_prog("mkfs.ext4") && have_prog("dpkg-query"))
        ifailed = installer_tests(kernel, initrd, argv[3], argv[4]);
    else
        printf("claudetest: installer tests skipped (needs a Debian or Ubuntu host)\n");
    char *node = xasprintf("%s/bin/node", src), *pkg = xasprintf("%s/" PKG, src);
    if (!is_file(node) || !is_dir(pkg) || !have_prog("mkfs.ext4") || !have_prog("dpkg-query")) {
        printf("claudetest: Node part skipped (needs a Node.js folder with @anthropic-ai/claude-code, and a Debian or Ubuntu host)\n");
        return ifailed ? 1 : 0;
    }
    char *tmp = make_temp_dir("claudetest-");
    /* a Node folder with only npm and Claude Code in it */
    char *nd = xasprintf("%s/node", tmp), *cmd;
    cmd = xasprintf("mkdir -p '%s/bin' '%s/lib/node_modules/@anthropic-ai'", nd, nd);
    if (run_sh(cmd, NULL)) die("mkdir failed");
    free(cmd);
    char *nbin = xasprintf("%s/bin/node", nd), *npkg = xasprintf("%s/" PKG, nd);
    char *cp1[] = {"cp", "--preserve=mode,timestamps", node, nbin, NULL};
    must(cp1);
    char *cp2[] = {"cp", "-R", "-P", "--preserve=mode,timestamps", pkg, npkg, NULL};
    must(cp2);
    char *link = xasprintf("%s/bin/claude", nd);
    if (symlink("../" PKG "/cli.js", link)) die_errno("%s", link);
    char *img = xasprintf("%s/node.img", tmp), *mkrootfs = xasprintf("%s/mkrootfs", env_or("DITTO_TOOLS", "build/host"));
    char *nodeopt = xasprintf("--node=%s", nd);
    char *mk[] = {mkrootfs, img, "2048", nodeopt, NULL};
    struct buf discard = {0};
    if (run_prog(mk, &discard, false)) die("mkrootfs failed");
    char *sh = xasprintf("%s/check.sh", tmp);
    write_file(sh, SCRIPT, strlen(SCRIPT));
    cmd = xasprintf("write %s /root/check.sh", sh);
    char *dfs[] = {"debugfs", "-w", "-R", cmd, img, NULL};
    must(dfs);

    struct vm vm;
    const char *disks[] = {img, NULL};
    struct ditto_opts o = {.kernel = kernel, .initrd = initrd, .disks = disks, .mem = "3072M"};
    if (!ditto_boot(&vm, &o)) {
        remove_tree(tmp);
        die("Ditto did not boot to a shell");
    }
    static const char *const mounts[] = {"mount /dev/vda /mnt", "mount --bind /dev /mnt/dev",
                                         "mount -t proc proc /mnt/proc", "mount -t tmpfs tmpfs /mnt/tmp"};
    int st;
    for (int i = 0; i < 4; i++) free(ditto_run(&vm, mounts[i], 300, &st));
    char *out = ditto_run(&vm, "chroot /mnt /bin/bash /root/check.sh", 900, &st);
    free(ditto_run(&vm, "umount /mnt/tmp; umount /mnt/proc; umount /mnt/dev; umount /mnt", 300, &st));
    vm_close(&vm);

    char *plain = plain_text(out);
    struct buf sq = {0};
    buf_reserve(&sq, 0);
    for (const char *p = plain; *p; p++)
        if (!strchr(" \t\n\r\f\v", *p)) buf_addc(&sq, *p);
    struct {
        const char *name;
        bool ok;
    } checks[] = {
        {"node runs a script", has(plain, "node 3")},
        {"fs.promises.readFile (fstat of an open file)", has(plain, "fsread true")},
        {"a timer fires", has(plain, "timer fired")},
        {"a child process", has(plain, "child hi")},
        {"claude --version", re_find("[0-9]+\\.[0-9]+\\.[0-9]+ \\(Claude Code\\)", plain, NULL, 0)},
        {"claude draws its welcome screen on the terminal", has((char *)sq.data, "WelcometoClaudeCode")},
    };
    int fails = 0;
    for (size_t i = 0; i < sizeof checks / sizeof checks[0]; i++) {
        printf("claudetest: %s %s\n", checks[i].ok ? "ok   " : "FAIL:", checks[i].name);
        if (!checks[i].ok) fails++;
    }
    if (fails) {
        size_t n = strlen(plain);
        printf("%s\n", n > 3000 ? plain + n - 3000 : plain);
    }
    remove_tree(tmp);
    fails += ifailed;
    if (fails) {
        printf("claudetest: %d failed\n", fails);
        return 1;
    }
    printf("claudetest: all passed\n");
    return 0;
}
