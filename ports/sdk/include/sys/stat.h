/* stat as msvcrt.dll has it on x64 (_stat64i32).  SPDX-License-Identifier: MIT */
#ifndef DITTO_SDK_SYS_STAT_H
#define DITTO_SDK_SYS_STAT_H
#include <sys/types.h>
struct _stat64i32 {
    _dev_t st_dev; unsigned short st_ino, st_mode; short st_nlink, st_uid, st_gid; _dev_t st_rdev;
    _off_t st_size; time_t st_atime, st_mtime, st_ctime;
};
#define stat _stat64i32
int _stat64i32(const char *, struct _stat64i32 *);
#define _S_IFMT 0xF000
#define _S_IFDIR 0x4000
#define _S_IFREG 0x8000
#define S_IFMT _S_IFMT
#define S_IFDIR _S_IFDIR
#define S_IFREG _S_IFREG
#endif
