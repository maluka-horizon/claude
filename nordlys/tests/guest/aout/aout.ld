/* Layout for the a.out test program: text (with read-only data) from BASE,
   data on the next page, bss right after it. BASE is 0x1020 for QMAGIC (the
   32-byte header is the first part of the text page at 0x1000) and 0 for the
   other formats. */
ENTRY(_start)
SECTIONS {
    . = BASE;
    .text : { *(.text.start) *(.text .text.*) *(.rodata .rodata.*) }
    . = ALIGN(4096);
    .data : { *(.data .data.*) }
    .bss : { *(.bss .bss.*) *(COMMON) }
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.got*) *(.igot*) }
}
