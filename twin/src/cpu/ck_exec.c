// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// C-SKY V2 interpreter. Semantics follow the "Operation" and "Description" text of each instruction in the
// vendor's ISA guide, chapter 5. Where the guide leaves a case open, the comment at that case says what this
// core does and that it is a choice.

#include "ck_cpu.h"

#include <stdlib.h>
#include <string.h>

#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "this core reads guest memory with the host's byte order: a little-endian host is required"
#endif

#define DCACHE_SIZE (1u << CK_DCACHE_BITS)

bool ck_init(ck_cpu_t *cpu)
{
	memset(cpu, 0, sizeof *cpu);
	cpu->dcache = calloc(DCACHE_SIZE, sizeof *cpu->dcache);
	if (!cpu->dcache)
		return false;
	for (unsigned i = 0; i < DCACHE_SIZE; i++)
		cpu->dcache[i].pc = 1;   // odd: never a real instruction address
	cpu->cycles_per_insn = 2;
	cpu->deadline = UINT64_MAX;
	cpu->psr = CK_PSR_S;
	// Until a region is added the hints point at an empty one, so the fast paths need no null test.
	cpu->dhint = cpu->chint = &cpu->region[0];
	return true;
}

void ck_free(ck_cpu_t *cpu)
{
	free(cpu->dcache);
	cpu->dcache = NULL;
}

bool ck_add_region(ck_cpu_t *cpu, uint32_t base, uint32_t size, uint8_t *mem, bool writable, const char *name)
{
	if (cpu->nregions >= CK_MAX_REGIONS)
		return false;
	ck_region_t *r = &cpu->region[cpu->nregions++];
	r->base = base;
	r->size = size;
	r->mem = mem;
	r->writable = writable;
	r->name = name;
	return true;
}

uint32_t ck_get_psr(const ck_cpu_t *cpu)
{
	return cpu->psr | cpu->c;
}

void ck_set_psr(ck_cpu_t *cpu, uint32_t psr)
{
	if ((cpu->psr & CK_PSR_S) && !(psr & CK_PSR_S))
		cpu->user_mode_entries++;
	cpu->c = psr & 1;
	cpu->psr = psr & ~1u;
}

// ---- Memory --------------------------------------------------------------------------------------------------

static inline bool in_region(const ck_region_t *r, uint32_t addr, unsigned n)
{
	uint32_t off = addr - r->base;
	return off < r->size && r->size - off >= n;
}

static ck_region_t *find_region(ck_cpu_t *cpu, uint32_t addr, unsigned n)
{
	for (unsigned i = 0; i < cpu->nregions; i++) {
		if (in_region(&cpu->region[i], addr, n))
			return &cpu->region[i];
	}
	return NULL;
}

static inline uint32_t load(const uint8_t *p, unsigned n)
{
	if (n == 4) {
		uint32_t v;
		memcpy(&v, p, 4);
		return v;
	}
	if (n == 2) {
		uint16_t v;
		memcpy(&v, p, 2);
		return v;
	}
	return *p;
}

static inline void store(uint8_t *p, unsigned n, uint32_t v)
{
	if (n == 4) {
		memcpy(p, &v, 4);
	} else if (n == 2) {
		uint16_t h = (uint16_t)v;
		memcpy(p, &h, 2);
	} else {
		*p = (uint8_t)v;
	}
}

static uint32_t slow_read(ck_cpu_t *cpu, uint32_t addr, unsigned n)
{
	ck_region_t *r = find_region(cpu, addr, n);
	if (r) {
		cpu->dhint = r;
		return load(r->mem + (addr - r->base), n);
	}
	return cpu->bus_read ? cpu->bus_read(cpu->bus_ctx, addr, n) : 0;
}

