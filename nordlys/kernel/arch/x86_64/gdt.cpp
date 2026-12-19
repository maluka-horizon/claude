// Per-CPU GDT and TSS.
//  0x00 null
//  0x08 kernel code (64-bit)
//  0x10 kernel data
//  0x18 user code (32-bit, compatibility mode)   -> selector 0x1b
//  0x20 user data                                  -> selector 0x23
//  0x28 user code (64-bit)                         -> selector 0x2b
//  0x30 TSS (16 bytes)
//  0x60..0x70 per-thread 32-bit TLS descriptors (GDT_TLS_FIRST..+2)
// STAR is programmed so that SYSRET to 64-bit mode loads CS=0x2b/SS=0x23.
#include <kernel/arch.h>
#include <kernel/cpu.h>
#include <kernel/gdt.h>
#include <kernel/log.h>
#include <kernel/mm.h>

extern "C" void* memset(void*, int, size_t);

namespace gdt {

namespace {

constexpr u64 make_seg(u32 base, u32 limit, u8 access, u8 flags) {
    return (u64)(limit & 0xFFFF) | ((u64)(base & 0xFFFFFF) << 16) | ((u64)access << 40) |
           ((u64)((limit >> 16) & 0xF) << 48) | ((u64)(flags & 0xF) << 52) | ((u64)((base >> 24) & 0xFF) << 56);
}

struct NSTD_PACKED Gdtr {
    u16 limit;
    u64 base;
};

}  // namespace

void init_cpu(Cpu* cpu) {
    u64* g = cpu->gdt;
    memset(g, 0, sizeof(cpu->gdt));
    g[1] = make_seg(0, 0xFFFFF, 0x9A, 0xA);  // kernel code: P, DPL0, code, readable; L=1, G=1
    g[2] = make_seg(0, 0xFFFFF, 0x92, 0xC);  // kernel data
    g[3] = make_seg(0, 0xFFFFF, 0xFA, 0xC);  // user code 32: DPL3, D=1, G=1
    g[4] = make_seg(0, 0xFFFFF, 0xF2, 0xC);  // user data
    g[5] = make_seg(0, 0xFFFFF, 0xFA, 0xA);  // user code 64
    if (!cpu->tss) {
        cpu->tss = static_cast<Tss*>(kmalloc(sizeof(Tss)));
        KASSERT(cpu->tss);
        memset(cpu->tss, 0, sizeof(Tss));
        cpu->tss->iomap_base = sizeof(Tss);
        // IST stacks for double fault and NMI / machine check.
        cpu->fault_stack_df = static_cast<u8*>(kmalloc(16384));
        cpu->fault_stack_nmi = static_cast<u8*>(kmalloc(16384));
        KASSERT(cpu->fault_stack_df && cpu->fault_stack_nmi);
        cpu->tss->ist[0] = reinterpret_cast<u64>(cpu->fault_stack_df) + 16384;
        cpu->tss->ist[1] = reinterpret_cast<u64>(cpu->fault_stack_nmi) + 16384;
    }
    u64 tss = reinterpret_cast<u64>(cpu->tss);
    g[6] = make_seg((u32)tss, sizeof(Tss) - 1, 0x89, 0x0);
    g[7] = tss >> 32;

    Gdtr gdtr{(u16)(sizeof(cpu->gdt) - 1), reinterpret_cast<u64>(g)};
    asm volatile(
        "lgdt %0\n"
        "pushq $0x08\n"
        "leaq 1f(%%rip), %%rax\n"
        "pushq %%rax\n"
        "lretq\n"
        "1:\n"
        "movw $0x10, %%ax\n"
        "movw %%ax, %%ds\n"
        "movw %%ax, %%es\n"
        "movw %%ax, %%ss\n"
        "xorw %%ax, %%ax\n"
        "movw %%ax, %%fs\n"
        : : "m"(gdtr) : "rax", "memory");
    // Loading GS clears the hidden base; restore per-CPU GS base afterwards.
    asm volatile("movw %%ax, %%gs" : : "a"(0));
    arch::wrmsr(arch::MSR_GS_BASE, reinterpret_cast<u64>(cpu));
    asm volatile("ltr %%ax" : : "a"(arch::TSS_SEL));
}

void set_kernel_stack(u64 rsp0) {
    Cpu* c = this_cpu();
    c->tss->rsp0 = rsp0;
    c->kernel_rsp = rsp0;
}

void load_tls_descriptors(const u64* desc) {
    u64* g = this_cpu()->gdt;
    for (int i = 0; i < arch::GDT_TLS_COUNT; i++) g[arch::GDT_TLS_FIRST + i] = desc ? desc[i] : 0;
}

u64 make_user_tls_descriptor(u32 base, u32 limit, bool limit_in_pages, bool seg_32bit, bool present, bool contents_code) {
    u8 access = (u8)((present ? 0x80 : 0) | 0x60 | 0x10 | (contents_code ? 0x0A : 0x02));
    u8 flags = (u8)((limit_in_pages ? 0x8 : 0) | (seg_32bit ? 0x4 : 0));
    return make_seg(base, limit, access, flags);
}

}  // namespace gdt
