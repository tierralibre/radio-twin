// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// One instruction at a time. Each instruction under test sits alone in a small assembly routine; the result and
// the condition bit are compared with a model written here in C from the "Operation" text of the vendor's
// instruction guide. This covers what compiled C does not reach: instructions the compiler never emits, and
// edge cases it never produces (a shift by 32 or more, a carry shift by 32).
//
// The model below and the interpreter are two readings of the same guide, so agreement shows the interpreter
// has no slip; it does not show the guide matches the chip. This program is written to run on the radio too
// (check V5): only the character output differs. Lines starting with INFO report what the CPU did in cases the
// guide leaves open, without judging them.

#include <stdint.h>
#include <stdio.h>

// uint32_t stub(uint32_t a, uint32_t b, uint32_t carry_in, uint32_t *carry_out): r0 = a, r1 = b on entry;
// the result is r0.
typedef uint32_t (*stub_fn)(uint32_t, uint32_t, uint32_t, uint32_t *);

#define STUB(name, insn) \
	uint32_t name(uint32_t, uint32_t, uint32_t, uint32_t *); \
	__asm__("\t.text\n\t.align 2\n\t.globl " #name "\n" #name ":\n" \
	        "\tcmpnei r2, 0\n\t" insn "\n\tmvc r2\n\tstw r2, (r3, 0)\n\trts\n")

enum kind {
	K_LSL, K_LSR, K_ASR, K_ROTL, K_LSLI, K_LSRI, K_ASRI, K_ROTLI, K_LSLC, K_LSRC, K_ASRC, K_XSR,
	K_ADDC, K_SUBC, K_ANDN, K_NOR, K_MULSH, K_ABS, K_MVC, K_MVCV, K_BMASKI, K_MOVIH,
	K_DECGT, K_DECLT, K_DECNE, K_INCF, K_INCT, K_DECF, K_DECT, K_CLRF, K_CLRT,
	K_FF0, K_FF1, K_BREV, K_REVB, K_REVH, K_BGENR, K_XTRB0, K_XTRB1, K_XTRB2, K_XTRB3,
	K_TST, K_TSTNBZ, K_BTSTI, K_BCLRI, K_BSETI, K_CMPHS, K_CMPLT, K_CMPNE, K_CMPHSI, K_CMPLTI, K_CMPNEI,
	K_ZEXT, K_SEXT, K_INS, K_ZEXTB, K_ZEXTH, K_SEXTB, K_SEXTH, K_LDR_BS, K_LDR_HS, K_LDR_B, K_LDR_H, K_LDR_W,
	K_IXH, K_IXW, K_IXD, K_ADDI, K_SUBI, K_ANDI, K_ANDNI, K_ORI, K_XORI,
};

// ---- The model: the guide's "Operation" lines ---------------------------------------------------------------

static const int8_t s8tab[8] = { 1, -2, 127, -128, 0, -1, 85, -86 };
static const int16_t s16tab[8] = { 1, -2, 32767, -32768, 0, -1, 21845, -21846 };
static const uint32_t u32tab[8] = { 1, 0xFFFFFFFEu, 0x7FFFFFFFu, 0x80000000u, 0, 0xFFFFFFFFu, 0x55555555u, 0xAAAAAAAAu };

static uint32_t sign_fill(uint32_t a) { return (a & 0x80000000u) ? 0xFFFFFFFFu : 0; }

static uint32_t asr(uint32_t a, uint32_t n)   // n = 0..31
{
	return n ? (a >> n) | (sign_fill(a) << (32 - n)) : a;
}

static uint32_t first(uint32_t a, uint32_t bit)   // index from the top of the first bit equal to `bit`, or 32
{
	for (uint32_t i = 0; i < 32; i++) {
		if (((a >> (31 - i)) & 1) == bit)
			return i;
	}
	return 32;
}

