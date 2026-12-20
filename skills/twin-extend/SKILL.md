---
name: twin-extend
description: Add to or correct the Radio Twin's own models - a chip on the board, a block of the HR_C7000, the CPU, the air, an action or a report field - under the clean-room rule, with a check and planted defects for the new part. Use when the firmware touches something the twin does not model (an unmapped access, a test that fails only on the twin), or when a measurement on a radio disagrees with the twin.
---

# Extending the twin

## Where things are

| Path | What |
|---|---|
| `twin/src/cpu/` | C-SKY V2 decoder, interpreter and disassembler for the CK803S |
| `twin/src/soc/` | The HR_C7000: memories, interrupts, timers, watchdog, GPIO, UARTs, SPI, I2C, LCD controller, ADC, modem block, codec |
| `twin/src/chips/` | Parts on the board: data flash, display, RF transceiver, broadcast receiver, GPS |
| `twin/src/board/` | The DM-32UV: which chip is on which pin, keys, knobs, power; the models of the boot ROM and the loader |
| `twin/src/host/` | `twin_dm32.c` (the command line program), `twin_web.c` (the same radio for a web page), the PNG writer |
| `twin/tools/` | Checks, planted-defect runners, helpers |
| `SPEC.md` section 13 | Every device and how far its model goes. Section 14: what no document settles |

## The clean-room rule

Models are written from **RadioFoundry's `docs/spec/`**, public datasheets and the processor vendor's public
instruction guide, and from measurements on a radio.

- Never open another firmware's source (WaveX and anything else under the GPL included).
- Never disassemble the vendor's firmware, the chip's boot ROM or the vendor's loader. They run as black boxes at
  most: look at the screen, the pins and the cable, never at their instructions.
- Never take the copy-protection chip's secret out of anything.
- Never put into this tree: vendor firmware, a radio's flash dumps, voice codec code, recordings.

This keeps the twin MIT and usable by every firmware project for this radio. A model that needs a fact the specs do
not give gets an assumption, written down in `SPEC.md` section 14 as a question for a radio to answer, and a
counter in the report so that a run says when the assumption mattered.

## The order of work

1. **Find what the firmware needs.** `--trace-mmio FILE`, the report's `unmapped` list, a failing hardware test.
   Read the firmware's driver and RadioFoundry's spec for that device: the driver is the device's user manual.
2. **Write the check first**, from the spec's numbers or a radio's measurements, not from the model you are about
   to write. A check written against the model proves only that the model equals itself.
3. **Write the model.** C99, no dependencies, zero warnings under `-Wall -Wextra -Wpedantic -Werror`. Everything
   the firmware can observe goes into the report.
4. **Plant defects.** Add a `*_mutate.py` entry for each way the new part could be wrong and run them. Every one
   must be caught by the check written for that kind of defect (skill `twin-verify`).
5. **Run what stands on the changed part again**: at least `make -C twin check-boot`, the gates, and the planted
   defects of every model you touched. If the CPU changed: V1, V2 and all of V2's planted defects.
6. **Keep the web build equal.** `twin_web.c` includes `twin_dm32.c` unchanged; after any change run
   `twin/tools/web_check.py` (skill `web-twin`).
7. **Write down what changed**: the device's row in `SPEC.md` section 13, the README's table of checks, and what
   the model still does not do.

## Things to keep true

- Determinism: no wall clock, no randomness that is not seeded from the run's inputs, no host state.
- The twin counts what it cannot model and never hides it: an access to an address with no device, a clock setting
  outside the model, a write into the vendor's loader or the factory area.
- The firmware image is data. The twin never patches or special-cases an image.
- A new option or action is listed at the head of `twin_dm32.c`, where the next reader looks first.
- An action that names a file is never reachable from a web page: the panel server and the page's worker both keep
  an allow-list of what a hand could do to a radio.
