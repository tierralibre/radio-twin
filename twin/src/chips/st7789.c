// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors

#include "st7789.h"

#include <string.h>

void st7789_reset(st7789_t *d)
{
	uint64_t pixels = d->pixels, frames = d->frames, unknown = d->unknown_cmds, commands = d->commands;

	memset(d, 0, sizeof *d);
	d->sleeping = true;
	d->colmod = 0x66;
	d->xe = ST7789_W - 1;
	d->ye = ST7789_H - 1;
	d->pixels = pixels;
	d->frames = frames;
	d->unknown_cmds = unknown;
	d->commands = commands;
}

// Logical size: MADCTL bit 5 swaps rows and columns.
static unsigned lw(const st7789_t *d) { return (d->madctl & 0x20) ? ST7789_H : ST7789_W; }
static unsigned lh(const st7789_t *d) { return (d->madctl & 0x20) ? ST7789_W : ST7789_H; }

static void put_pixel(st7789_t *d, uint16_t color)
{
	unsigned x = d->x, y = d->y;

	if (x < lw(d) && y < lh(d)) {
		unsigned col = x, row = y;
		if (d->madctl & 0x20) {
			col = y;
			row = x;
		}
		if (d->madctl & 0x40)
			col = ST7789_W - 1 - col;
		if (d->madctl & 0x80)
			row = ST7789_H - 1 - row;
		d->gram[row * ST7789_W + col] = color;
	}
	d->pixels++;
	if (d->x >= d->xe) {
		d->x = d->xs;
		d->y = d->y >= d->ye ? d->ys : (uint16_t)(d->y + 1);
	} else {
		d->x++;
	}
}

void st7789_write(st7789_t *d, bool is_data, uint8_t v)
{
	if (!is_data) {
		d->cmd = v;
		d->nparam = 0;
		d->have_hi = false;
		d->commands++;
		switch (v) {
		case 0x01: st7789_reset(d); break;
		case 0x10: d->sleeping = true; break;
		case 0x11: d->sleeping = false; break;
		case 0x20: d->inverted = false; break;
		case 0x21: d->inverted = true; break;
		case 0x28: d->display_on = false; break;
		case 0x29: d->display_on = true; break;
		case 0x2C:
			d->x = d->xs;
			d->y = d->ys;
			d->frames++;
			break;
		case 0x00: case 0x13: case 0x2A: case 0x2B: case 0x34: case 0x35: case 0x36: case 0x38: case 0x39:
		case 0x3A: case 0x3C: case 0xB0: case 0xB1: case 0xB2: case 0xB7: case 0xBB: case 0xC0: case 0xC2:
		case 0xC3: case 0xC4: case 0xC6: case 0xD0: case 0xD6: case 0xE0: case 0xE1:
			break;   // window and settings, taken below, or analog settings with nothing to see
		default:
			d->unknown_cmds++;
			d->last_unknown = v;
		}
		return;
	}
	unsigned k = d->nparam++;
	switch (d->cmd) {
	case 0x2A:
		if (k == 0) d->xs = (uint16_t)(v << 8);
		else if (k == 1) d->xs |= v;
		else if (k == 2) d->xe = (uint16_t)(v << 8);
		else if (k == 3) d->xe |= v;
		break;
	case 0x2B:
		if (k == 0) d->ys = (uint16_t)(v << 8);
		else if (k == 1) d->ys |= v;
		else if (k == 2) d->ye = (uint16_t)(v << 8);
		else if (k == 3) d->ye |= v;
		break;
	case 0x36: if (k == 0) d->madctl = v; break;
	case 0x3A: if (k == 0) d->colmod = v; break;
	case 0x2C:
	case 0x3C:
		// 16 bits per pixel, high byte first. Other pixel formats are not modeled: their data is dropped.
		if ((d->colmod & 7) != 5)
			break;
		if (!d->have_hi) {
			d->hi = v;
			d->have_hi = true;
		} else {
			d->have_hi = false;
			put_pixel(d, (uint16_t)(d->hi << 8 | v));
		}
		break;
	}
}

void st7789_render(const st7789_t *d, uint8_t *rgb, bool rotate180, bool normally_inverted)
{
	bool lit = d->display_on && !d->sleeping;
	bool invert = d->inverted != normally_inverted;

	for (unsigned row = 0; row < ST7789_H; row++) {
		for (unsigned col = 0; col < ST7789_W; col++) {
			unsigned r = rotate180 ? ST7789_H - 1 - row : row, c = rotate180 ? ST7789_W - 1 - col : col;
			uint16_t p = lit ? d->gram[r * ST7789_W + c] : (invert ? 0xFFFF : 0);
			if (invert)
				p = (uint16_t)~p;
			uint8_t *o = rgb + 3 * (row * ST7789_W + col);
			unsigned r5 = p >> 11, g6 = (p >> 5) & 63, b5 = p & 31;
			o[0] = (uint8_t)((r5 << 3) | (r5 >> 2));
			o[1] = (uint8_t)((g6 << 2) | (g6 >> 4));
			o[2] = (uint8_t)((b5 << 3) | (b5 >> 2));
		}
	}
}
