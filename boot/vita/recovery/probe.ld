ENTRY(_start)
SECTIONS {
 . = 0x14000000;
 .text : { KEEP(*(.start)) *(.text*) *(.rodata*) *(.data*) . = ALIGN(4); }
 .bss (NOLOAD) : { . = ALIGN(4); __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end = .; }
 /DISCARD/ : { *(.ARM.exidx* .ARM.extab* .comment .note*) }
 ASSERT(__bss_end < 0x14100000, "probe collides with scratch")
}
