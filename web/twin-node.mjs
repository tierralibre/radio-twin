#!/usr/bin/env node
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Radio Twin Authors
//
// The WebAssembly twin run by Node: the very build the web page runs (dist/twin.js, dist/twin.wasm), with the part
// of twin-dm32's command line that makes sense without sockets. For the checks that hold the two builds against
// each other, and for a computer that has Node but no C compiler.
//
//   twin-node.mjs --fw IMAGE.bin | --progmem FLASH.bin [--boot app|rom] [--knob on|off] [--flash FILE]
//                 [--rf classic|newer] [--run-ms N] [--at MS:ACTION]... [--chunk MS] [--report FILE.json] [--shot FILE.png]
//                 [--rgba FILE] [--audio-raw FILE] [--flash-out FILE] [--progmem-out FILE] [--dist DIR]
//                 [--audio-out FILE.wav] [--lineout-out FILE.wav] [--air-out FILE.wav]
//
//   --chunk MS        run in calls of MS milliseconds, as a page does, instead of one call (the result is the same)
//   --rgba FILE       the display at the end as the page gets it: 240 x 320 x 4 bytes
//   --audio-raw FILE  what the speaker gave, as the page gets it: 8 kHz, 16 bits, little endian (needs --chunk of
//                     at most 2000: the model keeps two seconds for a page that falls behind)
//   An action that names a file (shot=, flash-out=, progmem-out=, audio-out=, lineout-out=, air-out=) writes that
//   file here when the run has ended. mic= and air= take tones, not sound files.
//
// Exit status as twin-dm32: 0 ran to the end, 1 stopped early, 2 bad arguments or files.

import fs from "node:fs";
import path from "node:path";
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const opt = { rf: "newer", boot: "app", knob: "on", "run-ms": "3000", dist: path.join(here, "dist") };
const at = [];
const argv = process.argv.slice(2);
for (let i = 0; i < argv.length; i += 2) {
	const name = argv[i].replace(/^--/, ""), value = argv[i + 1];
	if (!argv[i].startsWith("--") || value === undefined) usage();
	if (name === "at") at.push(value);
	else opt[name] = value;
}
function usage() {
	process.stderr.write("usage: twin-node.mjs --fw IMAGE.bin | --progmem FLASH.bin [--boot app|rom] [--flash FILE] " +
		"[--rf classic|newer] [--run-ms N] [--at MS:ACTION]... [--chunk MS] [--report FILE.json] [--shot FILE.png]\n" +
		"(the head of this file lists every option)\n");
	process.exit(2);
}
if (!opt.fw && !opt.progmem) usage();
if (!["classic", "newer"].includes(opt.rf) || !["app", "rom"].includes(opt.boot) || !["on", "off"].includes(opt.knob)) usage();

const require = createRequire(import.meta.url);
const createTwin = require(path.join(path.resolve(opt.dist), "twin.js"));
const M = await createTwin({ print: () => {}, printErr: (s) => process.stderr.write(s + "\n") });
const call = (name, ret, types, args) => M.ccall(name, ret, types, args);

function put(host, inside) {
	if (!host) return "";
	try {
		M.FS.writeFile(inside, fs.readFileSync(host));
	} catch (e) {
		process.stderr.write("twin-node: " + host + ": " + e.message + "\n");
		process.exit(2);
	}
	return inside;
}
// Files the run writes: made inside the module's own file system, copied out at the end
const outputs = [];
function inside(host) {
	const name = "/out_" + outputs.length + path.extname(host);
	outputs.push([name, host]);
	return name;
}
const FILE_ACTION = /^(shot|flash-out|progmem-out|audio-out|lineout-out|air-out)=(.+)$/;
function rewrite(action) {
	const m = FILE_ACTION.exec(action);
	return m ? m[1] + "=" + inside(m[2]) : action;
}

const code = call("tw_boot", "number", ["string", "string", "string", "number", "number"],
	[put(opt.fw, "/fw.bin"), put(opt.progmem, "/progmem.bin"), put(opt.flash, "/flash.bin"),
	 opt.rf === "newer" ? 1 : 0, opt.boot === "rom" ? 1 : 0]);
if (code) {
	process.stderr.write("twin-node: the twin did not start: " +
		["", "started already", "out of memory", "not a 1 MB program flash image", "does not fit the application area",
		 "not a data flash image", "no image"][code] + "\n");
	process.exit(2);
}
for (const entry of at) {
	const colon = entry.indexOf(":");
	const ms = Number(entry.slice(0, colon));
	if (colon < 1 || !Number.isFinite(ms) || !call("tw_at", "number", ["number", "string"], [ms, rewrite(entry.slice(colon + 1))])) usage();
}

// The recordings twin-dm32 opens before the run
for (const kind of ["audio-out", "lineout-out", "air-out"]) {
	if (opt[kind] && !call("tw_act", "number", ["string"], [kind + "=" + inside(opt[kind])])) usage();
}
M._tw_start(opt.knob === "on" ? 1 : 0);
const end = Number(opt["run-ms"]), chunk = Number(opt.chunk || 0);
const pcm = [];
function audio() {
	const n = M._tw_audio();
	if (n) {
		const first = M._tw_audio_ptr() >> 1;
		pcm.push(Buffer.from(new Uint8Array(new Int16Array(M.HEAP16.subarray(first, first + n)).buffer)));
	}
}
if (chunk > 0) {
	// Whole calls while a whole call and the millisecond it may run over still end before the end, then the rest
	while (M._tw_ms() + chunk + 2 < end && !M._tw_stopped()) {
		M._tw_run(chunk);
		audio();
	}
}
M._tw_run_to(end);
audio();

if (opt.shot) call("tw_act", "number", ["string"], ["shot=" + inside(opt.shot)]);
if (opt["flash-out"]) call("tw_act", "number", ["string"], ["flash-out=" + inside(opt["flash-out"])]);
if (opt["progmem-out"]) call("tw_act", "number", ["string"], ["progmem-out=" + inside(opt["progmem-out"])]);
if (opt.report) fs.writeFileSync(opt.report, M.UTF8ToString(M._tw_report()));
// Closing the recordings makes their files whole
for (const kind of ["audio-out", "lineout-out", "air-out"]) call("tw_act", "number", ["string"], [kind + "="]);
if (opt.rgba) {
	const p = M._tw_screen();
	fs.writeFileSync(opt.rgba, Buffer.from(M.HEAPU8.subarray(p, p + 240 * 320 * 4)));
}
if (opt["audio-raw"]) {
	fs.writeFileSync(opt["audio-raw"], Buffer.concat(pcm));
	if (M._tw_audio_lost()) process.stderr.write("twin-node: " + M._tw_audio_lost() + " samples of sound were lost: give --chunk 2000 or less\n");
}
for (const [name, host] of outputs) {
	try {
		fs.writeFileSync(host, M.FS.readFile(name));
	} catch (e) {
		process.stderr.write("twin-node: " + host + " was not written: " + e.message + "\n");
	}
}
process.exit(M._tw_stopped() ? 1 : 0);
