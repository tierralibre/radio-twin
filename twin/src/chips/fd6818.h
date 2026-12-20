// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// FD6818 RF transceiver: its three-wire register bus and the registers a firmware reads back.
// Source: RadioFoundry's hardware description (docs/spec/hardware-dm32.md section 8, rf-fd6818.md). The radio
// side (what is on the air, what the receiver hears) comes from outside through the fields marked "world".

#ifndef TWIN_FD6818_H
#define TWIN_FD6818_H

#include <stdbool.h>
#include <stdint.h>

enum {
	FD6818_CLASSIC,   // the classic RF section: locks with the classic register set-up
	FD6818_NEWER,     // the newer RF section (radios shipped with firmware 050): locks only with its own set-up
};

#define FD6818_STATIONS 16

typedef struct {
	int variant;
	uint16_t reg[128];

	// Bus state
	bool cs_low, clk;
	unsigned edges;            // rising clock edges in this frame
	uint32_t shift;
	bool is_read;               // this frame's address byte had bit 7 set
	uint16_t read_value;

	uint64_t state_cycle;      // when the state or frequency registers last changed
	uint64_t lock_delay;       // cycles from that change to "locked"

	// World: one carrier at the antenna. The chip hears it while it receives, locked, on that frequency.
	bool air_on;
	uint32_t air_hz;
	int air_dbm;               // its level at the antenna
	uint32_t air_ctcss_mhz;    // its sub-audio tone in thousandths of a hertz; 0 = none
	// World: more carriers at the antenna, each a frequency and a level, without sound or tone (hz 0: none).
	// Of all the carriers within FD6818_CHANNEL_HZ of its frequency the chip hears the strongest; the one
	// above before one of these at the same level.
	struct { uint32_t hz; int dbm; } station[FD6818_STATIONS];
	int sens_dbm;              // the level that gives 12 dB SINAD
	uint16_t tone_word;        // register 0x07 as last written with bit 13 clear: the receive tone
	uint32_t lfsr;             // the receiver's noise in its audio
	uint32_t lfsr_rd;          // the scatter of its noise readings
	uint32_t tone_phase;       // the sub-audio tone it sends; a full circle is 2^32

	uint64_t af_samples, af_loud, af_heard;   // audio samples made; not silent; made while the carrier was heard

	uint64_t writes, reads, short_frames, calibrations;
	uint64_t write_count[128];
} fd6818_t;

void fd6818_init(fd6818_t *c, int variant, uint64_t cycles_per_ms);
// The three pins as the SoC drives them. `data_driven` false = the SoC has released the data line.
void fd6818_pins(fd6818_t *c, bool cs_low, bool clk, bool data_driven, bool data_level, uint64_t now);
// The data line as the chip drives it; false when the chip is not driving.
bool fd6818_data_out(const fd6818_t *c, bool *level);
uint32_t fd6818_frequency_hz(const fd6818_t *c);
bool fd6818_locked(const fd6818_t *c, uint64_t now);

// ---- The receiver (hardware-dm32.md 8.4) ----
// What the antenna carries from now on.
void fd6818_air(fd6818_t *c, bool on, uint32_t hz, int dbm, uint32_t ctcss_mhz);
// One of the carriers without sound: station i (0 .. FD6818_STATIONS - 1) at hz and dbm; hz 0 takes it away.
void fd6818_station(fd6818_t *c, unsigned i, uint32_t hz, int dbm);
// The carrier the chip hears now: -1 none, 0 the one with sound, 1 + i station i. *dbm gets its level.
int fd6818_heard(const fd6818_t *c, uint64_t now, int *dbm);
// The chip receives, locked, within FD6818_CHANNEL_HZ of the carrier.
bool fd6818_hears(const fd6818_t *c, uint64_t now);
// Signal to noise and distortion of what it hears, in dB; 0 when it hears nothing.
int fd6818_sinad_db(const fd6818_t *c, uint64_t now);
// One sample (8 kHz) of the audio output. `modulation` is the carrier's audio at this moment, 32767 being the
// channel's peak deviation.
int16_t fd6818_af(fd6818_t *c, int16_t modulation, uint64_t now);

// ---- The transmitter ----
// The chip transmits: its state register says so, on a frequency and with a set-up its synthesizer locks with.
bool fd6818_transmits(const fd6818_t *c);
// When its state or frequency last changed, in cycles.
uint64_t fd6818_tuned_at(const fd6818_t *c);
// Whether the synthesizer locks as it is set, once it has settled.
bool fd6818_can_lock(const fd6818_t *c);
// One sample (8 kHz) of what its carrier does, in quarters of a hertz of deviation, from what the modem asks for
// (dev, in the same unit): through its transmit audio stage, with its own sub-audio tone on top if that is on.
int32_t fd6818_tx_mod(fd6818_t *c, int32_t dev);
// Whether its transmit audio stage is muted (register 0x50 bit 15).
bool fd6818_tx_muted(const fd6818_t *c);
// The CTCSS tone the chip itself adds in transmit, in thousandths of a hertz; 0: none, as it should be on this radio.
uint32_t fd6818_tx_own_ctcss_mhz(const fd6818_t *c);

#define FD6818_CHANNEL_HZ 6000u   // assumed: a carrier this close to the tuned frequency is heard, one farther is not
#define FD6818_SENS_DBM   (-119)  // assumed: 12 dB SINAD in the 2 m and 70 cm bands (not measured on the newer RF section)

#endif
