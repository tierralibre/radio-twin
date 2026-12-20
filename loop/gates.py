#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""The loop's gates G0 to G4 (SPEC.md section 6): everything that can be proven about a firmware change without
a radio. Nothing here talks to a radio or a serial port.

Usage: gates.py [--tree ours] [--only G0,G2] [--hil SUBSET|all] [--stock-progmem BACKUP.bin] [--jobs N]

  --tree NAME  the firmware tree the gates judge: a folder beside this one (default radiofoundry, the untouched
               upstream copy; "ours" is our own version, a git worktree of it) or a path

  G0  build the firmware for the radio, every file again: no warning, the image fits the application area
  G1  the project's own host tests, the UI flow tests and the layout check included
  G2  the image on the twin: boot checks on both RF sections, PING, determinism, pixel-exact screens; the line the
      PTT key shares with the cable (traffic from the computer makes no press, a press makes exactly one); sound
      (beeps come out of the twin's speaker at the frequency, length and level the firmware's source gives them);
      the FM receiver (a carrier on the air reads as measured on a radio, opens the squelch, and is heard), the FM
      transmitter (keyed, the amplifiers get the firmware's drive in the right order; voice and CTCSS on the carrier);
      in a tree with our band scope, the scope against stations on the air
  G3  the project's hardware-in-the-loop tests against the twin over a socket (default: a subset of a few minutes;
      --hil all runs every test, about a quarter of an hour). Green when no test fails that is not listed, with
      its reason, in known_failures.txt, and the twin saw no unmodeled access and no write to the factory area
  G4  the image installed on the twin by RadioFoundry's own tools, both ways it can reach a radio (through the
      chip's boot ROM, and through the vendor's update mode with the way back): it starts, and nothing wrote to
      the vendor's loader or the factory data. Starts from a stand-in for a stock radio; with --stock-progmem
      from a private backup of a real one

