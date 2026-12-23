// CPU exceptions raised by user code -> synchronous signals (Linux mapping).
#include <kernel/arch.h>
#include <kernel/interrupts.h>
#include <kernel/log.h>
#include <kernel/process.h>
#include <kernel/signal.h>

namespace {

constexpr int FPE_FLTOVF = 4, FPE_FLTUND = 5, FPE_FLTRES = 6;
constexpr int BUS_OBJERR = 3;

// Linux fpu__exception_code(): picks the si_code from the unmasked flags.
int fpe_code(u32 err) {
    if (err & 0x001) return sig::FPE_FLTINV;
    if (err & 0x004) return sig::FPE_FLTDIV;
    if (err & 0x008) return FPE_FLTOVF;
    if (err & 0x012) return FPE_FLTUND;
    if (err & 0x020) return FPE_FLTRES;
    return 0;
}

int x87_code() {
    u16 sw, cw;
    asm volatile("fnstsw %0" : "=m"(sw));
    asm volatile("fnstcw %0" : "=m"(cw));
    return fpe_code(sw & ~cw & 0x3f);
}

int simd_code() {
    u32 mxcsr;
    asm volatile("stmxcsr %0" : "=m"(mxcsr));
    return fpe_code(mxcsr & ~(mxcsr >> 7) & 0x3f);
}

}  // namespace

void handle_user_exception(TrapFrame* f) {
    using namespace sig;
    u64 rip = f->rip;
    switch (f->vector) {
        case 0: force_fault(SIGFPE, FPE_INTDIV, rip); break;       // #DE
        case 1: force_fault(SIGTRAP, TRAP_TRACE, rip); break;      // #DB (single step)
        case 3: force_fault(SIGTRAP, SI_KERNEL, rip); break;       // #BP (int3)
        case 4:                                                    // #OF (into)
        case 5: force_fault(SIGSEGV, SI_KERNEL, 0); break;         // #BR (bound)
        case 6: force_fault(SIGILL, ILL_ILLOPC, rip); break;       // #UD
        case 7: force_fault(SIGFPE, FPE_FLTINV, rip); break;       // #NM: FPU state is always loaded
        case 9: force_fault(SIGFPE, FPE_FLTINV, rip); break;       // coprocessor segment overrun
        case 10: force_fault(SIGSEGV, SI_KERNEL, 0); break;        // #TS
        case 11:                                                   // #NP
        case 12: force_fault(SIGBUS, SI_KERNEL, 0); break;         // #SS
        case 13: force_fault(SIGSEGV, SI_KERNEL, 0); break;        // #GP
        case 16: {                                                 // #MF (x87)
            int c = x87_code();
            if (!c) return;  // spurious
            force_fault(SIGFPE, c, rip);
            break;
        }
        case 17: force_fault(SIGBUS, BUS_ADRALN, 0); break;        // #AC
        case 18: force_fault(SIGBUS, BUS_OBJERR, rip); break;      // #MC
        case 19: {                                                 // #XM (SSE)
            int c = simd_code();
            force_fault(SIGFPE, c ? c : FPE_FLTINV, rip);
            break;
        }
        default: force_fault(SIGSEGV, SI_KERNEL, 0); break;
    }
    if (f->vector == 1) f->rflags &= ~0x100ull;  // clear TF so that the handler runs normally
}
