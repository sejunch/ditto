#!/usr/bin/env python3
"""mkrootfs: an ext4 disk image holding a small Ubuntu, taken from this machine.

    python3 tools/mkrootfs.py OUT.img [SIZE_MB] [--with-gcc] [--with-x] [--firefox=TAR] [--node=DIR]

The build host's own Debian or Ubuntu packages are copied, file by file
(as `dpkg -L` lists them, without manuals and translations), together
with every shared library their programs load (found with ldd), into a
staging tree laid out like Ubuntu's (/bin, /lib and /sbin pointing into
/usr).  A few files under /etc are written fresh; ldconfig builds the
library cache for the new root; mkfs.ext4 -d turns the tree into the
image.  Nothing is changed on the host.

The programs are the distribution's own builds, unmodified: Ditto runs
them through its Linux system call layer after

    mount /dev/vda /mnt
    mount --bind /dev /mnt/dev
    mount -t proc proc /mnt/proc
    chroot /mnt /bin/bash

--firefox=TAR unpacks Mozilla's own Linux build (firefox-*.tar.xz, as
download.mozilla.org gives it) into /opt/firefox, links /usr/bin/firefox
to it, and copies the libraries it loads (GTK, X, ALSA, D-Bus...) from
the host like any other program.

--node=DIR copies a Node.js folder (bin/node, lib/node_modules with the
npm packages installed in it) into /opt/node and links its programs from
/usr/bin.

The image is for testing and trying Ditto; it is not part of Ditto and
is not distributed with it (the packages keep their own licences, which
the image carries under /usr/share/doc/*/copyright).

SPDX-License-Identifier: MIT
"""
import os
import shutil
import stat
import subprocess
import sys
import tempfile

PACKAGES = [
    # the base
    "libc6", "libgcc-s1", "libstdc++6", "bash", "dash", "coreutils", "grep", "sed", "mawk", "findutils",
    "tar", "gzip", "xz-utils", "bzip2", "diffutils", "less", "ncurses-base", "ncurses-bin",
    "procps", "util-linux", "file", "libmagic1t64", "libmagic-mgc", "bc", "jq", "nano",
    "vim", "vim-runtime", "vim-common",
    # languages and tools
    "python3", "python3-minimal", "python3.12", "python3.12-minimal", "libpython3.12-minimal",
    "libpython3.12-stdlib", "perl", "perl-base", "perl-modules-5.38", "libperl5.38t64",
    "git", "make",
]
# Installing more: apt and dpkg, so `pkg install` (rootfs/bin/pkg) brings in
# packages from the archive this disk's packages came from.
APT = ["apt", "libapt-pkg6.0t64", "dpkg", "debconf", "gpgv", "debianutils", "ubuntu-keyring", "libc-bin"]
GCC = ["gcc", "gcc-13", "gcc-13-x86-64-linux-gnu", "cpp", "cpp-13", "cpp-13-x86-64-linux-gnu",
       "binutils", "binutils-x86-64-linux-gnu", "binutils-common", "libbinutils", "libsframe1",
       "libctf0", "libctf-nobfd0", "libgprofng0", "libc6-dev", "libc-dev-bin", "libgcc-13-dev",
       "linux-libc-dev", "libcrypt-dev", "libisl23", "libmpc3", "libmpfr6", "libgmp10", "libzstd1"]
# An X server with no screen of its own (Xvfb draws into memory, or into a
# file with -fbdir) and a few X programs to try on it.
X11 = ["xvfb", "xserver-common", "x11-xkb-utils", "xkb-data", "xauth", "xfonts-encodings",
       "xfonts-utils", "xfonts-scalable", "imagemagick", "imagemagick-6.q16", "imagemagick-6-common",
       "libmagickcore-6.q16-7t64", "libmagickwand-6.q16-7t64",
       # GTK 3 with what it loads at run time (themes, icons, fonts, schemas)
       "libgtk-3-0t64", "libgtk-3-common", "adwaita-icon-theme", "hicolor-icon-theme", "fontconfig",
       "fontconfig-config", "fonts-dejavu-core", "fonts-dejavu-mono", "libglib2.0-0t64", "libglib2.0-data",
       "gsettings-desktop-schemas", "shared-mime-info", "libgdk-pixbuf-2.0-0", "libgdk-pixbuf2.0-common",
       # a font with Hangul, so Korean pages and labels show
       "fonts-wqy-zenhei"]
