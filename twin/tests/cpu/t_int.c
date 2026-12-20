// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// Integer arithmetic bench. Every operation runs in its own non-inlined function on values the compiler cannot
// know, and each group prints a hash of all its results. The program is run on the CPU core and natively: the
// two outputs must be the same text. Only fixed-width types and defined behavior are used, so the result does
// not depend on the size of int or long.

#include <stdint.h>
#include <stdio.h>

#define NI __attribute__((noinline))

static uint32_t seed = 0x2545F491u;
static uint32_t hash;

static uint32_t rnd(void)
{
	seed ^= seed << 13;
	seed ^= seed >> 17;
	seed ^= seed << 5;
	return seed;
}

// A random value, with the edge values over-represented.
static uint32_t val(void)
{
	static const uint32_t edge[] = {
		0, 1, 2, 3, 0x7F, 0x80, 0xFF, 0x100, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 0x7FFFFFFF, 0x80000000u,
		0x80000001u, 0xFFFFFFFEu, 0xFFFFFFFFu, 0x55555555u, 0xAAAAAAAAu, 0x00FF00FFu,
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

static uint64_t val64(void)
{
	uint32_t r = rnd();
	uint64_t v = (uint64_t)val() << 32;
	v |= val();
	if ((r & 7) == 0)
		return v >> (r >> 3 & 63);
	if ((r & 7) == 1)
		return (uint64_t)(int64_t)(int32_t)val();
	return v;
}

static void mix(uint32_t v)
{
	hash = (hash ^ v) * 16777619u;
	hash = (hash << 5) | (hash >> 27);
}

static void mix64(uint64_t v)
{
	mix((uint32_t)v);
	mix((uint32_t)(v >> 32));
}

static void group(const char *name)
{
	printf("%-10s %08x\n", name, (unsigned)hash);
	hash = 0;
}

// ---- 32-bit ---------------------------------------------------------------------------------------------------

NI static uint32_t add32(uint32_t a, uint32_t b) { return a + b; }
NI static uint32_t sub32(uint32_t a, uint32_t b) { return a - b; }
NI static uint32_t mul32(uint32_t a, uint32_t b) { return a * b; }
NI static uint32_t divu32(uint32_t a, uint32_t b) { return a / b; }
NI static uint32_t modu32(uint32_t a, uint32_t b) { return a % b; }
NI static int32_t divs32(int32_t a, int32_t b) { return a / b; }
NI static int32_t mods32(int32_t a, int32_t b) { return a % b; }
NI static uint32_t and32(uint32_t a, uint32_t b) { return a & b; }
NI static uint32_t or32(uint32_t a, uint32_t b) { return a | b; }
NI static uint32_t xor32(uint32_t a, uint32_t b) { return a ^ b; }
NI static uint32_t andn32(uint32_t a, uint32_t b) { return a & ~b; }
NI static uint32_t nor32(uint32_t a, uint32_t b) { return ~(a | b); }
NI static uint32_t not32(uint32_t a) { return ~a; }
NI static uint32_t neg32(uint32_t a) { return 0u - a; }
NI static uint32_t shl32(uint32_t a, uint32_t n) { return a << (n & 31); }
NI static uint32_t shr32(uint32_t a, uint32_t n) { return a >> (n & 31); }
NI static int32_t sar32(int32_t a, uint32_t n) { return a >> (n & 31); }
NI static uint32_t rol32(uint32_t a, uint32_t n) { n &= 31; return n ? (a << n) | (a >> (32 - n)) : a; }
NI static uint32_t ror32(uint32_t a, uint32_t n) { n &= 31; return n ? (a >> n) | (a << (32 - n)) : a; }
NI static uint32_t mulhu(uint32_t a, uint32_t b) { return (uint32_t)(((uint64_t)a * b) >> 32); }
NI static int32_t mulhs(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 32); }
NI static int32_t mul16(int16_t a, int16_t b) { return (int32_t)a * (int32_t)b; }
NI static uint32_t mulu16(uint16_t a, uint16_t b) { return (uint32_t)a * (uint32_t)b; }
NI static uint32_t abs32(int32_t a) { return a < 0 ? 0u - (uint32_t)a : (uint32_t)a; }
NI static int32_t min32(int32_t a, int32_t b) { return a < b ? a : b; }
NI static uint32_t maxu32(uint32_t a, uint32_t b) { return a > b ? a : b; }

NI static uint32_t cmp32(uint32_t a, uint32_t b)
{
	int32_t sa = (int32_t)a, sb = (int32_t)b;
	return (uint32_t)(a == b) | (uint32_t)(a != b) << 1 | (uint32_t)(a < b) << 2 | (uint32_t)(a <= b) << 3 |
	       (uint32_t)(a > b) << 4 | (uint32_t)(a >= b) << 5 | (uint32_t)(sa < sb) << 6 |
	       (uint32_t)(sa <= sb) << 7 | (uint32_t)(sa > sb) << 8 | (uint32_t)(sa >= sb) << 9;
}

NI static uint32_t cmpz(int32_t a)
{
	return (uint32_t)(a == 0) | (uint32_t)(a != 0) << 1 | (uint32_t)(a < 0) << 2 | (uint32_t)(a <= 0) << 3 |
	       (uint32_t)(a > 0) << 4 | (uint32_t)(a >= 0) << 5;
}

NI static uint32_t cmpi(uint32_t a)
{
	int32_t s = (int32_t)a;
	return (uint32_t)(a < 17) | (uint32_t)(a >= 200) << 1 | (uint32_t)(s < 9) << 2 | (uint32_t)(s > -5) << 3 |
	       (uint32_t)(a != 31) << 4 | (uint32_t)(a == 40000) << 5 | (uint32_t)(s < 30000) << 6 |
	       (uint32_t)(a >= 65536) << 7 | (uint32_t)(s >= -70000) << 8;
}

NI static uint32_t select32(uint32_t c, uint32_t a, uint32_t b) { return (c & 1) ? a + 3 : b - 7; }

NI static uint32_t imm32(uint32_t a)
{
	uint32_t r = a + 1;
	r ^= a + 256;
	r += a - 4096;
	r ^= a & 0xFFF;
	r += a | 0x8001;
	r ^= a & ~0x70u;
	r += a ^ 0x555;
	r ^= a + 0x12345;
	r += a * 10;
	r ^= a * 1000003u;
	r += (a << 3) + (a >> 7) + (uint32_t)((int32_t)a >> 9);
	r ^= (a << 13) | (a >> 19);
	return r;
}

NI static uint32_t bits32(uint32_t a, uint32_t n)
{
	n &= 31;
	uint32_t r = a | (1u << n);
	r ^= a & ~(1u << ((n + 5) & 31));
	r += (a >> n) & 1;
	r += (a & (1u << 30)) ? 11 : 5;
	r ^= a | 0x00010000u;
	r += a & 0xFFFEFFFFu;
	return r;
}

// ---- Narrow types ---------------------------------------------------------------------------------------------

NI static uint32_t ext(uint32_t a)
{
	uint32_t r = (uint8_t)a;
	r = r * 31 + (uint32_t)(int32_t)(int8_t)a;
	r = r * 31 + (uint16_t)a;
	r = r * 31 + (uint32_t)(int32_t)(int16_t)a;
	r = r * 31 + ((a >> 4) & 0xFFFF);
	r = r * 31 + (uint32_t)((int32_t)(a << 12) >> 20);
	r = r * 31 + ((a >> 9) & 0x7F);
	r = r * 31 + (uint32_t)((int32_t)(a << 5) >> 27);
	return r;
}

struct fields {
	uint32_t a : 3;
	uint32_t b : 9;
	int32_t c : 5;
	uint32_t d : 1;
	int32_t e : 14;
};

NI static uint32_t fields_set(struct fields *f, uint32_t v)
{
	f->a = v;
	f->b = v >> 3;
	f->c = (int32_t)(v >> 12);
	f->d = v >> 17;
	f->e = (int32_t)(v >> 18);
	return f->a + f->b * 3u + (uint32_t)f->c * 5u + f->d * 7u + (uint32_t)f->e * 11u;
}

NI static uint32_t fields_bump(struct fields *f)
{
	f->a++;
	f->c -= 3;
	f->e += 1000;
	f->b ^= 0x155;
	return f->a ^ (f->b << 3) ^ ((uint32_t)f->c << 12) ^ ((uint32_t)f->e << 17);
}

NI static uint32_t narrow_math(uint8_t a, int8_t b, uint16_t c, int16_t d)
{
	uint8_t x = (uint8_t)(a + (uint8_t)b);
	int8_t y = (int8_t)(b - (int8_t)a);
	uint16_t z = (uint16_t)(c * 3u + (uint16_t)d);
	int16_t w = (int16_t)(d - (int16_t)c);
	return (uint32_t)x + ((uint32_t)(int32_t)y << 8) + ((uint32_t)z << 4) + (uint32_t)(int32_t)w;
}

// ---- Builtins -------------------------------------------------------------------------------------------------

NI static uint32_t swap32(uint32_t a) { return __builtin_bswap32(a); }
NI static uint32_t swap16(uint32_t a) { return __builtin_bswap16((uint16_t)a); }
NI static uint32_t clz32(uint32_t a) { return a ? (uint32_t)__builtin_clz(a) : 32; }
NI static uint32_t ctz32(uint32_t a) { return a ? (uint32_t)__builtin_ctz(a) : 32; }
NI static uint32_t pop32(uint32_t a) { return (uint32_t)__builtin_popcount(a); }
NI static uint32_t ffs32(uint32_t a) { return (uint32_t)__builtin_ffs((int)a); }
NI static uint32_t par32(uint32_t a) { return (uint32_t)__builtin_parity(a); }
NI static uint32_t clz64(uint64_t a) { return a ? (uint32_t)__builtin_clzll(a) : 64; }
NI static uint32_t pop64(uint64_t a) { return (uint32_t)__builtin_popcountll(a); }

NI static uint32_t rev32(uint32_t a)
{
	uint32_t r = 0;
	for (unsigned i = 0; i < 32; i++)
		r |= ((a >> i) & 1) << (31 - i);
	return r;
}

// ---- 64-bit ---------------------------------------------------------------------------------------------------

NI static uint64_t add64(uint64_t a, uint64_t b) { return a + b; }
NI static uint64_t sub64(uint64_t a, uint64_t b) { return a - b; }
NI static uint64_t mul64(uint64_t a, uint64_t b) { return a * b; }
NI static uint64_t divu64(uint64_t a, uint64_t b) { return a / b; }
NI static uint64_t modu64(uint64_t a, uint64_t b) { return a % b; }
NI static int64_t divs64(int64_t a, int64_t b) { return a / b; }
NI static int64_t mods64(int64_t a, int64_t b) { return a % b; }
NI static uint64_t shl64(uint64_t a, uint32_t n) { return a << (n & 63); }
NI static uint64_t shr64(uint64_t a, uint32_t n) { return a >> (n & 63); }
NI static int64_t sar64(int64_t a, uint32_t n) { return a >> (n & 63); }
NI static uint64_t neg64(uint64_t a) { return 0u - a; }
NI static uint64_t wide(uint32_t a, uint32_t b) { return (uint64_t)a * b; }
NI static int64_t wides(int32_t a, int32_t b) { return (int64_t)a * b; }
NI static int64_t sext64(int32_t a) { return a; }

NI static uint32_t cmp64(uint64_t a, uint64_t b)
{
	int64_t sa = (int64_t)a, sb = (int64_t)b;
	return (uint32_t)(a == b) | (uint32_t)(a < b) << 1 | (uint32_t)(a <= b) << 2 | (uint32_t)(sa < sb) << 3 |
	       (uint32_t)(sa >= sb) << 4 | (uint32_t)(a > b) << 5 | (uint32_t)(sa > sb) << 6;
}

// 128-bit sum from two 64-bit halves: a carry chain across four words.
NI static void add128(uint64_t *lo, uint64_t *hi, uint64_t alo, uint64_t ahi, uint64_t blo, uint64_t bhi)
{
	uint64_t l = alo + blo;
	*hi = ahi + bhi + (l < alo);
	*lo = l;
}

NI static void sub128(uint64_t *lo, uint64_t *hi, uint64_t alo, uint64_t ahi, uint64_t blo, uint64_t bhi)
{
	*hi = ahi - bhi - (alo < blo);
	*lo = alo - blo;
}

int main(void)
{
	enum { N = 6000 };

	for (int i = 0; i < N; i++) {
		uint32_t a = val(), b = val();
		mix(add32(a, b));
		mix(sub32(a, b));
		mix(mul32(a, b));
		mix(neg32(a));
		mix(abs32((int32_t)a));
		mix((uint32_t)min32((int32_t)a, (int32_t)b));
		mix(maxu32(a, b));
	}
	group("addsubmul");

	for (int i = 0; i < N; i++) {
		uint32_t a = val(), b = val();
		if (b == 0)
			b = 7;
		mix(divu32(a, b));
		mix(modu32(a, b));
		if (!(a == 0x80000000u && b == 0xFFFFFFFFu)) {
			mix((uint32_t)divs32((int32_t)a, (int32_t)b));
			mix((uint32_t)mods32((int32_t)a, (int32_t)b));
		}
	}
	group("div");

	for (int i = 0; i < N; i++) {
		uint32_t a = val(), b = val();
		mix(and32(a, b));
		mix(or32(a, b));
		mix(xor32(a, b));
		mix(andn32(a, b));
		mix(nor32(a, b));
		mix(not32(a));
		mix(bits32(a, b));
	}
	group("logic");

	for (int i = 0; i < N; i++) {
		uint32_t a = val(), n = rnd();
		mix(shl32(a, n));
		mix(shr32(a, n));
		mix((uint32_t)sar32((int32_t)a, n));
		mix(rol32(a, n));
		mix(ror32(a, (n & 31) ? n : 1));
	}
	group("shift");

	// A rotate right by 0. The compiler builds a rotate right by n as a rotate left by 32 - n, so this is a
	// rotate left by 32: the case the vendor's guide and the compiler disagree on (see rotl_mod32 in ck_cpu.h).
	for (int i = 0; i < 64; i++) {
		uint32_t a = val();
		mix(ror32(a, 0));
		mix(ror32(a, 32));
	}
	group("ror-by-0");

	for (int i = 0; i < N; i++) {
		uint32_t a = val(), b = val();
		mix(mulhu(a, b));
		mix((uint32_t)mulhs((int32_t)a, (int32_t)b));
		mix((uint32_t)mul16((int16_t)a, (int16_t)b));
		mix(mulu16((uint16_t)a, (uint16_t)b));
	}
	group("mulhigh");

	for (int i = 0; i < N; i++) {
		uint32_t a = val(), b = (rnd() & 7) ? val() : a;
		mix(cmp32(a, b));
		mix(cmpz((int32_t)a));
		mix(cmpi(a));
		mix(cmpi(a & 0x3F));
		mix(cmpi(a & 0x1FFFF));
		mix(select32(a, b, a ^ b));
	}
	group("compare");

	for (int i = 0; i < N; i++)
		mix(imm32(val()));
	group("immediate");

	for (int i = 0; i < N; i++) {
		uint32_t a = val();
		struct fields f = { 0, 0, 0, 0, 0 };
		mix(ext(a));
		mix(fields_set(&f, a));
		mix(fields_bump(&f));
		mix(narrow_math((uint8_t)a, (int8_t)(a >> 8), (uint16_t)(a >> 12), (int16_t)(a >> 16)));
	}
	group("narrow");

	for (int i = 0; i < N; i++) {
		uint32_t a = val();
		uint64_t w = val64();
		mix(swap32(a));
		mix(swap16(a));
		mix(clz32(a));
		mix(ctz32(a));
		mix(pop32(a));
		mix(ffs32(a));
		mix(par32(a));
		mix(rev32(a));
		mix(clz64(w));
		mix(pop64(w));
	}
	group("builtins");

	for (int i = 0; i < N; i++) {
		uint64_t a = val64(), b = val64();
		uint32_t n = rnd();
		mix64(add64(a, b));
		mix64(sub64(a, b));
		mix64(mul64(a, b));
		mix64(neg64(a));
		mix64(shl64(a, n));
		mix64(shr64(a, n));
		mix64((uint64_t)sar64((int64_t)a, n));
		mix(cmp64(a, (n & 3) ? b : a));
		mix64(wide((uint32_t)a, (uint32_t)b));
		mix64((uint64_t)wides((int32_t)a, (int32_t)b));
		mix64((uint64_t)sext64((int32_t)a));
	}
	group("int64");

	for (int i = 0; i < N / 4; i++) {
		uint64_t a = val64(), b = val64();
		if (b == 0)
			b = 13;
		mix64(divu64(a, b));
		mix64(modu64(a, b));
		if (!(a == 0x8000000000000000ull && b == 0xFFFFFFFFFFFFFFFFull)) {
			mix64((uint64_t)divs64((int64_t)a, (int64_t)b));
			mix64((uint64_t)mods64((int64_t)a, (int64_t)b));
		}
	}
	group("div64");

	for (int i = 0; i < N; i++) {
		uint64_t lo, hi, alo = val64(), ahi = val64(), blo = val64(), bhi = val64();
		add128(&lo, &hi, alo, ahi, blo, bhi);
		mix64(lo);
		mix64(hi);
		sub128(&lo, &hi, alo, ahi, blo, bhi);
		mix64(lo);
		mix64(hi);
	}
	group("carry");
	return 0;
}
