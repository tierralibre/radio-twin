// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors

#include "spi_nor.h"

#include <stdlib.h>
#include <string.h>

bool spi_nor_init(spi_nor_t *f, uint32_t size)
{
	memset(f, 0, sizeof *f);
	f->mem = malloc(size);
	if (!f->mem)
		return false;
	memset(f->mem, 0xFF, size);
	f->size = size;
	// A Puya 16 MB part: the one fitted with both RF sections (hardware-dm32.md 8.10).
	f->jedec[0] = 0x85;
	f->jedec[1] = 0x20;
	f->jedec[2] = 0x18;
	for (unsigned i = 0; i < 16; i++)
		f->uid[i] = (uint8_t)(0x54 + i * 7);
	return true;
}

void spi_nor_attach(spi_nor_t *f, uint8_t *mem, uint32_t size)
{
	memset(f, 0, sizeof *f);
	f->mem = mem;
	f->borrowed = true;
	f->size = size;
	for (unsigned i = 0; i < 16; i++)
		f->uid[i] = (uint8_t)(0xA1 + i * 5);
}

void spi_nor_free(spi_nor_t *f)
{
	if (!f->borrowed)
		free(f->mem);
	f->mem = NULL;
}

static bool allowed(spi_nor_t *f, uint32_t addr)
{
	if (addr >= f->protect_below)
		return true;
	if (f->protect_hits++ == 0)
		f->first_protect_addr = addr;
	return !f->protect_enforce;
}

static void erase(spi_nor_t *f, uint32_t addr, uint32_t len)
{
	addr &= ~(len - 1);
	if (!f->wel || addr >= f->size || !allowed(f, addr))
		return;
	memset(f->mem + addr, 0xFF, len);
	f->erases++;
	f->dirty = true;
}

void spi_nor_select(spi_nor_t *f, bool selected)
{
	if (f->selected && !selected) {
		// The command is carried out when chip select is released.
		switch (f->cmd) {
		case 0x06: if (f->n == 1) f->wel = true; break;
		case 0x04: f->wel = false; break;
		case 0x02:
			if (f->wel && f->page_len && allowed(f, f->page_addr)) {
				// Programming only clears bits, and wraps inside its 256-byte page.
				uint32_t base = f->page_addr & ~0xFFu;
				for (unsigned i = 0; i < f->page_len; i++) {
					uint32_t a = base | ((f->page_addr + i) & 0xFF);
					if (a < f->size)
						f->mem[a] &= f->page[i];
				}
				f->programs++;
				f->bytes_programmed += f->page_len;
				f->dirty = true;
			}
			f->wel = false;
			break;
		case 0x20: if (f->n >= 4) erase(f, f->addr, 0x1000); f->wel = false; break;
		case 0x52: if (f->n >= 4) erase(f, f->addr, 0x8000); f->wel = false; break;
		case 0xD8: if (f->n >= 4) erase(f, f->addr, 0x10000); f->wel = false; break;
		case 0x60:
		case 0xC7:
			if (f->wel && allowed(f, 0)) {
				memset(f->mem, 0xFF, f->size);
				f->erases++;
				f->dirty = true;
			}
			f->wel = false;
			break;
		case 0x01:
		case 0x31:
		case 0x11: f->wel = false; break;   // status register writes: accepted, nothing kept
		}
	}
	if (selected && !f->selected) {
		f->n = 0;
		f->cmd = 0;
		f->page_len = 0;
	}
	f->selected = selected;
}

uint8_t spi_nor_xfer(spi_nor_t *f, uint8_t out)
{
	uint8_t in = 0xFF;

	if (!f->selected)
		return 0xFF;
	if (f->n == 0) {
		f->cmd = out;
		f->n = 1;
		f->addr = 0;
		switch (out) {
		case 0x9F: case 0x4B: case 0x03: case 0x0B: case 0x06: case 0x04: case 0x05: case 0x35: case 0x15:
		case 0x02: case 0x20: case 0x52: case 0xD8: case 0x60: case 0xC7: case 0x48: case 0x01: case 0x31:
		case 0x11: case 0xAB: case 0xB9: case 0x66: case 0x99: case 0x90: case 0x5A:
			break;
		default:
			f->unknown_cmds++;
			f->last_unknown = out;
		}
		return 0xFF;
	}
	unsigned k = f->n++;   // index of this byte after the command byte, from 1
	switch (f->cmd) {
	case 0x9F: in = f->jedec[(k - 1) % 3]; break;
	case 0x90: in = k <= 3 ? 0xFF : ((k & 1) ? f->jedec[2] - 1 : f->jedec[0]); break;
	case 0xAB: in = k <= 3 ? 0xFF : (uint8_t)(f->jedec[2] - 1); break;
	case 0x4B: in = k <= 4 ? 0xFF : f->uid[(k - 5) % 16]; break;
	case 0x05: in = f->wel ? 0x02 : 0x00; break;   // an operation is over by the time it can be polled
	case 0x35: in = 0x02; break;                   // quad enable set, as shipped
	case 0x15: in = 0x00; break;
	case 0x48: in = 0xFF; break;                   // security registers: blank
	case 0x5A: in = 0xFF; break;                   // no parameter table
	case 0x03:
	case 0x0B: {
		unsigned head = f->cmd == 0x0B ? 4 : 3;
		if (k <= 3) {
			f->addr = (f->addr << 8) | out;
		} else if (k > head) {
			in = f->addr < f->size ? f->mem[f->addr] : 0xFF;
			f->addr = (f->addr + 1) % f->size;
			if (k == head + 1)
				f->reads++;
		}
		break;
	}
	case 0x02:
		if (k <= 3) {
			f->addr = (f->addr << 8) | out;
			f->page_addr = f->addr;
		} else if (f->page_len < sizeof f->page) {
			f->page[f->page_len++] = out;
		} else {
			// More than a page: the part wraps and the oldest bytes are overwritten.
			memmove(f->page, f->page + 1, sizeof f->page - 1);
			f->page[sizeof f->page - 1] = out;
			f->page_addr++;
		}
		break;
	case 0x20:
	case 0x52:
	case 0xD8:
		if (k <= 3)
			f->addr = (f->addr << 8) | out;
		break;
	}
	return in;
}
