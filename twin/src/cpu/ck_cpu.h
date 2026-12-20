// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// C-SKY V2 CPU core for the CK803S: decoder, interpreter and disassembler.
//
// Sources: the vendor's public "CSKY Architecture user guide" (ISA v1.15.17) for encodings and semantics, the
// public C-SKY V2 ABI manual for the control register numbers, and RadioFoundry's hardware specs (MIT) for the
// status register bits and the exception entry that the CK803S in the HR_C7000 shows. No firmware source and no
// disassembly of vendor code went into this file.
//
// Not modeled: high registers as a separate bank, the alternate register file, DSP and floating point, the MPU,
// caches, and exact instruction timing.

#ifndef CK_CPU_H
#define CK_CPU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// ---- Decoded instruction -------------------------------------------------------------------------------------

typedef enum {
	CK_ILLEGAL = 0,
	// rz = rx op ry
	CK_ADDU, CK_ADDC, CK_SUBU, CK_SUBC, CK_AND, CK_ANDN, CK_OR, CK_XOR, CK_NOR,
	CK_LSL, CK_LSR, CK_ASR, CK_ROTL, CK_MULT, CK_MULSH, CK_DIVU, CK_DIVS, CK_IXH, CK_IXW, CK_IXD,
	// rz = rx op imm
	CK_ADDI, CK_SUBI, CK_ANDI, CK_ANDNI, CK_ORI, CK_XORI, CK_LSLI, CK_LSRI, CK_ASRI, CK_ROTLI,
	CK_LSLC, CK_LSRC, CK_ASRC, CK_XSR, CK_BCLRI, CK_BSETI,
	CK_DECGT, CK_DECLT, CK_DECNE, CK_INCF, CK_INCT, CK_DECF, CK_DECT,
	// moves and unary
	CK_MOV, CK_MOVI, CK_MOVIH, CK_BMASKI, CK_MVC, CK_MVCV, CK_CLRF, CK_CLRT,
	CK_ABS, CK_FF0, CK_FF1, CK_BREV, CK_REVB, CK_REVH, CK_BGENR,
	CK_ZEXTB, CK_ZEXTH, CK_SEXTB, CK_SEXTH, CK_ZEXT, CK_SEXT, CK_INS,
	CK_XTRB0, CK_XTRB1, CK_XTRB2, CK_XTRB3,   // also set C
	// compare and test: only the C bit changes
	CK_CMPHS, CK_CMPLT, CK_CMPNE, CK_CMPHSI, CK_CMPLTI, CK_CMPNEI, CK_TST, CK_TSTNBZ, CK_BTSTI,
	// memory
	CK_LD_B, CK_LD_H, CK_LD_W, CK_LD_BS, CK_LD_HS, CK_ST_B, CK_ST_H, CK_ST_W,
	CK_LDR_B, CK_LDR_H, CK_LDR_W, CK_LDR_BS, CK_LDR_HS, CK_STR_B, CK_STR_H, CK_STR_W,
	CK_LDM, CK_STM, CK_PUSH, CK_POP, CK_LRW,
	// flow
	CK_BR, CK_BT, CK_BF, CK_BSR, CK_BEZ, CK_BNEZ, CK_BHZ, CK_BLSZ, CK_BLZ, CK_BHSZ,
	CK_JMP, CK_JSR, CK_JMPI, CK_JSRI,
	// system
	CK_MFCR, CK_MTCR, CK_PSRCLR, CK_PSRSET, CK_RTE, CK_RFI, CK_TRAP, CK_BKPT,
	CK_WAIT, CK_DOZE, CK_STOP, CK_SYNC, CK_NIE, CK_NIR, CK_IPUSH, CK_IPOP,
	CK_OP_COUNT
} ck_op_t;

