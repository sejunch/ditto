#ifndef KERNEL_VIRTIO_GPU_H
#define KERNEL_VIRTIO_GPU_H

#include <stdbool.h>
#include <stdint.h>

/* A framebuffer in ordinary memory that drivers/virtio_gpu.c shows. */
struct virtio_gpu_fb {
    uint64_t phys;
    uint8_t *vram;
    uint32_t width, height, pitch;
};

void virtio_gpu_init(void);                         /* finds the device (after pci_init) */
bool virtio_gpu_framebuffer(struct virtio_gpu_fb *out);   /* sets it up, the first time */

#endif
