/* C++ exceptions and run-time type information, as vcruntime140.dll (and
 * old msvcrt.dll) provide them to programs built with Visual C++ or with
 * clang for the MSVC target.
 *
 * A throw (_CxxThrowException) raises the structured exception
 * 0xE06D7363 with the object and its ThrowInfo, which lists the types a
 * catch may take it as.  Each function with try blocks or objects to
 * destroy has __CxxFrameHandler3 (or 4, from vcruntime140_1) as its language handler
 * and a FuncInfo that maps code addresses to states: the unwind map says
 * what to destroy when leaving a state, the try block map which states a
 * try covers and its catch blocks.
 *
 *  - Search: the handler finds a catch block whose type matches, copies
 *    the object into the catch's variable and unwinds to the frame with
 *    STATUS_UNWIND_CONSOLIDATE, whose callback (call_catch_block) runs
 *    the catch block, a funclet, and returns where to continue.
 *  - Unwind: the handler destroys the frame's objects, from the state the
 *    frame is in down to the try block's (or all of them).
 *
 * A catch block runs on top of the stack, before it is unwound, so while
 * it runs, the frames of the throw are still below it, and the function
 * the catch belongs to appears twice in a walk: as the catch funclet and,
 * further up, as itself at the place of the throw.  The handler searches
 * only the funclet (whose states are those of the catch block); the
 * function itself is skipped while one of its catch blocks runs.  Each
 * running catch block is on a per-thread list, for "throw;" (which
 * throws its object again) and for destroying the object when the catch
 * block ends, normally or by another exception.
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/mman.h>

#include "msvcp.h"
#include "seh.h"

WINAPI _Noreturn void crt_terminate(void);
WINAPI void **crt___current_exception(void);
WINAPI void **crt___current_exception_context(void);
WINAPI int *crt___processing_throw(void);

#define CXX_EXCEPTION 0xE06D7363u
#define CXX_MAGIC_VC6 0x19930520u
#define CXX_MAGIC_VC7 0x19930521u
#define CXX_MAGIC_VC8 0x19930522u

#define FUNC_DESCR_SYNCHRONOUS 1        /* /EHs: only C++ exceptions are caught */
#define FUNC_DESCR_NOEXCEPT 4

#define TYPE_FLAG_CONST 1
#define TYPE_FLAG_VOLATILE 2
#define TYPE_FLAG_REFERENCE 8

#define CLASS_IS_SIMPLE_TYPE 1
#define CLASS_HAS_VIRTUAL_BASE_CLASS 4

/* ---- the tables, as the compiler writes them (RVAs from the image) ---- */

struct func_descr {
    uint32_t magic;
    uint32_t unwind_count;
    int32_t unwind_map;
    uint32_t try_count;
    int32_t try_map;
    uint32_t ip_count;
    int32_t ip_map;
    int32_t unwind_help;        /* where in the frame the state is kept while unwinding */
    int32_t expect_list;        /* VC7 and later */
    uint32_t flags;             /* VC8 and later */
};

struct unwind_entry {
    int32_t prev;               /* the state after this one is left */
    int32_t action;             /* funclet: action(0, frame) */
};

struct try_block {
    int32_t start, end;         /* the states of the try block */
    int32_t catch_high;         /* the highest state in its catch blocks */
    uint32_t catch_count;
    int32_t catches;
};

struct catch_block {
    uint32_t flags;
    int32_t type;               /* type_info; 0 or an empty name: catch (...) */
    int32_t object;             /* the catch variable, in the parent's frame */
    int32_t handler;            /* the funclet: handler(0, frame) returns where to go on */
    int32_t frame;              /* where the funclet keeps the parent's frame */
};

struct ip_state {
    int32_t ip;
    int32_t state;
};

struct type_info {
    const void *vtable;
    char *undecorated;
    char mangled[];
};

struct this_offsets {
    int32_t this_offset;        /* mdisp */
    int32_t vbase_descr;        /* pdisp: -1 without a virtual base */
    int32_t vbase_offset;       /* vdisp */
};

struct catchable_type {
    uint32_t flags;
    int32_t type;
    struct this_offsets offsets;
    uint32_t size;
    int32_t copy_ctor;
};

struct catchable_types {
    uint32_t count;
    int32_t types[];
};

struct throw_info {
    uint32_t flags;
    int32_t destructor;
    int32_t forward_compat;
    int32_t catchable_types;
};

static void *at(uint64_t base, int32_t rva)
{
    return rva ? (void *)(base + (uint32_t)rva) : NULL;
}

/* the object a this-pointer adjustment (to a base class) points to */
static void *adjust(const struct this_offsets *o, void *object)
{
    if (!object) return NULL;
    char *p = object;
    if (o->vbase_descr >= 0) {
        p += o->vbase_descr;
        p += *(const int32_t *)(*(const char **)p + o->vbase_offset);
    }
    return p + o->this_offset;
}

/* ---- the C++ exception in a record ---- */

struct cxx_exc {
    void *object;
    const struct throw_info *info;
    uint64_t base;              /* of the module the throw info is in */
};

static int cxx_exc_of(const struct exception_record *rec, struct cxx_exc *e)
{
    if (rec->code != CXX_EXCEPTION || rec->nparams < 3) return 0;
    if (rec->info[0] < CXX_MAGIC_VC6 || rec->info[0] > CXX_MAGIC_VC8) return 0;
    e->object = (void *)rec->info[1];
    e->info = (const struct throw_info *)rec->info[2];
    e->base = rec->nparams >= 4 ? rec->info[3] : 0;
    return e->info != NULL;
}

int w64_cxx_type_name(const struct exception_record *rec, const char **mangled, void **object);

/* the mangled name of the thrown type, for the report of an exception
 * nobody caught */
int w64_cxx_type_name(const struct exception_record *rec, const char **mangled, void **object)
{
    struct cxx_exc e;
    if (!cxx_exc_of(rec, &e)) return 0;
    const struct catchable_types *t = at(e.base, e.info->catchable_types);
    if (!t || !t->count) return 0;
    const struct catchable_type *ct = at(e.base, t->types[0]);
    const struct type_info *ti = ct ? at(e.base, ct->type) : NULL;
    if (!ti) return 0;
    *mangled = ti->mangled;
    *object = e.object;
    return 1;
}

/* is it derived from std::exception? then the object's what() says more */
int w64_cxx_is_std_exception(const struct exception_record *rec);
int w64_cxx_is_std_exception(const struct exception_record *rec)
{
    struct cxx_exc e;
    if (!cxx_exc_of(rec, &e)) return 0;
    const struct catchable_types *t = at(e.base, e.info->catchable_types);
    for (uint32_t i = 0; t && i < t->count; i++) {
        const struct catchable_type *ct = at(e.base, t->types[i]);
        const struct type_info *ti = ct ? at(e.base, ct->type) : NULL;
        if (ti && !strcmp(ti->mangled, ".?AVexception@std@@") && !(ct->flags & CLASS_IS_SIMPLE_TYPE)) return 1;
    }
    return 0;
}

/* ---- running catch blocks ---- */

struct running_catch {
    uint64_t frame;             /* the frame of the function the catch belongs to */
    struct exception_record rec;        /* the exception it caught */
    struct cxx_exc exc;
    int is_cxx;
    void *prev_exception, *prev_context;
    struct running_catch *next;
};

static __thread struct running_catch *running;

static int frame_has_running_catch(uint64_t frame)
{
    for (struct running_catch *r = running; r; r = r->next)
        if (r->frame == frame) return 1;
    return 0;
}

static void destroy_object(const struct cxx_exc *e)
{
    if (!e->object) return;
    void(WINAPI * dtor)(void *) = at(e->base, e->info->destructor);
    if (dtor) dtor(e->object);
}

/* a catch block of the function at frame ends: by itself (in_flight NULL)
 * or because an exception leaves it; its object is destroyed unless that
 * exception is the same object, thrown again */
