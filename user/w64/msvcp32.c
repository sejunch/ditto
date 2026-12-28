/*
 * msvcp32.c: the C++ runtime for 32-bit programs: msvcp100 to msvcp140's
 * functions (msvcp.c has their core), and the run-time type information
 * of vcruntime140 and msvcrt (type_info, typeid, dynamic_cast).
 *
 * pe32.c passes the calls by the signatures here.  Member functions are
 * __thiscall on x86: the object comes in ecx, which the call layer does
 * not keep, so each is reached through a few bytes of 32-bit code that
 * push ecx under the return address and go on into an ordinary stdcall
 * stub (the stub then pops the object with the arguments, as the member
 * function would have popped the arguments).  Those, and type_info's
 * vtable, a program imports as addresses (msvcp32_native).
 *
 * The exceptions msvcp throws (std::length_error from _Xlength_error and
 * the like, std::bad_cast from a dynamic_cast) are thrown as the
 * compiler's own throw would: an object below 4 GiB whose vtable has a
 * 32-bit destructor and what() and an RTTI locator, and the ThrowInfo
 * that lists the classes a catch may take it as (the class, its bases,
 * std::exception), by the type names Visual C++ gives them, so the
 * program's catch (const std::exception &) finds it.
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "msvcp.h"
#include "pe32.h"
#include "w64.h"

#define W __attribute__((ms_abi))

void *h32_alloc(size_t n, int zero);
void h32_free(void *p);
const char *w64_cxx_demangle(const char *mangled, char *buf, size_t n);   /* cxx.c */

static void *p32(uint64_t v) { return (void *)(uintptr_t)(uint32_t)v; }
static uint32_t a32(const void *p) { return (uint32_t)(uintptr_t)p; }
static HANDLE h32(uint64_t v) { return (HANDLE)(intptr_t)(int32_t)(uint32_t)v; }

/* a copy below 4 GiB of a string kept for good, one per string */
static pthread_mutex_t keep_lock = PTHREAD_MUTEX_INITIALIZER;
static struct kept { const char *from; char *at; struct kept *next; } *kept;

static uint32_t keep(const char *s)
{
    pthread_mutex_lock(&keep_lock);
    struct kept *k = kept;
    while (k && k->from != s) k = k->next;
    if (!k && (k = malloc(sizeof *k))) {
        size_t n = strlen(s) + 1;
        k->from = s;
        k->at = h32_alloc(n, 0);
        if (k->at) memcpy(k->at, s, n);
        k->next = kept;
        kept = k;
    }
    pthread_mutex_unlock(&keep_lock);
    return k ? a32(k->at) : 0;
}

/* ---- the C machinery (msvcp.c), on the program's 32-bit objects ---- */

#define PS 4

static uint32_t W m_init_in_situ(uint64_t m, uint64_t type) { msvcp_mtx_init(p32(m), (int)type, PS); return 0; }
static uint32_t W m_nothing(uint64_t a) { return 0; }

static uint32_t W m_init(uint64_t out, uint64_t type)
{
    uint8_t *m = h32_alloc(48, 1);
    *(uint32_t *)p32(out) = a32(m);
    if (!m) return MSVCP_THRD_NOMEM;
    msvcp_mtx_init(m, (int)type, PS);
    return MSVCP_THRD_SUCCESS;
}

static uint32_t W m_free(uint64_t p) { h32_free(p32(p)); return 0; }
static uint32_t W m_lock(uint64_t m) { return (uint32_t)msvcp_mtx_lock(p32(m), PS); }
static uint32_t W m_trylock(uint64_t m) { return (uint32_t)msvcp_mtx_trylock(p32(m), PS); }
static uint32_t W m_timedlock(uint64_t m, uint64_t xt)
{
    return (uint32_t)msvcp_mtx_timedlock(p32(m), PS, msvcp_xtime_ms_from_now(p32(xt)));
}
static uint32_t W m_unlock(uint64_t m) { return (uint32_t)msvcp_mtx_unlock(p32(m), PS); }
static uint32_t W m_current_owns(uint64_t m) { return (uint32_t)msvcp_mtx_current_owns(p32(m), PS); }
static uint32_t W m_clear_owner(uint64_t m) { msvcp_mtx_set_owner(p32(m), PS, 0); return 0; }
static uint32_t W m_reset_owner(uint64_t m) { msvcp_mtx_set_owner(p32(m), PS, 1); return 0; }

