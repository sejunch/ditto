/*
 * rbtree.c: red-black tree rebalancing for linux/rbtree.h (the textbook
 * algorithms: CLRS chapter 13), with Linux's node layout: parent pointer
 * and colour in one word, bit 0 set for black.  A missing child counts as
 * black.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/rbtree.h>

#define RED   0UL
#define BLACK 1UL

static inline unsigned long color(const struct rb_node *n) { return n->__rb_parent_color & 1; }
static inline bool is_red(const struct rb_node *n) { return n && !color(n); }
static inline bool is_black(const struct rb_node *n) { return !n || color(n); }
static inline void set_color(struct rb_node *n, unsigned long c) { n->__rb_parent_color = (n->__rb_parent_color & ~1UL) | c; }
static inline void set_parent(struct rb_node *n, struct rb_node *p)
{
    n->__rb_parent_color = (unsigned long)p | color(n);
}

/* Put new where old was under parent (or at the root). */
static void change_child(struct rb_node *old, struct rb_node *new, struct rb_node *parent, struct rb_root *root)
{
    if (!parent) WRITE_ONCE(root->rb_node, new);
    else if (parent->rb_left == old) WRITE_ONCE(parent->rb_left, new);
    else WRITE_ONCE(parent->rb_right, new);
}

static void rotate_left(struct rb_node *x, struct rb_root *root)
{
    struct rb_node *y = x->rb_right, *p = rb_parent(x);
    x->rb_right = y->rb_left;
    if (y->rb_left) set_parent(y->rb_left, x);
    set_parent(y, p);
    change_child(x, y, p, root);
    y->rb_left = x;
    set_parent(x, y);
}

static void rotate_right(struct rb_node *x, struct rb_root *root)
{
    struct rb_node *y = x->rb_left, *p = rb_parent(x);
    x->rb_left = y->rb_right;
    if (y->rb_right) set_parent(y->rb_right, x);
    set_parent(y, p);
    change_child(x, y, p, root);
    y->rb_right = x;
    set_parent(x, y);
}

void lkpi_rb_insert_color(struct rb_node *node, struct rb_root *root)
{
    struct rb_node *p, *g, *u;
    while ((p = rb_parent(node)) && is_red(p)) {
        g = rb_parent(p);           /* a red node is never the root */
        if (p == g->rb_left) {
            u = g->rb_right;
            if (is_red(u)) {
                set_color(p, BLACK);
                set_color(u, BLACK);
                set_color(g, RED);
                node = g;
                continue;
            }
            if (node == p->rb_right) {
                rotate_left(p, root);
                node = p;
                p = rb_parent(node);
            }
            set_color(p, BLACK);
            set_color(g, RED);
            rotate_right(g, root);
        } else {
            u = g->rb_left;
            if (is_red(u)) {
                set_color(p, BLACK);
                set_color(u, BLACK);
                set_color(g, RED);
                node = g;
                continue;
            }
            if (node == p->rb_left) {
                rotate_right(p, root);
                node = p;
                p = rb_parent(node);
            }
            set_color(p, BLACK);
            set_color(g, RED);
            rotate_left(g, root);
        }
    }
    set_color(root->rb_node, BLACK);
}

/* x (maybe NULL) under parent is one black short. */
static void erase_fixup(struct rb_node *x, struct rb_node *parent, struct rb_root *root)
{
    struct rb_node *w;
    while (x != root->rb_node && is_black(x)) {
        if (x == parent->rb_left) {
            w = parent->rb_right;
            if (is_red(w)) {
                set_color(w, BLACK);
                set_color(parent, RED);
                rotate_left(parent, root);
                w = parent->rb_right;
            }
            if (is_black(w->rb_left) && is_black(w->rb_right)) {
                set_color(w, RED);
                x = parent;
                parent = rb_parent(x);
            } else {
                if (is_black(w->rb_right)) {
                    set_color(w->rb_left, BLACK);
                    set_color(w, RED);
                    rotate_right(w, root);
                    w = parent->rb_right;
                }
                set_color(w, color(parent));
                set_color(parent, BLACK);
                set_color(w->rb_right, BLACK);
                rotate_left(parent, root);
                x = root->rb_node;
                break;
            }
        } else {
            w = parent->rb_left;
            if (is_red(w)) {
                set_color(w, BLACK);
                set_color(parent, RED);
                rotate_right(parent, root);
                w = parent->rb_left;
            }
            if (is_black(w->rb_right) && is_black(w->rb_left)) {
                set_color(w, RED);
                x = parent;
                parent = rb_parent(x);
            } else {
                if (is_black(w->rb_left)) {
                    set_color(w->rb_right, BLACK);
                    set_color(w, RED);
                    rotate_left(w, root);
                    w = parent->rb_left;
                }
                set_color(w, color(parent));
                set_color(parent, BLACK);
                set_color(w->rb_left, BLACK);
                rotate_right(parent, root);
                x = root->rb_node;
                break;
            }
        }
    }
    if (x) set_color(x, BLACK);
}