static void end_catch(uint64_t frame, const void *in_flight)
{
    struct running_catch **pp = &running;
    while (*pp && (*pp)->frame != frame) pp = &(*pp)->next;
    struct running_catch *r = *pp;
    if (!r) return;
    *pp = r->next;
    *crt___current_exception() = r->prev_exception;
    *crt___current_exception_context() = r->prev_context;
    if (r->is_cxx && r->exc.object != in_flight) destroy_object(&r->exc);
}

/* ---- the tables, read into one form ---- */

/*
 * Visual C++ 2019 and later write the same information packed (FH4,
 * handled by __CxxFrameHandler4 from vcruntime140_1.dll): variable-length
 * numbers, unwind entries that may name a destructor to call with an
 * object in the frame instead of a funclet, the address-to-state map in
 * deltas and, when the function's code is split into the function and
 * its funclets, one map for each piece.  Both forms are read into the one
 * below, once for each function (and, for FH4, each piece), and kept.
 */

enum { UW_NONE, UW_DTOR_OBJ, UW_DTOR_PTR, UW_FUNCLET };

struct eh_unwind {
    int32_t prev;
    uint8_t kind;               /* UW_ */
    int32_t object;             /* UW_DTOR_OBJ, UW_DTOR_PTR: where in the frame */
    void *action;
};

struct eh_catch {
    uint32_t flags;             /* TYPE_FLAG_ */
    const struct type_info *type;
    int32_t object;
    void *handler;
    uint32_t handler_rva;
    int32_t frame;              /* FH3: where the funclet keeps the parent's frame */
    uint32_t ncont;             /* FH4: where the function goes on after it */
    uint64_t cont[3];
};

struct eh_try {
    int32_t start, end, catch_high;
    uint32_t count;
    struct eh_catch *catches;
};

struct eh_ip {
    uint32_t rva;
    int32_t state;
};

#define EHF_SYNC 1              /* /EHs: only C++ exceptions are caught */
#define EHF_NOEXCEPT 2

struct eh_func {
    const void *key;
    uint32_t begin;
    struct eh_func *next;
    uint32_t flags;
    int32_t unwind_help;        /* FH3: where the frame keeps its state while a catch runs */
    int is_catch;               /* FH4: this piece is a catch funclet, */
    int32_t frame_disp;         /* and its frame keeps the parent's frame here */
    uint32_t unwind_count, try_count, ip_count;
    struct eh_unwind *unwind;
    struct eh_try *tries;
    struct eh_ip *ips;
};

static _Noreturn void no_memory(void)
{
    fprintf(stderr, "winrun: C++ 예외 표를 읽을 메모리가 없습니다\n");
    crt_terminate();
}

static void *xcalloc(size_t n, size_t size)
{
    void *p = calloc(n ? n : 1, size);
    if (!p) no_memory();
    return p;
}

static struct eh_func *load_fh3(const struct func_descr *d, uint64_t base)
{
    if (d->magic < CXX_MAGIC_VC6 || d->magic > CXX_MAGIC_VC8) return NULL;
    struct eh_func *f = xcalloc(1, sizeof *f);
    if (d->magic >= CXX_MAGIC_VC8) {
        if (d->flags & FUNC_DESCR_SYNCHRONOUS) f->flags |= EHF_SYNC;
        if (d->flags & FUNC_DESCR_NOEXCEPT) f->flags |= EHF_NOEXCEPT;
    }
    f->unwind_help = d->unwind_help;

    const struct unwind_entry *um = at(base, d->unwind_map);
    f->unwind_count = um ? d->unwind_count : 0;
    f->unwind = xcalloc(f->unwind_count, sizeof *f->unwind);
    for (uint32_t i = 0; i < f->unwind_count; i++) {
        f->unwind[i].prev = um[i].prev;
        f->unwind[i].action = at(base, um[i].action);
        f->unwind[i].kind = f->unwind[i].action ? UW_FUNCLET : UW_NONE;
    }

    const struct try_block *tb = at(base, d->try_map);
    f->try_count = tb ? d->try_count : 0;
    f->tries = xcalloc(f->try_count, sizeof *f->tries);
    for (uint32_t i = 0; i < f->try_count; i++) {
        struct eh_try *t = &f->tries[i];
        t->start = tb[i].start;
        t->end = tb[i].end;
        t->catch_high = tb[i].catch_high;
        const struct catch_block *cb = at(base, tb[i].catches);
        t->count = cb ? tb[i].catch_count : 0;
        t->catches = xcalloc(t->count, sizeof *t->catches);
        for (uint32_t j = 0; j < t->count; j++) {
            t->catches[j].flags = cb[j].flags;
            t->catches[j].type = at(base, cb[j].type);
            t->catches[j].object = cb[j].object;
            t->catches[j].handler = at(base, cb[j].handler);
            t->catches[j].handler_rva = (uint32_t)cb[j].handler;
            t->catches[j].frame = cb[j].frame;
        }
    }

    const struct ip_state *m = at(base, d->ip_map);
    f->ip_count = m ? d->ip_count : 0;
    f->ips = xcalloc(f->ip_count, sizeof *f->ips);
    for (uint32_t i = 0; i < f->ip_count; i++) {
        f->ips[i].rva = (uint32_t)m[i].ip;
        f->ips[i].state = m[i].state;
    }
    return f;
}

/* FH4's numbers: the low bits of the first byte say how many bytes */
static uint32_t fh4_uint(const uint8_t **pp)
{
    const uint8_t *p = *pp;
    uint32_t v;
    if (!(p[0] & 1)) {
        v = p[0] >> 1;
        p += 1;
    } else if ((p[0] & 3) == 1) {
        v = (p[0] >> 2) | (uint32_t)p[1] << 6;
        p += 2;
    } else if ((p[0] & 7) == 3) {
        v = (p[0] >> 3) | (uint32_t)p[1] << 5 | (uint32_t)p[2] << 13;
        p += 3;
    } else if ((p[0] & 15) == 7) {
        v = (p[0] >> 4) | (uint32_t)p[1] << 4 | (uint32_t)p[2] << 12 | (uint32_t)p[3] << 20;
        p += 4;
    } else {
        memcpy(&v, p + 1, 4);
        p += 5;
    }
    *pp = p;
    return v;
}

static int32_t fh4_rva(const uint8_t **pp)
{
    int32_t v;
    memcpy(&v, *pp, 4);
    *pp += 4;
    return v;
}

#define FH4_IS_CATCH 0x01
#define FH4_IS_SEPARATED 0x02
#define FH4_BBT 0x04
#define FH4_UNWIND_MAP 0x08
#define FH4_TRY_MAP 0x10
#define FH4_EHS 0x20
#define FH4_NOEXCEPT 0x40

#define FH4_HANDLER_ADJECTIVES 0x01
#define FH4_HANDLER_TYPE 0x02
#define FH4_HANDLER_OBJECT 0x04
#define FH4_HANDLER_CONT_RVA 0x08

static void fh4_add_ips(struct eh_func *f, uint32_t *cap, uint64_t base, int32_t map, uint32_t start)
{
    const uint8_t *p = at(base, map);
    if (!p) return;
    uint32_t n = fh4_uint(&p), ip = start;
    if (f->ip_count + n + 1 > *cap) {
        *cap = (f->ip_count + n + 1) * 2;
        f->ips = realloc(f->ips, *cap * sizeof *f->ips);
        if (!f->ips) no_memory();
    }
    for (uint32_t i = 0; i < n; i++) {
        ip += fh4_uint(&p);
        int32_t state = (int32_t)fh4_uint(&p) - 1;
        /* before the first entry the piece is in no state */
        if (!i && ip != start) f->ips[f->ip_count++] = (struct eh_ip){ start, -1 };
        f->ips[f->ip_count++] = (struct eh_ip){ ip, state };
    }
}

/* the pieces' maps, one after another: by address, keeping the order of
 * entries for the same address */
static void sort_ips(struct eh_func *f)
{
    for (uint32_t i = 1; i < f->ip_count; i++) {
        struct eh_ip x = f->ips[i];
        uint32_t j = i;
        while (j > 0 && f->ips[j - 1].rva > x.rva) {
            f->ips[j] = f->ips[j - 1];
            j--;
        }
        f->ips[j] = x;
    }
}