static uint32_t W c_init_in_situ(uint64_t c) { memset(p32(c), 0, PS + 4); return 0; }

static uint32_t W c_init(uint64_t out)
{
    void *c = h32_alloc(40, 1);
    *(uint32_t *)p32(out) = a32(c);
    return c ? MSVCP_THRD_SUCCESS : MSVCP_THRD_NOMEM;
}

static uint32_t W c_wait(uint64_t c, uint64_t m) { return (uint32_t)msvcp_cnd_wait(p32(c), p32(m), PS, -1); }
static uint32_t W c_timedwait(uint64_t c, uint64_t m, uint64_t xt)
{
    return (uint32_t)msvcp_cnd_wait(p32(c), p32(m), PS, msvcp_xtime_ms_from_now(p32(xt)));
}
static uint32_t W c_timedwait_for(uint64_t c, uint64_t m, uint64_t ms)
{
    return (uint32_t)msvcp_cnd_wait(p32(c), p32(m), PS, (long)(uint32_t)ms);
}
static uint32_t W c_signal(uint64_t c) { return (uint32_t)msvcp_cnd_wake(p32(c), PS, 0); }
static uint32_t W c_broadcast(uint64_t c) { return (uint32_t)msvcp_cnd_wake(p32(c), PS, 1); }
static uint32_t W c_nothing3(uint64_t a, uint64_t b, uint64_t c) { return 0; }
static uint32_t W c_nothing0(void) { return 0; }

/* _Thrd_t by value: its handle and its id, then the result's address */
static uint32_t W t_join(uint64_t h, uint64_t id, uint64_t res) { return (uint32_t)msvcp_thrd_join(h32(h), (int *)p32(res)); }
static uint32_t W t_detach(uint64_t h, uint64_t id) { return (uint32_t)msvcp_thrd_detach(h32(h)); }
static uint32_t W t_id(void);
static uint32_t W t_yield(void) { msvcp_yield(); return 0; }
static uint32_t W t_sleep(uint64_t xt) { msvcp_sleep_ms(msvcp_xtime_ms_from_now(p32(xt))); return 0; }
static uint32_t W t_sleep_for(uint64_t ms) { msvcp_sleep_ms((long)(uint32_t)ms); return 0; }
static uint32_t W t_concurrency(void) { return msvcp_hardware_concurrency(); }

WINAPI DWORD k32_GetCurrentThreadId(void);
static uint32_t W t_id(void) { return k32_GetCurrentThreadId(); }

/* 64-bit results: edx:eax */
static uint64_t W q_perf_counter(void) { return (uint64_t)msvcp_perf_counter(); }
static uint64_t W q_perf_frequency(void) { return (uint64_t)msvcp_perf_frequency(); }
static uint64_t W x_ticks(void) { return (uint64_t)msvcp_xtime_ticks(); }
static uint32_t W x_diff(uint64_t xt) { return (uint32_t)msvcp_xtime_ms_from_now(p32(xt)); }
static uint32_t W x_diff2(uint64_t a, uint64_t b) { return (uint32_t)msvcp_xtime_diff_ms(p32(a), p32(b)); }
static uint32_t W x_get(uint64_t xt, uint64_t base) { return (uint32_t)msvcp_xtime_fill(p32(xt), (int)base); }

/* std::_Lockit */
static uint32_t W l_ctor_kind(uint64_t kind) { msvcp_lockit((int)kind, 1); return 0; }
static uint32_t W l_dtor_kind(uint64_t kind) { msvcp_lockit((int)kind, 0); return 0; }
static uint32_t W l_ctor_at(uint64_t self, uint64_t kind)
{
    *(int32_t *)p32(self) = (int32_t)kind;
    msvcp_lockit((int)kind, 1);
    return (uint32_t)self;
}
static uint32_t W l_ctor_at0(uint64_t self) { return l_ctor_at(self, 0); }
static uint32_t W l_dtor_at(uint64_t self) { msvcp_lockit(*(int32_t *)p32(self), 0); return 0; }

