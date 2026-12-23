/*
 * xproccheck.exe: Windows objects shared between processes.
 *
 * The program starts copies of itself and passes them objects the ways
 * multi-process Windows programs (browsers with content processes,
 * installers and their helpers) do:
 *
 *   - inheritance: an inheritable pipe, file mapping and event reach a
 *     child made with bInheritHandles, under the same handle values; one
 *     that isn't inheritable doesn't; with PROC_THREAD_ATTRIBUTE_HANDLE_LIST
 *     only the listed ones do;
 *   - names: an event, mutex, semaphore and file mapping made with a name
 *     are opened by name in the child, which changes them; a mutex whose
 *     owner process ends is abandoned;
 *   - DuplicateHandle into another process and out of it (with
 *     DUPLICATE_CLOSE_SOURCE), as Chromium's and Firefox's IPC passes
 *     handles in messages;
 *   - a named pipe whose server waits with an overlapped ConnectNamedPipe
 *     on an I/O completion port, and a client in another process.
 *
 * Each child exits with the number of its own failures.  Built with clang
 * for x86_64-pc-windows-msvc against msvcrt.dll.  It prints a line per
 * check ("통과" or "실패") and a summary line, and exits with the number
 * of failures.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "win.h"

int _fltused;

IMP int __getmainargs(int *argc, char ***argv, char ***envp, int glob, void *startinfo);
char *strcpy(char *, const char *);
IMP BOOL WINAPI ConnectNamedPipe(HANDLE, void *);
IMP HANDLE WINAPI OpenFileMappingW(DWORD, BOOL, LPCWSTR);
IMP BOOL WINAPI ResetEvent(HANDLE);
IMP HANDLE WINAPI OpenProcess(DWORD, BOOL, DWORD);
IMP BOOL WINAPI InitializeProcThreadAttributeList(void *, DWORD, DWORD, SIZE_T *);
IMP BOOL WINAPI UpdateProcThreadAttribute(void *, DWORD, ULONG_PTR, void *, SIZE_T, void *, SIZE_T *);
IMP void WINAPI DeleteProcThreadAttributeList(void *);
IMP BOOL WINAPI GetOverlappedResult(HANDLE, void *, DWORD *, BOOL);
IMP HANDLE WINAPI OpenMutexW(DWORD, BOOL, LPCWSTR);
IMP HANDLE WINAPI OpenSemaphoreW(DWORD, BOOL, LPCWSTR);
IMP BOOL WINAPI SetHandleInformation(HANDLE, DWORD, DWORD);
IMP BOOL WINAPI GetHandleInformation(HANDLE, DWORD *);
IMP BOOL WINAPI WaitNamedPipeW(LPCWSTR, DWORD);

#define EXTENDED_STARTUPINFO_PRESENT 0x80000
#define PROC_THREAD_ATTRIBUTE_HANDLE_LIST 0x20002
#define DUPLICATE_CLOSE_SOURCE 1
#define DUPLICATE_SAME_ACCESS 2
#define PROCESS_DUP_HANDLE 0x40
#define SYNCHRONIZE 0x100000
#define FILE_MAP_ALL_ACCESS 0xf001f
#define FILE_MAP_READ 4
#define PIPE_ACCESS_DUPLEX 3
#define FILE_FLAG_OVERLAPPED 0x40000000
#define PIPE_TYPE_BYTE 0
#define ERROR_IO_PENDING 997
#define ERROR_PIPE_CONNECTED 535
#define ERROR_INVALID_HANDLE 6
#define WAIT_ABANDONED 0x80

typedef struct {
    ULONG_PTR internal, internal_high;
    DWORD offset, offset_high;
    HANDLE event;
} OVERLAPPED;

typedef struct {
    STARTUPINFOW si;
    void *attrs;
} STARTUPINFOEXW;

static int failures, checks;
static int in_child;
static char self[1024];

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) failures++;
    if (in_child) {
        /* a child says only what went wrong */
        if (!ok) printf("  자식 실패: %s (마지막 오류 %lu)\n", what, (unsigned long)GetLastError());
        return;
    }
    printf("%s: %s", ok ? "통과" : "실패", what);
    if (!ok) printf(" (마지막 오류 %lu)", (unsigned long)GetLastError());
    printf("\n");
    fflush(stdout);
}