/* the FH4 descriptor p, for the piece of code that starts at begin */
static struct eh_func *load_fh4(const uint8_t *p, uint64_t base, uint32_t begin)
{
    struct eh_func *f = xcalloc(1, sizeof *f);
    uint8_t h = *p++;
    if (h & FH4_BBT) fh4_uint(&p);
    int32_t unwind_map = (h & FH4_UNWIND_MAP) ? fh4_rva(&p) : 0;
    int32_t try_map = (h & FH4_TRY_MAP) ? fh4_rva(&p) : 0;
    int32_t ip_map = fh4_rva(&p);
    if (h & FH4_IS_CATCH) {
        f->is_catch = 1;
        f->frame_disp = (int32_t)fh4_uint(&p);
    }
    if (h & FH4_EHS) f->flags |= EHF_SYNC;
    if (h & FH4_NOEXCEPT) f->flags |= EHF_NOEXCEPT;

    /* address-to-state maps first: catch continuations count from the
     * function's start, which a split function's first map gives */
    uint32_t cap = 0, func_start = begin;
    if (h & FH4_IS_SEPARATED) {
        const uint8_t *q = at(base, ip_map);
        uint32_t n = q ? fh4_uint(&q) : 0;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t start = (uint32_t)fh4_rva(&q);
            int32_t map = fh4_rva(&q);
            if (!i) func_start = start;
            fh4_add_ips(f, &cap, base, map, start);
        }
        sort_ips(f);
    } else {
        fh4_add_ips(f, &cap, base, ip_map, begin);
    }

    /* each entry names the one after it by how far back it starts */
    const uint8_t *q = at(base, unwind_map);
    if (q) {
        const uint8_t *m = q;
        f->unwind_count = fh4_uint(&q);
        f->unwind = xcalloc(f->unwind_count, sizeof *f->unwind);
        uint32_t *off = xcalloc(f->unwind_count, sizeof *off), *back = xcalloc(f->unwind_count, sizeof *back);
        for (uint32_t i = 0; i < f->unwind_count; i++) {
            off[i] = (uint32_t)(q - m);
            uint32_t t = fh4_uint(&q);
            back[i] = t >> 2;
            f->unwind[i].kind = t & 3;
            if (f->unwind[i].kind != UW_NONE) f->unwind[i].action = at(base, fh4_rva(&q));
            if (f->unwind[i].kind == UW_DTOR_OBJ || f->unwind[i].kind == UW_DTOR_PTR)
                f->unwind[i].object = (int32_t)fh4_uint(&q);
        }
        for (uint32_t i = 0; i < f->unwind_count; i++) {
            f->unwind[i].prev = -1;
            if (!back[i] || back[i] > off[i]) continue;
            for (uint32_t j = i; j-- > 0;)
                if (off[j] == off[i] - back[i]) {
                    f->unwind[i].prev = (int32_t)j;
                    break;
                }
        }
        free(off);
        free(back);
    }

    q = at(base, try_map);
    if (q) {
        f->try_count = fh4_uint(&q);
        f->tries = xcalloc(f->try_count, sizeof *f->tries);
        for (uint32_t i = 0; i < f->try_count; i++) {
            struct eh_try *t = &f->tries[i];
            t->start = (int32_t)fh4_uint(&q);
            t->end = (int32_t)fh4_uint(&q);
            t->catch_high = (int32_t)fh4_uint(&q);
            const uint8_t *c = at(base, fh4_rva(&q));
            t->count = c ? fh4_uint(&c) : 0;
            t->catches = xcalloc(t->count, sizeof *t->catches);
            for (uint32_t j = 0; j < t->count; j++) {
                struct eh_catch *cb = &t->catches[j];
                uint8_t ch = *c++;
                if (ch & FH4_HANDLER_ADJECTIVES) cb->flags = fh4_uint(&c);
                if (ch & FH4_HANDLER_TYPE) cb->type = at(base, fh4_rva(&c));
                if (ch & FH4_HANDLER_OBJECT) cb->object = (int32_t)fh4_uint(&c);
                cb->handler_rva = (uint32_t)fh4_rva(&c);
                cb->handler = at(base, (int32_t)cb->handler_rva);
                cb->ncont = (ch >> 4) & 3;
                for (uint32_t k = 0; k < cb->ncont; k++)
                    cb->cont[k] = (ch & FH4_HANDLER_CONT_RVA) ? base + (uint32_t)fh4_rva(&c)
                                                              : base + func_start + fh4_uint(&c);
            }
        }
    }
    return f;
}

/* the tables for a function, read once */
static pthread_mutex_t funcs_lock = PTHREAD_MUTEX_INITIALIZER;
static struct eh_func *funcs[256];

static struct eh_func *get_func(const void *key, uint32_t begin, uint64_t base, int fh4)
{
    if (!key) return NULL;
    unsigned h = (unsigned)(((uintptr_t)key >> 3) ^ begin) & 255;
    pthread_mutex_lock(&funcs_lock);
    struct eh_func *f = funcs[h];
    while (f && (f->key != key || f->begin != begin)) f = f->next;
    if (!f) {
        f = fh4 ? load_fh4(key, base, begin) : load_fh3(key, base);
        if (f) {
            f->key = key;
            f->begin = begin;
            f->next = funcs[h];
            funcs[h] = f;
        }
    }
    pthread_mutex_unlock(&funcs_lock);
    return f;
}

/* ---- states ---- */

static int ip_to_state(const struct eh_func *f, uint64_t base, uint64_t pc)
{
    uint32_t ip = (uint32_t)(pc - base);
    int state = -1;
    for (uint32_t i = 0; i < f->ip_count; i++) {
        if (ip < f->ips[i].rva) break;
        state = f->ips[i].state;
    }
    return state;
}

/*
 * While a catch block runs, the function's own frame is in the state of
 * the try block's start, whatever its address says: FH3 keeps that state
 * in the frame (UnwindHelp), FH4 has no place for it there, so it is kept
 * here, for each such frame of the thread.
 */
struct help4_slot {
    uint64_t frame;
    int32_t state;
};
static __thread struct help4_slot help4[32];

static struct help4_slot *help4_find(uint64_t frame, int create)
{
    for (int i = 0; i < 32; i++)
        if (help4[i].frame == frame) return &help4[i];
    if (create)
        for (int i = 0; i < 32; i++)
            if (!help4[i].frame) {
                help4[i].frame = frame;
                help4[i].state = -2;
                return &help4[i];
            }
    return NULL;
}

static int32_t *help_slot(const struct eh_func *f, uint64_t frame, int create)
{
    if (f->unwind_help) return (int32_t *)(frame + f->unwind_help);
    struct help4_slot *s = help4_find(frame, create);
    return s ? &s->state : NULL;
}

/* the catch block is over: the state is the address's again */
static void help_done(const struct eh_func *f, uint64_t frame)
{
    if (f->unwind_help) {
        *(int32_t *)(frame + f->unwind_help) = -2;
        return;
    }
    struct help4_slot *s = help4_find(frame, 0);
    if (s) s->frame = 0;
}

static void call_funclet(void *f, uint64_t frame)
{
    ((void(WINAPI *)(uint64_t, uint64_t))f)(0, frame);
}

/* destroy what the states from `from` down to (not including) `to` made */
static int local_unwind(const struct eh_func *f, uint64_t frame, int from, int to)
{
    int state = from;
    while (state > to) {
        if (state < 0 || (uint32_t)state >= f->unwind_count) {
            fprintf(stderr, "winrun: C++ 예외 표가 손상되었습니다 (상태 %d)\n", state);
            crt_terminate();
        }
        const struct eh_unwind *u = &f->unwind[state];
        state = u->prev;
        switch (u->kind) {
        case UW_FUNCLET:
            call_funclet(u->action, frame);
            break;
        case UW_DTOR_OBJ:
            ((void(WINAPI *)(void *))u->action)((void *)(frame + u->object));
            break;
        case UW_DTOR_PTR:
            ((void(WINAPI *)(void *))u->action)(*(void **)(frame + u->object));
            break;
        }
    }
    return state;
}

