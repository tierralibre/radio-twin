// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// The page's own part: the drawn radio and the bench beside it. The twin itself runs in worker.js; this file sends
// it what a hand does and shows what it posts back. A file the visitor loads is read here and handed to the worker:
// no request this page makes carries any of it.
"use strict";
const $ = (id) => document.getElementById(id);
const RATE = 8000;
const APP_MAX = 0x100000 - 0xC000, PROGMEM = 0x100000, DATA = 0x1000000;
const STATIONS = "144900000:-95,145012500:-88,145212500:-85,145375000:-100,145787500:-75,146100000:-60";

let worker = null, state = null, ready = false;
let start = null, builtin = null, standin = null;      // what the page starts with
let image = null;       // what runs: { name, fw, progmem, own }
let data = null;        // a data memory the visitor loaded: { name, bytes }

function act(action) {
	if (worker && ready) worker.postMessage({ t: "act", action });
}

// ---- keys: down while held, on the page and on the keyboard ----
const held = new Set();
function keyDown(name) {
	if (held.has(name)) return;
	held.add(name);
	document.querySelectorAll('[data-key="' + name + '"]').forEach((b) => b.classList.add("down"));
	act("press=" + name);
}
function keyUp(name) {
	if (!held.delete(name)) return;
	document.querySelectorAll('[data-key="' + name + '"]').forEach((b) => b.classList.remove("down"));
	act("release=" + name);
}
document.querySelectorAll("[data-key]").forEach((b) => {
	const name = b.dataset.key;
	b.addEventListener("pointerdown", (e) => { b.setPointerCapture(e.pointerId); keyDown(name); });
	b.addEventListener("pointerup", () => keyUp(name));
	b.addEventListener("pointercancel", () => keyUp(name));
	b.addEventListener("contextmenu", (e) => e.preventDefault());      // a long touch is a held key, not a menu
	// With the focus on a drawn key, Enter presses that key. Space stays PTT wherever the focus is on the radio.
	b.addEventListener("keydown", (e) => { if (e.key === "Enter") { e.preventDefault(); e.stopPropagation(); if (!e.repeat) keyDown(name); } });
	b.addEventListener("keyup", (e) => { if (e.key === "Enter") { e.preventDefault(); e.stopPropagation(); keyUp(name); } });
});
document.querySelectorAll("[data-do]").forEach((b) => b.addEventListener("click", () => act(b.dataset.do)));
const KEYBOARD = {
	"*": "star", "#": "hash", ArrowUp: "up", ArrowDown: "down", ArrowLeft: "left", ArrowRight: "right",
	Enter: "green", Escape: "red", " ": "ptt",
};
// A key stroke that belongs to a field, or that works one of the bench's own buttons, is not the radio's.
function typing(e) {
	const t = e.target;
	if (t instanceof HTMLInputElement || t instanceof HTMLSelectElement || t instanceof HTMLAnchorElement) return true;
	if (t instanceof HTMLElement && t.tagName === "SUMMARY") return true;
	return t instanceof HTMLButtonElement && !t.dataset.key && (e.key === " " || e.key === "Enter");
}
window.addEventListener("keydown", (e) => {
	if (typing(e) || e.metaKey || e.ctrlKey || e.altKey) return;
	if (e.key === "[" || e.key === "]") { act("turn=" + (e.key === "[" ? -1 : 1)); return; }
	const name = /^[0-9]$/.test(e.key) ? e.key : KEYBOARD[e.key];
	if (!name) return;
	e.preventDefault();
	if (!e.repeat) keyDown(name);
});
window.addEventListener("keyup", (e) => {
	const name = /^[0-9]$/.test(e.key) ? e.key : KEYBOARD[e.key];
	if (name) keyUp(name);
});
window.addEventListener("blur", () => [...held].forEach(keyUp));

$("power").addEventListener("click", () => act("knob=" + (state && state.power.knob === "on" ? "off" : "on")));

