/* linux/uidgid.h: kuid_t and kgid_t (one user namespace, the initial).
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_UIDGID_H
#define _LKPI_LINUX_UIDGID_H
#include <linux/types.h>
typedef struct { uid_t val; } kuid_t;
typedef struct { gid_t val; } kgid_t;
#define KUIDT_INIT(v) ((kuid_t){ v })
#define KGIDT_INIT(v) ((kgid_t){ v })
#define GLOBAL_ROOT_UID KUIDT_INIT(0)
#define GLOBAL_ROOT_GID KGIDT_INIT(0)
static inline uid_t __kuid_val(kuid_t u) { return u.val; }
static inline gid_t __kgid_val(kgid_t g) { return g.val; }
static inline bool uid_eq(kuid_t a, kuid_t b) { return a.val == b.val; }
static inline bool gid_eq(kgid_t a, kgid_t b) { return a.val == b.val; }
static inline uid_t from_kuid(void *ns, kuid_t u) { (void)ns; return u.val; }
static inline gid_t from_kgid(void *ns, kgid_t g) { (void)ns; return g.val; }
#endif
