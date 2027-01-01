/*
 * timer.c: the periodic tick and a hashed timing wheel.
 *
 * The wheel has 256 slots and each slot is a deck.  A timer due in d ticks
 * goes into slot (expires mod 256), at the back; the tick scans one slot
 * and fires every timer whose time has come, leaving the ones that are
 * whole laps away.  Arming and cancelling are O(1).
 *
 * Timer callbacks run in interrupt context on the bootstrap CPU, with the
 * wheel lock dropped, so a callback may re-arm its own timer.
 *
 * Precise timers (hrtimer_*) sit beside the wheel, sorted by their time in
 * nanoseconds.  With a TSC the local APIC timer runs one-shot: each CPU
 * sets it for whichever comes first, its next tick or the first precise
 * timer.  So a 1 ms sleep takes about 1 ms instead of up to the next 4 ms
 * tick, and frames paced by sleeps come evenly.  The tick itself keeps its
 * rate.  Without a TSC the timer stays periodic and precise timers run on
 * the tick.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/cpufreq.h>
#include <kernel/timer.h>
#include <kernel/printk.h>
#include <kernel/spinlock.h>
#include <kernel/time.h>
#include <kernel/multiboot.h>
#include <arch/apic.h>
#include <arch/percpu.h>
#include <arch/trap.h>

#define TICK_NS (NSEC_PER_SEC / HZ)

static bool oneshot;                /* the APIC timer runs one-shot */
static struct deck hrtimers;        /* sorted by expires_ns */
static spinlock_t hr_lock = SPINLOCK_INIT("hrtimers");

#define WHEEL_SIZE 256

static struct deck wheel[WHEEL_SIZE];
static uint64_t wheel_now;          /* the last tick whose slot has been run */
static spinlock_t wheel_lock = SPINLOCK_INIT("timer wheel");

_Static_assert(HZ == 250, "ms_to_ticks in timer.h assumes HZ=250");

__attribute__((weak)) void scheduler_tick(bool user) { (void)user; }

void ktimer_init(struct ktimer *t, void (*fn)(struct ktimer *), void *data)
{
    deck_node_init(&t->node);
    t->fn = fn;
    t->data = data;
    t->expires = 0;
}

bool ktimer_pending(const struct ktimer *t) { return deck_node_linked(&t->node); }

static bool cancel_locked(struct ktimer *t)
{
    if (!deck_node_linked(&t->node)) return false;
    deck_remove(&wheel[t->slot], &t->node);
    return true;
}

void ktimer_arm(struct ktimer *t, uint64_t ticks)
{
    if (ticks == 0) ticks = 1;
    uint64_t f = spin_lock_irqsave(&wheel_lock);
    cancel_locked(t);
    t->expires = jiffies + ticks;
    /* A timer that falls in a slot already passed this tick would wait a
     * whole lap; never place it before the next slot to run. */
    if (t->expires <= wheel_now) t->expires = wheel_now + 1;
    t->slot = (uint32_t)(t->expires % WHEEL_SIZE);
    deck_push_back(&wheel[t->slot], &t->node);
    spin_unlock_irqrestore(&wheel_lock, f);
}

bool ktimer_cancel(struct ktimer *t)
{
    uint64_t f = spin_lock_irqsave(&wheel_lock);
    bool was = cancel_locked(t);
    spin_unlock_irqrestore(&wheel_lock, f);
    return was;
}

/* ---- precise timers ---- */

/* Set this CPU's timer for its next tick or the first precise timer still
 * to come, whichever is sooner.  Interrupts are off. */
static void program(struct cpu *c, uint64_t now)
{
    uint64_t next = c->next_tick_ns;
    uint64_t f = spin_lock_irqsave(&hr_lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &hrtimers) {
        uint64_t e = deck_entry(pos, struct hrtimer, node)->expires_ns;
        if (e <= now) continue;             /* due: this interrupt runs it */
        if (e < next) next = e;
        break;
    }
    spin_unlock_irqrestore(&hr_lock, f);
    c->timer_armed_ns = next;
    lapic_timer_fire_in(next > now ? next - now : 1);
}

void hrtimer_init(struct hrtimer *t, void (*fn)(struct hrtimer *), void *data)
{
    deck_node_init(&t->node);
    t->fn = fn;
    t->data = data;
    t->expires_ns = 0;
}

bool hrtimer_pending(const struct hrtimer *t) { return deck_node_linked(&t->node); }