// ---- the signal at the antenna ----
let onAir = true;
function airSpec() {
	const mhz = parseFloat($("air-mhz").value.replace(",", "."));
	if (!(mhz >= 1 && mhz <= 2000)) return null;
	let spec = Math.round(mhz * 1e6) + "," + $("air-dbm").value;
	if ($("air-sound").value) spec += "," + $("air-sound").value;
	if ($("air-ctcss").value) spec += ",ctcss:" + $("air-ctcss").value;
	return spec;
}
function airAction() {
	if (!onAir) return "air=off";
	const spec = airSpec();
	return spec ? "air=" + spec : null;
}
function airSend() {
	const action = airAction();
	if (!action) { $("air-says").textContent = "Give the frequency in MHz, for example 145.500."; return false; }
	act(action);
	return true;
}
function airButton() {
	$("air-on").setAttribute("aria-pressed", onAir);
	$("air-on").textContent = onAir ? "Take it off the air" : "Put it on the air";
}
$("air-on").addEventListener("click", () => {
	onAir = !onAir;
	if (!airSend()) onAir = false;
	airButton();
});
$("air-dbm").addEventListener("input", () => { $("air-dbm-out").textContent = $("air-dbm").value + " dBm"; });
["air-mhz", "air-dbm", "air-sound", "air-ctcss"].forEach((id) => $(id).addEventListener("change", () => { if (onAir) airSend(); }));
$("air-match").addEventListener("click", () => {
	if (!state || !state.receiver.hz) return;
	$("air-mhz").value = (state.receiver.hz / 1e6).toFixed(4);
	if (onAir) airSend();
});
const stationsAction = () => "stations=" + ($("stations").checked ? STATIONS : "off");
$("stations").addEventListener("change", () => act(stationsAction()));

// ---- speaker and microphone ----
$("volume").addEventListener("input", () => { $("volume-out").textContent = $("volume").value + " %"; });
$("volume").addEventListener("change", () => act("volume=" + $("volume").value));
$("mic").addEventListener("change", () => act("mic=" + $("mic").value));

let audio = null, playAt = 0, listening = false;
// How the sound has gone since the page loaded: seconds handed to the output, and how often the output ran dry
const sound = { queued: 0, gaps: 0 };
$("listen").addEventListener("click", () => {
	listening = !listening;
	if (listening && !audio) audio = new (window.AudioContext || window.webkitAudioContext)();
	if (audio) listening ? audio.resume() : audio.suspend();
	playAt = 0;
	if (worker) worker.postMessage({ t: "listen", on: listening });
	$("listen").setAttribute("aria-pressed", listening);
	$("listen").textContent = listening ? "Stop listening" : "Listen";
});
// The radio's 8 kHz as a buffer the browser plays. One that refuses so low a rate gets it at its own rate.
function soundBuffer(pcm) {
	try {
		const buf = audio.createBuffer(1, pcm.length, RATE);
		const out = buf.getChannelData(0);
		for (let i = 0; i < pcm.length; i++) out[i] = pcm[i] / 32768;
		return buf;
	} catch (e) {
		const up = audio.sampleRate / RATE, n = Math.floor(pcm.length * up);
		const buf = audio.createBuffer(1, n, audio.sampleRate);
		const out = buf.getChannelData(0);
		for (let i = 0; i < n; i++) {
			const at = i / up, k = Math.floor(at), next = Math.min(k + 1, pcm.length - 1);
			out[i] = (pcm[k] + (pcm[next] - pcm[k]) * (at - k)) / 32768;
		}
		return buf;
	}
}
function play(pcm) {
	if (!listening || !audio || !pcm.length) return;
	let peak = 0;
	for (let i = 0; i < pcm.length; i++) peak = Math.max(peak, Math.abs(pcm[i]));
	const src = audio.createBufferSource();
	src.buffer = soundBuffer(pcm);
	src.connect(audio.destination);
	if (playAt < audio.currentTime + 0.05) {    // new, or fell behind
		if (playAt) sound.gaps++;
		playAt = audio.currentTime + 0.2;
	}
	src.start(playAt);
	playAt += pcm.length / RATE;
	sound.queued += pcm.length / RATE;
	$("spk-meter").style.width = Math.min(100, Math.round(100 * Math.sqrt(peak / 32768))) + "%";
}

