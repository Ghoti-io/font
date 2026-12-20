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
"""What the fixtures' runs shape to in a subset HarfBuzz made for their characters.

A subset holds the characters asked for and what GSUB reaches from them. A shaper
also puts characters in a run that the text does not name (a composed form, the
parts of a split vowel, a dotted circle, the space a default-ignorable is drawn
with), so a subset cut to a text's characters can shape that text differently
from the whole font. That is HarfBuzz's subsetter's behavior, and this is the
record of it: each run is subset by `hb-subset --retain-gids` for its own
characters and shaped by `hb-shape`. tests/unit/test_subset_layout.cpp holds
this library's subsetter and shaper to every line.

    hb_subset_golden.py            compare the committed file with HarfBuzz
    hb_subset_golden.py --write    write it
"""
import os
import subprocess
import sys

import oracle_env

ROOT = oracle_env.ROOT
FONTS = os.path.join(ROOT, "tests", "data", "fonts")
GOLDEN = os.path.join(ROOT, "tests", "data", "golden", "subset-shape.txt")
SCRATCH = os.path.join(ROOT, "build", "oracle", "subset-golden")
NAMES = ["layout-gsub", "layout-gpos", "shaper-indic", "shaper-indic-old",
         "shaper-use"]
HEADER = ("# Written by tools/oracle/hb_subset_golden.py (HarfBuzz's hb-subset, then\n"
          "# hb-shape). Font, script, the run's characters, and the glyphs.\n")


def runs():
    for name in NAMES:
        with open(os.path.join(FONTS, name + ".shape"), encoding="utf-8") as f:
            for line in f:
                cell = line.rstrip("\n").split("\t")
                if line.startswith("#") or len(cell) < 5 or cell[2] != "-" or cell[3] != "-":
                    continue
                yield name, cell[0], ",".join(cell[4].split())


def main():
    os.makedirs(SCRATCH, exist_ok=True)
    wanted = list(runs())
    script = ["set -e", "cd '%s'" % SCRATCH]
    for name, tag, chars in wanted:
        option = " --script=%s" % tag if tag != "-" else ""
        script.append("hb-subset --retain-gids --unicodes=%s '%s/%s.ttf' -o sub.ttf"
                      % (chars, FONTS, name))
        script.append("hb-shape --no-glyph-names%s --unicodes=%s sub.ttf" % (option, chars))
    runner = os.path.join(SCRATCH, "run.sh")
    with open(runner, "w", encoding="utf-8") as f:
        f.write("\n".join(script) + "\n")
    argv = oracle_env.command("harfbuzz", ["sh", runner], scratch=SCRATCH)
    answered = subprocess.run(argv, capture_output=True, text=True, check=True).stdout.splitlines()
    if len(answered) != len(wanted):
        sys.exit("hb_subset_golden: %d runs, %d answers" % (len(wanted), len(answered)))
    text = HEADER + "".join("%s\t%s\t%s\t%s\n" % (n, t, c, a)
                            for (n, t, c), a in zip(wanted, answered))
    if "--write" in sys.argv[1:]:
        with open(GOLDEN, "w", encoding="utf-8") as f:
            f.write(text)
        print("hb_subset_golden: wrote %d runs" % len(wanted))
        return 0
    with open(GOLDEN, encoding="utf-8") as f:
        same = f.read() == text
    print("hb_subset_golden: %d runs, %s" % (len(wanted), "as HarfBuzz says" if same
          else "the committed file differs"))
    return 0 if same else 1


if __name__ == "__main__":
    sys.exit(main())
