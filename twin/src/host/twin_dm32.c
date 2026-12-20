// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// twin-dm32: runs an unmodified DM-32UV application image on the model of the radio.
//
//   twin-dm32 --fw IMAGE.bin [options]
//   twin-dm32 --progmem FLASH.bin --boot rom [options]
//
//   --fw FILE            application image, as flashed at 0x0300C000 (required unless --progmem is given)
//   --progmem FILE       the whole 1 MB program flash: the radio's loader, the application, the codec slot
//                        (tools/make_progmem.py builds one; a backup of a radio is one). With --fw too, the
//                        image replaces the application in it. Never written back.
//   --progmem-out FILE   write the program flash to FILE at the end
//   --boot app|rom       app (default): a reset goes straight to the application, in the state the radio's
//                        loader hands over. rom: as on the radio: the chip's boot ROM and its serial window,
//                        then the radio's loader (update mode when PTT and SK1 are held), then the application
//   --knob off           the radio starts switched off; switch it on with --at MS:knob=on
//   --rom-greet-ms N     power-on to the boot ROM's greeting (default 600; measured 600 to 2700)
//   --rom-window-ms N    how long the boot ROM waits for the answer to its greeting (default 48, as measured)
//   --loader-ms N        how long the radio's loader takes to start the application (default 50, assumed)
//   --flash FILE         data flash contents (16 MB or less; the rest stays erased). Never written back.
//   --flash-out FILE     write the data flash to FILE at the end
//   --rf classic|newer   which RF section the radio has (default newer: radios shipped with firmware 050)
//   --fm none|MHZ[,MHZ...]   the broadcast receiver chip: absent, or fitted and hearing these stations
//                        (default: fitted, an empty band)
//   --rtc unset|DAYS,HH:MM:SS   the chip's real-time clock, which keeps time on its coin cell: never set (the
//                        default: stopped at day 0, its time not marked valid), or set earlier and running, at
//                        that day count and time of day. Which calendar day a count means is the firmware's choice
//   --efuse HEX          the eight bytes the chip's eFuse gives (16 hex digits; default all 00: what a radio's
//                        eFuse holds is not known)
//   --gps none|nofix|LAT,LON  the GPS module: absent, fitted without a fix (default), or with a fix at that
//                        position in degrees (north and east positive)
//   --run-ms N           virtual milliseconds to run (default 3000; 0 = until the serial client disconnects)
//   --shot FILE.png      screenshot at the end
//   --at MS:ACTION       do ACTION at virtual time MS; may be repeated. ACTION is one of
//                          shot=FILE.png      screenshot
//                          uart=HEX           bytes into the programming jack (UART0)
//                          uartbaud=N         the bit rate the computer sends at from now on; 0 (the default) =
//                                             whatever rate the radio's UART is set to. Another rate reaches the
//                                             radio as flagged characters, and as pulses on the PTT pin
//                          press=KEY          key down (green red up down left right 0-9 star hash sk1 sk2 ptt)
//                          release=KEY        key up
//                          tap=KEY            key down for 150 ms
//                          knob=off|on        the power knob (off: the radio loses power once the firmware
//                                             lets go of the power latch)
//                          battery=out|in     the battery (out: no power at once)
//                          progmem-out=FILE   write the program flash as it is now
//                          flash-out=FILE     write the data flash as it is now
//                          turn=N             the channel knob, N clicks (negative: the other way)
//                          volume=N           the volume knob, 0 to 100 percent (default 100). The firmware
//                                             cannot read it: it works on the amplifier
//                          mic=off|tone:HZ:PEAK|FILE.wav   the sound at the microphone from now on: silence, a
//                                             tone (PEAK up to 32767), or a WAV file (8 kHz, 16 bits, one
//                                             channel) played once
//                          air=off|HZ,DBM[,SOUND][,ctcss:HZ]   a carrier at the antenna from now on: its frequency
//                                             and level, the sound that modulates it (as for mic; 32767 is the
//                                             channel's peak deviation; none: an unmodulated carrier) and its
//                                             sub-audio tone. The receiver hears it within 6 kHz of its frequency
//                          stations=off|HZ:DBM[,HZ:DBM ...]   more carriers at the antenna from now on, up to 16,
//                                             without sound or tone, in place of the ones before. Of the carriers
//                                             within 6 kHz of its frequency the receiver hears the strongest
//                          miccut=on|off      on (the default): as on a radio, the programming cable in the
//                                             jack cuts the microphone, so with --uart-tcp or --uart-pty the
//                                             codec hears nothing. off: it hears the microphone all the same
//                          audio-out=FILE.wav     record what the speaker gives from now on (empty: stop)
//                          lineout-out=FILE.wav   the same for the codec's line out, before the amplifier
//                          air-out=FILE.wav       the same for what the twin sends in FM: one sample is what its
//                                             carrier does then, in quarters of a hertz of deviation (10000 is
//                                             2.5 kHz); silence while it is off the air
//   --audio-out FILE.wav     what the speaker gives, from the start: 8 kHz, 16 bits, one sample for every
//                        125 us of virtual time, silence included. The file is made whole twice a second and
//                        at every report, so it can be read while the twin runs
//   --lineout-out FILE.wav   the same for the codec's line out (before the speaker switch and the amplifier)
//   --air-out FILE.wav   what the twin sends in FM, from the start: one sample is what its carrier does then, in
//                        quarters of a hertz of deviation (10000 is 2.5 kHz); silence while it is off the air
//   --mic SPEC           the sound at the microphone from the start (see the mic action)
//   --air SPEC           a carrier at the antenna from the start (see the air action)
//   --stations SPEC      more carriers at the antenna from the start (see the stations action)
//   --volume N           the volume knob, 0 to 100 (default 100)
//   --uart-tcp PORT      serve UART0 on 127.0.0.1:PORT (a raw byte stream), paced to real time
//   --uart-pty LINK      serve UART0 as a serial device: LINK becomes a symbolic link to a pseudo-terminal that
//                        any program opens like the programming cable's port. Paced to real time
//   --control-tcp PORT   take commands on 127.0.0.1:PORT while running, one per line: any ACTION of --at
//                        (done at once), "report" (the summary as JSON) or "quit". Each answer ends with a
//                        line holding one dot; an action answers "ok" or "error"
//   --uart-log FILE      every byte the radio sends on UART0
//   --report FILE.json   machine-readable summary of the run
//   --trace-mmio FILE    every register access: time in cycles, pc, R or W and the size, address, value
//   --stop-on-reset      stop when the watchdog resets the chip
//   --insn-cycles N      CPU clock cycles charged per instruction (default 2)
//   --rotl-mod32         "rotl" by more than 31 rotates modulo 32 (see ck_cpu.h)
//   --quiet              no summary on standard output
//
// Exit status: 0 = ran to the end; 1 = stopped early (CPU exception, a reset with --stop-on-reset);
// 2 = bad arguments or files.

#include "dm32.h"
#include "sine_q.h"
#include "png.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef TWIN_NO_SOCKETS
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#endif

typedef struct {
	uint64_t at;      // cycle
	unsigned order;
	char action[300];
} event_t;

typedef struct {
	uint8_t *data;
	size_t len, cap, sent;
	uint64_t first_cycle, last_cycle;
	FILE *log;
	hrc7000_t *soc;
} tx_sink_t;

static void sink_put(void *ctx, uint8_t value)
{
	tx_sink_t *t = ctx;

	if (t->len == t->cap) {
		size_t cap = t->cap ? t->cap * 2 : 4096;
		uint8_t *p = realloc(t->data, cap);
		if (!p)
			return;
		t->data = p;
		t->cap = cap;
	}
	if (!t->len)
		t->first_cycle = t->soc->cpu.cycles;
	t->last_cycle = t->soc->cpu.cycles;
	t->data[t->len++] = value;
	if (t->log)
		fputc(value, t->log);
}

static uint8_t *read_file(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "twin-dm32: %s: %s\n", path, strerror(errno));
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t *buf = malloc(n > 0 ? (size_t)n : 1);
	if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
		fprintf(stderr, "twin-dm32: %s: cannot read\n", path);
		fclose(f);
		free(buf);
		return NULL;
	}
	fclose(f);
	*len = (size_t)n;
	return buf;
}