static void model(enum kind k, uint32_t imm, uint32_t imm2, uint32_t a, uint32_t b, uint32_t c, uint32_t *res,
                  uint32_t *cout)
{
	uint32_t r = a, n, w, m;
	uint64_t t;

	switch (k) {
	case K_LSL: n = b & 63; r = n > 31 ? 0 : a << n; break;
	case K_LSR: n = b & 63; r = n > 31 ? 0 : a >> n; break;
	case K_ASR: n = b & 63; r = n > 31 ? sign_fill(a) : asr(a, n); break;
	case K_ROTL: n = b & 63; r = n ? (a << n) | (a >> (32 - n)) : a; break;   // called with n = 0..31 only
	case K_LSLI: r = b << imm; break;
	case K_LSRI: r = b >> imm; break;
	case K_ASRI: r = asr(b, imm); break;
	case K_ROTLI: r = imm ? (b << imm) | (b >> (32 - imm)) : b; break;
	case K_LSLC: c = (b >> (32 - imm)) & 1; r = imm == 32 ? 0 : b << imm; break;
	case K_LSRC: c = (b >> (imm - 1)) & 1; r = imm == 32 ? 0 : b >> imm; break;
	case K_ASRC: c = (b >> (imm - 1)) & 1; r = imm == 32 ? sign_fill(b) : asr(b, imm); break;
	case K_XSR:
		// {RZ,C} = {RX,C} rotated right, one place at a time
		r = b;
		for (n = 0; n < imm; n++) {
			uint32_t out = r & 1;
			r = (r >> 1) | (c << 31);
			c = out;
		}
		break;
	case K_ADDC: t = (uint64_t)a + b + c; r = (uint32_t)t; c = (uint32_t)(t >> 32); break;
	case K_SUBC:
		// RZ = RX - RY - (!C); C = 1 when there is no borrow
		t = (uint64_t)a - b - (c ? 0 : 1);
		r = (uint32_t)t;
		c = (t >> 32) ? 0 : 1;
		break;
	case K_ANDN: r = a & ~b; break;
	case K_NOR: r = ~(a | b); break;
	case K_MULSH: r = (uint32_t)((int32_t)(int16_t)a * (int32_t)(int16_t)b); break;
	case K_ABS: r = (b & 0x80000000u) ? 0u - b : b; break;
	case K_MVC: r = c; break;
	case K_MVCV: r = c ^ 1; break;
	case K_BMASKI: r = imm == 32 ? 0xFFFFFFFFu : (1u << imm) - 1; break;
	case K_MOVIH: r = imm << 16; break;
	case K_DECGT: r = b - imm; c = (int32_t)r > 0; break;
	case K_DECLT: r = b - imm; c = (int32_t)r < 0; break;
	case K_DECNE: r = b - imm; c = r != 0; break;
	case K_INCF: r = c ? a : b + imm; break;
	case K_INCT: r = c ? b + imm : a; break;
	case K_DECF: r = c ? a : b - imm; break;
	case K_DECT: r = c ? b - imm : a; break;
	case K_CLRF: r = c ? a : 0; break;
	case K_CLRT: r = c ? 0 : a; break;
	case K_FF0: r = first(b, 0); break;
	case K_FF1: r = first(b, 1); break;
	case K_BREV:
		r = 0;
		for (n = 0; n < 32; n++)
			r |= ((b >> (31 - n)) & 1) << n;
		break;
	case K_REVB: r = (b >> 24) | ((b >> 8) & 0xFF00) | ((b & 0xFF00) << 8) | (b << 24); break;
	case K_REVH: r = ((b & 0x00FF0000) << 8) | ((b >> 8) & 0x00FF0000) | ((b & 0xFF) << 8) | ((b >> 8) & 0xFF); break;
	case K_BGENR: r = (b & 0x20) ? 0 : 1u << (b & 31); break;
	case K_XTRB0: r = b >> 24; c = r != 0; break;
	case K_XTRB1: r = (b >> 16) & 0xFF; c = r != 0; break;
	case K_XTRB2: r = (b >> 8) & 0xFF; c = r != 0; break;
	case K_XTRB3: r = b & 0xFF; c = r != 0; break;
	case K_TST: c = (a & b) != 0; break;
	case K_TSTNBZ: c = (a >> 24) != 0 && ((a >> 16) & 0xFF) != 0 && ((a >> 8) & 0xFF) != 0 && (a & 0xFF) != 0; break;
	case K_BTSTI: c = (a >> imm) & 1; break;
	case K_BCLRI: r = b & ~(1u << imm); break;
	case K_BSETI: r = b | (1u << imm); break;
	case K_CMPHS: c = a >= b; break;
	case K_CMPLT: c = (int32_t)a < (int32_t)b; break;
	case K_CMPNE: c = a != b; break;
	case K_CMPHSI: c = a >= imm; break;
	case K_CMPLTI: c = (int32_t)a < (int32_t)imm; break;
	case K_CMPNEI: c = a != imm; break;
	case K_ZEXT:
	case K_SEXT:
		// RZ = extend(RX[msb:lsb]), msb = imm, lsb = imm2
		w = imm - imm2 + 1;
		m = w == 32 ? 0xFFFFFFFFu : (1u << w) - 1;
		r = (b >> imm2) & m;
		if (k == K_SEXT && ((r >> (w - 1)) & 1))
			r |= ~m;
		break;
	case K_INS:
		// RZ[msb:lsb] = RX[msb-lsb:0]
		w = imm - imm2 + 1;
		m = w == 32 ? 0xFFFFFFFFu : (1u << w) - 1;
		r = (a & ~(m << imm2)) | ((b & m) << imm2);
		break;
	case K_ZEXTB: r = b & 0xFF; break;
	case K_ZEXTH: r = b & 0xFFFF; break;
	case K_SEXTB: r = (b & 0x80) ? b | 0xFFFFFF00u : b & 0xFF; break;
	case K_SEXTH: r = (b & 0x8000) ? b | 0xFFFF0000u : b & 0xFFFF; break;
	case K_LDR_BS: r = (uint32_t)(int32_t)s8tab[b & 7]; break;
	case K_LDR_HS: r = (uint32_t)(int32_t)s16tab[b & 7]; break;
	case K_LDR_B: r = (uint8_t)s8tab[b & 7]; break;
	case K_LDR_H: r = (uint16_t)s16tab[b & 7]; break;
	case K_LDR_W: r = u32tab[b & 7]; break;
	case K_IXH: r = a + (b << 1); break;
	case K_IXW: r = a + (b << 2); break;
	case K_IXD: r = a + (b << 3); break;
	case K_ADDI: r = b + imm; break;
	case K_SUBI: r = b - imm; break;
	case K_ANDI: r = b & imm; break;
	case K_ANDNI: r = b & ~imm; break;
	case K_ORI: r = b | imm; break;
	case K_XORI: r = b ^ imm; break;
	}
	*res = r;
	*cout = c;
}

