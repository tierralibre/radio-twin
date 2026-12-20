// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// A sine without the math library, so that every host makes the same samples.
#ifndef TWIN_SINE_Q_H
#define TWIN_SINE_Q_H

#include <stdint.h>

// A quarter of a sine in 64 steps, peak 32767.
static const int16_t sine_q[65] = {
	0, 804, 1608, 2410, 3212, 4011, 4808, 5602, 6393, 7179, 7962, 8739, 9512, 10278, 11039, 11793, 12539, 13279,
	14010, 14732, 15446, 16151, 16846, 17530, 18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594, 23170,
	23731, 24279, 24811, 25329, 25832, 26319, 26790, 27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956,
	30273, 30571, 30852, 31113, 31356, 31580, 31785, 31971, 32137, 32285, 32412, 32521, 32609, 32678, 32728,
	32757, 32767,
};

// The sine of a phase whose full circle is 2^32, peak 32767.
static inline int32_t sine_q15(uint32_t phase)
{
	unsigned quad = phase >> 30, i = (phase >> 24) & 0x3F, frac = (phase >> 16) & 0xFF;
	int32_t v = quad & 1 ? sine_q[64 - i] + (sine_q[63 - i] - sine_q[64 - i]) * (int32_t)frac / 256
	                     : sine_q[i] + (sine_q[i + 1] - sine_q[i]) * (int32_t)frac / 256;

	return quad & 2 ? -v : v;
}

#endif
