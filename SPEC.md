<!-- SPDX-License-Identifier: MIT -->

# Radio Twin: spec

The working spec of the Radio Twin project: a twin of the Baofeng DM-32UV, the loop that proves firmware on that
twin, and firmware of our own on top of RadioFoundry. Version 0.2, 2026-12-20.

How to read this document: it was written for the owner of the one radio this work started on, and it still reads
that way. "You" is that owner, "the radio" is that unit (shipped with firmware `DM32.NRFB.01.050`), and section 12
is the log of what was done, day by day. Folders such as `backups/` and `refs/` are on the owner's computer and are
never published. The open decisions are in section 10.

## 1. What we are building

| # | Thing | One line |
|---|---|---|
| A | **The twin** | An instruction-level emulator of the radio's chip that runs the exact firmware image the radio runs, byte for byte |
| B | **The loop** | An agent-driven build, test and flash flow where every image passes the twin before it may touch the radio |
| C | **The twin in a browser** | The same emulator compiled to WebAssembly, so anyone can run a firmware image in a web page |
| D | **New uses of the hardware** | A faster cable link, audio and baseband to a computer, RAM made free for new features |

A comes first because B, C and D all stand on it. D starts only after the radio runs RadioFoundry and is backed up.

## 2. Principles

1. **Same binary.** The twin loads the `.bin` that gets flashed. Nothing is recompiled, patched or stubbed for it.
   What differs from the radio is the world outside the chip, and that is written down (section 4.5).
2. **The radio is never the test bench for an untried image.** Section 7 is the protocol; it has no exceptions.
3. **Measured, not claimed.** A feature is done when it passes in the twin and on the radio, with the numbers recorded.
   A twin result is labeled as a twin result.
4. **Clean room.** The CPU model comes from the vendor's public instruction-set manual, the chip models from
   RadioFoundry's own specs in `docs/spec/` and public datasheets. No GPL code, no other firmware's source, no
   disassembly of vendor firmware. This is RadioFoundry's rule (`docs/CLEANROOM.md`), and we keep it so that everything
   we write can go upstream.
5. **MIT, and upstream first.** General work (the twin above all) is written to RadioFoundry's conventions and offered
   to it. Our own version is a thin branch on top, not a separate world.
6. **One folder.** Everything lives under one folder, the root of this repository (section 9).
7. **Firmware-neutral.** The twin emulates the hardware, so it runs any image built for this radio: RadioFoundry,
   WaveX (the other open firmware for this radio, GPL-3.0), or a private copy of the stock firmware. It is written
   without reading any firmware's GPL source and without disassembling the stock firmware, and licensed MIT, so every
   project can use it. The stock image and the WaveX image are run as black boxes: we look at the screen, the cable
   and whether they boot, never at their instructions. The hardware facts come from RadioFoundry's `docs/spec/`. Until you decide
   otherwise (section 10, decision 5), WaveX's source code stays unopened in this workspace: only its public
   description, releases and issue titles have been read.

## 3. Why a second simulator, when the project has tests

RadioFoundry already runs its radio-independent code on a computer: about 230 test programs and a UI simulator, built
with the computer's own compiler. They are fast (48 s for the suite on this Mac) and stay our inner loop.

They cannot see what the twin sees, because they are not the image:

| Only the twin can check | Why it matters |
|---|---|
| The image starts: reset code, clocks, memory layout, the linker script | A mistake here is a radio that stays dark |
| The code the C-SKY compiler produced, not the Mac's | A compiler difference never shows in host tests |
| RAM use on the real memory map (about 920 bytes free on this board) | An overflow corrupts state at run time |
| Interrupts, the RTOS and the drivers together | Hangs and watchdog resets come from here |
| What the image writes to flash, and where | The factory calibration must never be written |

## 4. The twin

### 4.1 Layers

The twin mirrors the firmware's own layering, from the other side:

| Layer | Contents | Source of truth |
|---|---|---|
| `cpu` | C-SKY V2 interpreter for the CK803S: 16- and 32-bit instructions, control registers, exceptions, interrupts | CSKY ISA User Guide v1.15.17, open-source edition (`refs/`) |
| `soc` | The HR_C7000's blocks: clocks, interrupt controller, timers, UARTs, GPIO, SPI, I2C and RTC, ADC, DAC, PWM, watchdog, LCD controller, program flash, modem block, audio codec | `docs/spec/hardware-*.md`, `platform-hrc7000.md`, `modem-hrc7000.md` |
| `chips` | Parts outside the SoC: SPI data flash, the display, the RF transceiver, the broadcast receiver, a GPS that speaks NMEA | Their specs in `docs/spec/`, public datasheets |
| `board` | Which chip sits on which pin, keys, memory sizes: data, not code | The board's own `pins.h`, `board.toml`, `memory.ld` |
| `world` | What is outside the radio: the user's fingers, the computer on the cable, the air, the battery, the sky | Scripts and other twins |

One CPU core, one set of chip models, one board description per radio. A second HR_C7000 radio is a new board file.

### 4.2 Time and determinism

- Time is virtual: it advances with executed instructions and jumps ahead when the CPU sleeps. Timers, UART bit
  times and the modem's slot clock all derive from it.
- A run is a pure function of image, flash contents and world script. The same inputs give the same run, bit for bit,
  on every machine. That is what makes a failure reproducible and an agent's experiment trustworthy.
- Speed is measured at milestone M1, not promised here.

### 4.3 How the outside reaches it

| Interface | Form | Used by |
|---|---|---|
| The programming cable | The twin's UART0 on a local TCP socket (`--uart-tcp`), or as a serial device for tools that open nothing else (`--uart-pty`) | RadioFoundry's own tools, unchanged: `rfoundry_debug.py --port socket://127.0.0.1:PORT`, the HIL test suite's `--radio-port`, `stub/stubtool.py`, `tools/serial_loader.py`, MMDVMHost, pppd |
| Screen | The display chip model's frame as PNG (`shot=FILE`); a stream is still to do | Screenshots, the browser front panel |
| Keys, channel knob, PTT, power knob, battery | Actions at set times (`--at MS:ACTION`), or the same actions sent live as lines on a control socket (`--control-tcp`) | Tests, rehearsals, an agent, the browser front panel |
| State | A JSON report at the end of a run, or at any moment (`report` on the control socket) | Checks; an agent deciding what to do next |
| Flash | Two files: program flash (1 MB, `--progmem`) and data flash (16 MB, `--flash`); both can be written out at any moment | A stand-in pair, or a private copy of a real radio's backup |
| Trace | Every register access with its time and program counter (`--trace-mmio`), the serial bytes (`--uart-log`); an instruction log and a snapshot of all state are still to do | Debugging; an agent reading why something failed |

Because the cable is a socket that speaks the same bytes, the project's hardware-in-the-loop tests run against the
twin without modification. The same test then runs against the radio. That pairing is the core of the loop.

### 4.4 Fidelity, in the order we need it

| Level | What works | Gate that proves it |
|---|---|---|
| F0 | CPU alone runs compiled C | The project's own host tests, built for C-SKY, give the same results in the twin as natively |
| F1 | The image boots: clocks, memory, interrupts, RTOS tick | The idle task runs; the watchdog is fed; no fault trace |
| F2 | Display, keys, data flash, battery, RTC | The twin's screenshot equals the UI simulator's render of the same screen |
| F3 | Host link | `rfoundry_debug.py version` answers; the radio-only HIL tests pass |
| F4 | RF chip and modem as a logical channel: FM carrier and audio, DMR bursts between two twins | Two twins complete a call; the hotspot protocol runs against MMDVMHost |
| F5 | Signal-level air: discriminator samples, noise, offsets | The soft modem decodes P25, NXDN and YSF test vectors through the twin |

### 4.5 What the twin is not

- **Not an RF simulator.** Sensitivity, deviation, power, spurs and filter shapes are properties of the analog
  hardware. They are measured on the radio with instruments, never inferred from the twin.
- **Not cycle-exact.** Instruction timing is approximate. Code that depends on exact microseconds is checked on the radio.
- **Not the voice codec.** DMR voice needs the AMBE codec from the radio's stock firmware. Your own copy can run
  inside your own twin, as it does in your radio. It is never committed, shipped or put in a browser build.
- **Not the vendor's code.** The chip's boot ROM and the vendor's boot loader are modeled by what RadioFoundry's
  hardware spec documents of them on the cable: what they send, what they accept, what they write to flash and the
  state they hand over. Their code is never read and does not run in the twin. Whatever those two programs do that
  the spec does not describe, the twin does not do; sections 13 and 14 say where that matters.
- **Not a place where the vendor's firmware runs to its screen.** It starts there, and stops at the radio's
  copy-protection chip (section 12). The twin has no such chip, and we do not take the chip's secret out of the
  vendor's firmware to build one. The vendor's image is a backup, a way back and a second witness, not a target.
- **A model that can be wrong.** Section 5 is how we find out where.

## 5. How we know the twin is right