/* the try block and catch block whose funclet starts at rva */
static const struct eh_catch *catch_funclet(const struct eh_func *f, uint32_t rva, const struct eh_try **tb_out)
{
    for (uint32_t i = 0; i < f->try_count; i++)
        for (uint32_t j = 0; j < f->tries[i].count; j++)
            if (f->tries[i].catches[j].handler_rva == rva) {
                *tb_out = &f->tries[i];
                return &f->tries[i].catches[j];
            }
    return NULL;
}

/* ---- matching a thrown object to a catch ---- */

static int catches_all(const struct eh_catch *cb)
{
    return !cb->type || !cb->type->mangled[0];
}

/* the form of the thrown object a catch takes, or NULL */
static const struct catchable_type *match(const struct cxx_exc *e, const struct eh_catch *cb)
{
    const struct type_info *want = cb->type;
    const struct catchable_types *t = at(e->base, e->info->catchable_types);
    for (uint32_t i = 0; t && i < t->count; i++) {
        const struct catchable_type *ct = at(e->base, t->types[i]);
        if (!ct) continue;
        const struct type_info *ti = at(e->base, ct->type);
        if (!ti || (ti != want && strcmp(ti->mangled, want->mangled))) continue;
        /* a const object is not caught by a non-const reference or pointer */
        if ((e->info->flags & TYPE_FLAG_CONST) && !(cb->flags & TYPE_FLAG_CONST)) continue;
        if ((e->info->flags & TYPE_FLAG_VOLATILE) && !(cb->flags & TYPE_FLAG_VOLATILE)) continue;
        return ct;
    }
    return NULL;
}

/* put the object into the catch's variable */
static void copy_to_catch(const struct cxx_exc *e, const struct catchable_type *ct, const struct eh_catch *cb,
                          uint64_t frame)
{
    if (catches_all(cb) || !cb->object) return;
    void **dest = (void **)(frame + cb->object);
    if (cb->flags & TYPE_FLAG_REFERENCE) {
        *dest = adjust(&ct->offsets, e->object);
    } else if (ct->flags & CLASS_IS_SIMPLE_TYPE) {
        memmove(dest, e->object, ct->size);
        if (ct->size == sizeof(void *)) *dest = adjust(&ct->offsets, *dest);   /* a pointer */
    } else {
        void *src = adjust(&ct->offsets, e->object);
        void *ctor = at(e->base, ct->copy_ctor);
        if (!ctor)
            memmove(dest, src, ct->size);
        else if (ct->flags & CLASS_HAS_VIRTUAL_BASE_CLASS)
            ((void(WINAPI *)(void *, void *, int))ctor)(dest, src, 1);
        else
            ((void(WINAPI *)(void *, void *))ctor)(dest, src);
    }
}

/* ---- running a catch block ---- */

enum {
    CC_CALLBACK,        /* call_catch_block */
    CC_FRAME,           /* the frame of the function the catch is in */
    CC_FUNC,            /* its tables */
    CC_TRY_START,       /* unwind the target frame down to this state */
    CC_RECORD,          /* the exception caught */
    CC_CATCH,           /* the catch block */
    CC_IN_PARENT,       /* the catch is in the function itself, not in another catch */
    CC_BASE,
    CC_COUNT
};

static WINAPI void *call_catch_block(struct exception_record *cons)
{
    uint64_t frame = cons->info[CC_FRAME];
    const struct eh_func *f = (const struct eh_func *)cons->info[CC_FUNC];
    const struct eh_catch *cb = (const struct eh_catch *)cons->info[CC_CATCH];
    const struct exception_record *rec = (const struct exception_record *)cons->info[CC_RECORD];
    struct running_catch r;
    memset(&r, 0, sizeof r);
    r.frame = frame;
    r.rec = *rec;
    r.rec.record = NULL;
    r.is_cxx = cxx_exc_of(rec, &r.exc);
    r.prev_exception = *crt___current_exception();
    r.prev_context = *crt___current_exception_context();
    *crt___current_exception() = &r.rec;
    r.next = running;
    running = &r;
    if (r.is_cxx && *crt___processing_throw() > 0) --*crt___processing_throw();

    void *go_on = ((void *(WINAPI *)(uint64_t, uint64_t))cb->handler)(0, frame);
    /* FH4 may keep the places to go on in the table; the funclet then
     * says which */
    if (cb->ncont && (uintptr_t)go_on < cb->ncont) go_on = (void *)cb->cont[(uintptr_t)go_on];

    end_catch(frame, NULL);
    /* back in the function: its state is again where its code is */
    if (cons->info[CC_IN_PARENT]) help_done(f, frame);
    return go_on;
}

/* the catch block cb of try block tb, found in the frame f describes:
 * unwind to it and run it */
static _Noreturn void begin_catch(struct exception_record *rec, const struct cxx_exc *e,
                                  const struct catchable_type *ct, struct dispatcher_context *dc,
                                  const struct eh_func *f, const struct eh_try *tb, const struct eh_catch *cb,
                                  uint64_t frame, uint64_t target, int in_parent)
{
    if (e && ct) copy_to_catch(e, ct, cb, frame);
    struct exception_record cons;
    memset(&cons, 0, sizeof cons);
    cons.code = STATUS_UNWIND_CONSOLIDATE;
    cons.flags = EH_NONCONTINUABLE;
    cons.nparams = CC_COUNT;
    cons.info[CC_CALLBACK] = (ULONG_PTR)call_catch_block;
    cons.info[CC_FRAME] = frame;
    cons.info[CC_FUNC] = (ULONG_PTR)f;
    cons.info[CC_TRY_START] = (ULONG_PTR)(intptr_t)tb->start;
    cons.info[CC_RECORD] = (ULONG_PTR)rec;
    cons.info[CC_CATCH] = (ULONG_PTR)cb;
    cons.info[CC_IN_PARENT] = in_parent;
    cons.info[CC_BASE] = dc->image_base;
    nt_RtlUnwindEx(target, dc->control_pc, &cons, 0, dc->context_record, dc->history_table);
    crt_terminate();
}

static int is_catch_consolidate(const struct exception_record *rec)
{
    return rec->code == STATUS_UNWIND_CONSOLIDATE && rec->nparams == CC_COUNT &&
           rec->info[CC_CALLBACK] == (ULONG_PTR)call_catch_block;
}

/* the C++ object an unwind is for, if any: a catch block it leaves
 * keeps its object alive if it is the one in flight */
static const void *in_flight(const struct exception_record *rec)
{
    struct cxx_exc e;
    if (is_catch_consolidate(rec)) rec = (const struct exception_record *)rec->info[CC_RECORD];
    return cxx_exc_of(rec, &e) ? e.object : NULL;
}

/* ---- the frame handler ---- */