static uint32_t W s_winerror_map(uint64_t e) { return (uint32_t)msvcp_winerror_map((int)e); }
static uint32_t W s_syserror_map(uint64_t e) { return keep(msvcp_syserror_map((int)e)); }
static uint32_t W s_random_device(void) { return msvcp_random_device(); }

/* ---- the exceptions it throws ---- */

enum {
    K_BAD_ALLOC, K_LENGTH, K_OUT_OF_RANGE, K_INVALID_ARG, K_OVERFLOW, K_RUNTIME, K_BAD_FUNCTION_CALL,
    K_SYSTEM, K_BAD_CAST, K_BAD_TYPEID, K_REGEX, K_FAILURE, NKINDS
};

/* each class and its bases, most derived first */
static const char *const kinds[NKINDS][5] = {
    { "bad_alloc", "exception" },
    { "length_error", "logic_error", "exception" },
    { "out_of_range", "logic_error", "exception" },
    { "invalid_argument", "logic_error", "exception" },
    { "overflow_error", "runtime_error", "exception" },
    { "runtime_error", "exception" },
    { "bad_function_call", "exception" },
    { "system_error", "_System_error", "runtime_error", "exception" },
    { "bad_cast", "exception" },
    { "bad_typeid", "exception" },
    { "regex_error", "runtime_error", "exception" },
    { "failure@ios_base", "system_error", "_System_error", "runtime_error", "exception" },
};

/* x86 layouts: TypeDescriptor { vftable, spare, name }, CatchableType,
 * CatchableTypeArray, ThrowInfo; the RTTI locator, hierarchy and base
 * class descriptors (all with plain addresses, not RVAs) */
struct td32 { uint32_t vft, spare; char name[40]; };
struct ct32 { uint32_t props, type; int32_t mdisp, pdisp, vdisp; uint32_t size, copy; };
struct ti32 { uint32_t attrs, unwind, compat, types; };
struct col32 { uint32_t sig; int32_t offset, cd_offset; uint32_t type, hierarchy; };
struct chd32 { uint32_t sig, attrs, count, bases; };
struct bcd32 { uint32_t type, contained; int32_t mdisp, pdisp, vdisp; uint32_t attrs, hierarchy; };

#define BCD_HASPCHD 0x40

static struct rt32 {
    struct td32 td[NKINDS][5];
    struct ct32 ct[NKINDS][5];
    uint32_t cta[NKINDS][6];                    /* the count, then the catchable types */
    struct ti32 ti[NKINDS];
    struct col32 col[NKINDS];
    struct chd32 chd[NKINDS];
    struct bcd32 bcd[NKINDS][5];
    uint32_t bca[NKINDS][5];
    uint32_t vt[NKINDS][3];                     /* [0] the locator, then the destructor and what() */
    uint32_t ti_vt[2];                          /* type_info's: [0] no locator, its destructor */
    uint8_t code[64];
    char unknown[20];
} *rt;
static pthread_once_t rt_once = PTHREAD_ONCE_INIT;

#define CODE_DTOR 0             /* the scalar deleting destructor: nothing to free (thiscall, one argument) */
#define CODE_WHAT 8             /* what(): the message, or "Unknown exception" */
#define CODE_RET 24             /* ??1type_info: a non-virtual destructor with nothing to do */