static void slow_write(ck_cpu_t *cpu, uint32_t addr, unsigned n, uint32_t v)
{
	ck_region_t *r = find_region(cpu, addr, n);
	if (r && r->writable) {
		cpu->dhint = r;
		store(r->mem + (addr - r->base), n, v);
		return;
	}
	if (cpu->bus_write)
		cpu->bus_write(cpu->bus_ctx, addr, n, v);
}

static inline uint32_t rd(ck_cpu_t *cpu, uint32_t addr, unsigned n)
{
	const ck_region_t *r = cpu->dhint;
	if (addr & (n - 1))
		cpu->unaligned_reads++;
	if (in_region(r, addr, n))
		return load(r->mem + (addr - r->base), n);
	return slow_read(cpu, addr, n);
}

static inline void wr(ck_cpu_t *cpu, uint32_t addr, unsigned n, uint32_t v)
{
	const ck_region_t *r = cpu->dhint;
	if (addr & (n - 1))
		cpu->unaligned_writes++;
	if (r->writable && in_region(r, addr, n)) {
		store(r->mem + (addr - r->base), n, v);
		return;
	}
	slow_write(cpu, addr, n, v);
}

uint32_t ck_read(ck_cpu_t *cpu, uint32_t addr, unsigned size)
{
	return slow_read(cpu, addr, size);
}

void ck_write(ck_cpu_t *cpu, uint32_t addr, unsigned size, uint32_t value)
{
	slow_write(cpu, addr, size, value);
}

// ---- Exceptions ----------------------------------------------------------------------------------------------

// Takes exception `vec`; `epc` is the address saved for the return. Returns false when the hook asked to stop.
// Entry, as RadioFoundry's hardware spec describes it for this CPU: PSR goes to EPSR and the address to EPC,
// nothing is pushed, IE and EE are cleared, S is set, the vector number goes to PSR[23:16], and the PC is loaded
// from the vector table at VBR.
static bool take_exception(ck_cpu_t *cpu, unsigned vec, uint32_t epc)
{
	uint32_t psr = ck_get_psr(cpu);

	cpu->exceptions[vec & 255]++;
	if (cpu->on_exception && cpu->on_exception(cpu->bus_ctx, cpu, vec, epc)) {
		cpu->stop_reason = CK_STOP_EXCEPTION;
		cpu->stop_vector = vec;
		return false;
	}
	// An exception (not an interrupt) while EE is clear cannot save its state: the CPU reports an unrecoverable
	// error instead. Not confirmed on the radio.
	if (!(psr & CK_PSR_EE) && vec < CK_VEC_IRQ_BASE && vec != CK_VEC_RESET)
		vec = CK_VEC_UNRECOVERABLE;
	cpu->epsr = psr;
	cpu->epc = epc;
	psr &= ~(CK_PSR_IE | CK_PSR_EE | CK_PSR_VEC_MASK);
	psr |= CK_PSR_S | ((uint32_t)vec << CK_PSR_VEC_SHIFT);
	ck_set_psr(cpu, psr);
	cpu->pc = slow_read(cpu, cpu->vbr + vec * 4, 4) & ~1u;
	cpu->halted = false;
	return true;
}

static uint32_t read_cr(ck_cpu_t *cpu, unsigned n, unsigned sel)
{
	if (sel != 0)
		return 0;
	switch (n) {
	case CK_CR_PSR: return ck_get_psr(cpu);
	case CK_CR_VBR: return cpu->vbr;
	case CK_CR_EPSR: return cpu->epsr;
	case CK_CR_FPSR: return cpu->fpsr;
	case CK_CR_EPC: return cpu->epc;
	case CK_CR_FPC: return cpu->fpc;
	}
	return cpu->cr[n & 31];
}

