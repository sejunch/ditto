/* linux/mmzone.h and linux/numa.h: one node, Ditto's buddy orders.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_MMZONE_H
#define _LKPI_LINUX_MMZONE_H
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
#endif