SKIP = ("/usr/share/doc/", "/usr/share/man/", "/usr/share/info/", "/usr/share/locale/",
        "/usr/share/lintian/", "/usr/share/bug/", "/usr/share/menu/")
KEEP_DOC = "/copyright"

ETC = {
    "passwd": "root:x:0:0:root:/root:/bin/bash\nnobody:x:65534:65534:nobody:/nonexistent:/usr/sbin/nologin\n",
    "group": "root:x:0:\nnogroup:x:65534:\n",
    "hostname": "ditto\n",
    "hosts": "127.0.0.1 localhost ditto\n",
    "nsswitch.conf": "passwd: files\ngroup: files\nhosts: files dns\n",
    "profile": ("export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin\n"
                "export LANG=C.UTF-8 TERM=${TERM:-linux}\n"
                "[ -n \"$BASH_VERSION\" ] && PS1='\\u@ditto:\\w\\$ '\n"),
    "bash.bashrc": "[ -z \"$PS1\" ] && return\nPS1='\\u@ditto:\\w\\$ '\n",
    "ld.so.conf": "include /etc/ld.so.conf.d/*.conf\n",
    "shells": "/bin/sh\n/bin/bash\n/usr/bin/bash\n",
    # What the disk says it is: Ditto.  The packages are still the build
    # host's (ID_LIKE and the codename keep tools that ask working), and each
    # one's copyright file stays under /usr/share/doc, shown by `notices`.
    "lsb-release": "DISTRIB_ID=Ditto\nDISTRIB_RELEASE=2026.12\nDISTRIB_DESCRIPTION=\"Ditto\"\n",
    "issue": "Ditto \\n \\l\n\n",
    "issue.net": "Ditto\n",
}


