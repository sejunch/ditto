/*
 * vk32.h: the 32-bit side of vulkan-1.dll (vulkan32.c and the conversions
 * tools/vkgen32.c writes from the Khronos headers, vkthunk32.c).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef W64_VK32_H
#define W64_VK32_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* the Windows types vulkan_win32.h names (the 64-bit Windows sizes) */
typedef void *HINSTANCE, *HWND, *HANDLE, *HMONITOR;
typedef uint32_t DWORD;
typedef const uint16_t *LPCWSTR;
typedef struct SECURITY_ATTRIBUTES SECURITY_ATTRIBUTES;

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR 1
#include "inc/vulkan/vulkan_core.h"
#include "inc/vulkan/vulkan_win32.h"

#ifndef WINAPI
#define WINAPI __attribute__((ms_abi))
#endif

/* a 32-bit program's pointer */
#define P32(x) ((void *)(uintptr_t)(uint32_t)(x))

/* One call's converted structures: a buffer on the stack, then the heap. */
struct cv {
    size_t used;
    struct cvblk *more;
    _Alignas(16) unsigned char buf[4096];
};
void cv_init(struct cv *cv);
void *cv_alloc(struct cv *cv, size_t n);        /* zeroed, 16-byte aligned */
void cv_done(struct cv *cv);

/* Dispatchable handles (VkInstance, VkPhysicalDevice, VkDevice, VkQueue,
   VkCommandBuffer): the 32-bit program's is an object below 4 GiB that
   holds the 64-bit one, the same object every time for one handle. */
void *vk32_unwrap(uint32_t h);
uint32_t vk32_wrap(void *h);
void **vk32_unwrap_n(struct cv *cv, const uint32_t *h, uint32_t n);
void vk32_wrap_n(uint32_t *out, void *const *h, uint32_t n);
/* an array of 32-bit pointers as 64-bit ones */
void **vk32_widen_n(struct cv *cv, const uint32_t *p, uint32_t n);
/* a pointer written back to the program (void **): false above 4 GiB */
int vk32_ptr_out(uint32_t at, void *v);
/* a structure of a pNext chain left out */
void vk32_skipped(uint32_t stype);

/* each command, called with the 32-bit stack's arguments */
struct vk32_cmd {
    const char *name;
    uint64_t (*fn)(const uint32_t *args);
    int slots;                          /* 4-byte argument slots (stdcall pops them) */
};
extern const struct vk32_cmd vk32_cmds[];
extern const char *const vk32_hidden_exts[];

/* for pe32.c: a vulkan-1.dll function for 32-bit code, and its signature
   there ("R" and the slots); NULL if there is none */
void *vk32_fn(const char *name);
const char *vk32_sig(const char *name);
/* pe32.c: a 32-bit stub that calls vulkan-1.dll's function name */
uint32_t pe32_vk_stub(const char *name);

#endif