static void rt_init(void)
{
    struct rt32 *r = h32_alloc(sizeof *r, 1);
    if (!r) return;
    strcpy(r->unknown, "Unknown exception");
    static const uint8_t dtor[] = { 0x89, 0xc8, 0xc2, 0x04, 0x00 };          /* mov eax,ecx; ret 4 */
    uint8_t what[] = { 0x8b, 0x41, 0x04, 0x85, 0xc0, 0x75, 0x05,            /* mov eax,[ecx+4]; test; jnz +5 */
                       0xb8, 0, 0, 0, 0, 0xc3 };                             /* mov eax, unknown; ret */
    uint32_t u = a32(r->unknown);
    memcpy(what + 8, &u, 4);
    memcpy(r->code + CODE_DTOR, dtor, sizeof dtor);
    memcpy(r->code + CODE_WHAT, what, sizeof what);
    r->code[CODE_RET] = 0xc3;
    r->ti_vt[0] = 0;
    r->ti_vt[1] = a32(r->code + CODE_DTOR);
    for (int k = 0; k < NKINDS; k++) {
        int n = 0;
        while (n < 5 && kinds[k][n]) n++;
        r->cta[k][0] = (uint32_t)n;
        for (int i = 0; i < n; i++) {
            struct td32 *t = &r->td[k][i];
            t->vft = a32(&r->ti_vt[1]);
            snprintf(t->name, sizeof t->name, ".?AV%s@std@@", kinds[k][i]);
            r->ct[k][i] = (struct ct32){ 0, a32(t), 0, -1, 0, 12, 0 };    /* copied byte for byte */
            r->cta[k][1 + i] = a32(&r->ct[k][i]);
            r->bcd[k][i] = (struct bcd32){ a32(t), (uint32_t)(n - 1 - i), 0, -1, 0, BCD_HASPCHD, a32(&r->chd[k]) };
            r->bca[k][i] = a32(&r->bcd[k][i]);
        }
        r->ti[k] = (struct ti32){ 0, 0, 0, a32(r->cta[k]) };
        r->chd[k] = (struct chd32){ 0, 0, (uint32_t)n, a32(r->bca[k]) };
        r->col[k] = (struct col32){ 0, 0, 0, a32(&r->td[k][0]), a32(&r->chd[k]) };
        r->vt[k][0] = a32(&r->col[k]);
        r->vt[k][1] = a32(r->code + CODE_DTOR);
        r->vt[k][2] = a32(r->code + CODE_WHAT);
    }
    rt = r;
}

static struct rt32 *rt32(void)
{
    pthread_once(&rt_once, rt_init);
    if (!rt) w64_die("32비트 C++ 예외에 쓸 메모리가 없습니다", "no memory for 32-bit C++ exceptions");
    return rt;
}

/* the thrown objects: a few for each thread, as a throw from inside a
 * catch block still needs the one being handled */
static __thread uint32_t *objs;
static __thread int next_obj;

static _Noreturn void throw32(int kind, const char *what)
{
    struct rt32 *r = rt32();
    if (!objs) objs = h32_alloc(8 * 16, 1);
    if (!objs) w64_die("32비트 C++ 예외에 쓸 메모리가 없습니다", "no memory for 32-bit C++ exceptions");
    uint32_t *o = objs + 4 * (next_obj++ & 7);
    o[0] = a32(&r->vt[kind][1]);
    o[1] = what ? ((uintptr_t)what >> 32 ? keep(what) : a32(what)) : 0;
    o[2] = 0;                           /* _DoFree: the words are not the object's */
    pe32_cxx_throw(a32(o), a32(&r->ti[kind]));
}

static uint32_t W x_bad_alloc(void) { throw32(K_BAD_ALLOC, "bad allocation"); }
static uint32_t W x_length_error(uint64_t s) { throw32(K_LENGTH, p32(s)); }
static uint32_t W x_out_of_range(uint64_t s) { throw32(K_OUT_OF_RANGE, p32(s)); }
static uint32_t W x_invalid_argument(uint64_t s) { throw32(K_INVALID_ARG, p32(s)); }
static uint32_t W x_overflow_error(uint64_t s) { throw32(K_OVERFLOW, p32(s)); }
static uint32_t W x_runtime_error(uint64_t s) { throw32(K_RUNTIME, p32(s)); }
static uint32_t W x_bad_function_call(void) { throw32(K_BAD_FUNCTION_CALL, "bad function call"); }
static uint32_t W x_regex_error(uint64_t code) { throw32(K_REGEX, "regex_error"); }
static uint32_t W x_string_too_long(void) { throw32(K_LENGTH, "string too long"); }
static uint32_t W x_bad_position(void) { throw32(K_OUT_OF_RANGE, "invalid string position"); }
static uint32_t W x_invalid_arg(void) { throw32(K_INVALID_ARG, "invalid string argument"); }
static uint32_t W x_cpp_error(uint64_t code) { throw32(K_SYSTEM, msvcp_cpp_error((int)code)); }

