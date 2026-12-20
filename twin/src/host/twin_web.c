// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// The twin for a web page: the model of twin-dm32, built to WebAssembly and stepped by the page (or by Node) instead
// of running to an end by itself. Nothing of the model is written again here: this file takes twin_dm32.c whole,
// with its actions, its sounds and its report, and puts a handful of calls around them.
//
//   tw_boot      once: the images are files in the module's own in-memory file system
//   tw_start     power arrives, with the power knob on or off. What twin-dm32 sets up before its run starts (a
//                recording from the first sample on, a signal on the air) is set up between the two, with tw_act
//   tw_at        queue an action for a time on the radio's clock, as --at does
//   tw_run       run the radio on by some milliseconds of its own time (the page: paced to the clock on the wall)
//   tw_run_to    run to a time on its clock and stop exactly there, as --run-ms does
//   tw_act       an action now: every ACTION twin_dm32.c lists
//   tw_report    the report as JSON
//   tw_screen    the display as 240 x 320 RGBA
//   tw_frame     a number that changes when the firmware has written pixels
//   tw_audio     what the speaker gave since the last call
//
// A run stepped in whole milliseconds does what twin-dm32 does with the same images and the same actions, cycle for
// cycle: tools/web_check.py holds the two against each other.

#define TWIN_NO_SOCKETS
#define main twin_dm32_main
// Without sockets, three of main's socket handles are never read. The build of twin-dm32 itself has them in use and
// keeps the warning.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#include "twin_dm32.c"
#pragma GCC diagnostic pop
#undef main

#include <emscripten.h>

#define WEB_AUDIO 16000u          // two seconds of the speaker, for a page that falls behind

static dm32_t web;
static tx_sink_t web_tx;
static bool web_made, web_up;      // the radio exists; it has power
static unsigned web_next_ev;
static char web_name[80] = "none";
static uint8_t web_rgba[ST7789_W * ST7789_H * 4];
static int16_t web_pcm[WEB_AUDIO];
static unsigned web_pcm_len;
static uint64_t web_pcm_lost;
static char *web_report;

static void web_audio_sink(void *ctx, int16_t line_out, int16_t speaker)
{
	audio_sink(ctx, line_out, speaker);      // the WAV files, when an action opened one
	if (web_pcm_len < WEB_AUDIO)
		web_pcm[web_pcm_len++] = speaker;
	else
		web_pcm_lost++;
}

// Makes the radio. fw: an application image; progmem: a whole 1 MB program flash; flash: the data flash (each a
// path, or empty). Returns 0, or what was wrong: 1 started already, 2 no memory, 3 the program flash image,
// 4 the application image, 5 the data flash image, 6 neither image given.
EMSCRIPTEN_KEEPALIVE int tw_boot(const char *fw, const char *progmem, const char *flash, int newer_rf, int boot_rom)
{
	size_t len;

	if (web_made)
		return 1;
	if (!*fw && !*progmem)
		return 6;
	if (!dm32_init(&web, newer_rf ? FD6818_NEWER : FD6818_CLASSIC))
		return 2;
	if (*progmem) {
		uint8_t *all = read_file(progmem, &len);
		if (!all || len != HRC_FLASH_SIZE) {
			free(all);
			return 3;
		}
		memcpy(web.soc.flash, all, len);
		free(all);
		web.soc.entry = DM32_APP_BASE;
	}
	if (*fw) {
		uint8_t *image = read_file(fw, &len);
		if (!image || !hrc_load_program(&web.soc, DM32_APP_BASE, image, len, DM32_APP_BASE)) {
			free(image);
			return 4;
		}
		free(image);
	}
	if (*flash) {
		uint8_t *data = read_file(flash, &len);
		if (!data || len > DM32_DATA_FLASH) {
			free(data);
			return 5;
		}
		memcpy(web.nor.mem, data, len);
		free(data);
	}
	snprintf(web_name, sizeof web_name, "%s", *fw ? fw : progmem);
	web.gps.fitted = true;                    // as twin-dm32 without --gps: fitted, no fix
	web_tx.soc = &web.soc;
	web.sink_ctx = &web_tx;
	web.uart0_tx = sink_put;
	web.audio_sink = web_audio_sink;
	web.tx_sink = tx_sink;
	web.mic_source = mic_fill;
	web.volume = 100;
	the_board = &web;
	web.air_source = air_sample;
	sound_clear(&air, 0);
	sound_set(&mic, "off", 0);
	web.soc.insn_cycles = 2;
	web.soc.boot_mode = boot_rom ? HRC_BOOT_ROM : HRC_BOOT_APP;
	web_made = true;
	return 0;
}

// Power arrives. knob_on 0: the radio starts switched off, as with --knob off; the action knob=on switches it on.
EMSCRIPTEN_KEEPALIVE int tw_start(int knob_on)
{
	if (!web_made || web_up)
		return 0;
	web.knob_off = !knob_on;
	if (knob_on)
		dm32_power_on(&web);
	web_up = true;
	return 1;
}

