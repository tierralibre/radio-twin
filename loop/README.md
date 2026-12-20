<!-- SPDX-License-Identifier: MIT -->

# The loop

Everything that can be proven about a firmware change before it goes near a radio, as one command:

```
PATH=../toolchains/csky-elf/bin:$PATH ../.venv/bin/python gates.py              # G0 to G4, about a quarter of an hour
PATH=../toolchains/csky-elf/bin:$PATH ../.venv/bin/python gates.py --hil all    # with the whole hardware suite
PATH=../toolchains/csky-elf/bin:$PATH ../.venv/bin/python gates.py --only G3 --hil all --allow-rf   # the tests may key the twin
../.venv/bin/python gates.py --only G2
PATH=../toolchains/csky-elf/bin:$PATH ../.venv/bin/python gates.py --tree ours # our own version instead of upstream
```

`--tree NAME` names the firmware tree the gates judge: `radiofoundry` (the default, the untouched upstream copy) or `ours`
(our version, a git worktree of the same clone; the gates give its build the upstream copy's `third_party/`).

The Python it runs under needs `pytest` and `pyserial` (RadioFoundry's tests and tools use them).

```
../.venv/bin/python gates.py --only G4 --stock-progmem ../backups/DATE-TIME/progmem.bin   # from the radio's own program memory
```

| Gate | Proves | Touches a radio |
|---|---|---|
| G0 | The firmware builds from scratch with no warning and fits its flash area | No |
| G1 | The project's host tests pass, the UI flow tests and the layout check included (one UI test is left out: it needs AddressSanitizer, which hangs on the Mac these gates were written on; a UI test the gate does not know fails the gate) | No |
| G2 | The image boots on the twin on both RF sections; screens are pixel-exact; GPS, knob and broadcast chip work; the line PTT shares with the cable; the firmware's beeps as recorded from the speaker; an FM carrier on the air read, squelched and heard as measured on a radio; keyed, the amplifiers' drive, the order at key-up, and voice and CTCSS on the carrier; the real-time clock, the eFuse and a PLL register rewritten in use | No |
| G3 | The project's hardware tests pass against the twin, except those listed with a reason in `known_failures.md`; the twin saw no access to an unmodeled address and no write into the factory area of the data flash; and whatever the tests keyed, the twin's transmitter was never driven as a radio's must not be (an amplifier with no carrier, the wrong band, out of band, a receive amplifier on while sending). `--allow-rf` lets the tests key the twin: the gate starts its own twin and hands the tests that socket only, so the option can never reach a radio | No |
| G4 | RadioFoundry's own tools install the image on the twin through the boot ROM (over stock firmware the tool first refuses and must have written nothing) and through the vendor's update mode, it starts, the first contents go back byte for byte (through update mode and through the boot ROM), an install cut off halfway is taken again, and nothing wrote to the vendor's loader or the factory data. From a stand-in for a stock radio; with `--stock-progmem ../backups/DATE-TIME/progmem.bin` from your own radio's program memory (read only) | No |
| G5, G6 | On the radio | Yes: only with the owner's go-ahead each time |

In a tree that has our band scope (`core/radio/scope.c`), G2 also runs the twin's `tools/scope_check.py` and G3's
subset includes the scope's own hardware tests (`tests/hil/test_band_scope.py`, `test_view_sections.py`).

## Checks of our own features that must be able to fail

```
../.venv/bin/python fw_scope_mutants.py                 # the band scope: 43 defects planted in ../ours, one at a time
../.venv/bin/python fw_scope_mutants.py --group ui      # only the screen's (core, link, ui)
```

It plants a defect in the firmware's source, rebuilds the host tests that cover that part and requires one of them to
fail, then puts the source back. A defect no test catches is a missing test: add the test, never drop the defect. It
rebuilds test programs in `../ours/tests/host`, so nothing else may build there while it runs (about 25 minutes).

## The backup of a radio

```
../.venv/bin/python backup_radio.py /dev/cu.usbserial-210            # radio OFF, cable in; it says when to switch on
                                                                     # (the name follows the USB socket: ls /dev/cu.usbserial-*)
../.venv/bin/python backup_radio.py socket://127.0.0.1:7632          # the same against a twin
```

Reads both memories with RadioFoundry's `stubtool.py`, has the radio checksum them again, reads the program memory a
second time, writes `SHA256SUMS`, and closes the files against writing, in `../backups/DATE-TIME/`. It writes
nothing to the radio's flash. **It talks to a real radio: run it only with the owner's go-ahead in that moment**
(`../SPEC.md` section 7). The backup is private: never committed, never uploaded.

`gates.py` stops at the first red gate, prints one line per gate and writes `build/gates.json`, which is what an
agent reads to decide whether a change may go on. G5 and G6 are described in `../SPEC.md` sections 6 and 7; they
touch the radio and are not automated.
