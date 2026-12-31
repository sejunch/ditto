/* linux/of.h: device tree: absent (a PC describes itself with ACPI).  There are no nodes: every lookup finds nothing and every read fails with -ENODEV
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_OF_H
#define _LKPI_LINUX_OF_H
#include <linux/types.h>
#include <linux/errno.h>
#include <linux/err.h>
#include <linux/mod_devicetable.h>
struct property { char *name; int length; void *value; struct property *next; };
struct device_node { const char *name; const char *full_name; struct property *properties; struct device_node *parent; };
#define MAX_PHANDLE_ARGS 16
struct of_phandle_args { struct device_node *np; int args_count; uint32_t args[MAX_PHANDLE_ARGS]; };
struct fwnode_handle;
struct of_device_id { char name[32]; char type[32]; char compatible[128]; const void *data; };
static inline struct device_node *of_node_get(struct device_node *n) { return n; }
static inline void of_node_put(struct device_node *n) { (void)n; }
static inline struct fwnode_handle *of_fwnode_handle(struct device_node *n) { (void)n; return NULL; }
static inline struct device_node *of_find_node_by_path(const char *p) { (void)p; return NULL; }
static inline struct device_node *of_find_node_by_name(struct device_node *f, const char *n) { (void)f; (void)n; return NULL; }
static inline struct device_node *of_find_compatible_node(struct device_node *f, const char *t, const char *c) { (void)f; (void)t; (void)c; return NULL; }
static inline struct device_node *of_find_matching_node(struct device_node *f, const struct of_device_id *m) { (void)f; (void)m; return NULL; }
static inline struct device_node *of_get_child_by_name(const struct device_node *n, const char *c) { (void)n; (void)c; return NULL; }
static inline struct device_node *of_get_next_child(const struct device_node *n, struct device_node *p) { (void)n; (void)p; return NULL; }
static inline struct device_node *of_get_parent(const struct device_node *n) { (void)n; return NULL; }
static inline struct device_node *of_parse_phandle(const struct device_node *n, const char *p, int i) { (void)n; (void)p; (void)i; return NULL; }
static inline int of_parse_phandle_with_args(const struct device_node *n, const char *l, const char *c, int i, struct of_phandle_args *a) { (void)n; (void)l; (void)c; (void)i; (void)a; return -ENODEV; }
static inline int of_parse_phandle_with_args_map(const struct device_node *n, const char *l, const char *s, int i, struct of_phandle_args *a) { (void)n; (void)l; (void)s; (void)i; (void)a; return -ENODEV; }
static inline bool of_device_is_available(const struct device_node *n) { (void)n; return false; }
static inline int of_device_is_compatible(const struct device_node *n, const char *c) { (void)n; (void)c; return 0; }
static inline bool of_machine_is_compatible(const char *c) { (void)c; return false; }
static inline struct property *of_find_property(const struct device_node *n, const char *p, int *l) { (void)n; (void)p; if (l) *l = 0; return NULL; }
static inline const void *of_get_property(const struct device_node *n, const char *p, int *l) { (void)n; (void)p; if (l) *l = 0; return NULL; }
static inline bool of_property_read_bool(const struct device_node *n, const char *p) { (void)n; (void)p; return false; }
static inline bool of_property_present(const struct device_node *n, const char *p) { (void)n; (void)p; return false; }
static inline int of_property_read_u32(const struct device_node *n, const char *p, u32 *v) { (void)n; (void)p; (void)v; return -ENODEV; }
static inline int of_property_read_u64(const struct device_node *n, const char *p, u64 *v) { (void)n; (void)p; (void)v; return -ENODEV; }
static inline int of_property_read_u32_index(const struct device_node *n, const char *p, u32 i, u32 *v) { (void)n; (void)p; (void)i; (void)v; return -ENODEV; }
static inline int of_property_read_u32_array(const struct device_node *n, const char *p, u32 *v, size_t c) { (void)n; (void)p; (void)v; (void)c; return -ENODEV; }
static inline int of_property_read_u8_array(const struct device_node *n, const char *p, u8 *v, size_t c) { (void)n; (void)p; (void)v; (void)c; return -ENODEV; }
static inline int of_property_read_variable_u8_array(const struct device_node *n, const char *p, u8 *v, size_t mn, size_t mx) { (void)n; (void)p; (void)v; (void)mn; (void)mx; return -ENODEV; }
static inline int of_property_read_variable_u32_array(const struct device_node *n, const char *p, u32 *v, size_t mn, size_t mx) { (void)n; (void)p; (void)v; (void)mn; (void)mx; return -ENODEV; }
static inline int of_property_read_string(const struct device_node *n, const char *p, const char **s) { (void)n; (void)p; (void)s; return -ENODEV; }
static inline int of_property_read_string_index(const struct device_node *n, const char *p, int i, const char **s) { (void)n; (void)p; (void)i; (void)s; return -ENODEV; }
static inline int of_property_count_elems_of_size(const struct device_node *n, const char *p, int s) { (void)n; (void)p; (void)s; return -ENODEV; }
static inline int of_property_count_u32_elems(const struct device_node *n, const char *p) { (void)n; (void)p; return -ENODEV; }
static inline int of_property_count_strings(const struct device_node *n, const char *p) { (void)n; (void)p; return -ENODEV; }
static inline int of_property_match_string(const struct device_node *n, const char *p, const char *s) { (void)n; (void)p; (void)s; return -ENODEV; }
static inline int of_count_phandle_with_args(const struct device_node *n, const char *l, const char *c) { (void)n; (void)l; (void)c; return -ENODEV; }
static inline int of_alias_get_id(struct device_node *n, const char *s) { (void)n; (void)s; return -ENODEV; }
#define for_each_child_of_node(parent, child) for ((child) = NULL; (child); )
#define for_each_available_child_of_node(parent, child) for ((child) = NULL; (child); )
#define of_match_ptr(p) NULL
#endif
