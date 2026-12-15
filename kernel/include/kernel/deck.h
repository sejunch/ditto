/*
 * deck.h: the kernel's deque ("덱").
 *
 * Ditto's central container is a double-ended queue: items can be pushed
 * and popped at either end in O(1).  The idea comes from the deque-based
 * CPU and DeckOS designed by 천세준, where values enter a queue from
 * the front or the back depending on how urgent they are.  The kernel uses
 * the two ends the same way, to say something about *priority* and
 * *temperature* with no extra bookkeeping:
 *
 *   - run queues (sched.c): a task that just woke up from I/O is pushed
 *     at the front (it is interactive and runs next); a task that used up
 *     its time slice goes to the back.  An idle CPU steals from the back
 *     of a busy CPU's deck, taking the task that is coldest in that CPU's
 *     cache and least urgent.
 *   - free page lists (pmm.c): a freed page is still warm in the cache, so
 *     it goes to the front and is reused first; pages that were never
 *     touched since boot are added at the back.
 *   - wait queues: ordinary waiters at the back (FIFO wake order), and
 *     "exclusive first" waiters at the front.
 *   - the record/replay event log is a deck too: recording appends at the
 *     back, and the time-travel cursor walks it in both directions.
 *
 * A deck is intrusive: the `struct deck_node` lives inside the object, so
 * pushing never allocates and can be done with interrupts off.  The deck
 * itself is a circular doubly-linked list around a sentinel, plus a count.
 * Locking is the caller's business.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_DECK_H
#define KERNEL_DECK_H

#include <kernel/types.h>

struct deck_node {
    struct deck_node *next, *prev;
};

struct deck {
    struct deck_node head;  /* sentinel: head.next = front, head.prev = back */
    size_t count;
};

#define DECK_INIT(d) { { &(d).head, &(d).head }, 0 }

static inline void deck_init(struct deck *d)
{
    d->head.next = d->head.prev = &d->head;
    d->count = 0;
}

/* A node that is in no deck points at itself. */
static inline void deck_node_init(struct deck_node *n) { n->next = n->prev = n; }
static inline bool deck_node_linked(const struct deck_node *n) { return n->next != n; }

static inline bool deck_empty(const struct deck *d) { return d->head.next == &d->head; }
static inline size_t deck_count(const struct deck *d) { return d->count; }

static inline void __deck_insert(struct deck_node *n, struct deck_node *prev, struct deck_node *next)
{
    n->prev = prev;
    n->next = next;
    prev->next = n;
    next->prev = n;
}

static inline void deck_push_front(struct deck *d, struct deck_node *n)
{
    __deck_insert(n, &d->head, d->head.next);
    d->count++;
}

static inline void deck_push_back(struct deck *d, struct deck_node *n)
{
    __deck_insert(n, d->head.prev, &d->head);
    d->count++;
}

/* Insert `n` just before `pos` (which must be in `d`, or be its head). */
static inline void deck_insert_before(struct deck *d, struct deck_node *pos, struct deck_node *n)
{
    __deck_insert(n, pos->prev, pos);
    d->count++;
}

static inline void deck_remove(struct deck *d, struct deck_node *n)
{
    n->prev->next = n->next;
    n->next->prev = n->prev;
    deck_node_init(n);
    d->count--;
}

static inline struct deck_node *deck_front(const struct deck *d)
{
    return deck_empty(d) ? NULL : d->head.next;
}

static inline struct deck_node *deck_back(const struct deck *d)
{
    return deck_empty(d) ? NULL : d->head.prev;
}

static inline struct deck_node *deck_pop_front(struct deck *d)
{
    struct deck_node *n = deck_front(d);
    if (n) deck_remove(d, n);
    return n;
}

static inline struct deck_node *deck_pop_back(struct deck *d)
{
    struct deck_node *n = deck_back(d);
    if (n) deck_remove(d, n);
    return n;
}

/* Move every node of `src` to the back of `dst`, in order. */
static inline void deck_splice_back(struct deck *dst, struct deck *src)
{
    if (deck_empty(src)) return;
    struct deck_node *first = src->head.next, *last = src->head.prev;
    first->prev = dst->head.prev;
    dst->head.prev->next = first;
    last->next = &dst->head;
    dst->head.prev = last;
    dst->count += src->count;
    deck_init(src);
}

#define deck_entry(node, type, member) container_of(node, type, member)

#define deck_entry_or_null(node, type, member) \
    ({ struct deck_node *__n = (node); __n ? deck_entry(__n, type, member) : (type *)NULL; })

/* Front-to-back iteration; safe against removing `pos`. */
#define deck_for_each(pos, tmp, d) \
    for ((pos) = (d)->head.next, (tmp) = (pos)->next; (pos) != &(d)->head; \
         (pos) = (tmp), (tmp) = (pos)->next)

/* Back-to-front iteration; safe against removing `pos`. */
#define deck_for_each_reverse(pos, tmp, d) \
    for ((pos) = (d)->head.prev, (tmp) = (pos)->prev; (pos) != &(d)->head; \
         (pos) = (tmp), (tmp) = (pos)->prev)

#endif
