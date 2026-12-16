/*
 * handle.h: what a Windows handle stands for.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef W64_HANDLE_H
#define W64_HANDLE_H

#include "w64.h"

#define HF_APPEND       1   /* FILE_APPEND_DATA without FILE_WRITE_DATA */
#define HF_OVERLAPPED   2   /* opened with FILE_FLAG_OVERLAPPED */
#define HF_DELETE       4   /* FILE_FLAG_DELETE_ON_CLOSE, or marked for deletion */
#define HF_DIR          8   /* a directory opened with FILE_FLAG_BACKUP_SEMANTICS */

/* Objects behind handles start with this, so duplicated handles share them. */
struct wobj {
    int refs;
    void (*destroy)(struct wobj *);
};

struct handle {
    enum h_kind kind;
    void *obj;
    int fd;
    int refs;
    int flags;
};

void h_set_std(int which, HANDLE h);

#endif
