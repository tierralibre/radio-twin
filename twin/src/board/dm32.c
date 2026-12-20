// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors

#include "dm32.h"

#include <string.h>

// Pin indexes: 0-31 bank A, 32-63 bank B, 64-95 bank C
#define PIN_FD_CLK        0x07
#define PIN_FD_DATA       0x08
#define PIN_LCD_BACKLIGHT 0x0F
#define PIN_POWER_SWITCH  0x10
#define PIN_POWER_LATCH   0x11   // high = the firmware keeps the radio on
#define PIN_LED_GREEN     0x20
#define PIN_LED_RED       0x21
#define PIN_FLASH_CS      0x12
#define PIN_FD_CS         0x18
#define PIN_FM_SDA        0x19
#define PIN_FM_SCL        0x1A
#define PIN_ENC_B         0x26
#define PIN_ENC_A         0x27
#define ENC_EDGE_MS       2u     // assumed: time between the two contacts of one click, turned by hand
#define PIN_PTT           0x2B
#define PIN_MIC_PATH      0x2E   // high = the microphone to the RF chip's FM input, low = to the codec
#define PIN_SPK_SOURCE    0x2F   // high = the RF chip's audio to the speaker, low = the codec's line out
#define PIN_AUDIO_AMP     0x35   // high = the audio amplifier has power
#define PIN_GPS_POWER     0x2C   // low = the module is powered
#define PIN_KEY_COL1      0x31
#define PIN_LCD_RESET     0x42
#define PIN_KEY_ROW0      0x47
#define KEY_ROWS          5
#define KEY_COLS          4
#define IO_DIPLEX2        0x3C   // system register: bits 9.. hand LCD data lines DB0.. to the GPIO block

bool dm32_pin_out(const dm32_t *b, unsigned pin, bool *level)
{
	unsigned bank = pin >> 5, bit = pin & 31;

	if (!((b->ddr[bank] >> bit) & 1))
		return false;
	*level = (b->dr[bank] >> bit) & 1;
	return true;
}

static bool driven_low(const dm32_t *b, unsigned pin)
{
	bool level;
	return dm32_pin_out(b, pin, &level) && !level;
}

static uint32_t gpio_in(void *ctx, unsigned bank)
{
	dm32_t *b = ctx;
	uint32_t v = 0xFFFFFFFFu;   // assumed: a pin nothing drives reads high
	bool level = false;

	if (bank == 0) {
		if (!b->knob_off)
			v &= ~(1u << PIN_POWER_SWITCH);
		if (fd6818_data_out(&b->rf, &level) && !level)
			v &= ~(1u << PIN_FD_DATA);
		if (rda5807m_sda_low(&b->fm))
			v &= ~(1u << PIN_FM_SDA);
	} else if (bank == 1) {
		uint32_t mux;
		memcpy(&mux, b->soc.sys + IO_DIPLEX2, 4);
		// The PTT key grounds the line that also carries the host's serial data to UART0 (hardware-dm32.md 6.2):
		// the pin is low while the key is down, and during every 0 bit the host sends.
		if (hrc_uart_line_low(&b->soc, 0))
			v &= ~(1u << (PIN_PTT & 31));
		if (b->enc_a_low)
			v &= ~(1u << (PIN_ENC_A & 31));
		if (b->enc_b_low)
			v &= ~(1u << (PIN_ENC_B & 31));
		// A closed key joins its column to its row: the column reads low while that row is driven low, and a
		// row pin is the GPIO block's only while the pin mux gives it that LCD data line.
		for (unsigned row = 0; row < KEY_ROWS; row++) {
			if (!((mux >> (9 + row)) & 1) || !driven_low(b, PIN_KEY_ROW0 + row))
				continue;
			for (unsigned col = 0; col < KEY_COLS; col++) {
				if (b->keys & (1u << (row * KEY_COLS + col)))
					v &= ~(1u << ((PIN_KEY_COL1 + col) & 31));
			}
		}
		// The side keys pull columns 3 and 4 low on their own.
		if (b->keys & (1u << DM32_KEY_SK1))
			v &= ~(1u << ((PIN_KEY_COL1 + 2) & 31));
		if (b->keys & (1u << DM32_KEY_SK2))
			v &= ~(1u << ((PIN_KEY_COL1 + 3) & 31));
	}
	return v;
}