static bool screenshot(const dm32_t *b, const char *path)
{
	static uint8_t rgb[ST7789_W * ST7789_H * 3];

	dm32_screen(b, rgb);
	if (!png_write_rgb(path, ST7789_W, ST7789_H, rgb)) {
		fprintf(stderr, "twin-dm32: cannot write %s\n", path);
		return false;
	}
	return true;
}

static bool write_file(const char *path, const uint8_t *data, size_t len)
{
	FILE *f = fopen(path, "wb");
	bool ok = f && fwrite(data, 1, len, f) == len;

	if (f)
		ok = fclose(f) == 0 && ok;
	if (!ok)
		fprintf(stderr, "twin-dm32: cannot write %s\n", path);
	return ok;
}

static int by_time(const void *a, const void *b)
{
	const event_t *x = a, *y = b;
	if (x->at != y->at)
		return x->at < y->at ? -1 : 1;
	return x->order < y->order ? -1 : x->order > y->order;
}

static event_t *events;
static unsigned n_events, cap_events;

static bool add_event(uint64_t at, const char *action)
{
	if (n_events == cap_events) {
		cap_events = cap_events ? cap_events * 2 : 32;
		events = realloc(events, cap_events * sizeof *events);
		if (!events)
			return false;
	}
	events[n_events].at = at;
	events[n_events].order = n_events;
	snprintf(events[n_events].action, sizeof events[n_events].action, "%s", action);
	n_events++;
	return true;
}

// ---- Sound ----------------------------------------------------------------------------------------------------
// What the speaker gives and what the codec's line out carries go to WAV files: 8 kHz, 16 bits, one channel,
// one sample for every 125 us of virtual time from the moment the file was opened. The sound at the microphone
// is silence, a tone, or a WAV file of the same kind played once.

typedef struct {
	FILE *f;
	uint32_t samples;
	uint64_t first;        // the twin's sample count when the file was opened
} wav_t;

static wav_t wav_speaker, wav_line, wav_air;

static void wav_header(wav_t *w)
{
	uint8_t h[44] = "RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x01\0\x40\x1F\0\0\x80\x3E\0\0\x02\0\x10\0data";
	uint32_t bytes = w->samples * 2, riff = bytes + 36;

	for (unsigned i = 0; i < 4; i++) {
		h[4 + i] = (uint8_t)(riff >> (8 * i));
		h[40 + i] = (uint8_t)(bytes >> (8 * i));
	}
	fseek(w->f, 0, SEEK_SET);
	fwrite(h, 1, sizeof h, w->f);
	fseek(w->f, 0, SEEK_END);
}

// Makes the file whole as far as it has come, so that it can be read while the twin runs on.
static void wav_sync(wav_t *w)
{
	if (w->f) {
		wav_header(w);
		fflush(w->f);
	}
}

static void wav_close(wav_t *w)
{
	if (w->f) {
		wav_header(w);
		fclose(w->f);
		w->f = NULL;
	}
}

static bool wav_open(wav_t *w, const char *path, uint64_t first)
{
	wav_close(w);
	if (!*path)
		return true;
	if (!(w->f = fopen(path, "wb"))) {
		fprintf(stderr, "twin-dm32: %s: %s\n", path, strerror(errno));
		return false;
	}
	w->samples = 0;
	w->first = first;
	wav_header(w);
	return true;
}

static void wav_put(wav_t *w, int16_t v)
{
	if (w->f) {
		fputc(v & 0xFF, w->f);
		fputc((v >> 8) & 0xFF, w->f);
		if (!(++w->samples % 4000))
			wav_sync(w);
	}
}

static void audio_sink(void *ctx, int16_t line_out, int16_t speaker)
{
	(void)ctx;
	wav_put(&wav_speaker, speaker);
	wav_put(&wav_line, line_out);
}

// What the twin sends: its carrier's deviation in quarters of a hertz, silence while it is off the air.
static void tx_sink(void *ctx, int16_t sample)
{
	(void)ctx;
	wav_put(&wav_air, sample);
}

// A sound from the world: silence, a tone, or a WAV file (8 kHz, 16 bits, one channel) played once. It is placed in
// the twin's time by the sample count at which it began.
enum { SND_SILENCE, SND_TONE, SND_FILE };

typedef struct {
	int kind;
	uint64_t first;        // the twin's sample count when this sound began
	uint32_t step;         // tone: phase per sample, the full circle being 2^32
	int32_t amp;           // tone: peak
	int16_t *pcm;          // file
	size_t len;
	char name[96];
} sound_t;

static sound_t mic, air;
static const dm32_t *the_board;

// The sound's sample at the twin's sample count `at`.
static int16_t sound_at(const sound_t *s, uint64_t at)
{
	int64_t k = (int64_t)at - (int64_t)s->first;

	if (k < 0)
		return 0;
	if (s->kind == SND_TONE)
		return (int16_t)(sine_q15((uint32_t)((uint64_t)s->step * (uint64_t)k)) * s->amp / 32767);
	if (s->kind == SND_FILE && (uint64_t)k < s->len)
		return s->pcm[k];
	return 0;
}

static void sound_clear(sound_t *s, uint64_t first)
{
	free(s->pcm);
	memset(s, 0, sizeof *s);
	s->first = first;
	snprintf(s->name, sizeof s->name, "silence");
}

// off | tone:HZ:PEAK | FILE.wav
static bool sound_set(sound_t *s, const char *spec, uint64_t first)
{
	unsigned hz, peak;

	sound_clear(s, first);
	if (!strcmp(spec, "off") || !*spec)
		return true;
	if (sscanf(spec, "tone:%u:%u", &hz, &peak) == 2) {
		if (hz >= HRC_AUDIO_HZ / 2 || peak > 32767)
			return false;
		s->step = (uint32_t)(((uint64_t)hz << 32) / HRC_AUDIO_HZ);
		s->amp = (int32_t)peak;
		s->kind = SND_TONE;
		snprintf(s->name, sizeof s->name, "tone %u Hz, peak %u", hz, peak);
		return true;
	}
	size_t n = 0, pos = 12;
	uint8_t *raw = read_file(spec, &n);
	bool fmt_ok = false;
	if (!raw)
		return false;
	if (n < 12 || memcmp(raw, "RIFF", 4) || memcmp(raw + 8, "WAVE", 4)) {
		fprintf(stderr, "twin-dm32: %s: not a WAV file\n", spec);
		free(raw);
		return false;
	}
	while (pos + 8 <= n) {
		uint32_t size = raw[pos + 4] | raw[pos + 5] << 8 | raw[pos + 6] << 16 | (uint32_t)raw[pos + 7] << 24;
		if (size > n - pos - 8)
			size = (uint32_t)(n - pos - 8);
		if (!memcmp(raw + pos, "fmt ", 4) && size >= 16) {
			const uint8_t *p = raw + pos + 8;
			fmt_ok = p[0] == 1 && p[1] == 0 && p[2] == 1 && p[3] == 0 &&
			         (uint32_t)(p[4] | p[5] << 8 | p[6] << 16) == HRC_AUDIO_HZ && p[14] == 16;
		} else if (!memcmp(raw + pos, "data", 4) && fmt_ok) {
			s->len = size / 2;
			s->pcm = malloc((s->len + 1) * sizeof *s->pcm);
			for (size_t i = 0; s->pcm && i < s->len; i++)
				s->pcm[i] = (int16_t)(raw[pos + 8 + 2 * i] | raw[pos + 9 + 2 * i] << 8);
			break;
		}
		pos += 8 + size + (size & 1);
	}
	free(raw);
	if (!s->pcm) {
		fprintf(stderr, "twin-dm32: %s: need 8 kHz, 16 bits, one channel\n", spec);
		s->len = 0;
		return false;
	}
	s->kind = SND_FILE;
	snprintf(s->name, sizeof s->name, "file, %.2f s", (double)s->len / HRC_AUDIO_HZ);
	return true;
}

// The newest n samples of the sound at the microphone (dm32_t.mic_source).
static void mic_fill(void *ctx, int16_t *buf, unsigned n)
{
	(void)ctx;
	uint64_t now = the_board->soc.audio.samples;

	for (unsigned i = 0; i < n; i++)
		buf[i] = now >= n ? sound_at(&mic, now - n + i) : 0;
}

// The audio on the carrier at the sample being made (dm32_t.air_source).
static int16_t air_sample(void *ctx)
{
	(void)ctx;
	return sound_at(&air, the_board->soc.audio.samples);
}