static int frame_handler(struct exception_record *rec, uint64_t frame, struct dispatcher_context *dc,
                         const struct eh_func *f)
{
    uint64_t base = dc->image_base;
    if ((f->flags & EHF_SYNC) && rec->code != CXX_EXCEPTION && !is_catch_consolidate(rec) &&
        rec->code != STATUS_LONGJUMP)
        return ExceptionContinueSearch;

    /* in a catch funclet?  then the data is in the parent's frame */
    const struct eh_try *own_try = NULL;
    const struct eh_catch *own = dc->function_entry ? catch_funclet(f, dc->function_entry->begin, &own_try) : NULL;
    uint64_t parent = frame;
    if (own) parent = *(uint64_t *)(frame + (f->is_catch ? f->frame_disp : own->frame));
    int state = ip_to_state(f, base, dc->control_pc);

    if (rec->flags & (EH_UNWINDING | EH_EXIT_UNWIND)) {
        int to, target = rec->flags & EH_TARGET_UNWIND;
        if (target)
            to = is_catch_consolidate(rec) ? (int)(intptr_t)rec->info[CC_TRY_START]
                                           : ip_to_state(f, base, dc->target_ip);
        else
            to = own ? own_try->end : -1;
        if (own) {
            /* the catch block's own objects; the function's are its frame's */
            local_unwind(f, parent, state, to);
            if (!target) end_catch(parent, in_flight(rec));
        } else if (f->unwind_count) {
            int32_t *help = help_slot(f, frame, 0);
            if (help && *help != -2) state = *help;
            state = local_unwind(f, frame, state, to);
            if (target && is_catch_consolidate(rec)) {
                help = help_slot(f, frame, 1);
                if (help) *help = state;
            } else if (f->unwind_help) {
                *help_slot(f, frame, 0) = state;
            } else if (help) {
                help_done(f, frame);
            }
        }
        return ExceptionContinueSearch;
    }

    /* searching: a function whose catch block is running was searched as
     * that funclet, below */
    if (!own && frame_has_running_catch(frame)) return ExceptionContinueSearch;

    struct cxx_exc e;
    int is_cxx = cxx_exc_of(rec, &e);
    for (uint32_t i = 0; i < f->try_count; i++) {
        const struct eh_try *tb = &f->tries[i];
        if (state < tb->start || state > tb->end) continue;
        /* where the try block's code is, and so where its catch goes on:
         * in this catch funclet if the try is inside the catch, else in
         * the function itself */
        int inside = own && tb->start > own_try->end && tb->end <= own_try->catch_high;
        uint64_t target = inside ? frame : parent;
        for (uint32_t j = 0; j < tb->count; j++) {
            const struct eh_catch *cb = &tb->catches[j];
            if (is_cxx) {
                if (catches_all(cb)) begin_catch(rec, &e, NULL, dc, f, tb, cb, parent, target, !inside);
                const struct catchable_type *ct = match(&e, cb);
                if (ct) begin_catch(rec, &e, ct, dc, f, tb, cb, parent, target, !inside);
            } else if (catches_all(cb)) {
                /* /EHa: catch (...) takes structured exceptions too */
                begin_catch(rec, NULL, NULL, dc, f, tb, cb, parent, target, !inside);
            }
        }
    }
    if (is_cxx && (f->flags & EHF_NOEXCEPT)) {
        fprintf(stderr, "winrun: noexcept 함수에서 C++ 예외가 나가려 해서 끝냅니다\n");
        crt_terminate();
    }
    return ExceptionContinueSearch;
}

WINAPI int vcr___CxxFrameHandler3(struct exception_record *rec, uint64_t frame, struct context *ctx,
                                  struct dispatcher_context *dc)
{
    const void *d = at(dc->image_base, *(const int32_t *)dc->handler_data);
    const struct eh_func *f = get_func(d, 0, dc->image_base, 0);
    return f ? frame_handler(rec, frame, dc, f) : ExceptionContinueSearch;
}

WINAPI int vcr___CxxFrameHandler2(struct exception_record *rec, uint64_t frame, struct context *ctx,
                                  struct dispatcher_context *dc)
{
    return vcr___CxxFrameHandler3(rec, frame, ctx, dc);
}

WINAPI int vcr___CxxFrameHandler(struct exception_record *rec, uint64_t frame, struct context *ctx,
                                 struct dispatcher_context *dc)
{
    return vcr___CxxFrameHandler3(rec, frame, ctx, dc);
}

/* vcruntime140_1.dll */
WINAPI int vcr___CxxFrameHandler4(struct exception_record *rec, uint64_t frame, struct context *ctx,
                                  struct dispatcher_context *dc)
{
    const void *d = at(dc->image_base, *(const int32_t *)dc->handler_data);
    uint32_t begin = dc->function_entry ? dc->function_entry->begin : 0;
    const struct eh_func *f = get_func(d, begin, dc->image_base, 1);
    return f ? frame_handler(rec, frame, dc, f) : ExceptionContinueSearch;
}

/* hooks for debuggers, which Visual C++'s catch code calls */
WINAPI void vcr___NLG_Dispatch2(void) {}
WINAPI void vcr___NLG_Return2(void) {}

/* ---- throwing ---- */

void w64_cxx_throw_c(struct context *c, uint64_t *args);
void w64_cxx_throw_c(struct context *c, uint64_t *args)
{
    struct exception_record rec;
    memset(&rec, 0, sizeof rec);
    void *object = (void *)args[0];
    const struct throw_info *info = (const struct throw_info *)args[1];
    if (!info) {
        /* throw; - the exception of the innermost running catch block */
        struct running_catch *r = running;
        if (!r) {
            fprintf(stderr, "winrun: 처리 중인 C++ 예외가 없는데 다시 던졌습니다 (throw;)\n");
            crt_terminate();
        }
        rec = r->rec;
    } else {
        void *base = NULL;
        nt_RtlPcToFileHeader((void *)info, &base);
        rec.code = CXX_EXCEPTION;
        rec.flags = EH_NONCONTINUABLE;
        rec.nparams = 4;
        rec.info[0] = CXX_MAGIC_VC6;
        rec.info[1] = (ULONG_PTR)object;
        rec.info[2] = (ULONG_PTR)info;
        rec.info[3] = (ULONG_PTR)base;
    }
    rec.address = (void *)c->rip;
    rec.flags = EH_NONCONTINUABLE;
    ++*crt___processing_throw();
    w64_dispatch(&rec, c);
    crt_terminate();
}
CAPTURE_STUB(vcr__CxxThrowException, w64_cxx_throw_c);

WINAPI int vcr___uncaught_exceptions(void)
{
    return *crt___processing_throw();
}

WINAPI int vcr___uncaught_exception(void)
{
    return *crt___processing_throw() > 0;
}

WINAPI _Noreturn void vcr___std_terminate(void)
{
    crt_terminate();
}

WINAPI void vcr___DestructExceptionObject(struct exception_record *rec)
{
    struct cxx_exc e;
    if (rec && cxx_exc_of(rec, &e)) destroy_object(&e);
}

/* does the exception's object have the type? (std::exception_ptr) */
WINAPI int vcr__is_exception_typeof(const struct type_info *ti, struct exception_pointers *ep)
{
    struct cxx_exc e;
    if (!ep || !ep->rec || !cxx_exc_of(ep->rec, &e)) return 0;
    const struct catchable_types *t = at(e.base, e.info->catchable_types);
    for (uint32_t i = 0; t && i < t->count; i++) {
        const struct catchable_type *ct = at(e.base, t->types[i]);
        const struct type_info *cti = ct ? at(e.base, ct->type) : NULL;
        if (cti && (cti == ti || !strcmp(cti->mangled, ti->mangled))) return 1;
    }
    return 0;
}

WINAPI BOOL k32_InitializeCriticalSectionEx(void *c, DWORD spin, DWORD flags);
WINAPI BOOL vcr___vcrt_InitializeCriticalSectionEx(void *c, DWORD spin, DWORD flags)
{
    return k32_InitializeCriticalSectionEx(c, spin, flags);
}

WINAPI DWORD k32_GetModuleFileNameW(void *m, uint16_t *buf, DWORD n);
WINAPI void *k32_GetModuleHandleW(const uint16_t *name);
WINAPI void *k32_LoadLibraryExW(const uint16_t *name, HANDLE file, DWORD flags);

WINAPI DWORD vcr___vcrt_GetModuleFileNameW(void *m, uint16_t *buf, DWORD n)
{
    return k32_GetModuleFileNameW(m, buf, n);
}

WINAPI void *vcr___vcrt_GetModuleHandleW(const uint16_t *name)
{
    return k32_GetModuleHandleW(name);
}

WINAPI void *vcr___vcrt_LoadLibraryExW(const uint16_t *name, HANDLE file, DWORD flags)
{
    return k32_LoadLibraryExW(name, file, flags);
}

/* operator new, which msvcrt.dll exports (vcruntime programs have their own) */
WINAPI void *vcr__cxx_new(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, "winrun: operator new: 메모리가 부족합니다 (%zu바이트)\n", n);
        crt_terminate();
    }
    return p;
}

/* _set_se_translator: kept, but structured exceptions are not turned
 * into C++ ones */
static __thread void *se_translator;
WINAPI void *vcr__set_se_translator(void *f)
{
    void *old = se_translator;
    se_translator = f;
    return old;
}

/* ---- std::exception's data (what() and whether to free it) ---- */

struct std_exception_data {
    const char *what;
    char do_free;
};

