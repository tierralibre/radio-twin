<!-- SPDX-License-Identifier: MIT -->

# The radio twin

An instruction-level model of the Baofeng DM-32UV: the CK803S processor, the HR_C7000 chip around it, and the
chips on the board. It runs the **same firmware image the radio runs**, byte for byte, on a computer. Nothing is
recompiled for the host and nothing in the image is patched.

It exists so that firmware can be changed, tested and measured without a radio on the desk, and so that every step
that could harm a radio is rehearsed first where it can harm nothing.

The plan, the safety rules and the milestones are in [`../SPEC.md`](../SPEC.md).

## Build and run

```
make                      # build/twin-dm32, build/twin-run, build/twin-dis (C99, no dependencies)

build/twin-dm32 --fw IMAGE.bin --run-ms 3000 --shot home.png          # boot and take a screenshot
build/twin-dm32 --fw IMAGE.bin --at 2500:tap=green --at 3000:shot=menu.png
build/twin-dm32 --fw IMAGE.bin --gps 52.37,4.90 --fm 98.5,101.2 --at 3000:turn=2   # a GPS fix, two stations, the knob
build/twin-dm32 --fw IMAGE.bin --run-ms 0 --uart-tcp 7632             # the programming cable as a socket
python3 RADIOFOUNDRY/tools/rfoundry_debug.py --port socket://127.0.0.1:7632 version
python3 -m pytest RADIOFOUNDRY/tests/hil --radio-port socket://127.0.0.1:7632
```

`IMAGE.bin` is an application image as it is flashed at 0x0300C000, for example RadioFoundry's
`build/dm32/rfoundry_dm32.bin`. The head of `src/host/twin_dm32.c` lists every option. Each run ends with a JSON
report: time, instructions, exceptions, interrupts, every access to an address no device answers at, the display,
both flash chips (with counts of writes into the vendor's loader and into the factory area), the boot stages, the
clocks, power, the RF chip, the pins and the serial bytes.

### From power-on, as on the radio

```
tools/make_progmem.py --fw IMAGE.bin --fill random -o build/progmem.bin      # a whole 1 MB program flash
build/twin-dm32 --progmem build/progmem.bin --boot rom --run-ms 3000 --shot home.png
```

With `--boot rom` a reset starts where the chip does: the boot ROM greets on the programming cable and waits 48 ms
for an answer, then the radio's loader starts the application, or stays in update mode when PTT and SK1 are held.
Both are models of what RadioFoundry's hardware spec documents of them, not their code (`../SPEC.md` section 13).
`make_progmem.py` puts bytes of a fixed pseudo-random sequence where a radio holds the vendor's loader: a stand-in,
marked as such in the file, never to be flashed to a radio.

### With a backup of your own radio

A backup made with `../loop/backup_radio.py` is two files, a program memory and a data memory. Both are private:
never committed, never uploaded. The twin only reads them.

```
B=../backups/DATE-TIME
build/twin-dm32 --fw IMAGE.bin --flash $B/q128.bin --rf newer        # RadioFoundry on your radio's own data memory
build/twin-dm32 --progmem $B/progmem.bin --flash $B/q128.bin --shot at5s.png --run-ms 5000 --report r.json
```

The second line starts the vendor's own firmware, as a black box: the twin never shows its instructions and we do
not read them. It brings the display up, reads the data memory and the eFuse, then calls the radio's
copy-protection chip, which the twin does not have, and stays dark. That is as far as it goes, by decision
(`../SPEC.md` section 12). `../radiofoundry/tools/hrc7000_codec.py --stock $B/progmem.bin` merges the radio's own
voice codec into a RadioFoundry image; keep the result with the backup, it is private too.

### A radio on the desk, without the radio

```
build/twin-dm32 --progmem build/progmem.bin --flash build/factory_flash.bin --boot rom --knob off \
                --uart-tcp 7632 --control-tcp 7633 --run-ms 0 &
python3 RADIOFOUNDRY/stub/stubtool.py socket://127.0.0.1:7632 --board dm32 --progmem backup.bin &   # waits for power
printf 'knob=on\n' | nc 127.0.0.1 7633                # switch the radio on
printf 'tap=green\nshot=menu.png\nreport\n' | nc 127.0.0.1 7633
```

The control port takes the actions of `--at` as lines, at once, plus `report` (the whole state as JSON) and `quit`.
A person, a test or an agent drives the twin through it while a tool talks on the cable. `tools/twinctl.py` does the
typing: `tools/twinctl.py 7633 knob=on wait=3 tap=green shot=menu.png report=boot.stage`. Tools that open only a
serial device get one with `--uart-pty LINK` (`serial_loader.py --port LINK`).

### Hearing it

```
build/twin-dm32 --fw IMAGE.bin --flash build/factory_flash.bin --run-ms 5000 --at 3500:tap=1 --audio-out beep.wav
```

`beep.wav` is what the speaker gave: 8 kHz, 16 bits, one sample for every 125 us of virtual time, silence included
(here the key beep, 1000 Hz for 25 ms, a little after 3.5 s). `--lineout-out FILE.wav` records the codec's line out,
before the speaker switch and the amplifier. Both files are made whole twice a second and at every `report`, so they
can be read while the twin runs; `report=audio` gives the sample count now, the FIFO's counters, where the two
switches stand and whether the amplifier has power. Actions: `volume=0..100` (the knob; the firmware cannot read
it), `mic=tone:HZ:PEAK`, `mic=FILE.wav`, `mic=off` (the sound at the microphone), `audio-out=FILE.wav` (a new
recording from now). With a cable served (`--uart-tcp`, `--uart-pty`) the microphone is cut, as on the radio, where
the cable sits in the speaker/microphone jack; `miccut=off` lets a test have both.

### Something to receive

```
build/twin-dm32 --fw IMAGE.bin --flash build/factory_flash.bin --run-ms 6000 \
    --air 145500000,-100,tone:1000:19660 --audio-out heard.wav
```

`--air HZ,DBM[,SOUND][,ctcss:HZ]` puts one carrier at the antenna: its frequency, its level, the sound on it (as for
the microphone: a tone or a WAV file; 32767 is the channel's peak deviation, so `tone:1000:19660` is the standard
test tone) and a sub-audio tone. The firmware does the rest, as on the radio: on the channel the image starts on
(145.500 MHz) it shows -100 dBm, opens its squelch and plays what it hears, with the noise a signal of that strength
has. The action `air=...` changes the carrier while the twin runs, `air=off` takes it away, and `report=air` says
whether the receiver hears it and at what signal quality. With the monitor open on an empty channel the speaker
hisses.

`--stations HZ:DBM[,HZ:DBM ...]` adds up to 16 more carriers, without sound: a band with something on it, for a
scan or a band scope to find. On each frequency the receiver reads the strongest carrier within 6 kHz, the one with
sound included. The action `stations=...` replaces the list while the twin runs and `stations=off` empties it. The
report's `air` part lists them and says which kind the receiver hears now (`heard_which`: `carrier`, `station` or
`none`) and at what level.