static void write_cr(ck_cpu_t *cpu, unsigned n, unsigned sel, uint32_t v)
{
	if (sel != 0)
		return;
	switch (n) {
	case CK_CR_PSR: ck_set_psr(cpu, v); return;
	case CK_CR_VBR: cpu->vbr = v & ~0x3FFu; return;   // the table is 1 KB aligned
	case CK_CR_EPSR: cpu->epsr = v; return;
	case CK_CR_FPSR: cpu->fpsr = v; return;
	case CK_CR_EPC: cpu->epc = v; return;
	case CK_CR_FPC: cpu->fpc = v; return;
	case CK_CR_CPIDR: return;                          // read-only
	}
	cpu->cr[n & 31] = v;
}

// The IMM5 of psrset and psrclr to PSR bits: bit 0 AF, bit 1 FE, bit 2 IE, bit 3 EE. Bit 4 is reserved.
static uint32_t psr_bits(uint32_t imm)
{
	return ((imm & 1) ? CK_PSR_AF : 0) | ((imm & 2) ? CK_PSR_FE : 0) | ((imm & 4) ? CK_PSR_IE : 0) |
	       ((imm & 8) ? CK_PSR_EE : 0);
}

// Registers of a push or pop list, lowest address first: r4 upward, then r15, then r28.
static unsigned list_regs(uint32_t list, uint8_t regs[10])
{
	unsigned n = 0;
	for (unsigned i = 0; i < (list & 15); i++)
		regs[n++] = (uint8_t)(4 + i);
	if (list & 0x10)
		regs[n++] = 15;
	if (list & 0x100)
		regs[n++] = 28;
	return n;
}

static inline unsigned clz32(uint32_t v)
{
	unsigned n = 0;
	if (!v)
		return 32;
	while (!(v & 0x80000000u)) {
		v <<= 1;
		n++;
	}
	return n;
}

// ---- Run loop ------------------------------------------------------------------------------------------------

