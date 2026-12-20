// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors

#include "fd6818.h"
#include "sine_q.h"

#include <string.h>

#define REG_TONE   0x07
#define REG_STATUS 0x0C
#define REG_1A     0x1A
#define REG_STATE  0x30
#define REG_37     0x37
#define REG_TX_AUDIO 0x50   // bit 15: transmit audio muted; bits 9:0: its limit
#define REG_FREQ_L 0x38
#define REG_FREQ_H 0x39
#define REG_3D     0x3D
#define REG_AF     0x47     // bits 11:8: what the audio output carries; 0 = nothing, 1 = FM
#define REG_AF_LVL 0x48     // bits 3:0: the output's level
#define REG_CSS    0x51     // bit 15: sub-audio on; bit 12: CTCSS
#define REG_CSS_TH 0x52     // bits 11:6: a tone this close is found, in 0.1 Hz
#define REG_NOISE  0x65
#define REG_RSSI   0x67
#define STATE_RX   0xBFF1u
#define STATE_TX   0xC1FEu
#define RSSI_EMPTY 70       // -125 dBm: an empty channel
#define RSSI_WEAK  138      // under this reading the chip uses its weak-signal filter (measured)
#define NOISE_FLOOR 8       // the noise reading on a strong carrier (measured on the one radio it was read on)

void fd6818_init(fd6818_t *c, int variant, uint64_t cycles_per_ms)
{
	memset(c, 0, sizeof *c);
	c->variant = variant;
	c->lock_delay = 2 * cycles_per_ms;   // assumed: the synthesizer settles in 2 ms
	c->sens_dbm = FD6818_SENS_DBM;
	c->lfsr = 0x6818u;
	c->lfsr_rd = 0x0C65u;
}

// ---- The transmitter ----------------------------------------------------------------------------------------
// hardware-dm32.md 8.3 to 8.5. On this radio the SoC's modem makes the FM signal, voice and sub-audio tone, and
// the RF chip puts it on its carrier through its transmit audio stage: register 0x50, bit 15 its mute and bits 9:0
// its limit. RadioFoundry writes 0x3B18 after the switch to transmit and 0xBB18 when the transmission ends, and
// measured that stage limiting near 5.2 kHz of peak deviation with the limit at 0x318.
// The chip's own sub-audio (register 0x51 bit 15) works in transmit too: left on, it puts the chip's tone on the
// carrier on top of the modem's, which is why RadioFoundry turns it off before it transmits.
// Assumed: the limit goes with its field (5.2 kHz x the field / 0x318) and clips; the chip's own tone has 375 Hz
// of deviation at the gain RadioFoundry writes (0x51 bits 6:0 = 0x45) and goes with that gain; neither was
// measured. The settling time is left out here: how long the synthesizer takes from receive to transmit was not
// measured, and RadioFoundry gives the amplifier power well inside the 2 ms this model lets a new frequency settle
// for. fd6818_tuned_at gives the moment, so that whoever keys an amplifier can say how long it waited.
// Not modeled: DCS from the chip, its tone generator (register 0x71), and what the modem sends in DMR.

bool fd6818_transmits(const fd6818_t *c)
{
	return c->reg[REG_STATE] == STATE_TX && fd6818_can_lock(c);
}

uint64_t fd6818_tuned_at(const fd6818_t *c)
{
	return c->state_cycle;
}

bool fd6818_tx_muted(const fd6818_t *c)
{
	return c->reg[REG_TX_AUDIO] & 0x8000;
}

uint32_t fd6818_tx_own_ctcss_mhz(const fd6818_t *c)
{
	uint16_t css = c->reg[REG_CSS];

	if (!(css & 0x8000) || !(css & 0x1000))
		return 0;
	return (uint32_t)(((uint64_t)(c->tone_word & 0x1FFF) * 100000000u) / 2064888u);
}

