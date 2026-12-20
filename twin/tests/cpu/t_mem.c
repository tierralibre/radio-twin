// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// Memory, calls and control flow bench: indexed loads and stores of every width, the C library's block and
// string functions at all alignments, recursion, calls through pointers, switch tables, variable arguments,
// setjmp, the heap and formatted output. Run on the CPU core and natively; the outputs must be the same text.

#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NI __attribute__((noinline))

static uint32_t seed = 0x9E3779B9u;
static uint32_t hash;

static uint32_t rnd(void)
{
	seed ^= seed << 13;
	seed ^= seed >> 17;
	seed ^= seed << 5;
	return seed;
}

static void mix(uint32_t v)
{
	hash = (hash ^ v) * 16777619u;
	hash = (hash << 5) | (hash >> 27);
}

static void group(const char *name)
{
	printf("%-10s %08x\n", name, (unsigned)hash);
	hash = 0;
}

// ---- Indexed access -------------------------------------------------------------------------------------------

static uint8_t u8[512];
static int8_t s8[512];
static uint16_t u16[512];
static int16_t s16[512];
static uint32_t u32[512];

struct rec {
	uint8_t tag;
	int8_t delta;
	uint16_t count;
	int16_t bias;
	uint32_t value;
	uint8_t name[7];
};

static struct rec recs[64];

NI static uint32_t load_all(uint32_t i)
{
	return u8[i] + (uint32_t)(int32_t)s8[i] * 3u + u16[i] * 5u + (uint32_t)(int32_t)s16[i] * 7u + u32[i] * 11u;
}

NI static void store_all(uint32_t i, uint32_t v)
{
	u8[i] = (uint8_t)v;
	s8[i] = (int8_t)(v >> 3);
	u16[i] = (uint16_t)(v >> 5);
	s16[i] = (int16_t)(v >> 7);
	u32[i] = v * 2654435761u;
}

NI static uint32_t rec_sum(const struct rec *r, uint32_t n)
{
	uint32_t s = 0;
	for (uint32_t i = 0; i < n; i++)
		s = s * 31 + r[i].tag + (uint32_t)(int32_t)r[i].delta + r[i].count + (uint32_t)(int32_t)r[i].bias +
		    r[i].value + r[i].name[i % 7];
	return s;
}

NI static struct rec rec_make(uint32_t v)
{
	struct rec r;
	r.tag = (uint8_t)v;
	r.delta = (int8_t)(v >> 8);
	r.count = (uint16_t)(v >> 4);
	r.bias = (int16_t)(v >> 12);
	r.value = ~v;
	for (int i = 0; i < 7; i++)
		r.name[i] = (uint8_t)(v >> i);
	return r;
}

// A value stored at any byte offset, as a packed protocol field would be.
struct __attribute__((packed)) frame {
	uint8_t a;
	uint32_t b;
	uint16_t c;
	uint8_t d;
	uint32_t e;
};

NI static uint32_t frame_roundtrip(uint8_t *buf, uint32_t v)
{
	struct frame *f = (struct frame *)buf;
	f->a = (uint8_t)v;
	f->b = v * 3u;
	f->c = (uint16_t)(v >> 9);
	f->d = (uint8_t)(v >> 20);
	f->e = ~v;
	return f->a + f->b + f->c + f->d + f->e;
}

// ---- Calls ----------------------------------------------------------------------------------------------------

