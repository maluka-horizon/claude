/* ELF note that marks a binary as a native Nordlys program (PT_NOTE).
 * The kernel selects the Native personality for ELF64 images that carry
 * it; all other ELF images run with the Linux personality. */
    .section .note.nordlys, "a", @note
    .p2align 2
    .long 8          /* namesz: "Nordlys\0" */
    .long 4          /* descsz */
    .long 1          /* type: NT_NORDLYS_ABI */
    .asciz "Nordlys"
    .long 1          /* ABI version */
    .section .note.GNU-stack, "", @progbits