def dpkg_database(st):
    """dpkg's record of what is installed, for apt: every package that has a
    file on the disk (also those whose libraries came along through ldd),
    with its paragraph from this machine's status file and its file list.
    And apt's own setup: where to get packages, run as root, no pager."""
    owner = {}
    info = "/var/lib/dpkg/info"
    for name in os.listdir(info):
        if not name.endswith(".list"):
            continue
        pkg = name[:-5]
        with open(os.path.join(info, name), errors="replace") as f:
            for line in f:
                path = line.rstrip("\n")
                if path and not path.endswith("/"):
                    owner.setdefault(path, pkg)
    def canon(path):
        # /lib, /bin and /sbin are links into /usr: a file has two names
        for a in ("/lib/", "/bin/", "/sbin/", "/lib64/"):
            if path.startswith(a):
                return "/usr" + path
        return path
    canon_owner = {}
    for path, pkg in owner.items():
        canon_owner.setdefault(canon(path), pkg)
    have = set()
    for path in st.copied:
        if os.path.isdir(path) and not os.path.islink(path):
            continue                    # directories belong to many packages
        p = owner.get(path) or canon_owner.get(canon(path)) or canon_owner.get(canon(os.path.realpath(path)))
        if p:
            have.add(p)
    with open("/var/lib/dpkg/status", errors="replace") as f:
        paras = f.read().split("\n\n")
    keep = []
    for para in paras:
        fields = dict(l.split(": ", 1) for l in para.splitlines() if ": " in l and not l.startswith(" "))
        name, arch = fields.get("Package"), fields.get("Architecture", "")
        if not name or "install ok installed" not in fields.get("Status", ""):
            continue
        if name in have or f"{name}:{arch}" in have:
            keep.append(para.strip("\n"))
            for suffix in (".list", ".md5sums", ".conffiles"):
                for n in (name + suffix, f"{name}:{arch}{suffix}"):
                    src = os.path.join(info, n)
                    if os.path.exists(src):
                        os.makedirs(st.dest(info), exist_ok=True)
                        shutil.copy2(src, st.dest(os.path.join(info, n)))
    for d in ("/var/lib/dpkg/info", "/var/lib/dpkg/updates", "/var/lib/dpkg/triggers", "/var/lib/apt/lists/partial",
              "/var/cache/apt/archives/partial", "/var/log/apt", "/etc/apt/sources.list.d", "/etc/apt/apt.conf.d",
              "/etc/apt/preferences.d", "/etc/apt/trusted.gpg.d"):
        os.makedirs(st.dest(d), exist_ok=True)
    # A package that only shares a file with one copied here (and whose own
    # dependencies are not on the disk) is left out, so the record is whole.
    def fields_of(para):
        f, key = {}, None
        for line in para.splitlines():
            if line.startswith((" ", "\t")) and key:
                f[key] += " " + line.strip()
            elif ": " in line:
                key, v = line.split(": ", 1)
                f[key] = v
        return f
    while True:
        fs = [fields_of(p) for p in keep]
        names = {f["Package"] for f in fs}
        provides = {x.strip().split(" ")[0] for f in fs for x in f.get("Provides", "").split(",") if x.strip()}
        bad = set()
        for f in fs:
            for field in ("Pre-Depends", "Depends"):
                for dep in f.get(field, "").split(","):
                    alts = [a.strip().split(" ")[0].split(":")[0] for a in dep.split("|") if a.strip()]
                    if alts and not any(a in names or a in provides for a in alts):
                        bad.add(f["Package"])
        if not bad:
            break
        keep = [p for p, f in zip(keep, fs) if f["Package"] not in bad]
    with open(st.dest("/var/lib/dpkg/status"), "w") as f:
        f.write("\n\n".join(keep) + "\n")
    for n in ("available", "lock", "lock-frontend", "triggers/Lock"):
        open(st.dest("/var/lib/dpkg/" + n), "a").close()
    code = "noble"
    try:
        with open("/usr/lib/os-release") as f:
            for line in f:
                if line.startswith("VERSION_CODENAME="):
                    code = line.split("=", 1)[1].strip().strip('"')
    except OSError:
        pass
    # A mirror in Korea first (much faster there), the archive itself when
    # it fails: apt's mirror method goes down the list.  Signatures are
    # checked the same either way.
    with open(st.dest("/etc/apt/ditto-mirrors.txt"), "w") as f:
        f.write("http://mirror.kakao.com/ubuntu\nhttp://archive.ubuntu.com/ubuntu\n")
    with open(st.dest("/etc/apt/sources.list.d/ditto.sources"), "w") as f:
        f.write("Types: deb\nURIs: mirror+file:/etc/apt/ditto-mirrors.txt\n"
                f"Suites: {code} {code}-updates {code}-security\nComponents: main universe\n"
                "Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg\n")
    with open(st.dest("/etc/apt/apt.conf.d/99ditto"), "w") as f:
        f.write('APT::Sandbox::User "root";\nDpkg::Use-Pty "0";\nAcquire::Languages "none";\n'
                'APT::Install-Recommends "false";\nBinary::apt::Pager "false";\n')
    print(f"mkrootfs: dpkg knows {len(keep)} packages")


