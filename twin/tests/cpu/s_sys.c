// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// System instructions and exceptions on the CPU bench: control registers, psrset and psrclr, breakpoint, divide
// by zero, illegal instruction, an interrupt, and the scaled index instructions.
//
// This program has no native twin: nothing here exists on the build machine. It checks the core against the
// behavior the firmware's own start-up and interrupt code rely on, as RadioFoundry's hardware description
// states it: on entry PSR goes to EPSR and the address to EPC, nothing is pushed, IE and EE are cleared, the
// vector number is put in PSR[23:16], and rte restores PC and PSR. So it guards the model against regressions;
// it does not prove the model matches the chip. That proof is the same program run on the radio (check V5).

#include <stdint.h>
#include <stdio.h>

#define BENCH_GUEST_EXC (*(volatile uint32_t *)0xF000000Cu)

#define PSR_S 0x80000000u
#define PSR_EE 0x00000100u
#define PSR_IE 0x00000040u
#define PSR_VEC(p) (((p) >> 16) & 0xFF)

struct sys_rec {
	uint32_t psr;    // PSR as the handler found it
	uint32_t epsr;
	uint32_t epc;
	uint32_t count;  // handler entries
	uint32_t skip;   // bytes the handler adds to EPC before it returns
};

volatile struct sys_rec sys_rec;
static void *vectors[256] __attribute__((aligned(1024)));

void sys_handler(void);
void do_bkpt(void);
uint32_t do_div(uint32_t a, uint32_t b);
void do_ill(void);
uint32_t do_irq(uint32_t vector);
void do_sync(void);
uint32_t do_ix(uint32_t base, uint32_t index, uint32_t which);
extern char bkpt_at[], div_at[], ill_at[], irq_at[];

__asm__(
	"	.text\n"
	"	.align	2\n"
	"	.globl	sys_handler\n"
	// Saves what it uses on the interrupted stack: the CPU pushes nothing and does not switch stacks.
	"sys_handler:\n"
	"	subi	sp, 16\n"
	"	stw	r0, (sp, 0)\n"
	"	stw	r1, (sp, 4)\n"
	"	stw	r2, (sp, 8)\n"
	"	lrw	r0, sys_rec\n"
	"	mfcr	r1, psr\n"
	"	stw	r1, (r0, 0)\n"
	"	mfcr	r1, epsr\n"
	"	stw	r1, (r0, 4)\n"
	"	ldw	r2, (r0, 12)\n"
	"	addi	r2, 1\n"
	"	stw	r2, (r0, 12)\n"
	"	mfcr	r1, epc\n"
	"	stw	r1, (r0, 8)\n"
	"	ldw	r2, (r0, 16)\n"
	"	addu	r1, r2\n"
	"	mtcr	r1, epc\n"
	"	ldw	r0, (sp, 0)\n"
	"	ldw	r1, (sp, 4)\n"
	"	ldw	r2, (sp, 8)\n"
	"	addi	sp, 16\n"
	"	rte\n"
	"\n"
	"	.globl	do_bkpt\n"
	"	.globl	bkpt_at\n"
	"do_bkpt:\n"
	"bkpt_at:\n"
	"	bkpt\n"
	"	rts\n"
	"\n"
	"	.align	2\n"
	"	.globl	do_div\n"
	"	.globl	div_at\n"
	"do_div:\n"
	"div_at:\n"
	"	divu	r0, r0, r1\n"
	"	rts\n"
	"\n"
	"	.align	2\n"
	"	.globl	do_ill\n"
	"	.globl	ill_at\n"
	"do_ill:\n"
	"ill_at:\n"
	"	.short	0xf800, 0x0000\n"
	"	rts\n"
	"\n"
	// Raises the bench's interrupt line with interrupts off, then turns them on: the interrupt is taken
	// before the instruction at irq_at.
	"	.align	2\n"
	"	.globl	do_irq\n"
	"	.globl	irq_at\n"
	"do_irq:\n"
	"	lrw	r1, 0xF0000010\n"
	"	stw	r0, (r1, 0)\n"
	"	movi	r0, 11\n"
	"	psrset	ie\n"
	"irq_at:\n"
	"	addi	r0, 66\n"
	"	psrclr	ie\n"
	"	rts\n"
	"\n"
	"	.globl	do_sync\n"
	"do_sync:\n"
	"	sync\n"
	"	rts\n"
	"\n"
	"	.align	2\n"
	"	.globl	do_ix\n"
	"do_ix:\n"
	"	cmpnei	r2, 1\n"
	"	bt	1f\n"
	"	ixh	r0, r0, r1\n"
	"	rts\n"
	"1:	cmpnei	r2, 2\n"
	"	bt	2f\n"
	"	ixw	r0, r0, r1\n"
	"	rts\n"
	"2:	ixd	r0, r0, r1\n"
	"	rts\n"
);

static uint32_t get_psr(void)
{
	uint32_t v;
	__asm__ volatile("mfcr %0, psr" : "=r"(v));
	return v;
}

