// SMP scheduler.
//
// One global run queue with three priority levels (round robin within a
// level). The kernel is not preemptible: threads switch only in schedule(),
// which is called when blocking, yielding, or on the way back to user mode
// when the time slice has expired (need_resched).
//
// Locking: g_rq_lock protects run queues and thread states. It is held across
// switch_context() and released by the thread that runs next (in
// finish_switch()/sched_finish_switch_new), so a thread can never be picked by
// another CPU while its registers are still being saved. Thread::on_cpu marks
// a thread that is executing; such a thread may sit in the run queue after an
// early wake-up but is skipped by other CPUs until it has switched out.
// Lock order: wait-queue / mutex spinlock -> g_rq_lock.
#include <kernel/apic.h>
#include <kernel/arch.h>
#include <kernel/cpu.h>
#include <kernel/gdt.h>
#include <kernel/interrupts.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/process.h>
#include <kernel/sched.h>
#include <kernel/time.h>
#include <nstd/format.h>

extern "C" void switch_context(u64* save_rsp, u64 new_rsp);
extern "C" void kthread_trampoline();
extern "C" void user_thread_trampoline();
extern "C" void* memset(void*, int, size_t);
extern "C" size_t strlcpy(char*, const char*, size_t);

const char* personality_name(Personality p) {
    switch (p) {
        case Personality::Native: return "native";
        case Personality::Linux64: return "linux-x86_64";
        case Personality::Linux32: return "linux-i386";
        case Personality::Win64: return "win64";
        case Personality::Win32: return "win32";
    }
    return "?";
}

