#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""V3: an unmodified firmware image boots on the twin, and what the twin shows is what the firmware drew.

Usage: boot_check.py --fw IMAGE.bin [--debug-tool PATH/rfoundry_debug.py] [--port N]

Checks, each printed as ok or FAIL:
  1. Boot, for each RF section: no CPU exception, no access to an address nothing answers at, no watchdog reset,
     the display on with the panel settings the board needs, no data flash write below 0x700000 (factory data),
     the RF chip set up the way that section needs and reporting lock, about 1000 RTOS ticks a second.
  2. A debug link PING sent into UART0 gets the reply the protocol defines, byte for byte.
  3. Two runs give the same report and the same screenshot (the twin is deterministic).
  4. With --debug-tool: on several screens, reached by pressing keys on the modeled key matrix, the screenshot
     RadioFoundry's own tool reads from the firmware's frame buffer over the serial socket equals, pixel for
     pixel, the twin's screenshot of what reached the display chip.
  5. With --debug-tool: the GPS module, the channel knob and the broadcast receiver chip, each through the
     firmware's own report of it, and again with the chip removed from the board.

Exit status 0 when every check passes.
"""
import argparse
import json
import os
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TWIN = os.environ.get('TWIN_DM32', os.path.join(ROOT, 'build', 'twin-dm32'))   # the twin under test
OUT = os.path.join(ROOT, 'build', 'boot_check')
PING = 'A55A0100000074F2'
PONG = 'a55a8100010000bdae'

failures = 0


def check(name, ok, detail=''):
    global failures
    print(f'{"ok  " if ok else "FAIL"}  {name}{("  [" + str(detail) + "]") if detail != "" and not ok else ""}')
    if not ok:
        failures += 1


def run_twin(fw, name, *args):
    rep = os.path.join(OUT, name + '.json')
    shot = os.path.join(OUT, name + '.png')
    r = subprocess.run([TWIN, '--fw', fw, '--quiet', '--report', rep, '--shot', shot, *args], capture_output=True,
                       text=True)
    return r.returncode, json.load(open(rep)), shot


def session(args, name, twin_args, steps, run_ms=13000):
    """Runs the twin for run_ms with the serial socket open and the debug tool's commands in `steps`
    (a number = seconds to wait). Returns the tool's outputs and the twin's report."""
    rep = os.path.join(OUT, name + '.json')
    tw = subprocess.Popen([TWIN, '--fw', args.fw, '--run-ms', str(run_ms), '--quiet', '--uart-tcp', str(args.port + 1),
                           '--report', rep, *twin_args], stderr=subprocess.DEVNULL)
    outs = []
    try:
        for step in steps:
            if isinstance(step, (int, float)):
                time.sleep(step)
                continue
            t = subprocess.run([sys.executable, args.debug_tool, '--port', f'socket://127.0.0.1:{args.port + 1}',
                                *step], capture_output=True, text=True)
            outs.append(t.stdout + t.stderr)
        tw.wait(timeout=run_ms / 1000 + 20)
    finally:
        if tw.poll() is None:
            tw.kill()
    return outs, json.load(open(rep))


def chips_check(args):
    """The chips the firmware only uses when asked: the GPS module, the channel knob, the broadcast receiver.
    Each is checked through the firmware's own view of it, and again with the chip taken off the board."""
    import re
    outs, r = session(args, 'chips', ['--gps', '52.3702,4.8952', '--fm', '98.5', '--at', '3000:turn=2',
                                      '--at', '5000:turn=-3'],
                      [4.3, ['diag'], 2.0, ['diag'], ['radio', 'vfo', 'on'], ['radio', 'freq', '98.5'], 1.5, ['view'],
                       ['radio', 'freq', '99.0'], 1.0, ['diag']], run_ms=17000)
    check('chips: no CPU exception, no access to an unmodeled address',
          r['exceptions'] == {} and r['unmapped_accesses'] == 0, (r['exceptions'], r['unmapped']))
    check('knob: 2 clicks from channel 1 reach channel 3', ' MEM ch 3 ' in outs[0], outs[0][:200])
    check('knob: 3 clicks back wrap to channel 6', ' MEM ch 6 ' in outs[1], outs[1][:200])
    check('knob: one GPIO B interrupt for each contact change', r['interrupts'].get('14', 0) == 10, r['interrupts'])
    m = re.search(r'gps yes (\d+)/(\d+) b(\d+) on', outs[1])
    check('GPS: the firmware hears valid sentences, none bad', bool(m) and int(m.group(1)) >= 6 and m.group(2) == '0',
          re.findall(r'gps[^\n]*', outs[1]))
    check('GPS: module kept powered, no byte lost', r['gps']['powered'] and r['uart1']['rx_overruns'] == 0 and
          r['uart1']['rx_bytes'] > 400, (r['gps'], r['uart1']))
    check('broadcast: tuned to 98.5 MHz, the firmware plays the broadcast receiver without a fault',
          all(re.search(r'\b' + w + r'\b', outs[4]) for w in ('bcast=1', 'bcast_fault=0', 'bcast_khz=98500')),
          re.findall(r'bcast\S*', outs[4]))
    f = r['fm_chip']
    check('broadcast: every bus byte acknowledged, chip left on 99.0 MHz and switched on',
          f['not_acknowledged'] == 0 and f['tunes'] >= 2 and f['khz'] == 99000 and int(f['reg_0x02'], 16) & 1, f)
    m = re.search(r'radio rssi (-?\d+)', outs[6])
    check('broadcast: an empty channel reads weaker than the station', bool(m) and int(m.group(1)) < -80, outs[6][:300])

    outs, r = session(args, 'no_chips', ['--gps', 'none', '--fm', 'none'],
                      [7.0, ['diag'], ['radio', 'vfo', 'on'], ['radio', 'freq', '98.5'], 1.5, ['view']], run_ms=11000)
    check('no GPS module: the firmware reports none and switches its supply off',
          'gps no' in outs[0] and not r['gps']['powered'], (re.findall(r'gps[^\n]*', outs[0]), r['gps']))
    check('no broadcast chip: the firmware does not claim to play it',
          not re.search(r'\bbcast=1\b', outs[3]) or not re.search(r'\bbcast_fault=0\b', outs[3]),
          re.findall(r'bcast\S*', outs[3]))
    check('no chips: no CPU exception', r['exceptions'] == {}, r['exceptions'])


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--fw', required=True)
    ap.add_argument('--debug-tool', help="RadioFoundry's tools/rfoundry_debug.py")
    ap.add_argument('--port', type=int, default=7641)
    ap.add_argument('--only-chips', action='store_true', help='run part 5 only')
    args = ap.parse_args()
    os.makedirs(OUT, exist_ok=True)
    if args.only_chips:
        chips_check(args)
        print(f'\n{failures} failed')
        return 1 if failures else 0

    for rf in ('newer', 'classic'):
        code, r, _ = run_twin(args.fw, 'boot_' + rf, '--rf', rf, '--run-ms', '3500', '--at', '2500:uart=' + PING)
        p = f'{rf} RF section: '
        check(p + 'ran to the end', code == 0 and not r['stopped'], r['stop_reason'])
        check(p + 'no CPU exception', r['exceptions'] == {}, r['exceptions'])
        check(p + 'no access to an unmodeled address', r['unmapped_accesses'] == 0, r['unmapped'])
        check(p + 'no watchdog reset, watchdog armed and fed', r['resets']['watchdog'] == 0 and
              r['watchdog']['enabled'] and r['watchdog']['feeds'] > 1000, r['watchdog'])
        d = r['display']
        check(p + 'display on, backlight on, inversion on, MADCTL 0xC0', d['on'] and d['backlight'] and
              d['inversion'] and not d['sleeping'] and d['madctl'] == '0xc0' and d['unknown_commands'] == 0, d)
        f = r['data_flash']
        check(p + 'data flash identified and read, nothing written below 0x700000', f['reads'] > 0 and
              f['writes_below_0x700000'] == 0 and f['unknown_commands'] == 0, f)
        c = r['rf_chip']
        want_b = rf == 'newer'
        check(p + f'RF chip set up as {"B (newer)" if want_b else "A (classic)"}, locked, in receive',
              c['locked'] and c['state'] == '0xbff1' and bool(int(c['reg_0x37'], 16) & 0x8000) == want_b and
              c['bad_frames'] == 0, c)
        ticks = r['interrupts'].get('1', 0)
        check(p + 'about 1000 RTOS ticks a second', 3300 <= ticks <= 3500, ticks)
        check(p + 'PING answered as the protocol defines', r['uart0']['tx_hex'] == PONG, r['uart0']['tx_hex'])
        q = r['cpu_open_questions']
        check(p + 'no instruction ran whose behavior on the chip is an open question',
              q['rotl_over_31'] == 0 and q['unaligned_reads'] == 0 and q['unaligned_writes'] == 0 and
              q['user_mode_entries'] == 0, q)

    _, a, shot_a = run_twin(args.fw, 'same_a', '--run-ms', '3000')
    _, b, shot_b = run_twin(args.fw, 'same_b', '--run-ms', '3000')
    a.pop('host_seconds')
    b.pop('host_seconds')
    check('two runs: same report', a == b)
    check('two runs: same screenshot', open(shot_a, 'rb').read() == open(shot_b, 'rb').read())

    if args.debug_tool:
        screens = [('home', []), ('menu', ['--at', '2500:tap=green', '--at', '3000:tap=down', '--at', '3400:tap=down']),
                   ('settings', ['--at', '2500:tap=green', '--at', '3000:tap=7', '--at', '3500:tap=down']),
                   ('quick', ['--at', '2500:tap=star'])]
        for name, keys in screens:
            twin_png = os.path.join(OUT, name + '_twin.png')
            tool_png = os.path.join(OUT, name + '_tool.png')
            for p in (twin_png, tool_png):
                if os.path.exists(p):
                    os.remove(p)
            tw = subprocess.Popen([TWIN, '--fw', args.fw, '--run-ms', '0', '--quiet', '--uart-tcp', str(args.port),
                                   '--shot', twin_png, *keys], stderr=subprocess.DEVNULL)
            time.sleep(5.0)   # the twin keeps pace with real time while it serves the socket
            t = subprocess.run([sys.executable, args.debug_tool, '--port', f'socket://127.0.0.1:{args.port}',
                                'screenshot', '-o', tool_png], capture_output=True, text=True)
            try:
                tw.wait(timeout=20)
            except subprocess.TimeoutExpired:
                tw.kill()
            if t.returncode or not os.path.exists(tool_png) or not os.path.exists(twin_png):
                check(f'screen "{name}": screenshots taken', False, (t.stdout + t.stderr).strip()[-200:])
                continue
            d = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'png_diff.py'), twin_png, tool_png],
                               capture_output=True, text=True)
            check(f'screen "{name}": the display chip received what the firmware drew, pixel for pixel',
                  d.returncode == 0, d.stdout.strip().split('\n')[0])

    if args.debug_tool:
        chips_check(args)

    print(f'\n{"all boot checks passed" if not failures else str(failures) + " boot checks FAILED"}')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