// The carriers without sound: off | HZ:DBM[,HZ:DBM ...], in place of the ones before. Nothing changes when the text is
// wrong or holds more than the chip model takes.
static bool stations_set(dm32_t *b, const char *spec)
{
	uint32_t hz[FD6818_STATIONS];
	int dbm[FD6818_STATIONS];
	unsigned n = 0;

	if (strcmp(spec, "off")) {
		const char *p = spec;
		for (;;) {
			char *end;
			unsigned long f = strtoul(p, &end, 10);
			if (end == p || *end != ':' || f == 0 || f > 0xFFFFFFFFul || n == FD6818_STATIONS)
				return false;
			p = end + 1;
			long level = strtol(p, &end, 10);
			if (end == p || level < -200 || level > 100)
				return false;
			hz[n] = (uint32_t)f;
			dbm[n++] = (int)level;
			if (*end == '\0')
				break;
			if (*end != ',')
				return false;
			p = end + 1;
		}
	}
	for (unsigned i = 0; i < FD6818_STATIONS; i++)
		fd6818_station(&b->rf, i, i < n ? hz[i] : 0, i < n ? dbm[i] : 0);
	return true;
}

// The carrier on the air: off | HZ,DBM[,SOUND][,ctcss:HZ] where SOUND is as for the microphone and modulates the
// carrier, 32767 being the channel's peak deviation. A tone of peak 19660 is 3 kHz of deviation on a 25 kHz channel.
static bool air_set(dm32_t *b, const char *spec)
{
	char buf[256], *part[4] = { 0 }, *p;
	unsigned n = 0;
	double ctcss = 0;

	sound_clear(&air, b->soc.audio.samples);
	if (!strcmp(spec, "off")) {
		fd6818_air(&b->rf, false, 0, 0, 0);
		return true;
	}
	snprintf(buf, sizeof buf, "%s", spec);
	for (p = strtok(buf, ","); p && n < 4; p = strtok(NULL, ","))
		part[n++] = p;
	if (n < 2 || p)
		return false;
	for (unsigned i = 2; i < n; i++) {
		if (!strncmp(part[i], "ctcss:", 6))
			ctcss = atof(part[i] + 6);
		else if (!sound_set(&air, part[i], b->soc.audio.samples))
			return false;
	}
	fd6818_air(&b->rf, true, (uint32_t)strtoul(part[0], NULL, 10), atoi(part[1]), (uint32_t)(ctcss * 1000 + 0.5));
	return true;
}

// Carries out one action. Returns false when it is not understood.
static bool act(dm32_t *b, const char *action, uint64_t now)
{
	const char *eq = strchr(action, '=');
	if (!eq)
		return false;
	size_t n = (size_t)(eq - action);
	const char *arg = eq + 1;

	if (n == 4 && !memcmp(action, "shot", 4))
		return screenshot(b, arg);
	if (n == 8 && !memcmp(action, "uartbaud", 8)) {
		hrc_uart_host_baud(&b->soc, 0, (uint32_t)strtoul(arg, NULL, 10));
		return true;
	}
	if (n == 4 && !memcmp(action, "uart", 4)) {
		uint8_t buf[128];
		size_t len = 0;
		while (arg[0] && arg[1] && len < sizeof buf) {
			unsigned v;
			if (sscanf(arg, "%2x", &v) != 1)
				return false;
			buf[len++] = (uint8_t)v;
			arg += 2;
			while (*arg == ' ' || *arg == ':')
				arg++;
		}
		hrc_uart_rx(&b->soc, 0, buf, len);
		return true;
	}
	if (n == 4 && !memcmp(action, "knob", 4)) {
		b->knob_off = !strcmp(arg, "off");
		hrc_gpio_changed(&b->soc);
		return true;
	}
	if (n == 11 && !memcmp(action, "progmem-out", 11))
		return write_file(arg, b->soc.flash, HRC_FLASH_SIZE);
	if (n == 9 && !memcmp(action, "flash-out", 9))
		return write_file(arg, b->nor.mem, b->nor.size);
	if (n == 7 && !memcmp(action, "battery", 7)) {
		b->battery_out = !strcmp(arg, "out");
		return true;
	}
	if (n == 4 && !memcmp(action, "turn", 4)) {
		dm32_turn(b, atoi(arg));
		return true;
	}
	if (n == 6 && !memcmp(action, "volume", 6)) {
		int v = atoi(arg);
		if (v < 0 || v > 100)
			return false;
		b->volume = (unsigned)v;
		return true;
	}
	if (n == 3 && !memcmp(action, "mic", 3))
		return sound_set(&mic, arg, b->soc.audio.samples);
	if (n == 3 && !memcmp(action, "air", 3))
		return air_set(b, arg);
	if (n == 8 && !memcmp(action, "stations", 8))
		return stations_set(b, arg);
	if (n == 6 && !memcmp(action, "miccut", 6)) {
		b->mic_through_cable = !strcmp(arg, "off");
		return true;
	}
	if (n == 9 && !memcmp(action, "audio-out", 9))
		return wav_open(&wav_speaker, arg, b->soc.audio.samples);
	if (n == 11 && !memcmp(action, "lineout-out", 11))
		return wav_open(&wav_line, arg, b->soc.audio.samples);
	if (n == 7 && !memcmp(action, "air-out", 7))
		return wav_open(&wav_air, arg, b->soc.audio.samples);
	int key = dm32_key_by_name(arg);
	if (key < 0)
		return false;
	if (n == 5 && !memcmp(action, "press", 5)) {
		dm32_key(b, key, true);
	} else if (n == 7 && !memcmp(action, "release", 7)) {
		dm32_key(b, key, false);
	} else if (n == 3 && !memcmp(action, "tap", 3)) {
		char up[80];
		dm32_key(b, key, true);
		snprintf(up, sizeof up, "release=%s", arg);
		add_event(now + hrc_ms_to_cycles(150), up);
	} else {
		return false;
	}
	return true;
}

static void json_string(FILE *f, const uint8_t *p, size_t n)
{
	fputc('"', f);
	for (size_t i = 0; i < n; i++) {
		if (p[i] == '"' || p[i] == '\\')
			fprintf(f, "\\%c", p[i]);
		else if (p[i] >= 0x20 && p[i] < 0x7F)
			fputc(p[i], f);
		else
			fprintf(f, "\\u%04x", p[i]);
	}
	fputc('"', f);
}

