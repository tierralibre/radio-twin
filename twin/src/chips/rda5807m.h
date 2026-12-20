// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// RDA5807M broadcast FM receiver, as far as a driver can see it: the I2C slave (0x11 random access, 0x10
// sequential access), the register file, tune and seek with their "complete" flag, and what it reports about the
// station it is on. From the summary of the public datasheet in RadioFoundry's airband-and-broadcast.md 4.2.
// Audio is not produced here.

#ifndef TWIN_RDA5807M_H
#define TWIN_RDA5807M_H

#include <stdbool.h>
#include <stdint.h>

#define RDA_MAX_STATIONS 16

typedef struct {
	bool fitted;
	// The air: stations the antenna hears.
	struct { uint32_t khz; uint8_t rssi; } station[RDA_MAX_STATIONS];   // rssi 0..127 on the chip's own scale
	unsigned stations;

	uint16_t reg[16];
	uint64_t busy_until;      // a tune or seek ends at this cycle
	bool busy, seek_failed;
	uint16_t pending_chan;
	uint64_t cycles_per_ms, now;

	// I2C slave
	bool scl, sda;            // the lines as last seen (sda: what the master does with it)
	bool active, drive_low, sending, ack;
	unsigned clocks;          // rising edges in the current byte, 0..9
	uint8_t shift, hold;
	bool turn;                // an address with the read bit was acknowledged: send from the next byte on
	unsigned count;           // bytes since START, the address included
	uint8_t addr, pointer;
	bool high_byte;

	uint64_t starts, reads, writes, naks, tunes, seeks;
} rda5807m_t;

void rda5807m_init(rda5807m_t *r, uint64_t cycles_per_ms);
// The two bus lines as the master leaves them (true = high or released).
void rda5807m_pins(rda5807m_t *r, bool scl, bool sda, uint64_t now);
// True when the chip holds the data line low.
bool rda5807m_sda_low(const rda5807m_t *r);
// The frequency the chip is on, in kHz (0 when powered down).
uint32_t rda5807m_khz(const rda5807m_t *r);

#endif
