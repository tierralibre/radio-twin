// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// The DM-32UV's own loader, modeled: the vendor's program in the first 48 KB of program flash. Its code is not
// available to this project and is not taken apart, so this is what it does as seen from outside, from
// RadioFoundry's documents:
//
//  - A normal start: it starts the PLL and then the application at 0x0300C000 (hardware-dm32.md 1.1).
//    Assumed: that takes hrc7000_t.loader_ms, and what arrives on the cable meanwhile is lost.
//  - Update mode, when PTT and SK1 are held while the radio is switched on (hardware-dm32.md 13.2): the serial
//    protocol of platform-hrc7000.md "Factory serial loader", 115200 baud:
//      1  52                          -> 06
//      2  4D 00 00 00 01              -> 4D 01 09
//      3  06                          -> BFUV32-V2
//      4  45 00 00 00 00              -> 06
//      5  31                          -> 43
//      6  01                          -> 43
//      7  00 FF, 128 bytes, CRC       -> erases the application area, then 06 43
//      8  02 -> 43; n, 255 - n, 1024 bytes, CRC -> 06 (15 when the block is damaged or out of turn)
//      9  04                          -> the radio starts what was written
//    CRC is CRC-16/XMODEM, high byte first. Measured on a DM-32UV: the erase takes 12.6 s; 974 blocks took 125 s;
//    the loader answers steps 1 to 3 once per power-on and then ignores a new step 1; a repeated step 1 before
//    step 2 is answered again.
//    Assumed: a block is acknowledged 35 ms after its last byte (the measured rate less the time on the wire);
//    a damaged header is answered 15; bytes that fit no step are ignored; after step 9 the loader answers 06
//    and starts the application the way a normal start does.
//
// It never writes below 0x0300C000: the program flash model counts any write there.

#include "dm32.h"

#include <string.h>

#define APP_OFFSET   DM32_LOADER_SIZE
#define APP_END      HRC_FLASH_SIZE
#define ERASE_MS     12600u
#define BLOCK_MS     35u
#define BLOCK        1024u
#define HEADER_BLOCK 128u

enum { L_STARTING, L_STEP1, L_STEP2, L_STEP3, L_STEP4, L_STEP5, L_STEP6, L_STEP7, L_STEP8, L_BLOCK, L_DONE };

static uint16_t crc16_xmodem(const uint8_t *p, size_t n)
{
	uint16_t crc = 0;

	while (n--) {
		crc ^= (uint16_t)(*p++ << 8);
		for (unsigned i = 0; i < 8; i++)
			crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
	}
	return crc;
}

// One command to the program flash chip, as the loader's own SPI traffic would be.
static void chip(spi_nor_t *f, uint8_t cmd, uint32_t addr, const uint8_t *data, size_t len, bool with_addr)
{
	spi_nor_select(f, true);
	spi_nor_xfer(f, cmd);
	if (with_addr) {
		spi_nor_xfer(f, (uint8_t)(addr >> 16));
		spi_nor_xfer(f, (uint8_t)(addr >> 8));
		spi_nor_xfer(f, (uint8_t)addr);
	}
	for (size_t i = 0; i < len; i++)
		spi_nor_xfer(f, data[i]);
	spi_nor_select(f, false);
}

static void erase_app(dm32_t *b)
{
	for (uint32_t a = APP_OFFSET; a < APP_END; a += 0x1000) {
		chip(&b->pflash, 0x06, 0, NULL, 0, false);
		chip(&b->pflash, 0x20, a, NULL, 0, true);
	}
	b->loader.erases++;
}

static void program(dm32_t *b, uint32_t addr, const uint8_t *data, size_t len)
{
	for (size_t off = 0; off < len; off += 256) {
		chip(&b->pflash, 0x06, 0, NULL, 0, false);
		chip(&b->pflash, 0x02, addr + (uint32_t)off, data + off, 256, true);
	}
}

static void say(dm32_t *b, const void *bytes, size_t n)
{
	hrc_stage_tx(&b->soc, bytes, n);
}

static void say1(dm32_t *b, uint8_t v)
{
	say(b, &v, 1);
}

// The answer is due after work that takes time: nothing is read from the cable until then.
static void say_after(dm32_t *b, uint8_t first, uint8_t second, unsigned n, unsigned ms)
{
	dm32_loader_t *l = &b->loader;

	l->reply[0] = first;
	l->reply[1] = second;
	l->reply_len = n;
	l->until = b->soc.cpu.cycles + hrc_ms_to_cycles(ms);
	hrc_stage_wake(&b->soc, l->until);
}

// Collects a frame of `want` bytes; true when it is complete (in l->buf).
static bool frame(dm32_loader_t *l, uint8_t byte, unsigned want)
{
	l->buf[l->len++] = byte;
	if (l->len < want)
		return false;
	l->len = 0;
	return true;
}