// Queues an action for `ms` on the radio's clock (counted from power-on), as --at MS:ACTION does.
EMSCRIPTEN_KEEPALIVE int tw_at(double ms, const char *action)
{
	if (!web_made || !add_event((uint64_t)(ms * (HRC_CPU_HZ / 1000.0)), action))
		return 0;
	qsort(events + web_next_ev, n_events - web_next_ev, sizeof *events, by_time);
	return 1;
}

// twin-dm32's own loop. cut: stop exactly at `end`, as its --run-ms does; otherwise the millisecond in progress is
// run whole, so that it does not matter in how many calls a stretch of time is run.
static void web_run(uint64_t end, bool cut)
{
	const uint64_t slice = hrc_ms_to_cycles(1);

	while (web.soc.cpu.cycles < end && !web.soc.stopped) {
		uint64_t target = web.soc.cpu.cycles + slice;
		if (cut && target > end)
			target = end;
		if (web_next_ev < n_events && events[web_next_ev].at < target)
			target = events[web_next_ev].at > web.soc.cpu.cycles ? events[web_next_ev].at : web.soc.cpu.cycles;
		hrc_run(&web.soc, target);
		dm32_tick(&web);
		while (web_next_ev < n_events && events[web_next_ev].at <= web.soc.cpu.cycles) {
			char action[sizeof events[0].action];
			memcpy(action, events[web_next_ev].action, sizeof action);
			web_next_ev++;
			if (!act(&web, action, web.soc.cpu.cycles))
				fprintf(stderr, "twin: action not understood or failed: %s\n", action);
			if (n_events > web_next_ev)   // "tap" added its release
				qsort(events + web_next_ev, n_events - web_next_ev, sizeof *events, by_time);
		}
	}
	if (web_next_ev && web_next_ev == n_events)      // a page runs for hours: the list starts over when it is done
		n_events = web_next_ev = 0;
	if (web_tx.len > (1u << 20))                     // and what the radio sent on its cable is kept to a megabyte
		web_tx.len = 0;
}

EMSCRIPTEN_KEEPALIVE void tw_run(unsigned ms)
{
	if (web_up)
		web_run(web.soc.cpu.cycles + hrc_ms_to_cycles(ms), false);
}

EMSCRIPTEN_KEEPALIVE void tw_run_to(double ms)
{
	if (web_up)
		web_run((uint64_t)(ms * (HRC_CPU_HZ / 1000.0)), true);
}

// One action, now. Returns 1 when it was understood and done.
EMSCRIPTEN_KEEPALIVE int tw_act(const char *action)
{
	if (!web_made || !act(&web, action, web.soc.cpu.cycles))
		return 0;
	if (n_events > web_next_ev)
		qsort(events + web_next_ev, n_events - web_next_ev, sizeof *events, by_time);
	return 1;
}

EMSCRIPTEN_KEEPALIVE double tw_ms(void)
{
	return web_up ? (double)web.soc.cpu.cycles / (HRC_CPU_HZ / 1000.0) : 0.0;
}

EMSCRIPTEN_KEEPALIVE int tw_stopped(void)
{
	return web_up && web.soc.stopped;
}

// The report twin-dm32 writes, as text that stays valid until the next call. Empty before tw_boot.
EMSCRIPTEN_KEEPALIVE const char *tw_report(void)
{
	size_t len = 0;
	FILE *f;

	free(web_report);
	web_report = NULL;
	if (!web_made || !(f = open_memstream(&web_report, &len)))
		return "";
	report(f, &web, &web_tx, web_name, 0.0);
	fclose(f);
	return web_report ? web_report : "";
}

// The display as a viewer sees it: 240 x 320, four bytes a pixel (red, green, blue, 255).
EMSCRIPTEN_KEEPALIVE const uint8_t *tw_screen(void)
{
	static uint8_t rgb[ST7789_W * ST7789_H * 3];

	if (web_made)
		dm32_screen(&web, rgb);
	for (unsigned i = 0; i < ST7789_W * ST7789_H; i++) {
		web_rgba[4 * i] = rgb[3 * i];
		web_rgba[4 * i + 1] = rgb[3 * i + 1];
		web_rgba[4 * i + 2] = rgb[3 * i + 2];
		web_rgba[4 * i + 3] = 255;
	}
	return web_rgba;
}

// Changes whenever the firmware has written to the display.
EMSCRIPTEN_KEEPALIVE double tw_frame(void)
{
	return web_up ? (double)web.lcd.pixels : 0.0;
}

// What the speaker gave since the last call: 8 kHz, 16 bits. Returns the number of samples at tw_audio_ptr(); they
// stay there until the radio is run on.
EMSCRIPTEN_KEEPALIVE unsigned tw_audio(void)
{
	unsigned n = web_pcm_len;

	web_pcm_len = 0;
	return n;
}

EMSCRIPTEN_KEEPALIVE const int16_t *tw_audio_ptr(void)
{
	return web_pcm;
}

// Samples the page was too slow to fetch.
EMSCRIPTEN_KEEPALIVE double tw_audio_lost(void)
{
	return (double)web_pcm_lost;
}
