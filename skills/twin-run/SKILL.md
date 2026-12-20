---
name: twin-run
description: Run a Baofeng DM-32UV firmware image on the Radio Twin and see what the firmware did - screenshots, the JSON report, the speaker as a WAV file, signals on the air, key presses at set times, a live control port, the programming cable as a socket. Use when asked to try, boot, debug, screenshot, measure or reproduce anything a DM-32UV firmware image does, without a radio.
---

# Running firmware on the twin

The twin is an instruction-level model of the radio: the CK803S processor, the HR_C7000 chip and the chips on the
board. It loads the same `.bin` that is flashed to a radio. Nothing is recompiled or patched for the twin, so a
result on the twin is a result about that image.

A run is a pure function of the image, the two flash files and the actions given: the same inputs give the same
run, bit for bit. Time is the radio's own (virtual) time.

## Build once

```
make -C twin                         # twin/build/twin-dm32, twin-run, twin-dis: C99, no dependencies
twin/tools/make_factory_flash.py twin/build/factory_flash.bin    # a data memory with an invented calibration
```

Never rebuild `twin/build/twin-dm32` while a check, a gate or a panel is using it.

## One run, from the command line

```
twin/build/twin-dm32 --fw IMAGE.bin --flash twin/build/factory_flash.bin \
    --run-ms 6000 --at 3000:tap=green --at 4000:shot=menu.png --report run.json --quiet
```

- `IMAGE.bin` is an application image as flashed at 0x0300C000 (`build/dm32/rfoundry_dm32.bin` of a firmware tree).
- `--at MS:ACTION` does one thing at a time on the radio's clock. May be repeated.
- Keys: `green red up down left right 0-9 star hash sk1 sk2 ptt`, as `tap=KEY` (150 ms), `press=KEY`, `release=KEY`.
- Other hands: `knob=on|off`, `battery=in|out`, `turn=N` (channel knob), `volume=0..100`.
- The world: `air=HZ,DBM[,tone:HZ:PEAK][,ctcss:HZ]`, `stations=HZ:DBM,...`, `mic=tone:HZ:PEAK|FILE.wav|off`,
  `--gps LAT,LON`, `--fm MHZ,...`, `--rf classic|newer`.
- What comes out: `shot=FILE.png`, `--audio-out FILE.wav` (the speaker), `--air-out FILE.wav` (what the twin sends),
  `flash-out=FILE`, `--uart-log FILE`, `--trace-mmio FILE`.

The head of `twin/src/host/twin_dm32.c` lists every option and action. Read that list before guessing a name.

## Read the report first

`--report FILE.json` (or `report` on the control port) is the whole state. What to look at before anything else:

| Field | Meaning |
|---|---|
| `exceptions`, `unmapped_accesses` | Must be 0. Anything else: the firmware faulted, or touched an address no device answers at |
| `stopped`, `stop_reason`, `resets` | Whether the run ended early, and how often the chip restarted |
| `display` | On, backlight, pixels written |
| `data_flash`, `program_flash` | Writes, erases, and counts of writes into the vendor's loader and the factory area: must stay 0 |
| `rf_chip`, `air`, `audio`, `tx` | Receiver frequency and lock, what is heard, the speaker, what is sent |
| `tx.never` | What a radio must never do while sending. Every counter must be 0 |
| `cpu_open_questions` | Whether the run touched processor behavior that no document settles |

Look at a screenshot with your own eyes before describing a screen. A PNG that exists is not a screen that is right.

## A radio that stays on: the control port and the cable

```
twin/build/twin-dm32 --fw IMAGE.bin --flash twin/build/factory_flash.bin --run-ms 0 \
    --control-tcp 7633 --uart-tcp 7632 &
twin/tools/twinctl.py 7633 wait=3 tap=green shot=menu.png report=rf_chip.frequency_hz
python3 FIRMWARE_TREE/tools/rfoundry_debug.py --port socket://127.0.0.1:7632 version
twin/tools/twinctl.py 7633 quit
```

- `--control-tcp` takes the actions of `--at` as lines, at once, plus `report` and `quit`.
- `--uart-tcp` is the programming cable. RadioFoundry's own tools talk to it unchanged
  (`rfoundry_debug.py`, `tests/hil` with `--radio-port`, `stubtool.py`, `serial_loader.py`).
- Check that the ports are free first: `twin/tools/ports.py FIRST COUNT`. A twin that could not listen says nothing
  about the firmware.
- Always end a twin you started. A twin left running keeps its ports, and a later run may talk to the wrong one.

## From power-on, as on the radio

```
twin/tools/make_progmem.py --fw IMAGE.bin --out twin/build/progmem.bin     # a stand-in 1 MB program memory
twin/build/twin-dm32 --progmem twin/build/progmem.bin --boot rom --flash twin/build/factory_flash.bin --run-ms 4000
```

The stand-in program memory holds invented bytes where a radio holds the vendor's loader. It is for the twin only:
never flash one to a radio.

## The front panel, for a person

```
twin/tools/panel.py --fw IMAGE.bin --flash twin/build/factory_flash.bin     # http://127.0.0.1:7700/
```

The same radio in a browser, served to this computer only. The web version (`web/`, skill `web-twin`) runs the
twin inside the page instead.

## Limits to state with every result

- A twin result is a twin result. Say so. Sensitivity, deviation, power and timing to the microsecond are
  properties of the real hardware and are measured on a radio.
- FM is received and sent. DMR and the other digital modes are not on the twin's air yet.
- The vendor's firmware starts on the twin and stays dark at the radio's copy-protection chip, by decision. Do not
  try to get past that.
- A private backup of a radio (`backups/`) may be read by the twin. It is never copied elsewhere, never committed
  and never uploaded, and a twin that other people can see never runs from one.