| Check | Method | Catches |
|---|---|---|
| V1 Decoder | Every instruction in a built image, decoded by the twin and by the toolchain's `objdump`, must agree | Encoding mistakes in the instruction table |
| V2 Semantics | C programs compiled for C-SKY at five optimization levels and run in the twin, against the same programs run natively; plus one test per instruction form against a model written from the manual's text, for what compiled C never reaches | Wrong arithmetic, flags, branches, memory access; also real compiler differences |
| V3 Screen | The firmware's own screenshot (its frame buffer, read over the debug link by RadioFoundry's tool) against the twin's screenshot of what reached the display chip, pixel for pixel, on screens reached by key presses on the modeled key matrix | The LCD controller and display chip models, the key matrix, the debug link |
| V4 Behavior | The HIL suite, unchanged, over the socket | Host link, settings, flash layout, UI flows |
| V5 Reality | After the radio runs RadioFoundry: the same read-only requests to twin and radio, differences listed and explained | Every assumption in the chip models |

V5 is the one that makes the twin honest. Each explained difference becomes a correction to a model or a line in 4.5.

**A check must be able to fail.** Each check has a counterpart that plants a defect and requires the check to report
it: a changed line in the listing for V1, 83 planted interpreter defects for V2 (`tools/v2_mutate.py`), five planted
display defects for V3. The first V2 run looked complete (every instruction of the firmware image had been executed)
and still missed 24 of the 83 planted defects; "it ran" is not "it was checked". A check without such a counterpart
is not counted as a gate.

## 6. The loop

Each stage is a gate. A change moves right only when the gate is green, and an agent can run all of them unattended
up to G4. G5 and G6 need you.

| Gate | What runs | Where | Needs a person |
|---|---|---|---|
| G0 | Build for the radio with zero warnings; image fits flash and RAM | Mac | No |
| G1 | Host tests and UI simulator | Mac | No |
| G2 | Twin: boot, no fault, watchdog fed, screenshot check | Twin | No |
| G3 | Twin: HIL suite over the socket | Twin | No |
| G4 | The image installed on the twin by RadioFoundry's own tools, through the boot ROM and through the vendor's update mode, and the first contents written back: it starts, nothing written to protected regions. From a stand-in for a stock radio, and with `--stock-progmem` from the private copy of **your** radio's program memory (done 2026-12-19: 44 checks, green). Still to do in the gate: a start on your radio's data memory with its calibration found | Twin | No |
| G5 | Flash the radio, then the radio-only HIL tests (nothing transmits) | Radio | Yes: your go-ahead for every flash |
| G6 | Tests that transmit, into a dummy load at the lowest power | Radio | Yes: you present, and licensed for the frequency |

G4 is the answer to "verify without breaking the radio": the image is run against a copy of your own radio's memory
before it is written to the radio itself.

## 7. Radio safety protocol

0. **This radio is the newer hardware.** Its stock firmware is `DM32.NRFB.01.050`, which means the newer RF section
   (RadioFoundry hardware spec, section 8.10). Two consequences:
   - **The downloadable Baofeng files (046 to 049) must never be flashed to it.** The spec says they leave the
     receiver dead on this hardware.
   - **The only known copy of the right stock firmware is inside the radio.** RadioFoundry knows the 050 build only
     from program memory reads; I found no public download in one search. So the program memory read in step 1 is
     both the way back and the source of the voice codec. `tools/hrc7000_codec.py` recognizes a good 050 read by the
     SHA-256 of its codec window, which also proves the backup is intact.
1. **Back up first.** Both memories (1 MB program, 16 MB data), read twice, hashes equal, copies kept in two places.
   No flashing before this exists. RadioFoundry's installer and `stub/stubtool.py --progmem` read the program memory
   without writing to the radio's flash; the spec marks that route as not yet verified by its authors on every unit, so
   it was rehearsed against the twin first (section 12): the unchanged tool, both memories, the files equal to the
   twin's chips byte for byte, no erase and no program on either chip. What the rehearsal cannot show: how this
   cable and this radio's boot ROM behave. The twin's boot ROM is a model built from RadioFoundry's measurements. If
   the real one turns the tool away, the radio starts its firmware as on any other day; nothing has been written.
   **Done on 2026-12-19, 22:32 to 22:39**: `backups/DATE-TIME/` (private, files closed against writing).
   Program memory 1 MB and data memory 16 MB, their SHA-256 sums kept beside the files; the radio's
   own checksum of both equal to the files; a second read of the program memory equal to the first. RadioFoundry's
   codec tool recognizes the read as `DM32.NRFB.01.050`. Both flash chips name themselves as the twin's models do
   (program C8 40 14, data 85 20 18). The link ran at 300000 baud (375000 failed its test). Two earlier tries heard
   nothing: the two-pin plug at the radio was not fully in; pushed in again, it worked. A second copy of the folder
   belongs on another disk.
2. **Prove the way back before the first write.** The vendor's update mode (hold PTT and SK1 while switching on; the
   green LED lights) must be seen to work, and the stock firmware file for this unit must be on disk. For this unit
   that file is made from the backup: `serial_loader.py --wrap` turns the backup's application area into a file the
   update mode takes. On the twin that way back is rehearsed: after it, the program flash is byte for byte what the
   backup held. On the radio, `serial_loader.py --probe` (it identifies the loader and writes nothing) comes before
   the first write. **The first install goes through update mode too**, the route RadioFoundry documents for a
   radio with stock firmware. RadioFoundry measured it on a DM-32UV with its web installer's module (2026-10-26, 974
   blocks, no resend); `serial_loader.py` is the same protocol byte for byte, marked "untested on a radio" in
   RadioFoundry's notes, and is the tool rehearsed on the twin. The other tool, `stubtool.py --write-app`,
   refuses to write over this radio's stock firmware: it takes the firmware's first four bytes (2C 11 01 C0) for the
   sign of a RadioFoundry first stage, which this radio does not have. The refusal writes nothing. The tool's own
   override (`--replace-stage`) installs on the twin, and stays the route for a radio whose update mode is gone.
3. **The first image is unmodified RadioFoundry**, an official build that others already run on this radio. Our own
   changes come only after that works. With the radio's own voice codec merged in by RadioFoundry's tool, it is
   `backups/derived-DATE/rfoundry_dm32_codec.bin` (private: it holds the codec). On the twin it starts and names
   the codec `dm32-050`, also with the radio's own data memory as its flash.
4. **Never written:** the vendor bootloader (the first 48 KB of program flash), and the data flash below 0x700000,
   which holds the factory calibration and the stock codeplug. RadioFoundry's tools already refuse these regions; G4
   checks our images do too.
5. **Every write, flash, restart or key-up of the real radio needs your go-ahead in that moment.** Reading is the only
   thing covered by standing permission.
6. **Nothing transmits** without a dummy load, the lowest power and you there. The cable's data line is also the PTT
   line on this radio, so the cable stays away from the antenna.
7. **One change at a time on the radio**, so a regression has one suspect.
8. If anything looks wrong, we stop and read the state before power-cycling. Evidence first.

## 8. New uses of the hardware (track D)

Each item is a hypothesis with a way to test it. None is promised.

