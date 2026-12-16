/* SPDX-License-Identifier: MIT */
#ifndef DITTO_SDK_ERRNO_H
#define DITTO_SDK_ERRNO_H
int *_errno(void);
#define errno (*_errno())
#define ENOENT 2
#define EINTR 4
#define EBADF 9
#define EAGAIN 11
#define EACCES 13
#define EEXIST 17
#define EINVAL 22
#endif
