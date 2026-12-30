/*
 * linux/types.h: Linux's integer and kernel types.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_TYPES_H
#define _LKPI_LINUX_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <linux/compiler.h>

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t   s8;
typedef int16_t  s16;
typedef int32_t  s32;
typedef int64_t  s64;
typedef uint8_t  __u8;
typedef uint16_t __u16;
typedef uint32_t __u32;
typedef unsigned long long __u64;
typedef int8_t   __s8;
typedef int16_t  __s16;
typedef int32_t  __s32;
typedef long long __s64;

typedef u16 __le16;
typedef u16 __be16;
typedef u32 __le32;
typedef u32 __be32;
typedef u64 __le64;
typedef u64 __be64;
typedef u16 __sum16;
typedef u32 __wsum;

typedef unsigned char  u_char;
typedef unsigned short u_short;
typedef unsigned int   u_int;
typedef unsigned long  u_long;
typedef unsigned char  unchar;
typedef unsigned short ushort;
typedef unsigned int   uint;
typedef unsigned long  ulong;

typedef long           ssize_t;
typedef long long      loff_t;
typedef long           off_t;
typedef int            pid_t;
typedef unsigned int   uid_t;
typedef unsigned int   gid_t;
typedef unsigned short umode_t;
typedef unsigned int   mode_t;
typedef u32            dev_t;
typedef unsigned long  ino_t;
typedef long           time_t;
typedef long           clock_t;
typedef int            clockid_t;
typedef unsigned int   fmode_t;
typedef unsigned int   gfp_t;
typedef unsigned int   slab_flags_t;
typedef u64            phys_addr_t;
typedef u64            dma_addr_t;
typedef u64            resource_size_t;
typedef u64            sector_t;
typedef u64            blkcnt_t;
typedef unsigned long  irq_hw_number_t;
typedef unsigned long  pgoff_t;
typedef unsigned int   __poll_t;
typedef s64            ktime_t;

typedef struct { int counter; } atomic_t;
typedef struct { s64 counter; } atomic64_t;
typedef atomic64_t atomic_long_t;

struct list_head { struct list_head *next, *prev; };
struct hlist_head { struct hlist_node *first; };
struct hlist_node { struct hlist_node *next, **pprev; };

struct callback_head {
    struct callback_head *next;
    void (*func)(struct callback_head *head);
};
#define rcu_head callback_head
typedef void (*rcu_callback_t)(struct rcu_head *head);

#define DECLARE_BITMAP(name, bits) unsigned long name[((bits) + 63) / 64]

#endif