Writes build/gates.json and prints one line per gate. Exit status 0 only when every gate that ran is green.
"""
import argparse
import json
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
UPSTREAM = os.path.join(HERE, 'radiofoundry')
RF = UPSTREAM
TWIN = os.path.join(HERE, 'twin')
CROSS = os.path.join(HERE, 'toolchains', 'csky-elf', 'bin')
FW = os.path.join(RF, 'build', 'dm32', 'rfoundry_dm32.bin')
APP_AREA = 0x030E8000 - 0x0300C000   # bytes between the boot loader and the codec slot
HIL_SUBSET = ['tests/hil/test_boot.py', 'tests/hil/test_debug_cli.py', 'tests/hil/test_debug_mem.py',
              'tests/hil/test_chip_reg.py', 'tests/hil/test_health.py', 'tests/hil/test_synth_lock.py',
              'tests/hil/test_listen_bands.py', 'tests/hil/test_crash.py']
OURS_HIL = ['tests/hil/test_band_scope.py', 'tests/hil/test_view_sections.py']
OUT = os.path.join(HERE, 'loop', 'build')
KNOWN = os.path.join(HERE, 'loop', 'known_failures.txt')   # tests that fail for a reason that is written down


def sh(cmd, cwd, env=None, timeout=None):
    t = time.time()
    try:
        r = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, errors='replace', timeout=timeout)
        return r.returncode, r.stdout + r.stderr, time.time() - t
    except subprocess.TimeoutExpired as e:
        return 124, (e.stdout or '') + '\n(timed out)', time.time() - t


def build_env():
    """The compiler on the path; for a worktree, the upstream copy's third_party (RadioFoundry's building.md)."""
    env = dict(os.environ, PATH=CROSS + os.pathsep + os.environ['PATH'])
    if os.path.isfile(os.path.join(RF, '.git')):
        env['RFOUNDRY_THIRD_PARTY'] = os.path.join(UPSTREAM, 'third_party')
    return env


def g0(args):
    env = build_env()
    # -B compiles every file again: "no warning" from a build that compiled nothing would say nothing.
    code, out, secs = sh(['make', 'BOARD=dm32', '-B', f'-j{args.jobs}'], RF, env)
    open(os.path.join(OUT, 'g0.log'), 'w').write(out)
    warnings = len(re.findall(r'warning:', out))
    compiled = len(re.findall(r'^\S*csky-elf-gcc ', out, re.M))
    size = os.path.getsize(FW) if os.path.exists(FW) else 0
    ok = code == 0 and warnings == 0 and 0 < size <= APP_AREA
    return ok, f'exit {code}, full rebuild ({compiled} compiler runs), {warnings} warnings, image {size} of ' \
               f'{APP_AREA} bytes', secs


# The UI tests of tests/host/Makefile's run-ui target, without gfxFbEdgeTest: it is built with AddressSanitizer, which
# hangs on this Mac's Xcode even for an empty program
UI_BUILD = ['gfxTest', 'gfxTestZh', 'i18nTest', 'i18nTestNoLang', 'i18nTestDefault', 'uiFlowTest', 'uiFlowTestNoColor',
            'uiFlowTestSatellite', 'uiSim', 'beepReel']
UI_RUN = [['./gfxTest'], ['./gfxTestZh'], ['./i18nTest'], ['./i18nTestNoLang'], ['./i18nTestDefault'], ['./uiFlowTest'],
          ['./uiFlowTestNoColor'], ['./uiFlowTestSatellite'], ['./uiSim', '--layout'],
          ['./beepReel', '--out', 'out/beep-reel', '--no-frames']]


def g1(args):
    # "-o run-ui" takes the UI tests out of the make run; they are run one by one below, all but the one named above
    env = build_env()
    host = os.path.join(RF, 'tests', 'host')
    code, out, secs = sh(['make', '-C', 'tests/host', f'-j{args.jobs}', '-o', 'run-ui'], RF, env, timeout=1800)
    ran = 0
    recipe = open(os.path.join(host, 'Makefile')).read()
    listed = re.search(r'^run-ui:(.*)$', recipe, re.M)
    # A UI test the project adds must not go unrun here without anyone noticing
    unknown = sorted(set(listed.group(1).split()) - set(UI_BUILD) - {'gfxFbEdgeTest'}) if listed else ['no run-ui target']
    if code == 0:
        code, out2, secs2 = sh(['make', '-C', 'tests/host', f'-j{args.jobs}'] + UI_BUILD, RF, env, timeout=1800)
        out += out2
        secs += secs2
    for cmd in UI_RUN:
        if code != 0:
            break
        code, out2, secs2 = sh(cmd, host, env, timeout=1800)
        out += f'\n--- {" ".join(cmd)}: exit {code}\n' + out2[-4000:]
        secs += secs2
        ran += code == 0
    open(os.path.join(OUT, 'g1.log'), 'w').write(out)
    note = f'; the UI target lists tests this gate does not know: {unknown}' if unknown else ''
    return code == 0 and not unknown, f'exit {code}, {ran} of {len(UI_RUN)} UI tests (one more left out: it needs ' \
                                      f'AddressSanitizer){note}', secs


def g2(args):
    code, out, secs = sh(['make'], TWIN)
    if code == 0:
        code, out, secs2 = sh([sys.executable, 'tools/boot_check.py', '--fw', FW, '--debug-tool',
                               os.path.join(RF, 'tools', 'rfoundry_debug.py')], TWIN, timeout=900)
        secs += secs2
    if code == 0:
        # the line the PTT key shares with the cable: host traffic must make no press, a press must make one
        code, out2, secs2 = sh([sys.executable, 'tools/line_check.py', '--fw', FW, '--rf', RF, '--port', '7656'], TWIN,
                               timeout=600)
        out += out2
        secs += secs2
    if code == 0:
        # sound: what the firmware plays must come out of the twin's speaker as its source says it sounds
        code, out2, secs2 = sh([sys.executable, 'tools/audio_check.py', '--fw', FW, '--rf', RF, '--port', '7658'], TWIN,
                               timeout=600)
        out += out2
        secs += secs2
    if code == 0:
        # the receiver: a carrier on the air must reach the firmware as the readings measured on a radio, and the speaker
        code, out2, secs2 = sh([sys.executable, 'tools/rx_check.py', '--fw', FW, '--rf', RF, '--port', '7662'], TWIN,
                               timeout=600)
        out += out2
        secs += secs2
    if code == 0:
        # the transmitter: keyed, the twin's amplifiers get what the firmware names, in the right order, and the carrier
        # carries the voice and the tone the modem's figures give. Nothing leaves the computer
        code, out2, secs2 = sh([sys.executable, 'tools/tx_check.py', '--fw', FW, '--rf', RF, '--port', '7666'], TWIN,
                               timeout=600)
        out += out2
        secs += secs2
    if code == 0:
        # what the vendor's firmware uses of the chip and RadioFoundry's does not: the real-time clock, the eFuse, a PLL
        # register rewritten in use
        code, out2, secs2 = sh([sys.executable, 'tools/rtc_check.py', '--fw', FW, '--rf', RF, '--port', '7670'], TWIN,
                               timeout=600)
        out += out2
        secs += secs2
    if code == 0 and os.path.exists(os.path.join(RF, 'core', 'radio', 'scope.c')):
        # our band scope (a tree that has it): stations on the air must show on the scope where and as strong as they are
        code, out2, secs2 = sh([sys.executable, 'tools/scope_check.py', '--fw', FW, '--rf', RF, '--port', '7674'], TWIN,
                               timeout=600)
        out += out2
        secs += secs2
    open(os.path.join(OUT, 'g2.log'), 'w').write(out)
    oks, fails = len(re.findall(r'^ok ', out, re.M)), len(re.findall(r'^FAIL', out, re.M))
    return code == 0 and fails == 0 and oks > 0, f'{oks} checks ok, {fails} failed', secs


def g3(args):
    port = 7650
    # the subset, with the tests of features that are ours where the tree has them
    subset = HIL_SUBSET + [t for t in OURS_HIL if os.path.exists(os.path.join(RF, t))]
    tests = ['tests/hil'] if args.hil == 'all' else (args.hil.split(',') if args.hil else subset)
    report = os.path.join(OUT, 'g3_twin.json')
    # A radio as it leaves the factory, not an erased chip: the calibration page is there (invented values).
    flash = os.path.join(OUT, 'factory_flash.bin')
    subprocess.run([sys.executable, os.path.join(TWIN, 'tools', 'make_factory_flash.py'), flash], check=True,
                   capture_output=True)
    # A finite run: the twin keeps serving the socket between the tests' connections. It is told to stop below.
    twin = subprocess.Popen([os.path.join(TWIN, 'build', 'twin-dm32'), '--fw', FW, '--flash', flash, '--run-ms',
                             str(4 * 3600 * 1000), '--quiet', '--uart-tcp', str(port), '--report', report],
                            stderr=subprocess.DEVNULL)
    time.sleep(3.5)   # boot, in real time
    try:
        # Writing the codeplug and restarting are allowed: on a twin they can harm nothing.
        # -rfEs: the summary names every failed test and every error (the gate reads the names) and why tests skip
        code, out, secs = sh([sys.executable, '-m', 'pytest', *tests, '-rfEs', '-q', '--radio-port',
                              f'socket://127.0.0.1:{port}', '-o', 'cache_dir=' + os.path.join(OUT, 'pytest_cache'),
                              '--allow-codeplug-write', '--allow-reboot', '--same-failure', '0', '--rig-errors',
                              'continue'] + (['--allow-rf'] if args.allow_rf else []), RF, timeout=3 * 3600)
    finally:
        twin.terminate()   # the twin writes its report and exits
        twin.wait()
    open(os.path.join(OUT, 'g3.log'), 'w').write(out)
    m = re.search(r'^(?:=+ )?((?:\d+ \w+(?:, )?)+) in [\d.]+s', out, re.M)
    summary = m.group(1) if m else out.strip().split('\n')[-1][:120]
    lines = re.findall(r'^(?:FAILED|ERROR) (\S+)', out, re.M)
    failed = sorted(set(lines))
    known_file = args.known_failures or KNOWN
    known = set(open(known_file).read().split()) if os.path.exists(known_file) else set()
    new = [t for t in failed if t not in known]
    # The gate judges failures by name. A run whose count of failures it cannot match with names, or that pytest
    # did not end as a test run (exit status 0 or 1), has not been judged: red.
    counted = sum(int(n) for n, word in re.findall(r'(\d+) (failed|errors?)\b', summary))
    judged = m is not None and code in (0, 1) and len(lines) >= counted and (code == 1) == bool(counted)
    r = json.load(open(report)) if os.path.exists(report) else {}
    twin_ok = r.get('unmapped_accesses') == 0 and r.get('data_flash', {}).get('writes_below_0x700000') == 0
    # whatever the tests keyed: the twin's transmitter must never have been driven as a radio's must not be
    never = r.get('tx', {}).get('never', {'no tx section': 1})
    tx_ok = not any(never.values())
    summary += f'; {len(failed)} failing, {len(new)} of them not in known_failures.txt' if failed else ''
    summary += '' if twin_ok else '; the twin saw an unmodeled access or a write to the factory area'
    summary += '' if judged else f'; the run could not be judged (pytest exit {code}, {len(lines)} failures named of {counted} counted)'
    summary += ''.join(f'; NEW: {t}' for t in new[:5])
    summary += f"; the twin was keyed {r.get('tx', {}).get('keyups', 0)} times" if tx_ok else f'; the transmitter was driven as a radio must not be: {never}'
    return not new and twin_ok and tx_ok and judged, summary, secs


def g4(args):
    cmd = [sys.executable, 'tools/rehearse.py', '--rf', RF, '--fw', FW, '--only', 'install,probe,update,interrupted,rom-back', '--port', '7660']
    if args.stock_progmem:
        cmd += ['--stock-progmem', os.path.abspath(args.stock_progmem)]
    code, out, secs = sh(cmd, TWIN, timeout=3600)
    open(os.path.join(OUT, 'g4.log'), 'w').write(out)
    oks, fails = len(re.findall(r'^ok ', out, re.M)), len(re.findall(r'^FAIL', out, re.M))
    start = 'a private backup' if args.stock_progmem else 'a stand-in for a stock radio'
    return code == 0 and fails == 0 and oks > 0, f'{oks} checks ok, {fails} failed, exit {code}; from {start}', secs


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--tree', help='the firmware tree to judge: a folder beside this one or a path (default '
                                   'radiofoundry, the untouched upstream copy)')
    ap.add_argument('--only', help='comma-separated gates, e.g. G0,G2')
    ap.add_argument('--hil', help='"all", or comma-separated test paths; default: a short subset')
    ap.add_argument('--stock-progmem', help='G4: a private backup of a radio\'s 1 MB program memory to install over')
    ap.add_argument('--known-failures', help='G3: another list than known_failures.txt (an empty file shows that the '
                                             'gate turns red on a listed failure)')
    ap.add_argument('--allow-rf', action='store_true',
                    help='G3: let the tests key the twin. Its air is a record: nothing leaves the computer. The option '
                         'reaches the twin\'s socket only, never a radio')
    ap.add_argument('--jobs', type=int, default=8)
    args = ap.parse_args()
    global RF, FW
    if args.tree:
        RF = os.path.abspath(args.tree) if os.sep in args.tree else os.path.join(HERE, args.tree)
        FW = os.path.join(RF, 'build', 'dm32', 'rfoundry_dm32.bin')
        if not os.path.isfile(os.path.join(RF, 'Makefile')) or not os.path.isdir(os.path.join(RF, 'boards', 'dm32')):
            sys.exit('gates: %s is not a firmware tree' % RF)
    print('tree: %s' % RF, flush=True)
    os.makedirs(OUT, exist_ok=True)
    gates = [('G0', 'firmware builds clean and fits', g0), ('G1', 'host tests', g1),
             ('G2', 'image boots on the twin, screens exact', g2), ('G3', 'hardware tests against the twin', g3),
             ('G4', 'install rehearsed on the twin, both routes', g4)]
    wanted = set(args.only.split(',')) if args.only else None
    results, green = [], True
    for name, title, fn in gates:
        if wanted and name not in wanted:
            continue
        ok, detail, secs = fn(args)
        print(f'{name} {"green" if ok else "RED  "}  {title}: {detail}  ({secs:.0f} s)', flush=True)
        results.append({'gate': name, 'title': title, 'green': ok, 'detail': detail, 'seconds': round(secs, 1)})
        if not ok:
            green = False
            break   # a change moves right only when the gate is green
    json.dump({'green': green, 'tree': RF, 'gates': results}, open(os.path.join(OUT, 'gates.json'), 'w'), indent=1)
    return 0 if green else 1


if __name__ == '__main__':
    sys.exit(main())
