#pragma once
#include <nstd/types.h>

namespace apic {
void init_bsp();  // map LAPIC, enable, disable legacy PIC
void init_ap();
void eoi();
u32 id();
void send_ipi(u32 lapic_id, u8 vector);
void send_ipi_all_others(u8 vector);
void send_nmi_all_others();
// One-shot timer in LAPIC ticks.
void timer_oneshot(u64 ticks);
void timer_stop();
u64 timer_hz();       // LAPIC timer frequency (after calibration)
void calibrate_timer();
bool x2apic();
}  // namespace apic

namespace ioapic {
void init();
void set_redirect(u32 gsi, u8 vector, u32 dest_lapic, bool level, bool active_low, bool masked);
void mask(u32 gsi, bool masked);
// Resolves an ISA IRQ through MADT interrupt source overrides.
u32 isa_to_gsi(u8 irq, bool* level, bool* active_low);
}  // namespace ioapic
