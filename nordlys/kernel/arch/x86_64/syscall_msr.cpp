// Per-CPU SYSCALL/SYSRET configuration.
#include <kernel/arch.h>

extern "C" void syscall_entry();

extern "C" void syscall_init_cpu() {
    using namespace arch;
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | 1);  // SCE
    // SYSCALL: CS=0x08, SS=0x10. SYSRET (64-bit): CS=0x18+16|3=0x2b, SS=0x18+8|3=0x23.
    wrmsr(MSR_STAR, (0x18ull << 48) | (0x08ull << 32));
    wrmsr(MSR_LSTAR, reinterpret_cast<u64>(syscall_entry));
    wrmsr(MSR_CSTAR, 0);
    // Cleared on entry: TF, DF, IF, IOPL, NT, AC.
    wrmsr(MSR_FMASK, 0x47700);
}
