/*
 * nv_compiler.h: the compiler NVIDIA's /proc/driver/nvidia/version names.
 * NVIDIA's build writes this file with nv-compiler.sh, which is never
 * run here; the compiler's own version string says the same.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_NV_COMPILER_H
#define _LKPI_NV_COMPILER_H
#define NV_COMPILER __VERSION__
#endif
