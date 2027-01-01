/*
 * updserve: serve an update bundle (tools/mkbundle.c) to Ditto in QEMU,
 * for `make update-serve`.
 *
 *   updserve DIR [PORT]
 *
 * It listens on 127.0.0.1 only (port 8790 unless PORT), so nothing but
 * this machine reaches it; QEMU's user network shows the host's loopback
 * to the guest as 10.0.2.2, which is where `ditto update` looks first
 * (http://10.0.2.2:8790/, or update.url in /etc/ditto/update.conf).
 * GET and HEAD of the files in DIR, nothing else; Ctrl-C stops it.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    tool_name = "updserve";
    if (argc < 2 || argc > 3) die("usage: updserve DIR [PORT]");
    char *man = xasprintf("%s/MANIFEST", argv[1]);
    if (access(man, R_OK)) die("%s: no bundle there (make update-bundle)", argv[1]);
    int port = argc == 3 ? atoi(argv[2]) : 8790;
    if (port <= 0 || port > 65535) die("bad port %s", argv[2]);
    port = http_serve_dir_port(argv[1], false, port);
    printf("업데이트를 127.0.0.1:%d 에서 내놓습니다 (%s).\n"
           "QEMU의 Ditto에서: sudo ditto update   (또는 설정 > 업데이트 > 업데이트 찾기)\n"
           "멈추려면 Ctrl-C\n", port, argv[1]);
    fflush(stdout);
    for (;;) pause();
}
