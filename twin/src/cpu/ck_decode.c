// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// C-SKY V2 instruction decoder. Encodings follow the instruction format diagrams in the vendor's ISA guide,
// chapter 5. Bit numbers in the comments are those of the diagrams.

#include "ck_cpu.h"

#include <string.h>

static inline uint32_t sext(uint32_t v, unsigned bits)
{
	uint32_t m = 1u << (bits - 1);
	return (v ^ m) - m;
}

static inline void set(ck_insn_t *d, ck_op_t op, ck_fmt_t fmt)
{
	d->op = (uint8_t)op;
	d->fmt = (uint8_t)fmt;
}

// rz = rz op ry, written "rz, ry"
static void two_op(ck_insn_t *d, ck_op_t op, unsigned z, unsigned x)
{
	set(d, op, CK_F_ZY);
	d->rz = (uint8_t)z;
	d->rx = (uint8_t)z;
	d->ry = (uint8_t)x;
}

static void mem(ck_insn_t *d, ck_op_t op, unsigned z, unsigned x, uint32_t disp)
{
	set(d, op, CK_F_MEM);
	d->rz = (uint8_t)z;
	d->rx = (uint8_t)x;
	d->imm = disp;
}

static void decode16(uint32_t w, ck_insn_t *d)
{
	unsigned top6 = w >> 10, top5 = w >> 11;
	unsigned x3 = (w >> 8) & 7, z3 = (w >> 5) & 7, i5 = w & 31;
	unsigned z4 = (w >> 6) & 15, x4 = (w >> 2) & 15, sub = w & 3;

	switch (top5) {
	case 0x00:
	case 0x01:
	case 0x02:
		switch (top6) {
		case 0x00:
			if (w == 0) {
				set(d, CK_BKPT, CK_F_NONE);
				return;
			}
			// lrw16, far half: the 8-bit offset is {1, ~{IMM2, IMM5}}
			set(d, CK_LRW, CK_F_LRW);
			d->rz = (uint8_t)z3;
			d->imm = (0x80u | (~((((w >> 8) & 3) << 5) | i5) & 0x7Fu)) << 2;
			return;
		case 0x01: set(d, CK_BR, CK_F_BR); d->imm = sext(w & 0x3FF, 10) << 1; return;
		case 0x02: set(d, CK_BT, CK_F_BR); d->imm = sext(w & 0x3FF, 10) << 1; return;
		case 0x03: set(d, CK_BF, CK_F_BR); d->imm = sext(w & 0x3FF, 10) << 1; return;
		case 0x04:
			// lrw16, near half: the offset is {0, IMM2, IMM5}
			set(d, CK_LRW, CK_F_LRW);
			d->rz = (uint8_t)z3;
			d->imm = ((((w >> 8) & 3) << 5) | i5) << 2;
			return;
		case 0x05:
			if (z3 == 0 || z3 == 1) {
				// addi16 / subi16 sp, sp, {IMM2, IMM5} << 2
				set(d, z3 == 0 ? CK_ADDI : CK_SUBI, CK_F_ZXI);
				d->rz = d->rx = 14;
				d->imm = ((((w >> 8) & 3) << 5) | i5) << 2;
				return;
			}
			if (w & 0x300)
				return;
			if (z3 == 3) {
				static const uint8_t ops[4] = { CK_NIE, CK_NIR, CK_IPUSH, CK_IPOP };
				if (i5 < 4)
					set(d, (ck_op_t)ops[i5], CK_F_NONE);
				return;
			}
			if (z3 == 4 || z3 == 6) {
				// LIST1 counts r4.. upward, bit 4 adds r15
				if ((w & 15) > 8)
					return;
				set(d, z3 == 4 ? CK_POP : CK_PUSH, CK_F_LIST);
				d->imm = w & 0x1F;
				return;
			}
			return;
		}
		return;
	case 0x03:   // addi16 rz, sp, IMM8 << 2
		set(d, CK_ADDI, CK_F_ZXI);
		d->rz = (uint8_t)x3;
		d->rx = 14;
		d->imm = (w & 0xFF) << 2;
		return;
	case 0x04:   // addi16 rz, oimm8
	case 0x05:   // subi16 rz, oimm8
		set(d, top5 == 4 ? CK_ADDI : CK_SUBI, CK_F_ZI);
		d->rz = d->rx = (uint8_t)x3;
		d->imm = (w & 0xFF) + 1;
		return;
	case 0x06:   // movi16 rz, imm8
		set(d, CK_MOVI, CK_F_ZI);
		d->rz = (uint8_t)x3;
		d->imm = w & 0xFF;
		return;
	case 0x07:
		d->rx = d->rz = (uint8_t)x3;
		d->imm = i5;
		switch (z3) {
		case 0: set(d, CK_CMPHSI, CK_F_XI); d->imm = i5 + 1; return;
		case 1: set(d, CK_CMPLTI, CK_F_XI); d->imm = i5 + 1; return;
		case 2: set(d, CK_CMPNEI, CK_F_XI); return;
		case 4: set(d, CK_BCLRI, CK_F_ZI); return;
		case 5: set(d, CK_BSETI, CK_F_ZI); return;
		case 6: set(d, CK_BTSTI, CK_F_XI); return;
		}
		return;
	case 0x08:
	case 0x09:
	case 0x0A:
		set(d, top5 == 8 ? CK_LSLI : top5 == 9 ? CK_LSRI : CK_ASRI, CK_F_ZXI);
		d->rz = (uint8_t)z3;
		d->rx = (uint8_t)x3;
		d->imm = i5;
		return;
	case 0x0B:
		d->rz = (uint8_t)z3;
		d->rx = (uint8_t)x3;
		if (sub < 2) {
			set(d, sub == 0 ? CK_ADDU : CK_SUBU, CK_F_ZXY);
			d->ry = (w >> 2) & 7;
		} else {
			set(d, sub == 2 ? CK_ADDI : CK_SUBI, CK_F_ZXI);
			d->imm = ((w >> 2) & 7) + 1;
		}
		return;
	case 0x0C:
	case 0x0D:
	case 0x0E:
	case 0x0F:
		switch (top6) {
		case 0x18: {
			static const uint8_t ops[4] = { CK_ADDU, CK_ADDC, CK_SUBU, CK_SUBC };
			two_op(d, (ck_op_t)ops[sub], z4, x4);
			return;
		}
		case 0x19:
			if (sub == 3) {
				if (x4 == 0) {
					set(d, CK_MVCV, CK_F_Z);
					d->rz = (uint8_t)z4;
				}
				return;
			}
			set(d, sub == 0 ? CK_CMPHS : sub == 1 ? CK_CMPLT : CK_CMPNE, CK_F_XY);
			d->rx = (uint8_t)x4;
			d->ry = (uint8_t)z4;
			return;
		case 0x1A:
			if (sub == 0) {
				two_op(d, CK_AND, z4, x4);
			} else if (sub == 1) {
				two_op(d, CK_ANDN, z4, x4);
			} else if (sub == 2) {
				set(d, CK_TST, CK_F_XY);
				d->rx = (uint8_t)x4;
				d->ry = (uint8_t)z4;
			} else if (z4 == 0) {
				set(d, CK_TSTNBZ, CK_F_X);
				d->rx = (uint8_t)x4;
			}
			return;
		case 0x1B:
			if (sub == 3) {
				set(d, CK_MOV, CK_F_ZX);
				d->rz = (uint8_t)z4;
				d->rx = (uint8_t)x4;
			} else {
				two_op(d, sub == 0 ? CK_OR : sub == 1 ? CK_XOR : CK_NOR, z4, x4);
			}
			return;
		case 0x1C: {
			static const uint8_t ops[4] = { CK_LSL, CK_LSR, CK_ASR, CK_ROTL };
			two_op(d, (ck_op_t)ops[sub], z4, x4);
			return;
		}
		case 0x1D: {
			static const uint8_t ops[4] = { CK_ZEXTB, CK_ZEXTH, CK_SEXTB, CK_SEXTH };
			set(d, (ck_op_t)ops[sub], CK_F_ZX);
			d->rz = (uint8_t)z4;
			d->rx = (uint8_t)x4;
			return;
		}
		case 0x1E:
			d->rx = (uint8_t)x4;
			if (sub == 0) {
				if (z4 == 0)
					set(d, CK_JMP, CK_F_X);
			} else if (sub == 1) {
				if (z4 == 15)
					set(d, CK_JSR, CK_F_X);
			} else {
				set(d, sub == 2 ? CK_REVB : CK_REVH, CK_F_ZX);
				d->rz = (uint8_t)z4;
			}
			return;
		case 0x1F:
			if (sub == 0)
				two_op(d, CK_MULT, z4, x4);
			else if (sub == 1)
				two_op(d, CK_MULSH, z4, x4);
			return;
		}
		return;
	case 0x10: mem(d, CK_LD_B, z3, x3, i5); return;
	case 0x11: mem(d, CK_LD_H, z3, x3, i5 << 1); return;
	case 0x12: mem(d, CK_LD_W, z3, x3, i5 << 2); return;
	case 0x13: mem(d, CK_LD_W, z3, 14, ((x3 << 5) | i5) << 2); return;
	case 0x14: mem(d, CK_ST_B, z3, x3, i5); return;
	case 0x15: mem(d, CK_ST_H, z3, x3, i5 << 1); return;
	case 0x16: mem(d, CK_ST_W, z3, x3, i5 << 2); return;
	case 0x17: mem(d, CK_ST_W, z3, 14, ((x3 << 5) | i5) << 2); return;
	}
}

