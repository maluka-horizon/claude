// IDT setup and the common interrupt/exception dispatcher.
#include <kernel/apic.h>
#include <kernel/arch.h>
#include <kernel/cpu.h>
#include <kernel/interrupts.h>
#include <kernel/log.h>
#include <kernel/spinlock.h>

extern "C" char isr_stubs_begin[];
extern "C" char isr_iret_insn[], sys_iret_insn[];  // entry.S: IRETQ to user mode
extern "C" [[noreturn]] void enter_user_mode(TrapFrame* f);
extern "C" void* memmove(void*, const void*, size_t);

// Provided by the process/memory subsystems.
bool handle_page_fault(TrapFrame* f, u64 addr);
void handle_user_exception(TrapFrame* f);
extern "C" void syscall_dispatch_int80(TrapFrame* f);

namespace irq {

namespace {

struct NSTD_PACKED IdtEntry {
    u16 off_lo;
    u16 sel;
    u8 ist;
    u8 type_attr;
    u16 off_mid;
    u32 off_hi;
    u32 zero;
};
struct NSTD_PACKED Idtr {
    u16 limit;
    u64 base;
};

IdtEntry g_idt[256] NSTD_ALIGNED(16);
IrqHandler g_handlers[256];
void* g_ctx[256];
u8 g_next_dyn_vector = 0x60;
Spinlock g_vec_lock("irqvec");

void set_gate(int vec, u64 handler, u8 ist, u8 dpl) {
    IdtEntry& e = g_idt[vec];
    e.off_lo = handler & 0xFFFF;
    e.sel = arch::KERNEL_CS;
    e.ist = ist;
    e.type_attr = (u8)(0x80 | (dpl << 5) | 0x0E);
    e.off_mid = (handler >> 16) & 0xFFFF;
    e.off_hi = (u32)(handler >> 32);
    e.zero = 0;
}

}  // namespace

void init_idt() {
    for (int v = 0; v < 256; v++) {
        u8 ist = 0;
        if (v == 8) ist = 1;
        else if (v == 2 || v == 18) ist = 2;
        u8 dpl = (v == 3 || v == 4 || v == VEC_INT80) ? 3 : 0;
        set_gate(v, reinterpret_cast<u64>(isr_stubs_begin) + (u64)v * 16, ist, dpl);
    }
}

void load_idt() {
    Idtr r{sizeof(g_idt) - 1, reinterpret_cast<u64>(g_idt)};
    asm volatile("lidt %0" : : "m"(r));
}

void set_handler(u8 vec, IrqHandler h, void* ctx) {
    g_ctx[vec] = ctx;
    __atomic_store_n(&g_handlers[vec], h, __ATOMIC_RELEASE);
}

u8 alloc_vector() {
    SpinlockGuard g(g_vec_lock);
    while (g_next_dyn_vector < 0xE0) {
        u8 v = g_next_dyn_vector++;
        if (!g_handlers[v] && v != VEC_INT80) return v;
    }
    return 0;
}

}  // namespace irq

static const char* g_exc_names[32] = {
    "#DE divide error", "#DB debug", "NMI", "#BP breakpoint", "#OF overflow", "#BR bound range",
    "#UD invalid opcode", "#NM device not available", "#DF double fault", "coprocessor overrun",
    "#TS invalid TSS", "#NP segment not present", "#SS stack fault", "#GP general protection",
    "#PF page fault", "reserved", "#MF x87 FP error", "#AC alignment check", "#MC machine check",
    "#XM SIMD FP error", "#VE virtualization", "#CP control protection", "reserved", "reserved",
    "reserved", "reserved", "reserved", "reserved", "#HV", "#VC", "#SX security", "reserved"};

void dump_frame(const TrapFrame* f) {
    kprintf("  rip=%016llx cs=%llx rflags=%llx rsp=%016llx ss=%llx err=%llx\n", f->rip, f->cs, f->rflags, f->rsp,
            f->ss, f->error);
    kprintf("  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx\n", f->rax, f->rbx, f->rcx, f->rdx);
    kprintf("  rsi=%016llx rdi=%016llx rbp=%016llx r8 =%016llx\n", f->rsi, f->rdi, f->rbp, f->r8);
    kprintf("  r9 =%016llx r10=%016llx r11=%016llx r12=%016llx\n", f->r9, f->r10, f->r11, f->r12);
    kprintf("  r13=%016llx r14=%016llx r15=%016llx cr2=%016llx cr3=%016llx\n", f->r13, f->r14, f->r15,
            arch::read_cr2(), arch::read_cr3());
}

namespace {

// An IRETQ back to user mode faulted (#GP/#NP/#SS): the frame it was handed is
// bad, e.g. a non-canonical RIP installed by sigreturn. The general-purpose
// registers already hold the user's values and f->rsp points at the IRET
// frame at the top of the kernel stack. Rebuild the user TrapFrame there and
// treat the fault as raised by the user instruction (SIGSEGV), like Linux's
// fixup_bad_iret(). Does not return.
[[noreturn]] void fixup_bad_iret(TrapFrame* f) {
    auto* u = reinterpret_cast<TrapFrame*>(f->rsp - __builtin_offsetof(TrapFrame, rip));
    u64 err = f->error;
    memmove(u, f, __builtin_offsetof(TrapFrame, vector));  // the frames overlap
    u->vector = 13;
    u->error = err;
    // Selectors are always ours; never let a retry fault on them again.
    if (u->cs != arch::USER_CS32) u->cs = arch::USER_CS64;
    u->ss = arch::USER_DS;
    handle_user_exception(u);
    enter_user_mode(u);  // delivers the signal and leaves through u
}

}  // namespace

extern "C" void interrupt_dispatch(TrapFrame* f) {
    u64 vec = f->vector;
    if (g_percpu_ready) this_cpu()->irq_count++;
    if (vec < 32) {
        if (vec == 14) {
            u64 addr = arch::read_cr2();
            // Page faults may block (I/O, allocation); allow interrupts if they were on.
            if (f->rflags & 0x200) arch::sti();
            if (handle_page_fault(f, addr)) goto out;
            arch::cli();
        } else if (vec == 2) {
            // NMI: used as a "stop" IPI during panic.
            arch::halt_forever();
        }
        if (f->from_user()) {
            if (f->rflags & 0x200) arch::sti();
            handle_user_exception(f);
            goto out;
        }
        if ((vec == 11 || vec == 12 || vec == 13) &&
            (f->rip == reinterpret_cast<u64>(isr_iret_insn) || f->rip == reinterpret_cast<u64>(sys_iret_insn)))
            fixup_bad_iret(f);
        kprintf("\nexception %llu (%s) in kernel mode on cpu %u\n", vec, g_exc_names[vec], cpu_id());
        dump_frame(f);
        panic("unhandled kernel exception %s at %p", g_exc_names[vec], (void*)f->rip);
    } else if (vec == VEC_INT80) {
        // Software interrupt (i386 system call gate): no EOI.
        if (f->from_user()) {
            arch::sti();
            syscall_dispatch_int80(f);
        }
    } else {
        IrqHandler h = __atomic_load_n(&irq::g_handlers[vec], __ATOMIC_ACQUIRE);
        if (h) h(f, irq::g_ctx[vec]);
        if (vec != VEC_SPURIOUS) apic::eoi();
    }
out:
    if (f->from_user()) {
        arch::cli();
        user_return_prepare(f);
    }
}