// ---- The instructions ---------------------------------------------------------------------------------------

STUB(i_lsl16, "lsl16 r0, r1");
STUB(i_lsl32, "lsl32 r0, r0, r1");
STUB(i_lsr16, "lsr16 r0, r1");
STUB(i_lsr32, "lsr32 r0, r0, r1");
STUB(i_asr16, "asr16 r0, r1");
STUB(i_asr32, "asr32 r0, r0, r1");
STUB(i_rotl16, "rotl16 r0, r1");
STUB(i_rotl32, "rotl32 r0, r0, r1");
STUB(i_lsli_0, "lsli32 r0, r1, 0");
STUB(i_lsli_31, "lsli32 r0, r1, 31");
STUB(i_lsri_0, "lsri32 r0, r1, 0");
STUB(i_lsri_31, "lsri32 r0, r1, 31");
STUB(i_asri_0, "asri32 r0, r1, 0");
STUB(i_asri_5, "asri16 r0, r1, 5");
STUB(i_asri_31, "asri32 r0, r1, 31");
STUB(i_rotli_0, "rotli32 r0, r1, 0");
STUB(i_rotli_1, "rotli32 r0, r1, 1");
STUB(i_rotli_31, "rotli32 r0, r1, 31");
STUB(i_lslc_1, "lslc32 r0, r1, 1");
STUB(i_lslc_9, "lslc32 r0, r1, 9");
STUB(i_lslc_31, "lslc32 r0, r1, 31");
STUB(i_lslc_32, "lslc32 r0, r1, 32");
STUB(i_lsrc_1, "lsrc32 r0, r1, 1");
STUB(i_lsrc_9, "lsrc32 r0, r1, 9");
STUB(i_lsrc_31, "lsrc32 r0, r1, 31");
STUB(i_lsrc_32, "lsrc32 r0, r1, 32");
STUB(i_asrc_1, "asrc32 r0, r1, 1");
STUB(i_asrc_9, "asrc32 r0, r1, 9");
STUB(i_asrc_31, "asrc32 r0, r1, 31");
STUB(i_asrc_32, "asrc32 r0, r1, 32");
STUB(i_xsr_1, "xsr32 r0, r1, 1");
STUB(i_xsr_9, "xsr32 r0, r1, 9");
STUB(i_xsr_31, "xsr32 r0, r1, 31");
STUB(i_xsr_32, "xsr32 r0, r1, 32");
STUB(i_addc16, "addc16 r0, r1");
// Written as its encoding: the assembler of binutils 2.43.1 turns "addc32 r0, r0, r1" into "addc r0, r1, r1"
// (the forced 32-bit form with the same register twice). The compiler never writes that form.
STUB(i_addc32, ".short 0xc420, 0x0040   // addc32 r0, r0, r1");
STUB(i_addc32_rev, "addc32 r0, r1, r0");
STUB(i_subc16, "subc16 r0, r1");
STUB(i_subc32, "subc32 r0, r0, r1");
STUB(i_andn16, "andn16 r0, r1");
STUB(i_andn32, "andn32 r0, r0, r1");
STUB(i_nor16, "nor16 r0, r1");
STUB(i_nor32, "nor32 r0, r0, r1");
STUB(i_mulsh16, "mulsh16 r0, r1");
STUB(i_mulsh32, "mulsh32 r0, r0, r1");
STUB(i_abs, "abs32 r0, r1");
STUB(i_mvc, "mvc32 r0");
STUB(i_mvcv, "mvcv16 r0");
STUB(i_bmaski_17, "bmaski32 r0, 17");
STUB(i_bmaski_31, "bmaski32 r0, 31");
STUB(i_bmaski_32, "bmaski32 r0, 32");
STUB(i_movih, "movih32 r0, 0xabcd");
STUB(i_decgt_1, "decgt32 r0, r1, 1");
STUB(i_decgt_31, "decgt32 r0, r1, 31");
STUB(i_declt_1, "declt32 r0, r1, 1");
STUB(i_declt_31, "declt32 r0, r1, 31");
STUB(i_decne_1, "decne32 r0, r1, 1");
STUB(i_decne_31, "decne32 r0, r1, 31");
STUB(i_incf_0, "incf32 r0, r1, 0");
STUB(i_incf_31, "incf32 r0, r1, 31");
STUB(i_inct_0, "inct32 r0, r1, 0");
STUB(i_inct_31, "inct32 r0, r1, 31");
STUB(i_decf_0, "decf32 r0, r1, 0");
STUB(i_decf_31, "decf32 r0, r1, 31");
STUB(i_dect_0, "dect32 r0, r1, 0");
STUB(i_dect_31, "dect32 r0, r1, 31");
STUB(i_clrf, "clrf32 r0");
STUB(i_clrt, "clrt32 r0");
STUB(i_ff0, "ff0.32 r0, r1");
STUB(i_ff1, "ff1.32 r0, r1");
STUB(i_brev, "brev32 r0, r1");
STUB(i_revb16, "revb16 r0, r1");
STUB(i_revb32, "revb32 r0, r1");
STUB(i_revh16, "revh16 r0, r1");
STUB(i_revh32, "revh32 r0, r1");
STUB(i_bgenr, "bgenr32 r0, r1");
STUB(i_xtrb0, "xtrb0.32 r0, r1");
STUB(i_xtrb1, "xtrb1.32 r0, r1");
STUB(i_xtrb2, "xtrb2.32 r0, r1");
STUB(i_xtrb3, "xtrb3.32 r0, r1");
STUB(i_tst16, "tst16 r0, r1");
STUB(i_tst32, "tst32 r0, r1");
STUB(i_tstnbz16, "tstnbz16 r0");
STUB(i_tstnbz32, "tstnbz32 r0");
STUB(i_btsti_0, "btsti32 r0, 0");
STUB(i_btsti_31, "btsti32 r0, 31");
STUB(i_bclri_31, "bclri32 r0, r1, 31");
STUB(i_bseti_31, "bseti32 r0, r1, 31");
STUB(i_cmphs16, "cmphs16 r0, r1");
STUB(i_cmphs32, "cmphs32 r0, r1");
STUB(i_cmplt16, "cmplt16 r0, r1");
STUB(i_cmplt32, "cmplt32 r0, r1");
STUB(i_cmpne16, "cmpne16 r0, r1");
STUB(i_cmpne32, "cmpne32 r0, r1");
STUB(i_cmphsi16, "cmphsi16 r0, 32");
STUB(i_cmphsi32, "cmphsi32 r0, 65536");
STUB(i_cmplti16, "cmplti16 r0, 32");
STUB(i_cmplti32, "cmplti32 r0, 65536");
STUB(i_cmpnei16, "cmpnei16 r0, 31");
STUB(i_cmpnei32, "cmpnei32 r0, 65535");
STUB(i_zext_15_8, "zext32 r0, r1, 15, 8");
STUB(i_zext_31_0, "zext32 r0, r1, 31, 0");
STUB(i_zext_31_31, "zext32 r0, r1, 31, 31");
STUB(i_sext_15_8, "sext32 r0, r1, 15, 8");
STUB(i_sext_31_0, "sext32 r0, r1, 31, 0");
STUB(i_sext_0_0, "sext32 r0, r1, 0, 0");
STUB(i_sext_30_3, "sext32 r0, r1, 30, 3");
STUB(i_ins_15_8, "ins32 r0, r1, 15, 8");
STUB(i_ins_31_0, "ins32 r0, r1, 31, 0");
STUB(i_ins_31_31, "ins32 r0, r1, 31, 31");
STUB(i_ins_0_0, "ins32 r0, r1, 0, 0");
STUB(i_ins_27_5, "ins32 r0, r1, 27, 5");
STUB(i_zextb16, "zextb16 r0, r1");
STUB(i_zexth16, "zexth16 r0, r1");
STUB(i_sextb16, "sextb16 r0, r1");
STUB(i_sexth16, "sexth16 r0, r1");
STUB(i_ldr_bs, "ldr32.bs r0, (r0, r1 << 0)");
STUB(i_ldr_hs, "ldr32.hs r0, (r0, r1 << 1)");
STUB(i_ldr_b, "ldr32.b r0, (r0, r1 << 0)");
STUB(i_ldr_h, "ldr32.h r0, (r0, r1 << 1)");
STUB(i_ldr_w, "ldr32.w r0, (r0, r1 << 2)");
STUB(i_ixh, "ixh32 r0, r0, r1");
STUB(i_ixw, "ixw32 r0, r0, r1");
STUB(i_ixd, "ixd32 r0, r0, r1");
STUB(i_addi_4096, "addi32 r0, r1, 4096");
STUB(i_subi_4096, "subi32 r0, r1, 4096");
STUB(i_andi_fff, "andi32 r0, r1, 0xfff");
STUB(i_andni_fff, "andni32 r0, r1, 0xfff");
STUB(i_ori_ffff, "ori32 r0, r1, 0xffff");
STUB(i_xori_fff, "xori32 r0, r1, 0xfff");

