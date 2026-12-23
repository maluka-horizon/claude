#pragma once
#include <nstd/types.h>

struct TrapFrame {
    u64 r15, r14, r13, r12, r11, r10, r9, r8, rbp, rdi, rsi, rdx, rcx, rbx, rax;
    u64 vector, error;
    u64 rip, cs, rflags, rsp, ss;
    bool from_user() const { return (cs & 3) == 3; }
    bool is_compat() const { return cs == 0x1b; }
};
static_assert(sizeof(TrapFrame) == 176);

constexpr u64 VEC_SYSCALL_MARK = 0x100;  // TrapFrame::vector for SYSCALL entry
constexpr u8 VEC_IRQ_BASE = 32;          // IOAPIC GSI n -> vector 32+n
constexpr u8 VEC_INT80 = 0x80;
constexpr u8 VEC_TIMER = 0xF0;
constexpr u8 VEC_RESCHED = 0xF1;
constexpr u8 VEC_TLB = 0xF2;
constexpr u8 VEC_CALL = 0xF3;
constexpr u8 VEC_PANIC = 0xFD;
constexpr u8 VEC_SPURIOUS = 0xFF;

using IrqHandler = void (*)(TrapFrame* f, void* ctx);

namespace irq {
void init_idt();
void load_idt();
void set_handler(u8 vec, IrqHandler h, void* ctx = nullptr);
// Allocates a free vector in the dynamic range (for MSI); returns 0 on failure.
u8 alloc_vector();
// Routes ISA IRQ (after MADT overrides) to `vec` on the BSP and unmasks it.
void route_isa_irq(u8 isa_irq, u8 vec);
void route_gsi(u32 gsi, u8 vec, bool level, bool active_low);
}  // namespace irq

void dump_frame(const TrapFrame* f);
// Delivers pending signals / reschedules before returning to user mode.
extern "C" void user_return_prepare(TrapFrame* f);
