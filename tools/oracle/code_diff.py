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
"""Code to glyph and CID to glyph, this library against fontTools.

Every CFF (bare or in an OpenType wrapper) and Type 1 program among the
fixtures and the corpus: all 256 codes under the font's own encoding, or every
CID of a CID-keyed font. Fonts without such a program are counted and left out.
"""

import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import corpus
import oracle_env

ROOT = oracle_env.ROOT
DRIVER = os.path.join(ROOT, "build", "linux", "release", "apps", "examples",
                      "font-codes")
REFERENCE = os.path.join(ROOT, "tools", "oracle", "fonttools_codes.py")
FIXTURES = os.path.join(ROOT, "tests", "data", "fonts")


def candidates():
    found = []
    for name in sorted(os.listdir(FIXTURES)):
        if name.startswith(("cff", "bare", "type1")) and not name.endswith(
                (".gz", ".ttc")):
            found.append(os.path.join(FIXTURES, name))
    for path in corpus.fonts("sfnt"):
        with open(path, "rb") as handle:
            if handle.read(4) == b"OTTO":
                found.append(path)
    found.extend(corpus.fonts("type1"))
    return found


def ours(paths):
    out = subprocess.run([DRIVER] + paths, capture_output=True, text=True,
                         check=True, errors="replace").stdout
    fonts, current = {}, None
    for line in out.splitlines():
        word, _, rest = line.partition(" ")
        if word == "font":
            current = fonts[rest] = {"codes": [], "cids": []}
        elif word == "code" and rest != "unsupported":
            current["codes"].append(rest.partition(" ")[2])
        elif word == "cid":
            current["cids"].append([int(v) for v in rest.split()])
        elif word == "refused":
            current["refused"] = rest
        elif word == "code":
            current["unsupported"] = True
    return fonts


def theirs(paths):
    argv = oracle_env.command("fonttools", ["python3", REFERENCE] + paths)
    out = subprocess.run(argv, capture_output=True, text=True, check=True).stdout
    answers = [json.loads(line) for line in out.splitlines()
               if line.startswith("{")]
    return {a["font"]: a for a in answers}


def main(argv):
    quiet = "--quiet" in argv
    paths = candidates()
    mine, reference = ours(paths), theirs(paths)
    counts = {"codes": 0, "cids": 0, "expert": 0, "none": 0, "refused": 0}
    differ = []
    for path in paths:
        a, b = mine[path], reference[path]
        name = os.path.basename(path)
        if "none" in b or "expert" in b:
            counts["none" if "none" in b else "expert"] += 1
        elif "refused" in b or "refused" in a:
            counts["refused"] += 1
            print("not compared: %s: ours %r, fontTools %r"
                  % (name, a.get("refused"), b.get("refused")))
        elif "cids" in b:
            counts["cids"] += 1
            if a["cids"] != b["cids"]:
                differ.append("%s: CIDs differ" % name)
        else:
            counts["codes"] += 1
            if a["codes"] != b["codes"]:
                wrong = [(c, x, y) for c, (x, y) in
                         enumerate(zip(a["codes"], b["codes"])) if x != y]
                differ.append("%s: %d codes differ, first %r; ours has %d"
                              % (name, len(wrong), wrong[:3], len(a["codes"])))
    for line in differ[:40]:
        print(line)
    if not quiet or differ:
        print("code-diff: %d fonts by code, %d by CID, %d Expert (no reference "
              "table), %d with no CFF or Type 1, %d not compared, %d differ"
              % (counts["codes"], counts["cids"], counts["expert"],
                 counts["none"], counts["refused"], len(differ)))
    if counts["codes"] == 0 or counts["cids"] == 0:
        print("code-diff: nothing was compared")
        return 1
    return 1 if differ else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