// How the operands are written in assembly; the disassembler uses it, the interpreter does not.
typedef enum {
	CK_F_NONE,   //
	CK_F_Z,      // rz
	CK_F_X,      // rx
	CK_F_ZX,     // rz, rx
	CK_F_ZY,     // rz, ry          (16-bit two-operand forms: rz = rz op ry)
	CK_F_ZXY,    // rz, rx, ry
	CK_F_XY,     // rx, ry
	CK_F_ZI,     // rz, imm
	CK_F_XI,     // rx, imm
	CK_F_ZXI,    // rz, rx, imm
	CK_F_ZXII,   // rz, rx, imm, imm2
	CK_F_MEM,    // rz, (rx, 0xdisp)
	CK_F_MEMR,   // rz, (rx, ry << sh)
	CK_F_BR,     // 0xtarget
	CK_F_XBR,    // rx, 0xtarget
	CK_F_LRW,    // rz, 0xaddress-of-literal
	CK_F_LIT,    // 0xaddress-of-literal
	CK_F_LIST,   // push and pop register list
	CK_F_LDM,    // ry-rN, (rx)
	CK_F_MFCR,   // rz, cr<imm, imm2>
	CK_F_MTCR,   // rx, cr<imm, imm2>
	CK_F_PSR,    // ee, ie, fe, af
	CK_F_I,      // imm
} ck_fmt_t;

typedef struct {
	uint8_t op;    // ck_op_t
	uint8_t len;   // 2 or 4 bytes
	uint8_t fmt;   // ck_fmt_t
	uint8_t rz, rx, ry;
	uint8_t sh;    // index shift of the ldr and str forms
	uint32_t imm;  // immediate, already scaled, offset and sign-extended; branch offsets are relative to the instruction
	uint32_t imm2;
} ck_insn_t;

// Length in bytes of the instruction whose first half-word is `first`.
static inline unsigned ck_insn_len(uint16_t first)
{
	return (first >> 14) == 3 ? 4 : 2;
}

// Decodes one instruction. `word` is the half-word for a 16-bit instruction; for a 32-bit instruction it is
// (first half-word << 16) | second half-word, the order a disassembly listing prints. An encoding this core does
// not implement decodes as CK_ILLEGAL.
void ck_decode(uint32_t word, unsigned len, ck_insn_t *d);

// Writes the instruction as text: the mnemonic to `mnem`, the operands to `ops`. `pc` is the instruction's address.
void ck_disasm(const ck_insn_t *d, uint32_t pc, char *mnem, size_t mnem_size, char *ops, size_t ops_size);

const char *ck_op_name(unsigned op);

// ---- CPU state -----------------------------------------------------------------------------------------------

// Status register bits.
#define CK_PSR_C    (1u << 0)
#define CK_PSR_AF   (1u << 1)
#define CK_PSR_FE   (1u << 4)
#define CK_PSR_IE   (1u << 6)
#define CK_PSR_IC   (1u << 7)
#define CK_PSR_EE   (1u << 8)
#define CK_PSR_MM   (1u << 9)
#define CK_PSR_VEC_SHIFT 16
#define CK_PSR_VEC_MASK  (0xFFu << CK_PSR_VEC_SHIFT)
#define CK_PSR_S    (1u << 31)

// Exception vectors.
enum {
	CK_VEC_RESET = 0, CK_VEC_MISALIGNED = 1, CK_VEC_ACCESS = 2, CK_VEC_DIV0 = 3, CK_VEC_ILLEGAL = 4,
	CK_VEC_PRIVILEGE = 5, CK_VEC_TRACE = 6, CK_VEC_BREAKPOINT = 7, CK_VEC_UNRECOVERABLE = 8,
	CK_VEC_TRAP0 = 16, CK_VEC_IRQ_BASE = 32,
};

// Control registers, cr<n, 0>.
enum {
	CK_CR_PSR = 0, CK_CR_VBR = 1, CK_CR_EPSR = 2, CK_CR_FPSR = 3, CK_CR_EPC = 4, CK_CR_FPC = 5,
	CK_CR_GCR = 11, CK_CR_GSR = 12, CK_CR_CPIDR = 13,
};

typedef struct ck_cpu ck_cpu_t;

// A block of directly addressable memory. Everything outside every region goes to the bus callbacks.
typedef struct {
	uint32_t base;
	uint32_t size;
	uint8_t *mem;
	bool writable;       // a write to a read-only region goes to the bus write callback
	const char *name;
} ck_region_t;

#define CK_MAX_REGIONS 8
#define CK_DCACHE_BITS 16

