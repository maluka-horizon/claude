// User memory access primitives. Each instruction that may fault on a user
// address has an entry in .ex_table (faulting RIP -> fixup RIP). The page
// fault handler first tries to resolve the fault (demand paging, COW); only
// if that fails does it resume at the fixup.

.text
.code64

// u64 __copy_user(void* dst, const void* src, u64 n): returns bytes not copied.
.global __copy_user
__copy_user:
    movq %rdx, %rcx
1:  rep movsb
    xorl %eax, %eax
    ret
2:  movq %rcx, %rax
    ret
.pushsection .ex_table, "a"
    .quad 1b, 2b
.popsection

// u64 __clear_user(void* dst, u64 n): returns bytes not cleared.
.global __clear_user
__clear_user:
    movq %rsi, %rcx
    xorl %eax, %eax
3:  rep stosb
    xorl %eax, %eax
    ret
4:  movq %rcx, %rax
    ret
.pushsection .ex_table, "a"
    .quad 3b, 4b
.popsection

// i64 __strncpy_user(char* dst, const char* src, u64 cap):
// returns the string length (without NUL) if a NUL was copied within cap
// bytes, cap if no NUL was found, or -1 on a fault.
.global __strncpy_user
__strncpy_user:
    xorl %eax, %eax
    testq %rdx, %rdx
    jz 7f
5:  movb (%rsi,%rax), %cl
    movb %cl, (%rdi,%rax)
    testb %cl, %cl
    jz 7f
    incq %rax
    cmpq %rdx, %rax
    jb 5b
7:  ret
6:  movq $-1, %rax
    ret
.pushsection .ex_table, "a"
    .quad 5b, 6b
.popsection

// int __get_user_u32(u32* out, const u32* src): 0 or -1.
.global __get_user_u32
__get_user_u32:
8:  movl (%rsi), %eax
    movl %eax, (%rdi)
    xorl %eax, %eax
    ret
9:  movl $-1, %eax
    ret
.pushsection .ex_table, "a"
    .quad 8b, 9b
.popsection

// int __cmpxchg_user_u32(u32* uaddr, u32* expected, u32 desired): 0 or -1.
// On return *expected holds the value found in memory.
.global __cmpxchg_user_u32
__cmpxchg_user_u32:
    movl (%rsi), %eax
10: lock cmpxchgl %edx, (%rdi)
    movl %eax, (%rsi)
    xorl %eax, %eax
    ret
11: movl $-1, %eax
    ret
.pushsection .ex_table, "a"
    .quad 10b, 11b
.popsection

// int __xchg_user_u32(u32* uaddr, u32* val): 0 or -1; *val receives old value.
.global __atomic_op_user_u32
// int __atomic_op_user_u32(u32* uaddr, u32 op, u32 arg, u32* old)
//   op: 0 set, 1 add, 2 or, 3 andn, 4 xor  (FUTEX_OP semantics)
__atomic_op_user_u32:
    movq %rcx, %r8
12: movl (%rdi), %eax
13: movl %eax, %r9d
    cmpl $0, %esi
    je 20f
    cmpl $1, %esi
    je 21f
    cmpl $2, %esi
    je 22f
    cmpl $3, %esi
    je 23f
    xorl %edx, %r9d
    jmp 30f
20: movl %edx, %r9d
    jmp 30f
21: addl %edx, %r9d
    jmp 30f
22: orl %edx, %r9d
    jmp 30f
23: movl %edx, %r10d
    notl %r10d
    andl %r10d, %r9d
30:
14: lock cmpxchgl %r9d, (%rdi)
    jnz 13b
    movl %eax, (%r8)
    xorl %eax, %eax
    ret
15: movl $-1, %eax
    ret
.pushsection .ex_table, "a"
    .quad 12b, 15b
    .quad 14b, 15b
.popsection

.section .note.GNU-stack,"",@progbits