// ---- what the twin shows ----
const lcd = $("lcd").getContext("2d");
function mhz(hz) { return (hz / 1e6).toFixed(4) + " MHz"; }
function clock(s) {
	const h = Math.floor(s / 3600), m = Math.floor(s / 60) % 60, sec = Math.floor(s) % 60;
	return (h ? h + ":" : "") + String(m).padStart(h ? 2 : 1, "0") + ":" + String(sec).padStart(2, "0");
}
const AMPLIFIER = { vhf: "VHF", uhf: "UHF", both: "VHF and UHF" };
const NEVER = {
	amplifier_without_carrier: "drove an amplifier with no carrier", wrong_band: "drove the other band's amplifier",
	out_of_band: "sent outside the bands", receive_amplifier_on: "left a receive amplifier on while sending",
	rf_chip_tone_on_top: "left the RF chip's own tone on",
};
function show(s) {
	const on = s.power.on;
	$("clock").textContent = s.stopped ? "The twin has stopped" :
		"Running, " + clock(s.seconds) + " on its own clock" + (s.speed < 0.9 ? ", at " + Math.round(100 * s.speed) + " % of real speed on this device" : "");
	$("power").setAttribute("aria-pressed", s.power.knob === "on");
	$("power").textContent = s.power.knob === "on" ? "on" : "off";
	$("led").dataset.now = s.led;
	$("led").setAttribute("aria-label", "Light: " + s.led);
	$("radio").classList.toggle("lit", !!s.key_backlight);
	$("screen").classList.remove("wait");
	$("off-note").textContent = "The radio is off. Turn the power knob.";
	$("screen").classList.toggle("off", !on);
	$("lcd").classList.toggle("dark", !on || !s.display.on);
	$("lcd").classList.toggle("dim", on && !s.display.backlight);

	const rx = s.receiver;
	$("now-rx").textContent = !on ? "nothing: the radio is off" :
		rx.state === "0xbff1" ? mhz(rx.hz) + (rx.locked ? "" : ", not locked yet") :
		rx.state === "0xc1fe" ? "nothing: the radio is sending on " + mhz(rx.hz) : "nothing: the receiver is asleep";
	const tx = s.tx;
	$("now-tx").textContent = !on ? "nothing: the radio is off" :
		tx.on_air ? mhz(tx.hz) + " through the " + (AMPLIFIER[tx.amplifier] || tx.amplifier) + " amplifier, at drive " + tx.drive + " of 4095" +
			(tx.ctcss_hz ? ", with CTCSS " + tx.ctcss_hz.toFixed(1) + " Hz" : "") :
		tx.amplifier !== "off" ? "no carrier, yet an amplifier is driven" :
		tx.keyups ? "nothing now. " + tx.keyups + (tx.keyups === 1 ? " over" : " overs") + " so far, the last " + (tx.last_ms / 1000).toFixed(1) + " s long" :
		"nothing yet";
	$("now-led").textContent = { off: "off", green: "green: the radio receives", red: "red: the radio sends", yellow: "yellow" }[s.led] || s.led;
	$("now-spk").textContent = !s.speaker.amp ? "silent: the amplifier is off" :
		s.speaker.source === "rf chip" ? "plays what the receiver hears" : "plays the radio's own sounds";
	$("now-work").textContent = (s.instructions / 1e6).toFixed(0) + " million instructions of the firmware so far";
	// How the twin itself says the radio came up, not what this page asked for
	$("now-boot").textContent = s.started === "rom" ?
		"through the chip's boot ROM" + (s.loader_starts ? ", then the radio's loader" : ": the loader has not run yet") :
		"at the application, as a loader leaves the radio";
	$("now-rf").textContent = s.rf === "classic" ? "classic, as in earlier radios" : s.rf === "newer" ? "newer, as in radios shipped with firmware 050" : s.rf;
	$("spk-says").textContent = listening || !s.speaker.amp ? "" : "The radio is playing something. Press Listen to hear it.";
	if (!listening) $("spk-meter").style.width = "0";

	const a = s.air;
	$("air-says").textContent = !a.carrier ? "Nothing is on the air." :
		a.heard ? "The radio hears the signal, at " + a.sinad_db + " dB SINAD." + (s.speaker.amp && s.speaker.source === "rf chip" ? " The squelch is open." : " The squelch stays shut.") :
		!on ? "On the air, but the radio is off." :
		"On the air at " + mhz(a.hz) + ". The radio does not hear the signal: the receiver is on " + mhz(rx.hz) + ".";

	const t = s.trouble;
	const never = Object.keys(NEVER).filter((k) => tx.never[k]);
	const bad = s.stopped || t.exceptions || t.unmapped || never.length;
	$("trouble").hidden = !bad;
	if (bad) $("trouble").textContent =
		(s.stopped ? "The twin stopped: " + (s.why || "no reason given") + ". " : "") +
		(t.exceptions || t.unmapped ? "The firmware did something a radio would not take: " + t.exceptions + " CPU exceptions, " +
			t.unmapped + " accesses to addresses where nothing answers. " : "") +
		(never.length ? "While sending, the firmware " + never.map((k) => NEVER[k]).join(", ") + ": a radio must never do that. " : "") +
		(image && image.own ? "A file that is not firmware for this radio ends like this." : "");
}