static void update_byte(dm32_t *b, uint8_t byte)
{
	static const uint8_t step2[5] = { 0x4D, 0, 0, 0, 1 }, step2_answer[3] = { 0x4D, 0x01, 0x09 };
	static const uint8_t step4[5] = { 0x45, 0, 0, 0, 0 };
	dm32_loader_t *l = &b->loader;

	switch (l->state) {
	case L_STEP1:
		if (byte == 0x52) {
			say1(b, 0x06);
			l->state = L_STEP2;
		} else {
			l->ignored++;
		}
		break;
	case L_STEP2:
		if (l->len == 0 && byte == 0x52) {
			say1(b, 0x06);
		} else if (l->len == 0 && byte != step2[0]) {
			l->ignored++;
		} else if (frame(l, byte, sizeof step2)) {
			if (!memcmp(l->buf, step2, sizeof step2)) {
				say(b, step2_answer, sizeof step2_answer);
				l->state = L_STEP3;
			} else {
				l->ignored++;
			}
		}
		break;
	case L_STEP3:
		if (byte == 0x06) {
			say(b, "BFUV32-V2", 9);
			l->state = L_STEP4;
		} else {
			l->ignored++;
		}
		break;
	case L_STEP4:
		if (l->len == 0 && byte != step4[0]) {
			l->ignored++;   // a new step 1 among them: the loader answers the first three steps only once
		} else if (frame(l, byte, sizeof step4)) {
			if (!memcmp(l->buf, step4, sizeof step4)) {
				say1(b, 0x06);
				l->state = L_STEP5;
			} else {
				l->ignored++;
			}
		}
		break;
	case L_STEP5:
		if (byte == 0x31) {
			say1(b, 0x43);
			l->state = L_STEP6;
		} else {
			l->ignored++;
		}
		break;
	case L_STEP6:
		if (byte == 0x01) {
			say1(b, 0x43);
			l->state = L_STEP7;
		} else {
			l->ignored++;
		}
		break;
	case L_STEP7:
		if (!frame(l, byte, 2 + HEADER_BLOCK + 2))
			break;
		if (l->buf[0] != 0x00 || l->buf[1] != 0xFF ||
		    crc16_xmodem(l->buf + 2, HEADER_BLOCK) != (l->buf[2 + HEADER_BLOCK] << 8 | l->buf[3 + HEADER_BLOCK])) {
			say1(b, 0x15);
			l->naks++;
			break;
		}
		erase_app(b);
		l->next_block = 0;
		l->state = L_STEP8;
		say_after(b, 0x06, 0x43, 2, ERASE_MS);
		break;
	case L_STEP8:
		if (byte == 0x02) {
			say1(b, 0x43);
			l->state = L_BLOCK;
		} else if (byte == 0x04) {
			say1(b, 0x06);
			l->finished++;
			l->state = L_DONE;
		} else {
			l->ignored++;
		}
		break;
	case L_BLOCK: {
		if (!frame(l, byte, 2 + BLOCK + 2))
			break;
		l->state = L_STEP8;
		uint32_t addr = APP_OFFSET + l->next_block * BLOCK;
		bool ok = l->buf[0] == ((l->next_block + 1) & 0xFF) && l->buf[1] == 0xFF - l->buf[0] &&
		          crc16_xmodem(l->buf + 2, BLOCK) == (l->buf[2 + BLOCK] << 8 | l->buf[3 + BLOCK]) &&
		          addr + BLOCK <= APP_END;
		if (!ok) {
			say1(b, 0x15);
			l->naks++;
			break;
		}
		program(b, addr, l->buf + 2, BLOCK);
		l->next_block++;
		l->blocks++;
		say_after(b, 0x06, 0, 1, BLOCK_MS);
		break;
	}
	}
}

bool dm32_loader(void *ctx, bool begin, uint32_t *entry)
{
	dm32_t *b = ctx;
	dm32_loader_t *l = &b->loader;
	hrc7000_t *s = &b->soc;
	uint8_t byte;

	*entry = DM32_APP_BASE;
	if (begin) {
		const uint32_t keys = 1u << DM32_KEY_PTT | 1u << DM32_KEY_SK1;

		hrc_loader_handover(s);   // its first work: the PLL, and the UART at 115200 baud
		l->starts++;
		l->len = 0;
		l->reply_len = 0;
		if ((b->keys & keys) == keys) {
			l->update_sessions++;
			l->state = L_STEP1;
			l->until = UINT64_MAX;
		} else {
			l->state = L_STARTING;
			l->until = s->cpu.cycles + hrc_ms_to_cycles(s->loader_ms);
			hrc_stage_wake(s, l->until);
		}
		return true;
	}
	if (l->state == L_STARTING) {
		while (hrc_stage_rx(s, &byte, 1))
			l->ignored++;
		if (s->cpu.cycles < l->until) {
			hrc_stage_wake(s, l->until);
			return true;
		}
		return false;
	}
	if (l->reply_len) {
		if (s->cpu.cycles < l->until) {
			hrc_stage_wake(s, l->until);
			return true;
		}
		say(b, l->reply, l->reply_len);
		l->reply_len = 0;
	}
	while (!l->reply_len && l->state != L_DONE && hrc_stage_rx(s, &byte, 1))
		update_byte(b, byte);
	// After the end of the transfer the last answer leaves, then the radio starts what was written.
	return !(l->state == L_DONE && hrc_stage_tx_idle(s));
}