```
build/twin-dm32 --fw ../ours/build/dm32/rfoundry_dm32.bin --flash build/factory_flash.bin --run-ms 0 \
    --air 145600000,-70,tone:1000:19660 --stations 144900000:-95,145212500:-85,146100000:-60 --uart-tcp 7641
```

### Something to send

```
build/twin-dm32 --fw IMAGE.bin --flash build/factory_flash.bin --run-ms 6500 --mic tone:1000:1500 \
    --at 4000:press=ptt --at 5500:release=ptt --air-out sent.wav --report sent.json
```

Press PTT and the firmware transmits, as on the radio: it takes the receive amplifier's supply away, puts the RF chip
in transmit, selects the band's power amplifier and gives it the drive of the power level. Nothing leaves the
computer: the twin's "air" is a record. The report's `tx` section says whether the twin is on the air, on which
frequency, with which amplifier and which drive, what the modem sends with it (the CTCSS tone and its deviation, the
limit on the voice), and it keeps every over: when, how long, the highest drive. `--air-out FILE.wav` records the
carrier itself, one sample for every 125 us: its deviation at that moment in quarters of a hertz (10000 is 2.5 kHz),
silence while the twin is off the air.

`tx.never` counts what a radio must never do: an amplifier driven without a carrier, the other band's amplifier, a
frequency outside the bands, a receive amplifier left on, the RF chip's own tone on top of the modem's. With
RadioFoundry's firmware they all stay 0. A change to the firmware that breaks the order at key-up shows there, before
it reaches a radio.

With a cable attached (`--uart-tcp`, `--uart-pty`) the microphone is cut, as on the radio; `miccut=off` undoes that.
Only FM is sent. The numbers in the recording rest on RadioFoundry's measurements where there are any (the CTCSS
tone's deviation, the limiter) and on assumptions where there are none (how loud the microphone comes out below the
limiter): `../SPEC.md` section 14, questions 19 and 23 to 27.

### The front panel

