#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Font.
#
# Ghoti.io Font is free software: you can redistribute it and/or modify it
# under the terms of the GNU Lesser General Public License version 3 as
# published by the Free Software Foundation.
"""`gfnt_face_rtlm_variant()` against fontTools, on every corpus font with an `rtlm`.

For every script and language system of a font that lists the feature, every glyph of the font
is asked, and the glyphs with a form of their own, and the forms, must be the ones fontTools'
reading of the lookups gives (`fonttools_rtlm.py`). A run that finds no font with the
feature fails.

Usage: rtlm_diff.py [-v]
"""

import json
import os
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import corpus
import oracle_env

ROOT = oracle_env.ROOT
DRIVER = os.path.join(ROOT, "build", "linux", "release", "apps", "examples", "font-shape")
READ = os.path.join(ROOT, "tools", "oracle", "fonttools_rtlm.py")


def mentions(path):
    """Whether the file could have the feature: a cheap question, before fontTools' slow one."""
    with open(path, "rb") as h:
        return b"rtlm" in h.read()


def main(argv):
    fonts = [f for f in corpus.fonts("sfnt") if mentions(f)]
    if not fonts:
        print("check-oracle-rtlm: FAILED, no font has an rtlm feature")
        return 1
    ref = subprocess.run(oracle_env.command("fonttools", ["python3", READ] + fonts),
                         capture_output=True, text=True)
    if ref.returncode:
        sys.stderr.write("fontTools failed: %s\n" % ref.stderr[-500:])
        return 2
    differ = systems = pairs = left = 0
    seen = set()
    for line in ref.stdout.splitlines():
        path, script, language, theirs, other = json.loads(line)
        if other:
            left += 1
            print("not compared: %s %s %s has %s" % (path, script, language, ", ".join(other)))
            continue
        ours = subprocess.run([DRIVER, "--rtlm", "--script", script]
                              + (["--language", language] if language else []) + [path],
                              capture_output=True, text=True)
        mine = [list(map(int, l.split())) for l in ours.stdout.splitlines()]
        systems += 1
        pairs += len(theirs)
        seen.add(path)
        if ours.returncode or mine != theirs:
            differ += 1
            print("%s %s %s: exit %d, only fontTools %s, only here %s" % (path, script, language,
                  ours.returncode, [p for p in theirs if p not in mine][:6],
                  [p for p in mine if p not in theirs][:6]))
        elif "-v" in argv:
            print("ok", path, script, language, len(theirs))
    print("rtlm: %d fonts, %d language systems, %d mirrored forms compared, %d differ, %d not compared"
          % (len(seen), systems, pairs, differ, left))
    return 1 if differ or left or not pairs else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