static void gpio_out(void *ctx, unsigned bank, uint32_t dr, uint32_t ddr)
{
	dm32_t *b = ctx;
	bool was_reset = driven_low(b, PIN_LCD_RESET), level = false;

	b->dr[bank] = dr;
	b->ddr[bank] = ddr;
	if (bank == 0) {
		spi_nor_select(&b->nor, driven_low(b, PIN_FLASH_CS));
		bool clk = dm32_pin_out(b, PIN_FD_CLK, &level) && level;
		bool data_driven = dm32_pin_out(b, PIN_FD_DATA, &level);
		fd6818_pins(&b->rf, driven_low(b, PIN_FD_CS), clk, data_driven, level, b->soc.cpu.cycles);
		// The I2C lines idle high: a pin that is not driven is pulled up.
		rda5807m_pins(&b->fm, !driven_low(b, PIN_FM_SCL), !driven_low(b, PIN_FM_SDA), b->soc.cpu.cycles);
	} else if (bank == 2) {
		if (driven_low(b, PIN_LCD_RESET) && !was_reset) {
			st7789_reset(&b->lcd);
			b->lcd_resets++;
		}
	}
}

static uint8_t spi0_xfer(void *ctx, uint8_t out)
{
	dm32_t *b = ctx;
	return spi_nor_xfer(&b->nor, out);
}

static void pflash_select(void *ctx, bool selected)
{
	dm32_t *b = ctx;
	spi_nor_select(&b->pflash, selected);
}

static uint8_t pflash_xfer(void *ctx, uint8_t out)
{
	dm32_t *b = ctx;
	return spi_nor_xfer(&b->pflash, out);
}

static void lcd_write(void *ctx, bool is_data, uint8_t value)
{
	dm32_t *b = ctx;
	st7789_write(&b->lcd, is_data, value);
}

static void uart_tx(void *ctx, unsigned port, uint8_t value)
{
	dm32_t *b = ctx;

	if (port == 0) {
		if (b->uart0_tx)
			b->uart0_tx(b->sink_ctx, value);
	} else {
		b->uart1_tx_bytes++;
	}
}

static uint32_t adc_read(void *ctx, unsigned channel)
{
	dm32_t *b = ctx;
	// Channel 2 is the battery: 832 counts per 10 V (boards/dm32/pins.h).
	return channel == 2 ? b->battery_mv * 832u / 10000u : 0;
}

// ---- Sound ----------------------------------------------------------------------------------------------------
// Assumed: a switch pin the firmware does not drive stands at the codec. With the speaker switch at the RF chip
// the speaker gives that chip's audio output: what it receives, or the hiss of an empty channel.

bool dm32_amp_on(const dm32_t *b)
{
	bool level;

	return b->soc.stage != HRC_STAGE_OFF && dm32_pin_out(b, PIN_AUDIO_AMP, &level) && level;
}

bool dm32_speaker_from_rf(const dm32_t *b)
{
	bool level;

	return dm32_pin_out(b, PIN_SPK_SOURCE, &level) && level;
}

bool dm32_mic_fm_path(const dm32_t *b)
{
	bool level;

	return dm32_pin_out(b, PIN_MIC_PATH, &level) && level;
}

// ---- The transmitter ----------------------------------------------------------------------------------------
// hardware-dm32.md 3.8, 5 and 8.5. A band's power amplifier is on while its select pin is high and its drive, DAC
// channel B, is powered and not 0 ("0 = PA off"); what it sends is the RF chip's carrier. The twin is on the air
// while an amplifier is on and the RF chip is in its transmit state on a frequency it locks on; an amplifier on
// without that is counted as something a radio must not do, with the other such things: the other band's
// amplifier or both, a frequency outside the bands, a receive amplifier's supply left on, the RF chip's own
// sub-audio tone on top of the modem's.
// Assumed: any drive above 0 gives power, at once. Not modeled: the power in watts, the amplifier loop's rise
// and overshoot (RadioFoundry ramps the drive for it), and DMR bursts, which the per-burst code keys.

uint16_t dm32_pa_drive(const dm32_t *b)
{
	// PD_CTRL (register 0) bit 1 powers channel B down; DATA_B is register 3
	return b->soc.stage == HRC_STAGE_OFF || (b->soc.dac_reg[0] & 2) ? 0 : (uint16_t)(b->soc.dac_reg[3] & 0xFFF);
}

bool dm32_lna_on(const dm32_t *b, int band)
{
	bool level;

	return b->soc.stage != HRC_STAGE_OFF && dm32_pin_out(b, band == 1 ? PIN_LNA_VHF : PIN_LNA_UHF, &level) && level;
}

