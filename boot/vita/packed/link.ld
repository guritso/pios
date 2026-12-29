ENTRY(packed_entry)
SECTIONS {
 .text __scratch : {
    KEEP(*(.entry)) *(.text* .rodata*)
    . = ALIGN(4);
    __blocks = .;
    KEEP(*(.blocks))
    __blocks_end = .;
    . = ALIGN(16);
    __packed_end = .;
 }
 .data : { *(.data* .bss* COMMON) }
 /DISCARD/ : { *(.ARM.exidx* .ARM.extab* .comment .note*) }
 ASSERT(SIZEOF(.data)==0, "extractor needs initialized globals")
 ASSERT(__packed_end<=__scratch_limit, "extractor overlaps stage")
}
