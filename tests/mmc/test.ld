ENTRY(step)
SECTIONS {
    . = 0x14000000;
    .image : { *(.entry) *(.text*) *(.rodata*) *(.data*) }
    .bss : { *(.bss*) *(COMMON) }
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) }
}
ASSERT((step & ~1) == 0x14000000, "Expected synthetic ARM entry")