int32_t fd6818_tx_mod(fd6818_t *c, int32_t dev)
{
	int32_t limit = (int32_t)(c->reg[REG_TX_AUDIO] & 0x3FF) * (5200 * 4) / 0x318;
	uint32_t mhz = fd6818_tx_own_ctcss_mhz(c);

	if (c->reg[REG_TX_AUDIO] & 0x8000)
		dev = 0;
	dev = dev > limit ? limit : dev < -limit ? -limit : dev;
	if (mhz) {
		c->tone_phase += (uint32_t)(((uint64_t)mhz << 32) / 8000000u);
		dev += (int32_t)((int64_t)sine_q15(c->tone_phase) * (c->reg[REG_CSS] & 0x7F) * (375 * 4) / (0x45 * 32767));
	}
	return dev;
}

// ---- The receiver -------------------------------------------------------------------------------------------
// From RadioFoundry's measurements on a radio (hardware-dm32.md 8.4), all on the classic RF section; assumed to
// hold for the newer one too:
//   0x67 bits 8:0   dBm = value / 2 - 160
//   0x65            the noise reading, larger = noisier. With the weak-signal filter the mean is 66-67 with no
//                   signal, 60-61 at 1 dB SINAD, 56-58 at 3 dB, 50-52 at 7 dB, 45-47 at 12 dB, 29-32 at 20 dB.
//                   With the normal filter: 67, 62 and 53 at 6, 12 and 20 dB
//   0x0C bit 7      the weak-signal filter is in use: when 0x67 reads under about 138 (-91 dBm)
//                   and the reading rises by about 12 where the chip changes filters. Single readings scatter
//                   (noise_reading). A strong carrier reads 8: measured on a DM-1801 Pro, the only radio with
//                   such a figure, and taken here for both RF sections
// Not measured, so assumed: SINAD rises 1 dB for each dB of level, from 12 dB at sens_dbm, up to 50 dB; past its
// last measured point the weak filter's reading goes on at the last slope down to that floor of 8, and the
// normal filter's runs from its last point to 12 above the floor at 40 dB (where the filters change when
// sens_dbm is as assumed), then on down to the floor; the newer RF section reads as the classic one does (its
// readings were not measured); the level reading has no scatter; neither reading depends on the gain word in
// 0x13; and no carrier leaks in from another channel.

void fd6818_air(fd6818_t *c, bool on, uint32_t hz, int dbm, uint32_t ctcss_mhz)
{
	c->air_on = on;
	c->air_hz = hz;
	c->air_dbm = dbm;
	c->air_ctcss_mhz = ctcss_mhz;
}

void fd6818_station(fd6818_t *c, unsigned i, uint32_t hz, int dbm)
{
	if (i < FD6818_STATIONS) {
		c->station[i].hz = hz;
		c->station[i].dbm = dbm;
	}
}

static bool in_channel(uint32_t f, uint32_t hz)
{
	return (f > hz ? f - hz : hz - f) <= FD6818_CHANNEL_HZ;
}

int fd6818_heard(const fd6818_t *c, uint64_t now, int *dbm)
{
	uint32_t f = fd6818_frequency_hz(c);
	int best = -1, level = 0;

	if (c->reg[REG_STATE] != STATE_RX || !fd6818_locked(c, now))
		return -1;
	if (c->air_on && in_channel(f, c->air_hz)) {
		best = 0;
		level = c->air_dbm;
	}
	for (unsigned i = 0; i < FD6818_STATIONS; i++) {
		if (c->station[i].hz != 0 && in_channel(f, c->station[i].hz) && (best < 0 || c->station[i].dbm > level)) {
			best = 1 + (int)i;
			level = c->station[i].dbm;
		}
	}
	if (best >= 0 && dbm)
		*dbm = level;
	return best;
}

bool fd6818_hears(const fd6818_t *c, uint64_t now)
{
	return fd6818_heard(c, now, NULL) >= 0;
}

int fd6818_sinad_db(const fd6818_t *c, uint64_t now)
{
	int db, level = 0;

	if (fd6818_heard(c, now, &level) < 0)
		return 0;
	db = 12 + level - c->sens_dbm;
	return db < 0 ? 0 : db > 50 ? 50 : db;
}

static unsigned rssi_raw(const fd6818_t *c, uint64_t now)
{
	int level = 0;
	int v = fd6818_heard(c, now, &level) >= 0 ? 2 * (level + 160) : RSSI_EMPTY;

	return v < RSSI_EMPTY ? RSSI_EMPTY : v > 511 ? 511 : (unsigned)v;
}

