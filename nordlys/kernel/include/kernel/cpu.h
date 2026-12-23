#pragma once
#include <kernel/arch.h>
#include <kernel/boot.h>
#include <nstd/types.h>

struct Thread;
struct Tss;

// Per-CPU data, reachable through the GS base in kernel mode.
// The first fields are accessed from assembly; keep offsets in sync with
// arch/x86_64/asm_offsets.h.
struct Cpu {
    Cpu* self;           // 0
    u64 kernel_rsp;      // 8: top of current thread's kernel stack (syscall entry)
    u64 user_rsp;        // 16: scratch for syscall entry
    Thread* current;     // 24
    u32 id;              // 32: logical CPU number (0 = BSP)
    u32 lapic_id;        // 36
    u64 gdt[16];         // per-CPU GDT
    Tss* tss;
    Thread* idle_thread;
    bool online;
    volatile bool need_resched;
    u64 ticks;           // local timer ticks
    u64 idle_ns;         // accumulated idle time (for CPU usage stats)
    u64 busy_ns;
    u64 last_account_ns;
    u64 irq_count;
    u64 syscall_count;
    u64 ctx_switches;
    u8* fault_stack_df;
    u8* fault_stack_nmi;
    // Address space currently loaded in CR3 on this CPU.
    void* active_mm;
    // TLB shootdown request generation seen by this CPU.
    volatile u64 tlb_gen_seen;
};

constexpr usize CPU_OFF_SELF = 0;
constexpr usize CPU_OFF_KERNEL_RSP = 8;
constexpr usize CPU_OFF_USER_RSP = 16;
constexpr usize CPU_OFF_CURRENT = 24;

extern Cpu g_cpus[MAX_CPUS];
extern u32 g_cpu_count;     // number of CPUs brought online
extern bool g_percpu_ready;

NSTD_ALWAYS_INLINE Cpu* this_cpu() {
    Cpu* c;
    asm volatile("mov %%gs:0, %0" : "=r"(c));
    return c;
}
NSTD_ALWAYS_INLINE u32 cpu_id() { return g_percpu_ready ? this_cpu()->id : 0; }
NSTD_ALWAYS_INLINE Thread* current_thread() {
    Thread* t;
    asm volatile("mov %%gs:24, %0" : "=r"(t));
    return t;
}

// CPU feature flags discovered at boot.
struct CpuFeatures {
    bool xsave, avx, avx512, fsgsbase, smep, smap, nx, pcid, x2apic, invariant_tsc, rdrand, pat, pge, osxsave;
    u32 xsave_size;  // size of XSAVE area for enabled components
    u64 xcr0;
    char vendor[13];
    char brand[49];
    u32 family, model, stepping;
};
extern CpuFeatures g_cpu_features;

void cpu_detect_features();
void cpu_enable_features();  // per-CPU: SSE/XSAVE/NX/etc.
void percpu_init_bsp();
