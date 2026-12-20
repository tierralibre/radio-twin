// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// Runs the twin (twin.js, twin.wasm) for the page, off the page's own thread: keeps the radio's clock in step with
// the clock on the wall, passes on what a hand does, and posts what the radio shows, says and plays.
//
// The page sends:  { t: "boot", fw, progmem, flash, rf, rom, first: [actions] }   once; the images as ArrayBuffers
//                  { t: "act", action }                                           a hand on the radio, or the bench
//                  { t: "listen", on }                                            whether to post the speaker's sound
//                  { t: "save" }                                                  asks for the data flash as it is now
// and gets back:   { t: "ready" } or { t: "failed", why }
//                  { t: "state", state }      ten times a second
//                  { t: "frame", rgba }       when the firmware has drawn: 240 x 320 x 4 bytes
//                  { t: "audio", pcm }        Int16Array, 8 kHz, while listening
//                  { t: "saved", flash }
"use strict";
importScripts("twin.js");

const KEY = "(green|red|up|down|left|right|[0-9]|star|hash|sk1|sk2|ptt)";
const SOUND = "tone:[0-9]{2,4}:[0-9]{1,5}";
// What the page may ask of the twin: what a hand could do to a radio, and the signals around it. No action that
// names a file.
const ALLOWED = [
	"(press|release)=" + KEY,
	"knob=(on|off)",
	"battery=(in|out)",
	"turn=-?[1-9]",
	"volume=(100|[0-9]{1,2})",
	"mic=(off|" + SOUND + ")",
	"air=(off|[0-9]{6,10},-?[0-9]{1,3}(," + SOUND + ")?(,ctcss:[0-9]{2,3}(\\.[0-9])?)?)",
	"stations=(off|[0-9]{6,10}:-?[0-9]{1,3}(,[0-9]{6,10}:-?[0-9]{1,3}){0,15})",
].map((p) => new RegExp("^(?:" + p + ")$"));
const allowed = (a) => typeof a === "string" && ALLOWED.some((p) => p.test(a));

const TAP_MS = 150;         // a key stays down at least this long on the radio's clock, however short the touch
const BEHIND_MS = 250;      // a device that cannot keep up owes at most this much; the rest is let go
const STEP_MS = 40;         // the most of the radio's time run in one go, so that a hand is never kept waiting long

let M = null, base = null, listening = false, lastFrame = -1, lastState = 0, lastShot = 0;
let speedFrom = 0, speedMs = 0, speed = 1;
const downAt = new Map();

const act = (action) => M.ccall("tw_act", "number", ["string"], [action]) === 1;

function hand(action) {
	if (!allowed(action)) return false;
	const m = /^(press|release)=(.+)$/.exec(action);
	if (!m) return act(action);
	if (m[1] === "press") {
		downAt.set(m[2], M._tw_ms());
		return act(action);
	}
	// A release that comes too soon after its press is put off: the firmware reads the keys every few milliseconds
	// of its own time, and a touch can be shorter than that on a device that runs the radio slowly.
	const since = M._tw_ms() - (downAt.get(m[2]) || 0);
	downAt.delete(m[2]);
	if (since >= TAP_MS) return act(action);
	return M.ccall("tw_at", "number", ["number", "string"], [M._tw_ms() + TAP_MS - since, action]) === 1;
}

function state() {
	const r = JSON.parse(M.UTF8ToString(M._tw_report()));
	const a = r.audio;
	return {
		seconds: r.virtual_seconds, stopped: r.stopped, why: r.stop_reason, power: r.power, stage: r.boot.stage, led: r.leds.now,
		started: r.boot.mode, loader_starts: r.boot.loader.starts, rf: r.rf_chip.section,
		display: { on: r.display.on && !r.display.sleeping, backlight: r.display.backlight, frame: r.display.pixels_written },
		key_backlight: r.pins.key_backlight,
		receiver: { hz: r.rf_chip.frequency_hz, locked: r.rf_chip.locked, state: r.rf_chip.state },
		air: r.air, speaker: a.speaker, mic: a.mic, samples: a.samples,
		tx: { on_air: r.tx.on_air, amplifier: r.tx.amplifier, hz: r.tx.hz, drive: r.tx.drive, keyups: r.tx.keyups,
		      last_ms: r.tx.last.ms, ctcss_hz: r.tx.fm.ctcss_hz, never: r.tx.never },
		trouble: { exceptions: Object.values(r.exceptions).reduce((x, y) => x + y, 0), unmapped: r.unmapped_accesses },
		instructions: r.instructions, speed,
	};
}

