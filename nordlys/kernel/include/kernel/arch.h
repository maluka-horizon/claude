// x86-64 low-level helpers.
#pragma once
#include <nstd/types.h>

namespace arch {

NSTD_ALWAYS_INLINE void outb(u16 port, u8 v) { asm volatile("outb %0, %1" : : "a"(v), "Nd"(port)); }
NSTD_ALWAYS_INLINE void outw(u16 port, u16 v) { asm volatile("outw %0, %1" : : "a"(v), "Nd"(port)); }
NSTD_ALWAYS_INLINE void outl(u16 port, u32 v) { asm volatile("outl %0, %1" : : "a"(v), "Nd"(port)); }
NSTD_ALWAYS_INLINE u8 inb(u16 port) {
    u8 v;
    asm volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
NSTD_ALWAYS_INLINE u16 inw(u16 port) {
    u16 v;
    asm volatile("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
NSTD_ALWAYS_INLINE u32 inl(u16 port) {
    u32 v;
    asm volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
NSTD_ALWAYS_INLINE void io_wait() { outb(0x80, 0); }

NSTD_ALWAYS_INLINE u64 rdmsr(u32 msr) {
    u32 lo, hi;
    asm volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((u64)hi << 32) | lo;
}
NSTD_ALWAYS_INLINE void wrmsr(u32 msr, u64 v) {
    asm volatile("wrmsr" : : "c"(msr), "a"((u32)v), "d"((u32)(v >> 32)));
}
NSTD_ALWAYS_INLINE u64 rdtsc() {
    u32 lo, hi;
    asm volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((u64)hi << 32) | lo;
}
NSTD_ALWAYS_INLINE void cpuid(u32 leaf, u32 sub, u32& a, u32& b, u32& c, u32& d) {
    asm volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(leaf), "c"(sub));
}

NSTD_ALWAYS_INLINE u64 read_cr0() {
    u64 v;
    asm volatile("mov %%cr0, %0" : "=r"(v));
    return v;
}
NSTD_ALWAYS_INLINE void write_cr0(u64 v) { asm volatile("mov %0, %%cr0" : : "r"(v) : "memory"); }
NSTD_ALWAYS_INLINE u64 read_cr2() {
    u64 v;
    asm volatile("mov %%cr2, %0" : "=r"(v));
    return v;
}
NSTD_ALWAYS_INLINE u64 read_cr3() {
    u64 v;
    asm volatile("mov %%cr3, %0" : "=r"(v));
    return v;
}
NSTD_ALWAYS_INLINE void write_cr3(u64 v) { asm volatile("mov %0, %%cr3" : : "r"(v) : "memory"); }
NSTD_ALWAYS_INLINE u64 read_cr4() {
    u64 v;
    asm volatile("mov %%cr4, %0" : "=r"(v));
    return v;
}
NSTD_ALWAYS_INLINE void write_cr4(u64 v) { asm volatile("mov %0, %%cr4" : : "r"(v) : "memory"); }
NSTD_ALWAYS_INLINE void xsetbv(u32 reg, u64 v) {
    asm volatile("xsetbv" : : "c"(reg), "a"((u32)v), "d"((u32)(v >> 32)));
}
NSTD_ALWAYS_INLINE void invlpg(u64 va) { asm volatile("invlpg (%0)" : : "r"(va) : "memory"); }

NSTD_ALWAYS_INLINE void cli() { asm volatile("cli" ::: "memory"); }
NSTD_ALWAYS_INLINE void sti() { asm volatile("sti" ::: "memory"); }
NSTD_ALWAYS_INLINE void hlt() { asm volatile("hlt" ::: "memory"); }
NSTD_ALWAYS_INLINE void pause() { asm volatile("pause" ::: "memory"); }
NSTD_ALWAYS_INLINE u64 read_flags() {
    u64 f;
    asm volatile("pushfq; popq %0" : "=r"(f) : : "memory");
    return f;
}
NSTD_ALWAYS_INLINE bool irqs_enabled() { return read_flags() & 0x200; }
// Disable interrupts, returning previous state.
NSTD_ALWAYS_INLINE bool irq_save() {
    bool e = irqs_enabled();
    cli();
    return e;
}
NSTD_ALWAYS_INLINE void irq_restore(bool e) {
    if (e) sti();
}
[[noreturn]] NSTD_ALWAYS_INLINE void halt_forever() {
    for (;;) {
        cli();
        hlt();
    }
}

// MSRs
constexpr u32 MSR_EFER = 0xC0000080;
constexpr u32 MSR_STAR = 0xC0000081;
constexpr u32 MSR_LSTAR = 0xC0000082;
constexpr u32 MSR_CSTAR = 0xC0000083;
constexpr u32 MSR_FMASK = 0xC0000084;
constexpr u32 MSR_FS_BASE = 0xC0000100;
constexpr u32 MSR_GS_BASE = 0xC0000101;
constexpr u32 MSR_KERNEL_GS_BASE = 0xC0000102;
constexpr u32 MSR_TSC_AUX = 0xC0000103;
constexpr u32 MSR_APIC_BASE = 0x1B;
constexpr u32 MSR_PAT = 0x277;

// Segment selectors (see gdt.cpp for layout).
constexpr u16 KERNEL_CS = 0x08;
constexpr u16 KERNEL_DS = 0x10;
constexpr u16 USER_CS32 = 0x18 | 3;
constexpr u16 USER_DS = 0x20 | 3;
constexpr u16 USER_CS64 = 0x28 | 3;
constexpr u16 TSS_SEL = 0x30;
constexpr int GDT_TLS_FIRST = 12;  // indices 12..14 hold per-thread 32-bit TLS descriptors
constexpr int GDT_TLS_COUNT = 3;

}  // namespace arch
