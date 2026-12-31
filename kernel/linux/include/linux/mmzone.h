/*
 * linux/mmzone.h and linux/numa.h: one node, Ditto's buddy orders and
 * its two zones (DMA32 below 4 GiB, Normal above), spanning the page
 * array (holes included) as NODE_DATA() shows them.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_MMZONE_H
#define _LKPI_LINUX_MMZONE_H
#include <linux/types.h>
#include <linux/notifier.h>
#define MAX_PAGE_ORDER 10           /* Ditto's MAX_ORDER: 4 MiB blocks */
#define MAX_ORDER MAX_PAGE_ORDER
#define NR_PAGE_ORDERS (MAX_PAGE_ORDER + 1)
#define NUMA_NO_NODE (-1)
#define MAX_NUMNODES 1
#define NODES_SHIFT 0
#define nr_node_ids 1
#define nr_online_nodes 1
#define numa_node_id() 0
#define numa_mem_id() 0
#define cpu_to_node(cpu) 0
#define dev_to_node(dev) NUMA_NO_NODE
#define node_online(nid) ((nid) == 0)
#define first_online_node 0
#define for_each_online_node(nid) for ((nid) = 0; (nid) < 1; (nid)++)
#define for_each_node(nid) for_each_online_node(nid)
static inline int num_online_nodes(void) { return 1; }
static inline int num_possible_nodes(void) { return 1; }

enum node_states { N_POSSIBLE, N_ONLINE, N_NORMAL_MEMORY, N_HIGH_MEMORY, N_MEMORY, N_CPU,
                   N_GENERIC_INITIATOR, NR_NODE_STATES };
static inline int node_state(int node, enum node_states state) { (void)state; return node == 0; }
#define for_each_node_state(node, state) for ((node) = 0; (node) < 1; (node)++)

enum zone_type { ZONE_DMA32, ZONE_NORMAL, MAX_NR_ZONES };
struct zone {
    unsigned long zone_start_pfn;
    unsigned long spanned_pages;
    unsigned long present_pages;
    unsigned long managed_pages;
    const char *name;
};
typedef struct pglist_data {
    struct zone node_zones[MAX_NR_ZONES];
    int nr_zones;
    unsigned long node_start_pfn;
    unsigned long node_present_pages;
    unsigned long node_spanned_pages;
    int node_id;
} pg_data_t;
struct pglist_data *lkpi_node_data(int nid);
#define NODE_DATA(nid) lkpi_node_data(nid)
static inline unsigned long zone_end_pfn(const struct zone *z) { return z->zone_start_pfn + z->spanned_pages; }
static inline unsigned long zone_managed_pages(const struct zone *z) { return z->managed_pages; }
static inline bool managed_zone(const struct zone *z) { return z->managed_pages != 0; }
static inline bool populated_zone(const struct zone *z) { return z->present_pages != 0; }

/* No movable zone: ZONE_MOVABLE is a number no page has (it indexes
 * nothing).  Free page counts are the whole node's, read from Ditto. */
#define ZONE_MOVABLE MAX_NR_ZONES
enum zone_stat_item { NR_FREE_PAGES, NR_ZONE_LRU_BASE, NR_VM_ZONE_STAT_ITEMS };
unsigned long lkpi_nr_free_pages(void);
static inline unsigned long zone_page_state_snapshot(struct zone *z, enum zone_stat_item item)
{ (void)z; return item == NR_FREE_PAGES ? lkpi_nr_free_pages() : 0; }
static inline unsigned long zone_page_state(struct zone *z, enum zone_stat_item item)
{ return zone_page_state_snapshot(z, item); }
static inline unsigned long global_zone_page_state(enum zone_stat_item item)
{ return item == NR_FREE_PAGES ? lkpi_nr_free_pages() : 0; }
#endif