// jsri: an absolute call through a literal. The link register must hold the address after the 32-bit call.
uint32_t i_jsri(uint32_t a);
__asm__(
	"	.text\n"
	"	.align	2\n"
	"jsri_target:\n"
	"	addi	r0, 100\n"
	"	rts\n"
	"	.align	2\n"
	"	.globl	i_jsri\n"
	"i_jsri:\n"
	"	mov	r12, r15\n"
	"	jsri32	jsri_target\n"
	"	addi	r0, 3\n"
	"	jmp	r12\n"
);

// pop with a saved return address whose bit 0 is set: the guide says bit 0 is ignored.
uint32_t i_pop_odd(void);
__asm__(
	"	.text\n"
	"	.align	2\n"
	"	.globl	i_pop_odd\n"
	"i_pop_odd:\n"
	"	mov	r12, r15\n"
	"	mov	r13, r4\n"
	"	lrw	r1, pop_lands\n"
	"	addi	r1, 1\n"
	"	subi	sp, 8\n"
	"	stw	r4, (sp, 0)\n"
	"	stw	r1, (sp, 4)\n"
	"	movi	r0, 0\n"
	"	pop	r4, r15\n"
	"	.align	2\n"
	"pop_lands:\n"
	"	movi	r0, 123\n"
	"	mov	r4, r13\n"
	"	jmp	r12\n"
);

