// Interrupt, exception and syscall entry points; context switching.
// TrapFrame layout (lowest address first):
//   r15 r14 r13 r12 r11 r10 r9 r8 rbp rdi rsi rdx rcx rbx rax   (0..119)
//   vector(120) error(128) rip(136) cs(144) rflags(152) rsp(160) ss(168)

.macro PUSH_REGS
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rbp
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
.endm

.macro POP_REGS
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rbp
    popq %rdi
    popq %rsi
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax
.endm

.text
.code64

// 256 stubs, 16 bytes apart. Exceptions with a CPU-pushed error code skip the
// dummy push. NMI, #DF and #MC use the paranoid path (GS state unknown).
.macro STUB n, err, paranoid
    .balign 16
    .if \err == 0
    pushq $0
    .endif
    pushq $\n
    .if \paranoid
    jmp isr_paranoid
    .else
    jmp isr_common
    .endif
.endm

.balign 16
.global isr_stubs_begin
isr_stubs_begin:
STUB 0, 0, 0
STUB 1, 0, 0
STUB 2, 0, 1
STUB 3, 0, 0
STUB 4, 0, 0
STUB 5, 0, 0
STUB 6, 0, 0
STUB 7, 0, 0
STUB 8, 1, 1
STUB 9, 0, 0
STUB 10, 1, 0
STUB 11, 1, 0
STUB 12, 1, 0
STUB 13, 1, 0
STUB 14, 1, 0
STUB 15, 0, 0
STUB 16, 0, 0
STUB 17, 1, 0
STUB 18, 0, 1
STUB 19, 0, 0
STUB 20, 0, 0
STUB 21, 1, 0
STUB 22, 0, 0
STUB 23, 0, 0
STUB 24, 0, 0
STUB 25, 0, 0
STUB 26, 0, 0
STUB 27, 0, 0
STUB 28, 0, 0
STUB 29, 1, 0
STUB 30, 1, 0
STUB 31, 0, 0
.set vec, 32
.rept 224
STUB vec, 0, 0
.set vec, vec + 1
.endr

isr_common:
    testb $3, 24(%rsp)
    jz isr_paranoid
    swapgs
    PUSH_REGS
    cld
    movq %rsp, %rdi
    call interrupt_dispatch
.global isr_return
isr_return:
    POP_REGS
    testb $3, 24(%rsp)
    jz 2f
    swapgs
2:
    addq $16, %rsp
.global isr_iret_insn
isr_iret_insn:
    iretq

// Entries from kernel mode, and NMI / #DF / #MC from anywhere. Kernel code
// normally runs with the per-CPU GS base, but not always: NMI / #MC may hit
// the window right after SYSCALL before SWAPGS, an IRETQ to user mode that
// faults (bad user frame) does so after SWAPGS, and so on. Decide based on
// the actual GS base (kernel addresses are negative) and restore it on exit.
isr_paranoid:
    PUSH_REGS
    cld
    movl $0xC0000101, %ecx
    rdmsr
    testl %edx, %edx
    js 1f
    swapgs
    movq $1, %rbx
    jmp 2f
1:
    xorl %ebx, %ebx
2:
    movq %rsp, %rdi
    call interrupt_dispatch
    testq %rbx, %rbx
    jz 3f
    swapgs
3:
    POP_REGS
    addq $16, %rsp
    iretq

// SYSCALL entry (64-bit user code). IF is masked by FMASK on entry.
.global syscall_entry
syscall_entry:
    swapgs
    movq %rsp, %gs:16
    movq %gs:8, %rsp
    pushq $0x23
    pushq %gs:16
    pushq %r11
    pushq $0x2b
    pushq %rcx
    pushq $0
    pushq $0x100
    PUSH_REGS
    cld
    movq %rsp, %rdi
    sti
    call syscall_dispatch
    cli
    movq %rsp, %rdi
    call user_return_prepare
.global syscall_return
syscall_return:
    // Use SYSRET only for an unmodified-looking 64-bit user frame with a
    // canonical lower-half RIP and no single-stepping; otherwise IRET.
    // A frame rewritten by signal delivery, sigreturn or execve carries a
    // vector other than 0x100 and always returns through IRET (all
    // registers, including rcx and r11, are restored exactly).
    cmpq $0x100, 120(%rsp)
    jne .Lsys_iret
    cmpq $0x2b, 144(%rsp)
    jne .Lsys_iret
    movq 136(%rsp), %rcx
    movq %rcx, %r11
    shlq $16, %r11
    sarq $16, %r11
    cmpq %rcx, %r11
    jne .Lsys_iret
    btq $47, %rcx
    jc .Lsys_iret
    testq $0x100, 152(%rsp)
    jnz .Lsys_iret
    POP_REGS
    movq 16(%rsp), %rcx
    movq 32(%rsp), %r11
    movq 40(%rsp), %rsp
    swapgs
    sysretq
.Lsys_iret:
    POP_REGS
    swapgs
    addq $16, %rsp
.global sys_iret_insn
sys_iret_insn:
    iretq

// void switch_context(u64* save_rsp, u64 new_rsp)
.global switch_context
switch_context:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, (%rdi)
    movq %rsi, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    ret

// First code run by a new kernel thread: rbx = entry, r12 = argument.
.global kthread_trampoline
kthread_trampoline:
    call sched_finish_switch_new
    sti
    movq %r12, %rdi
    call *%rbx
    movq %rax, %rdi
    call kthread_exit_trampoline
    ud2

// First code run by a new user thread (fork/clone/exec): the kernel stack
// top holds a TrapFrame for the return to user mode.
.global user_thread_trampoline
user_thread_trampoline:
    call sched_finish_switch_new
    movq %rsp, %rdi
    call user_thread_entry
    jmp isr_return

// void enter_user_mode(TrapFrame* f): leaves the kernel through `f`, which
// must lie at the top of the current kernel stack (used by init).
.global enter_user_mode
enter_user_mode:
    cli
    movq %rdi, %rsp
    call user_return_prepare
    jmp isr_return

.section .note.GNU-stack,"",@progbits