static WCHAR *wide(const char *s)
{
    static WCHAR buf[4][1024];
    static int k;
    WCHAR *w = buf[k++ & 3];
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, 1024);
    return w;
}

static ULONG_PTR num(const char *s)
{
    return (ULONG_PTR)strtoul(s, NULL, 10);
}

/* start this program with the arguments after it; 0 on failure */
static HANDLE spawn(const char *args, BOOL inherit, HANDLE *list, int nlist)
{
    char cmd[2048];
    snprintf(cmd, sizeof cmd, "\"%s\" %s", self, args);
    STARTUPINFOEXW si;
    memset(&si, 0, sizeof si);
    si.si.cb = sizeof si;
    PROCESS_INFORMATION pi;
    DWORD flags = 0;
    char attrs[256];
    if (list) {
        SIZE_T size = sizeof attrs;
        InitializeProcThreadAttributeList(attrs, 1, 0, &size);
        UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list, nlist * sizeof(HANDLE), NULL,
                                  NULL);
        si.attrs = attrs;
        flags |= EXTENDED_STARTUPINFO_PRESENT;
    }
    BOOL ok = CreateProcessW(NULL, wide(cmd), NULL, NULL, inherit, flags, NULL, NULL, &si.si, &pi);
    if (list) DeleteProcThreadAttributeList(attrs);
    if (!ok) return NULL;
    CloseHandle(pi.thread);
    return pi.process;
}

/* wait for a child and take its exit code (its failures) */
static DWORD finish(HANDLE p)
{
    DWORD code = 999;
    if (!p || WaitForSingleObject(p, 30000) != WAIT_OBJECT_0) return 999;
    GetExitCodeProcess(p, &code);
    CloseHandle(p);
    return code;
}

static int read_all(HANDLE h, char *buf, int cap)
{
    DWORD got = 0, r;
    while (got < (DWORD)cap - 1 && ReadFile(h, buf + got, cap - 1 - got, &r, NULL) && r) got += r;
    buf[got] = 0;
    return (int)got;
}

static int valid(HANDLE h)
{
    DWORD f;
    return GetHandleInformation(h, &f);
}

/* ---- inheritance ---- */

static void check_inherit(void)
{
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE rd, wr;
    check(CreatePipe(&rd, &wr, &sa, 0), "상속되는 파이프");
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);   /* the parent's end stays here */
    DWORD f = 0;
    check(GetHandleInformation(wr, &f) && f == HANDLE_FLAG_INHERIT && GetHandleInformation(rd, &f) && f == 0,
          "GetHandleInformation이 상속 표시를 알려 줌");
    HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, 65536, NULL);
    char *view = map ? MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 0) : NULL;
    if (view) strcpy(view, "부모가 쓴 글");
    HANDLE ev = CreateEventW(&sa, TRUE, FALSE, NULL);
    HANDLE own = CreateEventW(NULL, TRUE, FALSE, NULL);     /* not inheritable */
    char args[256];
    snprintf(args, sizeof args, "inherit %llu %llu %llu %llu", (unsigned long long)(ULONG_PTR)wr,
             (unsigned long long)(ULONG_PTR)map, (unsigned long long)(ULONG_PTR)ev, (unsigned long long)(ULONG_PTR)own);
    HANDLE p = spawn(args, TRUE, NULL, 0);
    check(p != NULL, "bInheritHandles로 자식 실행");
    CloseHandle(wr);
    char buf[256];
    read_all(rd, buf, sizeof buf);
    CloseHandle(rd);
    check(!strcmp(buf, "자식이 상속받은 파이프로 씀"), "자식이 상속받은 파이프 핸들로 씀");
    check(WaitForSingleObject(ev, 20000) == WAIT_OBJECT_0, "자식이 상속받은 이벤트를 켜고, 부모의 대기가 끝남");
    DWORD code = finish(p);
    check(code == 0, "자식의 상속 검사(값이 같은 핸들, 상속되지 않는 핸들은 없음)");
    check(view && !strcmp(view, "자식이 고침"), "상속받은 파일 매핑에 자식이 쓴 것을 부모가 읽음");
    if (view) UnmapViewOfFile(view);
    CloseHandle(map);
    CloseHandle(ev);

    /* only what PROC_THREAD_ATTRIBUTE_HANDLE_LIST names */
    HANDLE r2, w2;
    CreatePipe(&r2, &w2, &sa, 0);
    SetHandleInformation(r2, HANDLE_FLAG_INHERIT, 0);
    HANDLE ev2 = CreateEventW(&sa, TRUE, FALSE, NULL);      /* inheritable, but not listed */
    snprintf(args, sizeof args, "list %llu %llu", (unsigned long long)(ULONG_PTR)w2, (unsigned long long)(ULONG_PTR)ev2);
    HANDLE listed[1] = {w2};
    p = spawn(args, TRUE, listed, 1);
    CloseHandle(w2);
    read_all(r2, buf, sizeof buf);
    CloseHandle(r2);
    check(!strcmp(buf, "목록"), "PROC_THREAD_ATTRIBUTE_HANDLE_LIST의 핸들이 넘어감");
    check(finish(p) == 0, "목록에 없는 핸들은 자식에게 없음");
    CloseHandle(ev2);
    CloseHandle(own);
}