// One-hot code in bits 9..5 to an index, or -1.
static int onehot(unsigned p)
{
	switch (p) {
	case 1: return 0;
	case 2: return 1;
	case 4: return 2;
	case 8: return 3;
	case 16: return 4;
	}
	return -1;
}

static void reg3(ck_insn_t *d, ck_op_t op, unsigned z, unsigned x, unsigned y)
{
	set(d, op, CK_F_ZXY);
	d->rz = (uint8_t)z;
	d->rx = (uint8_t)x;
	d->ry = (uint8_t)y;
}

static void reg_imm(ck_insn_t *d, ck_op_t op, unsigned z, unsigned x, uint32_t imm)
{
	set(d, op, CK_F_ZXI);
	d->rz = (uint8_t)z;
	d->rx = (uint8_t)x;
	d->imm = imm;
}

static void decode32(uint32_t w, ck_insn_t *d)
{
	unsigned op6 = w >> 26, a = (w >> 21) & 31, b = (w >> 16) & 31;
	unsigned sop = (w >> 10) & 63, pc5 = (w >> 5) & 31, z = w & 31;
	uint32_t lo16 = w & 0xFFFF;
	int k = onehot(pc5);

	switch (op6) {
	case 0x30:   // system
		if (pc5 != 1)
			return;
		switch (sop) {
		case 0x01:
			if (b == 0 && z == 0) {
				set(d, CK_SYNC, CK_F_NONE);
				d->imm = a;
			}
			return;
		case 0x08: case 0x09: case 0x0A: case 0x0B:
			if (a == 0 && b == 0 && z == 0) {
				set(d, CK_TRAP, CK_F_I);
				d->imm = sop & 3;
			}
			return;
		case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: {
			static const uint8_t ops[5] = { CK_RTE, CK_RFI, CK_STOP, CK_WAIT, CK_DOZE };
			if (a == 0 && b == 0 && z == 0)
				set(d, (ck_op_t)ops[sop - 0x10], CK_F_NONE);
			return;
		}
		case 0x18:   // mfcr rz, cr<b, a>
			set(d, CK_MFCR, CK_F_MFCR);
			d->rz = (uint8_t)z;
			d->imm = b;
			d->imm2 = a;
			return;
		case 0x19:   // mtcr rx, cr<z, a>
			set(d, CK_MTCR, CK_F_MTCR);
			d->rx = (uint8_t)b;
			d->imm = z;
			d->imm2 = a;
			return;
		case 0x1C: case 0x1D:
			if (b == 0 && z == 0) {
				set(d, sop == 0x1C ? CK_PSRCLR : CK_PSRSET, CK_F_PSR);
				d->imm = a;
			}
			return;
		}
		return;

	case 0x31:   // register and 5-bit immediate arithmetic; ry or IMM5 = a, rx = b, rz = z
		if (sop >= 0x15 && sop <= 0x17) {
			if (sop == 0x17) {
				// ins rz, rx, msb, lsb: rz = a, SIZE = pc5 = msb - lsb, LSB = z
				set(d, CK_INS, CK_F_ZXII);
				d->rz = (uint8_t)a;
				d->rx = (uint8_t)b;
				d->imm = pc5 + z;
				d->imm2 = z;
				return;
			}
			// zext / sext rz, rx, msb, lsb: LSB = a, MSB = pc5
			d->rz = (uint8_t)z;
			d->rx = (uint8_t)b;
			d->imm = pc5;
			d->imm2 = a;
			if (a == 0 && (pc5 == 7 || pc5 == 15)) {
				if (sop == 0x15)
					set(d, pc5 == 7 ? CK_ZEXTB : CK_ZEXTH, CK_F_ZX);
				else
					set(d, pc5 == 7 ? CK_SEXTB : CK_SEXTH, CK_F_ZX);
			} else {
				set(d, sop == 0x15 ? CK_ZEXT : CK_SEXT, CK_F_ZXII);
			}
			return;
		}
		if (k < 0)
			return;
		switch (sop) {
		case 0x00:
			if (k < 4) {
				static const uint8_t ops[4] = { CK_ADDU, CK_ADDC, CK_SUBU, CK_SUBC };
				reg3(d, (ck_op_t)ops[k], z, b, a);
			} else if (a == 0) {
				set(d, CK_ABS, CK_F_ZX);
				d->rz = (uint8_t)z;
				d->rx = (uint8_t)b;
			}
			return;
		case 0x01:
			if (k < 3) {
				if (z != 0)
					return;
				set(d, k == 0 ? CK_CMPHS : k == 1 ? CK_CMPLT : CK_CMPNE, CK_F_XY);
				d->rx = (uint8_t)b;
				d->ry = (uint8_t)a;
			} else if (a == 0 && b == 0) {
				set(d, k == 3 ? CK_MVC : CK_MVCV, CK_F_Z);
				d->rz = (uint8_t)z;
			}
			return;
		case 0x02:
			if (k < 3)
				reg3(d, k == 0 ? CK_IXH : k == 1 ? CK_IXW : CK_IXD, z, b, a);
			return;
		case 0x03:
			if (k < 4) {
				// rz = a, rx = b, IMM5 = z
				static const uint8_t ops[4] = { CK_INCF, CK_INCT, CK_DECF, CK_DECT };
				reg_imm(d, (ck_op_t)ops[k], a, b, z);
			}
			return;
		case 0x04:
			if (k < 3)
				reg_imm(d, k == 0 ? CK_DECGT : k == 1 ? CK_DECLT : CK_DECNE, z, b, a);
			return;
		case 0x08:
			if (k == 0) {
				reg3(d, CK_AND, z, b, a);
			} else if (k == 1) {
				reg3(d, CK_ANDN, z, b, a);
			} else if (k == 2 && z == 0) {
				set(d, CK_TST, CK_F_XY);
				d->rx = (uint8_t)b;
				d->ry = (uint8_t)a;
			} else if (k == 3 && a == 0 && z == 0) {
				set(d, CK_TSTNBZ, CK_F_X);
				d->rx = (uint8_t)b;
			}
			return;
		case 0x09:
			if (k < 3)
				reg3(d, k == 0 ? CK_OR : k == 1 ? CK_XOR : CK_NOR, z, b, a);
			return;
		case 0x0A:
			if (k == 0) {
				reg_imm(d, CK_BCLRI, z, b, a);
			} else if (k == 1) {
				reg_imm(d, CK_BSETI, z, b, a);
			} else if (k == 2 && z == 0) {
				set(d, CK_BTSTI, CK_F_XI);
				d->rx = (uint8_t)b;
				d->imm = a;
			}
			return;
		case 0x0B:
			if (k < 2 && b == 0 && z == 0) {
				set(d, k == 0 ? CK_CLRF : CK_CLRT, CK_F_Z);
				d->rz = (uint8_t)a;
			}
			return;
		case 0x10:
			if (k < 4) {
				static const uint8_t ops[4] = { CK_LSL, CK_LSR, CK_ASR, CK_ROTL };
				reg3(d, (ck_op_t)ops[k], z, b, a);
			}
			return;
		case 0x12:
			if (k < 4) {
				static const uint8_t ops[4] = { CK_LSLI, CK_LSRI, CK_ASRI, CK_ROTLI };
				reg_imm(d, (ck_op_t)ops[k], z, b, a);
			}
			return;
		case 0x13:
			if (k < 4) {
				static const uint8_t ops[4] = { CK_LSLC, CK_LSRC, CK_ASRC, CK_XSR };
				reg_imm(d, (ck_op_t)ops[k], z, b, a + 1);
			}
			return;
		case 0x14:
			// bmaski takes 17..32 only (and 0, which is coded as 32): the manual gives 1..16 to movi
			if (k == 0 && b == 0 && a >= 16) {
				set(d, CK_BMASKI, CK_F_ZI);
				d->rz = (uint8_t)z;
				d->imm = a + 1;
			} else if (k == 1 && a == 0) {
				set(d, CK_BGENR, CK_F_ZX);
				d->rz = (uint8_t)z;
				d->rx = (uint8_t)b;
			}
			return;
		case 0x18:
			if (k >= 2 && a == 0) {
				set(d, k == 2 ? CK_REVB : k == 3 ? CK_REVH : CK_BREV, CK_F_ZX);
				d->rz = (uint8_t)z;
				d->rx = (uint8_t)b;
			}
			return;
		case 0x1C:
			if (k < 4 && a == 0) {
				static const uint8_t ops[4] = { CK_XTRB0, CK_XTRB1, CK_XTRB2, CK_XTRB3 };
				set(d, (ck_op_t)ops[k], CK_F_ZX);
				d->rz = (uint8_t)z;
				d->rx = (uint8_t)b;
			}
			return;
		case 0x1F:
			if (k < 2 && a == 0) {
				set(d, k == 0 ? CK_FF0 : CK_FF1, CK_F_ZX);
				d->rz = (uint8_t)z;
				d->rx = (uint8_t)b;
			}
			return;
		case 0x20:
			if (k < 2)
				reg3(d, k == 0 ? CK_DIVU : CK_DIVS, z, b, a);
			return;
		case 0x21:
			if (k == 0)
				reg3(d, CK_MULT, z, b, a);
			return;
		case 0x24:
			if (k == 0)
				reg3(d, CK_MULSH, z, b, a);
			return;
		}
		return;

	case 0x34:   // ldr rz, (rx, ry << n); ldm
	case 0x35: { // str; stm
		bool store = op6 == 0x35;
		if (sop == 7) {
			if (pc5 != 1 || a + z > 31)
				return;
			// ry = first register, rx = base, IMM5 = count - 1
			set(d, store ? CK_STM : CK_LDM, CK_F_LDM);
			d->ry = (uint8_t)a;
			d->rx = (uint8_t)b;
			d->imm = z;
			return;
		}
		if (k < 0 || k > 3)
			return;
		ck_op_t op = CK_ILLEGAL;
		switch (sop) {
		case 0: op = store ? CK_STR_B : CK_LDR_B; break;
		case 1: op = store ? CK_STR_H : CK_LDR_H; break;
		case 2: op = store ? CK_STR_W : CK_LDR_W; break;
		case 4: op = store ? CK_ILLEGAL : CK_LDR_BS; break;
		case 5: op = store ? CK_ILLEGAL : CK_LDR_HS; break;
		}
		if (op == CK_ILLEGAL)
			return;
		set(d, op, CK_F_MEMR);
		d->rz = (uint8_t)z;
		d->rx = (uint8_t)b;
		d->ry = (uint8_t)a;
		d->sh = (uint8_t)k;
		return;
	}

	case 0x36:   // ld rz, (rx, disp): rz = a, rx = b
		switch ((w >> 12) & 15) {
		case 0: mem(d, CK_LD_B, a, b, w & 0xFFF); return;
		case 1: mem(d, CK_LD_H, a, b, (w & 0xFFF) << 1); return;
		case 2: mem(d, CK_LD_W, a, b, (w & 0xFFF) << 2); return;
		case 4: mem(d, CK_LD_BS, a, b, w & 0xFFF); return;
		case 5: mem(d, CK_LD_HS, a, b, (w & 0xFFF) << 1); return;
		}
		return;
	case 0x37:
		switch ((w >> 12) & 15) {
		case 0: mem(d, CK_ST_B, a, b, w & 0xFFF); return;
		case 1: mem(d, CK_ST_H, a, b, (w & 0xFFF) << 1); return;
		case 2: mem(d, CK_ST_W, a, b, (w & 0xFFF) << 2); return;
		}
		return;

	case 0x38:
		set(d, CK_BSR, CK_F_BR);
		d->imm = sext(w & 0x3FFFFFF, 26) << 1;
		return;

	case 0x39:   // rz = a, rx = b, 12-bit immediate
		switch ((w >> 12) & 15) {
		case 0: reg_imm(d, CK_ADDI, a, b, (w & 0xFFF) + 1); return;
		case 1: reg_imm(d, CK_SUBI, a, b, (w & 0xFFF) + 1); return;
		case 2: reg_imm(d, CK_ANDI, a, b, w & 0xFFF); return;
		case 3: reg_imm(d, CK_ANDNI, a, b, w & 0xFFF); return;
		case 4: reg_imm(d, CK_XORI, a, b, w & 0xFFF); return;
		}
		return;

	case 0x3A:
		switch (a) {
		case 0x00: case 0x02: case 0x03:
			if (b != 0)
				return;
			set(d, a == 0 ? CK_BR : a == 2 ? CK_BF : CK_BT, CK_F_BR);
			d->imm = sext(lo16, 16) << 1;
			return;
		case 0x06: case 0x07:
			if (lo16 != 0)
				return;
			set(d, a == 6 ? CK_JMP : CK_JSR, CK_F_X);
			d->rx = (uint8_t)b;
			return;
		case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: {
			static const uint8_t ops[6] = { CK_BEZ, CK_BNEZ, CK_BHZ, CK_BLSZ, CK_BLZ, CK_BHSZ };
			set(d, (ck_op_t)ops[a - 8], CK_F_XBR);
			d->rx = (uint8_t)b;
			d->imm = sext(lo16, 16) << 1;
			return;
		}
		case 0x10:
			set(d, CK_MOVI, CK_F_ZI);
			d->rz = (uint8_t)b;
			d->imm = lo16;
			return;
		case 0x11:
			set(d, CK_MOVIH, CK_F_ZI);
			d->rz = (uint8_t)b;
			d->imm = lo16;
			return;
		case 0x14:
			set(d, CK_LRW, CK_F_LRW);
			d->rz = (uint8_t)b;
			d->imm = lo16 << 2;
			return;
		case 0x16: case 0x17:
			if (b != 0)
				return;
			set(d, a == 0x16 ? CK_JMPI : CK_JSRI, CK_F_LIT);
			d->imm = lo16 << 2;
			return;
		case 0x18: case 0x19: case 0x1A:
			set(d, a == 0x18 ? CK_CMPHSI : a == 0x19 ? CK_CMPLTI : CK_CMPNEI, CK_F_XI);
			d->rx = (uint8_t)b;
			d->imm = a == 0x1A ? lo16 : lo16 + 1;
			return;
		case 0x1E: case 0x1F:
			// LIST1 in bits 3..0 (r4 up), bit 4 r15, bit 8 r28. LIST2 in bits 7..5 names r16 and up, which
			// this CPU's lists do not take.
			if (b != 0 || (lo16 & 0xFEE0) || (lo16 & 15) > 8)
				return;
			set(d, a == 0x1E ? CK_POP : CK_PUSH, CK_F_LIST);
			d->imm = lo16 & 0x1FF;
			return;
		}
		return;

	case 0x3B:
		reg_imm(d, CK_ORI, a, b, lo16);
		return;
	}
}

void ck_decode(uint32_t word, unsigned len, ck_insn_t *d)
{
	memset(d, 0, sizeof *d);
	d->len = (uint8_t)len;
	if (len == 2)
		decode16(word & 0xFFFF, d);
	else
		decode32(word, d);
}