static void report(FILE *f, const dm32_t *b, const tx_sink_t *tx, const char *fw, double host_seconds)
{
	const hrc7000_t *s = &b->soc;
	const ck_cpu_t *c = &s->cpu;
	bool level;

	fprintf(f, "{\n  \"firmware\": ");
	json_string(f, (const uint8_t *)fw, strlen(fw));
	fprintf(f, ",\n  \"virtual_seconds\": %.6f,\n  \"instructions\": %" PRIu64 ",\n  \"host_seconds\": %.3f,\n",
	        hrc_seconds(s), c->insns, host_seconds);
	fprintf(f, "  \"stopped\": %s,\n  \"stop_reason\": ", s->stopped ? "true" : "false");
	json_string(f, (const uint8_t *)s->stop_why, strlen(s->stop_why));
	fprintf(f, ",\n  \"pc\": \"0x%08x\",\n  \"psr\": \"0x%08x\",\n", (unsigned)c->pc, (unsigned)ck_get_psr(c));
	static const char *const stage[] = { "off", "rom", "loader", "cpu" };
	fprintf(f, "  \"resets\": { \"power_on\": %u, \"watchdog\": %u, \"soft\": %u },\n", s->resets[HRC_RESET_POWER_ON],
	        s->resets[HRC_RESET_WATCHDOG], s->resets[HRC_RESET_SOFT]);
	fprintf(f, "  \"power\": { \"on\": %s, \"knob\": \"%s\", \"battery\": \"%s\", \"power_offs\": %u },\n",
	        s->stage != HRC_STAGE_OFF ? "true" : "false", b->knob_off ? "off" : "on", b->battery_out ? "out" : "in",
	        s->power_offs);
	fprintf(f, "  \"boot\": { \"mode\": \"%s\", \"stage\": \"%s\",\n", s->boot_mode == HRC_BOOT_ROM ? "rom" : "app",
	        stage[s->stage]);
	fprintf(f, "    \"rom\": { \"greetings\": %" PRIu64 ", \"answers\": %" PRIu64 ", \"gave_up\": %" PRIu64
	        ", \"blocks\": %" PRIu64 ", \"not_acknowledged\": %" PRIu64 ", \"starts\": %" PRIu64
	        ", \"dropped_before_greeting\": %" PRIu64 ", \"stray_bytes\": %" PRIu64 ", \"no_flag_in_flash\": %" PRIu64
	        ", \"bad_addresses\": %" PRIu64 " },\n", s->rom.greetings, s->rom.answers, s->rom.gave_up, s->rom.blocks,
	        s->rom.naks, s->rom.starts, s->rom.dropped, s->rom.stray, s->rom.no_flag, s->rom.bad_address);
	fprintf(f, "    \"loader\": { \"starts\": %" PRIu64 ", \"update_sessions\": %" PRIu64 ", \"erases\": %" PRIu64
	        ", \"blocks\": %" PRIu64 ", \"not_acknowledged\": %" PRIu64 ", \"ignored_bytes\": %" PRIu64
	        ", \"finished\": %" PRIu64 " } },\n", b->loader.starts, b->loader.update_sessions, b->loader.erases,
	        b->loader.blocks, b->loader.naks, b->loader.ignored, b->loader.finished);
	fprintf(f, "  \"clock\": { \"cpu_hz\": %u, \"apb_hz\": %u, \"changes\": %" PRIu64 ", \"unsupported\": %" PRIu64
	        ", \"switched_to_unlocked_pll\": %" PRIu64 ", \"pll_rewritten_in_use\": %" PRIu64
	        ", \"pll_setting_blank\": %s },\n", HRC_CPU_HZ / s->cpu_div, HRC_CPU_HZ / s->apb_div,
	        s->clock_changes, s->clock_unsupported, s->clock_switch_unlocked, s->clock_pll_rewrites,
	        s->clock_pll_blank ? "true" : "false");
	fprintf(f, "  \"exceptions\": {");
	bool first = true;
	for (unsigned v = 0; v < 32; v++) {
		if (c->exceptions[v]) {
			fprintf(f, "%s \"%u\": %" PRIu64, first ? "" : ",", v, c->exceptions[v]);
			first = false;
		}
	}
	fprintf(f, " },\n  \"interrupts\": {");
	first = true;
	for (unsigned v = 0; v < 64; v++) {
		if (s->irqs_taken[v]) {
			fprintf(f, "%s \"%u\": %" PRIu64, first ? "" : ",", v, s->irqs_taken[v]);
			first = false;
		}
	}
	fprintf(f, " },\n  \"cpu_open_questions\": { \"rotl_over_31\": %" PRIu64 ", \"unaligned_reads\": %" PRIu64
	        ", \"unaligned_writes\": %" PRIu64 ", \"user_mode_entries\": %" PRIu64 " },\n", c->rotl_over_31,
	        c->unaligned_reads, c->unaligned_writes, c->user_mode_entries);
	fprintf(f, "  \"unmapped_accesses\": %" PRIu64 ",\n  \"unmapped\": [", s->unmapped_total);
	for (unsigned i = 0; i < s->n_unmapped; i++) {
		const hrc_unmapped_t *u = &s->unmapped[i];
		fprintf(f, "%s\n    { \"addr\": \"0x%08x\", \"%s\": %u, \"first_pc\": \"0x%08x\", \"count\": %" PRIu64 " }",
		        i ? "," : "", (unsigned)u->addr, u->write ? "write_bytes" : "read_bytes", u->size, (unsigned)u->pc,
		        u->count);
	}
	fprintf(f, "%s],\n", s->n_unmapped ? "\n  " : "");
	fprintf(f, "  \"watchdog\": { \"enabled\": %s, \"feeds\": %" PRIu64 " },\n", s->wdt_en ? "true" : "false",
	        s->wdt_feeds);
	fprintf(f, "  \"display\": { \"on\": %s, \"sleeping\": %s, \"inversion\": %s, \"madctl\": \"0x%02x\", "
	        "\"backlight\": %s, \"pixels_written\": %" PRIu64 ", \"window_writes\": %" PRIu64
	        ", \"resets\": %u, \"unknown_commands\": %" PRIu64 " },\n",
	        b->lcd.display_on ? "true" : "false", b->lcd.sleeping ? "true" : "false",
	        b->lcd.inverted ? "true" : "false", b->lcd.madctl, dm32_backlight(b) ? "true" : "false", b->lcd.pixels,
	        b->lcd.frames, b->lcd_resets, b->lcd.unknown_cmds);
	fprintf(f, "  \"data_flash\": { \"jedec\": \"%02x%02x%02x\", \"reads\": %" PRIu64 ", \"programs\": %" PRIu64
	        ", \"erases\": %" PRIu64 ", \"bytes_programmed\": %" PRIu64 ", \"writes_below_0x700000\": %" PRIu64
	        ", \"unknown_commands\": %" PRIu64 " },\n",
	        b->nor.jedec[0], b->nor.jedec[1], b->nor.jedec[2], b->nor.reads, b->nor.programs, b->nor.erases,
	        b->nor.bytes_programmed, b->nor.protect_hits, b->nor.unknown_cmds);
	fprintf(f, "  \"program_flash\": { \"jedec\": \"%02x%02x%02x\", \"reads\": %" PRIu64 ", \"programs\": %" PRIu64
	        ", \"erases\": %" PRIu64 ", \"bytes_programmed\": %" PRIu64 ", \"writes_below_0xC000\": %" PRIu64
	        ", \"unknown_commands\": %" PRIu64 ", \"port_frames\": %" PRIu64 ", \"port_receive_waits\": %" PRIu64
	        ", \"port_receive_overflows\": %" PRIu64 ", \"port_frames_in_quad_mode\": %" PRIu64
	        ", \"reads_while_unreachable\": %" PRIu64 " },\n",
	        b->pflash.jedec[0], b->pflash.jedec[1], b->pflash.jedec[2], b->pflash.reads, b->pflash.programs,
	        b->pflash.erases, b->pflash.bytes_programmed, b->pflash.protect_hits, b->pflash.unknown_cmds,
	        s->ssi[1].frames, s->ssi[1].rx_waits, s->ssi[1].rx_overflows, s->pflash_port_in_quad, s->xip_while_off);
	fprintf(f, "  \"spi0\": { \"frames\": %" PRIu64 ", \"receive_waits\": %" PRIu64 ", \"receive_overflows\": %" PRIu64
	        " },\n", s->ssi[0].frames, s->ssi[0].rx_waits, s->ssi[0].rx_overflows);
	fprintf(f, "  \"efuse\": { \"bytes\": \"%02x%02x%02x%02x%02x%02x%02x%02x\", \"frames\": %" PRIu64 " },\n",
	        s->efuse[0], s->efuse[1], s->efuse[2], s->efuse[3], s->efuse[4], s->efuse[5], s->efuse[6], s->efuse[7],
	        s->ssi[2].frames);
	{
		uint64_t t = hrc_rtc_seconds(s);
		fprintf(f, "  \"rtc\": { \"running\": %s, \"valid\": %s, \"interrupt_enabled\": %s, \"day\": %u, "
		        "\"time\": \"%02u:%02u:%02u\", \"seconds\": %" PRIu64 ", \"loads\": %" PRIu64
		        ", \"writes_to_other_registers\": %" PRIu64 ", \"bus\": { \"transfers\": %" PRIu64
		        ", \"bytes_written\": %" PRIu64 ", \"bytes_read\": %" PRIu64 ", \"to_no_device\": %" PRIu64
		        ", \"overflows\": %" PRIu64 " } },\n",
		        s->rtc.running ? "true" : "false", (s->rtc.reg[0x12] & 1) ? "true" : "false",
		        (s->rtc.reg[0x11] & 1) ? "true" : "false", (unsigned)(t / 86400u) & 0xFFFF,
		        (unsigned)(t % 86400u / 3600u), (unsigned)(t % 3600u / 60u), (unsigned)(t % 60u), t, s->rtc.loads,
		        s->rtc.other_writes, s->i2c2.transfers, s->i2c2.bytes_written, s->i2c2.bytes_read, s->i2c2.no_device,
		        s->i2c2.tx_overflows + s->i2c2.rx_overflows);
	}
	fprintf(f, "  \"rf_chip\": { \"section\": \"%s\", \"register_writes\": %" PRIu64 ", \"register_reads\": %" PRIu64
	        ", \"bad_frames\": %" PRIu64 ", \"state\": \"0x%04x\", \"frequency_hz\": %u, \"locked\": %s, "
	        "\"reg_0x37\": \"0x%04x\" },\n",
	        b->rf.variant == FD6818_NEWER ? "newer" : "classic", b->rf.writes, b->rf.reads, b->rf.short_frames,
	        b->rf.reg[0x30], (unsigned)fd6818_frequency_hz(&b->rf),
	        fd6818_locked(&b->rf, c->cycles) ? "true" : "false", b->rf.reg[0x37]);
	int heard_dbm = 0, heard = fd6818_heard(&b->rf, c->cycles, &heard_dbm);
	fprintf(f, "  \"air\": { \"carrier\": %s, \"hz\": %u, \"dbm\": %d, \"ctcss_hz\": %.1f, \"sound\": \"%s\", "
	        "\"heard\": %s, \"sinad_db\": %d, \"af_output\": \"%s\", \"af_samples_heard\": %" PRIu64 ",\n"
	        "    \"heard_which\": \"%s\", \"heard_dbm\": %d, \"stations\": [",
	        b->rf.air_on ? "true" : "false", (unsigned)b->rf.air_hz, b->rf.air_dbm, b->rf.air_ctcss_mhz / 1000.0, air.name,
	        heard >= 0 ? "true" : "false", fd6818_sinad_db(&b->rf, c->cycles),
	        b->rf.reg[0x30] != 0xBFF1 ? "off" : ((b->rf.reg[0x47] >> 8) & 0xF) == 1 ? "fm" : "muted", b->rf.af_heard,
	        heard < 0 ? "none" : heard == 0 ? "carrier" : "station", heard < 0 ? 0 : heard_dbm);
	for (unsigned i = 0, shown = 0; i < FD6818_STATIONS; i++) {
		if (b->rf.station[i].hz != 0)
			fprintf(f, "%s{ \"hz\": %u, \"dbm\": %d }", shown++ ? ", " : "", (unsigned)b->rf.station[i].hz,
			        b->rf.station[i].dbm);
	}
	fprintf(f, "] },\n");
	const hrc_audio_t *au = &b->soc.audio;
	bool lo_on, lo_mute;
	int lo_db;
	hrc_audio_line_out(&b->soc, &lo_on, &lo_mute, &lo_db);
	wav_sync(&wav_speaker);
	wav_sync(&wav_line);
	wav_sync(&wav_air);
	const dm32_keyup_t *last = b->tx_keyups ? &b->tx_log[(b->tx_keyups - 1) % DM32_TX_LOG] : NULL;
	fprintf(f, "  \"tx\": { \"on_air\": %s, \"amplifier\": \"%s\", \"hz\": %u, \"drive\": %u, \"keyups\": %" PRIu64
	        ", \"seconds\": %.4f, \"pa_drive_now\": %u, \"lna\": \"%s\",\n"
	        "    \"fm\": { \"modem_sends\": %s, \"ctcss_hz\": %.1f, \"ctcss_deviation_hz\": %u, \"dcs_asked\": %s, "
	        "\"voice_limit_hz\": %u, \"rf_chip_audio\": \"%s\", \"peak_deviation_hz\": %.1f },\n"
	        "    \"never\": { \"amplifier_without_carrier\": %" PRIu64 ", \"wrong_band\": %" PRIu64
	        ", \"out_of_band\": %" PRIu64 ", \"receive_amplifier_on\": %" PRIu64 ", \"rf_chip_tone_on_top\": %" PRIu64 " },\n"
	        "    \"last\": { \"start_ms\": %.3f, \"ms\": %.3f, \"hz\": %u, \"drive\": %u, \"settle_us\": %.0f },\n"
	        "    \"settle_us_least\": %.0f,\n"
	        "    \"air_wav\": { \"open\": %s, \"first_sample\": %" PRIu64 ", \"samples\": %u } },\n",
	        b->tx_on && b->tx_carrier ? "true" : "false",
	        !b->tx_on ? "off" : b->tx_band == 1 ? "vhf" : b->tx_band == 2 ? "uhf" : "both",
	        b->tx_on ? (unsigned)b->tx_hz : 0u, b->tx_on ? b->tx_drive : 0u, b->tx_keyups,
	        (double)b->tx_samples / HRC_AUDIO_HZ,
	        dm32_pa_drive(b), dm32_lna_on(b, 1) ? (dm32_lna_on(b, 2) ? "both" : "vhf") : dm32_lna_on(b, 2) ? "uhf" : "off",
	        hrc_fm_tx_on(&b->soc) ? "true" : "false", hrc_fm_tx_on(&b->soc) ? hrc_fm_tx_ctcss_mhz(&b->soc) / 1000.0 : 0.0,
	        hrc_fm_tx_on(&b->soc) && hrc_fm_tx_ctcss_mhz(&b->soc) ? hrc_fm_tx_ctcss_dev_hz(&b->soc) : 0u,
	        hrc_fm_tx_on(&b->soc) && hrc_fm_tx_dcs(&b->soc) ? "true" : "false", hrc_fm_tx_ceiling_hz(&b->soc),
	        fd6818_tx_muted(&b->rf) ? "muted" : "on", b->tx_dev_peak / 4.0,
	        b->tx_no_carrier, b->tx_wrong_band, b->tx_out_of_band, b->tx_lna_on, b->tx_rf_tone,
	        last ? (double)last->start / (HRC_CPU_HZ / 1000.0) : 0.0,
	        last ? (double)((last->end ? last->end : c->cycles) - last->start) / (HRC_CPU_HZ / 1000.0) : 0.0,
	        last ? (unsigned)last->hz : 0u, last ? last->drive : 0u, last ? (double)last->settle / (HRC_CPU_HZ / 1e6) : 0.0,
	        (double)b->tx_settle_least / (HRC_CPU_HZ / 1e6),
	        wav_air.f ? "true" : "false", wav_air.first, wav_air.samples);
	fprintf(f, "  \"audio\": { \"samples\": %" PRIu64 ", \"control\": \"0x%08x\",\n"
	        "    \"prompt_fifo\": { \"writes\": %" PRIu64 ", \"wide_writes\": %" PRIu64 ", \"overflow\": %" PRIu64
	        ", \"played_samples\": %" PRIu64 ", \"ran_dry\": %" PRIu64 ", \"bytes_waiting\": %u },\n"
	        "    \"mic_blocks\": %" PRIu64 ", \"mic_loud_blocks\": %" PRIu64 ", \"speaker_blocks\": %" PRIu64 ",\n"
	        "    \"line_out\": { \"enabled\": %s, \"muted\": %s, \"gain_db\": %d, \"loud_samples\": %" PRIu64
	        ", \"peak\": %d },\n",
	        au->samples, (unsigned)hrc_audio_control(&b->soc), au->ring_writes, au->ring_wide, au->ring_overflow,
	        au->ring_played, au->ring_ran_dry, au->ring_count, au->mic_blocks, au->mic_loud_blocks, au->spk_blocks,
	        lo_on ? "true" : "false", lo_mute ? "true" : "false", lo_db, au->out_loud, (int)au->out_peak);
	fprintf(f, "    \"speaker\": { \"amp\": %s, \"source\": \"%s\", \"volume\": %u, \"amp_on_samples\": %" PRIu64
	        ", \"loud_samples\": %" PRIu64 ", \"peak\": %d },\n"
	        "    \"mic\": { \"sound\": \"%s\", \"path\": \"%s\", \"cut_by_cable\": %s, \"blocks_dmr_path\": %" PRIu64
	        ", \"blocks_fm_path\": %" PRIu64 ", \"blocks_cut\": %" PRIu64 ", \"codec_gain_db\": %d, "
	        "\"codec_muted\": %s },\n"
	        "    \"speaker_wav\": { \"open\": %s, \"first_sample\": %" PRIu64 ", \"samples\": %u },\n"
	        "    \"lineout_wav\": { \"open\": %s, \"first_sample\": %" PRIu64 ", \"samples\": %u } },\n",
	        dm32_amp_on(b) ? "true" : "false", dm32_speaker_from_rf(b) ? "rf chip" : "codec", b->volume,
	        b->amp_on_samples, b->spk_loud, (int)b->spk_peak, mic.name, dm32_mic_fm_path(b) ? "fm" : "dmr",
	        b->cable_in && !b->mic_through_cable ? "true" : "false", b->mic_dmr_blocks, b->mic_fm_blocks,
	        b->mic_cut_blocks, b->soc.mbuf[0x9C0 + 0x25] & 0x3F, b->soc.mbuf[0x9C0 + 0x0F] & 0x80 ? "true" : "false",
	        wav_speaker.f ? "true" : "false", wav_speaker.first,
	        wav_speaker.samples, wav_line.f ? "true" : "false", wav_line.first, wav_line.samples);
	static const char *const led_name[4] = { "off", "red", "green", "yellow" };
	uint64_t led_first = b->led_changes > DM32_LED_LOG ? b->led_changes - DM32_LED_LOG : 0;
	fprintf(f, "  \"leds\": { \"now\": \"%s\", \"changes\": %" PRIu64 ", \"history_ms\": [", led_name[b->led_lit & 3],
	        b->led_changes);
	for (uint64_t i = led_first; i < b->led_changes; i++)
		fprintf(f, "%s[%.0f, \"%s\"]", i == led_first ? "" : ", ",
		        (double)b->led_log[i % DM32_LED_LOG].cycle * 1000.0 / HRC_CPU_HZ, led_name[b->led_log[i % DM32_LED_LOG].lit & 3]);
	fprintf(f, "] },\n");
	fprintf(f, "  \"pins\": { \"power_latch\": %s, \"led_green\": %s, \"led_red\": %s, \"key_backlight\": %s, "
	        "\"audio_amp\": %s },\n",
	        dm32_pin_out(b, 0x11, &level) && level ? "true" : "false",
	        dm32_pin_out(b, 0x20, &level) && level ? "true" : "false",
	        dm32_pin_out(b, 0x21, &level) && level ? "true" : "false",
	        dm32_pin_out(b, 0x28, &level) && level ? "true" : "false",
	        dm32_pin_out(b, 0x35, &level) && level ? "true" : "false");
	fprintf(f, "  \"uart0\": { \"divisor\": %u, \"rx_bytes\": %" PRIu64 ", \"tx_bytes\": %" PRIu64
	        ", \"rx_overruns\": %" PRIu64 ", \"rx_flagged\": %" PRIu64 ", \"rx_breaks\": %" PRIu64
	        ", \"host_bytes_into_held_ptt\": %" PRIu64 ", \"tx_hex\": \"",
	        s->uart[0].dll | s->uart[0].dlh << 8, s->uart[0].rx_bytes, s->uart[0].tx_bytes, s->uart[0].overruns,
	        s->uart[0].rx_flagged, s->uart[0].rx_breaks, s->uart[0].rx_masked);
	size_t shown = tx->len > 4096 ? 4096 : tx->len;
	for (size_t i = 0; i < shown; i++)
		fprintf(f, "%02x", tx->data[i]);
	fprintf(f, "\", \"tx_text\": ");
	json_string(f, tx->data, shown);
	fprintf(f, " },\n  \"uart1\": { \"divisor\": %u, \"rx_bytes\": %" PRIu64 ", \"rx_overruns\": %" PRIu64
	        ", \"tx_bytes\": %" PRIu64 " },\n", s->uart[1].dll | s->uart[1].dlh << 8, s->uart[1].rx_bytes,
	        s->uart[1].overruns, b->uart1_tx_bytes);
	fprintf(f, "  \"fm_chip\": { \"fitted\": %s, \"bus_starts\": %" PRIu64 ", \"reads\": %" PRIu64 ", \"writes\": %" PRIu64
	        ", \"not_acknowledged\": %" PRIu64 ", \"tunes\": %" PRIu64 ", \"seeks\": %" PRIu64 ", \"khz\": %u, \"reg_0x02\": \"0x%04x\" },\n",
	        b->fm.fitted ? "true" : "false", b->fm.starts, b->fm.reads, b->fm.writes, b->fm.naks, b->fm.tunes,
	        b->fm.seeks, rda5807m_khz(&b->fm), b->fm.reg[2]);
	fprintf(f, "  \"gps\": { \"fitted\": %s, \"powered\": %s, \"fix\": %s, \"sentences\": %" PRIu64 " }\n}\n",
	        b->gps.fitted ? "true" : "false", b->gps.powered ? "true" : "false", b->gps.has_fix ? "true" : "false",
	        b->gps.sentences);
}

