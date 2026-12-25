/*
 * com.h: the objects of the game sound and input APIs (DirectSound,
 * XAudio2, WASAPI, DirectInput).
 *
 * Every object starts the same way: up to COM_NV interface pointers (the
 * program's pointer to interface k is &vt[k]), the reference count, and
 * room for the 32-bit programs' stand-ins for each interface
 * (gameio32.c).  Each vtable is preceded by two words: its 32-bit name,
 * which gameio32.c finds its 32-bit methods by, and k.  So from any
 * interface pointer the object is found, and a 32-bit program's object
 * for it is made once and freed with the object.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef W64_COM_H
#define W64_COM_H

#include <stdint.h>
#include <string.h>

#include "w64.h"

#define COM_NV 6

struct comobj {
    const void *const *vt[COM_NV];
    LONG refs;
    uint32_t wrap32[COM_NV];        /* the 32-bit stand-ins, 0 until asked for */
    void (*destroy)(struct comobj *);
};

/* A vtable: name and index first, the methods after (VT(name) is what
 * goes in vt[k]). */
#define COM_VTABLE(var, name32, index, ...) \
    static const void *const var##_slots[] = { (const void *)(name32), (const void *)(uintptr_t)(index), __VA_ARGS__ }
#define VT(var) (var##_slots + 2)

static inline int com_index(const void *iface) { return (int)(uintptr_t)(*(const void *const *const *)iface)[-1]; }
static inline const char *com_name32(const void *iface) { return (const char *)(*(const void *const *const *)iface)[-2]; }
static inline struct comobj *com_obj(const void *iface)
{
    return (struct comobj *)((char *)iface - (size_t)com_index(iface) * sizeof(void *));
}
static inline void *com_iface(struct comobj *o, int k) { return &o->vt[k]; }

void com_init(struct comobj *o, void (*destroy)(struct comobj *));
ULONG com_addref(void *iface);
ULONG com_release(void *iface);     /* at 0: destroy, after the 32-bit stand-ins are freed */
void com_free32(struct comobj *o);  /* the stand-ins only (objects without a count: voices) */

typedef int32_t HRESULT;
#define S_OK 0
#define S_FALSE 1
#define E_NOTIMPL ((HRESULT)0x80004001)
#define E_NOINTERFACE ((HRESULT)0x80004002)
#define E_POINTER ((HRESULT)0x80004003)
#define E_FAIL ((HRESULT)0x80004005)
#define E_OUTOFMEMORY ((HRESULT)0x8007000E)
#define E_INVALIDARG ((HRESULT)0x80070057)
#define CLASS_E_NOAGGREGATION ((HRESULT)0x80040110)
#define REGDB_E_CLASSNOTREG ((HRESULT)0x80040154)

struct guid {
    uint32_t a;
    uint16_t b, c;
    uint8_t d[8];
};

static inline int guid_eq(const void *x, const struct guid *y) { return x && !memcmp(x, y, 16); }

extern const struct guid IID_IUnknown_;

/* CoCreateInstance's answer for the classes here; REGDB_E_CLASSNOTREG
 * for the rest (dsound.c, mmdev.c, xaudio2.c, dinput.c in turn) */
HRESULT gameio_create(const void *clsid, const void *iid, void **out);

#endif