/* _Throw_C_error: a _Thrd_result as std::system_error */
_Noreturn void msvcp32_throw_failure(const char *what) { throw32(K_FAILURE, what); }
_Noreturn void msvcp32_throw_string(int range)
{
    if (range) throw32(K_OUT_OF_RANGE, "invalid string position");
    throw32(K_LENGTH, "string too long");
}

static uint32_t W x_c_error(uint64_t code)
{
    switch ((int)code) {
    case MSVCP_THRD_NOMEM: case MSVCP_THRD_TIMEDOUT: throw32(K_SYSTEM, msvcp_cpp_error(8));
    case MSVCP_THRD_BUSY: throw32(K_SYSTEM, msvcp_cpp_error(6));
    default: throw32(K_SYSTEM, msvcp_cpp_error(7));
    }
}

/* ---- type_info, typeid and dynamic_cast ---- */

/* a type_info: its vtable, the undecorated name once asked for, the
 * mangled name (".?AVname@@") */
#define TI_NAME(t) ((const char *)p32(t) + 8)

static uint32_t undecorated(uint64_t t)
{
    uint32_t *slot = (uint32_t *)p32(t) + 1;
    if (!*slot) {
        char buf[512];
        w64_cxx_demangle(TI_NAME(t), buf, sizeof buf);
        size_t n = strlen(buf) + 1;
        char *s = h32_alloc(n, 0);
        if (!s) return 0;
        memcpy(s, buf, n);
        if (!__sync_bool_compare_and_swap(slot, 0, a32(s))) h32_free(s);
    }
    return *slot;
}

static uint32_t W ti_name(uint64_t t, uint64_t node) { return undecorated(t); }
static uint32_t W ti_name0(uint64_t t) { return undecorated(t); }
static uint32_t W ti_raw_name(uint64_t t) { return a32(TI_NAME(t)); }
static uint32_t W ti_eq(uint64_t a, uint64_t b) { return a == b || !strcmp(TI_NAME(a) + 1, TI_NAME(b) + 1); }
static uint32_t W ti_ne(uint64_t a, uint64_t b) { return !ti_eq(a, b); }
static uint32_t W ti_before(uint64_t a, uint64_t b) { return strcmp(TI_NAME(a) + 1, TI_NAME(b) + 1) < 0; }

