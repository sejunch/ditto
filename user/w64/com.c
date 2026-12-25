/*
 * com.c: what the game API objects share (com.h): reference counts, the
 * 32-bit stand-ins' freeing, and CoCreateInstance for their classes.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdlib.h>

#include "com.h"

void h32_free(void *p);

const struct guid IID_IUnknown_ = { 0x00000000, 0x0000, 0x0000, { 0xc0, 0, 0, 0, 0, 0, 0, 0x46 } };

void com_init(struct comobj *o, void (*destroy)(struct comobj *))
{
    o->refs = 1;
    o->destroy = destroy;
}

ULONG com_addref(void *iface)
{
    return (ULONG)__atomic_add_fetch(&com_obj(iface)->refs, 1, __ATOMIC_SEQ_CST);
}

void com_free32(struct comobj *o)
{
    for (int k = 0; k < COM_NV; k++)
        if (o->wrap32[k]) {
            h32_free((void *)(uintptr_t)o->wrap32[k]);
            o->wrap32[k] = 0;
        }
}

ULONG com_release(void *iface)
{
    struct comobj *o = com_obj(iface);
    LONG r = __atomic_sub_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
    if (r == 0) {
        com_free32(o);
        o->destroy(o);
    }
    return (ULONG)(r < 0 ? 0 : r);
}

HRESULT dsound_class(const void *clsid, const void *iid, void **out);
HRESULT xaudio2_class(const void *clsid, const void *iid, void **out);
HRESULT mmdev_class(const void *clsid, const void *iid, void **out);
HRESULT dinput_class(const void *clsid, const void *iid, void **out);

HRESULT gameio_create(const void *clsid, const void *iid, void **out)
{
    HRESULT (*const classes[])(const void *, const void *, void **) = { dsound_class, xaudio2_class, mmdev_class, dinput_class };
    for (size_t i = 0; i < sizeof classes / sizeof *classes; i++) {
        HRESULT r = classes[i](clsid, iid, out);
        if (r != REGDB_E_CLASSNOTREG) return r;
    }
    return REGDB_E_CLASSNOTREG;
}
