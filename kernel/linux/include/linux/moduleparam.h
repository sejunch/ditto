/*
 * linux/moduleparam.h: module parameters as static configuration.
 *
 * Ditto links Linux drivers into the kernel, so a parameter is a plain
 * variable with its initial value.  module_param() also records the
 * variable in the lkpi_param section, so lkpi_param_set("nvidia",
 * "NVreg_...", "1") can change it before the driver starts (the kernel
 * command line's nvidia.NVreg_... will, in step 5 of docs/nvidia.md).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_MODULEPARAM_H
#define _LKPI_LINUX_MODULEPARAM_H
#include <linux/types.h>
#include <linux/compiler.h>

enum lkpi_param_type {
    LKPI_PARAM_INT, LKPI_PARAM_UINT, LKPI_PARAM_LONG, LKPI_PARAM_ULONG,
    LKPI_PARAM_SHORT, LKPI_PARAM_USHORT, LKPI_PARAM_BYTE, LKPI_PARAM_BOOL,
    LKPI_PARAM_CHARP, LKPI_PARAM_STRING,
};
struct lkpi_param {
    const char *module;
    const char *name;
    enum lkpi_param_type type;
    void *var;
    size_t size;            /* LKPI_PARAM_STRING: the buffer's size */
};
/* 0, -ENOENT for no such parameter, -EINVAL for a value it cannot take. */
int lkpi_param_set(const char *module, const char *name, const char *value);
const struct lkpi_param *lkpi_param_find(const char *module, const char *name);

#ifndef KBUILD_MODNAME
#define KBUILD_MODNAME "linux"
#endif
#define __lkpi_param_type_int    LKPI_PARAM_INT
#define __lkpi_param_type_uint   LKPI_PARAM_UINT
#define __lkpi_param_type_long   LKPI_PARAM_LONG
#define __lkpi_param_type_ulong  LKPI_PARAM_ULONG
#define __lkpi_param_type_short  LKPI_PARAM_SHORT
#define __lkpi_param_type_ushort LKPI_PARAM_USHORT
#define __lkpi_param_type_byte   LKPI_PARAM_BYTE
#define __lkpi_param_type_bool   LKPI_PARAM_BOOL
#define __lkpi_param_type_charp  LKPI_PARAM_CHARP
#define __lkpi_param_type_hexint LKPI_PARAM_UINT

#define __lkpi_module_param(name, var, kind, size)                                          \
    static const struct lkpi_param __lkpi_param_##name __used __section("lkpi_param")       \
        __aligned(8) = { KBUILD_MODNAME, #name, kind, &(var), size }
#define module_param_named(name, value, type, perm) \
    __lkpi_module_param(name, value, __lkpi_param_type_##type, sizeof(value))
#define module_param(name, type, perm) module_param_named(name, name, type, perm)
#define module_param_unsafe(name, type, perm) module_param(name, type, perm)
#define module_param_named_unsafe(name, value, type, perm) module_param_named(name, value, type, perm)
#define module_param_string(name, string, len, perm) \
    __lkpi_module_param(name, string, LKPI_PARAM_STRING, len)
/* Arrays keep their initial values (not settable yet). */
#define module_param_array(name, type, nump, perm)
#define module_param_array_named(name, array, type, nump, perm)
#define module_param_cb(name, ops, arg, perm)
#define module_param_call(name, set, get, arg, perm)
#define MODULE_PARM_DESC(var, desc)
#define core_param(name, var, type, perm)
#define __MODULE_PARM_TYPE(name, type)
#endif
