// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// Runs a bare C-SKY ELF program on the CPU core alone: flat RAM and one test device, no radio. This is the
// bench for the CPU checks (V2), where the same C source runs here and natively and the outputs must match.
//
// Memory: RAM at 0x00100000, 14 MB. Everything else is unmapped, and touching it ends the run with an error.
// Test device at 0xF0000000:
//   +0x00 write: one character to standard output
//   +0x04 write: end the run, the value is the exit status
//   +0x08 read:  instructions executed so far (low 32 bits)
//   +0x0C write: 1 = exceptions go to the program's own vector table (default: an exception ends the run)
//   +0x10 write: raise the interrupt line; the value is the vector the CPU is given when it takes it

#include "ck_cpu.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RAM_BASE 0x00100000u
#define RAM_SIZE (14u << 20)
#define DEV_BASE 0xF0000000u

typedef struct {
	ck_cpu_t cpu;
	uint8_t *ram;
	bool done;
	int status;
	bool guest_exceptions;
	unsigned irq_vector;
	bool bus_error;
} bench_t;

static uint32_t bus_read(void *ctx, uint32_t addr, unsigned size)
{
	bench_t *b = ctx;

	if (addr == DEV_BASE + 8)
		return (uint32_t)b->cpu.insns;
	fprintf(stderr, "twin-run: read of unmapped address 0x%08" PRIx32 " (%u bytes) at pc 0x%08" PRIx32 "\n",
	        addr, size, b->cpu.pc);
	b->bus_error = true;
	b->cpu.stop_request = true;
	return 0;
}

static void bus_write(void *ctx, uint32_t addr, unsigned size, uint32_t value)
{
	bench_t *b = ctx;

	switch (addr) {
	case DEV_BASE:
		putchar((int)(value & 0xFF));
		return;
	case DEV_BASE + 4:
		b->done = true;
		b->status = (int)value;
		b->cpu.stop_request = true;
		return;
	case DEV_BASE + 12:
		b->guest_exceptions = value & 1;
		return;
	case DEV_BASE + 16:
		b->irq_vector = value & 0xFF;
		b->cpu.irq_line = true;
		return;
	}
	fprintf(stderr, "twin-run: write of unmapped address 0x%08" PRIx32 " (%u bytes, value 0x%" PRIx32
	        ") at pc 0x%08" PRIx32 "\n", addr, size, value, b->cpu.pc);
	b->bus_error = true;
	b->cpu.stop_request = true;
}

static bool on_exception(void *ctx, ck_cpu_t *cpu, unsigned vector, uint32_t pc)
{
	bench_t *b = ctx;

	(void)cpu;
	if (b->guest_exceptions)
		return false;
	fprintf(stderr, "twin-run: exception %u at pc 0x%08" PRIx32 "\n", vector, pc);
	return true;
}

// The CPU takes the interrupt: hand it the vector and drop the line.
static unsigned irq_ack(void *ctx)
{
	bench_t *b = ctx;

	b->cpu.irq_line = false;
	return b->irq_vector;
}

static uint32_t le32(const uint8_t *p)
{
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

// Loads the PT_LOAD segments of a 32-bit little-endian ELF into RAM. Returns the entry point, or 0.
static uint32_t load_elf(bench_t *b, const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		perror(path);
		return 0;
	}
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t *buf = malloc((size_t)n);
	if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
		fprintf(stderr, "%s: cannot read\n", path);
		fclose(f);
		free(buf);
		return 0;
	}
	fclose(f);
	if (n < 52 || memcmp(buf, "\x7f" "ELF", 4) || buf[4] != 1 || buf[5] != 1) {
		fprintf(stderr, "%s: not a 32-bit little-endian ELF file\n", path);
		free(buf);
		return 0;
	}
	uint32_t entry = le32(buf + 24), phoff = le32(buf + 28);
	unsigned phentsize = le16(buf + 42), phnum = le16(buf + 44);
	for (unsigned i = 0; i < phnum; i++) {
		const uint8_t *ph = buf + phoff + i * phentsize;
		if (le32(ph) != 1)
			continue;
		uint32_t off = le32(ph + 4), vaddr = le32(ph + 8), filesz = le32(ph + 16), memsz = le32(ph + 20);
		if (vaddr < RAM_BASE || vaddr - RAM_BASE > RAM_SIZE || memsz > RAM_SIZE - (vaddr - RAM_BASE) ||
		    off + filesz > (uint32_t)n) {
			fprintf(stderr, "%s: segment at 0x%08" PRIx32 " is outside the bench RAM\n", path, vaddr);
			free(buf);
			return 0;
		}
		memcpy(b->ram + (vaddr - RAM_BASE), buf + off, filesz);
	}
	free(buf);
	return entry;
}

int main(int argc, char **argv)
{
	static bench_t b;
	uint64_t max_insns = 20000000000ull;
	const char *coverage = NULL, *path = NULL;
	bool rotl_mod32 = false;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--max-insns") && i + 1 < argc)
			max_insns = strtoull(argv[++i], NULL, 0);
		else if (!strcmp(argv[i], "--coverage") && i + 1 < argc)
			coverage = argv[++i];
		else if (!strcmp(argv[i], "--rotl-mod32"))
			rotl_mod32 = true;
		else
			path = argv[i];
	}
	if (!path) {
		fprintf(stderr, "usage: twin-run [--max-insns N] [--coverage FILE] [--rotl-mod32] program.elf\n");
		return 2;
	}
	b.ram = calloc(1, RAM_SIZE);
	if (!b.ram || !ck_init(&b.cpu)) {
		fprintf(stderr, "twin-run: out of memory\n");
		return 2;
	}
	ck_add_region(&b.cpu, RAM_BASE, RAM_SIZE, b.ram, true, "ram");
	b.cpu.bus_ctx = &b;
	b.cpu.bus_read = bus_read;
	b.cpu.bus_write = bus_write;
	b.cpu.on_exception = on_exception;
	b.cpu.irq_ack = irq_ack;
	uint32_t entry = load_elf(&b, path);
	if (!entry)
		return 2;
	b.cpu.pc = entry;
	b.cpu.cycles_per_insn = 1;
	b.cpu.rotl_mod32 = rotl_mod32;
	b.cpu.deadline = max_insns;

	ck_stop_t why = ck_run(&b.cpu);
	fflush(stdout);
	if (coverage) {
		FILE *f = fopen(coverage, "a");
		if (f) {
			for (unsigned op = 0; op < CK_OP_COUNT; op++) {
				if (b.cpu.op_count[op])
					fprintf(f, "%s %" PRIu64 "\n", ck_op_name(op), b.cpu.op_count[op]);
			}
			fclose(f);
		}
	}
	if (b.bus_error)
		return 3;
	if (why == CK_STOP_EXCEPTION)
		return 100 + (int)b.cpu.stop_vector;
	if (!b.done) {
		fprintf(stderr, "twin-run: stopped after %" PRIu64 " instructions without an exit (reason %d, pc 0x%08"
		        PRIx32 ")\n", b.cpu.insns, (int)why, b.cpu.pc);
		return 4;
	}
	fprintf(stderr, "twin-run: exit %d after %" PRIu64 " instructions; unaligned reads %" PRIu64 ", writes %"
	        PRIu64 "; rotl over 31: %" PRIu64 "\n", b.status, b.cpu.insns, b.cpu.unaligned_reads,
	        b.cpu.unaligned_writes, b.cpu.rotl_over_31);
	return b.status & 0xFF;
}