void lkpi_rb_erase(struct rb_node *node, struct rb_root *root)
{
    struct rb_node *child, *parent;
    unsigned long col;
    if (!node->rb_left || !node->rb_right) {
        child = node->rb_left ? node->rb_left : node->rb_right;
        parent = rb_parent(node);
        col = color(node);
        if (child) set_parent(child, parent);
        change_child(node, child, parent, root);
    } else {
        /* Two children: the successor takes node's place and colour. */
        struct rb_node *old = node, *succ = node->rb_right;
        while (succ->rb_left) succ = succ->rb_left;
        change_child(old, succ, rb_parent(old), root);
        child = succ->rb_right;
        parent = rb_parent(succ);
        col = color(succ);
        if (parent == old) {
            parent = succ;
        } else {
            if (child) set_parent(child, parent);
            parent->rb_left = child;
            succ->rb_right = old->rb_right;
            set_parent(old->rb_right, succ);
        }
        succ->__rb_parent_color = old->__rb_parent_color;
        succ->rb_left = old->rb_left;
        set_parent(old->rb_left, succ);
    }
    if (col == BLACK) erase_fixup(child, parent, root);
}

struct rb_node *lkpi_rb_first(const struct rb_root *root)
{
    struct rb_node *n = root->rb_node;
    if (!n) return NULL;
    while (n->rb_left) n = n->rb_left;
    return n;
}

struct rb_node *lkpi_rb_last(const struct rb_root *root)
{
    struct rb_node *n = root->rb_node;
    if (!n) return NULL;
    while (n->rb_right) n = n->rb_right;
    return n;
}

struct rb_node *lkpi_rb_next(const struct rb_node *node)
{
    struct rb_node *p;
    if (RB_EMPTY_NODE(node)) return NULL;
    if (node->rb_right) {
        node = node->rb_right;
        while (node->rb_left) node = node->rb_left;
        return (struct rb_node *)node;
    }
    while ((p = rb_parent(node)) && node == p->rb_right) node = p;
    return p;
}

struct rb_node *lkpi_rb_prev(const struct rb_node *node)
{
    struct rb_node *p;
    if (RB_EMPTY_NODE(node)) return NULL;
    if (node->rb_left) {
        node = node->rb_left;
        while (node->rb_right) node = node->rb_right;
        return (struct rb_node *)node;
    }
    while ((p = rb_parent(node)) && node == p->rb_left) node = p;
    return p;
}

void lkpi_rb_replace_node(struct rb_node *victim, struct rb_node *new, struct rb_root *root)
{
    struct rb_node *parent = rb_parent(victim);
    *new = *victim;
    if (victim->rb_left) set_parent(victim->rb_left, new);
    if (victim->rb_right) set_parent(victim->rb_right, new);
    change_child(victim, new, parent, root);
}

static struct rb_node *left_deepest(const struct rb_node *node)
{
    for (;;) {
        if (node->rb_left) node = node->rb_left;
        else if (node->rb_right) node = node->rb_right;
        else return (struct rb_node *)node;
    }
}

struct rb_node *lkpi_rb_first_postorder(const struct rb_root *root)
{
    return root->rb_node ? left_deepest(root->rb_node) : NULL;
}

/* Children before their parent, so each node may be freed as it is passed. */
struct rb_node *lkpi_rb_next_postorder(const struct rb_node *node)
{
    if (!node) return NULL;
    struct rb_node *parent = rb_parent(node);
    if (parent && node == parent->rb_left && parent->rb_right) return left_deepest(parent->rb_right);
    return parent;
}