static int child_inherit(char **argv)
{
    HANDLE wr = (HANDLE)num(argv[2]), map = (HANDLE)num(argv[3]), ev = (HANDLE)num(argv[4]),
           own = (HANDLE)num(argv[5]);
    check(!valid(own), "상속되지 않는 이벤트는 자식에게 없음");
    char *view = MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    check(view && !strcmp(view, "부모가 쓴 글"), "상속받은 파일 매핑");
    if (view) strcpy(view, "자식이 고침");
    DWORD n;
    const char msg[] = "자식이 상속받은 파이프로 씀";
    check(WriteFile(wr, msg, sizeof msg - 1, &n, NULL), "상속받은 파이프");
    CloseHandle(wr);
    check(SetEvent(ev), "상속받은 이벤트");
    return failures;
}

static int child_list(char **argv)
{
    HANDLE wr = (HANDLE)num(argv[2]), ev2 = (HANDLE)num(argv[3]);
    DWORD n;
    check(WriteFile(wr, "목록", 6, &n, NULL), "목록의 파이프");
    check(!valid(ev2), "목록에 없는 이벤트");
    return failures;
}

/* ---- named objects ---- */

static void check_named(void)
{
    char name[64];
    DWORD me = GetCurrentProcessId();
    snprintf(name, sizeof name, "xproccheck-%lu", (unsigned long)me);
    char n_ev[80], n_mx[80], n_sem[80], n_map[80];
    snprintf(n_ev, sizeof n_ev, "%s-event", name);
    snprintf(n_mx, sizeof n_mx, "Local\\%s-mutex", name);
    snprintf(n_sem, sizeof n_sem, "%s-sem", name);
    snprintf(n_map, sizeof n_map, "%s-map", name);
    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, wide(n_ev));
    HANDLE mx = CreateMutexW(NULL, TRUE, wide(n_mx));
    HANDLE sem = CreateSemaphoreW(NULL, 0, 5, wide(n_sem));
    HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 4096, wide(n_map));
    check(ev && mx && sem && map, "이름 있는 이벤트, 뮤텍스, 세마포어, 파일 매핑");
    char *view = map ? MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 0) : NULL;
    if (view) strcpy(view, "이름으로 찾음");
    char args[256];
    snprintf(args, sizeof args, "named %s", name);
    HANDLE p = spawn(args, FALSE, NULL, 0);
    check(WaitForSingleObject(ev, 20000) == WAIT_OBJECT_0, "다른 프로세스가 이름으로 연 이벤트를 켬");
    DWORD code = finish(p);
    check(code == 0, "자식이 이름으로 열고 바꿈(같은 이름의 다른 종류는 거절)");
    int s1 = WaitForSingleObject(sem, 0) == WAIT_OBJECT_0, s2 = WaitForSingleObject(sem, 0) == WAIT_OBJECT_0,
        s3 = WaitForSingleObject(sem, 0) == WAIT_TIMEOUT;
    check(s1 && s2 && s3, "다른 프로세스가 세마포어를 2 올림");
    check(view && !strcmp(view, "자식이 읽고 씀"), "이름 있는 파일 매핑을 두 프로세스가 함께 씀");
    check(WaitForSingleObject(ev, 0) == WAIT_TIMEOUT, "자동 리셋 이벤트는 한 번 깨우고 꺼짐");
    ReleaseMutex(mx);

    /* a mutex whose owner ends without releasing it is abandoned */
    snprintf(args, sizeof args, "die %s", n_mx);
    p = spawn(args, FALSE, NULL, 0);
    check(finish(p) == 0, "자식이 뮤텍스를 쥔 채 끝남");
    check(WaitForSingleObject(mx, 5000) == WAIT_ABANDONED, "주인 프로세스가 끝난 뮤텍스는 WAIT_ABANDONED");
    ReleaseMutex(mx);
    if (view) UnmapViewOfFile(view);
    CloseHandle(ev), CloseHandle(mx), CloseHandle(sem), CloseHandle(map);
    HANDLE again = OpenEventW(SYNCHRONIZE, FALSE, wide(n_ev));
    check(!again && GetLastError() == ERROR_FILE_NOT_FOUND, "마지막 핸들이 닫히면 이름도 사라짐");
}