def os_release():
    """/usr/lib/os-release for the disk: Ditto's name, the host's codename."""
    host = {}
    try:
        with open("/usr/lib/os-release") as f:
            for line in f:
                k, _, v = line.strip().partition("=")
                host[k] = v.strip('"')
    except OSError:
        pass
    like = " ".join(x for x in (host.get("ID", ""), host.get("ID_LIKE", "")) if x)
    out = ['NAME="Ditto"', 'PRETTY_NAME="Ditto"', "ID=ditto", 'VERSION_ID="2026.12"',
           'HOME_URL="https://github.com/sejunch/ditto"']
    if like:
        out.append('ID_LIKE="%s"' % like)
    for k in ("VERSION_CODENAME", "UBUNTU_CODENAME"):
        if host.get(k):
            out.append("%s=%s" % (k, host[k]))
    return "\n".join(out) + "\n"


def host_status():
    """This machine's dpkg status: name -> (fields) for installed packages,
    and name -> packages that provide it."""
    pk, prov = {}, {}
    with open("/var/lib/dpkg/status", errors="replace") as f:
        for para in f.read().split("\n\n"):
            fields, key = {}, None
            for line in para.splitlines():
                if line.startswith((" ", "\t")) and key:
                    fields[key] += " " + line.strip()
                elif ": " in line:
                    key, v = line.split(": ", 1)
                    fields[key] = v
            name = fields.get("Package")
            if name and "install ok installed" in fields.get("Status", ""):
                pk[name] = fields
                for p in fields.get("Provides", "").split(","):
                    p = p.strip().split(" ")[0]
                    if p:
                        prov.setdefault(p, []).append(name)
    return pk, prov


def with_dependencies(pkgs):
    """pkgs and everything they depend on (Depends, Pre-Depends), as
    installed here, so that dpkg's record on the disk is whole and apt can
    install more without first wanting to repair it."""
    pk, prov = host_status()
    out, todo = [], list(pkgs)
    seen = set()
    while todo:
        n = todo.pop(0).split(":")[0]
        if n in seen:
            continue
        seen.add(n)
        out.append(n)
        f = pk.get(n)
        if not f:
            continue
        for field in ("Pre-Depends", "Depends"):
            for dep in f.get(field, "").split(","):
                alts = [a.strip().split(" ")[0].split(":")[0] for a in dep.split("|") if a.strip()]
                if not alts:
                    continue
                pick = next((a for a in alts if a in pk), None) or \
                    next((prov[a][0] for a in alts if a in prov), None)
                if pick and pick not in seen:
                    todo.append(pick)
    return out


def installed(pkg):
    r = subprocess.run(["dpkg-query", "-W", "-f=${Status}", pkg], capture_output=True, text=True)
    return r.returncode == 0 and "installed" in r.stdout and "not-installed" not in r.stdout


def files_of(pkg):
    r = subprocess.run(["dpkg", "-L", pkg], capture_output=True, text=True)
    return [l for l in r.stdout.splitlines() if l.startswith("/")]


class Stage:
    def __init__(self, root):
        self.root = root
        self.copied = set()
        for d in ("usr/bin", "usr/sbin", "usr/lib", "usr/lib64", "etc", "proc", "sys", "dev", "run",
                  "root", "home", "mnt", "var/tmp", "var/lib", "tmp"):
            os.makedirs(os.path.join(root, d), exist_ok=True)
        for link, target in (("bin", "usr/bin"), ("sbin", "usr/sbin"), ("lib", "usr/lib"),
                             ("lib64", "usr/lib64")):
            os.symlink(target, os.path.join(root, link))
        os.chmod(os.path.join(root, "tmp"), 0o1777)
        os.chmod(os.path.join(root, "var/tmp"), 0o1777)
        os.chmod(os.path.join(root, "root"), 0o700)

    def dest(self, path):
        return os.path.join(self.root, path.lstrip("/"))

    def copy(self, path):
        """Copy one host path (a file or a symlink, and what a symlink
        points to) into the stage at the same place."""
        if path in self.copied:
            return
        self.copied.add(path)
        try:
            st = os.lstat(path)
        except OSError:
            return
        d = self.dest(path)
        if stat.S_ISDIR(st.st_mode):
            os.makedirs(d, exist_ok=True)
            return
        os.makedirs(os.path.dirname(d), exist_ok=True)
        if os.path.lexists(d):
            return
        if stat.S_ISLNK(st.st_mode):
            target = os.readlink(path)
            os.symlink(target, d)
            self.copy(os.path.normpath(os.path.join(os.path.dirname(path), target)))
        elif stat.S_ISREG(st.st_mode):
            shutil.copy2(path, d)


