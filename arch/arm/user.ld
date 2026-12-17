OUTPUT_FORMAT("elf32-littlearm")
OUTPUT_ARCH(arm)
ENTRY(_start)

PHDRS {
	text PT_LOAD FLAGS(5);
	data PT_LOAD FLAGS(6);
}

SECTIONS {
	. = 0x00400000;
	.text : {
		*(.text._start) *(.text .text.*)
		*(.rodata .rodata.*)
	} :text

	. = ALIGN(0x1000);
	.data : {
		*(.data .data.*)
	} :data
	.bss : {
		*(.bss .bss.*) *(COMMON)
	} :data

	/DISCARD/ : {
		*(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.ARM.attributes)
		*(.note*)
	}
}
