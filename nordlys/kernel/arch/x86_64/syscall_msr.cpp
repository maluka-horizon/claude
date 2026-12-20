// Per-CPU SYSCALL/SYSRET configuration.
#include <kernel/arch.h>

extern "C" void syscall_entry();

extern "C" void syscall_init_cpu() {
    using namespace arch;
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | 1);  // SCE
    // SYSCALL: CS=0x08, SS=0x10. SYSRET (64-bit): CS=(0x1b+16)|3=0x2b,
    // SS=0x1b+8=0x23. The base must carry RPL 3: Intel forces SS.RPL to 3 on
    // SYSRET, but AMD loads STAR[63:48]+8 as is, and a user SS of 0x20 makes
    // the next IRETQ to user mode fault (#GP).
    wrmsr(MSR_STAR, (0x1bull << 48) | (0x08ull << 32));
    wrmsr(MSR_LSTAR, reinterpret_cast<u64>(syscall_entry));
    wrmsr(MSR_CSTAR, 0);
    // Cleared on entry: TF, DF, IF, IOPL, NT, AC.
    wrmsr(MSR_FMASK, 0x47700);
}