static void set_psr(uint32_t v)
{
	__asm__ volatile("mtcr %0, psr" : : "r"(v));
}

static void set_vbr(uint32_t v)
{
	__asm__ volatile("mtcr %0, vbr" : : "r"(v));
}

static uint32_t get_vbr(void)
{
	uint32_t v;
	__asm__ volatile("mfcr %0, vbr" : "=r"(v));
	return v;
}

static int failures;

static void check(const char *what, uint32_t got, uint32_t want)
{
	if (got == want) {
		printf("ok    %s\n", what);
	} else {
		printf("FAIL  %s: got 0x%08lx, want 0x%08lx\n", what, (unsigned long)got, (unsigned long)want);
		failures++;
	}
}

int main(void)
{
	for (int i = 0; i < 256; i++)
		vectors[i] = (void *)sys_handler;
	set_vbr((uint32_t)vectors);
	BENCH_GUEST_EXC = 1;
	check("vbr reads back", get_vbr(), (uint32_t)vectors);

	uint32_t base = get_psr() & ~1u;   // without the condition bit
	check("psr after start-up", base, PSR_S | PSR_EE);

	__asm__ volatile("psrset ie");
	check("psrset ie", get_psr() & ~1u, base | PSR_IE);
	__asm__ volatile("psrclr ie");
	check("psrclr ie", get_psr() & ~1u, base);
	__asm__ volatile("psrclr ee");
	check("psrclr ee", get_psr() & ~1u, base & ~PSR_EE);
	__asm__ volatile("psrset ee");
	check("psrset ee", get_psr() & ~1u, base);
	__asm__ volatile("psrset ee, ie");
	check("psrset ee, ie", get_psr() & ~1u, base | PSR_IE);
	__asm__ volatile("psrclr ie");
	set_psr(base | PSR_IE);
	check("mtcr psr", get_psr() & ~1u, base | PSR_IE);
	set_psr(base);

	// Breakpoint: a 16-bit instruction the handler steps over.
	sys_rec.count = 0;
	sys_rec.skip = 2;
	do_bkpt();
	check("bkpt: handler ran once", sys_rec.count, 1);
	check("bkpt: epc is the instruction", sys_rec.epc, (uint32_t)bkpt_at);
	check("bkpt: epsr is the psr before", sys_rec.epsr & ~1u, base);
	check("bkpt: vector 7 in psr", PSR_VEC(sys_rec.psr), 7);
	check("bkpt: ie and ee clear, s set, in the handler", sys_rec.psr & (PSR_S | PSR_EE | PSR_IE), PSR_S);
	check("bkpt: psr restored by rte", get_psr() & ~1u, base);

	// Divide by zero: the 32-bit instruction is skipped, so the dividend comes back.
	sys_rec.count = 0;
	sys_rec.skip = 4;
	check("div: 100 / 7", do_div(100, 7), 14);
	check("div: no exception", sys_rec.count, 0);
	check("div by 0: register unchanged", do_div(1234, 0), 1234);
	check("div by 0: handler ran once", sys_rec.count, 1);
	check("div by 0: epc is the instruction", sys_rec.epc, (uint32_t)div_at);
	check("div by 0: vector 3 in psr", PSR_VEC(sys_rec.psr), 3);

	sys_rec.count = 0;
	sys_rec.skip = 4;
	do_ill();
	check("illegal: handler ran once", sys_rec.count, 1);
	check("illegal: epc is the instruction", sys_rec.epc, (uint32_t)ill_at);
	check("illegal: vector 4 in psr", PSR_VEC(sys_rec.psr), 4);

	// Interrupt: held off while IE is clear, taken when IE is set, and the interrupted code carries on.
	sys_rec.count = 0;
	sys_rec.skip = 0;
	check("irq: interrupted code completes", do_irq(40), 77);
	check("irq: handler ran once", sys_rec.count, 1);
	check("irq: epc is the next instruction", sys_rec.epc, (uint32_t)irq_at);
	check("irq: vector 40 in psr", PSR_VEC(sys_rec.psr), 40);
	check("irq: ie and ee clear in the handler", sys_rec.psr & (PSR_S | PSR_EE | PSR_IE), PSR_S);
	check("irq: epsr has ie set", sys_rec.epsr & (PSR_S | PSR_EE | PSR_IE), PSR_S | PSR_EE | PSR_IE);
	check("irq: psr after return", get_psr() & ~1u, base);
	check("irq: taken once only", do_irq(33) + sys_rec.count, 77 + 2);
	check("irq: vector 33 in psr", PSR_VEC(sys_rec.psr), 33);

	do_sync();
	check("ixh", do_ix(1000, 7, 1), 1014);
	check("ixw", do_ix(1000, 7, 2), 1028);
	check("ixd", do_ix(1000, 7, 3), 1056);
	check("ixw wraps", do_ix(0xFFFFFFF0u, 0x40000005u, 2), 4);

	printf("%s\n", failures ? "FAILED" : "all system checks ok");
	return failures ? 1 : 0;
}
