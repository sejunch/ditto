/*
 * linux/rbtree.h: red-black trees.  As in Linux the caller walks the tree
 * to find the place, links the node there (rb_link_node) and calls
 * rb_insert_color() to rebalance; rb_erase() takes a node out.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_RBTREE_H
#define _LKPI_LINUX_RBTREE_H
#include <linux/kernel.h>
#include <linux/rbtree_types.h>
#include <linux/rcupdate.h>

#define rb_parent(r) ((struct rb_node *)((r)->__rb_parent_color & ~3UL))
#define rb_entry(ptr, type, member) container_of(ptr, type, member)
#define rb_entry_safe(ptr, type, member) ({ typeof(ptr) ____ptr = (ptr); ____ptr ? rb_entry(____ptr, type, member) : NULL; })
#define RB_EMPTY_ROOT(root) (READ_ONCE((root)->rb_node) == NULL)
#define RB_EMPTY_NODE(node) ((node)->__rb_parent_color == (unsigned long)(node))
#define RB_CLEAR_NODE(node) ((node)->__rb_parent_color = (unsigned long)(node))

void lkpi_rb_insert_color(struct rb_node *node, struct rb_root *root);
void lkpi_rb_erase(struct rb_node *node, struct rb_root *root);
struct rb_node *lkpi_rb_next(const struct rb_node *node);
struct rb_node *lkpi_rb_prev(const struct rb_node *node);
struct rb_node *lkpi_rb_first(const struct rb_root *root);
struct rb_node *lkpi_rb_last(const struct rb_root *root);
void lkpi_rb_replace_node(struct rb_node *victim, struct rb_node *new, struct rb_root *root);
struct rb_node *lkpi_rb_first_postorder(const struct rb_root *root);
struct rb_node *lkpi_rb_next_postorder(const struct rb_node *node);

static inline void rb_link_node(struct rb_node *node, struct rb_node *parent, struct rb_node **rb_link)
{
    node->__rb_parent_color = (unsigned long)parent;    /* red */
    node->rb_left = node->rb_right = NULL;
    *rb_link = node;
}
static inline void rb_link_node_rcu(struct rb_node *node, struct rb_node *parent, struct rb_node **rb_link)
{
    node->__rb_parent_color = (unsigned long)parent;
    node->rb_left = node->rb_right = NULL;
    rcu_assign_pointer(*rb_link, node);
}
static inline void rb_insert_color(struct rb_node *node, struct rb_root *root) { lkpi_rb_insert_color(node, root); }
static inline void rb_erase(struct rb_node *node, struct rb_root *root) { lkpi_rb_erase(node, root); }
static inline struct rb_node *rb_next(const struct rb_node *node) { return lkpi_rb_next(node); }
static inline struct rb_node *rb_prev(const struct rb_node *node) { return lkpi_rb_prev(node); }
static inline struct rb_node *rb_first(const struct rb_root *root) { return lkpi_rb_first(root); }
static inline struct rb_node *rb_last(const struct rb_root *root) { return lkpi_rb_last(root); }
static inline void rb_replace_node(struct rb_node *victim, struct rb_node *new, struct rb_root *root)
{ lkpi_rb_replace_node(victim, new, root); }
static inline struct rb_node *rb_first_postorder(const struct rb_root *root) { return lkpi_rb_first_postorder(root); }
static inline struct rb_node *rb_next_postorder(const struct rb_node *node) { return lkpi_rb_next_postorder(node); }
#define rbtree_postorder_for_each_entry_safe(pos, n, root, field) \
        for (pos = rb_entry_safe(rb_first_postorder(root), typeof(*pos), field); \
             pos && ({ n = rb_entry_safe(rb_next_postorder(&pos->field), typeof(*pos), field); 1; }); \
             pos = n)

/* The cached form keeps the leftmost node. */
#define rb_first_cached(root) (root)->rb_leftmost
static inline void rb_insert_color_cached(struct rb_node *node, struct rb_root_cached *root, bool leftmost)
{
    if (leftmost) root->rb_leftmost = node;
    lkpi_rb_insert_color(node, &root->rb_root);
}
static inline struct rb_node *rb_erase_cached(struct rb_node *node, struct rb_root_cached *root)
{
    struct rb_node *leftmost = NULL;
    if (root->rb_leftmost == node) leftmost = root->rb_leftmost = lkpi_rb_next(node);
    lkpi_rb_erase(node, &root->rb_root);
    return leftmost;
}

/* rb_add() and rb_find(): the walk done for the caller with a compare. */
static inline void rb_add(struct rb_node *node, struct rb_root *tree,
                          bool (*less)(struct rb_node *, const struct rb_node *))
{
    struct rb_node **link = &tree->rb_node, *parent = NULL;
    while (*link) {
        parent = *link;
        link = less(node, parent) ? &parent->rb_left : &parent->rb_right;
    }
    rb_link_node(node, parent, link);
    rb_insert_color(node, tree);
}
static inline struct rb_node *rb_find(const void *key, const struct rb_root *tree,
                                      int (*cmp)(const void *key, const struct rb_node *))
{
    struct rb_node *node = tree->rb_node;
    while (node) {
        int c = cmp(key, node);
        if (c < 0) node = node->rb_left;
        else if (c > 0) node = node->rb_right;
        else return node;
    }
    return NULL;
}
#endif