#ifndef TWIN_NO_SOCKETS
static double wall(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}

static int listen_on(int port)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
	struct sockaddr_in a;

	if (fd < 0)
		return -1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	memset(&a, 0, sizeof a);
	a.sin_family = AF_INET;
	a.sin_port = htons((uint16_t)port);
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(fd, 1) < 0) {
		close(fd);
		return -1;
	}
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	return fd;
}

// A pseudo-terminal for UART0: the master end, with `link` pointing at the slave. The slave is kept open here
// in raw mode, so the line neither echoes nor edits before a program opens it.
static int pty_open(const char *link, int *keep)
{
	int fd = posix_openpt(O_RDWR | O_NOCTTY);
	const char *name;
	struct termios t;

	if (fd < 0 || grantpt(fd) < 0 || unlockpt(fd) < 0 || !(name = ptsname(fd)))
		return -1;
	*keep = open(name, O_RDWR | O_NOCTTY);
	if (*keep < 0 || tcgetattr(*keep, &t) < 0)
		return -1;
	cfmakeraw(&t);
	t.c_cflag |= CLOCAL | CREAD;
	if (tcsetattr(*keep, TCSANOW, &t) < 0)
		return -1;
	unlink(link);
	if (symlink(name, link) < 0)
		return -1;
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	return fd;
}
#else
static double wall(void) { return 0; }
#endif

