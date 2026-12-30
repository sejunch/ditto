/*
 * conftest/patches.h: what conftest.sh's patch_check writes when no
 * patch-*.h is applied (none is): the empty table nv.c and nv-procfs.c
 * report.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_NV_CONFTEST_PATCHES_H
#define _LKPI_NV_CONFTEST_PATCHES_H
static struct {
    const char *short_description;
    const char *description;
} __nv_patches[] = {
    { NULL, NULL }
};
#endif
