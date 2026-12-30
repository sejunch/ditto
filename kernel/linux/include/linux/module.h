/*
 * linux/module.h: modules linked into the kernel.
 *
 * module_init(fn) makes fn callable as lkpi_module_init_<fn>() (and
 * module_exit likewise): Ditto calls a driver's init itself, when its
 * hardware is found (docs/nvidia.md step 5).  MODULE_* information and
 * symbol exports are empty.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_MODULE_H
#define _LKPI_LINUX_MODULE_H
#include <linux/types.h>
#include <linux/compiler.h>
#include <linux/moduleparam.h>
#include <linux/export.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/stringify.h>

struct module { const char *name; };
#define THIS_MODULE ((struct module *)0)
#define MODULE_LICENSE(x)
#define MODULE_AUTHOR(x)
#define MODULE_DESCRIPTION(x)
#define MODULE_VERSION(x)
#define MODULE_ALIAS(x)
#define MODULE_ALIAS_CHARDEV_MAJOR(x)
#define MODULE_INFO(tag, info)
#define MODULE_SOFTDEP(x)
#define MODULE_FIRMWARE(x)
#define MODULE_DEVICE_TABLE(type, name)
#define MODULE_IMPORT_NS(ns)
#define MODULE_NAME_LEN 56

#define module_init(fn) int lkpi_module_init_##fn(void); int lkpi_module_init_##fn(void) { return fn(); }
#define module_exit(fn) void lkpi_module_exit_##fn(void); void lkpi_module_exit_##fn(void) { fn(); }
#define late_initcall(fn) module_init(fn)
#define subsys_initcall(fn) module_init(fn)
#define device_initcall(fn) module_init(fn)

static inline bool try_module_get(struct module *m) { (void)m; return true; }
static inline void module_put(struct module *m) { (void)m; }
static inline void __module_get(struct module *m) { (void)m; }
static inline const char *module_name(const struct module *m) { (void)m; return KBUILD_MODNAME; }
#define module_refcount(m) 1
#define symbol_get(x) (&(x))
#define symbol_put(x) do { } while (0)
#define symbol_request(x) (&(x))
#define request_module(...) (-ENOENT)
#define request_module_nowait(...) (-ENOENT)
#endif
