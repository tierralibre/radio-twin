// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors

#include "rda5807m.h"

#include <string.h>

#define R02_ENABLE     0x0001u
#define R02_SOFT_RESET 0x0002u
#define R02_SKMODE     0x0080u
#define R02_SEEK       0x0100u
#define R02_SEEKUP     0x0200u
#define R03_TUNE       0x0010u
#define R0A_STC        0x4000u
#define R0A_SF         0x2000u
#define R0A_ST         0x0400u
#define TUNE_MS        20u     // assumed: the datasheet gives no fixed figure a driver may rely on; drivers poll STC

static void defaults(rda5807m_t *r)
{
	memset(r->reg, 0, sizeof r->reg);
	r->reg[0x00] = 0x5804;   // chip ID 0x58 in the high byte
	r->reg[0x04] = 0x0400;   // assumed power-on values of 0x04, 0x05 and 0x07; a driver writes them anyway
	r->reg[0x05] = 0x888B;
	r->reg[0x07] = 0x4202;
	r->busy = false;
	r->seek_failed = false;
}

void rda5807m_init(rda5807m_t *r, uint64_t cycles_per_ms)
{
	memset(r, 0, sizeof *r);
	r->cycles_per_ms = cycles_per_ms;
	r->scl = r->sda = true;
	defaults(r);
}

static uint32_t band_low_khz(const rda5807m_t *r)
{
	switch ((r->reg[0x03] >> 2) & 3) {
	case 0: return 87000;
	case 1: case 2: return 76000;
	default: return (r->reg[0x07] & 0x0200) ? 65000 : 50000;
	}
}

static uint32_t band_high_khz(const rda5807m_t *r)
{
	switch ((r->reg[0x03] >> 2) & 3) {
	case 0: case 2: return 108000;
	case 1: return 91000;
	default: return 76000;
	}
}

static uint32_t space_khz(const rda5807m_t *r)
{
	static const uint8_t khz[4] = { 100, 200, 50, 25 };
	return khz[r->reg[0x03] & 3];
}

static uint32_t chan_khz(const rda5807m_t *r, uint16_t chan)
{
	return band_low_khz(r) + chan * space_khz(r);
}

uint32_t rda5807m_khz(const rda5807m_t *r)
{
	return (r->reg[0x02] & R02_ENABLE) ? chan_khz(r, r->reg[0x0A] & 0x03FF) : 0;
}

static int station_at(const rda5807m_t *r, uint32_t khz)
{
	for (unsigned i = 0; i < r->stations; i++) {
		if (r->station[i].khz == khz)
			return (int)i;
	}
	return -1;
}

static void settle(rda5807m_t *r)
{
	if (!r->busy || r->now < r->busy_until)
		return;
	r->busy = false;
	r->reg[0x0A] = (uint16_t)((r->reg[0x0A] & ~0x03FFu & ~R0A_SF) | (r->pending_chan & 0x03FF) | R0A_STC |
	                          (r->seek_failed ? R0A_SF : 0));
	r->reg[0x03] = (uint16_t)((r->reg[0x03] & ~R03_TUNE & 0x003Fu) | (r->pending_chan << 6));
	r->reg[0x02] &= (uint16_t)~R02_SEEK;
}

static uint16_t read_reg(rda5807m_t *r, unsigned n)
{
	settle(r);
	n &= 15;
	if (n == 0x0A || n == 0x0B) {
		int s = (r->reg[0x02] & R02_ENABLE) && !r->busy ? station_at(r, rda5807m_khz(r)) : -1;
		if (n == 0x0A)
			return (uint16_t)((r->reg[0x0A] & ~R0A_ST) | (s >= 0 ? R0A_ST : 0));
		// RSSI 15:9, "this is a station" bit 8, ready bit 7. An empty channel reads a low level.
		return (uint16_t)((s >= 0 ? (r->station[s].rssi & 0x7Fu) << 9 | 0x0100u : 8u << 9) |
		                  ((r->reg[0x02] & R02_ENABLE) && !r->busy ? 0x0080u : 0));
	}
	return r->reg[n];
}

static void start_seek(rda5807m_t *r)
{
	uint32_t low = band_low_khz(r), high = band_high_khz(r), step = space_khz(r);
	uint32_t at = chan_khz(r, r->reg[0x0A] & 0x03FF), khz = at;
	bool up = r->reg[0x02] & R02_SEEKUP, wrap = !(r->reg[0x02] & R02_SKMODE);

	r->seek_failed = true;
	for (uint32_t n = (high - low) / step + 1; n; n--) {
		if (up) {
			if (khz + step > high) {
				if (!wrap)
					break;
				khz = low;
			} else {
				khz += step;
			}
		} else if (khz < low + step) {
			if (!wrap)
				break;
			khz = high;
		} else {
			khz -= step;
		}
		// assumed: every station in the list is strong enough to stop a seek, whatever the threshold in 0x05
		if (station_at(r, khz) >= 0) {
			r->seek_failed = false;
			break;
		}
		if (khz == at)
			break;
	}
	r->pending_chan = (uint16_t)((khz - low) / step);
	r->reg[0x0A] &= (uint16_t)~(R0A_STC | R0A_SF);
	r->busy = true;
	// assumed: a seek takes a tune time for each channel it passes; one tune time is charged here
	r->busy_until = r->now + TUNE_MS * r->cycles_per_ms;
	r->seeks++;
}

