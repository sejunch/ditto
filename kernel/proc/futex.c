/*
 * futex.c: fast user-space locking.
 *
 * A futex is a 32-bit word in user memory.  User code does the fast path
 * with atomic instructions and calls the kernel only to sleep (FUTEX_WAIT:
 * "sleep if the word still holds this value") or to wake sleepers.  musl's
 * mutexes, condition variables, semaphores, pthread_join and pthread_once
 * are all built on it.
 *
 * Sleepers hang in one of 256 hash buckets, chosen by the futex's key:
 *
 *   private (FUTEX_PRIVATE_FLAG or a private mapping)  (mm, address)
 *   shared  (a MAP_SHARED mapping, between processes) (physical address)
 *
 * The value check and the queueing happen under the bucket lock, and a
 * waker takes the same lock, so a wake-up can never fall between them.
 * The bucket lock is a mutex: reading the user word may fault a page in.
 *
 * Supported: WAIT, WAKE, REQUEUE, CMP_REQUEUE, WAKE_OP, WAIT_BITSET,
 * WAKE_BITSET, FUTEX_CLOCK_REALTIME, and robust lists at thread exit.
 * Priority-inheritance futexes answer ENOSYS (musl uses them only for
 * PTHREAD_PRIO_INHERIT mutexes).
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/rr.h>
#include <kernel/errno.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/signal.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <kernel/uaccess.h>
#include <kernel/vm.h>
#include <kernel/wait.h>
#include <arch/cpu.h>
#include <lib/string.h>

#define FUTEX_WAIT            0
#define FUTEX_WAKE            1
#define FUTEX_FD              2
#define FUTEX_REQUEUE         3
#define FUTEX_CMP_REQUEUE     4
#define FUTEX_WAKE_OP         5
#define FUTEX_LOCK_PI         6
#define FUTEX_UNLOCK_PI       7
#define FUTEX_TRYLOCK_PI      8
#define FUTEX_WAIT_BITSET     9
#define FUTEX_WAKE_BITSET     10
#define FUTEX_PRIVATE_FLAG    128
#define FUTEX_CLOCK_REALTIME  256
#define FUTEX_CMD_MASK        (~(FUTEX_PRIVATE_FLAG | FUTEX_CLOCK_REALTIME))
#define FUTEX_BITSET_ANY      0xFFFFFFFFu

struct futex_key {
    uintptr_t space;        /* the mm for private futexes, 0 for shared */
    uint64_t addr;          /* user address, or physical address if shared */
};

struct bucket {
    struct mutex lock;
    struct deck waiters;    /* struct futex_q, in arrival order */
};

struct futex_q {
    struct deck_node node;
    struct futex_key key;
    struct task *task;
    uint32_t bitset;
    struct bucket *b;       /* may change under requeue; read with the lock */
    int woken;
};

#define NBUCKETS 256
static struct bucket buckets[NBUCKETS];

void futex_init(void)
{
    for (int i = 0; i < NBUCKETS; i++) {
        mutex_init(&buckets[i].lock);
        deck_init(&buckets[i].waiters);
    }
}

static struct bucket *bucket_of(const struct futex_key *k)
{
    uint64_t h = k->addr ^ (k->space * 0x9E3779B97F4A7C15ULL);
    h ^= h >> 29;
    h *= 0xBF58476D1CE4E5B9ULL;
    h ^= h >> 32;
    return &buckets[h % NBUCKETS];
}

static bool key_eq(const struct futex_key *a, const struct futex_key *b)
{
    return a->space == b->space && a->addr == b->addr;
}

static int get_key(uint64_t uaddr, bool private_, struct futex_key *k)
{
    if (uaddr & 3) return -EINVAL;
    if (!access_ok(uaddr, 4)) return -EFAULT;
    struct mm *mm = current->mm;
    if (!mm) return -EFAULT;
    if (!private_) {
        bool shared;
        struct page *pg = mm_get_user_page(mm, uaddr, false, &shared);
        if (IS_ERR(pg)) return (int)PTR_ERR(pg);
        if (shared) {
            k->space = 0;
            k->addr = page_to_phys(pg) + (uaddr & (PAGE_SIZE - 1));
            page_put(pg);
            return 0;
        }
        page_put(pg);
    }
    k->space = (uintptr_t)mm;
    k->addr = uaddr;
    return 0;
}

/* Lock the bucket a queued futex_q is in now (requeue may move it). */
static struct bucket *lock_q(struct futex_q *q)
{
    for (;;) {
        struct bucket *b = __atomic_load_n(&q->b, __ATOMIC_ACQUIRE);
        mutex_lock(&b->lock);
        if (__atomic_load_n(&q->b, __ATOMIC_ACQUIRE) == b) return b;
        mutex_unlock(&b->lock);
    }
}