static int child_named(char **argv)
{
    char n_ev[80], n_mx[80], n_sem[80], n_map[80];
    snprintf(n_ev, sizeof n_ev, "%s-event", argv[2]);
    snprintf(n_mx, sizeof n_mx, "Local\\%s-mutex", argv[2]);
    snprintf(n_sem, sizeof n_sem, "%s-sem", argv[2]);
    snprintf(n_map, sizeof n_map, "%s-map", argv[2]);
    HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, wide(n_map));
    char *view = map ? MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 0) : NULL;
    check(view && !strcmp(view, "이름으로 찾음"), "OpenFileMappingW");
    if (view) strcpy(view, "자식이 읽고 씀");
    HANDLE sem = OpenSemaphoreW(SYNCHRONIZE | 2, FALSE, wide(n_sem));
    check(sem && ReleaseSemaphore(sem, 2, NULL), "OpenSemaphoreW, ReleaseSemaphore");
    HANDLE mx = OpenMutexW(SYNCHRONIZE, FALSE, wide(n_mx));
    check(mx && WaitForSingleObject(mx, 0) == WAIT_TIMEOUT, "부모가 쥔 뮤텍스는 기다려야 함");
    HANDLE wrong = CreateMutexW(NULL, FALSE, wide(n_ev));
    check(!wrong && GetLastError() == ERROR_INVALID_HANDLE, "이벤트의 이름으로 뮤텍스는 만들 수 없음");
    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, wide(n_ev));
    check(ev && GetLastError() == ERROR_ALREADY_EXISTS, "같은 이름의 CreateEventW는 있는 것을 엶");
    check(SetEvent(ev), "SetEvent");
    return failures;
}

static int child_die(char **argv)
{
    HANDLE mx = OpenMutexW(SYNCHRONIZE, FALSE, wide(argv[2]));
    /* the parent released it: take it, and end without releasing it */
    check(mx && WaitForSingleObject(mx, 10000) == WAIT_OBJECT_0, "뮤텍스를 얻음");
    ExitProcess(failures);
    return 0;
}

/* ---- DuplicateHandle between processes ---- */

struct dup_area {
    volatile ULONG_PTR pushed_pipe, pushed_event;   /* the parent's, in the child */
    volatile ULONG_PTR child_pipe, child_event;     /* the child's, for the parent to take */
};