ck_stop_t ck_run(ck_cpu_t *cpu)
{
	uint32_t *const R = cpu->r;

	cpu->stop_reason = CK_STOP_NONE;
	for (;;) {
		if (cpu->cycles >= cpu->deadline)
			return cpu->stop_reason = CK_STOP_DEADLINE;
		if (cpu->stop_request) {
			cpu->stop_request = false;
			return cpu->stop_reason = CK_STOP_REQUEST;
		}
		if (cpu->irq_line && (cpu->psr & CK_PSR_IE)) {
			unsigned vec = cpu->irq_ack ? cpu->irq_ack(cpu->bus_ctx) : 0;
			if (vec && !take_exception(cpu, vec, cpu->pc))
				return cpu->stop_reason;
		}
		if (cpu->halted)
			return cpu->stop_reason = CK_STOP_HALTED;

		// Fetch
		const uint32_t pc = cpu->pc;
		const ck_region_t *cr = cpu->chint;
		uint32_t raw;
		unsigned len;
		if (in_region(cr, pc, 4)) {
			const uint8_t *p = cr->mem + (pc - cr->base);
			uint32_t h0 = load(p, 2);
			len = ck_insn_len((uint16_t)h0);
			raw = len == 2 ? h0 : (h0 << 16) | load(p + 2, 2);
		} else {
			ck_region_t *r = find_region(cpu, pc, 2);
			if (!r || (pc & 1)) {
				// Time passes here too: a CPU whose vector leads to nothing faults again and again, and
				// the timers and the watchdog must still run (and the host must get its turn).
				cpu->cycles += cpu->cycles_per_insn;
				if (!take_exception(cpu, CK_VEC_ACCESS, pc))
					return cpu->stop_reason;
				continue;
			}
			cpu->chint = r;
			uint32_t h0 = load(r->mem + (pc - r->base), 2);
			len = ck_insn_len((uint16_t)h0);
			raw = h0;
			if (len == 4) {
				if (!in_region(r, pc, 4)) {
					cpu->cycles += cpu->cycles_per_insn;
					if (!take_exception(cpu, CK_VEC_ACCESS, pc))
						return cpu->stop_reason;
					continue;
				}
				raw = (h0 << 16) | load(r->mem + (pc - r->base) + 2, 2);
			}
		}

		// Decode, through a cache keyed by address and checked against the bytes, so code that changes is
		// decoded again without any invalidation.
		ck_dcache_t *e = &cpu->dcache[(pc >> 1) & (DCACHE_SIZE - 1)];
		if (e->pc != pc || e->raw != raw) {
			ck_decode(raw, len, &e->d);
			e->pc = pc;
			e->raw = raw;
		}
		const ck_insn_t *d = &e->d;
		const unsigned rz = d->rz, rx = d->rx, ry = d->ry;
		const uint32_t imm = d->imm;
		uint32_t next = pc + len;

		cpu->op_count[d->op]++;
		cpu->insns++;
		cpu->cycles += cpu->cycles_per_insn;

#define RAISE(vec) \
	do { \
		if (!take_exception(cpu, (vec), pc)) \
			return cpu->stop_reason; \
		goto done; \
	} while (0)
#define PRIVILEGED() \
	do { \
		if (!(cpu->psr & CK_PSR_S)) \
			RAISE(CK_VEC_PRIVILEGE); \
	} while (0)

		switch ((ck_op_t)d->op) {
		case CK_ADDU: R[rz] = R[rx] + R[ry]; break;
		case CK_ADDC: {
			uint64_t t = (uint64_t)R[rx] + R[ry] + cpu->c;
			R[rz] = (uint32_t)t;
			cpu->c = (uint32_t)(t >> 32);
			break;
		}
		case CK_SUBU: R[rz] = R[rx] - R[ry]; break;
		case CK_SUBC: {
			// rz = rx - ry - !C; C = 1 when there is no borrow
			uint64_t a = R[rx], b = (uint64_t)R[ry] + (1 - cpu->c);
			R[rz] = (uint32_t)(a - b);
			cpu->c = a >= b;
			break;
		}
		case CK_AND: R[rz] = R[rx] & R[ry]; break;
		case CK_ANDN: R[rz] = R[rx] & ~R[ry]; break;
		case CK_OR: R[rz] = R[rx] | R[ry]; break;
		case CK_XOR: R[rz] = R[rx] ^ R[ry]; break;
		case CK_NOR: R[rz] = ~(R[rx] | R[ry]); break;
		// Register shifts take the count from the six low bits; above 31 the result is 0 (the sign for asr).
		case CK_LSL: {
			unsigned n = R[ry] & 63;
			R[rz] = n > 31 ? 0 : R[rx] << n;
			break;
		}
		case CK_LSR: {
			unsigned n = R[ry] & 63;
			R[rz] = n > 31 ? 0 : R[rx] >> n;
			break;
		}
		case CK_ASR: {
			unsigned n = R[ry] & 63;
			uint32_t v = R[rx], sign = (v >> 31) ? ~0u : 0;
			R[rz] = n > 31 ? sign : n == 0 ? v : (v >> n) | (sign << (32 - n));
			break;
		}
		case CK_ROTL: {
			// A count above 31: see rotl_mod32 in ck_cpu.h. The guide says the register is cleared.
			unsigned n = R[ry] & 63;
			uint32_t v = R[rx];
			if (n > 31) {
				cpu->rotl_over_31++;
				if (!cpu->rotl_mod32) {
					R[rz] = 0;
					break;
				}
				n &= 31;
			}
			R[rz] = n == 0 ? v : (v << n) | (v >> (32 - n));
			break;
		}
		case CK_MULT: R[rz] = R[rx] * R[ry]; break;
		case CK_MULSH: R[rz] = (uint32_t)((int32_t)(int16_t)R[rx] * (int32_t)(int16_t)R[ry]); break;
		case CK_DIVU:
			if (R[ry] == 0)
				RAISE(CK_VEC_DIV0);
			R[rz] = R[rx] / R[ry];
			break;
		case CK_DIVS:
			if (R[ry] == 0)
				RAISE(CK_VEC_DIV0);
			// 0x80000000 / -1 is undefined in the guide; this core returns 0x80000000.
			if (R[rx] == 0x80000000u && R[ry] == 0xFFFFFFFFu)
				R[rz] = 0x80000000u;
			else
				R[rz] = (uint32_t)((int32_t)R[rx] / (int32_t)R[ry]);
			break;
		case CK_IXH: R[rz] = R[rx] + (R[ry] << 1); break;
		case CK_IXW: R[rz] = R[rx] + (R[ry] << 2); break;
		case CK_IXD: R[rz] = R[rx] + (R[ry] << 3); break;

		case CK_ADDI: R[rz] = R[rx] + imm; break;
		case CK_SUBI: R[rz] = R[rx] - imm; break;
		case CK_ANDI: R[rz] = R[rx] & imm; break;
		case CK_ANDNI: R[rz] = R[rx] & ~imm; break;
		case CK_ORI: R[rz] = R[rx] | imm; break;
		case CK_XORI: R[rz] = R[rx] ^ imm; break;
		case CK_LSLI: R[rz] = R[rx] << imm; break;
		case CK_LSRI: R[rz] = R[rx] >> imm; break;
		case CK_ASRI: R[rz] = (uint32_t)((int32_t)R[rx] >> imm); break;
		case CK_ROTLI: {
			uint32_t v = R[rx];
			R[rz] = imm ? (v << imm) | (v >> (32 - imm)) : v;
			break;
		}
		// The carry shifts take a count of 1 to 32 and put the last bit shifted out in C.
		case CK_LSLC: {
			uint32_t v = R[rx];
			cpu->c = (v >> (32 - imm)) & 1;
			R[rz] = imm == 32 ? 0 : v << imm;
			break;
		}
		case CK_LSRC: {
			uint32_t v = R[rx];
			cpu->c = (v >> (imm - 1)) & 1;
			R[rz] = imm == 32 ? 0 : v >> imm;
			break;
		}
		case CK_ASRC: {
			uint32_t v = R[rx];
			cpu->c = (v >> (imm - 1)) & 1;
			R[rz] = imm == 32 ? ((v >> 31) ? ~0u : 0) : (uint32_t)((int32_t)v >> imm);
			break;
		}
		case CK_XSR: {
			// Rotate the 33-bit value {rx, C} right; the result's low bit is the new C.
			uint64_t t = ((uint64_t)R[rx] << 1) | cpu->c;
			t = ((t >> imm) | (t << (33 - imm))) & 0x1FFFFFFFFull;
			R[rz] = (uint32_t)(t >> 1);
			cpu->c = (uint32_t)(t & 1);
			break;
		}
		case CK_BCLRI: R[rz] = R[rx] & ~(1u << imm); break;
		case CK_BSETI: R[rz] = R[rx] | (1u << imm); break;
		case CK_DECGT: R[rz] = R[rx] - imm; cpu->c = (int32_t)R[rz] > 0; break;
		case CK_DECLT: R[rz] = R[rx] - imm; cpu->c = (int32_t)R[rz] < 0; break;
		case CK_DECNE: R[rz] = R[rx] - imm; cpu->c = R[rz] != 0; break;
		case CK_INCF: if (!cpu->c) R[rz] = R[rx] + imm; break;
		case CK_INCT: if (cpu->c) R[rz] = R[rx] + imm; break;
		case CK_DECF: if (!cpu->c) R[rz] = R[rx] - imm; break;
		case CK_DECT: if (cpu->c) R[rz] = R[rx] - imm; break;

		case CK_MOV: R[rz] = R[rx]; break;
		case CK_MOVI: R[rz] = imm; break;
		case CK_MOVIH: R[rz] = imm << 16; break;
		case CK_BMASKI: R[rz] = imm >= 32 ? ~0u : (1u << imm) - 1; break;
		case CK_MVC: R[rz] = cpu->c; break;
		case CK_MVCV: R[rz] = cpu->c ^ 1; break;
		case CK_CLRF: if (!cpu->c) R[rz] = 0; break;
		case CK_CLRT: if (cpu->c) R[rz] = 0; break;
		case CK_ABS: {
			uint32_t v = R[rx];
			R[rz] = (v >> 31) ? 0u - v : v;   // 0x80000000 stays 0x80000000
			break;
		}
		case CK_FF0: R[rz] = clz32(~R[rx]); break;
		case CK_FF1: R[rz] = clz32(R[rx]); break;
		case CK_BREV: {
			uint32_t v = R[rx], o = 0;
			for (unsigned i = 0; i < 32; i++)
				o |= ((v >> i) & 1) << (31 - i);
			R[rz] = o;
			break;
		}
		case CK_REVB: {
			uint32_t v = R[rx];
			R[rz] = (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24);
			break;
		}
		case CK_REVH: {
			uint32_t v = R[rx];
			R[rz] = ((v >> 8) & 0x00FF00FF) | ((v << 8) & 0xFF00FF00);
			break;
		}
		case CK_BGENR: R[rz] = (R[rx] & 0x20) ? 0 : 1u << (R[rx] & 31); break;
		case CK_ZEXTB: R[rz] = R[rx] & 0xFF; break;
		case CK_ZEXTH: R[rz] = R[rx] & 0xFFFF; break;
		case CK_SEXTB: R[rz] = (uint32_t)(int32_t)(int8_t)R[rx]; break;
		case CK_SEXTH: R[rz] = (uint32_t)(int32_t)(int16_t)R[rx]; break;
		case CK_ZEXT:
		case CK_SEXT: {
			// rz = rx[msb:lsb], msb = imm, lsb = imm2. msb below lsb is not a valid operand; the result is 0.
			unsigned msb = imm, lsb = d->imm2;
			if (msb < lsb) {
				R[rz] = 0;
				break;
			}
			unsigned w = msb - lsb + 1;
			uint32_t v = R[rx] >> lsb;
			if (w < 32) {
				v &= (1u << w) - 1;
				if (d->op == CK_SEXT && (v >> (w - 1)))
					v |= ~0u << w;
			}
			R[rz] = v;
			break;
		}
		case CK_INS: {
			// rz[msb:lsb] = rx[msb-lsb:0], msb = imm, lsb = imm2; bits above 31 fall off
			unsigned lsb = d->imm2, w = imm - lsb + 1;
			uint32_t mask = w >= 32 ? ~0u : (1u << w) - 1;
			R[rz] = (R[rz] & ~(mask << lsb)) | ((R[rx] & mask) << lsb);
			break;
		}
		case CK_XTRB0: R[rz] = R[rx] >> 24; cpu->c = R[rz] != 0; break;
		case CK_XTRB1: R[rz] = (R[rx] >> 16) & 0xFF; cpu->c = R[rz] != 0; break;
		case CK_XTRB2: R[rz] = (R[rx] >> 8) & 0xFF; cpu->c = R[rz] != 0; break;
		case CK_XTRB3: R[rz] = R[rx] & 0xFF; cpu->c = R[rz] != 0; break;

		case CK_CMPHS: cpu->c = R[rx] >= R[ry]; break;
		case CK_CMPLT: cpu->c = (int32_t)R[rx] < (int32_t)R[ry]; break;
		case CK_CMPNE: cpu->c = R[rx] != R[ry]; break;
		case CK_CMPHSI: cpu->c = R[rx] >= imm; break;
		case CK_CMPLTI: cpu->c = (int32_t)R[rx] < (int32_t)imm; break;
		case CK_CMPNEI: cpu->c = R[rx] != imm; break;
		case CK_TST: cpu->c = (R[rx] & R[ry]) != 0; break;
		case CK_TSTNBZ: {
			uint32_t v = R[rx];
			cpu->c = (v & 0xFF) && (v & 0xFF00) && (v & 0xFF0000) && (v & 0xFF000000u);
			break;
		}
		case CK_BTSTI: cpu->c = (R[rx] >> imm) & 1; break;

		case CK_LD_B: R[rz] = rd(cpu, R[rx] + imm, 1); break;
		case CK_LD_H: R[rz] = rd(cpu, R[rx] + imm, 2); break;
		case CK_LD_W: R[rz] = rd(cpu, R[rx] + imm, 4); break;
		case CK_LD_BS: R[rz] = (uint32_t)(int32_t)(int8_t)rd(cpu, R[rx] + imm, 1); break;
		case CK_LD_HS: R[rz] = (uint32_t)(int32_t)(int16_t)rd(cpu, R[rx] + imm, 2); break;
		case CK_ST_B: wr(cpu, R[rx] + imm, 1, R[rz]); break;
		case CK_ST_H: wr(cpu, R[rx] + imm, 2, R[rz]); break;
		case CK_ST_W: wr(cpu, R[rx] + imm, 4, R[rz]); break;
		case CK_LDR_B: R[rz] = rd(cpu, R[rx] + (R[ry] << d->sh), 1); break;
		case CK_LDR_H: R[rz] = rd(cpu, R[rx] + (R[ry] << d->sh), 2); break;
		case CK_LDR_W: R[rz] = rd(cpu, R[rx] + (R[ry] << d->sh), 4); break;
		case CK_LDR_BS: R[rz] = (uint32_t)(int32_t)(int8_t)rd(cpu, R[rx] + (R[ry] << d->sh), 1); break;
		case CK_LDR_HS: R[rz] = (uint32_t)(int32_t)(int16_t)rd(cpu, R[rx] + (R[ry] << d->sh), 2); break;
		case CK_STR_B: wr(cpu, R[rx] + (R[ry] << d->sh), 1, R[rz]); break;
		case CK_STR_H: wr(cpu, R[rx] + (R[ry] << d->sh), 2, R[rz]); break;
		case CK_STR_W: wr(cpu, R[rx] + (R[ry] << d->sh), 4, R[rz]); break;
		case CK_LDM: {
			uint32_t addr = R[rx];
			for (unsigned n = 0; n <= imm; n++)
				R[ry + n] = rd(cpu, addr + 4 * n, 4);
			break;
		}
		case CK_STM: {
			uint32_t addr = R[rx];
			for (unsigned n = 0; n <= imm; n++)
				wr(cpu, addr + 4 * n, 4, R[ry + n]);
			break;
		}
		case CK_PUSH: {
			// The first register of the list ends at the lowest address, where pop reads it back first.
			uint8_t regs[10];
			unsigned n = list_regs(imm, regs);
			uint32_t sp = R[14] - 4 * n;
			for (unsigned i = 0; i < n; i++)
				wr(cpu, sp + 4 * i, 4, R[regs[i]]);
			R[14] = sp;
			break;
		}
		case CK_POP: {
			// Loads the list, then returns through r15 whether or not the list held it.
			uint8_t regs[10];
			unsigned n = list_regs(imm, regs);
			uint32_t sp = R[14];
			for (unsigned i = 0; i < n; i++)
				R[regs[i]] = rd(cpu, sp + 4 * i, 4);
			R[14] = sp + 4 * n;
			next = R[15] & ~1u;
			break;
		}
		case CK_LRW: R[rz] = rd(cpu, (pc + imm) & ~3u, 4); break;

		case CK_BR: next = pc + imm; break;
		case CK_BT: if (cpu->c) next = pc + imm; break;
		case CK_BF: if (!cpu->c) next = pc + imm; break;
		case CK_BSR: R[15] = pc + 4; next = pc + imm; break;
		case CK_BEZ: if (R[rx] == 0) next = pc + imm; break;
		case CK_BNEZ: if (R[rx] != 0) next = pc + imm; break;
		case CK_BHZ: if ((int32_t)R[rx] > 0) next = pc + imm; break;
		case CK_BLSZ: if ((int32_t)R[rx] <= 0) next = pc + imm; break;
		case CK_BLZ: if ((int32_t)R[rx] < 0) next = pc + imm; break;
		case CK_BHSZ: if ((int32_t)R[rx] >= 0) next = pc + imm; break;
		case CK_JMP: next = R[rx] & ~1u; break;
		case CK_JSR: {
			// The guide writes "R15 = PC + 4" for both sizes; the link must be the next instruction, so the
			// 16-bit form links PC + 2.
			uint32_t target = R[rx] & ~1u;
			R[15] = pc + len;
			next = target;
			break;
		}
		case CK_JMPI: next = rd(cpu, (pc + imm) & ~3u, 4) & ~1u; break;
		case CK_JSRI: R[15] = pc + 4; next = rd(cpu, (pc + imm) & ~3u, 4) & ~1u; break;

		case CK_MFCR:
			PRIVILEGED();
			R[rz] = read_cr(cpu, imm, d->imm2);
			break;
		case CK_MTCR:
			PRIVILEGED();
			write_cr(cpu, imm, d->imm2, R[rx]);
			break;
		case CK_PSRCLR:
			PRIVILEGED();
			cpu->psr &= ~psr_bits(imm);
			break;
		case CK_PSRSET:
			PRIVILEGED();
			cpu->psr |= psr_bits(imm);
			break;
		case CK_RTE:
			PRIVILEGED();
			ck_set_psr(cpu, cpu->epsr);
			next = cpu->epc & ~1u;
			break;
		case CK_RFI:
			PRIVILEGED();
			ck_set_psr(cpu, cpu->fpsr);
			next = cpu->fpc & ~1u;
			break;
		case CK_TRAP:
			// EPC is the trap instruction itself: the handler steps over it. Not confirmed on the radio.
			RAISE(CK_VEC_TRAP0 + imm);
		case CK_BKPT:
			RAISE(CK_VEC_BREAKPOINT);
		case CK_WAIT:
		case CK_DOZE:
		case CK_STOP:
			PRIVILEGED();
			cpu->halted = true;
			break;
		case CK_SYNC:
			break;
		case CK_NIE:
			PRIVILEGED();
			wr(cpu, R[14] - 4, 4, cpu->epc);
			wr(cpu, R[14] - 8, 4, cpu->epsr);
			R[14] -= 8;
			cpu->psr |= CK_PSR_EE | CK_PSR_IE;
			break;
		case CK_NIR:
			PRIVILEGED();
			cpu->epsr = rd(cpu, R[14], 4);
			cpu->epc = rd(cpu, R[14] + 4, 4);
			R[14] += 8;
			ck_set_psr(cpu, cpu->epsr);
			next = cpu->epc & ~1u;
			break;
		case CK_IPUSH: {
			static const uint8_t regs[6] = { 0, 1, 2, 3, 12, 13 };
			uint32_t sp = R[14] - 24;
			for (unsigned i = 0; i < 6; i++)
				wr(cpu, sp + 4 * i, 4, R[regs[i]]);
			R[14] = sp;
			break;
		}
		case CK_IPOP: {
			static const uint8_t regs[6] = { 0, 1, 2, 3, 12, 13 };
			uint32_t sp = R[14];
			for (unsigned i = 0; i < 6; i++)
				R[regs[i]] = rd(cpu, sp + 4 * i, 4);
			R[14] = sp + 24;
			break;
		}
		case CK_ILLEGAL:
		case CK_OP_COUNT:
			RAISE(CK_VEC_ILLEGAL);
		}
		cpu->pc = next;
done:
		;
#undef RAISE
#undef PRIVILEGED
	}
}