static void tx_sample(dm32_t *b)
{
	bool level;
	bool vhf = dm32_pin_out(b, PIN_PA_VHF, &level) && level, uhf = dm32_pin_out(b, PIN_PA_UHF, &level) && level;
	uint16_t drive = dm32_pa_drive(b);
	bool on = b->soc.stage != HRC_STAGE_OFF && (vhf || uhf) && drive;
	uint64_t now = b->soc.cpu.cycles;
	int16_t out = 0;

	if (on) {
		uint32_t hz = fd6818_frequency_hz(&b->rf);
		bool carrier = fd6818_transmits(&b->rf);
		dm32_keyup_t *k;

		if (!b->tx_on) {
			k = &b->tx_log[b->tx_keyups++ % DM32_TX_LOG];
			k->start = now;
			k->end = 0;
			k->drive = 0;
			// how long the RF chip had, since its last change of state or frequency, before the amplifier came on
			k->settle = now - fd6818_tuned_at(&b->rf);
			if (carrier && (!b->tx_settle_least || k->settle < b->tx_settle_least))
				b->tx_settle_least = k->settle ? k->settle : 1;
		}
		k = &b->tx_log[(b->tx_keyups - 1) % DM32_TX_LOG];
		k->hz = hz;
		k->band = (uint8_t)((vhf ? 1 : 0) | (uhf ? 2 : 0));
		if (drive > k->drive)
			k->drive = drive;
		b->tx_hz = hz;
		b->tx_drive = drive;
		b->tx_band = k->band;
		b->tx_samples++;
		b->tx_carrier = carrier;
		b->tx_no_carrier += !carrier;
		b->tx_wrong_band += (vhf && uhf) || (hz >= 300000000u ? vhf : uhf);
		b->tx_out_of_band += !((hz >= 136000000u && hz <= 174000000u) || (hz >= 400000000u && hz <= 480000000u));
		b->tx_lna_on += dm32_lna_on(b, 1) || dm32_lna_on(b, 2);
		b->tx_rf_tone += carrier && fd6818_tx_own_ctcss_mhz(&b->rf);
		if (carrier) {
			// The microphone reaches the codec's ADC by either path of its switch, unless the cable in the jack
			// cuts it; the modem makes the FM signal of it, and the RF chip puts that on the carrier.
			int16_t mic = 0;
			int32_t dev;
			if (b->mic_source && !(b->cable_in && !b->mic_through_cable))
				b->mic_source(b->mic_ctx, &mic, 1);
			dev = fd6818_tx_mod(&b->rf, hrc_fm_tx_sample(&b->soc, mic));
			out = (int16_t)(dev > 32767 ? 32767 : dev < -32768 ? -32768 : dev);
			if (dev > b->tx_dev_peak || -dev > b->tx_dev_peak)
				b->tx_dev_peak = dev < 0 ? -dev : dev;
		}
	} else {
		if (b->tx_on)
			b->tx_log[(b->tx_keyups - 1) % DM32_TX_LOG].end = now;
		b->tx_carrier = false;
	}
	b->tx_on = on;
	if (b->tx_sink)
		b->tx_sink(b->tx_ctx, out);
}

static void audio_out(void *ctx, int16_t line_out)
{
	dm32_t *b = ctx;

	tx_sample(b);
	bool amp = dm32_amp_on(b);
	// The carrier's audio is asked for at every sample, so that it keeps its place in time.
	int16_t mod = b->air_source ? b->air_source(b->air_ctx) : 0;
	int16_t af = b->soc.stage != HRC_STAGE_OFF ? fd6818_af(&b->rf, mod, b->soc.cpu.cycles) : 0;
	int32_t in = dm32_speaker_from_rf(b) ? af : line_out;
	int16_t spk = amp ? (int16_t)(in * (int32_t)b->volume / 100) : 0;

	b->spk_samples++;
	b->amp_on_samples += amp;
	if (spk) {
		b->spk_loud++;
		if ((spk < 0 ? -spk : spk) > b->spk_peak)
			b->spk_peak = spk < 0 ? -spk : spk;
	}
	if (b->audio_sink)
		b->audio_sink(b->audio_ctx, line_out, spk);
}

static void mic_in(void *ctx, int16_t *buf, unsigned n)
{
	dm32_t *b = ctx;

	if (b->mic_source)
		b->mic_source(b->mic_ctx, buf, n);
	if (b->cable_in && !b->mic_through_cable) {
		b->mic_cut_blocks++;
		memset(buf, 0, n * sizeof *buf);
	}
	// Both paths of the switch end at the codec's ADC (dm32.h); where it stood is counted.
	if (dm32_mic_fm_path(b))
		b->mic_fm_blocks++;
	else
		b->mic_dmr_blocks++;
}

