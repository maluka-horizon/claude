// Time keeping: the TSC is the clock source, calibrated against the HPET
// (or the PIT as a fallback). Wall-clock time comes from the boot loader /
// CMOS RTC at boot.
#include <kernel/acpi.h>
#include <kernel/arch.h>
#include <kernel/boot.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/time.h>

namespace time {

namespace {
u64 g_tsc_hz = 0;
u64 g_tsc_base = 0;
u64 g_mult = 0;  // ns per tick, 32.32 fixed point
u64 g_realtime_base_ns = 0;  // realtime at monotonic 0
volatile u64* g_hpet = nullptr;
u64 g_hpet_period_fs = 0;

u64 hpet_counter() { return g_hpet[0xF0 / 8]; }

u64 calibrate_hpet() {
    u64 start_h = hpet_counter();
    u64 target = start_h + (50ull * 1000000000000ull) / g_hpet_period_fs;  // 50 ms
    u64 t0 = arch::rdtsc();
    while (hpet_counter() < target) arch::pause();
    u64 t1 = arch::rdtsc();
    u64 end_h = hpet_counter();
    u64 elapsed_ns = (end_h - start_h) * g_hpet_period_fs / 1000000ull;
    return (t1 - t0) * 1000000000ull / (elapsed_ns ? elapsed_ns : 1);
}

u64 calibrate_pit() {
    using namespace arch;
    outb(0x61, (u8)((inb(0x61) & ~0x02) | 0x01));
    outb(0x43, 0xB0);
    u16 count = 59659;  // 50 ms at 1.193182 MHz
    outb(0x42, count & 0xFF);
    outb(0x42, count >> 8);
    u8 v = inb(0x61) & (u8)~1;
    outb(0x61, v);
    outb(0x61, v | 1);
    u64 t0 = rdtsc();
    while (!(inb(0x61) & 0x20)) pause();
    u64 t1 = rdtsc();
    return (t1 - t0) * 20;
}

u8 cmos(u8 reg) {
    arch::outb(0x70, reg);
    return arch::inb(0x71);
}

i64 days_from_civil(i64 y, unsigned m, unsigned d) {
    y -= m <= 2;
    const i64 era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (i64)doe - 719468;
}

i64 read_rtc() {
    while (cmos(0x0A) & 0x80) arch::pause();
    u8 s = cmos(0), mi = cmos(2), h = cmos(4), d = cmos(7), mo = cmos(8), y = cmos(9);
    u8 b = cmos(0x0B);
    auto bcd = [](u8 v) { return (u8)((v & 0x0F) + (v >> 4) * 10); };
    if (!(b & 0x04)) {
        s = bcd(s);
        mi = bcd(mi);
        h = (u8)(bcd(h & 0x7F) | (h & 0x80));
        d = bcd(d);
        mo = bcd(mo);
        y = bcd(y);
    }
    if (!(b & 0x02) && (h & 0x80)) h = (u8)(((h & 0x7F) + 12) % 24);
    i64 year = 2000 + y;
    return days_from_civil(year, mo, d) * 86400 + h * 3600 + mi * 60 + s;
}
}  // namespace

void init_early() {
    if (acpi::g_info.hpet_address) {
        g_hpet = static_cast<volatile u64*>(paging::map_mmio(acpi::g_info.hpet_address, PAGE_SIZE));
        g_hpet_period_fs = g_hpet[0] >> 32;
        if (g_hpet_period_fs == 0 || g_hpet_period_fs > 100000000) g_hpet = nullptr;
        else g_hpet[0x10 / 8] |= 1;  // enable main counter
    }
    u64 hz;
    const char* src;
    if (g_hpet) {
        hz = calibrate_hpet();
        src = "HPET";
    } else {
        hz = calibrate_pit();
        src = "PIT";
    }
    if (g_boot.tsc_freq_hz && !g_hpet) {
        hz = g_boot.tsc_freq_hz;
        src = "bootloader";
    }
    g_tsc_hz = hz;
    g_mult = (1000000000ull << 32) / hz;
    g_tsc_base = arch::rdtsc();
    i64 unix = g_boot.boot_unix_time ? g_boot.boot_unix_time : read_rtc();
    g_realtime_base_ns = (u64)unix * NS_PER_SEC;
    LOGI("time", "TSC %llu.%03llu MHz (calibrated via %s)", hz / 1000000, (hz / 1000) % 1000, src);
}

u64 tsc_hz() { return g_tsc_hz; }

u64 monotonic_ns() {
    if (!g_mult) return 0;
    u64 d = arch::rdtsc() - g_tsc_base;
    return (u64)(((unsigned __int128)d * g_mult) >> 32);
}

u64 realtime_ns() { return g_realtime_base_ns + monotonic_ns(); }

void set_realtime_ns(u64 ns) { g_realtime_base_ns = ns - monotonic_ns(); }

void busy_wait_us(u64 us) {
    if (!g_mult) {
        for (u64 i = 0; i < us; i++) arch::io_wait();
        return;
    }
    u64 end = monotonic_ns() + us * 1000;
    while (monotonic_ns() < end) arch::pause();
}

}  // namespace time
