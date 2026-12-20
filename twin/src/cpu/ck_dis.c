// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// Disassembler. The text follows GNU objdump's spelling closely enough to compare the two operand by operand
// (tools/v1_decoder_check.py): the same mnemonics, register names and operand order.

#include "ck_cpu.h"

#include <stdio.h>
#include <string.h>

static const char *const op_names[CK_OP_COUNT] = {
	[CK_ILLEGAL] = "illegal",
	[CK_ADDU] = "addu", [CK_ADDC] = "addc", [CK_SUBU] = "subu", [CK_SUBC] = "subc", [CK_AND] = "and",
	[CK_ANDN] = "andn", [CK_OR] = "or", [CK_XOR] = "xor", [CK_NOR] = "nor", [CK_LSL] = "lsl", [CK_LSR] = "lsr",
	[CK_ASR] = "asr", [CK_ROTL] = "rotl", [CK_MULT] = "mult", [CK_MULSH] = "mulsh", [CK_DIVU] = "divu",
	[CK_DIVS] = "divs", [CK_IXH] = "ixh", [CK_IXW] = "ixw", [CK_IXD] = "ixd",
	[CK_ADDI] = "addi", [CK_SUBI] = "subi", [CK_ANDI] = "andi", [CK_ANDNI] = "andni", [CK_ORI] = "ori",
	[CK_XORI] = "xori", [CK_LSLI] = "lsli", [CK_LSRI] = "lsri", [CK_ASRI] = "asri", [CK_ROTLI] = "rotli",
	[CK_LSLC] = "lslc", [CK_LSRC] = "lsrc", [CK_ASRC] = "asrc", [CK_XSR] = "xsr", [CK_BCLRI] = "bclri",
	[CK_BSETI] = "bseti", [CK_DECGT] = "decgt", [CK_DECLT] = "declt", [CK_DECNE] = "decne",
	[CK_INCF] = "incf", [CK_INCT] = "inct", [CK_DECF] = "decf", [CK_DECT] = "dect",
	[CK_MOV] = "mov", [CK_MOVI] = "movi", [CK_MOVIH] = "movih", [CK_BMASKI] = "bmaski", [CK_MVC] = "mvc",
	[CK_MVCV] = "mvcv", [CK_CLRF] = "clrf", [CK_CLRT] = "clrt",
	[CK_ABS] = "abs", [CK_FF0] = "ff0", [CK_FF1] = "ff1", [CK_BREV] = "brev", [CK_REVB] = "revb",
	[CK_REVH] = "revh", [CK_BGENR] = "bgenr",
	[CK_ZEXTB] = "zextb", [CK_ZEXTH] = "zexth", [CK_SEXTB] = "sextb", [CK_SEXTH] = "sexth", [CK_ZEXT] = "zext",
	[CK_SEXT] = "sext", [CK_INS] = "ins",
	[CK_XTRB0] = "xtrb0", [CK_XTRB1] = "xtrb1", [CK_XTRB2] = "xtrb2", [CK_XTRB3] = "xtrb3",
	[CK_CMPHS] = "cmphs", [CK_CMPLT] = "cmplt", [CK_CMPNE] = "cmpne", [CK_CMPHSI] = "cmphsi",
	[CK_CMPLTI] = "cmplti", [CK_CMPNEI] = "cmpnei", [CK_TST] = "tst", [CK_TSTNBZ] = "tstnbz", [CK_BTSTI] = "btsti",
	[CK_LD_B] = "ld.b", [CK_LD_H] = "ld.h", [CK_LD_W] = "ld.w", [CK_LD_BS] = "ld.bs", [CK_LD_HS] = "ld.hs",
	[CK_ST_B] = "st.b", [CK_ST_H] = "st.h", [CK_ST_W] = "st.w",
	[CK_LDR_B] = "ldr.b", [CK_LDR_H] = "ldr.h", [CK_LDR_W] = "ldr.w", [CK_LDR_BS] = "ldr.bs",
	[CK_LDR_HS] = "ldr.hs", [CK_STR_B] = "str.b", [CK_STR_H] = "str.h", [CK_STR_W] = "str.w",
	[CK_LDM] = "ldm", [CK_STM] = "stm", [CK_PUSH] = "push", [CK_POP] = "pop", [CK_LRW] = "lrw",
	[CK_BR] = "br", [CK_BT] = "bt", [CK_BF] = "bf", [CK_BSR] = "bsr", [CK_BEZ] = "bez", [CK_BNEZ] = "bnez",
	[CK_BHZ] = "bhz", [CK_BLSZ] = "blsz", [CK_BLZ] = "blz", [CK_BHSZ] = "bhsz",
	[CK_JMP] = "jmp", [CK_JSR] = "jsr", [CK_JMPI] = "jmpi", [CK_JSRI] = "jsri",
	[CK_MFCR] = "mfcr", [CK_MTCR] = "mtcr", [CK_PSRCLR] = "psrclr", [CK_PSRSET] = "psrset", [CK_RTE] = "rte",
	[CK_RFI] = "rfi", [CK_TRAP] = "trap", [CK_BKPT] = "bkpt", [CK_WAIT] = "wait", [CK_DOZE] = "doze",
	[CK_STOP] = "stop", [CK_SYNC] = "sync", [CK_NIE] = "nie", [CK_NIR] = "nir", [CK_IPUSH] = "ipush",
	[CK_IPOP] = "ipop",
};