/* the __std_type_info_ functions get the data after the vtable pointer */
static uint32_t W sti_name(uint64_t d, uint64_t list) { return undecorated((uint32_t)d - 4); }
static uint32_t W sti_compare(uint64_t a, uint64_t b)
{
    return a == b ? 0 : (uint32_t)strcmp(TI_NAME((uint32_t)a - 4) + 1, TI_NAME((uint32_t)b - 4) + 1);
}
static uint32_t W sti_hash(uint64_t d)
{
    uint32_t h = 2166136261u;                           /* FNV-1a, as vcruntime */
    for (const char *p = TI_NAME((uint32_t)d - 4) + 1; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    return h;
}

static const struct col32 *locator32(uint32_t obj) { return p32(((uint32_t *)p32(*(uint32_t *)p32(obj)))[-1]); }

static uint32_t complete32(uint32_t obj, const struct col32 *col)
{
    uint32_t p = obj - (uint32_t)col->offset;
    if (col->cd_offset) p -= *(int32_t *)p32(obj - (uint32_t)col->cd_offset);
    return p;
}

static uint32_t adjust32(const struct bcd32 *b, uint32_t complete)
{
    uint32_t p = complete;
    if (b->pdisp >= 0) {
        p += (uint32_t)b->pdisp;
        p += (uint32_t)*(int32_t *)p32(*(uint32_t *)p32(p) + (uint32_t)b->vdisp);
    }
    return p + (uint32_t)b->mdisp;
}

static uint32_t W rt_typeid(uint64_t obj)
{
    if (!(uint32_t)obj) throw32(K_BAD_TYPEID, "Attempted a typeid of NULL pointer!");
    return locator32((uint32_t)obj)->type;
}

static uint32_t W rt_cast_to_void(uint64_t obj)
{
    return (uint32_t)obj ? complete32((uint32_t)obj, locator32((uint32_t)obj)) : 0;
}

/* __RTDynamicCast(object, vfdelta, source type, target type, is a reference) */
static uint32_t W rt_dynamic_cast(uint64_t obj, uint64_t vfdelta, uint64_t src, uint64_t dst, uint64_t isref)
{
    if (!(uint32_t)obj) return 0;
    uint32_t owner = (uint32_t)obj + (uint32_t)(int32_t)vfdelta;
    const struct col32 *col = locator32(owner);
    uint32_t complete = complete32(owner, col), r = 0;
    const struct chd32 *h = p32(col->hierarchy);
    const uint32_t *bases = h ? p32(h->bases) : NULL;
    for (uint32_t i = 0; bases && i < h->count; i++) {
        const struct bcd32 *b = p32(bases[i]);
        if (strcmp(TI_NAME(b->type), TI_NAME(dst))) continue;
        if (i && (b->attrs & 3)) break;             /* not visible, or ambiguous */
        r = adjust32(b, complete);
        break;
    }
    if (!r && (uint32_t)isref) throw32(K_BAD_CAST, "Bad dynamic_cast!");
    return r;
}

/* ---- the table ---- */

static const struct {
    const char *name, *sig;
    void *fn;
} table[] = {
    /* msvcp100 to msvcp140: std::mutex, condition_variable, thread */
    { "_Mtx_init_in_situ", "pi", (void *)m_init_in_situ }, { "_Mtx_destroy_in_situ", "p", (void *)m_nothing },
    { "_Mtx_init", "pi", (void *)m_init }, { "_Mtx_destroy", "p", (void *)m_free },
    { "_Mtx_lock", "p", (void *)m_lock }, { "_Mtx_trylock", "p", (void *)m_trylock },
    { "_Mtx_timedlock", "pp", (void *)m_timedlock }, { "_Mtx_unlock", "p", (void *)m_unlock },
    { "_Mtx_current_owns", "p", (void *)m_current_owns }, { "_Mtx_clear_owner", "p", (void *)m_clear_owner },
    { "_Mtx_reset_owner", "p", (void *)m_reset_owner },
    { "_Cnd_init_in_situ", "p", (void *)c_init_in_situ }, { "_Cnd_destroy_in_situ", "p", (void *)m_nothing },
    { "_Cnd_init", "p", (void *)c_init }, { "_Cnd_destroy", "p", (void *)m_free },
    { "_Cnd_wait", "pp", (void *)c_wait }, { "_Cnd_timedwait", "ppp", (void *)c_timedwait },
    { "_Cnd_timedwait_for", "ppu", (void *)c_timedwait_for }, { "_Cnd_signal", "p", (void *)c_signal },
    { "_Cnd_broadcast", "p", (void *)c_broadcast }, { "_Cnd_register_at_thread_exit", "ppp", (void *)c_nothing3 },
    { "_Cnd_unregister_at_thread_exit", "p", (void *)m_nothing },
    { "_Cnd_do_broadcast_at_thread_exit", "", (void *)c_nothing0 },
    { "_Thrd_join", "hup", (void *)t_join }, { "_Thrd_detach", "hu", (void *)t_detach },
    { "_Thrd_id", "", (void *)t_id }, { "_Thrd_yield", "", (void *)t_yield },
    { "_Thrd_sleep", "p", (void *)t_sleep }, { "_Thrd_sleep_for", "u", (void *)t_sleep_for },
    { "_Thrd_hardware_concurrency", "", (void *)t_concurrency },
    { "_Query_perf_counter", "", (void *)q_perf_counter }, { "_Query_perf_frequency", "", (void *)q_perf_frequency },
    { "_Xtime_get_ticks", "", (void *)x_ticks }, { "_Xtime_diff_to_millis", "p", (void *)x_diff },
    { "_Xtime_diff_to_millis2", "pp", (void *)x_diff2 }, { "xtime_get", "pi", (void *)x_get },
    { "_Xtime_get", "pi", (void *)x_get },
    /* std::_Lockit's static members, std:: functions */
    { "?_Lockit_ctor@_Lockit@std@@SAXH@Z", "i", (void *)l_ctor_kind },
    { "?_Lockit_dtor@_Lockit@std@@SAXH@Z", "i", (void *)l_dtor_kind },
    { "?_Lockit_ctor@_Lockit@std@@CAXPAV12@H@Z", "pi", (void *)l_ctor_at },
    { "?_Lockit_ctor@_Lockit@std@@SAXPAV12@H@Z", "pi", (void *)l_ctor_at },
    { "?_Lockit_dtor@_Lockit@std@@CAXPAV12@@Z", "p", (void *)l_dtor_at },
    { "?_Lockit_dtor@_Lockit@std@@SAXPAV12@@Z", "p", (void *)l_dtor_at },
    { "?uncaught_exception@std@@YA_NXZ", "", (void *)c_nothing0 },
    { "?uncaught_exceptions@std@@YAHXZ", "", (void *)c_nothing0 },
    { "?_Winerror_map@std@@YAHH@Z", "i", (void *)s_winerror_map },
    { "?_Syserror_map@std@@YAPBDH@Z", "i", (void *)s_syserror_map },
    { "?_Random_device@std@@YAIXZ", "", (void *)s_random_device },
    /* the throwers */
    { "?_Xbad_alloc@std@@YAXXZ", "", (void *)x_bad_alloc },
    { "?_Xlength_error@std@@YAXPBD@Z", "p", (void *)x_length_error },
    { "?_Xout_of_range@std@@YAXPBD@Z", "p", (void *)x_out_of_range },
    { "?_Xinvalid_argument@std@@YAXPBD@Z", "p", (void *)x_invalid_argument },
    { "?_Xoverflow_error@std@@YAXPBD@Z", "p", (void *)x_overflow_error },
    { "?_Xruntime_error@std@@YAXPBD@Z", "p", (void *)x_runtime_error },
    { "?_Xbad_function_call@std@@YAXXZ", "", (void *)x_bad_function_call },
    { "?_Xregex_error@std@@YAXW4error_type@regex_constants@1@@Z", "i", (void *)x_regex_error },
    { "?_Throw_C_error@std@@YAXH@Z", "i", (void *)x_c_error },
    { "?_Throw_Cpp_error@std@@YAXH@Z", "i", (void *)x_cpp_error },
    /* Visual C++ 2005 and 2008's string helpers (msvcp80, msvcp90) */
    { "?_Xlen@_String_base@std@@SAXXZ", "", (void *)x_string_too_long },
    { "?_Xran@_String_base@std@@SAXXZ", "", (void *)x_bad_position },
    { "?_Xinvarg@_String_base@std@@SAXXZ", "", (void *)x_invalid_arg },
    /* Visual C++ 6's (msvcp60) */
    { "?_Xlen@std@@YAXXZ", "", (void *)x_string_too_long }, { "?_Xran@std@@YAXXZ", "", (void *)x_bad_position },
    /* vcruntime140, msvcrt: RTTI */
    { "__RTDynamicCast", "pippi", (void *)rt_dynamic_cast }, { "__RTtypeid", "p", (void *)rt_typeid },
    { "__RTCastToVoid", "p", (void *)rt_cast_to_void },
    { "__std_type_info_name", "pp", (void *)sti_name }, { "__std_type_info_compare", "pp", (void *)sti_compare },
    { "__std_type_info_hash", "p", (void *)sti_hash },
};

/* member functions (thiscall: the object first here) */
static const struct {
    const char *name, *sig;
    void *fn;
} members[] = {
    { "??0_Lockit@std@@QAE@H@Z", "pi", (void *)l_ctor_at }, { "??0_Lockit@std@@QAE@XZ", "p", (void *)l_ctor_at0 },
    { "??1_Lockit@std@@QAE@XZ", "p", (void *)l_dtor_at },
    { "?name@type_info@@QBEPBDPAU__type_info_node@@@Z", "pp", (void *)ti_name },
    { "?name@type_info@@QBEPBDXZ", "p", (void *)ti_name0 }, { "?raw_name@type_info@@QBEPBDXZ", "p", (void *)ti_raw_name },
    { "??8type_info@@QBE_NABV0@@Z", "pp", (void *)ti_eq }, { "??8type_info@@QBEHABV0@@Z", "pp", (void *)ti_eq },
    { "??9type_info@@QBE_NABV0@@Z", "pp", (void *)ti_ne }, { "??9type_info@@QBEHABV0@@Z", "pp", (void *)ti_ne },
    { "?before@type_info@@QBE_NABV1@@Z", "pp", (void *)ti_before },
    { "?before@type_info@@QBEHABV1@@Z", "pp", (void *)ti_before },
};

const char *msvcp32_sig(const char *dll, const char *name, void **fn)
{
    if (fn) *fn = NULL;
    if (name[0] != '_' && name[0] != '?' && name[0] != 'x') return NULL;
    for (size_t i = 0; i < sizeof table / sizeof *table; i++)
        if (!strcmp(table[i].name, name)) {
            if (fn) *fn = table[i].fn;
            return table[i].sig;
        }
    return msvcpio_sig(dll, name, fn);                       /* iostreams and the locale */
}

/* A member function: push ecx under the return address, on to its stub */
uint32_t msvcp32_entry(const char *name, const char *sig, void *fn)
{
    uint32_t stub = pe32_stub(name, sig, fn);
    uint8_t *t = stub ? h32_alloc(16, 0) : NULL;
    if (!t) return 0;
    t[0] = 0x58, t[1] = 0x51, t[2] = 0x50;              /* pop eax; push ecx; push eax */
    t[3] = 0xe9;                                        /* jmp stub */
    uint32_t rel = stub - (a32(t) + 8);
    memcpy(t + 4, &rel, 4);
    return a32(t);
}

/* What a program imports as an address: the member functions above and
 * type_info's vtable; 0 for anything else (make 0: only whether) */
uint32_t msvcp32_native(const char *dll, const char *name, int make)
{
    if (name[0] != '?') return 0;
    uint32_t io = msvcpio_native32(dll, name, make);          /* iostreams and the locale */
    if (io) return io;
    int is_vt = !strcmp(name, "??_7type_info@@6B@"), is_dtor = !strcmp(name, "??1type_info@@UAE@XZ");
    int m = -1;
    for (size_t i = 0; i < sizeof members / sizeof *members && m < 0; i++)
        if (!strcmp(members[i].name, name)) m = (int)i;
    if (!is_vt && !is_dtor && m < 0) return 0;
    if (!make) return 1;
    struct rt32 *r = rt32();
    if (is_vt) return a32(&r->ti_vt[1]);
    if (is_dtor) return a32(r->code + CODE_RET);
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static uint32_t made[sizeof members / sizeof *members];
    pthread_mutex_lock(&lock);
    if (!made[m]) made[m] = msvcp32_entry(members[m].name, members[m].sig, members[m].fn);
    uint32_t at = made[m];
    pthread_mutex_unlock(&lock);
    return at;
}

/* Calls into the program's 32-bit code for msvcpio.c: a virtual function
 * (__thiscall) through a few bytes that take the function and the object
 * off the stack (pop eax: the return address; pop edx: the function; pop
 * ecx: the object; push eax; jmp edx), or a plain function */
uint32_t msvcp32_thiscall(uint32_t fn, uint32_t self, const uint32_t *slots, int n)
{
    static uint32_t helper;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    if (!helper) {
        static const uint8_t code[] = { 0x58, 0x5a, 0x59, 0x50, 0xff, 0xe2 };
        uint8_t *t = h32_alloc(sizeof code, 0);
        if (t) memcpy(t, code, sizeof code), helper = a32(t);
    }
    pthread_mutex_unlock(&lock);
    uint32_t a[32];
    if (!helper || n > 30) w64_die("32비트 가상 함수를 부를 수 없습니다", "cannot call a 32-bit virtual function");
    a[0] = fn;
    a[1] = self;
    memcpy(a + 2, slots, 4u * (unsigned)n);
    return pe32_call32(helper, a, n + 2);
}

uint32_t msvcp32_call(uint32_t fn, const uint32_t *slots, int n) { return pe32_call32(fn, slots, n); }
