// In-kernel self tests, enabled with the `selftest` boot option. Each test
// prints "SELFTEST <name>: PASS" or "SELFTEST <name>: FAIL (...)"; the host
// test harness parses these lines.
#include <kernel/cpu.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/sched.h>
#include <kernel/smp.h>
#include <kernel/time.h>
#include <nstd/format.h>

extern "C" void* memset(void*, int, size_t);

namespace {

int g_failures = 0;

void report(const char* name, bool ok, const char* detail = "") {
    if (ok) kprintf("SELFTEST %s: PASS\n", name);
    else {
        kprintf("SELFTEST %s: FAIL (%s)\n", name, detail);
        g_failures++;
    }
}

// --- threads on all CPUs ------------------------------------------------------

struct SpreadState {
    WaitQueue done_wq;
    u32 remaining;
    u64 cpu_mask;
    u64 iterations;
};

i64 spread_worker(void* arg) {
    auto* s = static_cast<SpreadState*>(arg);
    for (int i = 0; i < 40; i++) {
        __atomic_or_fetch(&s->cpu_mask, 1ull << this_cpu()->id, __ATOMIC_RELAXED);
        // Burn a little CPU so several workers overlap in time.
        u64 until = time::monotonic_ns() + 200'000;
        while (time::monotonic_ns() < until) arch::pause();
        __atomic_add_fetch(&s->iterations, 1, __ATOMIC_RELAXED);
        if (i % 4 == 0) sched::sleep_ns(1'000'000, false);
        else sched::yield();
    }
    if (__atomic_sub_fetch(&s->remaining, 1, __ATOMIC_ACQ_REL) == 0) s->done_wq.wake_all();
    return 0;
}

void test_threads() {
    auto* s = new SpreadState();
    const u32 n = 12;
    s->remaining = n;
    for (u32 i = 0; i < n; i++) sched::create_kernel_thread("st-spread", spread_worker, s, 1);
    int r = wait_event(s->done_wq, [&] { return __atomic_load_n(&s->remaining, __ATOMIC_ACQUIRE) == 0; }, false,
                       time::monotonic_ns() + 30 * time::NS_PER_SEC);
    u32 cpus = (u32)__builtin_popcountll(s->cpu_mask);
    char detail[96];
    nstd::snformat(detail, sizeof(detail), "wait=%d iterations=%llu cpus=%u", r, s->iterations, cpus);
    bool ok = r == WAIT_OK && s->iterations == n * 40 && (smp::online_count() == 1 || cpus >= 2);
    report("sched-threads", ok, detail);
    LOGI("selftest", "threads: %s", detail);
    if (r == WAIT_OK) delete s;  // otherwise workers may still reference it
}

// --- mutex contention ---------------------------------------------------------

struct MutexState {
    Mutex m;
    u64 counter;
    u64 inside;
    bool violation;
    u32 remaining;
    WaitQueue done_wq;
};

i64 mutex_worker(void* arg) {
    auto* s = static_cast<MutexState*>(arg);
    for (int i = 0; i < 200; i++) {
        MutexGuard g(s->m);
        if (__atomic_add_fetch(&s->inside, 1, __ATOMIC_ACQ_REL) != 1) s->violation = true;
        u64 v = s->counter;
        if (i % 16 == 0) sched::yield();  // sleep while holding the mutex
        s->counter = v + 1;
        __atomic_sub_fetch(&s->inside, 1, __ATOMIC_ACQ_REL);
    }
    if (__atomic_sub_fetch(&s->remaining, 1, __ATOMIC_ACQ_REL) == 0) s->done_wq.wake_all();
    return 0;
}

void test_mutex() {
    auto* s = new MutexState();
    const u32 n = 6;
    s->remaining = n;
    for (u32 i = 0; i < n; i++) sched::create_kernel_thread("st-mutex", mutex_worker, s, 1);
    int r = wait_event(s->done_wq, [&] { return __atomic_load_n(&s->remaining, __ATOMIC_ACQUIRE) == 0; }, false,
                       time::monotonic_ns() + 30 * time::NS_PER_SEC);
    char detail[96];
    nstd::snformat(detail, sizeof(detail), "wait=%d counter=%llu violation=%d", r, s->counter, (int)s->violation);
    report("sched-mutex", r == WAIT_OK && s->counter == n * 200 && !s->violation, detail);
    if (r == WAIT_OK) delete s;
}

// --- timers -------------------------------------------------------------------

void test_sleep() {
    u64 worst = 0;
    bool ok = true;
    static const u64 durations[] = {1, 5, 20};
    for (u64 ms : durations) {
        u64 t0 = time::monotonic_ns();
        sched::sleep_ns(ms * 1'000'000, false);
        u64 el = time::monotonic_ns() - t0;
        if (el < ms * 1'000'000) ok = false;  // woke early
        u64 late = el - ms * 1'000'000;
        if (late > worst) worst = late;
    }
    char detail[64];
    nstd::snformat(detail, sizeof(detail), "worst lateness %llu us", worst / 1000);
    // Generous bound: TCG emulation is slow and jittery.
    report("timer-sleep", ok && worst < 50'000'000, detail);
}

// --- memory -------------------------------------------------------------------

void test_memory() {
    u64 before = pmm::free_page_count();
    constexpr int N = 512;
    void** ptrs = static_cast<void**>(kmalloc(sizeof(void*) * N));
    bool ok = ptrs != nullptr;
    for (int i = 0; ok && i < N; i++) {
        usize sz = 16u << (i % 9);
        ptrs[i] = kmalloc(sz);
        if (!ptrs[i]) ok = false;
        else memset(ptrs[i], i & 0xFF, sz);
    }
    for (int i = 0; ok && i < N; i++) {
        usize sz = 16u << (i % 9);
        auto* p = static_cast<u8*>(ptrs[i]);
        if (p[0] != (i & 0xFF) || p[sz - 1] != (i & 0xFF)) ok = false;
    }
    for (int i = 0; i < N; i++)
        if (ptrs && ptrs[i]) kfree(ptrs[i]);
    kfree(ptrs);
    u64 pages[64];
    for (auto& p : pages) p = pmm::alloc_page(true);
    for (auto p : pages) {
        if (!p) ok = false;
        else {
            auto* v = phys_to_virt<u64>(p);
            for (int j = 0; j < 512; j++)
                if (v[j]) ok = false;
        }
    }
    for (auto p : pages)
        if (p) pmm::free_page(p);
    u64 after = pmm::free_page_count();
    char detail[64];
    nstd::snformat(detail, sizeof(detail), "free pages before %llu after %llu", before, after);
    // Slab pages may stay cached; allow a small difference.
    report("memory-alloc", ok && after + 64 >= before, detail);
}

}  // namespace

void selftest_run_early() {
    LOGI("selftest", "running kernel self tests");
    test_memory();
    test_sleep();
    test_threads();
    test_mutex();
    kprintf("SELFTEST early: %d failure(s)\n", g_failures);
}
