<!-- SPDX-License-Identifier: MIT -->

# Radio Twin

A Baofeng DM-32UV handheld radio that runs on a computer, and in a web page.

**Try it: <https://radio-twin.pages.dev>**

The twin is an instruction-level model of the radio: the CK803S processor, the HR_C7000 chip around it, and the
chips on the board. It runs the **same firmware image the radio runs**, byte for byte. Nothing is recompiled for
the computer and nothing in the image is patched. Press the drawn keys and the firmware answers as on the radio;
put a signal on the twin's antenna and the firmware's squelch opens; press PTT and the twin records what a radio
would send, without anything reaching the air.

It exists so that open firmware for this radio can be changed, tested and measured without a radio on the desk, by
a person or by an AI agent, and so that every step that could harm a radio is rehearsed first where it can harm
nothing.

Radio Twin is an independent project. It is not affiliated with Baofeng or with RadioFoundry.

## What is here

| Path | What |
|---|---|
| [`twin/`](twin/README.md) | The model, in C99 with no dependencies, and the checks that keep the model honest |
| [`loop/`](loop/README.md) | Gates G0 to G4: everything that can be proven about a firmware change before a radio sees it, as one command |
| [`web/`](web/README.md) | The twin compiled to WebAssembly and the page around it |
| [`skills/`](skills/) | Agent skills: how to run firmware on the twin, verify a change, extend the models, add a firmware feature, and what never to do to a real radio |
| [`SPEC.md`](SPEC.md) | The plan, the radio safety protocol, every device and how far its model goes, the open questions, the log |
| [`AGENTS.md`](AGENTS.md) | Where an agent starts |

The firmware is a separate repository: **[radio-twin-firmware](https://github.com/tierralibre/radio-twin-firmware)**,
a fork of [RadioFoundry](https://radiofoundry.org) (MIT), with a band scope added. The image built into the web
page is built from there.

## Where this stands

Read this before relying on anything here.

- **The firmware in this project has never run on a real radio.** Every result is a result on the twin, and is
  labeled so. The twin's boot ROM and loader are models built from RadioFoundry's documented measurements, not the
  real programs.
- **There is no installer for a real radio here.** One follows only after a first install on a real radio, done by
  its owner, has worked. To put open firmware on a radio today, use
  [RadioFoundry](https://radiofoundry.org) and its own instructions.
- The twin receives and sends FM. DMR and the other digital modes are not on the twin's air yet.
- The twin is not an RF simulator: sensitivity, deviation, power and exact timing are measured on a radio, never
  inferred from a model.
- Built and checked on macOS (Apple silicon). Linux should work and has not been tried. The page is checked in
  Chrome; phones, Safari and Firefox by hand only.
- A signal identifier ("what is this signal?") is unfinished, on the firmware's branch `signal-id-wip`. Its core
  test fails. It is in no image.

## How we know the twin is right

Every check has a counterpart that plants one defect at a time and requires the check to report it. A check that
cannot fail is not counted. The runners hold more than 350 planted defects across the processor, the chips, the
air, the loader, the panel, the firmware's band scope and the web build; each must be reported by the check written
for that kind of defect.
[`twin/README.md`](twin/README.md) lists every check and what each compares.

## Start

```
git clone https://github.com/tierralibre/radio-twin && cd radio-twin
git clone --recurse-submodules https://github.com/radiofoundry/radiofoundry radiofoundry    # upstream, untouched
git clone --recurse-submodules https://github.com/tierralibre/radio-twin-firmware ours     # the firmware
make -C twin                                   # the twin: needs only a C compiler
```

With a firmware image (`build/dm32/rfoundry_dm32.bin` of a firmware tree; building one is below):

```
twin/tools/make_factory_flash.py twin/build/factory_flash.bin
twin/build/twin-dm32 --fw IMAGE.bin --flash twin/build/factory_flash.bin --run-ms 5000 --shot home.png
twin/tools/panel.py --fw IMAGE.bin --flash twin/build/factory_flash.bin     # the radio at http://127.0.0.1:7700/
```

To build the firmware and run the gates:

```
PREFIX=$PWD/toolchains/csky-elf SRC=$PWD/toolchains/src radiofoundry/tools/build-csky-toolchain.sh
python3 -m venv .venv && .venv/bin/pip install pytest pyserial
PATH=$PWD/toolchains/csky-elf/bin:$PATH .venv/bin/python loop/gates.py --tree ours
```

## For agents

The repository is set up for AI agents to work in: `AGENTS.md` is the entry, and `skills/` holds one skill for each
kind of work, in the open Agent Skills format (`.claude/skills` points there, so Claude Code finds them in a session
opened here). Everything an agent can do runs on the twin; the skill `radio-safety` is the list of what an agent must never
do to a real radio without its owner.

## Rules of the project

- **Clean room.** The models are written from RadioFoundry's `docs/spec`, public datasheets and the processor
  vendor's public instruction guide. No vendor firmware is disassembled and no other firmware's source is read.
- **Never in this repository:** vendor firmware, a radio's flash dumps, voice codec code, recordings off the air.
- **A firmware image is data to the twin.** Images from other projects run as black boxes.

## License

MIT: see [`LICENSE`](LICENSE). The firmware has its own license and notices, in its own repository; the web page
serves them beside the image as `licenses.txt`.
