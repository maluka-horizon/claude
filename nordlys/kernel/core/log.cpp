// Kernel logging: serial port, optional framebuffer console and a ring buffer
// exposed to userland (dmesg via /proc/kmsg).
#include <kernel/cpu.h>
#include <kernel/drivers/serial.h>
#include <kernel/fbcon.h>
#include <kernel/log.h>
#include <kernel/spinlock.h>
#include <kernel/time.h>
#include <nstd/format.h>

int g_log_level = LOG_INFO;

namespace {
Spinlock g_log_lock("log");
bool g_fbcon = false;
constexpr usize RING_SIZE = 256 * 1024;
char g_ring[RING_SIZE];
usize g_ring_head = 0;  // total bytes ever written
bool g_panicking = false;

void sink(void*, const char* s, usize n) {
    serial::write(s, n);
    if (g_fbcon) fbcon::write(s, n);
    for (usize i = 0; i < n; i++) g_ring[(g_ring_head + i) % RING_SIZE] = s[i];
    g_ring_head += n;
}

void vlog_locked(const char* fmt, va_list ap) { nstd::vformat(sink, nullptr, fmt, ap); }

void fmt_locked(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlog_locked(fmt, ap);
    va_end(ap);
}
}  // namespace

void log_enable_fbcon(bool on) { g_fbcon = on; }

void vkprintf(const char* fmt, va_list ap) {
    if (g_panicking) {
        vlog_locked(fmt, ap);
        return;
    }
    bool irq = g_log_lock.lock();
    vlog_locked(fmt, ap);
    g_log_lock.unlock(irq);
}

void kprintf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vkprintf(fmt, ap);
    va_end(ap);
}

void klog(int level, const char* subsys, const char* fmt, ...) {
    if (level < g_log_level) return;
    static const char* names[] = {"debug", "info", "warn", "error"};
    u64 ns = time::monotonic_ns();
    bool irq = g_panicking ? false : g_log_lock.lock();
    fmt_locked("[%5llu.%06llu] ", ns / 1000000000ull, (ns / 1000) % 1000000ull);
    if (level >= LOG_WARN) fmt_locked("%s: ", names[level]);
    fmt_locked("%s: ", subsys);
    va_list ap;
    va_start(ap, fmt);
    vlog_locked(fmt, ap);
    va_end(ap);
    sink(nullptr, "\n", 1);
    if (!g_panicking) g_log_lock.unlock(irq);
}

usize log_ring_size() { return g_ring_head < RING_SIZE ? g_ring_head : RING_SIZE; }

usize log_read_ring(char* out, usize cap, usize offset) {
    bool irq = g_log_lock.lock();
    usize avail = log_ring_size();
    usize start = g_ring_head - avail;
    usize n = 0;
    for (usize i = offset; i < avail && n < cap; i++, n++) out[n] = g_ring[(start + i) % RING_SIZE];
    g_log_lock.unlock(irq);
    return n;
}

void smp_panic_stop_others();

[[noreturn]] void panic(const char* fmt, ...) {
    arch::cli();
    bool first = !__atomic_exchange_n(&g_panicking, true, __ATOMIC_SEQ_CST);
    if (!first) arch::halt_forever();
    smp_panic_stop_others();
    fmt_locked("\n*** KERNEL PANIC (cpu %u): ", cpu_id());
    va_list ap;
    va_start(ap, fmt);
    vlog_locked(fmt, ap);
    va_end(ap);
    fmt_locked("\n");
    // Stack trace via frame pointers.
    u64* rbp;
    asm volatile("mov %%rbp, %0" : "=r"(rbp));
    fmt_locked("backtrace:\n");
    for (int i = 0; i < 24 && rbp && (u64)rbp >= 0xffff800000000000ull; i++) {
        u64 ret = rbp[1];
        if (!ret) break;
        fmt_locked("  %p\n", (void*)ret);
        rbp = reinterpret_cast<u64*>(rbp[0]);
    }
    fmt_locked("NORDLYS-PANIC\n");
    arch::halt_forever();
}

void Spinlock::raw_lock() {
    u32 ticket = __atomic_fetch_add(&next_, 1, __ATOMIC_RELAXED);
    u64 spins = 0;
    while (__atomic_load_n(&serving_, __ATOMIC_ACQUIRE) != ticket) {
        arch::pause();
        if (++spins == 2000000000ull && !g_panicking) panic("spinlock '%s' deadlock (owner cpu %d)", name_, owner_cpu_);
    }
    owner_cpu_ = (int)cpu_id();
}