```
tools/panel.py --fw IMAGE.bin          # then open http://127.0.0.1:7700/ in a browser
```

The twin as a radio on a bench. The page shows its display, live; its keys, PTT and the side keys answer the mouse
and the keyboard (digits, arrows, Enter for Menu, Esc for Back, Space held for PTT); the channel and power knobs
turn; the light is the radio's light; "Listen" plays its speaker; and a signal generator feeds its antenna
(frequency, level, a tone on the carrier, CTCSS). While PTT is held, "The radio now" says what the twin sends: the
frequency, the amplifier, its drive, the CTCSS tone. If the firmware ever drives the transmitter as a radio must not
be driven (an amplifier with no carrier, the wrong band), a warning line says so. The firmware does everything you
see: the page only presses keys and reads lights. RadioFoundry's tools can use the same twin's cable meanwhile, at the address the page shows.

The page is one file (`panel/index.html`) that fetches nothing from outside. `tools/panel.py` serves it to this
computer only, and passes on only what a hand could do to a radio: keys, knobs, the battery, and the two signal
sources. An action that names a file is turned away, and so is a request that does not come from the page itself.
The web version ([`../web/`](../web/README.md)) is the same radio with the twin inside the page: the twin compiled to
WebAssembly, nothing to serve but files, and a loader for a visitor's own firmware file.

### Showing the panel to someone else

The server stays on this computer. A proxy on the same computer carries it out; with Tailscale:

```
tools/panel.py --fw IMAGE.bin --flash build/factory_flash.bin --also-as NAME.TAILNET.ts.net:10000   # the name people will use
tailscale funnel --bg --https=10000 http://127.0.0.1:7700     # the internet; `tailscale serve` for the tailnet only
tailscale funnel --https=10000 off                            # take it off again
```

`--also-as` names the address the proxy is reached by, port included unless it is 443: the server answers that name
too and still turns away every other. Everyone with the address sees and works the same twin. Run a shared twin from
the stand-in data flash, never from a copy of a radio's own: its screens would show that radio's channels and
identity. Funnel serves ports 443, 8443 and 10000 only.

## Layout

| Path | What |
|---|---|
| `src/cpu/` | C-SKY V2 decoder, interpreter and disassembler for the CK803S |
| `src/soc/` | The HR_C7000: memories, interrupt controller, timers, watchdog, GPIO, UARTs, SPI, LCD controller, ADC |
| `src/chips/` | Parts on the board: SPI data flash, ST7789 display, FD6818 RF transceiver, RDA5807M broadcast receiver, the GPS module |
| `src/board/` | The DM-32UV: which chip is on which pin, keys, power knob, channel knob, battery |
| `src/host/` | The command line program (`twin_dm32.c`) with the serial socket, the same radio for a web page (`twin_web.c`), the PNG writer |
| `tools/` | The checks below and their helpers |
| `tests/cpu/` | Programs that run on the CPU model and natively, and must print the same text |

## How we know it is right

Every check has a counterpart that plants a defect and requires the check to fail. A check that cannot fail is
not counted.

A check that could not run says so and never reports a failed check: a line starting `HARNESS` and exit status 3
(a planted-defect run then prints `BROKEN`, and that entry is not counted as caught). The usual cause is a port
another program on the computer holds: each check takes two or four ports in a row from `--port`, looks first
whether they are free (`tools/ports.py FIRST COUNT` does the same by hand), and names the taken one. To run parts
of a planted-defect suite side by side, give each part its own `--slice`, `--port` and `--work`.