def is_elf(path):
    try:
        with open(path, "rb") as f:
            return f.read(4) == b"\x7fELF"
    except OSError:
        return False


def libs_of(path, extra=None):
    env = dict(os.environ, LD_LIBRARY_PATH=extra) if extra else None
    r = subprocess.run(["ldd", path], capture_output=True, text=True, env=env)
    out = []
    for line in r.stdout.splitlines():
        parts = line.split()
        if "=>" in parts:
            i = parts.index("=>")
            if i + 1 < len(parts) and parts[i + 1].startswith("/"):
                out.append(parts[i + 1])
        elif parts and parts[0].startswith("/"):
            out.append(parts[0])
    return out


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if not args:
        print(__doc__)
        return 2
    out = args[0]
    size_mb = int(args[1]) if len(args) > 1 else 1024
    pkgs = PACKAGES + APT + (GCC if "--with-gcc" in sys.argv else []) + (X11 if "--with-x" in sys.argv else [])
    with tempfile.TemporaryDirectory() as tmp:
        st = Stage(os.path.join(tmp, "root"))
        missing = []
        pkgs = with_dependencies(pkgs)
        for pkg in pkgs:
            if not installed(pkg):
                missing.append(pkg)
                continue
            for f in files_of(pkg):
                if f.startswith(SKIP) and not f.endswith(KEEP_DOC):
                    continue
                st.copy(f)
        # Firefox, as Mozilla builds it, in /opt/firefox.
        ff = next((a.split("=", 1)[1] for a in sys.argv if a.startswith("--firefox=")), None)
        ffdir = st.dest("/opt/firefox")
        todo = []
        if ff:
            os.makedirs(st.dest("/opt"), exist_ok=True)
            subprocess.run(["tar", "-xJf", ff, "-C", st.dest("/opt")], check=True)
            if not os.path.isfile(os.path.join(ffdir, "firefox")):
                raise SystemExit("mkrootfs: %s has no firefox/firefox" % ff)
            os.symlink("/opt/firefox/firefox", st.dest("/usr/bin/firefox"))
            for dp, _, fs in os.walk(ffdir):
                todo += [os.path.join(dp, f) for f in fs if is_elf(os.path.join(dp, f))]
        # Node.js, as nodejs.org builds it (a folder with bin/node and
        # lib/node_modules), in /opt/node, with whatever npm packages it holds.
        nd = next((a.split("=", 1)[1] for a in sys.argv if a.startswith("--node=")), None)
        if nd:
            if not os.path.isfile(os.path.join(nd, "bin", "node")):
                raise SystemExit("mkrootfs: %s has no bin/node" % nd)
            os.makedirs(st.dest("/opt"), exist_ok=True)
            shutil.copytree(nd, st.dest("/opt/node"), symlinks=True)
            for b in os.listdir(st.dest("/opt/node/bin")):
                link = st.dest("/usr/bin/" + b)
                if not os.path.lexists(link):
                    os.symlink("/opt/node/bin/" + b, link)
            todo.append(os.path.join(nd, "bin", "node"))
        # Every shared library a program or library here loads.
        todo += [p for p in list(st.copied) if os.path.isfile(p) and is_elf(p)]
        seen = set()
        while todo:
            p = todo.pop()
            if p in seen:
                continue
            seen.add(p)
            for lib in libs_of(p, ffdir if p.startswith(ffdir) else None):
                if lib.startswith(st.root):     # Firefox's own, already there
                    continue
                if lib not in st.copied:
                    st.copy(lib)
                    real = os.path.realpath(lib)
                    todo.append(real)
        # The C.UTF-8 locale, the time zone, /etc.
        for d in ("/usr/lib/locale/C.utf8",):
            for dp, _, fs in os.walk(d):
                for f in fs:
                    st.copy(os.path.join(dp, f))
        for z in ("/usr/share/zoneinfo/Asia/Seoul", "/usr/share/zoneinfo/UTC", "/usr/share/zoneinfo/Etc/UTC"):
            st.copy(z)
        for f in ("/etc/os-release", "/usr/lib/os-release", "/etc/inputrc", "/etc/vim/vimrc",
                  "/etc/magic", "/etc/ld.so.conf.d/x86_64-linux-gnu.conf", "/etc/ld.so.conf.d/libc.conf",
                  "/etc/gitconfig", "/etc/protocols", "/etc/services", "/etc/mime.types"):
            st.copy(f)
        # Caches Debian's triggers write, not in any package: GTK finds its
        # input method modules (im-wayland: text input on Wayland, Hangul from
        # dwin) and gdk-pixbuf its image loaders through them.
        for f in ("/usr/lib/x86_64-linux-gnu/gtk-3.0/3.0.0/immodules.cache",
                  "/usr/lib/x86_64-linux-gnu/gdk-pixbuf-2.0/2.10.0/loaders.cache"):
            if os.path.exists(f) and os.path.isdir(st.dest(os.path.dirname(f))):
                st.copy(f)
        for name, text in ETC.items():
            p = st.dest("/etc/" + name)
            if os.path.lexists(p):
                os.unlink(p)
            with open(p, "w") as f:
                f.write(text)
        for p in (st.dest("/usr/lib/os-release"), st.dest("/etc/os-release")):
            if os.path.lexists(p):
                os.unlink(p)
        with open(st.dest("/usr/lib/os-release"), "w") as f:
            f.write(os_release())
        os.symlink("../usr/lib/os-release", st.dest("/etc/os-release"))
        dpkg_database(st)
        # Commands Debian names through update-alternatives (awk, vi, vim,
        # editor, pager...): point each straight at the program chosen on
        # this machine, when that program was copied.
        for d in ("/usr/bin", "/usr/sbin"):
            for name in os.listdir(d):
                link = os.path.join(d, name)
                if not os.path.islink(link) or not os.readlink(link).startswith("/etc/alternatives/"):
                    continue
                real = os.path.realpath(link)
                if real in st.copied and not os.path.lexists(st.dest(link)):
                    os.symlink(real, st.dest(link))
        # Ubuntu's own choices where this machine may have changed them
        # (update-alternatives, diversions): sh is dash, python3 is 3.12.
        for link, target in (("/usr/bin/sh", "dash"), ("/usr/bin/python3", "python3.12")):
            p = st.dest(link)
            if os.path.lexists(p):
                os.unlink(p)
            os.symlink(target, p)
        lt = st.dest("/etc/localtime")
        if os.path.lexists(lt):
            os.unlink(lt)
        os.symlink("/usr/share/zoneinfo/Asia/Seoul", lt)
        with open(st.dest("/root/.bashrc"), "w") as f:
            f.write(". /etc/profile\n")
        subprocess.run(["ldconfig", "-r", st.root], check=False)
        img_dir = os.path.dirname(os.path.abspath(out))
        os.makedirs(img_dir, exist_ok=True)
        if os.path.exists(out):
            os.unlink(out)
        with open(out, "wb") as f:
            f.truncate(size_mb << 20)
        subprocess.run(["mkfs.ext4", "-q", "-F", "-L", "ditto-linux", "-d", st.root, out], check=True)
        used = subprocess.run(["du", "-sm", st.root], capture_output=True, text=True).stdout.split()[0]
        print(f"mkrootfs: {out}: {len(st.copied)} files, {used} MiB, from {len(pkgs) - len(missing)} packages"
              + (f" (not installed here: {', '.join(missing)})" if missing else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