static void check_dup(void)
{
    char name[64];
    snprintf(name, sizeof name, "xproccheck-dup-%lu", (unsigned long)GetCurrentProcessId());
    char n_map[80], n_go[80], n_back[80];
    snprintf(n_map, sizeof n_map, "%s-map", name);
    snprintf(n_go, sizeof n_go, "%s-go", name);
    snprintf(n_back, sizeof n_back, "%s-back", name);
    HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 4096, wide(n_map));
    struct dup_area *a = MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    HANDLE go = CreateEventW(NULL, TRUE, FALSE, wide(n_go)), back = CreateEventW(NULL, TRUE, FALSE, wide(n_back));
    char args[128];
    snprintf(args, sizeof args, "dup %s %lu", name, (unsigned long)GetCurrentProcessId());
    HANDLE p = spawn(args, FALSE, NULL, 0);
    check(p != NULL, "자식 실행");
    HANDLE rd, wr;
    CreatePipe(&rd, &wr, NULL, 0);
    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE cw = NULL, ce = NULL;
    /* into the child, closing ours */
    BOOL ok = DuplicateHandle(GetCurrentProcess(), wr, p, &cw, 0, FALSE, DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE);
    check(ok && cw && !valid(wr), "DuplicateHandle로 파이프를 자식에게 넘기고 내 것은 닫음");
    ok = DuplicateHandle(GetCurrentProcess(), ev, p, &ce, 0, FALSE, DUPLICATE_SAME_ACCESS);
    check(ok && ce, "DuplicateHandle로 이벤트를 자식에게 넘김");
    if (a) {
        a->pushed_pipe = (ULONG_PTR)cw;
        a->pushed_event = (ULONG_PTR)ce;
    }
    SetEvent(go);
    char buf[64];
    read_all(rd, buf, sizeof buf);
    check(!strcmp(buf, "넘겨받은 파이프"), "자식이 넘겨받은 파이프로 씀");
    check(WaitForSingleObject(ev, 20000) == WAIT_OBJECT_0, "자식이 넘겨받은 이벤트를 켬");
    CloseHandle(rd);
    /* out of the child */
    check(WaitForSingleObject(back, 20000) == WAIT_OBJECT_0, "자식이 자기 핸들을 알려 옴");
    HANDLE pw = NULL, pe = NULL;
    ok = a && DuplicateHandle(p, (HANDLE)a->child_pipe, GetCurrentProcess(), &pw, 0, FALSE,
                              DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE);
    check(ok && pw, "DuplicateHandle로 자식의 파이프를 가져오며 자식 것은 닫음");
    ok = a && DuplicateHandle(p, (HANDLE)a->child_event, GetCurrentProcess(), &pe, 0, FALSE, DUPLICATE_SAME_ACCESS);
    check(ok && pe, "DuplicateHandle로 자식의 이벤트를 가져옴");
    DWORD n;
    WriteFile(pw, "가져온 파이프", 19, &n, NULL);
    CloseHandle(pw);
    SetEvent(pe);
    check(finish(p) == 0, "자식이 부모가 쓴 것을 읽고 이벤트를 봄");
    CloseHandle(pe), CloseHandle(ev), CloseHandle(go), CloseHandle(back);
    UnmapViewOfFile(a);
    CloseHandle(map);
}

static int child_dup(char **argv)
{
    char n_map[80], n_go[80], n_back[80];
    snprintf(n_map, sizeof n_map, "%s-map", argv[2]);
    snprintf(n_go, sizeof n_go, "%s-go", argv[2]);
    snprintf(n_back, sizeof n_back, "%s-back", argv[2]);
    HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, wide(n_map));
    struct dup_area *a = map ? MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 0) : NULL;
    HANDLE go = OpenEventW(SYNCHRONIZE | 2, FALSE, wide(n_go)), back = OpenEventW(SYNCHRONIZE | 2, FALSE, wide(n_back));
    check(a && go && back, "부모의 이름 있는 객체");
    if (!a || !go || !back) return failures;
    check(WaitForSingleObject(go, 20000) == WAIT_OBJECT_0, "부모를 기다림");
    HANDLE pw = (HANDLE)a->pushed_pipe, pe = (HANDLE)a->pushed_event;
    DWORD n;
    check(WriteFile(pw, "넘겨받은 파이프", 22, &n, NULL), "넘겨받은 파이프에 씀");
    CloseHandle(pw);
    check(SetEvent(pe), "넘겨받은 이벤트");
    HANDLE rd, wr;
    CreatePipe(&rd, &wr, NULL, 0);
    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    a->child_pipe = (ULONG_PTR)wr;
    a->child_event = (ULONG_PTR)ev;
    SetEvent(back);
    char buf[64];
    read_all(rd, buf, sizeof buf);      /* ends when the parent closes the end it took */
    check(!strcmp(buf, "가져온 파이프"), "부모가 가져간 파이프로 쓴 것");
    check(!valid(wr), "DUPLICATE_CLOSE_SOURCE로 자식의 핸들이 닫힘");
    check(WaitForSingleObject(ev, 20000) == WAIT_OBJECT_0, "부모가 가져간 이벤트를 켬");
    return failures;
}

/* ---- a named pipe: an overlapped server, a client in another process ---- */

