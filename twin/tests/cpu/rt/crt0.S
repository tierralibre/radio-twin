// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// Start-up for the CPU bench programs (tools/twin_run.c): supervisor mode with exceptions enabled, a stack,
// a clear .bss, then main. The return value of main goes to the bench's exit register.

	.text
	.section .text.start, "ax"
	.globl _start
_start:
	lrw	r0, 0x80000100
	mtcr	r0, psr
	lrw	r0, __stack_top
	mov	sp, r0
	lrw	r0, __bss_start
	lrw	r1, __bss_end
	movi	r2, 0
1:	cmphs	r0, r1
	bt	2f
	stw	r2, (r0, 0)
	addi	r0, 4
	br	1b
2:	jbsr	main
	lrw	r1, 0xF0000004
	stw	r0, (r1, 0)
3:	br	3b