// ---- starting the twin, and the firmware ----
function waiting(text) {
	$("screen").classList.remove("off");
	$("screen").classList.add("wait");
	$("lcd").classList.add("dark");
	$("off-note").textContent = text;
}
function fail(text) {
	ready = false;
	$("clock").textContent = "The twin is not running";
	$("trouble").hidden = false;
	$("trouble").textContent = text;
	waiting("No radio to show.");
}
function describe() {
	const built = image && !image.own;
	$("fw-name").textContent = !image ? "nothing yet" :
		built ? "Radio Twin firmware, built in (" + image.bytes.toLocaleString("en-US") + " bytes)" :
		image.name + " (" + image.bytes.toLocaleString("en-US") + " bytes), " +
			(image.progmem ? "a whole program memory" : "an application image");
	const src = $("fw-source");
	src.textContent = "";
	if (built && start.firmware.source) {
		const m = /^(https:\/\/github\.com\/[\w.-]+\/[\w.-]+)(?: at )?(.*)$/.exec(start.firmware.source);
		if (m) {
			const link = document.createElement("a");
			link.href = m[1];
			link.rel = "noopener";
			link.textContent = m[1].replace("https://", "");
			src.append(link, m[2] ? ", commit " + m[2] : "");
		} else {
			src.textContent = start.firmware.source;
		}
	} else {
		src.textContent = built ? "this project" : image ? "a file from this device" : "-";
	}
	$("fw-builtin").hidden = !image || !image.own || !builtin;
	$("data-says").textContent = data ? data.name + ", from this device" : "Invented calibration, nothing else";
	$("data-more").hidden = !data;
}
function boot() {
	if (worker) worker.terminate();
	worker = null;
	ready = false;
	state = null;
	held.clear();
	document.querySelectorAll(".down").forEach((b) => b.classList.remove("down"));
	$("trouble").hidden = true;
	describe();
	if (!image) {
		$("clock").textContent = "No firmware yet";
		waiting("Load a firmware file to start the radio.");
		return;
	}
	$("clock").textContent = "Starting the radio";
	waiting("Starting.");
	const first = ["volume=" + $("volume").value, "mic=" + $("mic").value, stationsAction()];
	const air = airAction();
	if (air) first.push(air);
	// The worker gets copies: the page keeps the originals for the next restart
	const fw = image.fw ? image.fw.slice(0) : null, progmem = image.progmem ? image.progmem.slice(0) : null;
	const flash = (data ? data.bytes : standin.buffer).slice(0);
	worker = new Worker("worker.js");
	worker.onerror = () => fail("This browser could not start the twin. A current Chrome, Edge, Firefox or Safari runs this page.");
	worker.onmessage = (e) => {
		const m = e.data;
		if (m.t === "ready") {
			ready = true;
			worker.postMessage({ t: "listen", on: listening });
		} else if (m.t === "failed") {
			fail(m.why);
		} else if (m.t === "state") {
			state = m.state;
			show(state);
		} else if (m.t === "frame") {
			lcd.putImageData(new ImageData(new Uint8ClampedArray(m.rgba), 240, 320), 0, 0);
		} else if (m.t === "audio") {
			play(new Int16Array(m.pcm));
		} else if (m.t === "saved") {
			const link = document.createElement("a");
			link.href = URL.createObjectURL(new Blob([m.flash], { type: "application/octet-stream" }));
			link.download = "radio-twin-data-memory.bin";
			link.click();
			setTimeout(() => URL.revokeObjectURL(link.href), 10000);
		}
	};
	worker.postMessage({ t: "boot", fw, progmem, flash, rf: $("rf").value, rom: !!progmem, first },
		[fw, progmem, flash].filter(Boolean));
}

