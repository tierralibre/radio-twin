#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Shows that the host tests of our firmware's band scope can fail: plants one defect at a time in the firmware's
source (ours/), rebuilds the host tests that cover that part, and requires one of them to fail. The source is put
back after every defect, and at the end whatever happened.

    fw_scope_mutants.py [--tree ../ours] [--only TEXT]

Three groups of tests, by where the defect is:
  core   scopeTest and radioFeaturesTest   the sweep (core/radio/scope.c) and the radio core's side (radio_sm.c)
  link   radioCoreTest and dlDmripTest     the debug link's operation
  ui     uiFlowTest                        the screen (core/ui/ui_scope.c), on every display class and key map

A defect whose build fails is reported as broken, not as caught. Exit status 0 only when every defect was caught and
the source as it was builds and passes.
"""
import argparse
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SM, SCOPE, UI, DL = "core/radio/radio_sm.c", "core/radio/scope.c", "core/ui/ui_scope.c", "core/debuglink/debuglink.h"
GROUPS = {
    "core": (["scopeTest", "radioFeaturesTest"], ["./scopeTest", "./radioFeaturesTest"]),
    "link": (["radioCoreTest", "dlDmripTest"], ["./radioCoreTest", "./dlDmripTest"]),
    "ui": (["uiFlowTest"], ["./uiFlowTest"]),
}
MUTANTS = [
    ('the speaker is not kept shut while it sweeps', "core", SM,
     '!dual_peeking(sm) && !scope_sweeping(sm) && !parked',
     '!dual_peeking(sm) && !parked'),
    ('a bin is read on the first poll after the retune, before the settle', "core", SM,
     'if (sm->scope.listening || (uint32_t)(now_ms - sm->scan.tuned_ms) < SCOPE_SETTLE_MS) {',
     'if (sm->scope.listening) {'),
    ('it goes on reading while it listens', "core", SM,
     'if (sm->scope.listening || (uint32_t)(now_ms - sm->scan.tuned_ms) < SCOPE_SETTLE_MS) {',
     'if ((uint32_t)(now_ms - sm->scan.tuned_ms) < SCOPE_SETTLE_MS) {'),
    ('stop does not go back where it began', "core", SM,
     '} else if (kind == SCAN_VFO || kind == SCAN_SCOPE) {',
     '} else if (kind == SCAN_VFO) {'),
    ('PTT on a bin it listens on talks where the scope began', "core", SM,
     '\t\tsc->phase = SCAN_PH_HOLD;\t// after the retune: a stop just tuned listens (scan_tuned)\n',
     ''),
    ('a new span forgets where the scope began', "core", SM,
     'uint32_t origin_hz = again ? sc->origin_hz : sm->view.ch.rx_hz;',
     'uint32_t origin_hz = sm->view.ch.rx_hz;'),
    ('it starts on a memory channel', "core", SM,
     'if (!sm->view.vfo || sm->view.ch.mode != RADIO_MODE_FM || !scan_listens(&sm->view.ch, 0)) {',
     'if (sm->view.ch.mode != RADIO_MODE_FM || !scan_listens(&sm->view.ch, 0)) {'),
    ('nuisance delete steps the scope like a zone scan', "core", SM,
     'if (scan_on(&sm->scan) && !dual_running(sm) && sm->scan.kind != SCAN_SCOPE) {',
     'if (scan_on(&sm->scan) && !dual_running(sm)) {'),
    ("the request's bin count is ignored", "core", SM,
     '(uint8_t)((uint32_t)req->arg >> 24), now_ms);',
     '0, now_ms);'),
    ('sweep-on starts from the bin it listened on', "core", SM,
     'scope_tune(sm, (uint8_t)((sp->at + 1u) % sp->bins), now_ms);',
     'scope_tune(sm, sp->at, now_ms);'),
    ('a reading goes to the next bin', "core", SCOPE,
     '\ts->level[s->at] = scope_level(dbm);\n\ts->reads++;\n\tif (++s->at >= s->bins) {',
     '\ts->reads++;\n\tif (++s->at >= s->bins) {\n\t\ts->at = 0;\n\t\ts->sweeps++;\n\t}\n\ts->level[s->at] = scope_level(dbm);\n\tif (0) {'),
    ("the span is not kept inside the band's high edge", "core", SCOPE,
     '\tif (bins - 1u - left > above) {\t// ... and more at its high edge\n\t\tleft = bins - 1u - above;\n\t}\n',
     ''),
    ('the center is not on a bin at the low edge', "core", SCOPE,
     '\ts->lo_hz = center_hz - left * step_hz;',
     '\ts->lo_hz = band_lo_hz + (center_hz - band_lo_hz) / 2 * 0 + (left == bins / 2u ? center_hz - left * step_hz - band_lo_hz : 0);'),
    ('levels are 1 dB off', "core", SCOPE,
     'int32_t level = (int32_t)dbm - SCOPE_DBM_MIN + 1;',
     'int32_t level = (int32_t)dbm - SCOPE_DBM_MIN;'),
    ('the peak is the last of equals', "core", SCOPE,
     'if (s->level[i] > best) {',
     'if (s->level[i] >= best && s->level[i] != 0) {'),
    ('an unread bin counts as the floor', "core", SCOPE,
     'if (s->level[i] != 0 && (low == 0 || s->level[i] < low)) {',
     'if (i == 0 || s->level[i] < low) {'),
    ("the scan's own stop leaves a sweeping scope on the step it was reading", "core", SM,
     "scan_stop_asked(sm, scope_sweeping(sm), now_ms);", "scan_stop_asked(sm, false, now_ms);"),
    ("the scan's own stop takes a listening scope back where it began", "core", SM,
     "scan_stop_asked(sm, scope_sweeping(sm), now_ms);", "scan_stop_asked(sm, sm->scan.kind == SCAN_SCOPE, now_ms);"),
    # the debug link
    ("the debug link does not hand the scope's operation to its handler", "link", DL,
     " || op == DL_OP_SCOPE;", ";"),
    # the screen
    ("Back from a step it listens on ends the scope where it began", "ui", UI,
     "\t\tif (running)\n\t\t\tradio_req_scope(RSCOPE_KEEP, 0);\n\t\treturn;",
     "\t\tif (running)\n\t\t\tradio_req_scope(RSCOPE_STOP, 0);\n\t\treturn;"),
    ("Back from a sweep keeps the step the receiver is on", "ui", UI,
     "\tradio_req_scope(RSCOPE_STOP, 0);\t// with none on view too", "\tradio_req_scope(RSCOPE_KEEP, 0);\t// with none on view too"),
    ("Back from a sweep opened on a memory channel stays in the VFO", "ui", UI,
     "\tif (from_channel)\n\t\tradio_req_vfo(false);\n}", "}"),
    ("a channel the scope cannot run on is copied to the VFO all the same", "ui", UI,
     "if (v->ch.mode != RADIO_MODE_FM || ui_svc_vfo_copy(v) != VFO_COPY_OK)", "if (ui_svc_vfo_copy(v) != VFO_COPY_OK)"),
    ("after PTT ended the scope on a step, Back goes to the memory channel or frequency before", "ui", UI,
     "\tif (sp.listening) {\n\t\tif (running)", "\tif (sp.listening && running) {\n\t\tif (running)"),
    ("opening the screen starts no scope", "ui", UI, "\t\tfrom_channel = true;\n\t}\n\tstart();\n}", "\t\tfrom_channel = true;\n\t}\n}"),
    ("OK on a scope that listens does nothing", "ui", UI,
     "radio_req_scope(sp.listening ? RSCOPE_SWEEP : RSCOPE_LISTEN, cursor);", "radio_req_scope(RSCOPE_LISTEN, cursor);"),
    ("OK listens on the step the receiver is on, not the cursor's", "ui", UI,
     "radio_req_scope(sp.listening ? RSCOPE_SWEEP : RSCOPE_LISTEN, cursor);",
     "radio_req_scope(sp.listening ? RSCOPE_SWEEP : RSCOPE_LISTEN, sp.at);"),
    ("0 leaves the cursor where it is", "ui", UI, "\t\tif (scope_peak(&sp, &peak))\n\t\t\tcursor_to(peak);", "\t\tif (scope_peak(&sp, &peak))\n\t\t\tcursor_to(cursor);"),
    ("the knob moves the cursor the other way", "ui", UI, "cursor_to(cursor + ev->value);", "cursor_to(cursor - ev->value);"),
    ("a listening scope does not follow the cursor", "ui", UI,
     "\tif (bin != cursor && sp.listening)\n\t\tradio_req_scope(RSCOPE_LISTEN, (uint8_t)bin);\n", ""),
    ("Left moves the cursor up", "ui", UI, "cursor_to(cursor + (ev->action == ACT_NAV_RIGHT ? 1 : -1));", "cursor_to(cursor + 1);"),
    ("Up moves the span down", "ui", UI, "ev->action == ACT_NAV_UP ? mid + half : mid > half ? mid - half : mid",
     "ev->action == ACT_NAV_DOWN ? mid + half : mid > half ? mid - half : mid"),
    ("Up moves the span by its whole width", "ui", UI, "uint32_t half = (uint32_t)(sp.bins / 2u) * sp.step_hz,", "uint32_t half = (uint32_t)sp.bins * sp.step_hz,"),
    ("3 makes the step smaller", "ui", UI, "radio_req_scope_start(steps[ev->action == ACT_DIGIT_1 ? i - 1u : i + 1u],",
     "radio_req_scope_start(steps[i > 0 ? i - 1u : 0],"),
    ("the screen says the scope is stopped where the VFO is not in FM", "ui", UI,
     "bool fits = v->vfo && v->ch.mode == RADIO_MODE_FM;", "bool fits = true;"),
    ("the stopped screen offers OK start where the scope cannot start", "ui", UI,
     ".hint = fits ? TR(SCOPE_HINT_START,", ".hint = true ? TR(SCOPE_HINT_START,"),
    ("the stopped screen never offers OK start", "ui", UI,
     ".hint = fits ? TR(SCOPE_HINT_START,", ".hint = false ? TR(SCOPE_HINT_START,"),
    ("a DMR VFO counts as fit for the scope", "ui", UI,
     "bool fits = v->vfo && v->ch.mode == RADIO_MODE_FM;", "bool fits = v->vfo;"),
    ("an FM memory channel counts as fit for the scope", "ui", UI,
     "bool fits = v->vfo && v->ch.mode == RADIO_MODE_FM;", "bool fits = v->ch.mode == RADIO_MODE_FM;"),
    ("the title shows no step", "ui", UI, 'TR(SCOPE_TITLE, "Scope"), step_name(sp.step_hz)) + 2;', 'TR(SCOPE_TITLE, "Scope"), NULL) + 2;'),
    ("the strongest step is never named", "ui", UI, "\tif (read) {\n\t\tsb_init(&b, buf, sizeof buf);\n\t\tsb_str(&b, TR(SCOPE_BODY_PEAK",
     "\tif (read && false) {\n\t\tsb_init(&b, buf, sizeof buf);\n\t\tsb_str(&b, TR(SCOPE_BODY_PEAK"),
    ("the reading shown is the first step's, not the cursor's", "ui", UI, "\tdraw_reading(&b, sp.level[cursor]);", "\tdraw_reading(&b, sp.level[0]);"),
    ("the sweep's number stays 1", "ui", UI, "sb_u32(&b, (uint32_t)sp.sweeps + 1u, 1);", "sb_u32(&b, 1u, 1);"),
]


def run(tree, group):
    """(built, passed). The test binaries are removed first: make compares file times to the second, and a source put
    back within the second of a build would leave a stale one."""
    targets, commands = GROUPS[group]
    host = os.path.join(tree, "tests", "host")
    for t in targets:
        try:
            os.remove(os.path.join(host, t))
        except FileNotFoundError:
            pass
    if subprocess.run(["make", "-C", host, "-j4"] + targets, capture_output=True).returncode != 0:
        return False, False
    return True, all(subprocess.run(c, shell=True, cwd=host, capture_output=True).returncode == 0 for c in commands)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--tree", default=os.path.join(HERE, "..", "ours"))
    ap.add_argument("--only", help="only the defects whose name holds this text")
    ap.add_argument("--group", choices=sorted(GROUPS), help="only the defects of one group of tests")
    args = ap.parse_args()
    tree = os.path.abspath(args.tree)
    todo = [m for m in MUTANTS if (not args.only or args.only in m[0]) and (not args.group or args.group == m[1])]
    missed = broken = 0
    for what, group, path, old, new in todo:
        full = os.path.join(tree, path)
        src = open(full).read()
        if src.count(old) != 1:
            print("broken  %s: the text to change is there %d times" % (what, src.count(old)), flush=True)
            broken += 1
            continue
        try:
            open(full, "w").write(src.replace(old, new))
            built, passed = run(tree, group)
        finally:
            open(full, "w").write(src)
        if not built:
            broken += 1
        elif passed:
            missed += 1
        print("%s  %s" % ("broken (does not build)" if not built else "MISSED" if passed else "caught", what), flush=True)
    clean = all(run(tree, g) == (True, True) for g in sorted(set(m[1] for m in todo)))
    print("\nplanted: %d   missed: %d   broken entries: %d   the source as it was builds and passes: %s" %
          (len(todo), missed, broken, clean))
    return 1 if missed or broken or not clean else 0


if __name__ == "__main__":
    sys.exit(main())