WINAPI void vcr___std_exception_copy(const struct std_exception_data *from, struct std_exception_data *to)
{
    if (from->do_free && from->what) {
        char *s = strdup(from->what);
        to->what = s;
        to->do_free = s != NULL;
    } else {
        to->what = from->what;
        to->do_free = 0;
    }
}

WINAPI void vcr___std_exception_destroy(struct std_exception_data *d)
{
    if (d->do_free) free((void *)d->what);
    d->what = NULL;
    d->do_free = 0;
}

/* ---- type_info ---- */

struct type_info_node {
    void *memory;
    struct type_info_node *next;
};

/* turn a mangled type name into C++ ("class std::bad_cast") */
const char *w64_cxx_demangle(const char *mangled, char *buf, size_t n);
const char *w64_cxx_demangle(const char *m, char *buf, size_t n)
{
    static const struct {
        const char *code, *name;
    } simple[] = {
        {".H", "int"}, {".I", "unsigned int"}, {".J", "long"}, {".K", "unsigned long"},
        {".F", "short"}, {".G", "unsigned short"}, {".D", "char"}, {".C", "signed char"},
        {".E", "unsigned char"}, {".M", "float"}, {".N", "double"}, {".O", "long double"},
        {".X", "void"}, {"._J", "__int64"}, {"._K", "unsigned __int64"}, {"._N", "bool"},
        {"._W", "wchar_t"}, {".PEAD", "char *"}, {".PEBD", "char const *"}, {".PEA_W", "wchar_t *"},
        {".PEB_W", "wchar_t const *"}, {".PEAX", "void *"}, {".PEBX", "void const *"},
    };
    for (size_t i = 0; i < sizeof simple / sizeof simple[0]; i++)
        if (!strcmp(m, simple[i].code)) {
            snprintf(buf, n, "%s", simple[i].name);
            return buf;
        }
    const char *kind = NULL;
    if (!strncmp(m, ".?AV", 4)) kind = "class ";
    else if (!strncmp(m, ".?AU", 4)) kind = "struct ";
    else if (!strncmp(m, ".?AW4", 5)) kind = "enum ";
    if (!kind) {
        snprintf(buf, n, "%s", m);
        return buf;
    }
    /* Name@Space@Outer@@ -> Outer::Space::Name */
    const char *p = m + (kind[0] == 'e' ? 5 : 4);
    const char *parts[16];
    size_t lens[16], np = 0;
    while (*p && *p != '@' && np < 16) {
        const char *q = strchr(p, '@');
        if (!q) break;
        parts[np] = p;
        lens[np++] = q - p;
        p = q + 1;
    }
    size_t o = snprintf(buf, n, "%s", kind);
    for (size_t i = np; i-- > 0 && o < n;) {
        o += snprintf(buf + o, n - o, "%.*s%s", (int)lens[i], parts[i], i ? "::" : "");
    }
    if (!np) snprintf(buf, n, "%s", m);
    return buf;
}

static const char *type_info_name(struct type_info *ti)
{
    if (!ti->undecorated) {
        char buf[512];
        w64_cxx_demangle(ti->mangled, buf, sizeof buf);
        char *s = strdup(buf);
        /* another thread may have done it already */
        if (!__sync_bool_compare_and_swap(&ti->undecorated, NULL, s)) free(s);
    }
    return ti->undecorated;
}

/*
 * The __std_type_info_* functions are what the C++ library's inline
 * type_info members call, and they get a pointer to the data after the
 * vtable pointer (vcruntime's __std_type_info_data), not to the object.
 */
#define TI_OF_DATA(d) ((struct type_info *)((char *)(d) - offsetof(struct type_info, undecorated)))

WINAPI const char *vcr___std_type_info_name(void *data, struct type_info_node *node)
{
    return type_info_name(TI_OF_DATA(data));
}

WINAPI int vcr___std_type_info_compare(const void *da, const void *db)
{
    const struct type_info *a = TI_OF_DATA(da), *b = TI_OF_DATA(db);
    return a == b ? 0 : strcmp(a->mangled + 1, b->mangled + 1);
}

WINAPI size_t vcr___std_type_info_hash(const void *data)
{
    const struct type_info *ti = TI_OF_DATA(data);
    /* FNV-1a, as vcruntime */
    uint64_t h = 0xcbf29ce484222325ull;
    for (const char *p = ti->mangled + 1; *p; p++) h = (h ^ (uint8_t)*p) * 0x100000001b3ull;
    return h;
}

WINAPI void vcr___std_type_info_destroy_list(struct type_info_node *node)
{
    (void)node;     /* names are kept in the type_info itself */
}

/* the type_info vtable: a virtual destructor only */
static WINAPI void *type_info_deleting_dtor(struct type_info *ti, unsigned flags)
{
    if (ti->undecorated) free(ti->undecorated);
    ti->undecorated = NULL;
    if (flags & 1) free(ti);
    return ti;
}

/* ??_7type_info@@6B@, the vtable programs put in their type_info objects
 * (exports.c maps the mangled names to these): [-1] would be the RTTI
 * locator, [0] the virtual destructor */
__attribute__((used)) static const void *const type_info_vt[2] = {NULL, (void *)type_info_deleting_dtor};
__asm__(".globl vcr__type_info_vftable\n.set vcr__type_info_vftable, type_info_vt+8\n");
extern const void *const vcr__type_info_vftable[];
static const void *w64_type_info_vtable(void)
{
    return vcr__type_info_vftable;
}

WINAPI void vcr__type_info_dtor(struct type_info *ti)
{
    if (ti->undecorated) free(ti->undecorated);
    ti->undecorated = NULL;
}

WINAPI const char *vcr__type_info_name_node(struct type_info *ti, struct type_info_node *node)
{
    return type_info_name(ti);
}

WINAPI const char *vcr__type_info_raw_name(const struct type_info *ti)
{
    return ti->mangled;
}

WINAPI int vcr__type_info_before(const struct type_info *a, const struct type_info *b)
{
    return strcmp(a->mangled + 1, b->mangled + 1) < 0;
}

WINAPI int vcr__type_info_eq(const struct type_info *a, const struct type_info *b)
{
    return !strcmp(a->mangled + 1, b->mangled + 1);
}

WINAPI int vcr__type_info_ne(const struct type_info *a, const struct type_info *b)
{
    return !!strcmp(a->mangled + 1, b->mangled + 1);
}

/* ---- RTTI: typeid and dynamic_cast ---- */

struct object_locator {
    uint32_t signature;         /* 1: the RVAs below are from the image base */
    int32_t offset;             /* of the vtable's subobject in the complete object */
    int32_t cd_offset;          /* constructor displacement, for virtual bases */
    int32_t type;
    int32_t hierarchy;
    int32_t self;
};

struct hierarchy {
    uint32_t signature;
    uint32_t attributes;
    uint32_t count;
    int32_t bases;
};

struct base_class {
    int32_t type;
    uint32_t contained;
    struct this_offsets offsets;
    uint32_t attributes;
    int32_t hierarchy;
};

#define BCD_NOTVISIBLE 1
#define BCD_AMBIGUOUS 2


static const struct object_locator *locator(const void *obj, uint64_t *base)
{
    const struct object_locator *col = ((const struct object_locator *const *)*(const void *const *)obj)[-1];
    *base = col->signature ? (uint64_t)col - (uint32_t)col->self : 0;
    return col;
}

static char *complete_object(void *obj, const struct object_locator *col)
{
    char *p = (char *)obj - col->offset;
    if (col->cd_offset) p -= *(int32_t *)((char *)obj - col->cd_offset);
    return p;
}

/* these two throw, so they take their caller's registers, as a throw does */
uint64_t w64_rttypeid_c(struct context *c, uint64_t *args);
uint64_t w64_rttypeid_c(struct context *c, uint64_t *args)
{
    void *obj = (void *)args[0];
    if (!obj) w64_cxx_throw_std(c, CXX_BAD_TYPEID, "Attempted a typeid of nullptr pointer!", 0);
    uint64_t base;
    const struct object_locator *col = locator(obj, &base);
    return (uint64_t)at(base, col->type);
}
CAPTURE_STUB(vcr___RTtypeid, w64_rttypeid_c);