async function take(file) {
	const n = file.size, bytes = n.toLocaleString("en-US");
	if (n !== DATA && n !== PROGMEM && !(n >= 4096 && n <= APP_MAX)) {
		$("fw-says").textContent = file.name + " is " + bytes + " bytes, which is none of the three kinds of file this twin takes. " +
			"Open the list below for the sizes.";
		return;
	}
	const buffer = await file.arrayBuffer();
	if (n === DATA) {
		data = { name: file.name, bytes: buffer };
		$("fw-says").textContent = "The twin now starts with " + file.name + " as its data memory. The file stays in this browser.";
	} else {
		image = { name: file.name, bytes: n, own: true, fw: n === PROGMEM ? null : buffer, progmem: n === PROGMEM ? buffer : null };
		$("fw-says").textContent = "Running " + file.name + ". The file stays in this browser.";
	}
	boot();
}
$("fw-load").addEventListener("click", () => $("fw-file").click());
$("fw-file").addEventListener("change", () => {
	if ($("fw-file").files.length) take($("fw-file").files[0]);
	$("fw-file").value = "";
});
$("fw-restart").addEventListener("click", boot);
$("fw-builtin").addEventListener("click", () => {
	image = { name: "built in", bytes: builtin.byteLength, own: false, fw: builtin, progmem: null };
	$("fw-says").textContent = "Back on the built-in firmware.";
	boot();
});
$("rf").addEventListener("change", boot);
$("data-builtin").addEventListener("click", () => {
	data = null;
	$("fw-says").textContent = "The twin starts with the invented calibration again.";
	boot();
});
$("data-save").addEventListener("click", () => { if (worker && ready) worker.postMessage({ t: "save" }); });
// A file dropped anywhere on the page
const bench = document.querySelector(".bench");
window.addEventListener("dragover", (e) => { e.preventDefault(); bench.classList.add("dropping"); });
window.addEventListener("dragleave", () => bench.classList.remove("dropping"));
window.addEventListener("drop", (e) => {
	e.preventDefault();
	bench.classList.remove("dropping");
	if (e.dataTransfer.files.length) take(e.dataTransfer.files[0]);
});

(async () => {
	try {
		start = await (await fetch("start.json")).json();
		const page = new Uint8Array(await (await fetch("standin-calibration.bin")).arrayBuffer());
		standin = new Uint8Array(start.calibration_page_at + page.length).fill(0xFF);
		standin.set(page, start.calibration_page_at);
		if (start.firmware) {
			builtin = await (await fetch(start.firmware.file)).arrayBuffer();
			image = { name: "built in", bytes: builtin.byteLength, own: false, fw: builtin, progmem: null };
		}
	} catch (e) {
		fail("This page could not fetch its own files. Reload the page to try again.");
		return;
	}
	airButton();
	boot();
})();