// The mean reading in tenths of a count: straight lines through the measured means.
static int noise_mean(const fd6818_t *c, uint64_t now)
{
	static const struct { int db, tenths; } weak[] = { { 0, 665 }, { 1, 605 }, { 3, 570 }, { 7, 510 }, { 12, 460 },
	                                                   { 20, 305 } },
	                                        normal[] = { { 0, 670 }, { 6, 670 }, { 12, 620 }, { 20, 530 },
	                                                     { 40, 10 * (NOISE_FLOOR + 12) } };
	bool is_weak = rssi_raw(c, now) < RSSI_WEAK;
	unsigned n = is_weak ? sizeof weak / sizeof weak[0] : sizeof normal / sizeof normal[0];
	int db = fd6818_sinad_db(c, now), i = 1, v;

	#define PT(k) (is_weak ? weak[k] : normal[k])
	while (i < (int)n - 1 && db > PT(i).db)
		i++;
	if (db > PT(n - 1).db)   // past the last point both filters fall at the weak filter's last slope
		v = PT(n - 1).tenths - (460 - 305) * (db - PT(n - 1).db) / (20 - 12);
	else
		v = PT(i - 1).tenths + (PT(i).tenths - PT(i - 1).tenths) * (db - PT(i - 1).db) / (PT(i).db - PT(i - 1).db);
	#undef PT
	return v < 10 * NOISE_FLOOR ? 10 * NOISE_FLOOR : v;
}

// A number from 0 to n, from the readings' own shift register.
static int draw(fd6818_t *c, unsigned n)
{
	for (unsigned i = 0; i < 12; i++)
		c->lfsr_rd = (c->lfsr_rd >> 1) ^ (-(c->lfsr_rd & 1u) & 0x80200003u);
	return (int)((c->lfsr_rd & 0xFFFu) % (n + 1));
}

// One reading: the mean and the scatter single readings have. Measured: 57-73 with no signal (mean 66-67), and
// with a signal up to about 5 counts under the mean. Here: with no signal a draw of 0..7 and one of 0..6 (60 to
// 73, mean 66.5), with a signal two of 0..5 (5 under the mean to 5 over), and no more scatter than the mean
// stands over the floor. The mean's tenths are kept by rounding up as often as they ask for.
static unsigned noise_reading(fd6818_t *c, uint64_t now)
{
	bool heard = fd6818_hears(c, now);
	int mean = noise_mean(c, now), s1 = heard ? 5 : 7, s2 = heard ? 5 : 6, room = mean / 10 - NOISE_FLOOR;

	if (s1 > room)
		s1 = s2 = room;
	return (unsigned)((mean - 5 * (s1 + s2) + draw(c, 9)) / 10 + draw(c, (unsigned)s1) + draw(c, (unsigned)s2));
}

// The chip finds the carrier's CTCSS tone when its sub-audio is on in CTCSS mode and the tone is within the
// "found" distance of the one it was told (0x07 = Hz x 20.64888, 0x52 bits 11:6 in 0.1 Hz). Assumed: it needs
// 6 dB SINAD or more, and finds at once.
static bool ctcss_found(const fd6818_t *c, uint64_t now)
{
	uint16_t css = c->reg[REG_CSS];

	// only the carrier with sound has a tone
	if (!(css & 0x8000) || !(css & 0x1000) || !c->air_ctcss_mhz || fd6818_heard(c, now, NULL) != 0 ||
	    fd6818_sinad_db(c, now) < 6)
		return false;
	// the tone word back to thousandths of a hertz: word * 1000 / 20.64888
	uint32_t want = (uint32_t)(((uint64_t)(c->tone_word & 0x1FFF) * 100000000u) / 2064888u);
	uint32_t off = want > c->air_ctcss_mhz ? want - c->air_ctcss_mhz : c->air_ctcss_mhz - want;
	return off <= ((c->reg[REG_CSS_TH] >> 6) & 0x3Fu) * 100u;
}

