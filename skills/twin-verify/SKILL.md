---
name: twin-verify
description: Prove a DM-32UV firmware change or a change to the Radio Twin itself before anything goes near a radio - the gates G0 to G4, the twin's check tools, and the planted-defect runners that show each check can fail. Use before calling any change done, before quoting a number, and whenever a check, a gate or a mutant run is red, missed or could not run.
---

# Verifying on the twin

Two rules carry everything here.

1. **The radio is never the test bench for an untried image.** Everything that can be proven without a radio is
   proven first, by `loop/gates.py`.
2. **A check must be able to fail.** Every check has a counterpart that plants one defect at a time and requires the
   check to report it. A check without one is not counted. "It ran" is not "it was checked".

## The gates

```
PATH=toolchains/csky-elf/bin:$PATH .venv/bin/python loop/gates.py --tree ours
PATH=toolchains/csky-elf/bin:$PATH .venv/bin/python loop/gates.py --tree ours --only G2
PATH=toolchains/csky-elf/bin:$PATH .venv/bin/python loop/gates.py --tree ours --hil all
```

| Gate | Proves |
|---|---|
| G0 | The firmware builds from scratch with no warning and fits its flash area |
| G1 | The firmware project's host tests pass, the UI flow tests and the layout check included |
| G2 | The image boots on the twin on both RF sections; pixel-exact screens; the PTT line; sound; FM receive and transmit; the clock; in a tree with the band scope, the scope against stations on the air |
| G3 | The firmware project's hardware-in-the-loop tests pass against the twin, except those listed with a reason in `loop/known_failures.md` |
| G4 | RadioFoundry's own tools install the image on the twin through the boot ROM and through the vendor's update mode, the image starts, the first contents go back byte for byte, nothing wrote to the vendor's loader or the factory data |
| G5, G6 | On a radio. Not automated. Only with the owner's go-ahead each time (skill `radio-safety`) |

`gates.py` stops at the first red gate, prints one line per gate and writes `loop/build/gates.json`. Read that file
to decide whether a change may go on. `--tree` names the firmware tree: `radiofoundry` (the untouched upstream
copy) or `ours` (this project's firmware). About a quarter of an hour for G0 to G4.

## The checks, and the runner that shows each can fail

| Subject | Check | Planted defects |
|---|---|---|
| CPU | `twin/tools/v1_decoder_check.py`, `v2_run.py` | `v2_mutate.py` |
| Boot, screen, chips | `boot_check.py` | `chips_mutate.py` |
| PTT line | `line_check.py` | `line_mutate.py` |
| Sound | `audio_check.py` | `audio_mutate.py` |
| Receiving | `rx_check.py` | `rx_mutate.py` |
| Transmitting | `tx_check.py` | `tx_mutate.py` |
| Clock, eFuse, PLL | `rtc_check.py` | `rtc_mutate.py` |
| Band scope | `scope_check.py` | `scope_mutate.py`, and `loop/fw_scope_mutants.py` for the firmware's side |
| Backup and install | `rehearse.py` | `rehearse_mutate.py` |
| Front panel | `panel_check.py` | `panel_mutate.py` |
| The twin in a browser | `web_check.py`, `web_page_check.py` | `web_mutate.py`, `web_page_mutate.py` |

`twin/README.md` has the command line of each and what each compares.

## Reading a result

- `ok` / `FAIL` lines, then a count. Exit status 0: every check passed. 1: a check failed.
- **Exit status 3 and a line starting `HARNESS`: the check could not run.** A port was taken, a tool was missing.
  That is never a failed check and never a passed one. Fix the cause and run again.
- A planted-defect run prints `caught`, `MISSED` or `BROKEN` for each defect.
  - `MISSED`: no check noticed the defect. Write the check that would have, then run that defect again. Never drop
    the defect from the list to make the run green. Drop one only when it is truly no defect (the planted change
    cannot change behavior), and write down why beside the list.
  - `BROKEN`: the mutant did not build or the check could not run. It was not caught. Repair the entry.
  - `caught`: read which check caught it. A defect caught only by an unrelated check, by chance, is still a hole.

## Rules that past mistakes taught

- Before quoting "N checks passed", look at the output of that very run. A run that straddled an edit or a rebuild
  measured nothing.
- Do not edit `twin/src`, `twin/tools` or the page's sources while a planted-defect runner is going: runners copy
  from them for every defect.
- Do not rebuild `twin/build/twin-dm32`, and do not build in the firmware tree, while a gate or a check uses them.
- Every check looks first whether its ports are free (`twin/tools/ports.py`). When you pick ports by hand, do the
  same, and never reuse a range another run holds.
- A process left behind keeps its ports and answers the next run. End what you start, and make a check prove that
  the twin answering is the one it started.
- The debug pokes some checks use, and gate G3's `--allow-rf`, are for the twin's socket only. Never point them at
  a real radio's port.
- State what was not verified as plainly as what was: which gate did not run, which test is on the known-failure
  list and why, what only a radio can show.