bool dm32_init(dm32_t *b, int rf_variant)
{
	hrc_board_t board = {
		.ctx = b, .gpio_in = gpio_in, .gpio_out = gpio_out, .spi0_xfer = spi0_xfer, .lcd_write = lcd_write,
		.uart_tx = uart_tx, .adc_read = adc_read, .pflash_select = pflash_select, .pflash_xfer = pflash_xfer,
		.loader = dm32_loader, .audio_out = audio_out, .mic_in = mic_in,
	};

	memset(b, 0, sizeof *b);
	b->battery_mv = 7800;
	b->volume = 100;
	if (!spi_nor_init(&b->nor, DM32_DATA_FLASH))
		return false;
	b->nor.protect_below = DM32_FACTORY_END;
	st7789_reset(&b->lcd);
	fd6818_init(&b->rf, rf_variant, HRC_CPU_HZ / 1000u);
	gps_nmea_init(&b->gps);
	rda5807m_init(&b->fm, HRC_CPU_HZ / 1000u);
	b->fm.fitted = true;
	if (!hrc_init(&b->soc, &board))
		return false;
	// The program flash chip: a GigaDevice 1 MB part on the radio that was read (hardware-dm32.md 2). A write
	// below the application is counted: that is the radio's own loader, which nothing may change.
	spi_nor_attach(&b->pflash, b->soc.flash, HRC_FLASH_SIZE);
	b->pflash.jedec[0] = 0xC8;
	b->pflash.jedec[1] = 0x40;
	b->pflash.jedec[2] = 0x14;
	b->pflash.protect_below = DM32_LOADER_SIZE;
	return true;
}

void dm32_power_on(dm32_t *b)
{
	// The chips lose what they held in registers; what the world is like (the air, the fitted parts) and the
	// counts of what happened so far stay.
	fd6818_t rf = b->rf;
	rda5807m_t fm = b->fm;

	fd6818_init(&b->rf, rf.variant, HRC_CPU_HZ / 1000u);
	fd6818_air(&b->rf, rf.air_on, rf.air_hz, rf.air_dbm, rf.air_ctcss_mhz);
	memcpy(b->rf.station, rf.station, sizeof b->rf.station);
	b->rf.sens_dbm = rf.sens_dbm;
	b->rf.lfsr = rf.lfsr;
	b->rf.lfsr_rd = rf.lfsr_rd;
	b->rf.tone_phase = rf.tone_phase;
	b->rf.af_samples = rf.af_samples;
	b->rf.af_loud = rf.af_loud;
	b->rf.af_heard = rf.af_heard;
	b->rf.writes = rf.writes;
	b->rf.reads = rf.reads;
	b->rf.short_frames = rf.short_frames;
	b->rf.calibrations = rf.calibrations;
	memcpy(b->rf.write_count, rf.write_count, sizeof rf.write_count);

	rda5807m_init(&b->fm, HRC_CPU_HZ / 1000u);
	b->fm.fitted = fm.fitted;
	memcpy(b->fm.station, fm.station, sizeof fm.station);
	b->fm.stations = fm.stations;
	b->fm.starts = fm.starts;
	b->fm.reads = fm.reads;
	b->fm.writes = fm.writes;
	b->fm.naks = fm.naks;
	b->fm.tunes = fm.tunes;
	b->fm.seeks = fm.seeks;

	b->gps.powered = false;
	spi_nor_select(&b->nor, false);
	b->nor.wel = false;
	b->pflash.wel = false;
	st7789_reset(&b->lcd);
	b->enc_pending = 0;
	b->enc_mid = false;
	hrc_reset(&b->soc, HRC_RESET_POWER_ON);
}

void dm32_free(dm32_t *b)
{
	hrc_free(&b->soc);
	spi_nor_free(&b->nor);
}

