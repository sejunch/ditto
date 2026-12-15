/*
 * deck.h: the user-space deque ("덱"), the same structure the kernel uses
 * (kernel/include/kernel/deck.h explains the idea, which comes from the
 * deque-based CPU and DeckOS designed by 천세준).  Ditto's own programs
 * use the two ends the same way: the shell's history is a deck where new
 * lines go to the front and old ones fall off the back, and its job list
 * keeps the current job at the front.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_DECK_H
#define DITTO_DECK_H

#include <stdbool.h>
#include <stddef.h>

#ifndef container_of
#define container_of(p, type, member) ((type *)((char *)(p) - offsetof(type, member)))
#endif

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
