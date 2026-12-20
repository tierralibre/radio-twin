# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Radio Twin Authors
"""Builds a copy of the twin with one piece of source text changed: for the scripts that show a check can fail."""
import os
import shutil
import subprocess

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# The tree the defects are planted in: the twin's own, or a copy of it named by TWIN_MUTANT_FROM (a folder holding
# src and Makefile), so that a long run is not disturbed by work going on in the tree.
FROM = os.environ.get("TWIN_MUTANT_FROM", ROOT)


def build(work, path, old, new):
    """The path of a twin-dm32 built from the tree with `old` in `path` replaced by `new`. Raises ValueError when the
    text is not there exactly once or the result does not build."""
    if not os.path.isdir(os.path.join(FROM, "src")) or not os.path.isfile(os.path.join(FROM, "Makefile")):
        raise ValueError("the tree to plant defects in, %s, has no src folder and Makefile" % FROM)
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    shutil.copytree(os.path.join(FROM, "src"), os.path.join(work, "src"))
    shutil.copy(os.path.join(FROM, "Makefile"), work)       # the build file names the sources: no second list here
    f = os.path.join(work, path)
    text = open(f).read()
    if text.count(old) != 1:
        raise ValueError("the text to change was found %d times" % text.count(old))
    open(f, "w").write(text.replace(old, new))
    c = subprocess.run(["make", "-C", work, "build/twin-dm32", "CFLAGS=-std=c99 -O2 -w"], capture_output=True, text=True)
    if c.returncode:
        raise ValueError("does not build: %s" % c.stderr.strip()[:200])
    return os.path.join(work, "build", "twin-dm32")
