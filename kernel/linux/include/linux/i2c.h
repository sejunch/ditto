/* linux/i2c.h: I2C: no adapters (CONFIG_I2C is off, so the glue registers none)
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_I2C_H
#define _LKPI_LINUX_I2C_H
#include <linux/types.h>
#include <linux/device.h>
struct i2c_adapter;
struct i2c_msg { u16 addr; u16 flags; u16 len; u8 *buf; };
#define I2C_M_RD 0x0001
#endif
