---
name: firmware-feature
description: Add or change a feature in the Radio Twin firmware for the Baofeng DM-32UV (a fork of RadioFoundry, checked out as ours/) the way that project requires - behind a build switch, with host tests, translations, zero warnings, clean-room sources - and prove the change on the twin before it is called done. Use for any change under ours/, for firmware build or test failures, and before committing firmware work.
---

# A firmware feature, from idea to proven

The firmware is a fork of [RadioFoundry](https://radiofoundry.org) (MIT), checked out beside this repository as
`ours/`. An untouched clone of upstream sits beside it as `radiofoundry/` and is never edited.

**Read `ours/AGENTS.md` first, every session.** That file is the firmware project's own rule book and wins over
this summary. `ours/FORKING.md` says what a fork owes; `ours/docs/CLEANROOM.md` is the clean-room rule.

## The rules that are easiest to break

- **Clean room.** Never open another firmware's source, GPL code or a disassembly. Hardware facts come from
  `docs/spec/`.
- **Never commit** the AMBE voice codec, vendor firmware or a radio's dumps. A published image never holds the codec.
- **SPDX header on every new file.** Keep RadioFoundry's copyright lines; add this project's line below theirs in
  files this project changes.
- **Generic first.** Radio-independent code goes in `core/`; only what is truly this board's goes in the board.
- **Flash is scarce** (about 64 KB free of 901,120 bytes on this radio). A feature that costs flash sits behind a
  `CONFIG_` switch and builds clean with the switch off.
- **Zero warnings.** A warning is a failed build.
- **Every text on a screen is translated** (`tools/i18n.py --check`), and follows the project's text rules.
- **Host tests for everything that can run on a computer**, UI flows included.
- **No hardware without the owner.** Nothing in a firmware task gives leave to touch a radio (skill `radio-safety`).
- Small commits, US English, never force-push published history.

## Build and test

```
export PATH=$PWD/toolchains/csky-elf/bin:$PATH
make -C ours BOARD=dm32                    # ours/build/dm32/rfoundry_dm32.bin
make -C ours/tests/host                    # the host tests
ours/tools/ci.sh                           # everything upstream asks of a pull request
```

When `ours/` is a git worktree of `radiofoundry/`, its `third_party/` is empty: set
`RFOUNDRY_THIRD_PARTY=$PWD/radiofoundry/third_party`. `loop/gates.py` does that by itself.

## The order of work

1. **Say what the feature is in one paragraph**, and what the hardware can and cannot do for it. Check
   RadioFoundry's feature matrix and open pull requests first: do not rebuild what exists.
2. **Spec and host tests first**: the engine in `core/` with its tests, then the screen with its UI flow tests,
   then the debug-link section so that a test (and the twin) can read the feature's state.
3. **Build for the radio**, switch on and switch off. Note the flash and RAM cost.
4. **Try the image on the twin** (skill `twin-run`): open the screen with the radio's keys, look at the screenshot,
   read the report.
5. **Write a twin check for the feature** when the feature depends on the world (signals, sound, timing): what is
   on the air or at the keys, against what the firmware then shows and does. `twin/tools/scope_check.py` is the
   example.
6. **Plant defects** in the firmware's source for the new code (`loop/fw_scope_mutants.py` is the example) and in
   the twin's side of the check. Every defect must be caught. A missed defect is a missing test.
7. **Run the gates**: `loop/gates.py --tree ours`. All of G0 to G4 green, on that tree, after the last edit.
8. **Write the docs** the firmware project asks for: spec, user guide, the feature matrix, gallery screenshots.
9. **State the result honestly**: verified on host tests and on the twin; never run on a radio until an owner has
   installed that exact image with their own hands.

## Worked example: the band scope

`CONFIG_BAND_SCOPE` (branch `radio-twin`): Tools > Band scope sweeps a span around the VFO at 20 steps a second and
draws a bar for every step. Engine `core/radio/scope.c`, its tests `tests/host/scopeTest.c`, the twin's check
`twin/tools/scope_check.py` (a talker and seven stations on the air, the scope opened with the radio's keys, every
step's reading compared with what is on the air there), 43 defects planted in the firmware and 23 in the twin.

What the twin could not say about that feature, and a radio must: how long the real receiver needs to settle after
a retune. Every feature has such a list. Write it down.

## Branches

- `radio-twin`: what the built-in image of the web twin is built from. Everything here has passed the gates.
- `signal-id-wip`: an unfinished signal identifier. Its core test fails; no screen yet. Not part of any image.
