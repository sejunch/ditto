/* signal.h for programs built against msvcrt.dll.  SPDX-License-Identifier: MIT */
#ifndef DITTO_SDK_SIGNAL_H
#define DITTO_SDK_SIGNAL_H
typedef int sig_atomic_t;
typedef void (*__p_sig_fn_t)(int);
#define SIGINT 2
#define SIGILL 4
#define SIGFPE 8
#define SIGSEGV 11
#define SIGTERM 15
#define SIGABRT 22
#define SIG_DFL ((__p_sig_fn_t)0)
#define SIG_IGN ((__p_sig_fn_t)1)
#define SIG_ERR ((__p_sig_fn_t)-1)
__p_sig_fn_t signal(int, __p_sig_fn_t);
int raise(int);
#endif