NI static uint32_t fib(uint32_t n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

NI static uint32_t ack(uint32_t m, uint32_t n)
{
	if (m == 0)
		return n + 1;
	if (n == 0)
		return ack(m - 1, 1);
	return ack(m - 1, ack(m, n - 1));
}

NI static uint32_t many(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f, uint32_t g,
                        uint64_t h, uint8_t i, int16_t j)
{
	return a + b * 2 + c * 3 + d * 4 + e * 5 + f * 6 + g * 7 + (uint32_t)h * 8 + (uint32_t)(h >> 32) * 9 + i * 10u +
	       (uint32_t)(int32_t)j * 11u;
}

typedef uint32_t (*op_fn)(uint32_t, uint32_t);
NI static uint32_t op_a(uint32_t x, uint32_t y) { return x + y; }
NI static uint32_t op_b(uint32_t x, uint32_t y) { return x * y + 1; }
NI static uint32_t op_c(uint32_t x, uint32_t y) { return x ^ (y << 3); }
NI static uint32_t op_d(uint32_t x, uint32_t y) { return (x >> 5) - y; }
static const op_fn ops[4] = { op_a, op_b, op_c, op_d };

NI static uint32_t dense(uint32_t k, uint32_t v)
{
	switch (k) {
	case 0: return v + 1;
	case 1: return v * 3;
	case 2: return v ^ 0x55;
	case 3: return v >> 2;
	case 4: return v << 4;
	case 5: return ~v;
	case 6: return v - 100;
	case 7: return v | 0x8000;
	case 8: return v & 0xF0F0;
	case 9: return v * v;
	case 10: return v + (v >> 16);
	case 11: return 0u - v;
	default: return 42;
	}
}

NI static uint32_t sparse(uint32_t k)
{
	switch (k) {
	case 3: return 1;
	case 17: return 2;
	case 100: return 3;
	case 1000: return 4;
	case 65535: return 5;
	case 0x10000: return 6;
	case 0x7FFFFFFF: return 7;
	case 0x80000000u: return 8;
	default: return 0;
	}
}

NI static uint32_t vsum(unsigned n, ...)
{
	va_list ap;
	uint32_t s = 0;
	va_start(ap, n);
	for (unsigned i = 0; i < n; i++) {
		if (i & 1)
			s += (uint32_t)va_arg(ap, uint64_t) * 3u;
		else
			s += va_arg(ap, uint32_t);
	}
	va_end(ap);
	return s;
}

static jmp_buf jb;

NI static void thrower(uint32_t depth, uint32_t v)
{
	volatile uint32_t pad[4] = { v, v + 1, v + 2, v + 3 };
	if (depth == 0)
		longjmp(jb, (int)((v & 0xFF) + 1));
	thrower(depth - 1, v + pad[depth & 3]);
}

static int by_value(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
	return x < y ? -1 : x > y;
}

// The address a function returns to, read back by the compiler's own means: the saved link register must sit
// where the compiler expects it in the frame that push made.
NI static uint32_t returns_here(uint32_t v)
{
	volatile uint32_t keep[3] = { v, v, v };
	void *ra = __builtin_return_address(0);
	return (ra != 0) + keep[1] * 0u;
}

int main(void)
{
	for (uint32_t i = 0; i < 512; i++)
		store_all(i, rnd());
	for (int n = 0; n < 20000; n++) {
		uint32_t i = rnd() & 511;
		mix(load_all(i));
		store_all((i * 7 + 3) & 511, rnd());
	}
	group("indexed");

	for (int n = 0; n < 3000; n++) {
		uint32_t slot = rnd() & 63;
		recs[slot] = rec_make(rnd());
		mix(rec_sum(recs, 1 + (rnd() & 63)));
	}
	group("struct");

	static uint8_t raw[64];
	for (int n = 0; n < 4000; n++) {
		uint32_t off = rnd() & 15;
		mix(frame_roundtrip(raw + off, rnd()));
		mix(raw[off + 1] | (uint32_t)raw[off + 4] << 8 | (uint32_t)raw[off + 8] << 16);
	}
	group("packed");

	static uint8_t src[300], dst[300];
	for (int n = 0; n < 4000; n++) {
		uint32_t so = rnd() & 31, dn = rnd() & 31, len = rnd() % 200;
		for (uint32_t i = 0; i < len;) {
			src[so + i] = (uint8_t)rnd();
			i += 1 + (rnd() & 3);
		}
		memcpy(dst + dn, src + so, len);
		mix((uint32_t)memcmp(dst + dn, src + so, len) & 1u);
		memmove(dst + dn + 1, dst + dn, len);
		uint32_t fo = rnd() & 63, fv = rnd() & 0xFF, fn = rnd() & 31;
		memset(dst + fo, (int)fv, fn);
		uint32_t s = 0;
		for (uint32_t i = 0; i < 300; i += 3)
			s = s * 131 + dst[i];
		mix(s);
	}
	group("block");

	static char text[128];
	for (int n = 0; n < 3000; n++) {
		uint32_t off = rnd() & 7, len = rnd() % 60;
		for (uint32_t i = 0; i < len; i++)
			text[off + i] = (char)('a' + rnd() % 26);
		text[off + len] = 0;
		char copy[80];
		strcpy(copy, text + off);
		mix((uint32_t)strlen(copy));
		mix(strcmp(copy, text + off) == 0);
		copy[len / 2] ^= 1;
		int c = strcmp(copy, text + off);
		mix(len ? (uint32_t)(c < 0) | (uint32_t)(c > 0) << 1 : 9);
		const char *p = strchr(text + off, 'q');
		mix(p ? (uint32_t)(p - (text + off)) : 999);
		mix((uint32_t)strncmp(copy, text + off, len / 3) & 1u);
	}
	group("string");

	mix(fib(22));
	mix(ack(2, 300));
	mix(ack(3, 5));
	for (int n = 0; n < 3000; n++) {
		uint32_t a = rnd(), b = rnd();
		mix(many(a, b, a ^ b, a + b, a - b, a * b, a >> 3, ((uint64_t)a << 32) | b, (uint8_t)b, (int16_t)a));
		mix(ops[a & 3](a, b));
		mix(dense(a % 14, b));
		mix(sparse((a & 1) ? b : (uint32_t[]){ 3, 17, 100, 1000, 65535, 0x10000, 0x7FFFFFFF, 0x80000000u }[b & 7]));
		mix(vsum(5, a, (uint64_t)b, b, (uint64_t)a << 3, a ^ b));
		mix(returns_here(a));
	}
	group("calls");

	for (uint32_t n = 0; n < 300; n++) {
		volatile uint32_t before = n * 3;
		int r = setjmp(jb);
		if (r == 0)
			thrower(n % 9, n * 77);
		mix((uint32_t)r + before);
	}
	group("setjmp");

	uint32_t *vec = NULL;
	uint32_t count = 0;
	for (int n = 0; n < 300; n++) {
		uint32_t want = count + 1 + (rnd() & 63);
		vec = realloc(vec, want * sizeof *vec);
		if (!vec)
			return 3;
		while (count < want)
			vec[count++] = rnd();
		char *junk = malloc(1 + (rnd() & 255));
		if (!junk)
			return 4;
		junk[0] = (char)n;
		free(junk);
	}
	qsort(vec, count, sizeof *vec, by_value);
	for (uint32_t i = 0; i < count; i += 17)
		mix(vec[i]);
	for (uint32_t i = 1; i < count; i++)
		mix(vec[i - 1] <= vec[i]);
	free(vec);
	group("heap");

	char line[160];
	for (int n = 0; n < 400; n++) {
		uint32_t a = rnd(), b = rnd();
		// No %lld: the C library of the radio's toolchain is built without 64-bit support in printf.
		uint64_t wide = (uint64_t)a * b;
		int len = snprintf(line, sizeof line, "%d|%u|%x|%08X|%5d|%-6u|%c|%s|%ld|%08lx%08lx|%3d%%|%+d|%o|%10.4s|%-8x|%#x",
		                   (int)a, (unsigned)b, (unsigned)a, (unsigned)b, (int)(a % 1000) - 500,
		                   (unsigned)(b % 9999), (int)('A' + a % 26), (a & 1) ? "odd" : "even",
		                   (long)(int32_t)(a ^ (b << 7)), (unsigned long)(uint32_t)(wide >> 32),
		                   (unsigned long)(uint32_t)wide, (int)(a % 101), (int)(int16_t)b,
		                   (unsigned)(a & 0777), (b & 1) ? "radio" : "twin", (unsigned)(a >> 12),
		                   (unsigned)(b >> 20));
		mix((uint32_t)len);
		for (int i = 0; i < len; i++)
			mix((uint8_t)line[i]);
		if (n < 3)
			puts(line);
	}
	group("format");
	return 0;
}