| Idea | Why it may work | First test | Unlocks |
|---|---|---|---|
| Faster cable link | The serial clock divides exactly to 250,000 baud, and the CH340 in the cable can produce it | In the twin first; then on the radio as a temporary change that reverts by itself if the link is lost | Audio over the cable, faster codeplug and backup |
| Receive audio to the computer | 8 kHz audio needs about 18 KB/s; 250,000 baud carries 25 KB/s. The firmware already has the audio frames; only the link is too slow | After the faster link | Remote operation, recording, AllStar and DVSwitch linking |
| Baseband to the computer | The firmware already taps the FM discriminator at 8 kHz for its soft modem | Stream that tap instead of audio | Decoding on the computer of modes that will never fit in the radio |
| RAM for new features | Modes that never run together can share memory (upstream issue #221) | Measure each mode's RAM in the twin | Room for everything else |
| Unused parts | 9 MB of data flash, GPS time | One at a time | Logging, recording, store and forward |

Already done elsewhere, so not ours to redo: M17 is an open pull request upstream (#1593), and WaveX's README lists
M17, D-STAR, dPMR, SSTV, pagers, a spectrum scope and RDS as shipped. I saw no mention there of a faster link or of
audio or baseband to the computer, so the first three rows are where we would add something new.

### 8.1 Understanding the spectrum (what you asked for on 2026-12-20)

Your words: to "understand the spectrum", "scan in all modes possible" and "listen around for cool stuff". This is
the direction our firmware's features are chosen by.

**What RadioFoundry already does toward it** (all built for this radio, none of it ours): zone scan across FM, DMR,
P25 and NXDN channels, VFO band scan, priority scan, dual watch, digital monitor (every DMR talkgroup on a
frequency), air band AM receive, broadcast FM, receive past the rated bands (16 to 65, 174 to 400, 480 to 584 and
740 to 880 MHz), P25, NXDN, YSF and DMR Tier III receive, APRS receive, satellite passes with Doppler.

**What it has nothing for**: seeing a band at a glance, finding out what an unknown signal is, and keeping a record
of what was heard.

**What the hardware can and cannot do.** The receiver is one narrow FM channel with a signal strength reading. It
has no wide-band or IQ output, so nothing in this radio can show a whole band at one instant. A scope is a sweep:
tune, wait for the reading to settle, read, move on. RadioFoundry measured that wait on the older RF section and
uses 45 ms, which gives 20 steps a second. On your radio's newer RF section nobody has measured it. The strength
reading is not calibrated on this radio, so levels compare signals with each other and are not absolute.

| Step | What you get | State |
|---|---|---|
| 1. Band scope | A picture of the band around the VFO: a bar a frequency, the earlier sweeps as colored rows under it, a cursor to tune to a signal and listen | Built in `ours/` on 2026-12-20, behind the switch `CONFIG_BAND_SCOPE`. Checked by host tests and on the twin. Never run on a radio. In the web page's built-in image |
| 2. What is this signal? | On a frequency you stopped on: FM with its CTCSS or DCS tone, DMR with its color code and talkgroup, P25 with its NAC, NXDN, YSF or AM. RadioFoundry has every one of these decoders, each as a channel mode. The new part is trying them in turn on a signal nobody described | Begun on the firmware's branch `signal-id-wip`: the core only, with one host test failing and no screen. Not in any image. Next: find why that test fails, then measure on the twin how long each decoder needs to say yes or no |
| 3. A log of what was heard | Frequency, time, strength and kind of every signal the scope or a scan stopped on, kept through power-off | Not started. Needs a clock: the chip has one on a coin cell, which RadioFoundry does not use yet and the twin already models. The data flash has about 9 MB unused |
| 4. The scope and the log on the computer | The same picture, larger, in the browser front panel and for an agent, over the cable | Half there: the firmware already answers with every step's reading (debug link section `scope`). The panel does not draw it yet |
| 5. A faster sweep | Shorter waits where the chip allows, known-empty stretches skipped | Needs the radio: the real settle time is check V5's to measure |
| 6. More of the spectrum | The scope in the air band (AM) and across the ranges past the rated bands | After 5. How well your RF section hears out there is unmeasured |

What the twin cannot tell us about step 1: whether a reading taken 50 ms after a retune already belongs to the new
frequency on your radio, and whether the receiver's readings are steady enough to make a clean picture. Its chip
model settles in 2 ms because nobody knows the real figure. That is the first thing to measure once our firmware
is on the radio.

## 9. Workspace

Everything is under one folder. What of it is published is marked:

| Path | Contents |
|---|---|
| `radiofoundry/` | The clone of RadioFoundry, untouched: what upstream ships. The first image for the radio is built here. Its own repository |
| `ours/` | Our own version of the firmware: a checkout of the repository `radio-twin-firmware`, a fork of RadioFoundry, on the branch `radio-twin`. Changes go here, judged by `loop/gates.py --tree ours`. Nothing is committed or pushed without your word. Its own repository |
| `twin/` | The emulator: MIT, no code from any firmware, so it can be packaged alone or offered upstream. Published |
| `loop/` | The gates as one command (`gates.py`), and the list of tests that fail on the twin with their reasons. Published |
| `web/` | The twin in a browser: the page, its worker, the build (`build.py`). Published, and deployed as a static site |
| `skills/` | Agent skills: how each kind of work here is done. Published |
| `toolchains/` | The C-SKY compiler and its source archives. Built locally |
| `refs/` | Vendor manuals and our notes from them. Never published |
| `.venv/` | Python for the tools. Made locally |
| `backups/` | Your radio's memory images. Private: never committed, never uploaded |
| `SPEC.md` | This file. Published |

## 10. Decisions that are yours

| # | Decision | My recommendation |
|---|---|---|
| 1 | ~~Name of our version~~ | Answered 2026-12-20: **Radio Twin**, for the project and for the firmware ("based on RadioFoundry", as its `FORKING.md` asks: its copyright and license notices kept, ours added below). Authors are named as "The Radio Twin Authors" everywhere; no personal names |
| 2 | Offer the twin upstream | Yes, once F3 passes: it helps every HR_C7000 radio and gets more eyes on it |
| 3 | Equipment | A 50 ohm dummy load and an SDR receiver before any transmit test. A second cable with an FTDI chip is cheap insurance for backups |
| 4 | ~~Your stock firmware version~~ | Answered 2026-12-19: `DM32.NRFB.01.050`, the newer RF section. See section 7, point 0 |
| 5 | Which firmware our own features go into: RadioFoundry (MIT) or WaveX (GPL-3.0) | `ours/` starts from RadioFoundry, which closes nothing: WaveX's source is still unread. Decide after M3, when the twin can run both images. It is a one-way door: once WaveX's GPL source is read here, RadioFoundry's clean-room rule means our later work should not go to RadioFoundry |

## 11. Milestones

| # | Exit criterion | Radio needed |
|---|---|---|
| M0 | Compiler built in this folder; DM-32 image builds from source; instruction table extracted from the manual | No |
| M1 | F0: CPU passes V1 and V2 | No |
| M2 | F1 and F2: the image boots to the Home screen; V3 passes | No |
| M3 | F3: debug link answers; radio-only HIL tests pass on the twin (V4) | No |
| M4 | Radio backed up; way back proven; unmodified RadioFoundry running on the radio; V5 run | Yes |
| M5 | The loop G0 to G5 runs end to end on one small real change | Yes |
| M6 | The twin in a browser: screen, keys, a firmware file picker. **Met on 2026-12-20**: `web/`, the twin compiled to WebAssembly inside the page, checked against `twin-dm32` (section 12) | No |
| M7 | First track D result: the faster link, measured | Yes |
| M8 | F4: two twins complete a DMR call | No |

State on 2026-12-19: M0, M1 and M2 are met. M3 is met but for three tests, listed with their reasons in
`loop/known_failures.md` (two wait for the modem model, one is not understood yet). Every step of M4
has been rehearsed on the twin with the tools that will do it on the radio (`twin/tools/rehearse.py`). M4 itself
needs your go-ahead, step by step, because it touches the radio.

## 12. Status

| Date | Done |
|---|---|
| 2026-12-20 | **Public.** The project has a name, Radio Twin (section 10, decision 1), and is published: the twin, the loop, the web page and the agent skills as one repository, the firmware as a fork of RadioFoundry's repository (branch `radio-twin`), and the page at <https://radio-twin.pages.dev>. Authors are named as "The Radio Twin Authors" in every file, commit and page. The firmware's About page reads `Firmware: Radio Twin`, `Based on: RadioFoundry`, keeps RadioFoundry's `License:` line and names our maintainers; the boot screen reads "RadioTwin" and "Based on: RadioFoundry", without RadioFoundry's mark; RadioFoundry's `LICENSE`, `AUTHORS`, `CONTRIBUTORS` and copyright lines are kept, ours added below theirs, and the page serves the license texts of everything inside the image beside it (`licenses.txt`). The built-in image is the plain build, without a voice codec: the firmware's commit `5945a5b02`, 836,188 of 901,120 bytes, the exact file that passed gates G0 to G4 (G2: 197 checks; G3: 45 passed, 3 skipped, keyed 0 times; G4: 81 checks from the radio's own program memory), then both web checks, and the live page checked against `twin-dm32` after the deploy. **The page has no installer for a real radio**: none of our images has run on one. Not published: the backups, the vendor's manuals, the plan for the first install on your radio, and the draft report for RadioFoundry |
| 2026-12-20 | **The twin in a browser (milestone M6).** `twin/src/host/twin_web.c` includes the command line program's source unchanged and hands the radio to a page; `web/build.py` compiles that to WebAssembly (134 KB) and builds a static site. The page draws the radio and a bench beside it, runs the twin in a worker in step with the clock on the wall, and takes a file from the visitor's device, told apart by size: an application image, a whole program memory (then the radio starts through the boot ROM), or a data memory. No file leaves the browser; a security policy sent with every file allows the page its own files and nothing else. Under Node the WebAssembly build runs at 1.75 times real time on this Mac; slower devices are told at what speed their radio runs |
| 2026-12-20 | **How the browser build was checked.** `twin/tools/web_check.py` (27 checks): the same scripted quarter of a minute on `twin-dm32` and on the WebAssembly build gives the same report down to the instruction count (1,006 million), the same four screenshots and data memory byte for byte, the same display as the page gets it, and the same sound sample for sample, in one call and in 16 ms steps; a start through the boot ROM; the CPU's 60 test runs line for line. `twin/tools/web_page_check.py` (41 checks): a headless Chrome works the built page with real mouse presses, key strokes and files, and the display must be `twin-dm32`'s screenshot pixel for pixel; a loaded firmware file must be what runs; a mark put into a loaded data memory must come back in a saved copy; no request may carry any of a loaded file; the browser must hold the page to the policy. Planted defects: 15 in the browser's twin (`web_mutate.py`) and 22 in the page (`web_page_mutate.py`), every one reported, in runs made after the last change to the checks |
| 2026-12-20 | **What the planted defects found in those checks**, each closed. (1) A lost sound sample never showed when the sound was fetched in small pieces. (2) Red and blue swapped went unseen because the compared screens were gray: the run now ends on a colored screen. (3) A run cut at the wrong place went unseen because every time in the script was a whole millisecond. (4) Two CPU defects were not reached by a quarter of a minute of firmware: the CPU's own test programs now run on the WebAssembly build too. (5) On the page, sound that stopped after the first piece still moved the meter: listening is now three seconds of sound for three seconds of the clock, with no break. (6) The page said how the radio had started from what the page had asked for; the page now says what the twin's report says. Also found by reading: the page named the largest application image as 1,000,448 bytes; 999,424 is right |
| 2026-12-20 | **More of the install rehearsed** (`twin/tools/rehearse.py`, gate G4: 81 checks from the radio's own program memory): the probe of the vendor's loader that writes nothing, an install cut off a third of the way (the loader still answers and takes the image again), and the way back through the boot ROM when update mode is gone. 29 planted defects. The plan for the first install on your radio is written and private. A signal identifier ("what is this signal?", section 8.1 step 2) is begun on the firmware's branch `signal-id-wip`: its core only, one host test failing, no screen; no image holds that code |
| 2026-12-20 | **The first feature of our own: a band scope.** You asked to understand the spectrum, scan in every mode and listen around (section 8.1). In `ours/`, behind the switch `CONFIG_BAND_SCOPE`: **Tools > Band scope** sweeps a span around the VFO, 20 steps a second, and draws a bar for every step with the earlier sweeps as colored rows below. The cursor (knob or arrows) names any step's frequency and level, 0 jumps to the strongest, OK listens there and OK again goes on sweeping, Up and Down move the span, 1 and 3 change the step, Back keeps a step you listen on or returns where you were. FM in the VFO only; an FM memory channel is taken into the VFO and given back. 4.7 KB of flash, 2.0 KB of RAM; the image is 837,244 of 901,120 bytes. Spec, user guide, four translations, 25 screen flows, a debug link section and operation, 7 hardware tests. **Never run on a radio.** |
| 2026-12-20 | **How the scope was checked.** Host: the project's whole suite and every UI test green, the worst-case stack check green, the build clean with the switch off. Twin: a talker and seven stations on the air, the scope opened with the radio's keys, every step's reading compared with what is on the air there, the pace, the speaker shut while sweeping, the bars on the display, listening, the knob, Back, a memory channel (`twin/tools/scope_check.py`, 37 checks). Gates G0 to G4 green on `ours` (G2: 197 checks; G3: 45 passed, 3 skipped, keyed 0 times; G4: 57 checks from the radio's own backup). That these can fail: 43 defects planted in the firmware's scope (`loop/fw_scope_mutants.py`) and 23 in the twin's stations (`twin/tools/scope_mutate.py`), every one caught. |
| 2026-12-20 | **What the checks found**, each fixed with the test that would have caught it. (1) The debug link refused the scope's operation: its number was missing from the list of operations handed on to their handlers. Found by the hardware test on the twin, not by the host tests. (2) Opening the scope from a DMR memory channel copied the channel into the VFO, and Back left the radio in the VFO. (3) The knob moved the cursor one step for any number of clicks. (4) A plain scan stop left a sweeping scope's receiver on whatever step it was reading. (5) The stopped notice ran off the 220-pixel line. (6) One planted defect was missed: Back after PTT ended a scope opened from a memory channel had no test; it has one now. |
| 2026-12-20 | **The twin's air holds more than one signal.** `--stations HZ:DBM,...` and the action `stations=` put up to 16 carriers without sound beside the one with sound; on each frequency the receiver reads the strongest within 6 kHz. The receiver's 18 planted defects were run again on the changed model. G1 now runs the UI tests too (all but the one that needs AddressSanitizer), and fails on a UI test it does not know. The front panel runs our firmware with a talker and six stations: Menu, 6, Up, Menu opens the scope. |
| 2026-12-20 | **Ready and waiting for you.** `backups/derived-DATE/ours_dm32_codec.bin`: our gated image with your radio's own codec (private). The update-mode probe is rehearsed on the twin (scene `probe`, 13 checks). A draft report for RadioFoundry about the install tool's refusal over stock firmware is written and not sent. Nothing was sent to the radio on this day. |
| 2026-12-19 | **The radio's backup exists.** `backups/DATE-TIME/`: program memory (1 MB) and data memory (16 MB), read through the boot ROM with RadioFoundry's tool at 300000 baud, the radio's own checksum of both equal to the files, a second read of the program memory equal to the first, nothing written to the radio. RadioFoundry's codec tool recognizes the program memory as `DM32.NRFB.01.050` and merged its voice codec into an install image (`backups/derived-DATE/`, private). Both flash chips name themselves exactly as the twin's models do. Two tries before it heard nothing at all: the plug at the radio was not fully in. A read-only identify (`PSEARCH`) showed when the line was good |
| 2026-12-19 | **The vendor's firmware on the twin, as a black box** (the backup as program and data memory; we look at the screen, the pins and the twin's record, never at its instructions). It brings the display up with no command the display model does not know, draws one black frame, reads the data memory 14123 times, sets up the I2C port of the real-time clock, rewrites the PLL register, reads the eFuse's eight bytes at 1.33 s, starts its tick and takes the GPS module's bytes. From 1.85 s to 2.55 s it calls I2C address 0x7A on pins PTA5 and PTA6 72 times, by hand on the pins. Nothing answers, and it stays dark: black screen, backlight off, for a full minute. That address is the radio's copy-protection chip (RadioFoundry's notes: an ALPU-MP, AES-128; "the original firmware may check it; RadioFoundry does not need it"). **We stop there, by decision**: the right answers need a secret that sits inside the chip, and taking it out of the vendor's firmware would break the clean-room rule and defeat a copy protection. So the vendor's firmware is our backup, our way back, the source of the voice codec and a second witness for the models it reaches, and it will not run to its screen on the twin. Everything we build runs on RadioFoundry, which the twin runs in full |
| 2026-12-19 | **What that run found in the twin**, each fixed and checked. (1) Nothing answered at the real-time clock's I2C port and at the eFuse's SPI port: 223 million accesses to an address with no device. Both are modeled now, from RadioFoundry's notes: the clock keeps time on its coin cell through power-off and resets (`--rtc`), the eFuse gives eight bytes (`--efuse`; what a radio's holds is not known). (2) The vendor's firmware clears the PLL register and writes it again while the chip runs from the PLL; the clock model called that "outside the model". It now keeps the clocks running and counts the event on its own; a setting it truly cannot run at is still counted as before. `tools/rtc_check.py`: 16 checks, worked through the firmware's own debug pokes in the order the notes give. `tools/rtc_mutate.py`: 39 planted defects, all reported, after two holes in the check were closed that the planted defects themselves showed (the report's time of day was printed and never compared; a count that must rise once was never given the chance to rise twice). Under the undefined-behavior sanitizer: no report, also with the vendor's firmware running |
| 2026-12-19 | **The install rehearsed on the radio's own program memory: first red, now green.** Gate G4 with the backup gave 33 checks ok and 8 failed. Seven had one cause: `stubtool.py --write-app` refused. It takes the first four bytes of the vendor's firmware (2C 11 01 C0) for the sign of a RadioFoundry first stage, which a DM-32UV does not have, and asks for an install image that does not exist for this radio. The refusal writes nothing. The eighth was the PLL rewrite above. The stand-in program memory had random bytes there, so no run without the backup could show it: it now starts with those four bytes. The rehearsal now requires the refusal, requires that it erased and wrote nothing, and then installs with the tool's own override (`--replace-stage`). Update mode, the route RadioFoundry documents for a first install, passed from the start: RadioFoundry in, the backup's contents back, byte for byte. Gate G4: 44 checks from the stand-in, 44 from the radio's own program memory, all green. 23 planted defects, all reported, two of them new: the application's first word reading as blank (the tool then does not refuse), and an erase counted where none happened. Gates G0 to G4 on this tree: green, G2 with 160 checks. The whole rehearsal (backup, slow cable, late answer, the backup procedure, install, update): 121 checks. The front panel: 17 |
| 2026-12-19 | Cloned. Host tests pass on this Mac except one that needs AddressSanitizer, which hangs on this Mac's Xcode (not a project fault). Radio identified read-only as stock firmware over a CH340 cable. Vendor ISA manual found and extracted. Compiler build, instruction-table extraction and boot-requirements survey started |
| 2026-12-19 | **Compiler** built in this folder (`toolchains/csky-elf`, GCC 15.2.0). **Firmware** builds from source: `rfoundry_dm32.bin`, 832,312 bytes, 0 warnings |
| 2026-12-19 | **V1** passes: all 236,452 instructions of the image decode as `objdump` decodes them (0 differ); 17,732 random instances of the manual's instruction forms agree (0 differ). Three planted listing errors were each reported, with the exact count expected |
| 2026-12-19 | **V2** passes: 60 runs (12 programs x 5 optimization levels), 1.09 billion instructions, 57 equal to native, 0 fail, 3 open (one question, section 14 item 1). 83 of 83 planted interpreter defects caught. Found on the way: a 32-bit `addc` form that the assembler of binutils 2.43.1 encodes wrongly (not used by the compiler or by RadioFoundry), and that this toolchain's C library has no 64-bit `printf` |
| 2026-12-19 | **The unmodified image boots on the twin** to the Home screen: 3 virtual seconds in 0.8 s, no CPU exception, no access to an unmodeled address, watchdog armed and fed, 0 writes to the factory area of the data flash. With the newer RF section the firmware chooses set-up B, with the classic one set-up A, as on real radios |
| 2026-12-19 | **V3** passes: 26 of 26 boot checks (`tools/boot_check.py`), among them PING answered byte for byte as the protocol defines, two runs identical, and four screens equal pixel for pixel (76,800 pixels each) between the firmware's own screenshot and the twin's display. Five planted display defects were each reported |
| 2026-12-19 | RadioFoundry's `rfoundry_debug.py` works against the twin over `socket://`, unchanged: ping, version, diag, chip, screenshot, key |
| 2026-12-19 | **V4, first run**: RadioFoundry's whole hardware suite (`tests/hil`, 707 tests), unchanged, against the twin: 280 passed, 8 failed, 419 skipped, in 12 minutes. Each failure named something the twin lacked: no GPS module, no broadcast receiver chip, a synthesizer that locked everywhere, an erased data flash where a radio has factory calibration, no modem, no audio |
| 2026-12-19 | Added because of those failures: the GPS module (NMEA at 9600 baud), the RDA5807M broadcast receiver on its I2C bus, the channel knob, the RF chip's two lock ranges with the gap between them, the watchdog as the hardware description gives it (the firmware restarts through it), and a factory-fresh data flash image with an invented calibration page (`tools/make_factory_flash.py`). 12 more boot checks (38 in all); 9 defects planted in the new models, 9 reported (`tools/chips_mutate.py`) |
| 2026-12-19 | **V4, second run**: 286 passed, 3 failed, 418 skipped. The three need the modem or the audio path. Of the skipped, 347 are opt-in on a real radio (they transmit, write the codeplug or restart), 25 are for other radios, 22 need a state the twin's radio is not in (a DMR channel, an ID database), 14 need a feature this build lacks, 6 hardware this radio lacks, 5 need numpy |
| 2026-12-19 | The opt-in tests that write and restart, which are harmless on a twin (`--allow-codeplug-write --allow-reboot`, 29 tests): 26 passed, 1 failed, 2 skipped. Six restarts through the watchdog, crash records kept across them, 1,374 flash programs and 120 erases, none below 0x700000. The failure is `test_cps_write_restore`: not understood yet |
| 2026-12-19 | The loop's gates G0 to G3 run from one command, `loop/gates.py`, with no radio involved, all green: G0 full rebuild in 6 s (341 compiler runs, 0 warnings, the image byte for byte the same as before), G1 host tests 37 s, G2 38 boot checks 57 s, G3 a subset of the hardware suite with restarts and crashes allowed, 34 passed and 3 skipped in 142 s. The twin's C code ran a boot and all 60 CPU test programs under the compiler's undefined-behavior trap with nothing reported |
| 2026-12-19 | **The twin starts as the radio does** (`--boot rom`): models of the chip's boot ROM serial window and of the vendor loader with its update mode, written from RadioFoundry's hardware spec, not from their code; clocks (oscillator, PLL, dividers), the three kinds of reset, the power knob with its latch and the battery, the program flash as a chip on the flash controller's own SPI port. A live control port (`--control-tcp`, `tools/twinctl.py`) presses keys, turns knobs and reads state while a tool talks on the cable; `--uart-pty` gives tools a serial device |
| 2026-12-19 | **Backup and install rehearsed** (`tools/rehearse.py`, six scenes, 118 checks, all pass) with RadioFoundry's `stubtool.py` and `serial_loader.py`, unchanged. Backup through the boot ROM: both memories (1 MB and 16 MB) equal to the twin's chips byte for byte, 0 erases and 0 programs on either chip, a second pass by checksum agrees and notices one changed bit, then knob off and on and the firmware answers again. The same with `--slow-cable`, then out of loader mode by the tool's restart. An answer that comes too late: the tool stops with an error, the boot ROM loads nothing, the radio starts its firmware. Install through the boot ROM over a stand-in for a stock radio: verified by the tool, loader area and everything beyond the image unchanged, the new firmware starts. Install through update mode (PTT and SK1): 813 blocks, the firmware starts; then the first application area written back the same way (976 blocks): the program flash is byte for byte what it was. In every scene: 0 writes to the vendor's loader, 0 to the factory data |
| 2026-12-19 | **The backup as one command**, `loop/backup_radio.py PORT`: RadioFoundry's tool reads both memories, the radio checksums them again, the program memory is read a second time and must be equal, a checksum list is written and the files are closed against writing; a folder that holds a backup is refused. The same command takes a twin or the cable, and is one of the six scenes |
| 2026-12-19 | 21 defects planted in the new models (`tools/rehearse_mutate.py`): 21 reported, each by a named check. A flash byte that reads differently the second time is stopped by RadioFoundry's tool itself, which checks every sector against a checksum computed on the radio. Two faults of mine found on the way. A program that faults on every fetch froze the twin, because no virtual time passed (fixed in the CPU model; V1, V2 and its 83 planted defects re-run: unchanged). And the first run of the planted defects reported 15 "caught" that were not: a frozen twin had kept its ports, so later runs failed before any check ran. The rehearsal now tells "could not run" from "a check failed", proves it is talking to its own twin, and leaves no process behind. A third, found by running the rehearsals under the compiler's undefined-behavior trap: the control port sorted an empty list through a null pointer (fixed; 74 checks pass under the trap). One planted defect was replaced: a start two bytes late is not a defect that RadioFoundry's RAM program can show, because of what its first instruction is |
| 2026-12-19 | The gates now run to G4 from one command, all green: G4 is the image installed on the twin by RadioFoundry's tools through the boot ROM and through update mode, with the way back (41 checks, about 5 minutes) |
| 2026-12-19 | **The line the PTT key shares with the programming cable**, modeled bit by bit in the UART. Against RadioFoundry's measurements on a radio (3 s, a key scan every 10 ms): 0x00 bytes back to back read low on 272 scans (measured 266), 0xFF on 33 (measured 21). The firmware's own counters show it ignoring them, counting 6000 line errors from 2 s of a 3 kHz square and taking no press, and taking exactly one press from a held key, which the UART reads as one break. **A press keys the transmitter on the twin**: with transmitting allowed the firmware puts the RF chip model into transmit for the length of the press and returns to receive; with RadioFoundry's inhibit setting it does not. 15 checks, 8 planted defects, 8 reported; the checks are part of gate G2 |
| 2026-12-19 | The LEDs as lights with their history. The backup rehearsal now also checks what you will see on the radio, against RadioFoundry's user guide: fast yellow blink while data moves, three green flashes, slow yellow blink after |
| 2026-12-19 | After the receive line was rebuilt bit by bit, everything above it re-run, all green: 38 boot checks, 15 line checks, 118 rehearsal checks, the planted defects (9 chip, 8 line, 21 rehearsal), gates G0 to G4, and RadioFoundry's `test_ptt_host_traffic` (188 polls in 30 s, no press) |
| 2026-12-19 | **Four faults in our own checks**, found while verifying the transmitter, each fixed. (1) One planted transmit defect was missed: the tone was taken off after a tone that is no standard tone, a case in which that defect changes nothing; the standard tone now comes last, and all 33 were run again. (2) Port ranges picked by hand were held by other programs on the computer, and one check reported that as a failed check: every check now looks first whether its ports are free (`twin/tools/ports.py`) and says it could not run. (3) A panel run that had to be ended by force left its twin running, and later runs on those ports reached that twin: the first panel results were thrown away; the panel now makes sure the twin that answers is the one it started, and a check ends the panel and its twin together. Run again, the 21 planted defects failed 1 to 3 checks each where they had failed 4 to 9. (4) Gate G3 judged failed tests by name, from a summary that had stopped printing names when it was asked to print why tests skip: a new failure would not have turned it red. It asks for both now, a run whose failures it cannot match by name is red, and it was shown both ways: green with the one failing test of `test_p25.py` on the list, red with an empty list (`--known-failures /dev/null`) |
| 2026-12-19 | **V4, third run**, on the tree with sound, receive and transmit: 301 passed, 3 failed, 403 skipped (707 tests, 18 minutes next to other runs). The three failures are the three listed in `loop/known_failures.md`. Of the skipped, 331 are opt-in on a real radio, 25 are for other radios, 23 need a state the twin's radio is not in, 14 a feature this build lacks, 5 a bench board, 5 hardware this radio lacks. With `--allow-rf` (the tests may key the twin; gate G3 starts its own twin and hands the tests that socket only): 302 passed, 3 failed, 402 skipped. 227 of the skipped then ask for an SDR bench to listen, and no test keyed the twin. So the suite's transmit tests wait for a stand-in for the bench: something that speaks the bench's protocol and measures the twin's record of its carrier |
| 2026-12-19 | **A transmitter.** Press PTT and the twin goes on the air, as a record: the two power amplifiers with their select pins and their drive, the receive amplifiers' supplies, the modem's FM transmitter (voice through its limiter, the CTCSS tone it makes) and the RF chip's transmit audio stage. With the unmodified firmware the drive the amplifier gets is the one the firmware names for each of its five power levels, on VHF and UHF (643, 738, 1022, 1574, 2688 at 145.5 MHz on the invented calibration); the RF chip is in transmit 0.4 to 1.1 ms before the drive comes; the time-out timer takes the carrier off after its 3.0 s; a CTCSS tone goes out at 375 Hz of deviation on a 12.5 kHz channel and 750 Hz on a 25 kHz one, as RadioFoundry measured and intends; a loud voice is held to 1193 Hz and 5.2 kHz. `--air-out FILE.wav` records the carrier. Counters for what a radio must never do stay at 0, and each was provoked by hand to show it can count. `tools/tx_check.py`: 32 checks, 33 planted defects, each reported by the check written for it; part of gate G2 (144 checks now), and gate G3 now fails if the tests ever drive the transmitter wrongly. The first model had the RF chip modulate the voice and make the tone: RadioFoundry's driver and board file say the modem does both, and the model and question 19 were corrected before any check was written on it. The front panel shows what is sent and warns on a must-never (17 checks, 21 planted defects) |
| 2026-12-19 | **A front panel.** `twin/tools/panel.py --fw IMAGE.bin` serves a page on this computer: the twin as a radio on a bench, with its live display, keys under mouse and keyboard, PTT, knobs, the light, its speaker, and a signal generator on its antenna. Checked with a real browser (`tools/panel_check.py`, 15 checks): the page's display equals the twin's screenshot pixel for pixel, a held PTT lights the red light, a carrier opens the squelch, the sound served is the twin's recording byte for byte, and the server turns away any action that names a file. 17 planted defects. It is the front for M6 |
| 2026-12-19 | **A signal on the air.** `air=145500000,-100,tone:1000:19660` puts a carrier at the twin's antenna. The RF chip model answers with the readings RadioFoundry measured on a radio, and the unmodified firmware does the rest: it shows -100 dBm, opens its squelch, and the tone is in the speaker's recording, with the noise a signal of that strength has. Checked against RadioFoundry's measurements, not against the model: the mean noise reading at five signal qualities, the scatter of single readings, and the points at which the firmware's squelch opens (levels 1, 5 and 9 at 4, 12 and 19 dB SINAD; measured on a radio: about 3-4, 11-12, 19-20). CTCSS squelch works. 24 checks, 18 planted defects; the checks are part of gate G2, which now runs 112. The model raised one question for the radio: section 14, item 21 |
| 2026-12-19 | **Sound.** The twin now has a speaker and a microphone. The firmware's beeps come out as WAV files, one sample for every 125 us of virtual time, and are checked against the firmware's own source: 400.00 Hz for 150 ms at the level the beep setting gives, two-note patterns, the key beep, a 4 s sweep whose every push is in order. 35 checks, 17 planted defects; the checks are part of gate G2. RadioFoundry's `test_beep_counts` left the known-failure list |

## 13. Every device, and how far its model goes

The aim is the whole radio: every chip the firmware talks to answers as the real one does, so that all of the
firmware runs, not only the part that boots. "Stored" means the registers keep what is written and nothing else
happens yet.

| Device | Model now | Shown by | Still to do |
|---|---|---|---|
| CK803S processor | Every instruction the compiler emits, and the rest of the manual's base set; exceptions; interrupts | V1, V2, planted defects | Section 14; instruction timing measured on the radio |
| RAM, modem SRAM | Modeled | Boot | - |
| Program flash and the flash controller | The 1 MB chip (identity C8 40 14) on the controller's own SPI port: identity, read, page program, sector erase, status; execution straight from flash only in the modes the hardware spec says work (four-wire, or one-wire with a flash clock of 50 MHz or less); a count of every write below 0x0300C000 | `stubtool.py` reads all of it and writes the application area through this port; the firmware boots from it | Busy times; four-wire commands on the port; block protection bits |
| Both SPI ports (data flash, program flash) | Transmit and receive FIFOs, chip select, the transfer modes the firmware and the stub use | Every flash access above | FIFO depth (taken as 32); interrupts and DMA (unused by the firmware) |
| Clocks | The 24 MHz oscillator after a reset, the PLL word, its lock and switch bits, the CPU, bus and peripheral dividers. Timers, serial bit times and virtual time all follow | RadioFoundry's stub times timer 2 against the wall clock and reports 24.0 MHz; the firmware ends at 168 MHz and 84 MHz. A PLL register cleared and written again while the chip runs from the PLL (the vendor's firmware does it) keeps the clocks running and is counted on its own (`tools/rtc_check.py`) | Lock time (taken as 100 microseconds); what the chip does while that register is blank (question 30) |
| Reset and power | Three resets (power-on, watchdog, the soft-reset register) and what each keeps; the power knob, the latch pin the firmware holds itself on with, the battery | The install rehearsal ends with the tool's soft reset; the backup rehearsal with knob off and on; the update rehearsal with the firmware letting go of the latch | Section 14, items 12 and 13 |
| Interrupt controller | Rising-edge latch, masks, pending, vector = source + 32 | 1000 ticks a second, UART interrupts | Order of simultaneous sources (assumed lowest first) |
| Timers 1 to 6 | Down-counters, periodic and free-running, interrupt and its clear | RTOS tick, every timed delay | Exact period (LOAD or LOAD + 1) |
| Watchdog | Lock, the 35-bit counter from the load taken at the last feed, the second stage before the reset, what a watchdog reset keeps | Armed and fed; six restarts and four kinds of crash in the HIL crash tests | Time the boot ROM and loader take after a reset: 0 with `--boot app`, the modeled stages with `--boot rom` |
| GPIO A, B, C | Direction, levels, pin interrupts | Keys, both bit-banged buses, the knob | - |
| UART0, UART1 | FIFOs, transmit pacing, receive, time-out and transmit interrupts, overrun. The receive line is modeled bit by bit: a start edge, ten samples at the UART's own rate, a framing error for a low stop bit, a break for a line held low, each flagged on its own character | PING, the debug tool, HIL; 16 KB of codeplug over the vendor protocol with no byte lost; a host at 6000 baud read as 6000 flagged characters and no good byte | Parity; a host more than twice as fast as the UART is read from its last two characters only |
| SPI0 and the 16 MB data flash | Identity, unique ID, read, program, three erase sizes, status; counts any write into the factory area | Settings, codeplug and ID database tests | Busy times; your radio's own contents |
| LCD controller and ST7789 | Commands, address window, orientation, inversion, sleep, on/off | Pixel-exact V3 | Read-back |
| Keypad (16 keys), up and down, SK1, SK2, PTT, power knob, channel knob | Matrix through the pin mux; the knob's two contacts; the power knob's contact | Menus opened by key presses; channel changes by clicks; update mode entered with PTT and SK1 | Pin interrupts are not raised for single bits on the shared line (RadioFoundry scans the keys) |
| The two LEDs | As a person sees them (off, red, green, both = yellow), looked at once a millisecond, with the newest 64 changes kept | During a backup the twin shows what RadioFoundry's user guide describes: yellow in eighth-of-a-second phases while data moves, three green flashes when done, then the slow yellow blink (three checks in each backup scene; one planted defect) | Brightness; the keypad backlight as a light |
| The line PTT shares with the cable | The PTT pin is low while the key is down and during every 0 bit the computer sends; a held key reaches the UART as one break, and what the computer sends into it is lost | `tools/line_check.py` against RadioFoundry's measurements on a radio: 0x00 bytes back to back pull the pin low on 272 of 300 key scans (measured: 266), 0xFF on 33 (measured: 21). The firmware takes no press from traffic or from noise, and exactly one from a press. RadioFoundry's own `test_ptt_host_traffic` passes. 8 planted defects, 8 reported (`tools/line_mutate.py`) | The radio's own RF getting onto the cable; gaps a USB adapter leaves between bytes |
| ADC | Battery channel | `bat 648 7788mV` in `diag` | Other channels |
| DAC, PWM, cache, pin-mux block | Stored | Boot | Backlight level by PWM |
| FD6818 RF chip | Three-wire bus, register file, lock behavior of both RF sections, the two lock ranges and the gap, calibration | Firmware picks set-up A or B as real radios do; the lock-lost test | Transmit; AGC steps; AM (the air band) |
| The FM receiver (in the FD6818 model) | One carrier at the antenna: frequency, level in dBm, the sound on it (a tone or a WAV file), a CTCSS tone. The chip hears it while it receives, locked, within 6 kHz. Up to 16 more carriers without sound (`--stations`), for a scan or a band scope to find: on each frequency the chip reads the strongest within 6 kHz. Register 0x67 gives the level; 0x65 the noise reading, with the means RadioFoundry measured at 1, 3, 7, 12 and 20 dB SINAD, the scatter of single readings, and 8 on a strong carrier; 0x0C the weak-signal filter in use and "CTCSS found" (within the distance register 0x52 sets); the audio output carries the carrier's sound, with noise that falls as the signal rises, or the hiss of an empty channel, and goes to the speaker when the switch stands at the RF chip | `tools/rx_check.py`, 24 checks. The unmodified firmware shows the level, opens its squelch, turns the speaker to the RF chip and the amplifier on, and the recording holds the tone. On the classic RF section its squelch opens at 4, 12 and 19 dB SINAD on levels 1, 5 and 9, where RadioFoundry measured about 3-4, 11-12 and 19-20 on a radio: the twin supplies only the readings. A carrier one channel away is not heard; a CTCSS channel opens for its tone and one 0.8 Hz off, not for one 1.7 Hz off or none. The standard test tone comes out with the SINAD the model states (12 and 20 dB). `tools/rx_mutate.py`: 18 planted defects | Section 14, items 20 to 22. A second carrier, DCS, fading, and the modem's own copy of the received audio (APRS, VOX) |
| The transmitter: the two power amplifiers with their select pins, their drive (DAC channel B), the receive amplifiers' supplies | A band's amplifier is on while its select pin is high and the drive's DAC channel is powered and not 0. The twin is on the air while an amplifier is on and the RF chip is in transmit on a frequency it locks on. A record of every over: start, length, frequency, band, highest drive, and how long the RF chip had been in transmit when the drive came. Counters for what a radio must never do: an amplifier driven with no carrier, the other band's amplifier or both, a frequency outside 136 to 174 and 400 to 480 MHz, a receive amplifier's supply left on, the RF chip's own sub-audio tone on top of the modem's | `tools/tx_check.py`: on all five power levels and both bands the drive is the one the firmware names in its own `tx_drive` list; the order at key-up and at its end; the time-out timer, the transmit inhibit and the cap on a PTT held through the debug link; each counter provoked by hand through the firmware's debug pokes | The power in watts, the amplifier loop's rise and overshoot, harmonics, the antenna; DMR bursts, which need the modem's slot clock |
| The modem's FM transmitter (in the SoC model) and the RF chip's transmit audio stage | Runs while FM_PTT is set in FM mode. The voice comes from the codec's ADC (its mute, its gain), is clipped by the limiter and scaled by the transmit coefficient: 12.9 Hz x limiter x coefficient at 25 kHz, as RadioFoundry measured at three settings. The CTCSS tone comes from the tone table or the free step register, with 7.5 Hz of deviation for each step of its level field, as measured. The RF chip's stage then mutes or limits near 5.2 kHz. `--air-out FILE.wav` records what the carrier does, one sample for every 125 us: its deviation in quarters of a hertz, silence off the air | A 1 kHz tone at the microphone comes out at the deviation those figures give; a loud one is held to 1193 Hz on a 12.5 kHz channel and 5.2 kHz on a 25 kHz one; CTCSS at 375 Hz and 750 Hz of deviation, standard tones and others; the cable in the jack, the codec's mute and the RF chip's mute each leave a bare carrier | DCS and its turn-off code, the reverse burst, DTMF and single tones (the 1750 Hz burst), pre-emphasis and band-pass, the transmit RAM as the voice's source (APRS tones), everything in DMR |
| Modem (4FSK, FM, sync, slot clock, interrupts 29 to 33) | Stored | Boot | The large one: F4 and F5. Two HIL tests wait for it |
| Sound out: the modem's prompt FIFO, the codec's DAC and line out, the speaker switch, the amplifier, the volume knob | The FIFO as 128 bytes played at 8 kHz, "full" while no push fits; the codec's mute, gain and line-out enable; the switch between the codec and the RF chip's audio; the amplifier's power pin; the knob as a factor on the amplifier (the firmware cannot read it). Recorded as WAV files: the speaker and the line out, one sample for every 125 us of virtual time | `tools/audio_check.py`, 35 checks against RadioFoundry's source: the error beep is 400.00 Hz for 150 ms at peak 8000 (160 for each step of beep level 50) with 2 ms fades; two-note patterns with their gaps; the key beep on a key press and silence with key beeps off; the 4 s sweep, 150 to 3800 Hz, 7900 cycles, with no break at any of its thousand pushes; the firmware's queue counters stay 0; a quarter and zero volume; the monitor's routing; the same run twice gives the same file. RadioFoundry's `test_beep_counts` passes. 17 planted defects (`tools/audio_mutate.py`) | The RF chip's audio output (FM receive audio: needs a received signal); the modem's own FM playback and sidetone; the CPU-fed speaker buffer is modeled from the spec but no firmware here uses it; the race RadioFoundry measured, a push landing in the half being played; whether the cable in the jack also mutes the speaker |
| Sound in: the microphone, its switch, the codec's ADC, the modem's microphone buffer (interrupt 28) | A block of 80 samples every 10 ms while the firmware asks for them, with the interrupt and its clear; the switch between the FM path and the DMR path, both of which end at the codec's ADC (question 19); the codec's mute and gain; the sound at the microphone is silence, a tone or a WAV file; the cable in the jack cuts the microphone, as on the radio | The firmware's audio stream is paced by this interrupt: its block count is half the twin's, and a beep breaks up when the blocks come late (planted defects) | What the samples hold is from the spec only: RadioFoundry on this board reads no microphone level, and voice needs the AMBE codec, which is not in the repository. The cable's serial line leaking into the microphone input (measured on a radio: 18 dB) is not modeled |
| RDA5807M broadcast receiver | I2C slave, registers, tune and seek with their "complete" flag, stations on the air by a list | The firmware's broadcast test; "fault" reported when the chip is removed | Its audio |
| GPS module | NMEA sentences once a second, with or without a fix, at a scripted position; power pin | `gps yes 16/0`; the firmware powers an absent module off | Satellites in view, movement |
| Data flash contents | Erased, or a factory-fresh image with an invented calibration page | `cal factory`; PA drive and calibration tests | Done as a private copy: `--flash ../backups/DATE-TIME/q128.bin` (never written back). RadioFoundry starts on it, with the RF chip on its channel and no write below 0x700000. Still to do: a check that reads your radio's calibration values against the notes |
| Boot ROM (`--boot rom`) | Its serial protocol, not its code: the greeting 0.6 s after power-on, the 48 ms wait for the answer, blocks into RAM with their checksum, the refusals, the start of the loaded program; otherwise the 4 bytes it sends before it starts the flash contents | RadioFoundry's `stubtool.py`, unchanged, loads its RAM program through it and backs up or installs; a late answer is turned away as on the radio. `tools/rehearse.py`, with planted defects in `tools/rehearse_mutate.py` | Section 14, item 12; any command the spec does not list |
| Vendor boot loader (`--boot rom`) | Its behavior, not its code: the clock and flash state it hands over, the start of the application, and update mode when PTT and SK1 are held at power-on (the nine documented steps, one erase of the application area, 1 KB blocks with their checksum) | RadioFoundry's `serial_loader.py`, unchanged, installs an image through it and writes the first one back | Its timing other than the measured erase; its LED; what it does with input the spec does not describe. The real loader's own code never runs here, so a fault in it cannot show |
| Voice codec | Absent in a plain build. With your radio's own codec merged in by RadioFoundry's tool (the private image in `backups/derived-DATE/`), the firmware finds it and names it | `codec=absent`; with the private image the firmware's version answer says `codec: dm32-050` | Its code has not run yet: that needs the modem's DMR side |
| Real-time clock, on the chip's I2C master 2 | The port as RadioFoundry's notes give it (target address, data and command register, the start bit, the flags), and the clock at address 0x70: seconds, minutes, hours and a 16-bit day count that follow virtual time; a time loaded through the load registers; run and stop; the flag that marks the time valid. It runs on through power-off and every reset, as on its coin cell. `--rtc` starts it already set | `tools/rtc_check.py` reads and sets it by hand, register by register; the vendor's firmware sets the port up. RadioFoundry's firmware for this radio never touches it | Its interrupt; registers the notes do not name (stored and counted); how long a transfer takes (question 29). A clock on the screen is a feature for our own version |
| eFuse, on SPI master 3 | Eight bytes, one for each frame clocked, from the first at every chip select. All 00 unless `--efuse` gives them | `tools/rtc_check.py`; the vendor's firmware reads its eight bytes and goes on | What a radio's eFuse holds (question 28) |
| Authentication chip (I2C address 0x7A on pins PTA5 and PTA6) | Absent: nothing answers. RadioFoundry never talks to it | The vendor's firmware calls it 72 times and then stays dark (section 12) | Nothing, by decision: its answers need a secret inside the chip |

