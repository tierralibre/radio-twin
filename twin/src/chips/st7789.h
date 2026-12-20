// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// ST7789 display controller, 240 x 320, parallel bus: command and data bytes in, a frame memory out.
// Behavior from the controller's public datasheet.

#ifndef TWIN_ST7789_H
#define TWIN_ST7789_H

#include <stdbool.h>
#include <stdint.h>

#define ST7789_W 240
#define ST7789_H 320

typedef struct {
	uint16_t gram[ST7789_W * ST7789_H];   // frame memory in the glass's own order (row 0 = the panel's first line)
	uint8_t cmd;
	unsigned nparam;
	uint8_t madctl, colmod;
	bool sleeping, display_on, inverted;
	uint16_t xs, xe, ys, ye;              // address window, in the coordinates MADCTL defines
	uint16_t x, y;
	bool have_hi;
	uint8_t hi;
	uint64_t pixels, frames, unknown_cmds, commands;
	uint8_t last_unknown;
} st7789_t;

void st7789_reset(st7789_t *d);
void st7789_write(st7789_t *d, bool is_data, uint8_t value);
// What a viewer sees, as 8-bit RGB, 240 x 320. `rotate180`: the glass is mounted upside down in its housing.
// `normally_inverted`: a panel that shows true colors with inversion on.
void st7789_render(const st7789_t *d, uint8_t *rgb, bool rotate180, bool normally_inverted);

#endif