void hrtimer_arm(struct hrtimer *t, uint64_t expires_ns)
{
    uint64_t f = spin_lock_irqsave(&hr_lock);
    if (deck_node_linked(&t->node)) deck_remove(&hrtimers, &t->node);
    t->expires_ns = expires_ns;
    struct deck_node *pos, *tmp, *before = NULL;
    deck_for_each(pos, tmp, &hrtimers) {
        if (deck_entry(pos, struct hrtimer, node)->expires_ns > expires_ns) {
            before = pos;
            break;
        }
    }
    if (before) deck_insert_before(&hrtimers, before, &t->node);
    else deck_push_back(&hrtimers, &t->node);
    spin_unlock_irqrestore(&hr_lock, f);
    if (!oneshot) return;
    /* The CPU that arms it fires it: bring its timer forward if needed. */
    f = irq_save();
    struct cpu *c = this_cpu();
    if (expires_ns < c->timer_armed_ns) program(c, clock_monotonic_ns());
    irq_restore(f);
}

bool hrtimer_cancel(struct hrtimer *t)
{
    uint64_t f = spin_lock_irqsave(&hr_lock);
    bool was = deck_node_linked(&t->node);
    if (was) deck_remove(&hrtimers, &t->node);
    spin_unlock_irqrestore(&hr_lock, f);
    return was;
}

static void run_hrtimers(void)
{
    uint64_t now = clock_monotonic_ns();
    uint64_t f = spin_lock_irqsave(&hr_lock);
    while (!deck_empty(&hrtimers)) {
        struct hrtimer *t = deck_entry(deck_front(&hrtimers), struct hrtimer, node);
        if (t->expires_ns > now) break;
        deck_remove(&hrtimers, &t->node);
        spin_unlock_irqrestore(&hr_lock, f);
        t->fn(t);
        f = spin_lock_irqsave(&hr_lock);
    }
    spin_unlock_irqrestore(&hr_lock, f);
}

static void run_wheel(void)
{
    uint64_t f = spin_lock_irqsave(&wheel_lock);
    while (wheel_now < jiffies) {
        wheel_now++;
        struct deck *slot = &wheel[wheel_now % WHEEL_SIZE];
        /* Move due timers to a private deck first, so callbacks that
         * re-arm into this same slot are not seen again this tick. */
        struct deck due;
        deck_init(&due);
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, slot) {
            struct ktimer *t = deck_entry(pos, struct ktimer, node);
            if (t->expires <= wheel_now) {
                deck_remove(slot, &t->node);
                deck_push_back(&due, &t->node);
            }
        }
        while (!deck_empty(&due)) {
            struct ktimer *t = deck_entry(deck_pop_front(&due), struct ktimer, node);
            spin_unlock_irqrestore(&wheel_lock, f);
            t->fn(t);
            f = spin_lock_irqsave(&wheel_lock);
        }
    }
    spin_unlock_irqrestore(&wheel_lock, f);
}

/* Before the kernel lock: the clock must keep going while some CPU holds
 * the lock and waits for time to pass. */
static bool tick_early(struct trap_frame *frame)
{
    (void)frame;
    struct cpu *c = this_cpu();
    lapic_eoi();
    cpudiag_tick(c);
    if (!oneshot) {
        c->ticks++;
        c->tick_due = true;
        if (c->id == 0) __atomic_add_fetch(&jiffies, 1, __ATOMIC_RELEASE);
        return false;
    }
    /* One-shot: a tick only once its time has come (the interrupt may be
     * for a precise timer).  Ticks missed while interrupts were off all
     * count, so jiffies keeps time. */
    uint64_t now = clock_monotonic_ns();
    c->tick_due = now >= c->next_tick_ns;
    if (c->tick_due) {
        uint64_t n = (now - c->next_tick_ns) / TICK_NS + 1;
        c->next_tick_ns += n * TICK_NS;
        c->ticks += n;
        if (c->id == 0) __atomic_add_fetch(&jiffies, n, __ATOMIC_RELEASE);
    }
    program(c, now);
    return false;
}

static void tick(struct trap_frame *frame, void *ctx)
{
    (void)ctx;
    struct cpu *c = this_cpu();
    if (c->tick_due) {
        if (c->id == 0) run_wheel();
        scheduler_tick(trap_from_user(frame));
    }
    run_hrtimers();
}

static void start_cpu_timer(void)
{
    if (!oneshot) {
        lapic_timer_start(HZ);
        return;
    }
    struct cpu *c = this_cpu();
    uint64_t now = clock_monotonic_ns();
    c->next_tick_ns = now + TICK_NS;
    lapic_timer_oneshot();
    program(c, now);
}

void timer_init(void)
{
    for (int i = 0; i < WHEEL_SIZE; i++) deck_init(&wheel[i]);
    deck_init(&hrtimers);
    trap_set_handler(VEC_APIC_TIMER, tick, NULL);
    trap_set_early(VEC_APIC_TIMER, tick_early);
    oneshot = tsc_hz() != 0 && !boot_cmdline_has("periodic_timer");
    start_cpu_timer();
    printk("timer: %d Hz tick on the local APIC timer%s\n", HZ,
           oneshot ? ", one-shot with precise timers" : ", periodic");
}

void timer_init_ap(void)
{
    start_cpu_timer();
}
