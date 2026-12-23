// Local APIC (xAPIC and x2APIC) and I/O APIC drivers.
#include <kernel/acpi.h>
#include <kernel/apic.h>
#include <kernel/arch.h>
#include <kernel/cpu.h>
#include <kernel/interrupts.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/spinlock.h>
#include <kernel/time.h>

namespace apic {

namespace {
volatile u32* g_lapic = nullptr;
bool g_x2 = false;
u64 g_timer_hz = 0;

enum Reg : u32 {
    ID = 0x20,
    VERSION = 0x30,
    TPR = 0x80,
    EOI = 0xB0,
    SVR = 0xF0,
    ESR = 0x280,
    ICR_LO = 0x300,
    ICR_HI = 0x310,
    LVT_TIMER = 0x320,
    LVT_LINT0 = 0x350,
    LVT_LINT1 = 0x360,
    LVT_ERROR = 0x370,
    TIMER_INIT = 0x380,
    TIMER_CUR = 0x390,
    TIMER_DIV = 0x3E0,
};

inline u32 rd(u32 reg) {
    if (g_x2) return (u32)arch::rdmsr(0x800 + (reg >> 4));
    return g_lapic[reg / 4];
}
inline void wr(u32 reg, u32 v) {
    if (g_x2) arch::wrmsr(0x800 + (reg >> 4), v);
    else g_lapic[reg / 4] = v;
}

void spurious_handler(TrapFrame*, void*) {}

void common_init() {
    wr(TPR, 0);
    wr(LVT_LINT0, 1u << 16);
    wr(LVT_LINT1, (4u << 8));  // NMI
    wr(LVT_ERROR, 0xFE);
    wr(ESR, 0);
    wr(ESR, 0);
    wr(SVR, 0x100 | VEC_SPURIOUS);
    wr(TIMER_DIV, 0x3);  // divide by 16
    wr(LVT_TIMER, (1u << 16) | VEC_TIMER);
    wr(EOI, 0);
}

void disable_pic() {
    using namespace arch;
    // Remap to 0x20/0x28 then mask everything.
    outb(0x20, 0x11);
    io_wait();
    outb(0xA0, 0x11);
    io_wait();
    outb(0x21, 0x20);
    io_wait();
    outb(0xA1, 0x28);
    io_wait();
    outb(0x21, 4);
    io_wait();
    outb(0xA1, 2);
    io_wait();
    outb(0x21, 1);
    io_wait();
    outb(0xA1, 1);
    io_wait();
    outb(0x21, 0xFF);
    outb(0xA1, 0xFF);
}
}  // namespace

bool x2apic() { return g_x2; }

void init_bsp() {
    disable_pic();
    u64 base = arch::rdmsr(arch::MSR_APIC_BASE);
    g_x2 = base & (1u << 10);
    if (!g_x2) {
        u64 phys = acpi::g_info.lapic_address ? acpi::g_info.lapic_address : (base & ~0xFFFull);
        g_lapic = static_cast<volatile u32*>(paging::map_mmio(phys, PAGE_SIZE));
        arch::wrmsr(arch::MSR_APIC_BASE, base | (1u << 11));
    }
    irq::set_handler(VEC_SPURIOUS, spurious_handler);
    common_init();
    LOGI("apic", "local APIC %s, id %u", g_x2 ? "x2APIC" : "xAPIC", id());
}

void init_ap() {
    u64 base = arch::rdmsr(arch::MSR_APIC_BASE);
    if (g_x2 && !(base & (1u << 10))) arch::wrmsr(arch::MSR_APIC_BASE, base | (1u << 10) | (1u << 11));
    else if (!g_x2) arch::wrmsr(arch::MSR_APIC_BASE, base | (1u << 11));
    common_init();
}

void eoi() { wr(EOI, 0); }

u32 id() { return g_x2 ? rd(ID) : (rd(ID) >> 24); }

void send_ipi(u32 lapic_id, u8 vector) {
    if (g_x2) {
        arch::wrmsr(0x830, ((u64)lapic_id << 32) | vector);
        return;
    }
    bool irq = arch::irq_save();
    while (rd(ICR_LO) & (1u << 12)) arch::pause();
    wr(ICR_HI, lapic_id << 24);
    wr(ICR_LO, vector);
    arch::irq_restore(irq);
}

void send_ipi_all_others(u8 vector) {
    if (g_x2) {
        arch::wrmsr(0x830, (3u << 18) | vector);
        return;
    }
    bool irq = arch::irq_save();
    while (rd(ICR_LO) & (1u << 12)) arch::pause();
    wr(ICR_LO, (3u << 18) | vector);
    arch::irq_restore(irq);
}

void send_nmi_all_others() {
    if (g_x2) {
        arch::wrmsr(0x830, (3u << 18) | (4u << 8));
        return;
    }
    if (!g_lapic) return;
    wr(ICR_LO, (3u << 18) | (4u << 8));
}

void timer_oneshot(u64 ticks) {
    if (ticks == 0) ticks = 1;
    if (ticks > 0xFFFFFFFFull) ticks = 0xFFFFFFFFull;
    wr(LVT_TIMER, VEC_TIMER);  // one-shot, unmasked
    wr(TIMER_INIT, (u32)ticks);
}

void timer_stop() {
    wr(LVT_TIMER, (1u << 16) | VEC_TIMER);
    wr(TIMER_INIT, 0);
}

u64 timer_hz() { return g_timer_hz; }

void calibrate_timer() {
    // Measure LAPIC ticks (divider 16) against the calibrated TSC clock.
    wr(TIMER_DIV, 0x3);
    wr(LVT_TIMER, (1u << 16) | VEC_TIMER);
    wr(TIMER_INIT, 0xFFFFFFFF);
    u64 t0 = time::monotonic_ns();
    time::busy_wait_us(20000);
    u32 cur = rd(TIMER_CUR);
    u64 t1 = time::monotonic_ns();
    wr(TIMER_INIT, 0);
    u64 elapsed = 0xFFFFFFFFull - cur;
    g_timer_hz = elapsed * time::NS_PER_SEC / (t1 - t0 ? t1 - t0 : 1);
    LOGI("apic", "timer frequency %llu kHz", g_timer_hz / 1000);
}

}  // namespace apic

