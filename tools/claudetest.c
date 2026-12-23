/*
 * claudetest: Node.js and Claude Code, unmodified, run on Ditto.
 *
 *   claudetest build/ditto.bin build/ditto-initramfs.cpio [NODE_DIR]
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

int main(int argc, char **argv)
{
    tool_name = "claudetest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) die("usage: claudetest KERNEL INITRD [NODE_DIR]");
    const char *kernel = argv[1], *initrd = argv[2];
    const char *src = argc > 3 ? argv[3] : env_or("CLAUDE_NODE", "/opt/node22");
    char *node = xasprintf("%s/bin/node", src), *pkg = xasprintf("%s/" PKG, src);
    if (!is_file(node) || !is_dir(pkg) || !have_prog("mkfs.ext4") || !have_prog("dpkg-query")) {
        printf("claudetest: skipped (needs a Node.js folder with @anthropic-ai/claude-code, and a Debian or Ubuntu host)\n");
        return 0;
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
    if (fails) {
        printf("claudetest: %d failed\n", fails);
        return 1;
    }
    printf("claudetest: all passed\n");
    return 0;
}
