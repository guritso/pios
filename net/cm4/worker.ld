ENTRY(worker)
SECTIONS {
  . = 0x1003c000;
  .text : { KEEP(*(.text.entry)) *(.text*) *(.rodata*) }
  .data : { data_start = .; *(.data*) data_end = .; }
  .bss (NOLOAD) : { bss_start = .; *(.bss*) *(COMMON) bss_end = .; }
  .snapshot (NOLOAD) : { *(.snapshot) }
  ASSERT(data_end - data_start <= 64, "CM4 initial data")
  ASSERT(. <= 0x10048000, "stack overlaps network image")
  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) }
}