WINAPI void *vcr___RTCastToVoid(void *obj)
{
    if (!obj) return NULL;
    uint64_t base;
    return complete_object(obj, locator(obj, &base));
}

/* __RTDynamicCast(object, vfdelta, source type, target type, is a reference) */
uint64_t w64_rtdyncast_c(struct context *c, uint64_t *args);
uint64_t w64_rtdyncast_c(struct context *c, uint64_t *args)
{
    void *obj = (void *)args[0];
    int32_t vfdelta32 = (int32_t)args[1];
    void *dst_type = (void *)args[3];
    int is_reference = (int)args[4];
    if (!obj) return 0;
    char *vfptr_owner = (char *)obj + (int32_t)vfdelta32;
    uint64_t base;
    const struct object_locator *col = locator(vfptr_owner, &base);
    char *complete = complete_object(vfptr_owner, col);
    const struct hierarchy *h = at(base, col->hierarchy);
    const int32_t *bases = h ? at(base, h->bases) : NULL;
    const struct type_info *want = dst_type;
    void *ret = NULL;
    for (uint32_t i = 0; bases && i < h->count; i++) {
        const struct base_class *bc = at(base, bases[i]);
        const struct type_info *ti = at(base, bc->type);
        if (!ti || strcmp(ti->mangled, want->mangled)) continue;
        if (i && (bc->attributes & (BCD_NOTVISIBLE | BCD_AMBIGUOUS))) break;
        ret = adjust(&bc->offsets, complete);
        break;
    }
    if (!ret && is_reference) w64_cxx_throw_std(c, CXX_BAD_CAST, "Bad dynamic_cast!", 0);
    return (uint64_t)ret;
}
CAPTURE_STUB(vcr___RTDynamicCast, w64_rtdyncast_c);

/* ---- the exceptions winrun's own runtime throws ----
 *
 * std::bad_cast and std::bad_typeid from dynamic_cast and typeid here,
 * and msvcp's (std::length_error from _Xlength_error and the like, the old
 * strings' throws, ios_base::failure): thrown as the compiler's own throw
 * would, an object whose vtable has a destructor, what() and an RTTI
 * locator, and the ThrowInfo that lists the classes a catch may take it
 * as (the class, its bases, std::exception) by the names Visual C++ gives
 * them, so the program's catch (const std::exception &) finds it.  On x64
 * the throw info's RVAs are from the base the record carries: here `rt`
 * itself, which holds every structure they lead to. */

/* the classes as the compiler would lay them out: a vtable pointer,
 * std::exception's data, and system_error's error_code (its value; no
 * category) */
struct std_exception {
    const void *const *vtable;
    struct std_exception_data data;
    int32_t code;
    const void *category;
};

#define CXX_NCLASS 5

/* each kind's class and its bases, most derived first */
static const char *const kinds[CXX_NKINDS][CXX_NCLASS] = {
    [CXX_BAD_ALLOC] = { "bad_alloc", "exception" },
    [CXX_LENGTH] = { "length_error", "logic_error", "exception" },
    [CXX_OUT_OF_RANGE] = { "out_of_range", "logic_error", "exception" },
    [CXX_INVALID_ARG] = { "invalid_argument", "logic_error", "exception" },
    [CXX_OVERFLOW] = { "overflow_error", "runtime_error", "exception" },
    [CXX_RUNTIME] = { "runtime_error", "exception" },
    [CXX_BAD_FUNCTION_CALL] = { "bad_function_call", "exception" },
    [CXX_SYSTEM] = { "system_error", "_System_error", "runtime_error", "exception" },
    [CXX_BAD_CAST] = { "bad_cast", "exception" },
    [CXX_BAD_TYPEID] = { "bad_typeid", "exception" },
    [CXX_REGEX] = { "regex_error", "runtime_error", "exception" },
    [CXX_FAILURE] = { "failure@ios_base", "system_error", "_System_error", "runtime_error", "exception" },
};

/* a class's size, for a catch that takes a copy */
static uint32_t class_size(const char *name)
{
    if (strstr(name, "system_error") || strstr(name, "failure")) return 40;
    if (!strcmp(name, "regex_error")) return 32;
    return 24;
}

static WINAPI void *exc_deleting_dtor(struct std_exception *e, unsigned flags);
static WINAPI const char *exc_what(const struct std_exception *e);
static WINAPI void exc_dtor(struct std_exception *e);

struct rt_type {
    const void *vtable;
    char *undecorated;
    char mangled[40];
};

static struct rt {
    uint64_t align;                             /* no structure at RVA 0, which means none */
    struct rt_type td[CXX_NKINDS][CXX_NCLASS];
    struct catchable_type ct[CXX_NKINDS][CXX_NCLASS];
    struct {
        uint32_t count;
        int32_t types[CXX_NCLASS];
    } cta[CXX_NKINDS];
    struct throw_info ti[CXX_NKINDS];
    struct object_locator col[CXX_NKINDS];
    struct hierarchy h[CXX_NKINDS];
    struct base_class bc[CXX_NKINDS][CXX_NCLASS];
    int32_t bca[CXX_NKINDS][CXX_NCLASS];
    const void *vt[CXX_NKINDS][3];              /* [0] is the locator */
} rt;

#define RVA(p) ((int32_t)((const char *)(p) - (const char *)&rt))

static pthread_once_t rt_once = PTHREAD_ONCE_INIT;

static void rt_init(void)
{
    const void *ti_vt = w64_type_info_vtable();
    for (int k = 0; k < CXX_NKINDS; k++) {
        int n = 0;
        while (n < CXX_NCLASS && kinds[k][n]) n++;
        rt.cta[k].count = (uint32_t)n;
        for (int i = 0; i < n; i++) {
            struct rt_type *t = &rt.td[k][i];
            t->vtable = ti_vt;
            snprintf(t->mangled, sizeof t->mangled, ".?AV%s@std@@", kinds[k][i]);
            /* no copy constructor: a copy is made byte for byte, and what()
             * is never the object's to free */
            rt.ct[k][i] = (struct catchable_type){.type = RVA(t), .offsets = {0, -1, 0},
                                                  .size = class_size(kinds[k][i])};
            rt.cta[k].types[i] = RVA(&rt.ct[k][i]);
            /* RTTI, for typeid(e) and dynamic_cast on the caught object */
            rt.bc[k][i] = (struct base_class){.type = RVA(t), .contained = (uint32_t)(n - 1 - i),
                                              .offsets = {0, -1, 0}};
            rt.bca[k][i] = RVA(&rt.bc[k][i]);
        }
        rt.ti[k] = (struct throw_info){.catchable_types = RVA(&rt.cta[k])};
        rt.h[k] = (struct hierarchy){.count = (uint32_t)n, .bases = RVA(rt.bca[k])};
        rt.col[k] = (struct object_locator){1, 0, 0, RVA(&rt.td[k][0]), RVA(&rt.h[k]), RVA(&rt.col[k])};
        rt.vt[k][0] = &rt.col[k];
        rt.vt[k][1] = (void *)exc_deleting_dtor;
        rt.vt[k][2] = (void *)exc_what;
    }
}

static WINAPI void exc_dtor(struct std_exception *e)
{
    vcr___std_exception_destroy(&e->data);
}

static WINAPI void *exc_deleting_dtor(struct std_exception *e, unsigned flags)
{
    exc_dtor(e);
    if (flags & 1) free(e);
    return e;
}

static WINAPI const char *exc_what(const struct std_exception *e)
{
    return e->data.what ? e->data.what : "Unknown exception";
}

/* the thrown objects: a few for each thread, as a throw from inside a
 * catch block still needs the one being handled */
static __thread struct std_exception thrown[8];
static __thread unsigned next_thrown;

/* throw one, with a what() that needs no freeing, from the registers c of
 * the Windows code that called winrun; the object goes through the
 * dispatch like any other, with rt as its "module" */