namespace sched {

Spinlock g_rq_lock("runqueue");
Spinlock g_threads_lock("threads");

namespace {

constexpr u64 KSTACK_SIZE = 32 * 1024;
constexpr u64 SLICE_NS = 10'000'000;
constexpr int NPRIO = 3;

nstd::IntrusiveList<Thread, &Thread::run_node> g_rq[NPRIO];
nstd::IntrusiveList<Thread, &Thread::run_node> g_dead;  // waiting for the reaper
nstd::IntrusiveList<Thread, &Thread::all_node> g_all_threads;
u32 g_runnable = 0;
u64 g_switches = 0;
u64 g_idle_mask = 0;
Thread* g_switch_prev[MAX_CPUS];
Thread* g_reaper = nullptr;

void kick_idle_cpu(Thread* t) {
    u64 mask = __atomic_load_n(&g_idle_mask, __ATOMIC_SEQ_CST) & t->affinity;
    mask &= ~(1ull << this_cpu()->id);
    if (!mask) return;
    u32 target = (u32)__builtin_ctzll(mask);
    apic::send_ipi(g_cpus[target].lapic_id, VEC_RESCHED);
}

void rq_push(Thread* t) {
    g_rq[t->priority].push_back(t);
    __atomic_add_fetch(&g_runnable, 1, __ATOMIC_SEQ_CST);
}

void rq_remove(Thread* t) {
    g_rq[t->priority].remove(t);
    __atomic_sub_fetch(&g_runnable, 1, __ATOMIC_SEQ_CST);
}

bool eligible(Thread* t, u32 cpu, Thread* prev) {
    return (t->affinity & (1ull << cpu)) && (!t->on_cpu || t == prev);
}

Thread* rq_pop(u32 cpu, Thread* prev) {
    for (int p = 0; p < NPRIO; p++) {
        for (Thread* t : g_rq[p]) {
            if (!eligible(t, cpu, prev)) continue;
            rq_remove(t);
            return t;
        }
    }
    return nullptr;
}

bool has_eligible(u32 cpu) {
    for (int p = 0; p < NPRIO; p++)
        for (Thread* t : g_rq[p])
            if (eligible(t, cpu, nullptr)) return true;
    return false;
}

// Called with g_rq_lock held.
bool wake_locked(Thread* t) {
    if (t->state != ThreadState::Blocked) return false;
    t->state = ThreadState::Runnable;
    rq_push(t);
    Cpu* c = this_cpu();
    Thread* cur = c->current;
    if (cur && (cur->is_idle || cur->priority > t->priority) && (t->affinity & (1ull << c->id)))
        c->need_resched = true;
    kick_idle_cpu(t);
    return true;
}

inline void fpu_save(u8* area) {
    if (g_cpu_features.osxsave)
        asm volatile("xsave64 (%0)" : : "r"(area), "a"(0xFFFFFFFFu), "d"(0xFFFFFFFFu) : "memory");
    else
        asm volatile("fxsave64 (%0)" : : "r"(area) : "memory");
}

inline void fpu_restore(u8* area) {
    if (g_cpu_features.osxsave)
        asm volatile("xrstor64 (%0)" : : "r"(area), "a"(0xFFFFFFFFu), "d"(0xFFFFFFFFu) : "memory");
    else
        asm volatile("fxrstor64 (%0)" : : "r"(area) : "memory");
}

inline u16 read_fs_sel() {
    u16 v;
    asm volatile("mov %%fs, %0" : "=r"(v));
    return v;
}

inline u16 read_gs_sel() {
    u16 v;
    asm volatile("mov %%gs, %0" : "=r"(v));
    return v;
}

// Returns `sel` if it names a usable user descriptor for `t`, else 0.
u16 sanitize_sel(u16 sel, const Thread* t) {
    if ((sel & ~3) == 0 || (sel & 7) != 3) return 0;  // null, LDT or wrong RPL
    u16 idx = sel >> 3;
    if (idx == 3 || idx == 4 || idx == 5) return sel;
    if (idx >= arch::GDT_TLS_FIRST && idx < arch::GDT_TLS_FIRST + arch::GDT_TLS_COUNT &&
        (t->tls_desc[idx - arch::GDT_TLS_FIRST] & (1ull << 47)))
        return sel;
    return 0;
}

void load_user_segments(Thread* t) {
    gdt::load_tls_descriptors(t->tls_desc);
    u16 ds = arch::USER_DS;
    asm volatile("mov %0, %%ds; mov %0, %%es" : : "r"(ds));
    u16 fs = sanitize_sel(t->fsindex, t);
    u16 gs = sanitize_sel(t->gsindex, t);
    asm volatile("mov %0, %%fs" : : "r"(fs));
    if (!fs) arch::wrmsr(arch::MSR_FS_BASE, t->fs_base);
    // The user GS base lives in KERNEL_GS_BASE while in the kernel; swap it in
    // to load the selector, then swap back.
    bool irq = arch::irq_save();  // runs with interrupts off already; keep it so
    asm volatile("swapgs; mov %0, %%gs; swapgs" : : "r"(gs) : "memory");
    if (!gs) arch::wrmsr(arch::MSR_KERNEL_GS_BASE, t->gs_base);
    arch::irq_restore(irq);
}

void account(Thread* prev, Cpu* c, u64 now) {
    u64 ran = now - prev->last_switch_in;
    if (prev->is_idle) {
        c->idle_ns += ran;
        return;
    }
    c->busy_ns += ran;
    prev->vruntime += ran;
    if (prev->kernel_thread) prev->stime_ns += ran;
    else prev->utime_ns += ran;
}

void switch_to(Cpu* c, Thread* prev, Thread* next) {
    u64 now = time::monotonic_ns();
    account(prev, c, now);
    next->last_switch_in = now;
    next->slice_end = now + SLICE_NS;
    c->ctx_switches++;
    __atomic_add_fetch(&g_switches, 1, __ATOMIC_RELAXED);
    if (!prev->kernel_thread) {
        prev->fsindex = read_fs_sel();
        prev->gsindex = read_gs_sel();
        if (prev->fpu) fpu_save(prev->fpu);
    }
    AddressSpace* nmm = next->kernel_thread ? nullptr : next->process->mm.get();
    AddressSpace* omm = static_cast<AddressSpace*>(c->active_mm);
    if (nmm != omm) {
        if (omm) __atomic_and_fetch(&omm->cpu_mask, ~(1ull << c->id), __ATOMIC_SEQ_CST);
        if (nmm) __atomic_or_fetch(&nmm->cpu_mask, 1ull << c->id, __ATOMIC_SEQ_CST);
        c->active_mm = nmm;
        arch::write_cr3(nmm ? nmm->pml4 : paging::kernel_pml4());
    }
    gdt::set_kernel_stack(next->kstack_top);
    if (!next->kernel_thread) {
        load_user_segments(next);
        if (next->fpu) fpu_restore(next->fpu);
    }
    next->cpu = (int)c->id;
    next->on_cpu = true;
    g_switch_prev[c->id] = prev;
    c->current = next;
    switch_context(&prev->saved_rsp, next->saved_rsp);
}

// Runs on the incoming thread right after a switch, with g_rq_lock held.
void finish_switch() {
    Cpu* c = this_cpu();
    Thread* prev = g_switch_prev[c->id];
    if (!prev) return;
    g_switch_prev[c->id] = nullptr;
    prev->on_cpu = false;
    if (prev->state == ThreadState::Dead) {
        g_dead.push_back(prev);
        if (g_reaper) wake_locked(g_reaper);
    } else if (prev->state == ThreadState::Runnable && !prev->is_idle) {
        kick_idle_cpu(prev);  // prev may now run elsewhere
    }
}

i64 reaper_main(void*) {
    for (;;) {
        bool irq = g_rq_lock.lock();
        Thread* t = g_dead.pop_front();
        if (!t) {
            current_thread()->state = ThreadState::Blocked;
            g_rq_lock.raw_unlock();
            schedule();
            arch::irq_restore(irq);
            continue;
        }
        g_rq_lock.unlock(irq);
        free_thread(t);
    }
}

Thread* new_thread_object(Process* p, i32 tid) {
    Thread* t = new Thread();
    if (!t) return nullptr;
    t->kstack = static_cast<u8*>(paging::vmalloc(KSTACK_SIZE, true));
    if (!t->kstack) {
        delete t;
        return nullptr;
    }
    t->kstack_top = reinterpret_cast<u64>(t->kstack) + KSTACK_SIZE;
    t->process = p;
    t->tid = (u32)(tid ? tid : proc::alloc_pid());
    if ((i32)t->tid <= 0) {
        paging::vfree(t->kstack);
        delete t;
        return nullptr;
    }
    t->start_ns = time::monotonic_ns();
    t->state = ThreadState::Blocked;
    return t;
}

// Prepares the initial switch_context() frame: returns into
// kthread_trampoline with rbx = fn and r12 = arg.
// Builds the initial switch_context() frame of a kernel thread just below
// `top` (the stack top, or below a reserved TrapFrame).
void setup_kernel_frame_at(Thread* t, u64 top, i64 (*fn)(void*), void* arg) {
    u64* sp = reinterpret_cast<u64*>(top);
    sp[-1] = reinterpret_cast<u64>(kthread_trampoline);
    sp[-2] = 0;                           // rbp
    sp[-3] = reinterpret_cast<u64>(fn);   // rbx
    sp[-4] = reinterpret_cast<u64>(arg);  // r12
    sp[-5] = 0;                           // r13
    sp[-6] = 0;                           // r14
    sp[-7] = 0;                           // r15
    t->saved_rsp = reinterpret_cast<u64>(&sp[-7]);
}

void setup_kernel_frame(Thread* t, i64 (*fn)(void*), void* arg) { setup_kernel_frame_at(t, t->kstack_top, fn, arg); }

// Load average (Linux fixed point: 11 fractional bits), sampled every 5 s.
constexpr u64 FSHIFT = 11, FIXED_1 = 1 << FSHIFT;
constexpr u64 EXP_1 = 1884, EXP_5 = 2014, EXP_15 = 2037;
u64 g_loadavg[3];
Timer g_loadavg_timer;

u64 calc_load(u64 load, u64 exp, u64 active) {
    u64 newload = load * exp + active * (FIXED_1 - exp);
    if (active >= load) newload += FIXED_1 - 1;
    return newload / FIXED_1;
}

void loadavg_sample(Timer* tm) {
    u64 active = __atomic_load_n(&g_runnable, __ATOMIC_RELAXED);
    for (u32 i = 0; i < g_cpu_count; i++) {
        Thread* cur = g_cpus[i].current;
        if (cur && !cur->is_idle && cur != g_reaper) active++;
    }
    // This timer callback itself runs on a CPU that is otherwise idle.
    active *= FIXED_1;
    g_loadavg[0] = calc_load(g_loadavg[0], EXP_1, active);
    g_loadavg[1] = calc_load(g_loadavg[1], EXP_5, active);
    g_loadavg[2] = calc_load(g_loadavg[2], EXP_15, active);
    timers::arm(tm, time::monotonic_ns() + 5'000'000'000ull);
}

i64 idle_entry(void*) { idle_loop(); }

[[noreturn]] void enter_idle(Cpu* c) {
    Thread* idle = new_thread_object(proc::kernel_process(), 0);
    KASSERT(idle);
    idle->kernel_thread = true;
    idle->is_idle = true;
    idle->priority = NPRIO - 1;
    idle->affinity = 1ull << c->id;
    nstd::snformat(idle->name, sizeof(idle->name), "idle/%u", c->id);
    setup_kernel_frame(idle, idle_entry, nullptr);
    c->idle_thread = idle;
    bool irq = g_threads_lock.lock();
    g_all_threads.push_back(idle);
    g_threads_lock.unlock(irq);

    // Leave the boot stack for good: switch into the idle thread with the run
    // queue lock held, as every switch does.
    arch::cli();
    g_rq_lock.raw_lock();
    idle->state = ThreadState::Running;
    idle->on_cpu = true;
    idle->cpu = (int)c->id;
    idle->last_switch_in = time::monotonic_ns();
    g_switch_prev[c->id] = nullptr;
    c->current = idle;
    gdt::set_kernel_stack(idle->kstack_top);
    u64 dummy;
    switch_context(&dummy, idle->saved_rsp);
    __builtin_unreachable();
}

}  // namespace

extern "C" void sched_finish_switch_new() {
    finish_switch();
    g_rq_lock.raw_unlock();
    timers::reprogram();
}

extern "C" [[noreturn]] void kthread_exit_trampoline(i64 code) { exit_current_kernel_thread(code); }

u32 runnable_count() { return __atomic_load_n(&g_runnable, __ATOMIC_RELAXED); }
u64 context_switches() { return __atomic_load_n(&g_switches, __ATOMIC_RELAXED); }

void init() {}

void start_reaper() {
    g_reaper = create_kernel_thread("reaper", reaper_main, nullptr, 2);
    g_loadavg_timer.fn = loadavg_sample;
    bool irq = arch::irq_save();
    timers::arm(&g_loadavg_timer, time::monotonic_ns() + 5'000'000'000ull);
    arch::irq_restore(irq);
}

void setup_user_thread(Thread* t) {
    // The TrapFrame sits at the top of the kernel stack; below it the
    // switch_context() frame returns into user_thread_trampoline.
    u64* sp = reinterpret_cast<u64*>(t->kstack_top - sizeof(TrapFrame));
    sp[-1] = reinterpret_cast<u64>(user_thread_trampoline);
    for (int i = 2; i <= 7; i++) sp[-i] = 0;
    t->saved_rsp = reinterpret_cast<u64>(&sp[-7]);
    t->user_frame = reinterpret_cast<TrapFrame*>(t->kstack_top - sizeof(TrapFrame));
}

// A process thread that starts in the kernel (init) and later leaves through
// the TrapFrame at the top of its stack: the kernel frame goes below it.
void setup_process_kernel_entry(Thread* t, i64 (*fn)(void*), void* arg) {
    u64 frame = t->kstack_top - sizeof(TrapFrame);
    setup_kernel_frame_at(t, frame, fn, arg);
    t->user_frame = reinterpret_cast<TrapFrame*>(frame);
}

void copy_current_fpu(Thread* dst) {
    prepare_thread_fpu(dst);
    Thread* cur = current_thread();
    if (cur->kernel_thread || !cur->fpu) return;
    bool irq = arch::irq_save();
    fpu_save(dst->fpu);
    arch::irq_restore(irq);
}

[[noreturn]] void enter_bsp() { enter_idle(this_cpu()); }
[[noreturn]] void enter_ap() { enter_idle(this_cpu()); }

void schedule() {
    bool irq = arch::irq_save();
    Cpu* c = this_cpu();
    Thread* prev = c->current;
    g_rq_lock.raw_lock();
    c->need_resched = false;
    if (prev->state == ThreadState::Running) {
        prev->state = ThreadState::Runnable;
        if (!prev->is_idle) rq_push(prev);
    }
    Thread* next = rq_pop(c->id, prev);
    if (!next) next = c->idle_thread;
    next->state = ThreadState::Running;
    if (next != prev) {
        if (prev->state == ThreadState::Runnable) prev->nivcsw++;
        else prev->nvcsw++;
        switch_to(c, prev, next);
        // Back in prev, possibly on another CPU.
        finish_switch();
    }
    g_rq_lock.raw_unlock();
    timers::reprogram();
    arch::irq_restore(irq);
}

void yield() { schedule(); }

void maybe_preempt() {
    if (this_cpu()->need_resched) schedule();
}

void make_runnable(Thread* t) {
    bool irq = g_rq_lock.lock();
    t->state = ThreadState::Blocked;
    wake_locked(t);
    g_rq_lock.unlock(irq);
}

void wake(Thread* t) {
    bool irq = g_rq_lock.lock();
    wake_locked(t);
    g_rq_lock.unlock(irq);
}

void wake_interruptible(Thread* t) {
    bool irq = g_rq_lock.lock();
    if (t->interruptible) wake_locked(t);
    g_rq_lock.unlock(irq);
}

void block_current() {
    bool irq = g_rq_lock.lock();
    current_thread()->state = ThreadState::Blocked;
    g_rq_lock.unlock(irq);
}

Thread* alloc_thread(Process* p, i32 tid) {
    Thread* t = new_thread_object(p, tid);
    if (!t) return nullptr;
    bool irq = g_threads_lock.lock();
    g_all_threads.push_back(t);
    g_threads_lock.unlock(irq);
    return t;
}

void prepare_thread_fpu(Thread* t) {
    if (t->fpu) return;
    u32 size = g_cpu_features.xsave_size;
    t->fpu_alloc = static_cast<u8*>(kmalloc(size + 64));
    KASSERT(t->fpu_alloc);
    t->fpu = reinterpret_cast<u8*>(nstd::align_up(reinterpret_cast<u64>(t->fpu_alloc), 64));
    memset(t->fpu, 0, size);
    *reinterpret_cast<u16*>(t->fpu) = 0x37F;        // FCW
    *reinterpret_cast<u32*>(t->fpu + 24) = 0x1F80;  // MXCSR
    *reinterpret_cast<u32*>(t->fpu + 28) = 0xFFFF;  // MXCSR_MASK
}

void free_thread(Thread* t) {
    bool irq = g_threads_lock.lock();
    if (t->all_node.linked()) g_all_threads.remove(t);
    g_threads_lock.unlock(irq);
    if (t->kstack) paging::vfree(t->kstack);
    if (t->fpu_alloc) kfree(t->fpu_alloc);
    Process* p = t->process;
    if (!p || (i32)t->tid != p->pid) proc::release_pid((i32)t->tid);
    delete t;
    if (p) proc::put(p);
}

Thread* create_kernel_thread(const char* name, i64 (*fn)(void*), void* arg, int priority) {
    Thread* t = alloc_thread(proc::kernel_process(), 0);
    if (!t) return nullptr;
    proc::get(t->process);
    t->kernel_thread = true;
    t->priority = priority;
    strlcpy(t->name, name, sizeof(t->name));
    setup_kernel_frame(t, fn, arg);
    make_runnable(t);
    return t;
}

[[noreturn]] void exit_current_kernel_thread(i64 code) {
    Thread* t = current_thread();
    t->exit_value = code;
    arch::cli();
    g_rq_lock.raw_lock();
    t->state = ThreadState::Dead;
    g_rq_lock.raw_unlock();
    schedule();
    panic("dead thread %s rescheduled", t->name);
}

void set_current_name(const char* n) { strlcpy(current_thread()->name, n, sizeof(current_thread()->name)); }

void for_each_thread(void (*fn)(Thread*, void*), void* ctx) {
    bool irq = g_threads_lock.lock();
    for (Thread* t : g_all_threads) fn(t, ctx);
    g_threads_lock.unlock(irq);
}

// Debug dump of every thread (sysrq 't'): state, wait object, signal state,
// the system call it is in and a frame-pointer backtrace of its kernel stack.
// Addresses are resolved offline (llvm-addr2line -e build/nordlys.elf).
void dump_threads(bool blocked_only) {
    bool irq = g_threads_lock.lock();
    kprintf("---- threads (%s) ----\n", blocked_only ? "blocked" : "all");
    for (Thread* t : g_all_threads) {
        if (t->is_idle) continue;
        if (blocked_only && t->state != ThreadState::Blocked && t->state != ThreadState::Stopped) continue;
        static const char* const kState[] = {"R", "Run", "S", "T", "Z"};
        Process* p = t->process;
        kprintf("tid %u pid %d %-15s %s%s cpu %d wait %p", t->tid, p ? p->pid : 0,
                t->name[0] ? t->name : (p ? p->comm : "?"), kState[(int)t->state], t->interruptible ? "(i)" : "",
                t->cpu, t->wait_obj);
        if (!t->kernel_thread) {
            kprintf(" sig %llx/%llx mask %llx", (unsigned long long)t->sigpending,
                    (unsigned long long)(p ? p->shared_sigpending : 0), (unsigned long long)t->sigmask);
            TrapFrame* f = t->user_frame;
            if (f && f->vector == VEC_SYSCALL_MARK) kprintf(" sys %llu", (unsigned long long)f->rax);
            if (f) kprintf(" urip %llx", (unsigned long long)f->rip);
        }
        kprintf("\n");
        if (t->on_cpu || !t->saved_rsp) continue;
        // switch_context frame: r15 r14 r13 r12 rbx rbp ret
        const u64* sw = reinterpret_cast<const u64*>(t->saved_rsp);
        u64 lo = reinterpret_cast<u64>(t->kstack), hi = t->kstack_top;
        kprintf("    bt %llx", (unsigned long long)sw[6]);
        u64 rbp = sw[5];
        for (int depth = 0; depth < 12 && rbp >= lo && rbp + 16 <= hi && !(rbp & 7); depth++) {
            const u64* fr = reinterpret_cast<const u64*>(rbp);
            if (!fr[1]) break;
            kprintf(" %llx", (unsigned long long)fr[1]);
            if (fr[0] <= rbp) break;
            rbp = fr[0];
        }
        kprintf("\n");
    }
    kprintf("---- runnable %u, switches %llu ----\n", runnable_count(), (unsigned long long)context_switches());
    g_threads_lock.unlock(irq);
}

[[noreturn]] void idle_loop() {
    Cpu* c = this_cpu();
    __atomic_store_n(&c->online, true, __ATOMIC_RELEASE);
    for (;;) {
        arch::cli();
        // Publish idleness before checking for work (pairs with the
        // run-queue push + idle-mask read in wake_locked()).
        __atomic_or_fetch(&g_idle_mask, 1ull << c->id, __ATOMIC_SEQ_CST);
        g_rq_lock.raw_lock();
        bool work = c->need_resched || has_eligible(c->id);
        g_rq_lock.raw_unlock();
        if (work) {
            __atomic_and_fetch(&g_idle_mask, ~(1ull << c->id), __ATOMIC_SEQ_CST);
            schedule();
            continue;
        }
        timers::reprogram();
        asm volatile("sti; hlt" ::: "memory");
        __atomic_and_fetch(&g_idle_mask, ~(1ull << c->id), __ATOMIC_SEQ_CST);
    }
}

void tick() {
    Cpu* c = this_cpu();
    Thread* t = c->current;
    if (t->is_idle) return;
    u64 now = time::monotonic_ns();
    if (now < t->slice_end) return;
    bool irq = g_rq_lock.lock();
    bool others = has_eligible(c->id);
    g_rq_lock.unlock(irq);
    if (others) c->need_resched = true;
    else t->slice_end = now + SLICE_NS;
}

u64 current_slice_end() {
    Thread* t = this_cpu()->current;
    return (!t || t->is_idle) ? 0 : t->slice_end;
}

int sleep_until(u64 deadline, bool interruptible) {
    WaitQueue wq;
    int r = wait_event(wq, [&] { return time::monotonic_ns() >= deadline; }, interruptible, deadline);
    return r == WAIT_TIMEOUT ? WAIT_OK : r;
}

int sleep_ns(u64 ns, bool interruptible) { return sleep_until(time::monotonic_ns() + ns, interruptible); }

}  // namespace sched

// ---- wait queues -----------------------------------------------------------

u64 now_ns() { return time::monotonic_ns(); }

void WaitQueue::add(Waiter* w) {
    SpinlockGuard g(lock);
    if (!w->node.linked()) waiters.push_back(w);
}

void WaitQueue::remove(Waiter* w) {
    SpinlockGuard g(lock);
    if (w->node.linked()) waiters.remove(w);
}

void WaitQueue::wake_one() {
    SpinlockGuard g(lock);
    gen++;
    if (Waiter* w = waiters.pop_front()) {
        w->woken = true;
        sched::wake(w->thread);
    }
}

void WaitQueue::wake_all() {
    SpinlockGuard g(lock);
    gen++;
    while (Waiter* w = waiters.pop_front()) {
        w->woken = true;
        sched::wake(w->thread);
    }
}

usize WaitQueue::count() {
    SpinlockGuard g(lock);
    return waiters.size();
}

void prepare_to_wait(WaitQueue& wq, Waiter& w, bool interruptible) {
    Thread* t = current_thread();
    w.thread = t;
    w.woken = false;
    bool irq = wq.lock.lock();
    if (!w.node.linked()) wq.waiters.push_back(&w);
    t->interruptible = interruptible;
    t->wait_obj = &wq;
    sched::g_rq_lock.raw_lock();
    t->state = ThreadState::Blocked;
    sched::g_rq_lock.raw_unlock();
    wq.lock.unlock(irq);
}

void finish_wait(WaitQueue& wq, Waiter& w) {
    Thread* t = current_thread();
    bool irq = wq.lock.lock();
    if (w.node.linked()) wq.waiters.remove(&w);
    t->wait_obj = nullptr;
    t->interruptible = false;
    // We are running. A wake-up that raced with the condition check may have
    // queued us already; take the thread out of the run queue again.
    sched::g_rq_lock.raw_lock();
    if (t->run_node.linked()) sched::rq_remove(t);
    t->state = ThreadState::Running;
    sched::g_rq_lock.raw_unlock();
    wq.lock.unlock(irq);
}

static void sleep_timer_fn(Timer* tm) { sched::wake(static_cast<Thread*>(tm->ctx)); }

void schedule_until(u64 deadline) {
    Thread* t = current_thread();
    if (deadline) {
        t->sleep_timer.fn = sleep_timer_fn;
        t->sleep_timer.ctx = t;
        timers::arm(&t->sleep_timer, deadline);
    }
    sched::schedule();
    if (deadline) timers::cancel(&t->sleep_timer);
}

// ---- mutex -----------------------------------------------------------------

void Mutex::lock() {
    Thread* self = current_thread();
    Waiter w;
    w.thread = self;
    for (;;) {
        bool irq = sl_.lock();
        if (!owner_) {
            owner_ = self;
            if (w.node.linked()) waiters_.remove(&w);
            sl_.unlock(irq);
            return;
        }
        if (!w.node.linked()) waiters_.push_back(&w);
        sched::g_rq_lock.raw_lock();
        self->state = ThreadState::Blocked;
        sched::g_rq_lock.raw_unlock();
        sl_.raw_unlock();
        sched::schedule();
        arch::irq_restore(irq);
    }
}

bool Mutex::try_lock() {
    bool irq = sl_.lock();
    bool ok = !owner_;
    if (ok) owner_ = current_thread();
    sl_.unlock(irq);
    return ok;
}

void Mutex::unlock() {
    bool irq = sl_.lock();
    owner_ = nullptr;
    if (Waiter* w = waiters_.front()) sched::wake(w->thread);
    sl_.unlock(irq);
}

bool Mutex::held_by_current() const { return owner_ == current_thread(); }

u64 sched_loadavg_fixed(int which) { return sched::g_loadavg[which]; }