// push then read the frame: where each register of the list lands. The compiler's own code only needs push
// and pop to agree with each other; a debugger, an unwinder or a task switch needs the real places.
void i_push_layout(uint32_t out[4]);
__asm__(
	"	.text\n"
	"	.align	2\n"
	"	.globl	i_push_layout\n"
	"i_push_layout:\n"
	"	mov	r12, r15\n"
	"	mov	r13, r4\n"
	"	mov	r3, r5\n"
	"	movi	r4, 44\n"
	"	movi	r5, 55\n"
	"	movi	r1, 0\n"
	"	subi	r1, 1\n"
	"	mov	r15, r1\n"
	"	mov	r2, sp\n"
	"	push	r4-r5, r15\n"
	"	subu	r2, sp\n"
	"	stw	r2, (r0, 12)\n"
	"	ldw	r1, (sp, 0)\n"
	"	stw	r1, (r0, 0)\n"
	"	ldw	r1, (sp, 4)\n"
	"	stw	r1, (r0, 4)\n"
	"	ldw	r1, (sp, 8)\n"
	"	stw	r1, (r0, 8)\n"
	"	addi	sp, 12\n"
	"	mov	r4, r13\n"
	"	mov	r5, r3\n"
	"	jmp	r12\n"
);

struct test {
	const char *name;
	stub_fn fn;
	enum kind kind;
	uint32_t imm, imm2;
};