static void wake_q(struct bucket *b, struct futex_q *q)
{
    deck_remove(&b->waiters, &q->node);
    __atomic_store_n(&q->woken, 1, __ATOMIC_SEQ_CST);
    wake_up_task(q->task);
}

/* ---- wait ---- */

static int futex_wait(uint64_t uaddr, bool private_, uint32_t val, uint64_t deadline_ns,
                      bool realtime, uint32_t bitset)
{
    if (!bitset) return -EINVAL;
    struct futex_q q;
    memset(&q, 0, sizeof q);
    int r = get_key(uaddr, private_, &q.key);
    if (r) return r;
    q.task = current;
    q.bitset = bitset;
    q.b = bucket_of(&q.key);
    deck_node_init(&q.node);

    mutex_lock(&q.b->lock);
    uint32_t cur;
    if (copy_from_user(&cur, (void *)uaddr, 4)) { mutex_unlock(&q.b->lock); return -EFAULT; }
    if (cur != val) { mutex_unlock(&q.b->lock); return -EAGAIN; }
    deck_push_back(&q.b->waiters, &q.node);
    mutex_unlock(&q.b->lock);

    /* A CLOCK_REALTIME deadline is converted once; a clock step while we
     * sleep is not followed (Linux follows it; this is rarely relied on). */
    if (realtime && deadline_ns != UINT64_MAX) {
        int64_t mono_now = (int64_t)clock_monotonic_ns();
        int64_t real_now = clock_boot_epoch() * (int64_t)NSEC_PER_SEC + mono_now;
        int64_t left = (int64_t)deadline_ns - real_now;
        deadline_ns = left <= 0 ? 0 : (uint64_t)(mono_now + left);
    }

    int result = 0;
    for (;;) {
        if (__atomic_load_n(&q.woken, __ATOMIC_SEQ_CST)) break;
        if (signal_pending(current)) {
            result = deadline_ns == UINT64_MAX ? -ERESTARTSYS : -EINTR;
            break;
        }
        uint64_t now = clock_monotonic_ns();
        if (deadline_ns != UINT64_MAX && now >= deadline_ns) { result = -ETIMEDOUT; break; }
        cli();
        current->state = TASK_SLEEPING;
        if (!__atomic_load_n(&q.woken, __ATOMIC_SEQ_CST) && !signal_pending(current)) {
            if (deadline_ns == UINT64_MAX) schedule();
            else schedule_timeout((deadline_ns - now) / (NSEC_PER_SEC / HZ) + 1);
        }
        current->state = TASK_RUNNING;
        sti();
    }

    struct bucket *b = lock_q(&q);
    if (deck_node_linked(&q.node)) deck_remove(&b->waiters, &q.node);
    mutex_unlock(&b->lock);
    /* Woken counts even if a signal or the timeout came at the same time:
     * otherwise the wake-up would be lost for the other waiters. */
    if (__atomic_load_n(&q.woken, __ATOMIC_SEQ_CST)) return 0;
    return result;
}

/* ---- wake ---- */

static int wake_key(const struct futex_key *k, int nr, uint32_t bitset)
{
    struct bucket *b = bucket_of(k);
    int n = 0;
    mutex_lock(&b->lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &b->waiters) {
        if (n >= nr) break;
        struct futex_q *q = deck_entry(pos, struct futex_q, node);
        if (!key_eq(&q->key, k) || !(q->bitset & bitset)) continue;
        wake_q(b, q);
        n++;
    }
    mutex_unlock(&b->lock);
    return n;
}

static int futex_wake_addr(uint64_t uaddr, bool private_, int nr, uint32_t bitset)
{
    if (!bitset) return -EINVAL;
    struct futex_key k;
    int r = get_key(uaddr, private_, &k);
    if (r) return r;
    return wake_key(&k, nr, bitset);
}

/* Used by thread exit for CLONE_CHILD_CLEARTID (pthread_join). */
void futex_wake(uint64_t uaddr, int nr)
{
    futex_wake_addr(uaddr, false, nr, FUTEX_BITSET_ANY);
}

/* ---- requeue ---- */

static void lock_two(struct bucket *a, struct bucket *b)
{
    if (a == b) { mutex_lock(&a->lock); return; }
    if (a > b) { struct bucket *t = a; a = b; b = t; }
    mutex_lock(&a->lock);
    mutex_lock(&b->lock);
}