_Noreturn void w64_cxx_throw_std(struct context *c, int kind, const char *what, int code)
{
    pthread_once(&rt_once, rt_init);
    if (kind < 0 || kind >= CXX_NKINDS) kind = CXX_RUNTIME;
    struct std_exception *obj = &thrown[next_thrown++ & 7];
    memset(obj, 0, sizeof *obj);
    obj->vtable = &rt.vt[kind][1];
    obj->data.what = what;
    obj->code = code;
    struct exception_record rec;
    memset(&rec, 0, sizeof rec);
    rec.code = CXX_EXCEPTION;
    rec.flags = EH_NONCONTINUABLE;
    rec.address = (void *)c->rip;
    rec.nparams = 4;
    rec.info[0] = CXX_MAGIC_VC6;
    rec.info[1] = (ULONG_PTR)obj;
    rec.info[2] = (ULONG_PTR)&rt.ti[kind];
    rec.info[3] = (ULONG_PTR)&rt;
    ++*crt___processing_throw();
    w64_dispatch(&rec, c);
    crt_terminate();
}

/* ---- throwing from deep inside winrun ----
 *
 * A throw needs the registers of the Windows code that called winrun, as
 * the walk to its catch starts there (winrun's own frames have no unwind
 * information).  The entries that may throw from inside (msvcp's strings
 * and iostreams) are reached through a guard: a few bytes that keep the
 * caller's return address, stack pointer and nonvolatile registers in a
 * per-thread stack of records, call the function with the arguments where
 * they were (the return address is moved off the stack and the call puts
 * one back in its place), and return to the caller.  A throw takes the
 * innermost record above it; the frames below that are left, like any
 * frames a throw passes. */

struct guard {
    uint64_t rip, rsp, rbx, rbp, rsi, rdi, r12, r13, r14, r15;
    struct m128 xmm[10];
};
_Static_assert(sizeof(struct guard) == 240, "the guard's record, as the code below has it");

#define GUARD_MAX 64
__thread struct guard w64_guards[GUARD_MAX];
__thread uint64_t w64_guard_depth;

/* r11: the function.  Its return finds its own record by the stack
 * pointer, which is the same as at the call, past any record a throw or
 * a jump out of a callback left behind. */
__asm__(".text\n"
        ".globl w64_guard_entry\n"
        "w64_guard_entry:\n"
        "    mov %fs:w64_guard_depth@tpoff, %rax\n"
        "    cmp $64, %rax\n"
        "    jae 2f\n"
        "    incq %fs:w64_guard_depth@tpoff\n"
        "    imul $240, %rax, %rax\n"
        "    popq %fs:w64_guards@tpoff(%rax)\n"
        "    mov %rsp, %fs:w64_guards@tpoff+8(%rax)\n"
        "    mov %rbx, %fs:w64_guards@tpoff+16(%rax)\n"
        "    mov %rbp, %fs:w64_guards@tpoff+24(%rax)\n"
        "    mov %rsi, %fs:w64_guards@tpoff+32(%rax)\n"
        "    mov %rdi, %fs:w64_guards@tpoff+40(%rax)\n"
        "    mov %r12, %fs:w64_guards@tpoff+48(%rax)\n"
        "    mov %r13, %fs:w64_guards@tpoff+56(%rax)\n"
        "    mov %r14, %fs:w64_guards@tpoff+64(%rax)\n"
        "    mov %r15, %fs:w64_guards@tpoff+72(%rax)\n"
        "    movdqu %xmm6, %fs:w64_guards@tpoff+80(%rax)\n"
        "    movdqu %xmm7, %fs:w64_guards@tpoff+96(%rax)\n"
        "    movdqu %xmm8, %fs:w64_guards@tpoff+112(%rax)\n"
        "    movdqu %xmm9, %fs:w64_guards@tpoff+128(%rax)\n"
        "    movdqu %xmm10, %fs:w64_guards@tpoff+144(%rax)\n"
        "    movdqu %xmm11, %fs:w64_guards@tpoff+160(%rax)\n"
        "    movdqu %xmm12, %fs:w64_guards@tpoff+176(%rax)\n"
        "    movdqu %xmm13, %fs:w64_guards@tpoff+192(%rax)\n"
        "    movdqu %xmm14, %fs:w64_guards@tpoff+208(%rax)\n"
        "    movdqu %xmm15, %fs:w64_guards@tpoff+224(%rax)\n"
        "    call *%r11\n"
        "1:  mov %fs:w64_guard_depth@tpoff, %r11\n"
        "    test %r11, %r11\n"
        "    jz 3f\n"
        "    dec %r11\n"
        "    mov %r11, %fs:w64_guard_depth@tpoff\n"
        "    imul $240, %r11, %r11\n"
        "    cmp %fs:w64_guards@tpoff+8(%r11), %rsp\n"
        "    jne 1b\n"
        "    jmp *%fs:w64_guards@tpoff(%r11)\n"
        "3:  ud2\n"
        /* too deep to keep (callbacks into winrun 64 deep): the function
         * alone, unguarded */
        "2:  jmp *%r11\n");
void w64_guard_entry(void);

static pthread_mutex_t guard_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    void *fn;
    uint8_t *stub;
} guarded[4096];
static uint8_t *guard_page, *guard_next;

/* the guard for fn (one for each function, made once) */
void *w64_cxx_guard(void *fn)
{
    if (!fn) return NULL;
    uint64_t h = ((uint64_t)fn >> 4) * 0x9e3779b97f4a7c15ull;
    pthread_mutex_lock(&guard_lock);
    size_t n = sizeof guarded / sizeof *guarded, i = (size_t)(h >> 52) % n;
    for (size_t tries = 0; tries < n; tries++, i = (i + 1) % n) {
        if (guarded[i].fn == fn) break;
        if (guarded[i].fn) continue;
        if (!guard_page || guard_next + 32 > guard_page + 65536) {
            guard_page = mmap(NULL, 65536, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (guard_page == MAP_FAILED) w64_die("호출 연결부를 만들 메모리가 없습니다", "no memory for call stubs");
            guard_next = guard_page;
        }
        uint8_t *p = guard_next;
        guard_next += 32;
        uint64_t f = (uint64_t)fn, e = (uint64_t)w64_guard_entry;
        p[0] = 0x49, p[1] = 0xbb;                   /* mov $fn,%r11 */
        memcpy(p + 2, &f, 8);
        p[10] = 0x48, p[11] = 0xb8;                 /* mov $w64_guard_entry,%rax */
        memcpy(p + 12, &e, 8);
        p[20] = 0xff, p[21] = 0xe0;                 /* jmp *%rax */
        guarded[i].fn = fn;
        guarded[i].stub = p;
        break;
    }
    void *stub = guarded[i].fn == fn ? guarded[i].stub : fn;
    pthread_mutex_unlock(&guard_lock);
    return stub;
}

/* throw from inside winrun to the guarded caller; returns only if there
 * is none (the function was not reached through a guard) */
void w64_cxx_throw_here(int kind, const char *what, int code)
{
    uint64_t sp = (uint64_t)__builtin_frame_address(0);
    uint64_t d = w64_guard_depth;
    if (d > GUARD_MAX) d = GUARD_MAX;
    while (d && w64_guards[d - 1].rsp <= sp) d--;       /* left behind by a jump */
    if (!d) return;
    const struct guard *g = &w64_guards[d - 1];
    /* a call from winrun itself (a vtable it calls through): no walk passes it */
    if (!w64_module_at((const void *)g->rip)) return;
    struct context c;
    k32_RtlCaptureContext(&c);
    c.rip = g->rip;
    c.rsp = g->rsp;
    c.rbx = g->rbx;
    c.rbp = g->rbp;
    c.rsi = g->rsi;
    c.rdi = g->rdi;
    c.r12 = g->r12;
    c.r13 = g->r13;
    c.r14 = g->r14;
    c.r15 = g->r15;
    for (int i = 0; i < 10; i++) *CTX_XMM(&c, 6 + i) = g->xmm[i];
    w64_guard_depth = d - 1;            /* its call never returns */
    w64_cxx_throw_std(&c, kind, what, code);
}

/* __AdjustPointer: a pointer to an object, moved to the base class part
 * the offsets name (the compiler's code for a catch by base class) */
WINAPI void *vcr___AdjustPointer(void *object, const struct this_offsets *o)
{
    return adjust(o, object);
}
