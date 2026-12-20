/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The Radio Twin Authors */
/* Memory of the CPU bench (tools/twin_run.c): 14 MB of RAM at 1 MB. Code, data, heap and stack all live there. */

ENTRY(_start)

MEMORY
{
	RAM (rwx) : ORIGIN = 0x00100000, LENGTH = 14M
}

SECTIONS
{
	.text : {
		KEEP(*(.text.start))
		*(.text*)
		*(.rodata*)
		. = ALIGN(4);
	} > RAM
	.data : {
		*(.data*)
		*(.sdata*)
		. = ALIGN(4);
	} > RAM
	.bss (NOLOAD) : {
		__bss_start = .;
		*(.bss*)
		*(.sbss*)
		*(COMMON)
		. = ALIGN(8);
		__bss_end = .;
	} > RAM
	__heap_start = .;
	__stack_top = ORIGIN(RAM) + LENGTH(RAM) - 16;
	__heap_end = __stack_top - 0x100000;
}