// 4096 * 10^(-n / 20) for n = 0..50 dB. A table, so that every host computes the same samples.
static const int16_t fall_q12[51] = {
	4096, 3651, 3254, 2900, 2584, 2303, 2053, 1830, 1631, 1453, 1295, 1154, 1029, 917, 817, 728, 649, 579, 516, 460,
	410, 365, 325, 290, 258, 230, 205, 183, 163, 145, 130, 115, 103, 92, 82, 73, 65, 58, 52, 46, 41, 37, 33, 29, 26,
	23, 21, 18, 16, 15, 13,
};

// The audio output: nothing unless the chip receives with its output set to FM (0x47 bits 11:8 = 1). On a carrier
// it is the carrier's audio and noise that falls as SINAD rises; on an empty channel it is the hiss of an FM
// receiver. The noise is set so that the standard test tone (1 kHz at 60 % of peak deviation) comes out with the
// SINAD the model states: at 12 dB the noise peaks at 3127, and it falls or rises by 1 dB for each dB of SINAD,
// up to the empty channel's hiss. Assumed, as no level was measured: full deviation gives half of full scale,
// the hiss peaks at a quarter of full scale, and 0x48 bits 3:0 scale the output in sixteenths.
int16_t fd6818_af(fd6818_t *c, int16_t modulation, uint64_t now)
{
	int32_t v = 0;

	c->af_samples++;
	if (c->reg[REG_STATE] != STATE_RX || ((c->reg[REG_AF] >> 8) & 0xF) != 1)
		return 0;
	// 16 steps of a 32-bit shift register with taps 32, 22, 2, 1: one noise sample between -8192 and 8191
	for (unsigned i = 0; i < 16; i++)
		c->lfsr = (c->lfsr >> 1) ^ (-(c->lfsr & 1u) & 0x80200003u);
	int32_t hiss = (int32_t)(c->lfsr & 0x3FFF) - 8192;
	int which = fd6818_heard(c, now, NULL);
	if (which >= 0) {
		int db = fd6818_sinad_db(c, now);
		if (which != 0)
			modulation = 0;    // a carrier without sound
		// 1563 / 4096 = 3127 / 8192: the hiss scaled to the noise of 12 dB SINAD
		int32_t k = db >= 12 ? 1563 * fall_q12[db - 12] / 4096 : 1563 * 4096 / fall_q12[12 - db];
		v = modulation / 2 + hiss * (k > 4096 ? 4096 : k) / 4096;
		c->af_heard++;
	} else {
		v = hiss;
	}
	v = v * (int32_t)((c->reg[REG_AF_LVL] & 0xF) + 1) / 16;
	c->af_loud += v != 0;
	return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

uint32_t fd6818_frequency_hz(const fd6818_t *c)
{
	return (((uint32_t)c->reg[REG_FREQ_H] << 16) | c->reg[REG_FREQ_L]) * 10u;
}

// The synthesizer has two ranges with a gap between them where it never locks (rf-fd6818.md, "Synthesizer lock").
// The edges are those measured on one radio of each RF section (hardware-dm32.md, "Receive past the rated bands"):
// classic 16.0 to 629.75 MHz and from 760.3 MHz (the higher of two measurements), newer 15.5 to 585.0 MHz and from
// 738.25 MHz. No upper end is documented ("locks past 1260 MHz"), so none is modeled. Returns 0 below the range,
// 1 in the lower half, 2 in the gap, 3 in the upper half.
static int synth_range(const fd6818_t *c)
{
	uint32_t f = fd6818_frequency_hz(c) / 10000u;   // in units of 10 kHz
	bool classic = c->variant == FD6818_CLASSIC;

	if (f < (classic ? 1600u : 1550u))
		return 0;
	if (f <= (classic ? 62975u : 58500u))
		return 1;
	return f < (classic ? 76030u : 73825u) ? 2 : 3;
}

// The synthesizer locks while its VCO is enabled (register 0x30 bit 15: receive 0xBFF1 and transmit 0xC1FE, not
// idle), after the settling time, on a frequency inside one of its two ranges. The newer RF section does not lock
// with the classic set-up. Assumed: what tells the set-ups apart for the chip is register 0x37 bit 15, which only
// the newer set-up writes; the description gives the outcome, not the cause. Assumed too: a frequency written
// without a new calibration locks as it would after one.
bool fd6818_can_lock(const fd6818_t *c)
{
	int range = synth_range(c);

	if (!(c->reg[REG_STATE] & 0x8000))
		return false;
	if (c->variant == FD6818_NEWER && !(c->reg[REG_37] & 0x8000))
		return false;
	return range == 1 || range == 3;
}

bool fd6818_locked(const fd6818_t *c, uint64_t now)
{
	return fd6818_can_lock(c) && now - c->state_cycle >= c->lock_delay;
}

static uint16_t read_reg(fd6818_t *c, unsigned a, uint64_t now)
{
	switch (a) {
	case REG_STATUS: {
		// bit 9: locked. In receive: bit 7 the weak-signal filter, bit 10 the CTCSS tone is found
		uint16_t v = (uint16_t)(c->reg[a] & ~0x0680u);
		if (fd6818_locked(c, now))
			v |= 0x0200;
		if (c->reg[REG_STATE] == STATE_RX && rssi_raw(c, now) < RSSI_WEAK)
			v |= 0x0080;
		if (ctcss_found(c, now))
			v |= 0x0400;
		return v;
	}
	case REG_RSSI: return (uint16_t)rssi_raw(c, now);
	case REG_NOISE: return (uint16_t)noise_reading(c, now);
	case REG_3D: return c->variant == FD6818_CLASSIC ? 0x2AAB : 0;
	case REG_1A:
		// After a calibration the low byte reads the half the chip chose, whatever was written.
		if (c->calibrations)
			return (uint16_t)((c->reg[a] & 0xFF00u) | (synth_range(c) <= 1 ? 0x50 : 0x80));
		break;
	}
	return c->reg[a];
}

static void write_reg(fd6818_t *c, unsigned a, uint16_t v, uint64_t now)
{
	c->writes++;
	c->write_count[a]++;
	if (a == 0x00 && (v & 0x8000)) {   // soft reset
		memset(c->reg, 0, sizeof c->reg);
		c->state_cycle = now;
		return;
	}
	if ((a == REG_STATE || a == REG_FREQ_L || a == REG_FREQ_H || a == REG_37) && c->reg[a] != v)
		c->state_cycle = now;
	if (a == REG_STATE && (v & 0x8000) && !(c->reg[a] & 0x8000))
		c->calibrations++;   // a 0 to 1 edge of bit 15 starts a VCO calibration
	if (a == REG_TONE && !(v & 0x2000))
		c->tone_word = v;    // with bit 13 set the write is the second (tail) tone
	c->reg[a] = v;
}

void fd6818_pins(fd6818_t *c, bool cs_low, bool clk, bool data_driven, bool data_level, uint64_t now)
{
	if (cs_low && !c->cs_low) {
		c->edges = 0;
		c->shift = 0;
		c->is_read = false;
	}
	if (!cs_low && c->cs_low && c->edges != 0 && c->edges != 24)
		c->short_frames++;
	if (cs_low && clk && !c->clk && c->edges < 24) {
		// Rising edge: the chip samples. A released line reads high.
		bool bit = data_driven ? data_level : true;
		c->edges++;
		if (!c->is_read)
			c->shift = (c->shift << 1) | bit;
		if (c->edges == 8 && (c->shift & 0x80)) {
			c->is_read = true;
			c->read_value = read_reg(c, c->shift & 0x7F, now);
			c->reads++;
		}
		if (c->edges == 24 && !c->is_read)
			write_reg(c, (c->shift >> 16) & 0x7F, (uint16_t)c->shift, now);
	}
	c->cs_low = cs_low;
	c->clk = clk;
}

bool fd6818_data_out(const fd6818_t *c, bool *level)
{
	// The firmware samples each data bit while the clock is high, after rising edges 9 to 24: bit 15 first.
	// So while edge k (9..24) is the latest one the line carries bit 24 - k; before edge 9 it already carries
	// bit 15.
	if (!c->cs_low || !c->is_read)
		return false;
	unsigned bit = c->edges <= 9 ? 15 : 24 - c->edges;
	*level = (c->read_value >> bit) & 1;
	return true;
}