function frame() {
	const p = M._tw_screen();
	const rgba = M.HEAPU8.slice(p, p + 240 * 320 * 4);
	postMessage({ t: "frame", rgba: rgba.buffer }, [rgba.buffer]);
}

function tick() {
	const now = performance.now();
	if (base === null) { base = now - M._tw_ms(); speedFrom = now; }
	let owed = now - base - M._tw_ms();
	if (owed > BEHIND_MS) { base += owed - BEHIND_MS; owed = BEHIND_MS; }
	if (owed >= 1 && !M._tw_stopped()) {
		const before = M._tw_ms();
		M._tw_run(Math.min(Math.floor(owed), STEP_MS));
		speedMs += M._tw_ms() - before;
	}
	const n = M._tw_audio();
	if (n && listening) {
		const first = M._tw_audio_ptr() >> 1;
		const pcm = M.HEAP16.slice(first, first + n);
		postMessage({ t: "audio", pcm: pcm.buffer }, [pcm.buffer]);
	}
	const drawn = M._tw_frame();
	if ((drawn !== lastFrame && now - lastShot > 30) || now - lastShot > 2000) {
		lastFrame = drawn;
		lastShot = now;
		frame();
	}
	if (now - speedFrom >= 1000) {
		speed = speedMs / (now - speedFrom);
		speedFrom = now;
		speedMs = 0;
	}
	if (now - lastState >= 100) {
		lastState = now;
		postMessage({ t: "state", state: state() });
	}
	setTimeout(tick, 4);
}

const WHY = ["", "The twin was started twice.", "This device has too little memory for the twin.",
	"The file is not a 1 MB program memory image.", "The firmware file does not fit the radio's application area.",
	"The data memory file is larger than the radio's 16 MB.", "No firmware was given."];

async function boot(m) {
	try {
		M = await createTwin({ print: () => {}, printErr: () => {} });
	} catch (e) {
		postMessage({ t: "failed", why: "This browser could not start the twin: " + e.message });
		return;
	}
	const put = (name, buffer) => { if (buffer) M.FS.writeFile(name, new Uint8Array(buffer)); return buffer ? name : ""; };
	const code = M.ccall("tw_boot", "number", ["string", "string", "string", "number", "number"],
		[put("/fw.bin", m.fw), put("/progmem.bin", m.progmem), put("/flash.bin", m.flash), m.rf === "classic" ? 0 : 1, m.rom ? 1 : 0]);
	if (code) {
		postMessage({ t: "failed", why: WHY[code] || "The twin did not start." });
		return;
	}
	for (const name of ["/fw.bin", "/progmem.bin", "/flash.bin"]) { try { M.FS.unlink(name); } catch (e) { /* not given */ } }
	(m.first || []).forEach(hand);
	M._tw_start(1);
	postMessage({ t: "ready" });
	tick();
}

onmessage = (e) => {
	const m = e.data;
	if (m.t === "boot") boot(m);
	else if (!M) return;
	else if (m.t === "act") hand(m.action);
	else if (m.t === "listen") listening = !!m.on;
	else if (m.t === "save") {
		if (act("flash-out=/flash_out.bin")) {
			const flash = M.FS.readFile("/flash_out.bin");
			M.FS.unlink("/flash_out.bin");
			postMessage({ t: "saved", flash: flash.buffer }, [flash.buffer]);
		}
	}
};
