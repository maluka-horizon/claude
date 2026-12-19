// Per-CPU one-shot timers on the local APIC timer ("tickless when idle").
// Each CPU keeps a deadline-sorted list; the LAPIC is programmed for the
// earliest of the first deadline and the current thread's slice end.
#include <kernel/apic.h>
#include <kernel/arch.h>
#include <kernel/cpu.h>
#include <kernel/interrupts.h>
#include <kernel/log.h>
#include <kernel/sched.h>
#include <kernel/time.h>

namespace timers {

namespace {

struct CpuTimers {
    Spinlock lock{"timers"};
    nstd::IntrusiveList<Timer, &Timer::node> list;  // sorted by deadline
    u64 programmed = ~0ull;                          // deadline the LAPIC is set for
};

CpuTimers g_cpu_timers[MAX_CPUS];
constexpr u64 MAX_PROGRAM_NS = 1'000'000'000;  // re-arm at least once a second

void timer_irq(TrapFrame*, void*) {
    Cpu* c = this_cpu();
    c->ticks++;
    CpuTimers& ct = g_cpu_timers[c->id];
    ct.programmed = ~0ull;
    u64 now = time::monotonic_ns();
    for (;;) {
        ct.lock.raw_lock();
        Timer* t = ct.list.front();
        if (!t || t->deadline > now) {
            ct.lock.raw_unlock();
            break;
        }
        ct.list.remove(t);
        t->armed = false;
        t->running = true;
        ct.lock.raw_unlock();
        t->fn(t);
        __atomic_store_n(&t->running, false, __ATOMIC_RELEASE);
    }
    sched::tick();
    reprogram();
}

void resched_irq(TrapFrame*, void*) { this_cpu()->need_resched = true; }

bool unlink(Timer* t);

}  // namespace

void init_cpu() {
    if (this_cpu()->id == 0) {
        irq::set_handler(VEC_TIMER, timer_irq);
        irq::set_handler(VEC_RESCHED, resched_irq);
    }
}

void arm(Timer* t, u64 deadline) {
    bool irq = arch::irq_save();
    unlink(t);
    Cpu* c = this_cpu();
    CpuTimers& ct = g_cpu_timers[c->id];
    ct.lock.raw_lock();
    t->deadline = deadline;
    t->cpu = (int)c->id;
    t->armed = true;
    Timer* pos = ct.list.front();
    while (pos && pos->deadline <= deadline) pos = ct.list.next(pos);
    if (pos) ct.list.insert_before_elem(pos, t);
    else ct.list.push_back(t);
    bool first = ct.list.front() == t;
    ct.lock.raw_unlock();
    if (first) reprogram();
    arch::irq_restore(irq);
}

namespace {
// Removes `t` from whichever CPU list holds it; does not wait for a running callback.
bool unlink(Timer* t) {
    for (;;) {
        int cpu = __atomic_load_n(&t->cpu, __ATOMIC_ACQUIRE);
        if (cpu < 0) return false;
        CpuTimers& ct = g_cpu_timers[cpu];
        bool irq = ct.lock.lock();
        if (t->cpu != cpu) {  // re-armed elsewhere meanwhile
            ct.lock.unlock(irq);
            continue;
        }
        bool removed = false;
        if (t->armed) {
            ct.list.remove(t);
            t->armed = false;
            removed = true;
        }
        ct.lock.unlock(irq);
        return removed;
    }
}
}  // namespace

bool cancel(Timer* t) {
    bool removed = unlink(t);
    // Wait for a callback in progress on another CPU. A callback must not
    // cancel its own timer (re-arming from the callback is fine).
    while (__atomic_load_n(&t->running, __ATOMIC_ACQUIRE)) arch::pause();
    return removed;
}

void reprogram() {
    Cpu* c = this_cpu();
    CpuTimers& ct = g_cpu_timers[c->id];
    u64 deadline = ~0ull;
    ct.lock.raw_lock();
    if (Timer* t = ct.list.front()) deadline = t->deadline;
    ct.lock.raw_unlock();
    u64 se = sched::current_slice_end();
    if (se && se < deadline) deadline = se;
    u64 now = time::monotonic_ns();
    // Nothing to wait for, or an earlier interrupt is still pending (an early
    // interrupt is harmless: the handler re-arms).
    if (deadline == ~0ull) return;
    if (ct.programmed <= deadline && ct.programmed > now) return;
    u64 delta = deadline > now ? deadline - now : 0;
    if (delta > MAX_PROGRAM_NS) delta = MAX_PROGRAM_NS;
    u64 ticks = delta * apic::timer_hz() / time::NS_PER_SEC;
    ct.programmed = now + delta;
    apic::timer_oneshot(ticks ? ticks : 1);
}

}  // namespace timers