static void unlock_two(struct bucket *a, struct bucket *b)
{
    mutex_unlock(&a->lock);
    if (a != b) mutex_unlock(&b->lock);
}

static int futex_requeue(uint64_t uaddr, uint64_t uaddr2, bool private_, int nr_wake,
                         int nr_requeue, bool cmp, uint32_t val3)
{
    if (nr_wake < 0 || nr_requeue < 0) return -EINVAL;
    struct futex_key k1, k2;
    int r = get_key(uaddr, private_, &k1);
    if (!r) r = get_key(uaddr2, private_, &k2);
    if (r) return r;
    struct bucket *b1 = bucket_of(&k1), *b2 = bucket_of(&k2);
    lock_two(b1, b2);
    if (cmp) {
        uint32_t cur;
        if (copy_from_user(&cur, (void *)uaddr, 4)) { unlock_two(b1, b2); return -EFAULT; }
        if (cur != val3) { unlock_two(b1, b2); return -EAGAIN; }
    }
    int woken = 0, moved = 0;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &b1->waiters) {
        struct futex_q *q = deck_entry(pos, struct futex_q, node);
        if (!key_eq(&q->key, &k1)) continue;
        if (woken < nr_wake) {
            wake_q(b1, q);
            woken++;
        } else if (moved < nr_requeue) {
            deck_remove(&b1->waiters, &q->node);
            q->key = k2;
            deck_push_back(&b2->waiters, &q->node);
            __atomic_store_n(&q->b, b2, __ATOMIC_RELEASE);
            moved++;
        } else {
            break;
        }
    }
    unlock_two(b1, b2);
    return woken + moved;
}

/* ---- wake_op ---- */

static int sign12(uint32_t v) { return (int)(v << 20) >> 20; }

static int futex_wake_op(uint64_t uaddr, uint64_t uaddr2, bool private_, int nr1, int nr2,
                         uint32_t val3)
{
    int op = (val3 >> 28) & 0xF, cmp = (val3 >> 24) & 0xF;
    int oparg = sign12((val3 >> 12) & 0xFFF), cmparg = sign12(val3 & 0xFFF);
    if (op & 8) {
        if (oparg < 0 || oparg > 31) return -EINVAL;
        oparg = 1 << oparg;
        op &= 7;
    }
    if (uaddr2 & 3) return -EINVAL;
    struct futex_key k1, k2;
    int r = get_key(uaddr, private_, &k1);
    if (!r) r = get_key(uaddr2, private_, &k2);
    if (r) return r;

    /* The update of *uaddr2 is atomic: do it on the page itself. */
    struct page *pg = mm_get_user_page(current->mm, uaddr2, true, NULL);
    if (IS_ERR(pg)) return (int)PTR_ERR(pg);
    uint32_t *w = (uint32_t *)((char *)page_address(pg) + (uaddr2 & (PAGE_SIZE - 1)));
    uint32_t old = __atomic_load_n(w, __ATOMIC_RELAXED), nw;
    do {
        switch (op) {
        case 0: nw = (uint32_t)oparg; break;            /* SET */
        case 1: nw = old + (uint32_t)oparg; break;      /* ADD */
        case 2: nw = old | (uint32_t)oparg; break;      /* OR */
        case 3: nw = old & ~(uint32_t)oparg; break;     /* ANDN */
        case 4: nw = old ^ (uint32_t)oparg; break;      /* XOR */
        default: page_put(pg); return -ENOSYS;
        }
    } while (!__atomic_compare_exchange_n(w, &old, nw, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED));
    page_put(pg);
    if (current->rr) rr_note_copy_to_user((void *)uaddr2, &nw, sizeof nw);

    int n = wake_key(&k1, nr1, FUTEX_BITSET_ANY);
    bool hit;
    int o = (int)old;
    switch (cmp) {
    case 0: hit = o == cmparg; break;
    case 1: hit = o != cmparg; break;
    case 2: hit = o < cmparg; break;
    case 3: hit = o <= cmparg; break;
    case 4: hit = o > cmparg; break;
    case 5: hit = o >= cmparg; break;
    default: return -ENOSYS;
    }
    if (hit) n += wake_key(&k2, nr2, FUTEX_BITSET_ANY);
    return n;
}

/* ---- the system call ---- */