const char *ck_op_name(unsigned op)
{
	return op < CK_OP_COUNT && op_names[op] ? op_names[op] : "?";
}

static size_t reg_range(char *s, size_t size, size_t n, unsigned first, unsigned count)
{
	if (count == 0)
		return n;
	if (n && n < size)
		n += (size_t)snprintf(s + n, size - n, ", ");
	if (n >= size)
		return n;
	if (count == 1)
		n += (size_t)snprintf(s + n, size - n, "r%u", first);
	else
		n += (size_t)snprintf(s + n, size - n, "r%u-r%u", first, first + count - 1);
	return n;
}

void ck_disasm(const ck_insn_t *d, uint32_t pc, char *mnem, size_t mnem_size, char *ops, size_t ops_size)
{
	const char *name = ck_op_name(d->op);

	if (d->op == CK_JMP && d->rx == 15) {
		snprintf(mnem, mnem_size, "rts");
		snprintf(ops, ops_size, "%s", "");
		return;
	}
	snprintf(mnem, mnem_size, "%s", name);
	ops[0] = 0;
	switch ((ck_fmt_t)d->fmt) {
	case CK_F_NONE:
		if (d->op == CK_SYNC && d->imm)
			snprintf(ops, ops_size, "%u", d->imm);
		break;
	case CK_F_Z:
		snprintf(ops, ops_size, "r%u", d->rz);
		break;
	case CK_F_X:
		snprintf(ops, ops_size, "r%u", d->rx);
		break;
	case CK_F_ZX:
		snprintf(ops, ops_size, "r%u, r%u", d->rz, d->rx);
		break;
	case CK_F_ZY:
		snprintf(ops, ops_size, "r%u, r%u", d->rz, d->ry);
		break;
	case CK_F_ZXY:
		snprintf(ops, ops_size, "r%u, r%u, r%u", d->rz, d->rx, d->ry);
		break;
	case CK_F_XY:
		snprintf(ops, ops_size, "r%u, r%u", d->rx, d->ry);
		break;
	case CK_F_ZI:
		snprintf(ops, ops_size, "r%u, %u", d->rz, d->imm);
		break;
	case CK_F_XI:
		snprintf(ops, ops_size, "r%u, %u", d->rx, d->imm);
		break;
	case CK_F_ZXI:
		snprintf(ops, ops_size, "r%u, r%u, %u", d->rz, d->rx, d->imm);
		break;
	case CK_F_ZXII:
		snprintf(ops, ops_size, "r%u, r%u, %u, %u", d->rz, d->rx, d->imm, d->imm2);
		break;
	case CK_F_MEM:
		snprintf(ops, ops_size, "r%u, (r%u, 0x%x)", d->rz, d->rx, d->imm);
		break;
	case CK_F_MEMR:
		snprintf(ops, ops_size, "r%u, (r%u, r%u << %u)", d->rz, d->rx, d->ry, d->sh);
		break;
	case CK_F_BR:
		snprintf(ops, ops_size, "0x%x", pc + d->imm);
		break;
	case CK_F_XBR:
		snprintf(ops, ops_size, "r%u, 0x%x", d->rx, pc + d->imm);
		break;
	case CK_F_LRW:
		snprintf(ops, ops_size, "r%u, 0x%x", d->rz, (pc + d->imm) & ~3u);
		break;
	case CK_F_LIT:
		snprintf(ops, ops_size, "0x%x", (pc + d->imm) & ~3u);
		break;
	case CK_F_LIST: {
		size_t n = 0;
		n = reg_range(ops, ops_size, n, 4, d->imm & 15);
		if (d->imm & 0x10)
			n = reg_range(ops, ops_size, n, 15, 1);
		if (d->imm & 0x100)
			n = reg_range(ops, ops_size, n, 28, 1);
		break;
	}
	case CK_F_LDM: {
		snprintf(ops, ops_size, "r%u-r%u, (r%u)", d->ry, d->ry + d->imm, d->rx);
		break;
	}
	case CK_F_MFCR:
		snprintf(ops, ops_size, "r%u, cr<%u, %u>", d->rz, d->imm, d->imm2);
		break;
	case CK_F_MTCR:
		snprintf(ops, ops_size, "r%u, cr<%u, %u>", d->rx, d->imm, d->imm2);
		break;
	case CK_F_PSR: {
		// Bit 4 of the field is reserved in the manual; objdump names it sie.
		static const char *const bits[5] = { "ee", "ie", "fe", "af", "sie" };
		static const uint8_t mask[5] = { 8, 4, 2, 1, 16 };
		size_t n = 0;
		for (int i = 0; i < 5; i++) {
			if (!(d->imm & mask[i]) || n >= ops_size)
				continue;
			n += (size_t)snprintf(ops + n, ops_size - n, "%s%s", n ? ", " : "", bits[i]);
		}
		break;
	}
	case CK_F_I:
		snprintf(ops, ops_size, "%u", d->imm);
		break;
	}
}
