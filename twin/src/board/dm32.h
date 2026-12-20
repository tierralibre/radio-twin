// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// The DM-32UV board: which chip hangs on which pin of the HR_C7000, and the parts a person touches (keys, the
// power knob, PTT, the screen). Pin numbers are those of RadioFoundry's boards/dm32/pins.h.

#ifndef TWIN_DM32_H
#define TWIN_DM32_H

#include "fd6818.h"
#include "gps_nmea.h"
#include "hrc7000.h"
#include "rda5807m.h"
#include "spi_nor.h"
#include "st7789.h"

#define DM32_APP_BASE     0x0300C000u   // where the application starts
#define DM32_LED_LOG 64
#define DM32_TX_LOG 32
#define PIN_LNA_VHF 0x22
#define PIN_PA_UHF  0x23
#define PIN_LNA_UHF 0x24
#define PIN_PA_VHF  0x37

// One time on the air: from the first sample an amplifier gave power to the first it did not.
typedef struct {
	uint64_t start, end;      // in cycles; end is 0 while it lasts
	uint64_t settle;          // cycles from the RF chip's last change of state or frequency to the start
	uint32_t hz;
	uint16_t drive;           // the highest drive in it
	uint8_t band;
} dm32_keyup_t;
#define DM32_LOADER_SIZE  0x0000C000u   // the radio's own loader: the first 48 KB of program flash
#define DM32_DATA_FLASH   0x01000000u
#define DM32_FACTORY_END  0x00700000u   // firmware writes the data flash only from here up

enum {
	DM32_KEY_GREEN, DM32_KEY_3, DM32_KEY_2, DM32_KEY_1,
	DM32_KEY_LEFT, DM32_KEY_6, DM32_KEY_5, DM32_KEY_4,
	DM32_KEY_RIGHT, DM32_KEY_9, DM32_KEY_8, DM32_KEY_7,
	DM32_KEY_RED, DM32_KEY_HASH, DM32_KEY_0, DM32_KEY_STAR,
	DM32_KEY_UP, DM32_KEY_DOWN,
	DM32_KEY_SK1 = 20, DM32_KEY_SK2, DM32_KEY_PTT, DM32_KEY_COUNT,
};

// The radio's own loader (dm32_loader.c).
typedef struct {
	uint8_t state;
	uint64_t until;             // when the wait in progress is over
	uint8_t buf[2 + 1024 + 2];
	unsigned len;
	uint8_t reply[2];
	unsigned reply_len;         // sent when `until` is reached
	unsigned next_block;        // 1 KB blocks taken in this session
	uint64_t starts, update_sessions, erases, blocks, naks, ignored, finished;
} dm32_loader_t;