## 14. What no document settles (to be measured on the radio, check V5)

The twin counts every time a run reaches case 1, 3 or 11, and `boot_check.py` requires the counts to be 0, so a run
says whether an open question touched it.

Two independent readings of the sources fed this list: `refs/notes/csky_model.md` (the instruction manual alone: what
it states, what it leaves out, 64 doubts) and `refs/notes/hrc7000_boot_requirements.md` (what the firmware needs of
the chip). Where the manual contradicts itself, the twin follows what the toolchain's own disassembler does (V1).

| # | Question | The twin's choice | Why it matters |
|---|---|---|---|
| 1 | `rotl` by a count above 31 | The manual: result 0. `--rotl-mod32` gives the other answer | The compiler builds a rotate right by n as a rotate left by 32 - n and expects a rotate by 32 to change nothing. If the manual is right, C code that rotates right by 0 is miscompiled for this chip. The image has 7 register-count rotates, none of this kind; the boot run executed 0 |
| 2 | Exception entry beyond what the firmware shows: an exception with EE clear, EPC for `trap`, low bits of vector entries | Unrecoverable-error vector; the instruction itself; ignored | Fault handling |
| 3 | An unaligned load or store | Performed, and counted | 0 in 1.09 billion instructions of compiled C: the compiler does not emit them |
| 4 | Two interrupt sources waiting at once | Lowest source number first | Ordering under load |
| 5 | Timer period: LOAD or LOAD + 1 ticks | LOAD + 1 | 12 parts per million on the tick |
| 6 | UART FIFO depth and thresholds | 16 bytes; the levels the FIFO control register names | Throughput of the link |
| 7 | What makes the newer RF section lock; whether a frequency written without a new calibration locks | Register 0x37 bit 15, which only set-up B writes; yes | Only the outcomes are documented |
| 8 | Cycles per instruction | 2, fixed | How fast the twin's clock runs against the radio's |
| 9 | State the boot loader leaves | Supervisor mode, interrupts off, registers 0 | The first instructions |
| 10 | `divs` of 0x80000000 by -1; access to an address nothing answers at | 0x80000000; read 0, counted | Fault paths |
| 11 | User mode: the chip keeps a second stack pointer for it (R14 is banked, CR<14,1>) | One stack pointer; every switch to user mode is counted | RadioFoundry runs wholly in supervisor mode (0 switches in every run). Another firmware may not |
| 12 | What the boot ROM does after a watchdog or soft reset: whether it greets again, after how long, at which line rate | It greets again after 0.6 s at 115200 baud | Every restart of a real radio passes through it, and so does the last step of an install (`--boot reset`) |
| 13 | Whether a watchdog reset clears the clock manager and the flash controller's mode | As at power-on. A soft reset keeps them, as the spec says | Whether the loader finds the chip on the oscillator or on the PLL |
| 14 | Timing the spec gives no number for | Boot ROM: 4 ms to acknowledge a block, 1 ms for a short frame. Loader: 50 ms to start the application, 35 ms to acknowledge a block, 12.6 s for the erase (measured by RadioFoundry). PLL lock: 100 microseconds | How long a backup or an install takes on the twin against the radio; nothing in the rehearsals depends on the exact values |
| 17 | The prompt FIFO beyond what was measured: when it starts to play, what it does with its contents while play is off, what the DAC gets when it runs out, whether the address inside its window matters | It plays as soon as it holds a sample; it keeps its contents; silence; the address does not matter | A real radio may start a beep a few milliseconds earlier or later, or replay old samples |
| 18 | The two PCM buffers: when the first block comes after the bit is set, the byte order of a sample, how a speaker block is timed | 10 ms after; low byte first; played in the 10 ms after it was taken | Only the microphone block's timing is exercised by RadioFoundry |
| 19 | Whether the microphone reaches the codec with its switch at the FM path, how the two paths differ, and whether the cable in the jack mutes the speaker as it cuts the microphone | Yes, with the same sound on both paths; no. RadioFoundry's driver silences the FM microphone with the codec's mute, and its board file holds the microphone's deviation with the modem's limiter, so the FM path ends at the codec too. Its pin table's wording ("to analog FM path vs to DMR codec") can be read the other way, and until this entry the twin did | VOX and the microphone meter in FM, how much of the cable's line gets into each path, and whether a beep can be heard with the cable in |
| 20 | How sensitive the receiver is, and how fast the signal's quality rises with its level | 12 dB SINAD at -119 dBm in every band; 1 dB of SINAD for each dB of level, up to 50 dB | Where on the dBm scale the squelch opens. A real FM receiver gains quality faster than that just above its threshold. RadioFoundry measured 12 dB SINAD only out of band (-109 to -114 dBm at 550-580 MHz) |
| 21 | The noise reading on the newer RF section (your radio's kind), and on any radio between 20 dB SINAD and a strong carrier | The classic section's measured means and scatter for both; past 20 dB at the last measured slope, down to the 8 one other radio read on a strong carrier; a rise of 12 where the chip changes filters at -91 dBm, as measured | The firmware reads the newer section's noise without asking which filter the chip uses. With the twin's choices, squelch levels 8 and 9 on the newer section shut or chatter for a carrier between about -91 and -89 dBm, and are open on either side (level 5 is not affected). It may be the twin's choices and not the radio: one signal generator sweep on a radio with the newer section would say |
| 22 | The level of the RF chip's audio output, and what its level register (0x48) does | Full deviation gives half of full scale; an empty channel's hiss peaks at a quarter; bits 3:0 scale the output in sixteenths | How loud received audio is against a beep in the recordings. Nothing in the firmware depends on it |
| 23 | How loud the microphone comes out on the carrier below the limiter, and what a 12.5 kHz channel does to the voice | The limiter counts in sixteenths of the ADC's full scale and clips; below it a sample gives 12.9 Hz x the coefficient for each sixteenth; 12.5 kHz halves the voice (one measurement fits: voice peaked at 1.3 kHz with limiter 5 and coefficient 0x25, 1.19 kHz by this rule) | The voice's deviation in the air recording. What the firmware sets (limiter, coefficient, gain, tone) is read exactly either way |
| 24 | The modem's pre-emphasis and band-pass in transmit | Left out: the voice passes flat | The voice's spectrum in the air recording |
| 25 | The RF chip's transmit audio stage: whether its limit follows its register field, and how strong the chip's own tone is | 5.2 kHz x field / 0x318, clipping; 375 Hz at gain 0x45 | Only how a firmware fault would sound: RadioFoundry writes one value and keeps the chip's tone off |
| 26 | How long the synthesizer needs from receive to transmit before an amplifier may be driven | Not judged. The twin records the time the firmware gave it: 0.4 to 1.1 ms with RadioFoundry on the newer RF section, over the runs so far. Its code asks for 1 ms there, as one scheduler tick (`hal_delay_ms(1)` in `tx()`), and a wait of one tick ends at the next tick, which can be at once | Whether a firmware that drives the amplifier sooner would splatter on a radio: the twin shows the time, a radio and a spectrum analyzer give the verdict |
| 27 | From which drive up an amplifier gives power, and how much | Any drive above 0 counts as on the air; no power is computed | A ramp's first steps count as on the air. Output power against drive needs a wattmeter on a radio |
| 28 | What a radio's eFuse holds, and what the vendor's firmware does with the eight bytes | Eight bytes of 00 unless `--efuse` gives them | The vendor's firmware reads them just before its copy-protection check. RadioFoundry does not read them. One read on the radio, eight frames through a debug poke, settles the contents |
| 29 | The real-time clock beyond the notes: its interrupt, the registers not named, how long a transfer takes, what a load does to the second that is running, which day its count starts from | No interrupt; stored and counted; no time; a load starts a new second; the firmware's choice | A firmware clock that waits for the interrupt or times a transfer would behave differently on the radio. To be measured when our version gets a clock |
| 30 | What the chip does while the PLL register holds no setting and the chip runs from the PLL | The clocks run on as they were; counted (`pll_rewritten_in_use` in the report), and the report says if the register is still blank | The vendor's firmware does this at every start, for a few instructions, so on the radio it is harmless that briefly. A firmware that left the register blank would run at a rate the twin cannot know |
| 31 | How long the receiver's strength reading needs after a retune before it belongs to the new frequency, and how steady it is on an empty channel, on the newer RF section | The reading follows the frequency 2 ms after the retune and is the same number every time | Our band scope reads a step on the first status poll 45 ms or more after a retune, the wait RadioFoundry measured for scanning on the older RF section. If the newer one needs longer, a strong signal smears into the steps after it; if readings jitter, the picture is noisy. Measure with the scope itself on a known signal: its debug link section gives every step's reading |
| 32 | How the strength reading maps to dBm on this radio | value / 2 - 160, RadioFoundry's figure, which it calls uncalibrated here | The scope's scale and the levels in the log. Until measured against a signal generator they compare signals with each other only |
| 16 | What the boot ROM and the loader do with a break or a badly framed character (a held PTT key at power-on gives one) | They pass over it | Update mode is entered with PTT held, so its first character is a break |
| 15 | The SPI ports beyond what RadioFoundry's code shows: FIFO depth, and when the program flash port lets go of chip select | 32 entries; chip select is held from the first frame after the port's select register is set until that register is cleared, which is how RadioFoundry's RAM program drives it on real radios | A program that drives the port another way could work here and fail on the radio, or the reverse |

`tests/cpu/s_insn.c` and `s_sys.c` are written to run on the radio as they are: they print the answers to 1, 2 and
10.

