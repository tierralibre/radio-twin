// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
// Smallest bench program: the C library's formatted output and a 64-bit product.
#include <stdint.h>
#include <stdio.h>

int main(void)
{
	volatile uint32_t a = 123456789u, b = 987654321u;
	uint64_t p = (uint64_t)a * b;

	printf("hello from the twin: %u * %u = %08x%08x\n", (unsigned)a, (unsigned)b, (unsigned)(p >> 32), (unsigned)p);
	return 0;
}