static void check_pipe(void)
{
    char name[96];
    snprintf(name, sizeof name, "\\\\.\\pipe\\xproccheck.%lu", (unsigned long)GetCurrentProcessId());
    HANDLE s = CreateNamedPipeW(wide(name), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE, 4, 4096,
                                4096, 0, NULL);
    check(s != INVALID_HANDLE_VALUE, "CreateNamedPipeW(겹친 입출력)");
    HANDLE port = CreateIoCompletionPort(s, NULL, 7, 1);
    check(port != NULL, "완료 포트에 묶음");
    OVERLAPPED oc, orr;
    memset(&oc, 0, sizeof oc);
    memset(&orr, 0, sizeof orr);
    BOOL c = ConnectNamedPipe(s, &oc);
    check(!c && GetLastError() == ERROR_IO_PENDING, "클라이언트가 없으면 ConnectNamedPipe는 ERROR_IO_PENDING");
    char args[160];
    snprintf(args, sizeof args, "pipe %s", name);
    HANDLE p = spawn(args, FALSE, NULL, 0);
    DWORD n = 0;
    ULONG_PTR key = 0;
    void *ov = NULL;
    BOOL got = GetQueuedCompletionStatus(port, &n, &key, &ov, 20000);
    check(got && key == 7 && ov == &oc, "다른 프로세스의 클라이언트가 붙으면 완료 포트에 연결 완료");
    char buf[64];
    memset(buf, 0, sizeof buf);
    BOOL r = ReadFile(s, buf, sizeof buf - 1, NULL, &orr);
    if (!r && GetLastError() == ERROR_IO_PENDING) {
        got = GetQueuedCompletionStatus(port, &n, &key, &ov, 20000);
        r = got && ov == &orr;
    } else if (r) {
        /* done at once: the packet is queued too */
        got = GetQueuedCompletionStatus(port, &n, &key, &ov, 20000);
    }
    check(r && !strcmp(buf, "핑"), "클라이언트가 보낸 것을 겹친 읽기로 받음");
    OVERLAPPED ow;
    memset(&ow, 0, sizeof ow);
    BOOL w = WriteFile(s, "퐁", 3, NULL, &ow);
    if (!w && GetLastError() == ERROR_IO_PENDING) w = GetOverlappedResult(s, &ow, &n, TRUE);
    check(w, "서버가 답함");
    check(finish(p) == 0, "클라이언트(다른 프로세스)가 이름으로 열고 주고받음");
    CloseHandle(s);
    CloseHandle(port);
}

static int child_pipe(char **argv)
{
    check(WaitNamedPipeW(wide(argv[2]), 5000), "WaitNamedPipeW");
    HANDLE h = CreateFileW(wide(argv[2]), GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    check(h != INVALID_HANDLE_VALUE, "다른 프로세스의 이름 있는 파이프를 CreateFileW로 엶");
    if (h == INVALID_HANDLE_VALUE) return failures;
    DWORD n;
    check(WriteFile(h, "핑", 3, &n, NULL), "보냄");
    char buf[16];
    memset(buf, 0, sizeof buf);
    check(ReadFile(h, buf, 3, &n, NULL) && !strcmp(buf, "퐁"), "답을 받음");
    CloseHandle(h);
    return failures;
}

void start(void)
{
    int argc;
    char **argv, **envp;
    int si = 0;
    __getmainargs(&argc, &argv, &envp, 0, &si);
    WCHAR wself[1024];
    GetModuleFileNameW(NULL, wself, 1024);
    WideCharToMultiByte(CP_UTF8, 0, wself, -1, self, sizeof self, NULL, NULL);
    if (argc >= 2) {
        in_child = 1;
        if (!strcmp(argv[1], "inherit") && argc >= 6) exit(child_inherit(argv));
        if (!strcmp(argv[1], "list") && argc >= 4) exit(child_list(argv));
        if (!strcmp(argv[1], "named") && argc >= 3) exit(child_named(argv));
        if (!strcmp(argv[1], "die") && argc >= 3) exit(child_die(argv));
        if (!strcmp(argv[1], "dup") && argc >= 4) exit(child_dup(argv));
        if (!strcmp(argv[1], "pipe") && argc >= 3) exit(child_pipe(argv));
        exit(100);
    }
    printf("xproccheck: 프로세스 사이의 윈도우 객체 검사\n");
    check_inherit();
    check_named();
    check_dup();
    check_pipe();
    printf("xproccheck: %d개 통과, %d개 실패\n", checks - failures, failures);
    fflush(stdout);
    exit(failures);
}