int64_t sys_futex(uint64_t uaddr, int op, uint32_t val, const struct timespec_k *uts,
                  uint64_t uaddr2, uint32_t val3)
{
    int cmd = op & FUTEX_CMD_MASK;
    bool private_ = op & FUTEX_PRIVATE_FLAG;
    bool realtime = op & FUTEX_CLOCK_REALTIME;
    if (realtime && cmd != FUTEX_WAIT_BITSET && cmd != FUTEX_WAIT) return -ENOSYS;

    switch (cmd) {
    case FUTEX_WAIT:
    case FUTEX_WAIT_BITSET: {
        uint64_t deadline = UINT64_MAX;
        if (uts) {
            struct timespec_k ts;
            if (copy_from_user(&ts, uts, sizeof ts)) return -EFAULT;
            if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= (int64_t)NSEC_PER_SEC) return -EINVAL;
            uint64_t ns = (uint64_t)ts.sec * NSEC_PER_SEC + (uint64_t)ts.nsec;
            if (cmd == FUTEX_WAIT) {
                /* Relative, always on the monotonic clock. */
                deadline = clock_monotonic_ns() + ns;
                realtime = false;
            } else {
                deadline = ns;          /* absolute */
            }
        }
        return futex_wait(uaddr, private_, val, deadline, realtime,
                          cmd == FUTEX_WAIT ? FUTEX_BITSET_ANY : val3);
    }
    case FUTEX_WAKE:
        return futex_wake_addr(uaddr, private_, (int)val, FUTEX_BITSET_ANY);
    case FUTEX_WAKE_BITSET:
        return futex_wake_addr(uaddr, private_, (int)val, val3);
    case FUTEX_REQUEUE:
        return futex_requeue(uaddr, uaddr2, private_, (int)val, (int)(uintptr_t)uts, false, 0);
    case FUTEX_CMP_REQUEUE:
        return futex_requeue(uaddr, uaddr2, private_, (int)val, (int)(uintptr_t)uts, true, val3);
    case FUTEX_WAKE_OP:
        return futex_wake_op(uaddr, uaddr2, private_, (int)val, (int)(uintptr_t)uts, val3);
    case FUTEX_LOCK_PI:
    case FUTEX_UNLOCK_PI:
    case FUTEX_TRYLOCK_PI:
    default:
        return -ENOSYS;
    }
}

/* ---- robust lists ---- */

/*
 * A thread that dies holding a robust mutex must not leave it locked
 * forever.  User space keeps a list of the robust mutexes it holds; at
 * exit we mark each one owned by this thread FUTEX_OWNER_DIED and wake a
 * waiter, who then gets EOWNERDEAD from pthread_mutex_lock.
 */
#define FUTEX_WAITERS     0x80000000u
#define FUTEX_OWNER_DIED  0x40000000u
#define FUTEX_TID_MASK    0x3FFFFFFFu
#define ROBUST_LIST_LIMIT 2048

struct robust_list_head_k {
    uint64_t next;          /* struct robust_list *, list ends at the head */
    int64_t futex_offset;   /* from a list entry to its futex word */
    uint64_t list_op_pending;
};

static void handle_dead_owner(uint64_t uaddr, int tid)
{
    if (uaddr & 3) return;
    struct page *pg = mm_get_user_page(current->mm, uaddr, true, NULL);
    if (IS_ERR(pg)) return;
    uint32_t *w = (uint32_t *)((char *)page_address(pg) + (uaddr & (PAGE_SIZE - 1)));
    uint32_t old = __atomic_load_n(w, __ATOMIC_RELAXED), nw;
    bool waiters = false;
    do {
        if ((old & FUTEX_TID_MASK) != (uint32_t)tid) { page_put(pg); return; }
        waiters = old & FUTEX_WAITERS;
        nw = (old & FUTEX_WAITERS) | FUTEX_OWNER_DIED;
    } while (!__atomic_compare_exchange_n(w, &old, nw, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED));
    page_put(pg);
    if (waiters) futex_wake_addr(uaddr, false, 1, FUTEX_BITSET_ANY);
}

void futex_exit_robust_list(struct task *t)
{
    if (!t->robust_list || !t->mm) return;
    struct robust_list_head_k head;
    if (copy_from_user(&head, (void *)t->robust_list, sizeof head)) return;
    uint64_t entry = head.next;
    int n = 0;
    /* Bit 0 of a list pointer marks a PI futex; we do not have those. */
    while (entry != t->robust_list && n++ < ROBUST_LIST_LIMIT) {
        uint64_t next;
        if (copy_from_user(&next, (void *)(entry & ~1ULL), sizeof next)) break;
        if ((entry & ~1ULL) != head.list_op_pending)
            handle_dead_owner((entry & ~1ULL) + (uint64_t)head.futex_offset, t->tid);
        entry = next;
    }
    if (head.list_op_pending)
        handle_dead_owner((head.list_op_pending & ~1ULL) + (uint64_t)head.futex_offset, t->tid);
    t->robust_list = 0;
}
