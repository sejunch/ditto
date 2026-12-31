/*
 * linux/firmware.h: request_firmware reads /lib/firmware/<name> through
 * Ditto's VFS (kernel/linux/firmware.c).  The whole file is read into
 * vmalloc'd memory; release_firmware frees it.  There is no fallback
 * (no user-mode helper, no built-in firmware): a missing file is
 * -ENOENT, as Linux with the fallback disabled.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_FIRMWARE_H
#define _LKPI_LINUX_FIRMWARE_H
#include <linux/types.h>
#include <linux/errno.h>

struct device;
struct firmware {
    size_t size;
    const u8 *data;
    void *priv;
};

/* The longest file read (larger ones are -EFBIG): NVIDIA's GSP images
 * are about 70 MB. */
#define LKPI_FIRMWARE_MAX (256u << 20)
#define LKPI_FW_NOWARN 1

int lkpi_request_firmware(const struct firmware **fw, const char *name, struct device *dev, unsigned flags);
void lkpi_release_firmware(const struct firmware *fw);

static inline int request_firmware(const struct firmware **fw, const char *name, struct device *dev)
{ return lkpi_request_firmware(fw, name, dev, 0); }
static inline int request_firmware_direct(const struct firmware **fw, const char *name, struct device *dev)
{ return lkpi_request_firmware(fw, name, dev, LKPI_FW_NOWARN); }
static inline int firmware_request_nowarn(const struct firmware **fw, const char *name, struct device *dev)
{ return lkpi_request_firmware(fw, name, dev, LKPI_FW_NOWARN); }
static inline int request_firmware_into_buf(const struct firmware **fw, const char *name, struct device *dev,
                                            void *buf, size_t size)
{ (void)fw; (void)name; (void)dev; (void)buf; (void)size; return -EOPNOTSUPP; }
static inline void release_firmware(const struct firmware *fw) { lkpi_release_firmware(fw); }
#endif