void dm32_tick(dm32_t *b)
{
	char text[256];
	bool level;

	// Power (hardware-dm32.md 6): the knob feeds the radio, and so does the latch while the firmware holds it
	// high. With neither, or without a battery, the radio is off.
	bool fed = !b->battery_out && (!b->knob_off || (dm32_pin_out(b, PIN_POWER_LATCH, &level) && level));
	if (b->soc.stage == HRC_STAGE_OFF) {
		if (fed)
			dm32_power_on(b);
	} else if (!fed) {
		hrc_power_off(&b->soc);
	}

	if (b->soc.stage == HRC_STAGE_OFF && b->tx_on) {      // power went: so did the amplifier
		b->tx_log[(b->tx_keyups - 1) % DM32_TX_LOG].end = b->soc.cpu.cycles;
		b->tx_on = b->tx_carrier = false;
	}

	// The LEDs, active high (hardware-dm32.md 6.4). Looked at once a millisecond: a shorter flash is not seen.
	uint8_t lit = 0;
	if (b->soc.stage != HRC_STAGE_OFF) {
		lit |= dm32_pin_out(b, PIN_LED_RED, &level) && level ? 1 : 0;
		lit |= dm32_pin_out(b, PIN_LED_GREEN, &level) && level ? 2 : 0;
	}
	if (lit != b->led_lit) {
		b->led_log[b->led_changes % DM32_LED_LOG].cycle = b->soc.cpu.cycles;
		b->led_log[b->led_changes % DM32_LED_LOG].lit = lit;
		b->led_changes++;
		b->led_lit = lit;
	}

	size_t n = gps_nmea_poll(&b->gps, driven_low(b, PIN_GPS_POWER), b->soc.cpu.cycles, HRC_CPU_HZ, text, sizeof text);

	if (n)
		hrc_uart_rx(&b->soc, 1, (const uint8_t *)text, n);

	// One click of the knob is two contact changes: B first one way round, A first the other way.
	if ((b->enc_pending || b->enc_mid) && b->soc.cpu.cycles >= b->enc_next) {
		if (!b->enc_mid) {
			b->enc_dir = b->enc_pending > 0 ? 1 : -1;
			b->enc_pending -= b->enc_dir;
		}
		// The firmware counts on each change of B: +1 when A differs from B afterwards, -1 when they are equal.
		if ((b->enc_dir > 0) != b->enc_mid)
			b->enc_b_low = !b->enc_b_low;
		else
			b->enc_a_low = !b->enc_a_low;
		b->enc_mid = !b->enc_mid;
		b->enc_next = b->soc.cpu.cycles + (uint64_t)ENC_EDGE_MS * (HRC_CPU_HZ / 1000u);
		hrc_gpio_changed(&b->soc);
	}
}

void dm32_turn(dm32_t *b, int steps)
{
	b->enc_pending += steps;
}

void dm32_key(dm32_t *b, int key, bool pressed)
{
	if (key < 0 || key >= DM32_KEY_COUNT)
		return;
	if (pressed)
		b->keys |= 1u << key;
	else
		b->keys &= ~(1u << key);
	if (key == DM32_KEY_PTT)
		hrc_uart_line_hold(&b->soc, 0, pressed);   // UART0 then reads a break, and no byte from the host
	hrc_gpio_changed(&b->soc);
}

int dm32_key_by_name(const char *name)
{
	static const struct { const char *name; int key; } names[] = {
		{ "green", DM32_KEY_GREEN }, { "red", DM32_KEY_RED }, { "up", DM32_KEY_UP }, { "down", DM32_KEY_DOWN },
		{ "left", DM32_KEY_LEFT }, { "right", DM32_KEY_RIGHT }, { "0", DM32_KEY_0 }, { "1", DM32_KEY_1 },
		{ "2", DM32_KEY_2 }, { "3", DM32_KEY_3 }, { "4", DM32_KEY_4 }, { "5", DM32_KEY_5 }, { "6", DM32_KEY_6 },
		{ "7", DM32_KEY_7 }, { "8", DM32_KEY_8 }, { "9", DM32_KEY_9 }, { "*", DM32_KEY_STAR },
		{ "star", DM32_KEY_STAR }, { "#", DM32_KEY_HASH }, { "hash", DM32_KEY_HASH }, { "sk1", DM32_KEY_SK1 },
		{ "sk2", DM32_KEY_SK2 }, { "ptt", DM32_KEY_PTT },
	};

	for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
		if (!strcmp(name, names[i].name))
			return names[i].key;
	}
	return -1;
}

bool dm32_backlight(const dm32_t *b)
{
	bool level;
	return dm32_pin_out(b, PIN_LCD_BACKLIGHT, &level) && level;
}

void dm32_screen(const dm32_t *b, uint8_t *rgb)
{
	// The glass sits upside down in the housing (the firmware turns the picture with MADCTL 0xC0), and it is a
	// panel that shows true colors with inversion on (the firmware sends command 0x21).
	st7789_render(&b->lcd, rgb, true, true);
}