static const struct test tests[] = {
	{ "lsl16", i_lsl16, K_LSL, 0, 0 }, { "lsl32", i_lsl32, K_LSL, 0, 0 },
	{ "lsr16", i_lsr16, K_LSR, 0, 0 }, { "lsr32", i_lsr32, K_LSR, 0, 0 },
	{ "asr16", i_asr16, K_ASR, 0, 0 }, { "asr32", i_asr32, K_ASR, 0, 0 },
	{ "rotl16 (count 0..31)", i_rotl16, K_ROTL, 0, 0 }, { "rotl32 (count 0..31)", i_rotl32, K_ROTL, 0, 0 },
	{ "lsli 0", i_lsli_0, K_LSLI, 0, 0 }, { "lsli 31", i_lsli_31, K_LSLI, 31, 0 },
	{ "lsri 0", i_lsri_0, K_LSRI, 0, 0 }, { "lsri 31", i_lsri_31, K_LSRI, 31, 0 },
	{ "asri 0", i_asri_0, K_ASRI, 0, 0 }, { "asri16 5", i_asri_5, K_ASRI, 5, 0 },
	{ "asri 31", i_asri_31, K_ASRI, 31, 0 },
	{ "rotli 0", i_rotli_0, K_ROTLI, 0, 0 }, { "rotli 1", i_rotli_1, K_ROTLI, 1, 0 },
	{ "rotli 31", i_rotli_31, K_ROTLI, 31, 0 },
	{ "lslc 1", i_lslc_1, K_LSLC, 1, 0 }, { "lslc 9", i_lslc_9, K_LSLC, 9, 0 },
	{ "lslc 31", i_lslc_31, K_LSLC, 31, 0 }, { "lslc 32", i_lslc_32, K_LSLC, 32, 0 },
	{ "lsrc 1", i_lsrc_1, K_LSRC, 1, 0 }, { "lsrc 9", i_lsrc_9, K_LSRC, 9, 0 },
	{ "lsrc 31", i_lsrc_31, K_LSRC, 31, 0 }, { "lsrc 32", i_lsrc_32, K_LSRC, 32, 0 },
	{ "asrc 1", i_asrc_1, K_ASRC, 1, 0 }, { "asrc 9", i_asrc_9, K_ASRC, 9, 0 },
	{ "asrc 31", i_asrc_31, K_ASRC, 31, 0 }, { "asrc 32", i_asrc_32, K_ASRC, 32, 0 },
	{ "xsr 1", i_xsr_1, K_XSR, 1, 0 }, { "xsr 9", i_xsr_9, K_XSR, 9, 0 },
	{ "xsr 31", i_xsr_31, K_XSR, 31, 0 }, { "xsr 32", i_xsr_32, K_XSR, 32, 0 },
	{ "addc16", i_addc16, K_ADDC, 0, 0 }, { "addc32", i_addc32, K_ADDC, 0, 0 },
	{ "addc32 r0, r1, r0", i_addc32_rev, K_ADDC, 0, 0 },
	{ "subc16", i_subc16, K_SUBC, 0, 0 }, { "subc32", i_subc32, K_SUBC, 0, 0 },
	{ "andn16", i_andn16, K_ANDN, 0, 0 }, { "andn32", i_andn32, K_ANDN, 0, 0 },
	{ "nor16", i_nor16, K_NOR, 0, 0 }, { "nor32", i_nor32, K_NOR, 0, 0 },
	{ "mulsh16", i_mulsh16, K_MULSH, 0, 0 }, { "mulsh32", i_mulsh32, K_MULSH, 0, 0 },
	{ "abs", i_abs, K_ABS, 0, 0 }, { "mvc", i_mvc, K_MVC, 0, 0 }, { "mvcv", i_mvcv, K_MVCV, 0, 0 },
	{ "bmaski 17", i_bmaski_17, K_BMASKI, 17, 0 }, { "bmaski 31", i_bmaski_31, K_BMASKI, 31, 0 },
	{ "bmaski 32", i_bmaski_32, K_BMASKI, 32, 0 }, { "movih", i_movih, K_MOVIH, 0xABCD, 0 },
	{ "decgt 1", i_decgt_1, K_DECGT, 1, 0 }, { "decgt 31", i_decgt_31, K_DECGT, 31, 0 },
	{ "declt 1", i_declt_1, K_DECLT, 1, 0 }, { "declt 31", i_declt_31, K_DECLT, 31, 0 },
	{ "decne 1", i_decne_1, K_DECNE, 1, 0 }, { "decne 31", i_decne_31, K_DECNE, 31, 0 },
	{ "incf 0", i_incf_0, K_INCF, 0, 0 }, { "incf 31", i_incf_31, K_INCF, 31, 0 },
	{ "inct 0", i_inct_0, K_INCT, 0, 0 }, { "inct 31", i_inct_31, K_INCT, 31, 0 },
	{ "decf 0", i_decf_0, K_DECF, 0, 0 }, { "decf 31", i_decf_31, K_DECF, 31, 0 },
	{ "dect 0", i_dect_0, K_DECT, 0, 0 }, { "dect 31", i_dect_31, K_DECT, 31, 0 },
	{ "clrf", i_clrf, K_CLRF, 0, 0 }, { "clrt", i_clrt, K_CLRT, 0, 0 },
	{ "ff0", i_ff0, K_FF0, 0, 0 }, { "ff1", i_ff1, K_FF1, 0, 0 }, { "brev", i_brev, K_BREV, 0, 0 },
	{ "revb16", i_revb16, K_REVB, 0, 0 }, { "revb32", i_revb32, K_REVB, 0, 0 },
	{ "revh16", i_revh16, K_REVH, 0, 0 }, { "revh32", i_revh32, K_REVH, 0, 0 },
	{ "bgenr", i_bgenr, K_BGENR, 0, 0 },
	{ "xtrb0", i_xtrb0, K_XTRB0, 0, 0 }, { "xtrb1", i_xtrb1, K_XTRB1, 0, 0 },
	{ "xtrb2", i_xtrb2, K_XTRB2, 0, 0 }, { "xtrb3", i_xtrb3, K_XTRB3, 0, 0 },
	{ "tst16", i_tst16, K_TST, 0, 0 }, { "tst32", i_tst32, K_TST, 0, 0 },
	{ "tstnbz16", i_tstnbz16, K_TSTNBZ, 0, 0 }, { "tstnbz32", i_tstnbz32, K_TSTNBZ, 0, 0 },
	{ "btsti 0", i_btsti_0, K_BTSTI, 0, 0 }, { "btsti 31", i_btsti_31, K_BTSTI, 31, 0 },
	{ "bclri 31", i_bclri_31, K_BCLRI, 31, 0 }, { "bseti 31", i_bseti_31, K_BSETI, 31, 0 },
	{ "cmphs16", i_cmphs16, K_CMPHS, 0, 0 }, { "cmphs32", i_cmphs32, K_CMPHS, 0, 0 },
	{ "cmplt16", i_cmplt16, K_CMPLT, 0, 0 }, { "cmplt32", i_cmplt32, K_CMPLT, 0, 0 },
	{ "cmpne16", i_cmpne16, K_CMPNE, 0, 0 }, { "cmpne32", i_cmpne32, K_CMPNE, 0, 0 },
	{ "cmphsi16 32", i_cmphsi16, K_CMPHSI, 32, 0 }, { "cmphsi32 65536", i_cmphsi32, K_CMPHSI, 65536, 0 },
	{ "cmplti16 32", i_cmplti16, K_CMPLTI, 32, 0 }, { "cmplti32 65536", i_cmplti32, K_CMPLTI, 65536, 0 },
	{ "cmpnei16 31", i_cmpnei16, K_CMPNEI, 31, 0 }, { "cmpnei32 65535", i_cmpnei32, K_CMPNEI, 65535, 0 },
	{ "zext 15,8", i_zext_15_8, K_ZEXT, 15, 8 }, { "zext 31,0", i_zext_31_0, K_ZEXT, 31, 0 },
	{ "zext 31,31", i_zext_31_31, K_ZEXT, 31, 31 },
	{ "sext 15,8", i_sext_15_8, K_SEXT, 15, 8 }, { "sext 31,0", i_sext_31_0, K_SEXT, 31, 0 },
	{ "sext 0,0", i_sext_0_0, K_SEXT, 0, 0 }, { "sext 30,3", i_sext_30_3, K_SEXT, 30, 3 },
	{ "ins 15,8", i_ins_15_8, K_INS, 15, 8 }, { "ins 31,0", i_ins_31_0, K_INS, 31, 0 },
	{ "ins 31,31", i_ins_31_31, K_INS, 31, 31 }, { "ins 0,0", i_ins_0_0, K_INS, 0, 0 },
	{ "ins 27,5", i_ins_27_5, K_INS, 27, 5 },
	{ "zextb16", i_zextb16, K_ZEXTB, 0, 0 }, { "zexth16", i_zexth16, K_ZEXTH, 0, 0 },
	{ "sextb16", i_sextb16, K_SEXTB, 0, 0 }, { "sexth16", i_sexth16, K_SEXTH, 0, 0 },
	{ "ldr.bs", i_ldr_bs, K_LDR_BS, 0, 0 }, { "ldr.hs", i_ldr_hs, K_LDR_HS, 0, 0 },
	{ "ldr.b", i_ldr_b, K_LDR_B, 0, 0 }, { "ldr.h", i_ldr_h, K_LDR_H, 0, 0 }, { "ldr.w", i_ldr_w, K_LDR_W, 0, 0 },
	{ "ixh", i_ixh, K_IXH, 0, 0 }, { "ixw", i_ixw, K_IXW, 0, 0 }, { "ixd", i_ixd, K_IXD, 0, 0 },
	{ "addi32 4096", i_addi_4096, K_ADDI, 4096, 0 }, { "subi32 4096", i_subi_4096, K_SUBI, 4096, 0 },
	{ "andi 0xfff", i_andi_fff, K_ANDI, 0xFFF, 0 }, { "andni 0xfff", i_andni_fff, K_ANDNI, 0xFFF, 0 },
	{ "ori 0xffff", i_ori_ffff, K_ORI, 0xFFFF, 0 }, { "xori 0xfff", i_xori_fff, K_XORI, 0xFFF, 0 },
};

