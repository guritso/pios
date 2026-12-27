ENTRY(vita_reset)
SECTIONS {
 .reset 0x381000 : { KEEP(*(.reset)) . = ALIGN(4); }
 .cold 0x40004000 : AT(LOADADDR(.reset)+SIZEOF(.reset)) {
   __cold = .; *cold.o(.text* .rodata*) . = ALIGN(4); __cold_end = .;
 }
 __cold_src = LOADADDR(.cold);
 .stage 0x14280000 : AT(LOADADDR(.cold)+SIZEOF(.cold)) {
   __stage = .; *(.handoff) *(.text* .rodata* .data*) . = ALIGN(4); __stage_end = .;
 }
 __stage_src = LOADADDR(.stage);
 .bss (NOLOAD) : { __zero = .; *(.bss* COMMON) . = ALIGN(4); __zero_end = .; }
 /DISCARD/ : { *(.ARM.exidx* .ARM.extab* .comment .note*) }
 ASSERT(__cold_end <= 0x40009000, "cold code outside IRAM")
 ASSERT(__stage_src+SIZEOF(.stage) <= 0x3a8000, "loader overlaps factory NV")
 ASSERT(__zero_end <= 0x14300000, "stage exceeds reserved RAM")
}