static void write_reg(rda5807m_t *r, unsigned n, uint16_t v)
{
	settle(r);
	n &= 15;
	if (n == 0x00 || n >= 0x0A)
		return;   // read-only
	uint16_t old = r->reg[n];
	r->reg[n] = v;
	if (n == 0x02) {
		if (v & R02_SOFT_RESET) {
			defaults(r);
			return;
		}
		if (!(v & R02_ENABLE))
			r->reg[0x0A] &= (uint16_t)~R0A_STC;
		else if ((v & R02_SEEK) && !(old & R02_SEEK))
			start_seek(r);
	} else if (n == 0x03 && (v & R03_TUNE) && (r->reg[0x02] & R02_ENABLE)) {
		r->pending_chan = v >> 6;
		r->seek_failed = false;
		r->reg[0x0A] &= (uint16_t)~(R0A_STC | R0A_SF);
		r->busy = true;
		r->busy_until = r->now + TUNE_MS * r->cycles_per_ms;
		r->tunes++;
	}
}

// One byte from the master. `count` is 0 for the address byte. Returns true to acknowledge.
static bool byte_in(rda5807m_t *r, uint8_t v)
{
	if (r->count == 0) {
		r->addr = v >> 1;
		if (r->addr != 0x10 && r->addr != 0x11)
			return false;
		if (r->addr == 0x10)
			r->pointer = (v & 1) ? 0x0A : 0x02;   // sequential access starts here
		r->high_byte = true;
		r->turn = v & 1;
		return true;
	}
	if (r->addr == 0x11 && r->count == 1) {
		r->pointer = v & 15;
		return true;
	}
	if (r->high_byte) {
		r->hold = v;   // kept until the low byte arrives
	} else {
		write_reg(r, r->pointer, (uint16_t)(r->hold << 8 | v));
		r->pointer = (r->pointer + 1) & 15;
		r->writes++;
	}
	r->high_byte = !r->high_byte;
	return true;
}

static uint8_t byte_out(rda5807m_t *r)
{
	uint16_t v = read_reg(r, r->pointer);
	uint8_t out = r->high_byte ? (uint8_t)(v >> 8) : (uint8_t)v;

	if (!r->high_byte) {
		r->pointer = (r->pointer + 1) & 15;
		r->reads++;
	}
	r->high_byte = !r->high_byte;
	return out;
}

bool rda5807m_sda_low(const rda5807m_t *r)
{
	return r->fitted && r->drive_low;
}

void rda5807m_pins(rda5807m_t *r, bool scl, bool sda, uint64_t now)
{
	bool was_scl = r->scl, was_sda = r->sda;

	r->scl = scl;
	r->sda = sda;
	r->now = now;
	if (!r->fitted)
		return;
	if (scl && was_scl && sda != was_sda && !r->drive_low) {
		// Data moving while the clock is high: START (falling) or STOP (rising).
		r->active = !sda;
		r->clocks = 0;
		r->count = 0;
		r->sending = false;
		r->turn = false;
		r->drive_low = false;
		if (!sda)
			r->starts++;
		return;
	}
	if (!r->active || scl == was_scl)
		return;
	if (scl) {
		if (r->clocks < 8) {
			if (!r->sending)
				r->shift = (uint8_t)(r->shift << 1 | (sda ? 1 : 0));
			if (++r->clocks == 8 && !r->sending) {
				r->turn = false;
				r->ack = byte_in(r, r->shift);
				if (!r->ack) {
					r->naks++;
					r->turn = false;
				}
				r->count++;
			}
		} else {
			// The ninth clock. When the chip is sending, the master says here whether it wants more.
			if (r->sending && sda) {
				r->sending = false;
				r->active = false;
			}
			r->clocks = 9;
		}
		return;
	}
	// Clock falling: the moment to change what the chip puts on the data line.
	if (r->clocks == 8) {
		r->drive_low = !r->sending && r->ack;
	} else if (r->clocks == 9) {
		r->clocks = 0;
		// An address with the read bit turns the bus around after its acknowledge, not before.
		if (r->turn) {
			r->turn = false;
			r->sending = true;
		}
		if (r->sending) {
			r->shift = byte_out(r);
			r->drive_low = !(r->shift & 0x80);
		} else {
			r->drive_low = false;
		}
	} else if (r->sending && r->clocks > 0) {
		r->drive_low = !((r->shift >> (7 - r->clocks)) & 1);
	}
}