static uint32_t seed = 0x3C6EF372u;

static uint32_t rnd(void)
{
	seed ^= seed << 13;
	seed ^= seed >> 17;
	seed ^= seed << 5;
	return seed;
}

static uint32_t val(void)
{
	static const uint32_t edge[] = {
		0, 1, 2, 0x7F, 0x80, 0xFF, 0x100, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 0x7FFFFFFF, 0x80000000u, 0x80000001u,
		0xFFFFFFFEu, 0xFFFFFFFFu, 0x00FF00FFu, 0xFF00FF00u, 0x01000000u, 0x00010000u, 31, 32, 33, 63, 64, 65,
	};
	uint32_t r = rnd();
	if ((r & 3) == 0)
		return edge[(r >> 2) % (sizeof edge / sizeof edge[0])];
	if ((r & 3) == 1) {
		uint32_t v = rnd();
		return v >> (rnd() & 31);
	}
	return rnd();
}

int main(void)
{
	unsigned failures = 0, cases = 0;

	for (unsigned t = 0; t < sizeof tests / sizeof tests[0]; t++) {
		const struct test *x = &tests[t];
		unsigned bad = 0;
		for (unsigned n = 0; n < 600 && !bad; n++) {
			uint32_t a = val(), b = val(), cin = n & 1, got_c = 99, want, want_c;
			if (x->kind == K_LSL || x->kind == K_LSR || x->kind == K_ASR)
				b = (n < 140) ? n / 2 : b;          // every count from 0 to 69, then anything
			if (x->kind == K_ROTL)
				b = (b & ~63u) | (n & 31);          // counts above 31 are the open question, reported below
			if (x->kind == K_BGENR && n < 140)
				b = n / 2;
			uint32_t pa = a;
			if (x->kind == K_LDR_BS || x->kind == K_LDR_B)
				pa = (uint32_t)s8tab, b &= 7;
			if (x->kind == K_LDR_HS || x->kind == K_LDR_H)
				pa = (uint32_t)s16tab, b &= 7;
			if (x->kind == K_LDR_W)
				pa = (uint32_t)u32tab, b &= 7;
			uint32_t got = x->fn(pa, b, cin, &got_c);
			model(x->kind, x->imm, x->imm2, a, b, cin, &want, &want_c);
			cases++;
			if (got != want || got_c != want_c) {
				printf("FAIL  %s: a=%08lx b=%08lx c=%lu: got %08lx c=%lu, want %08lx c=%lu\n", x->name,
				       (unsigned long)a, (unsigned long)b, (unsigned long)cin, (unsigned long)got,
				       (unsigned long)got_c, (unsigned long)want, (unsigned long)want_c);
				bad = 1;
			}
		}
		failures += bad;
	}

	if (i_jsri(5) != 108) {
		printf("FAIL  jsri: got %lu, want 108\n", (unsigned long)i_jsri(5));
		failures++;
	}
	if (i_pop_odd() != 123) {
		printf("FAIL  pop with bit 0 set in the return address\n");
		failures++;
	}
	uint32_t frame[4];
	i_push_layout(frame);
	if (frame[3] != 12) {
		printf("FAIL  push r4-r5, r15 moved sp by %lu, want 12\n", (unsigned long)frame[3]);
		failures++;
	}

	uint32_t c;
	printf("INFO  push r4-r5, r15 leaves at sp+0, sp+4, sp+8: %ld %ld %ld (r4 = 44, r5 = 55, r15 = -1)\n",
	       (long)(int32_t)frame[0], (long)(int32_t)frame[1], (long)(int32_t)frame[2]);
	printf("INFO  rotl 0x80000001 by 32: %08lx; by 33: %08lx; by 63: %08lx; by 64: %08lx\n",
	       (unsigned long)i_rotl32(0x80000001u, 32, 0, &c), (unsigned long)i_rotl32(0x80000001u, 33, 0, &c),
	       (unsigned long)i_rotl32(0x80000001u, 63, 0, &c), (unsigned long)i_rotl32(0x80000001u, 64, 0, &c));
	printf("%u instruction forms, %u cases, %u failed\n", (unsigned)(sizeof tests / sizeof tests[0]) + 2, cases,
	       failures);
	return failures ? 1 : 0;
}
