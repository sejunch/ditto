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

/* For /dev/dri (drivers/drm.c): buffers the GPU shows without a copy.
 * A resource is pitch/4 by height pixels backed by the pages given;
 * show it at (x, y) of it, or 0 for the console again; flush a
 * rectangle after drawing in it.  The console's own resource is 1. */
struct page;
bool virtio_gpu_ready(void);
uint32_t virtio_gpu_resource_create(uint32_t w, uint32_t h, struct page *const *pages, uint32_t npages);
void virtio_gpu_resource_destroy(uint32_t res);
void virtio_gpu_show(uint32_t res, uint32_t x, uint32_t y, uint32_t pitch);
void virtio_gpu_flush(uint32_t res, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pitch);

#endif
