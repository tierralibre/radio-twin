// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// Soft-float bench. The radio's CPU has no floating point unit, so every operation here runs the compiler
// library's integer code: a long, branchy path that depends on carries, shifts and count-leading-zeros being
// exact. Results are compared as bit patterns with a native run. NaN results are reduced to one marker, since
// the sign and payload of a NaN are not fixed by the standard. No math library function is used.

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define NI __attribute__((noinline))

static uint32_t seed = 0x1B873593u;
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

static uint32_t fbits(float f)
{
	uint32_t u;
	memcpy(&u, &f, 4);
	return (u & 0x7FFFFFFFu) > 0x7F800000u ? 0x7FC00000u : u;
}

static uint64_t dbits(double d)
{
	uint64_t u;
	memcpy(&u, &d, 8);
	return (u & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull ? 0x7FF8000000000000ull : u;
}

static void mixf(float f) { mix(fbits(f)); }

static void mixd(double d)
{
	uint64_t u = dbits(d);
	mix((uint32_t)u);
	mix((uint32_t)(u >> 32));
}

// Random floats: any bit pattern, small integers, values close together, tiny and huge values.
// Each call of rnd() is its own statement: no result may depend on the order two calls are evaluated in.
static uint32_t rshift(void)
{
	uint32_t v = rnd();
	return v >> (rnd() & 31);
}

static uint64_t r64(uint32_t high_mask)
{
	uint64_t v = (uint64_t)(rnd() & high_mask) << 32;
	v |= rnd();
	return v;
}

static float rf(void)
{
	uint32_t r = rnd(), u;
	float f;
	switch (r & 7) {
	case 0: return (float)(int32_t)rshift();
	case 1: return (float)(int32_t)(rnd() % 2001) - 1000.0f;
	case 2: u = (rnd() & 0x807FFFFFu) | 0x3F800000u; break;   // 1.0 to 2.0, either sign
	case 3: u = rnd() & 0x807FFFFFu; break;                  // subnormal
	case 4: u = (rnd() & 0x80FFFFFFu) | 0x7E000000u; break;   // near the top of the range
	default: u = rnd(); break;
	}
	memcpy(&f, &u, 4);
	return f;
}

static double rd(void)
{
	uint32_t r = rnd();
	uint64_t u;
	double d;
	switch (r & 7) {
	case 0: return (double)(int32_t)rshift();
	case 1: return (double)rf();
	case 2: u = r64(0x800FFFFFu) | 0x3FF0000000000000ull; break;
	case 3: u = r64(0x800FFFFFu); break;
	default: u = r64(0xFFFFFFFFu); break;
	}
	memcpy(&d, &u, 8);
	return d;
}

NI static float fadd(float a, float b) { return a + b; }
NI static float fsub(float a, float b) { return a - b; }
NI static float fmul(float a, float b) { return a * b; }
NI static float fdiv(float a, float b) { return a / b; }
NI static float fneg(float a) { return -a; }
NI static double dadd(double a, double b) { return a + b; }
NI static double dsub(double a, double b) { return a - b; }
NI static double dmul(double a, double b) { return a * b; }
NI static double ddiv(double a, double b) { return a / b; }
NI static double f2d(float a) { return a; }
NI static float d2f(double a) { return (float)a; }
NI static float i2f(int32_t a) { return (float)a; }
NI static float u2f(uint32_t a) { return (float)a; }
NI static double i2d(int32_t a) { return a; }
NI static double u2d(uint32_t a) { return a; }
NI static double l2d(int64_t a) { return (double)a; }
NI static float l2f(int64_t a) { return (float)a; }
NI static int32_t f2i(float a) { return (int32_t)a; }
NI static uint32_t f2u(float a) { return (uint32_t)a; }
NI static int32_t d2i(double a) { return (int32_t)a; }
NI static int64_t d2l(double a) { return (int64_t)a; }

NI static uint32_t fcmp(float a, float b)
{
	return (uint32_t)(a == b) | (uint32_t)(a != b) << 1 | (uint32_t)(a < b) << 2 | (uint32_t)(a <= b) << 3 |
	       (uint32_t)(a > b) << 4 | (uint32_t)(a >= b) << 5;
}

NI static uint32_t dcmp(double a, double b)
{
	return (uint32_t)(a == b) | (uint32_t)(a != b) << 1 | (uint32_t)(a < b) << 2 | (uint32_t)(a <= b) << 3 |
	       (uint32_t)(a > b) << 4 | (uint32_t)(a >= b) << 5;
}

int main(void)
{
	enum { N = 5000 };

	for (int i = 0; i < N; i++) {
		float a = rf(), b = rf();
		mixf(fadd(a, b));
		mixf(fsub(a, b));
		mixf(fmul(a, b));
		mixf(fdiv(a, b));
		mixf(fneg(a));
		mix(fcmp(a, (i & 7) ? b : a));
	}
	group("float");

	for (int i = 0; i < N; i++) {
		double a = rd(), b = rd();
		mixd(dadd(a, b));
		mixd(dsub(a, b));
		mixd(dmul(a, b));
		mixd(ddiv(a, b));
		mix(dcmp(a, (i & 7) ? b : a));
	}
	group("double");

	for (int i = 0; i < N; i++) {
		float f = rf();
		double d = rd();
		uint32_t u = rshift();
		uint64_t lw = r64(0xFFFFFFFFu);
		int64_t l = (int64_t)(lw >> (rnd() & 63));
		mixd(f2d(f));
		mixf(d2f(d));
		mixf(i2f((int32_t)u));
		mixf(u2f(u));
		mixd(i2d((int32_t)u));
		mixd(u2d(u));
		mixd(l2d(l));
		mixf(l2f(-l));
		// A conversion to an integer is defined only when the value fits.
		if (f > -2147483000.0f && f < 2147483000.0f)
			mix((uint32_t)f2i(f));
		if (f >= 0.0f && f < 4294967000.0f)
			mix(f2u(f));
		if (d > -2147483000.0 && d < 2147483000.0)
			mix((uint32_t)d2i(d));
		if (d > -9.0e18 && d < 9.0e18) {
			int64_t v = d2l(d);
			mix((uint32_t)v);
			mix((uint32_t)((uint64_t)v >> 32));
		}
	}
	group("convert");

	// A short numeric loop of the kind signal processing code is made of.
	double acc = 0.0, x = 0.125;
	float y = 1.0f;
	for (int i = 0; i < 4000; i++) {
		acc = acc * 0.999 + x * x - 0.25 * x;
		x = x * 1.0009765625 + 0.001953125;
		if (x > 3.0)
			x -= 2.875;
		y = y * 0.99f + (float)x * 0.01f;
		mixd(acc);
		mixf(y);
	}
	group("filter");
	return 0;
}