typedef uint32_t (*ck_bus_read_fn)(void *ctx, uint32_t addr, unsigned size);
typedef void (*ck_bus_write_fn)(void *ctx, uint32_t addr, unsigned size, uint32_t value);
// Called when the CPU takes an interrupt; returns the vector number (32 and up).
typedef unsigned (*ck_irq_ack_fn)(void *ctx);
// Called on every exception before it is taken. Returning true stops the run loop instead (the state is left as
// it was before the instruction, with `stop_reason` set).
typedef bool (*ck_exception_fn)(void *ctx, ck_cpu_t *cpu, unsigned vector, uint32_t pc);

typedef enum {
	CK_STOP_NONE = 0,
	CK_STOP_DEADLINE,    // `cycles` reached `deadline`
	CK_STOP_REQUEST,     // someone set `stop_request`
	CK_STOP_EXCEPTION,   // the exception hook asked to stop
	CK_STOP_HALTED,      // wait, doze or stop with no interrupt pending: the caller advances time
} ck_stop_t;

typedef struct {
	uint32_t pc;
	uint32_t raw;
	ck_insn_t d;
} ck_dcache_t;

struct ck_cpu {
	uint32_t r[32];
	uint32_t pc;
	uint32_t psr;          // without the C bit
	uint32_t c;            // condition/carry bit, 0 or 1
	uint32_t vbr, epsr, epc, fpsr, fpc;
	uint32_t cr[32];       // the other control registers of select 0: plain storage
	bool halted;           // in wait, doze or stop

	// Virtual time. One instruction costs `cycles_per_insn` cycles of the CPU clock.
	uint64_t cycles;
	uint64_t deadline;
	uint32_t cycles_per_insn;
	uint64_t insns;

	// Interrupt request line from the interrupt controller: level, checked before every instruction.
	bool irq_line;
	bool stop_request;
	ck_stop_t stop_reason;
	unsigned stop_vector;

	ck_region_t region[CK_MAX_REGIONS];
	unsigned nregions;
	ck_region_t *dhint;    // last region a data access hit
	ck_region_t *chint;    // last region an instruction fetch hit

	void *bus_ctx;
	ck_bus_read_fn bus_read;
	ck_bus_write_fn bus_write;
	ck_irq_ack_fn irq_ack;
	ck_exception_fn on_exception;

	// Statistics.
	uint64_t op_count[CK_OP_COUNT];
	uint64_t unaligned_reads, unaligned_writes;
	// Open hardware question. For rotl with a count above 31 the vendor's guide says the result is 0. The
	// compiler assumes a rotate by 32 leaves the value as it is (it builds a rotate right by n as a rotate left
	// by 32 - n). false follows the guide; true rotates by the count modulo 32. `rotl_over_31` counts how often
	// the case ran, so a run shows whether the answer matters to it.
	bool rotl_mod32;
	uint64_t rotl_over_31;
	// User mode has its own stack pointer on the chip (R14 is banked; supervisor code reaches the user one as
	// CR<14,1>). The twin has one R14, so a program that leaves supervisor mode is beyond the model: counted here.
	uint64_t user_mode_entries;
	uint64_t exceptions[256];

	ck_dcache_t *dcache;
};

// Sets everything to zero and allocates the decode cache. Returns false when out of memory.
bool ck_init(ck_cpu_t *cpu);
void ck_free(ck_cpu_t *cpu);
// Adds a memory region; `mem` stays owned by the caller. Returns false when the table is full.
bool ck_add_region(ck_cpu_t *cpu, uint32_t base, uint32_t size, uint8_t *mem, bool writable, const char *name);

uint32_t ck_get_psr(const ck_cpu_t *cpu);
void ck_set_psr(ck_cpu_t *cpu, uint32_t psr);

// Runs until `cycles` reaches `deadline` or something asks to stop. Returns the reason.
ck_stop_t ck_run(ck_cpu_t *cpu);

// Memory access as the CPU sees it (regions first, then the bus). For loaders, debuggers and device models.
uint32_t ck_read(ck_cpu_t *cpu, uint32_t addr, unsigned size);
void ck_write(ck_cpu_t *cpu, uint32_t addr, unsigned size, uint32_t value);

#endif