namespace ioapic {

namespace {
struct Chip {
    volatile u32* base;
    u32 gsi_base;
    u32 count;
};
Chip g_chips[8];
usize g_nchips = 0;
Spinlock g_lock("ioapic");

u32 rd(Chip& c, u32 reg) {
    c.base[0] = reg;
    return c.base[4];
}
void wr(Chip& c, u32 reg, u32 v) {
    c.base[0] = reg;
    c.base[4] = v;
}
Chip* chip_for(u32 gsi) {
    for (usize i = 0; i < g_nchips; i++)
        if (gsi >= g_chips[i].gsi_base && gsi < g_chips[i].gsi_base + g_chips[i].count) return &g_chips[i];
    return nullptr;
}
}  // namespace

void init() {
    for (usize i = 0; i < acpi::g_info.ioapic_count; i++) {
        auto& info = acpi::g_info.ioapics[i];
        Chip& c = g_chips[g_nchips++];
        c.base = static_cast<volatile u32*>(paging::map_mmio(info.address, PAGE_SIZE));
        c.gsi_base = info.gsi_base;
        c.count = ((rd(c, 1) >> 16) & 0xFF) + 1;
        for (u32 j = 0; j < c.count; j++) {
            wr(c, 0x10 + j * 2, 1u << 16);
            wr(c, 0x11 + j * 2, 0);
        }
        LOGI("ioapic", "IOAPIC %u at %x: GSI %u-%u", info.id, info.address, c.gsi_base, c.gsi_base + c.count - 1);
    }
}

void set_redirect(u32 gsi, u8 vector, u32 dest, bool level, bool active_low, bool masked) {
    SpinlockGuard g(g_lock);
    Chip* c = chip_for(gsi);
    if (!c) return;
    u32 idx = gsi - c->gsi_base;
    u32 lo = vector | (active_low ? (1u << 13) : 0) | (level ? (1u << 15) : 0) | (masked ? (1u << 16) : 0);
    wr(*c, 0x11 + idx * 2, dest << 24);
    wr(*c, 0x10 + idx * 2, lo);
}

void mask(u32 gsi, bool masked) {
    SpinlockGuard g(g_lock);
    Chip* c = chip_for(gsi);
    if (!c) return;
    u32 idx = gsi - c->gsi_base;
    u32 lo = rd(*c, 0x10 + idx * 2);
    lo = masked ? (lo | (1u << 16)) : (lo & ~(1u << 16));
    wr(*c, 0x10 + idx * 2, lo);
}

u32 isa_to_gsi(u8 irq, bool* level, bool* active_low) {
    *level = false;
    *active_low = false;
    for (usize i = 0; i < acpi::g_info.override_count; i++) {
        auto& o = acpi::g_info.overrides[i];
        if (o.source != irq) continue;
        u16 pol = o.flags & 3, trig = (o.flags >> 2) & 3;
        *active_low = pol == 3;
        *level = trig == 3;
        return o.gsi;
    }
    return irq;
}

}  // namespace ioapic

namespace irq {
void route_isa_irq(u8 isa_irq, u8 vec) {
    bool level, low;
    u32 gsi = ioapic::isa_to_gsi(isa_irq, &level, &low);
    ioapic::set_redirect(gsi, vec, g_boot.bsp_lapic_id, level, low, false);
}
void route_gsi(u32 gsi, u8 vec, bool level, bool active_low) {
    ioapic::set_redirect(gsi, vec, g_boot.bsp_lapic_id, level, active_low, false);
}
}  // namespace irq