| Check | Command | What it compares |
|---|---|---|
| V1 decoder | `tools/v1_decoder_check.py LISTING.dis` | Every instruction of a built image, and random instances of every instruction form in the manual, as decoded by the twin and by the toolchain's `objdump` |
| V2 instructions | `tools/v2_run.py` | C programs compiled for the radio's CPU at five optimization levels and run on the twin, against the same programs run natively; per-instruction tests against a model written from the manual's text |
| V2 can fail | `tools/v2_mutate.py` | 83 defects planted in the interpreter, one at a time: each must be caught |
| V3 boot and screen | `tools/boot_check.py --fw IMAGE.bin --debug-tool .../rfoundry_debug.py` | The image boots clean on both RF sections; PING is answered; two runs are identical; the firmware's own screenshot equals the twin's display, pixel for pixel; the GPS, the knob and the broadcast chip as the firmware reports them, with and without the chip |
| V3 can fail | `tools/chips_mutate.py --fw IMAGE.bin --debug-tool ...` | 10 defects planted in the chip and board models: each must be reported |
| The PTT line | `tools/line_check.py --fw IMAGE.bin --rf RADIOFOUNDRY` | The line the PTT key shares with the programming cable, against RadioFoundry's measurements on a radio and the firmware's own counters: bytes from the computer pull the pin low and make no press, a held key makes one break and one press, a host at another bit rate is read as flagged characters |
| The PTT line can fail | `tools/line_mutate.py --fw IMAGE.bin --rf RADIOFOUNDRY` | 8 defects planted in the line model: each must be reported |
| Sound | `tools/audio_check.py --fw IMAGE.bin --rf RADIOFOUNDRY` | What the firmware plays comes out of the twin's speaker as RadioFoundry's source says it sounds: frequency, length, level and fades of its beeps, a 4 s sweep with every sample in order, the volume knob, the amplifier and the speaker switch, the same file from the same run |
| Sound can fail | `tools/audio_mutate.py --fw IMAGE.bin --rf RADIOFOUNDRY` | 17 defects planted in the sound path: each must be reported |
| Receiving | `tools/rx_check.py --fw IMAGE.bin --rf RADIOFOUNDRY` | A carrier on the air reaches the firmware as the readings RadioFoundry measured on a radio: its level, the noise reading's mean at five signal qualities and its scatter. The firmware's squelch then opens where it was measured to open (levels 1, 5 and 9), a CTCSS channel opens for its tone only, and the speaker gives the carrier's tone with the stated signal quality |
| Receiving can fail | `tools/rx_mutate.py --fw IMAGE.bin --rf RADIOFOUNDRY` | 18 defects planted in the receiver model: each must be reported |
| Our band scope | `tools/scope_check.py` (our firmware, `../ours`) | A talker and seven stations on the air. The scope is opened with the radio's keys and must show each signal on its step at its level and -125 dBm on every other step, read 20 steps a second with the speaker shut, draw the bars to match, listen on the strongest step and follow the knob to the talker (whose tone must come out of the speaker, and no tone on a station), keep or give back the VFO on Back, and take a memory channel into the VFO and back. 37 checks |
| Our band scope can fail | `tools/scope_mutate.py` | 23 defects planted in the stations on the air, the option, the action and the report: each must be reported. The firmware's side has its own: `../loop/fw_scope_mutants.py`, 43 defects planted in the firmware's source and caught by its host tests |
| Transmitting | `tools/tx_check.py --fw IMAGE.bin --rf RADIOFOUNDRY` | PTT puts the twin on the air on the channel's frequency through the right band's amplifier, at the drive the firmware names for each of its five power levels, with the RF chip in transmit before the drive comes and the receive amplifiers off. The carrier carries the microphone at the deviation the modem's figures give, held by its limiter at 12.5 and 25 kHz, and a CTCSS tone at 375 or 750 Hz of deviation; the cable in the jack, the codec's mute and the RF chip's mute each leave a bare carrier. The time-out timer, the debug link's time cap, the transmit lock and the power knob each end or refuse an over. What a radio must never do (an amplifier with no carrier, the wrong band, out of band, a receive amplifier on while sending) is provoked by hand and counted. Both RF sections; the same run twice gives the same recording |
| Transmitting can fail | `tools/tx_mutate.py --fw IMAGE.bin --rf RADIOFOUNDRY` | 33 defects planted in the transmitter model: each must be reported |
| Clock, eFuse, PLL | `tools/rtc_check.py --fw IMAGE.bin --rf RADIOFOUNDRY` | What the vendor's firmware uses of the chip and RadioFoundry's does not, worked by hand through the firmware's debug pokes: the real-time clock on its I2C port (read, set, stopped, midnight, the coin cell through power-off), the eFuse's eight bytes, a PLL register rewritten while in use |
| Clock, eFuse, PLL can fail | `tools/rtc_mutate.py --fw IMAGE.bin --rf RADIOFOUNDRY` | 39 defects planted in those models, the options and the report: each must be reported |
| The front panel | `tools/panel_check.py --fw IMAGE.bin` (needs Chrome) | A headless browser works the page with real mouse presses and key strokes: its display is the twin's screenshot, pixel for pixel; the Menu key, Back and a digit reach the firmware; PTT held lights the red light, by mouse and by the space bar, and the page says what the twin sends; "Put it on the air" opens the squelch and lights the green light; "Listen" is served the twin's recording byte for byte; the level slider, the power knob; the server turns away actions that name files and requests not from its own page; and a transmitter driven as a radio's must not be brings up the page's warning |
| The front panel can fail | `tools/panel_mutate.py --fw IMAGE.bin` | 23 defects planted in the server and the page: each must be reported |
| Rehearsals | `tools/rehearse.py --rf RADIOFOUNDRY` | What will be done to a radio, done to the twin by RadioFoundry's own tools, unchanged: backup of both memories through the boot ROM (the files against the twin's chips, byte for byte), the same with `--slow-cable`, an answer that comes too late, the one-command backup procedure `../loop/backup_radio.py`, an install through the boot ROM (over stock firmware RadioFoundry's tool first refuses, and must have written nothing; then with its override), an install through the vendor's update mode and the way back, the update-mode probe that writes nothing, an install cut off halfway (the loader must still answer and take the image again), and the way back through the boot ROM. `--stock-progmem FILE` starts from a private backup of a radio instead of the stand-in. After each: what the chips hold, and that nothing wrote to the vendor's loader or the factory data |
| Rehearsals can fail | `tools/rehearse_mutate.py --rf RADIOFOUNDRY` | 29 defects planted in the boot ROM, clock, flash port, flash chip, LED and loader models: each must be reported by a named scene |
| The twin in a browser | `tools/web_check.py --fw IMAGE.bin` (needs `emcc` and Node) | The WebAssembly build against `twin-dm32`, on one scripted quarter of a minute with keys, a signal, PTT and a power cycle: the whole report equal (every instruction counted), four screenshots and the data memory byte for byte, the display as the page gets it, the speaker's sound sample for sample, in one call and in 16 ms steps; a start through the boot ROM with the classic RF section; the CPU's test programs on the WebAssembly build, line for line |
| The twin in a browser can fail | `tools/web_mutate.py --fw IMAGE.bin` | 15 defects planted in the browser's host program and in the model as another compiler might get it wrong: each must be reported |
| The web page | `tools/web_page_check.py --fw IMAGE.bin` (needs Chrome) | A headless browser works the built page (`../web/dist`) with real mouse presses, key strokes and files: the display is `twin-dm32`'s screenshot, pixel for pixel; the radio's clock keeps step with the wall's; a signal opens the squelch, and three seconds of listening queue three seconds of sound without a break; a loaded firmware file, a 1 MB program memory and a 16 MB data memory are each what then runs (a mark put into the data memory comes back in a saved copy); no request carries any of a loaded file; the browser holds the page to the folder's security policy; an action that is not a hand's does nothing. 41 checks |
| The web page can fail | `tools/web_page_mutate.py --fw IMAGE.bin` | 22 defects planted in the page, the worker and the headers: each must be reported |
| V4 behavior | RadioFoundry's `tests/hil` over the socket (`../loop/gates.py --only G3 --hil all`) | The project's hardware-in-the-loop suite, unchanged. 2026-12-19: 301 passed, 3 failed, 403 skipped; the failures and their reasons are in `../loop/known_failures.md` |
| V5 reality | not yet run: needs the radio | The same programs and requests on the radio and on the twin |

## What it does not model yet

The modem's DMR side: FM is received (one carrier, with its sound and a CTCSS tone) and sent (voice and CTCSS),
but no DMR in either direction, no DCS, no DTMF and no 1750 Hz burst, and two twins do not hear each other yet. `SPEC.md` section 13 lists every device with its state. The chip's USB controller is not modeled: RadioFoundry's DM-32
code does not use it. The radio's copy-protection chip is not modeled either, by decision: the vendor's own firmware
starts on the twin, calls that chip, gets no answer and stays dark (`SPEC.md` section 12). The real-time clock and the
eFuse are modeled (`--rtc`, `--efuse`), though RadioFoundry's DM-32 code uses neither. User mode's own stack pointer is not modeled (RadioFoundry runs
everything in supervisor mode); a run that leaves supervisor mode is counted in the report.

A twin's data flash starts erased, which no real radio's is. `tools/make_factory_flash.py OUT.bin` writes a
factory-fresh image with an invented calibration page; pass it with `--flash`. A private copy of a real radio's
flash goes the same way.
Behavior of the processor that no document settles is listed in `SPEC.md` section 14; the twin counts every time a
run touches one of those cases, so a run says whether an open question affected it.

## Rules

- Clean room: models are written from RadioFoundry's `docs/spec`, public datasheets and the processor vendor's
  public instruction guide. No vendor firmware is disassembled and no other firmware's source is read.
- Never in this tree: vendor firmware, flash dumps of a radio, voice codec code, recordings.
- A firmware image is data to the twin. Images from other projects run as black boxes.
