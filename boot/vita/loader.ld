ENTRY(vita_reset)
SECTIONS {
 .reset 0x381000 : { KEEP(*(.reset)) . = ALIGN(4); }
 .cold 0x40004000 : AT(LOADADDR(.reset)+SIZEOF(.reset)) {
   __cold = .; *cold.o(.text* .rodata*) . = ALIGN(4); __cold_end = .;
 }
 __cold_src = LOADADDR(.cold);
 .stage 0x14280000 : AT(LOADADDR(.cold)+SIZEOF(.cold)) {
   __stage = .; *(.handoff) *(EXCLUDE_FILE (*failure.o) .text* .rodata* .data*) . = ALIGN(16); __stage_end = .;
 }
 __stage_src = LOADADDR(.stage);
 .bss (NOLOAD) : { __zero = .; *(.bss* COMMON) . = ALIGN(4); __zero_end = .; }
 /* Failure-only code and font stay in the mapped flash window. */
 __failure_src = LOADADDR(.stage)+SIZEOF(.stage);
 .failure (0x10000000+__failure_src) : AT(__failure_src) {
   *failure.o(.text* .rodata*) . = ALIGN(4);
 }
 /DISCARD/ : { *(.ARM.exidx* .ARM.extab* .comment .note*) }
 ASSERT(__cold_end <= 0x40009000, "cold code outside IRAM")
 ASSERT(__failure_src+SIZEOF(.failure) <= 0x3a8000, "loader overlaps factory NV")
 ASSERT(__zero_end <= 0x14300000, "stage exceeds reserved RAM")
}
