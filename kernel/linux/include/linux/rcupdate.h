/*
 * linux/rcupdate.h: read-copy-update.
 *
 * Readers mark their sections with rcu_read_lock()/rcu_read_unlock() and
 * must not sleep in them (Ditto's kernel is not preemptible, so a reader
 * stays on its CPU).  A reader's outermost lock counts it into one of two
 * phases; synchronize_rcu() flips the phase and waits for the old one to
 * empty, twice, so every reader that was running when it was called has
 * left.  call_rcu() callbacks run after a grace period from a worker.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_RCUPDATE_H
#define _LKPI_LINUX_RCUPDATE_H
#include <linux/types.h>
#include <linux/compiler.h>
#include <asm/barrier.h>

void lkpi_rcu_read_lock(void);
void lkpi_rcu_read_unlock(void);
bool lkpi_rcu_read_lock_held(void);
void lkpi_synchronize_rcu(void);
void lkpi_call_rcu(struct rcu_head *head, rcu_callback_t func);
void lkpi_rcu_barrier(void);

static inline void rcu_read_lock(void) { lkpi_rcu_read_lock(); }
static inline void rcu_read_unlock(void) { lkpi_rcu_read_unlock(); }
static inline void rcu_read_lock_bh(void) { lkpi_rcu_read_lock(); }
static inline void rcu_read_unlock_bh(void) { lkpi_rcu_read_unlock(); }
static inline void rcu_read_lock_sched(void) { lkpi_rcu_read_lock(); }
static inline void rcu_read_unlock_sched(void) { lkpi_rcu_read_unlock(); }
static inline int rcu_read_lock_held(void) { return lkpi_rcu_read_lock_held(); }
static inline int rcu_read_lock_bh_held(void) { return lkpi_rcu_read_lock_held(); }
static inline int rcu_read_lock_any_held(void) { return lkpi_rcu_read_lock_held(); }
static inline void synchronize_rcu(void) { lkpi_synchronize_rcu(); }
static inline void synchronize_rcu_expedited(void) { lkpi_synchronize_rcu(); }
static inline void synchronize_net(void) { lkpi_synchronize_rcu(); }
static inline void call_rcu(struct rcu_head *head, rcu_callback_t func) { lkpi_call_rcu(head, func); }
static inline void call_rcu_hurry(struct rcu_head *head, rcu_callback_t func) { lkpi_call_rcu(head, func); }
static inline void rcu_barrier(void) { lkpi_rcu_barrier(); }
static inline void init_rcu_head(struct rcu_head *head) { (void)head; }
static inline void destroy_rcu_head(struct rcu_head *head) { (void)head; }
static inline void init_rcu_head_on_stack(struct rcu_head *head) { (void)head; }
static inline void destroy_rcu_head_on_stack(struct rcu_head *head) { (void)head; }
#define rcu_head_init(h) do { } while (0)
#define cond_synchronize_rcu(cookie) synchronize_rcu()
#define rcu_lockdep_assert(c, s) do { } while (0)
#define RCU_LOCKDEP_WARN(c, s) do { } while (0)

#define rcu_access_pointer(p)             READ_ONCE(p)
#define rcu_dereference(p)                READ_ONCE(p)
#define rcu_dereference_bh(p)             READ_ONCE(p)
#define rcu_dereference_sched(p)          READ_ONCE(p)
#define rcu_dereference_raw(p)            READ_ONCE(p)
#define rcu_dereference_check(p, c)       READ_ONCE(p)
#define rcu_dereference_bh_check(p, c)    READ_ONCE(p)
#define rcu_dereference_protected(p, c)   (p)
#define rcu_dereference_raw_check(p)      READ_ONCE(p)
#define srcu_dereference(p, sp)           READ_ONCE(p)
#define rcu_pointer_handoff(p)            (p)
#define RCU_INITIALIZER(v)                (v)
#define RCU_INIT_POINTER(p, v)            do { WRITE_ONCE(p, v); } while (0)
#define rcu_assign_pointer(p, v)          do { smp_store_release(&(p), (v)); } while (0)
#define rcu_replace_pointer(rcu_ptr, ptr, c) ({ typeof(ptr) __tmp = rcu_dereference_protected((rcu_ptr), (c)); \
        rcu_assign_pointer((rcu_ptr), (ptr)); __tmp; })
#define unrcu_pointer(p) (p)

/* kfree_rcu(ptr, field) or kfree_rcu(ptr) (any rcu_head field is then
 * not needed: the call waits for a grace period instead).  A callback
 * value below 4096 is the field's offset (Linux's encoding). */
void lkpi_kvfree_rcu_wait(void *ptr);
#define __lkpi_kfree_rcu2(ptr, rhf) lkpi_call_rcu(&(ptr)->rhf, (rcu_callback_t)(unsigned long)offsetof(typeof(*(ptr)), rhf))
#define __lkpi_kfree_rcu1(ptr) lkpi_kvfree_rcu_wait(ptr)
#define __lkpi_kfree_rcu_pick(_1, _2, name, ...) name
#define kfree_rcu(...) __lkpi_kfree_rcu_pick(__VA_ARGS__, __lkpi_kfree_rcu2, __lkpi_kfree_rcu1)(__VA_ARGS__)
#define kvfree_rcu(...) kfree_rcu(__VA_ARGS__)
#define kfree_rcu_mightsleep(ptr) lkpi_kvfree_rcu_wait(ptr)
#define kvfree_rcu_mightsleep(ptr) lkpi_kvfree_rcu_wait(ptr)
#endif
