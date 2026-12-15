/*
 * ko.h: Korean for the C library's error numbers, shared by dsh and the
 * Ditto commands.  Messages are Korean first; see lang_is_korean().
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_KO_H
#define DITTO_KO_H

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* English when LC_ALL, LC_MESSAGES or LANG (the first one set) starts
 * with "en"; Korean otherwise, including when nothing is set. */
static inline bool lang_is_korean(void)
{
    const char *names[] = { "LC_ALL", "LC_MESSAGES", "LANG" };
    for (int i = 0; i < 3; i++) {
        const char *v = getenv(names[i]);
        if (v && *v) return strncmp(v, "en", 2) != 0;
    }
    return true;
}

static inline const char *ko_strerror(int e)
{
    switch (e) {
    case ENOENT: return "그런 파일이나 디렉터리가 없습니다";
    case EACCES: return "권한이 없습니다";
    case EPERM: return "허용되지 않은 작업입니다";
    case EEXIST: return "이미 있습니다";
    case ENOTDIR: return "디렉터리가 아닙니다";
    case EISDIR: return "디렉터리입니다";
    case ENOTEMPTY: return "디렉터리가 비어 있지 않습니다";
    case EBADF: return "잘못된 파일 번호입니다";
    case EINVAL: return "잘못된 인자입니다";
    case ENOMEM: return "메모리가 부족합니다";
    case ENOSPC: return "저장 공간이 부족합니다";
    case EROFS: return "읽기 전용 파일 시스템입니다";
    case ENOEXEC: return "실행 파일 형식이 아닙니다";
    case E2BIG: return "인자 목록이 너무 깁니다";
    case EMFILE: return "열린 파일이 너무 많습니다";
    case ENAMETOOLONG: return "이름이 너무 깁니다";
    case ELOOP: return "심볼릭 링크가 너무 많이 이어집니다";
    case EBUSY: return "사용 중입니다";
    case EXDEV: return "다른 파일 시스템으로는 옮길 수 없습니다";
    case ESRCH: return "그런 프로세스가 없습니다";
    case ECHILD: return "자식 프로세스가 없습니다";
    case EINTR: return "중간에 끊겼습니다";
    case EIO: return "입출력 오류";
    case EPIPE: return "끊어진 파이프";
    case ETXTBSY: return "실행 중인 파일입니다";
    case ENOTTY: return "터미널이 아닙니다";
    case ENOSYS: return "아직 지원하지 않는 기능입니다";
    case ENXIO: return "그런 장치나 주소가 없습니다";
    case ENODEV: return "그런 장치가 없습니다";
    case EAGAIN: return "지금은 할 수 없습니다. 다시 해 보세요";
    case EFBIG: return "파일이 너무 큽니다";
    case ESPIPE: return "위치를 옮길 수 없는 파일입니다";
    case EMLINK: return "링크가 너무 많습니다";
    case ERANGE: return "값이 범위를 벗어났습니다";
    case EFAULT: return "잘못된 주소입니다";
    case ENFILE: return "시스템에 열린 파일이 너무 많습니다";
    case ENOTSUP: return "지원하지 않는 작업입니다";
    case ETIMEDOUT: return "시간이 다 되었습니다";
    case ECONNRESET: return "상대가 연결을 끊었습니다";
    case ECONNABORTED: return "연결이 중간에 끊겼습니다";
    case ENETUNREACH: return "그 네트워크로 가는 길이 없습니다";
    case EHOSTUNREACH: return "그 호스트로 가는 길이 없습니다";
    case ENETDOWN: return "네트워크가 꺼져 있습니다";
    case EADDRNOTAVAIL: return "이 컴퓨터의 주소가 아닙니다";
    case ENOTCONN: return "연결되어 있지 않습니다";
    case EISCONN: return "이미 연결되어 있습니다";
    case ENOTSOCK: return "소켓이 아닙니다";
    case EMSGSIZE: return "메시지가 너무 깁니다";
    case EAFNOSUPPORT: return "지원하지 않는 주소 종류입니다";
    case EPROTONOSUPPORT: return "지원하지 않는 프로토콜입니다";
    case EINPROGRESS: return "연결하는 중입니다";
    case ENOBUFS: return "버퍼가 모자랍니다";
    case ECONNREFUSED: return "연결을 거부당했습니다";
    case EADDRINUSE: return "주소가 이미 쓰이고 있습니다";
    case EDEADLK: return "교착 상태가 생길 수 있습니다";
    default: return strerror(e);
    }
}

#endif