typedef struct dm32 {
	hrc7000_t soc;
	spi_nor_t nor;
	spi_nor_t pflash;         // the program flash chip, over the memory the CPU executes from
	dm32_loader_t loader;
	st7789_t lcd;
	fd6818_t rf;
	gps_nmea_t gps;
	rda5807m_t fm;

	uint32_t dr[3], ddr[3];
	uint32_t keys;            // one bit per DM32_KEY_*
	// The two LEDs as a person sees them: bit 0 red, bit 1 green; both lit look yellow. The newest changes are
	// kept, so that a blink pattern can be read back.
	uint8_t led_lit;
	uint64_t led_changes;
	struct { uint64_t cycle; uint8_t lit; } led_log[DM32_LED_LOG];
	bool knob_off;            // the power knob turned off
	bool battery_out;         // the battery taken off
	uint32_t battery_mv;
	bool enc_a_low, enc_b_low;   // the channel knob's two contacts
	int enc_pending;             // steps still to turn, signed
	bool enc_mid;                // between the two contact changes of a step
	int enc_dir;                 // direction of the step in progress
	uint64_t enc_next;
	unsigned lcd_resets;

	void *sink_ctx;
	void (*uart0_tx)(void *ctx, uint8_t value);   // bytes leaving the programming jack

	// Sound (hardware-dm32.md 9). The speaker hangs on an amplifier behind a switch that takes either the
	// codec's line out or the RF chip's audio output; the volume knob works on the amplifier and the firmware
	// never reads it. The microphone goes into the codec's ADC by one of two paths, the FM one or the DMR one,
	// chosen by another switch. RadioFoundry's notes say what the paths are for, not how they differ, so the
	// model gives the codec the same sound on both: its driver silences the FM microphone with the codec's mute,
	// and its board file holds the microphone's deviation with the modem's limiter, so the FM path ends there too.
	unsigned volume;          // the knob, 0 to 100 percent of full, as a plain factor
	uint64_t spk_samples, spk_loud;   // samples made; samples the speaker was not silent in
	int32_t spk_peak;
	uint64_t amp_on_samples;  // samples the amplifier was powered in
	// Every sample (8 kHz): the codec's line out and what the speaker gives
	void (*audio_sink)(void *ctx, int16_t line_out, int16_t speaker);
	void *audio_ctx;
	// The sound at the microphone: the newest n samples, the oldest first. NULL: silence.
	void (*mic_source)(void *ctx, int16_t *buf, unsigned n);
	void *mic_ctx;
	uint64_t mic_dmr_blocks, mic_fm_blocks;   // 10 ms blocks by where the microphone switch stood
	// The transmitter (hardware-dm32.md 8.5), looked at with every sound sample: 8000 times a second.
	bool tx_on;               // a power amplifier gives power now
	bool tx_carrier;          // and the RF chip gives it a carrier to send: the radio is on the air
	uint32_t tx_hz;           // where the RF chip stood at the last such sample
	uint16_t tx_drive;        // the drive at the last such sample (DAC channel B, 0 to 4095)
	uint8_t tx_band;          // 1 the VHF amplifier, 2 the UHF one, 3 both
	uint64_t tx_keyups, tx_samples;
	uint64_t tx_settle_least; // the shortest such time over all key-ups with a carrier, in cycles; 0: none yet
	dm32_keyup_t tx_log[DM32_TX_LOG];
	// What a radio must not do, in samples of 125 us:
	uint64_t tx_no_carrier;   // an amplifier driven while the RF chip does not transmit or cannot lock
	uint64_t tx_wrong_band;   // the other band's amplifier, or both
	uint64_t tx_out_of_band;  // outside 136 to 174 MHz and 400 to 480 MHz
	uint64_t tx_lna_on;       // a receive amplifier's supply on while a power amplifier is driven
	uint64_t tx_rf_tone;      // the RF chip's own sub-audio left on, so that it adds its tone to the modem's
	int32_t tx_dev_peak;      // the highest deviation sent so far, in quarters of a hertz
	// Every sample: what the carrier does, in quarters of a hertz of deviation (FM); 0 off the air and in DMR
	void (*tx_sink)(void *ctx, int16_t sample);
	void *tx_ctx;
	// What modulates the carrier on the air (fd6818_air): one sample for each call, 8 kHz, 32767 being the
	// channel's peak deviation. NULL: an unmodulated carrier.
	int16_t (*air_source)(void *ctx);
	void *air_ctx;
	// The programming cable sits in the speaker/microphone jack, and there it cuts the radio's own microphone
	// (RadioFoundry's tests/hil/test_radio_features.py, on test_mic_level). mic_through_cable undoes that: not
	// so on a radio, but it lets a test put sound at the microphone and read the result over the cable.
	bool cable_in, mic_through_cable;
	uint64_t mic_cut_blocks;
	uint64_t uart1_tx_bytes;
} dm32_t;

bool dm32_init(dm32_t *b, int rf_variant);
// The drive the power amplifiers get: DAC channel B, 0 while that channel is powered down.
uint16_t dm32_pa_drive(const dm32_t *b);
// Whether the receive amplifier of a band has its supply (1 VHF, 2 UHF).
bool dm32_lna_on(const dm32_t *b, int band);
void dm32_free(dm32_t *b);
// Power arrives: every chip starts as it does on a radio that had none. dm32_tick calls it when the knob is
// turned on; call it once at the start for a radio that is switched on from the beginning.
void dm32_power_on(dm32_t *b);
// The radio's own loader as the SoC model calls it (hrc_board_t.loader).
bool dm32_loader(void *ctx, bool begin, uint32_t *entry);
// Lets the parts with their own sense of time act (the GPS module). Call at least every few milliseconds.
void dm32_tick(dm32_t *b);
void dm32_key(dm32_t *b, int key, bool pressed);
// Turns the channel knob by `steps` clicks (the sign is the direction the firmware counts, hardware-dm32.md 6.3).
void dm32_turn(dm32_t *b, int steps);
// Key index for a name ("green", "red", "up", "down", "left", "right", "0".."9", "*", "#", "sk1", "sk2",
// "ptt"), or -1.
int dm32_key_by_name(const char *name);
bool dm32_backlight(const dm32_t *b);
bool dm32_amp_on(const dm32_t *b);            // the audio amplifier has power
bool dm32_speaker_from_rf(const dm32_t *b);   // the speaker switch stands at the RF chip's audio output
bool dm32_mic_fm_path(const dm32_t *b);       // the microphone switch stands at the FM path (else the DMR path)
bool dm32_pin_out(const dm32_t *b, unsigned pin, bool *level);   // false when the pin is not an output
// The screen as a viewer sees it: 240 x 320, 8-bit RGB.
void dm32_screen(const dm32_t *b, uint8_t *rgb);

#endif
