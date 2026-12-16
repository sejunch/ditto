/* SPDX-License-Identifier: MIT */
#ifndef DITTO_SDK_DIRECT_H
#define DITTO_SDK_DIRECT_H
int _mkdir(const char *), _rmdir(const char *), _chdir(const char *);
char *_getcwd(char *, int);
#define mkdir _mkdir
#endif