typedef struct {
	const hrc7000_t *soc;
	FILE *f;
} trace_t;

static void trace_mmio(void *ctx, uint32_t addr, unsigned size, bool write, uint32_t value)
{
	const trace_t *t = ctx;

	fprintf(t->f, "%" PRIu64 " %08x %c%u %08x %08x\n", t->soc->cpu.cycles, (unsigned)t->soc->cpu.pc,
	        write ? 'W' : 'R', size, (unsigned)addr, (unsigned)value);
}

static volatile sig_atomic_t asked_to_stop;

static void on_signal(int sig)
{
	(void)sig;
	asked_to_stop = 1;
}

int main(int argc, char **argv)
{
	static dm32_t b;
	const char *fw = NULL, *flash = NULL, *flash_out = NULL, *shot = NULL, *uart_log = NULL, *report_path = NULL;
	const char *progmem = NULL, *progmem_out = NULL, *trace_path = NULL, *boot = "app", *knob = "on";
	const char *pty_link = NULL, *audio_out = NULL, *lineout_out = NULL, *mic_spec = NULL, *air_spec = NULL, *air_out = NULL, *stations_spec = NULL;
	int volume = 100;
	long rom_greet_ms = -1, rom_window_ms = -1, loader_ms = -1;
	int ctl_port = 0;
	uint64_t run_ms = 3000;
	int rf = FD6818_NEWER, tcp_port = 0;
	bool quiet = false, stop_on_reset = false, rotl_mod32 = false, bad = false;
	unsigned insn_cycles = 2;
	const char *gps = "nofix", *fm = "", *rtc = "unset", *efuse = "0000000000000000";

	for (int i = 1; i < argc; i++) {
		const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
		if (!strcmp(a, "--quiet")) { quiet = true; continue; }
		if (!strcmp(a, "--stop-on-reset")) { stop_on_reset = true; continue; }
		if (!strcmp(a, "--rotl-mod32")) { rotl_mod32 = true; continue; }
		if (!v) { bad = true; break; }
		i++;
		if (!strcmp(a, "--fw")) fw = v;
		else if (!strcmp(a, "--flash")) flash = v;
		else if (!strcmp(a, "--flash-out")) flash_out = v;
		else if (!strcmp(a, "--shot")) shot = v;
		else if (!strcmp(a, "--uart-log")) uart_log = v;
		else if (!strcmp(a, "--report")) report_path = v;
		else if (!strcmp(a, "--run-ms")) run_ms = strtoull(v, NULL, 0);
		else if (!strcmp(a, "--uart-tcp")) tcp_port = atoi(v);
		else if (!strcmp(a, "--insn-cycles")) insn_cycles = (unsigned)atoi(v);
		else if (!strcmp(a, "--gps")) gps = v;
		else if (!strcmp(a, "--rtc")) rtc = v;
		else if (!strcmp(a, "--efuse")) efuse = v;
		else if (!strcmp(a, "--progmem")) progmem = v;
		else if (!strcmp(a, "--progmem-out")) progmem_out = v;
		else if (!strcmp(a, "--trace-mmio")) trace_path = v;
		else if (!strcmp(a, "--boot")) boot = v;
		else if (!strcmp(a, "--knob")) knob = v;
		else if (!strcmp(a, "--rom-greet-ms")) rom_greet_ms = atol(v);
		else if (!strcmp(a, "--rom-window-ms")) rom_window_ms = atol(v);
		else if (!strcmp(a, "--uart-pty")) pty_link = v;
		else if (!strcmp(a, "--control-tcp")) ctl_port = atoi(v);
		else if (!strcmp(a, "--loader-ms")) loader_ms = atol(v);
		else if (!strcmp(a, "--fm")) fm = v;
		else if (!strcmp(a, "--audio-out")) audio_out = v;
		else if (!strcmp(a, "--lineout-out")) lineout_out = v;
		else if (!strcmp(a, "--air-out")) air_out = v;
		else if (!strcmp(a, "--mic")) mic_spec = v;
		else if (!strcmp(a, "--air")) air_spec = v;
		else if (!strcmp(a, "--stations")) stations_spec = v;
		else if (!strcmp(a, "--volume")) volume = atoi(v);
		else if (!strcmp(a, "--rf")) {
			if (!strcmp(v, "classic")) rf = FD6818_CLASSIC;
			else if (!strcmp(v, "newer")) rf = FD6818_NEWER;
			else bad = true;
		} else if (!strcmp(a, "--at")) {
			char *end;
			double ms = strtod(v, &end);
			if (*end != ':' || !add_event((uint64_t)(ms * (HRC_CPU_HZ / 1000.0)), end + 1))
				bad = true;
		} else {
			bad = true;
		}
	}
	if (strcmp(boot, "app") && strcmp(boot, "rom"))
		bad = true;
	if (strcmp(knob, "on") && strcmp(knob, "off"))
		bad = true;
	if (bad || (!fw && !progmem) || insn_cycles < 1) {
		fprintf(stderr, "usage: twin-dm32 --fw IMAGE.bin | --progmem FLASH.bin [--boot app|rom] [--flash FILE] "
		        "[--rf classic|newer] [--run-ms N] [--shot FILE.png] [--at MS:ACTION]... [--uart-tcp PORT] "
		        "[--uart-log FILE] [--report FILE.json] [--stop-on-reset] [--insn-cycles N] [--quiet]\n"
		        "(the head of src/host/twin_dm32.c lists every option and action)\n");
		return 2;
	}
	if (!dm32_init(&b, rf)) {
		fprintf(stderr, "twin-dm32: out of memory\n");
		return 2;
	}
	if (strcmp(rtc, "unset")) {
		unsigned days, h, m, sec;
		char end;
		if (sscanf(rtc, "%u,%u:%u:%u%c", &days, &h, &m, &sec, &end) != 4 || days > 0xFFFF || h > 23 || m > 59 || sec > 59) {
			fprintf(stderr, "twin-dm32: --rtc takes unset or DAYS,HH:MM:SS (days up to 65535)\n");
			return 2;
		}
		hrc_rtc_set(&b.soc, (uint64_t)days * 86400u + h * 3600u + m * 60u + sec);
	}
	if (strlen(efuse) != 16 || strspn(efuse, "0123456789abcdefABCDEF") != 16) {
		fprintf(stderr, "twin-dm32: --efuse takes 16 hex digits\n");
		return 2;
	}
	for (unsigned k = 0; k < 8; k++) {
		unsigned byte;
		sscanf(efuse + 2 * k, "%2x", &byte);
		b.soc.efuse[k] = (uint8_t)byte;
	}
	size_t len;
	if (progmem) {
		uint8_t *all = read_file(progmem, &len);
		if (!all || len != HRC_FLASH_SIZE) {
			fprintf(stderr, "twin-dm32: %s is not a 1 MB program flash image\n", progmem);
			return 2;
		}
		memcpy(b.soc.flash, all, len);
		free(all);
		b.soc.entry = DM32_APP_BASE;
	}
	if (fw) {
		uint8_t *image = read_file(fw, &len);
		if (!image || !hrc_load_program(&b.soc, DM32_APP_BASE, image, len, DM32_APP_BASE)) {
			fprintf(stderr, "twin-dm32: %s does not fit the application area\n", fw);
			return 2;
		}
		free(image);
	}
	if (flash) {
		uint8_t *data = read_file(flash, &len);
		if (!data || len > DM32_DATA_FLASH) {
			fprintf(stderr, "twin-dm32: %s is not a data flash image\n", flash);
			return 2;
		}
		memcpy(b.nor.mem, data, len);
		free(data);
	}
	b.gps.fitted = strcmp(gps, "none") != 0;
	if (b.gps.fitted && strcmp(gps, "nofix") != 0) {
		if (sscanf(gps, "%lf,%lf", &b.gps.lat, &b.gps.lon) != 2) {
			fprintf(stderr, "twin-dm32: --gps takes none, nofix or LAT,LON\n");
			return 2;
		}
		b.gps.has_fix = true;
		b.gps.alt_m = 10.0;
	}
	if (!strcmp(fm, "none")) {
		b.fm.fitted = false;
	} else {
		for (const char *p = fm; *p && b.fm.stations < RDA_MAX_STATIONS; ) {
			char *e;
			double mhz = strtod(p, &e);
			if (e == p || mhz < 50.0 || mhz > 108.0) {
				fprintf(stderr, "twin-dm32: --fm takes none or station frequencies in MHz, 50 to 108\n");
				return 2;
			}
			b.fm.station[b.fm.stations].khz = (uint32_t)(mhz * 1000.0 + 0.5);
			b.fm.station[b.fm.stations++].rssi = 60;
			p = *e == ',' ? e + 1 : e;
		}
	}
	tx_sink_t tx = { .soc = &b.soc };
	if (uart_log && !(tx.log = fopen(uart_log, "wb"))) {
		fprintf(stderr, "twin-dm32: %s: %s\n", uart_log, strerror(errno));
		return 2;
	}
	b.sink_ctx = &tx;
	b.uart0_tx = sink_put;
	b.audio_sink = audio_sink;
	b.tx_sink = tx_sink;
	b.mic_source = mic_fill;
	b.cable_in = tcp_port || pty_link;
	b.volume = volume < 0 ? 0 : volume > 100 ? 100 : (unsigned)volume;
	the_board = &b;
	b.air_source = air_sample;
	sound_clear(&air, 0);
	if (air_spec && !air_set(&b, air_spec))
		return 2;
	if (stations_spec && !stations_set(&b, stations_spec))
		return 2;
	if (!sound_set(&mic, mic_spec ? mic_spec : "off", 0) || (audio_out && !wav_open(&wav_speaker, audio_out, 0)) ||
	    (lineout_out && !wav_open(&wav_line, lineout_out, 0)) || (air_out && !wav_open(&wav_air, air_out, 0)))
		return 2;
	b.soc.stop_on_reset = stop_on_reset;
	b.soc.insn_cycles = insn_cycles;
	b.soc.cpu.rotl_mod32 = rotl_mod32;
	b.soc.boot_mode = !strcmp(boot, "rom") ? HRC_BOOT_ROM : HRC_BOOT_APP;
	if (rom_greet_ms >= 0)
		b.soc.rom_greet_ms = b.soc.rom_warm_ms = (uint32_t)rom_greet_ms;
	if (rom_window_ms >= 0)
		b.soc.rom_window_ms = (uint32_t)rom_window_ms;
	if (loader_ms >= 0)
		b.soc.loader_ms = (uint32_t)loader_ms;
	trace_t trace = { &b.soc, NULL };
	if (trace_path) {
		if (!(trace.f = fopen(trace_path, "w"))) {
			fprintf(stderr, "twin-dm32: %s: %s\n", trace_path, strerror(errno));
			return 2;
		}
		b.soc.mmio_hook = trace_mmio;
		b.soc.mmio_ctx = &trace;
	}
	b.knob_off = !strcmp(knob, "off");
	if (!b.knob_off)
		dm32_power_on(&b);
	if (n_events)
		qsort(events, n_events, sizeof *events, by_time);

	int lfd = -1, cfd = -1, pty = -1, pty_slave = -1, ctl_lfd = -1, ctl = -1;
	char ctl_line[400];
	size_t ctl_len = 0;
#ifndef TWIN_NO_SOCKETS
	if (ctl_port && (ctl_lfd = listen_on(ctl_port)) < 0) {
		fprintf(stderr, "twin-dm32: cannot listen on 127.0.0.1:%d: %s\n", ctl_port, strerror(errno));
		return 2;
	}
	if (pty_link) {
		pty = pty_open(pty_link, &pty_slave);
		if (pty < 0) {
			fprintf(stderr, "twin-dm32: cannot make the serial device %s: %s\n", pty_link, strerror(errno));
			return 2;
		}
		if (!quiet)
			fprintf(stderr, "twin-dm32: UART0 on the serial device %s\n", pty_link);
	}
	if (tcp_port) {
		lfd = listen_on(tcp_port);
		if (lfd < 0) {
			fprintf(stderr, "twin-dm32: cannot listen on 127.0.0.1:%d: %s\n", tcp_port, strerror(errno));
			return 2;
		}
		if (!quiet)
			fprintf(stderr, "twin-dm32: UART0 on socket://127.0.0.1:%d\n", tcp_port);
	}
#else
	(void)tcp_port;
	(void)pty_link;
	(void)pty_slave;
	(void)ctl_port;
	(void)ctl_lfd;
	(void)ctl;
	(void)ctl_line;
	(void)ctl_len;
#endif

	// Asked to stop (Ctrl-C, kill): end the run as if its time were up, so the report and screenshot are written.
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);

	const uint64_t slice = hrc_ms_to_cycles(1), end = run_ms ? hrc_ms_to_cycles(run_ms) : UINT64_MAX;
	const double t0 = wall();
	unsigned next_ev = 0;
	bool client_gone = false;

	while (b.soc.cpu.cycles < end && !b.soc.stopped && !client_gone && !asked_to_stop) {
		uint64_t target = b.soc.cpu.cycles + slice;
		if (target > end)
			target = end;
		if (next_ev < n_events && events[next_ev].at < target)
			target = events[next_ev].at > b.soc.cpu.cycles ? events[next_ev].at : b.soc.cpu.cycles;
		hrc_run(&b.soc, target);
		dm32_tick(&b);
		while (next_ev < n_events && events[next_ev].at <= b.soc.cpu.cycles) {
			char action[sizeof events[0].action];
			memcpy(action, events[next_ev].action, sizeof action);
			next_ev++;
			if (!act(&b, action, b.soc.cpu.cycles))
				fprintf(stderr, "twin-dm32: action not understood or failed: %s\n", action);
			if (n_events > next_ev)   // "tap" added its release
				qsort(events + next_ev, n_events - next_ev, sizeof *events, by_time);
		}
#ifndef TWIN_NO_SOCKETS
		if (ctl_lfd >= 0) {
			char in[256];
			ssize_t n;
			if (ctl < 0 && (ctl = accept(ctl_lfd, NULL, NULL)) >= 0)
				ctl_len = 0;
			while (ctl >= 0 && (n = recv(ctl, in, sizeof in, MSG_DONTWAIT)) != -1) {
				if (n == 0) {
					close(ctl);
					ctl = -1;
					break;
				}
				for (ssize_t i = 0; i < n; i++) {
					if (in[i] != '\n') {
						if (ctl_len + 1 < sizeof ctl_line && in[i] != '\r')
							ctl_line[ctl_len++] = in[i];
						continue;
					}
					ctl_line[ctl_len] = 0;
					ctl_len = 0;
					FILE *out = fdopen(dup(ctl), "w");
					if (!out)
						continue;
					if (!strcmp(ctl_line, "report")) {
						report(out, &b, &tx, fw ? fw : progmem, wall() - t0);
					} else if (!strcmp(ctl_line, "quit")) {
						asked_to_stop = 1;
						fputs("ok\n", out);
					} else {
						bool ok = act(&b, ctl_line, b.soc.cpu.cycles);
						if (n_events > next_ev)   // with no event at all there is no array to point into
							qsort(events + next_ev, n_events - next_ev, sizeof *events, by_time);
						fputs(ok ? "ok\n" : "error\n", out);
					}
					fputs(".\n", out);
					fclose(out);
				}
			}
		}
		if (lfd >= 0) {
			if (cfd < 0) {
				cfd = accept(lfd, NULL, NULL);
				if (cfd >= 0) {
					int one = 1;
					fcntl(cfd, F_SETFL, fcntl(cfd, F_GETFL) | O_NONBLOCK);
					setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
					tx.sent = tx.len;   // a client sees only what is sent while it is connected
				}
			}
			if (cfd >= 0) {
				uint8_t buf[512];
				// Take host bytes only while the queue is short, so a large transfer is paced by the UART.
				if (b.soc.uart[0].in_len - b.soc.uart[0].in_pos < 64) {
					ssize_t n = read(cfd, buf, sizeof buf);
					if (n > 0) {
						hrc_uart_rx(&b.soc, 0, buf, (size_t)n);
					} else if (n == 0) {
						close(cfd);
						cfd = -1;
						client_gone = run_ms == 0;
					}
				}
				while (cfd >= 0 && tx.sent < tx.len) {
					ssize_t n = write(cfd, tx.data + tx.sent, tx.len - tx.sent);
					if (n <= 0)
						break;
					tx.sent += (size_t)n;
				}
			}
		}
		if (pty >= 0) {
			uint8_t buf[512];
			if (b.soc.uart[0].in_len - b.soc.uart[0].in_pos < 64) {
				ssize_t n = read(pty, buf, sizeof buf);
				if (n > 0)
					hrc_uart_rx(&b.soc, 0, buf, (size_t)n);
			}
			while (tx.sent < tx.len) {
				ssize_t n = write(pty, tx.data + tx.sent, tx.len - tx.sent);
				if (n <= 0)
					break;
				tx.sent += (size_t)n;
			}
			if (tx.len - tx.sent > 65536)   // nobody has read for a long while: the oldest bytes are lost
				tx.sent = tx.len - 65536;
		}
		if (lfd >= 0 || pty >= 0 || ctl_lfd >= 0) {
			// Keep pace with the clock on the wall: a tool on the other end has time-outs.
			double ahead = hrc_seconds(&b.soc) - (wall() - t0);
			if (ahead > 0.0005) {
				struct timespec ts = { 0, (long)(ahead * 1e9) > 5000000 ? 5000000 : (long)(ahead * 1e9) };
				nanosleep(&ts, NULL);
			}
		}
#endif
	}
	const double host_seconds = wall() - t0;

	if (shot)
		screenshot(&b, shot);
	if (flash_out)
		write_file(flash_out, b.nor.mem, b.nor.size);
	if (progmem_out)
		write_file(progmem_out, b.soc.flash, HRC_FLASH_SIZE);
	if (trace.f)
		fclose(trace.f);
	if (tx.log)
		fclose(tx.log);
	wav_sync(&wav_speaker);
	wav_sync(&wav_line);
	wav_sync(&wav_air);
	if (report_path) {
		FILE *f = fopen(report_path, "w");
		if (f) {
			report(f, &b, &tx, fw ? fw : progmem, host_seconds);
			fclose(f);
		} else {
			fprintf(stderr, "twin-dm32: %s: %s\n", report_path, strerror(errno));
		}
	}
	if (!quiet)
		report(stdout, &b, &tx, fw ? fw : progmem, host_seconds);
#ifndef TWIN_NO_SOCKETS
	if (cfd >= 0)
		close(cfd);
	if (lfd >= 0)
		close(lfd);
	if (pty >= 0) {
		close(pty);
		close(pty_slave);
		unlink(pty_link);
	}
	if (ctl >= 0)
		close(ctl);
	if (ctl_lfd >= 0)
		close(ctl_lfd);
#endif
	int status = b.soc.stopped ? 1 : 0;
	wav_close(&wav_speaker);
	wav_close(&wav_line);
	wav_close(&wav_air);
	free(mic.pcm);
	free(air.pcm);
	dm32_free(&b);
	free(tx.data);
	free(events);
	return status;
}
