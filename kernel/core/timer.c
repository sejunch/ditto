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
 * SPDX-License-Identifier: MIT
 */
#include <kernel/timer.h>
#include <kernel/printk.h>
#include <kernel/spinlock.h>
#include <kernel/time.h>
#include <arch/apic.h>
#include <arch/percpu.h>
#include <arch/trap.h>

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
    c->ticks++;
    lapic_eoi();
    if (c->id == 0) __atomic_add_fetch(&jiffies, 1, __ATOMIC_RELEASE);
    return false;
}

static void tick(struct trap_frame *frame, void *ctx)
{
    (void)ctx;
    if (this_cpu()->id == 0) run_wheel();
    scheduler_tick(trap_from_user(frame));
}

void timer_init(void)
{
    for (int i = 0; i < WHEEL_SIZE; i++) deck_init(&wheel[i]);
    trap_set_handler(VEC_APIC_TIMER, tick, NULL);
    trap_set_early(VEC_APIC_TIMER, tick_early);
    lapic_timer_start(HZ);
    printk("timer: %d Hz tick on the local APIC timer\n", HZ);
}

void timer_init_ap(void)
{
    lapic_timer_start(HZ);
}
