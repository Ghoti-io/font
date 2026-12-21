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
"""One glyph's `rtlm` form in random fonts, asked of this library and of HarfBuzz.

`gfnt_face_rtlm_variant()` says what the `rtlm` feature makes of a glyph alone.
HarfBuzz has no such call, but a right-to-left run of one character that has no
Unicode mirror image, in a font with no other feature that is on, is the same
question: `hb-shape` gives the glyph back, or its form, or none, or several.

A font per seed: the random lookups of `gsub_random_diff.py`, listed by features that
are `rtlm` or are off by default, under a random set of scripts and languages, some
with an `rtlm` they require; a GDEF and lookups that filter by it in some, and an
`fvar` with a FeatureVariations table in some. Each is asked about fourteen glyphs, for
a script and language that it may not have. A glyph its feature leaves as it is and one
the feature does not touch look the same to HarfBuzz, and are compared as the same.

Usage: rtlm_random_diff.py [--seeds N] [--first K] [-v]
"""

import json
import os
import random
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import oracle_env
import featvar_random_diff as F
import gpos_random_diff as P
import gsub_random_diff as G
from gsub_random_diff import u16, u32, base_font

SCRATCH = os.path.join(oracle_env.ROOT, "build", "oracle", "rtlm-random")
CMAP = {65 + i: g for i, g in enumerate(G.GLYPHS)}
# As HarfBuzz is told and as this library is.
SCRIPTS = (("Latn", "latn"), ("Cyrl", "cyrl"), ("Hebr", "hebr"), ("Zmth", "math"))


def lang_sys(r, tags):
    listed = sorted(r.sample(range(len(tags)), r.randint(0, len(tags))))
    mirrored = [i for i, t in enumerate(tags) if t == "rtlm"]
    # Only an `rtlm`: another required feature would act on the run and not on the question.
    required = r.choice(mirrored) if mirrored and r.random() < .25 else 0xFFFF
    return u16(0, required, len(listed), *listed)


def script_table(r, tags):
    langs = sorted(r.sample(["TRK ", "DEU ", "ENG ", "FRA ", "ROM "], r.randint(0, 3)))
    head = 4 + 6 * len(langs)
    bodies = [lang_sys(r, tags) for _ in range(len(langs) + 1)]
    at = [head + sum(map(len, bodies[:k])) for k in range(len(bodies))]
    return (u16(at[0], len(langs))
            + b"".join(t.encode() + u16(o) for t, o in zip(langs, at[1:])) + b"".join(bodies))


def table_list(records):
    at = 2 + 6 * len(records)
    out, body = u16(len(records)), b""
    for tag, data in records:
        out += tag.encode() + u16(at + len(body))
        body += data
    return out + body


def build(seed):
    """The font, and the location it is asked at (or an empty string)."""
    r = random.Random(seed * 17 + 3)
    G.GDEF_ON = r.random() < .5
    G.build_gsub(seed, G.GLYPHS, ["rtlm"])
    lookups = G.build_gsub.last[0]
    tags = sorted(r.choice(("rtlm", "rtlm", "ss01", "smcp")) for _ in range(r.randint(2, 5)))
    features = table_list([(t, (lambda ls: u16(0, len(ls), *ls))(
        sorted(r.sample(range(len(lookups)), r.randint(0, 3))))) for t in tags])
    names = sorted(r.sample(["DFLT", "dflt", "latn", "cyrl", "hebr", "math"], r.randint(1, 4)))
    scripts = table_list([(t, script_table(r, tags)) for t in names])
    at, offsets = 2 + 2 * len(lookups), []
    for x in lookups:
        offsets.append(at)
        at += len(x)
    lookup_list = u16(len(lookups), *offsets) + b"".join(lookups)
    varies = r.random() < .4
    head = 14 if varies else 10
    lists = u16(head, head + len(scripts), head + len(scripts) + len(features))
    body = scripts + features + lookup_list
    extra, location = {}, ""
    if varies:
        gsub = (u32(0x10001) + lists + u32(head + len(body)) + body
                + F.feature_variations(r, len(lookups), len(tags), 1))
        extra["fvar"] = (u16(1, 0, 16, 2, 1, 20, 0, 8) + b"wght" + F.fixed(100) + F.fixed(400)
                         + F.fixed(900) + u16(0, 256))
        location = "wght=%d" % r.choice((100, 250, 400, 525, 650, 900))
    else:
        gsub = u32(0x10000) + lists + body
    if G.GDEF_ON:
        extra["GDEF"] = P.gdef()
    extra["GSUB"] = gsub
    return base_font(nglyphs=30, cmap_map=CMAP, extra=extra), location


def main(argv):
    seeds = int(argv[argv.index("--seeds") + 1]) if "--seeds" in argv else 300
    first = int(argv[argv.index("--first") + 1]) if "--first" in argv else 0
    os.makedirs(SCRATCH, exist_ok=True)
    text = os.path.join(SCRATCH, "t.txt")
    with open(text, "w", encoding="ascii") as h:
        h.write("".join(chr(c) + "\n" for c in CMAP))
    lines, asked = [], {}
    for seed in range(first, first + seeds):
        font = os.path.join(SCRATCH, "s%d.ttf" % seed)
        data, location = build(seed)
        with open(font, "wb") as h:
            h.write(data)
        r = random.Random(seed * 29 + 1)
        iso, tag = r.choice(SCRIPTS)
        language = r.choice(sorted(G.BCP47) + ["", ""])
        asked[seed] = ["--script", tag] + (["--language", language] if language else []) \
            + (["--location", location] if location else [])
        lines.append("hb-shape --font-file='%s' --output-format=json --no-glyph-names --direction=rtl "
                     "--script=%s%s%s --text-file='%s' > '%s.hb'"
                     % (font, iso, " --language=" + G.BCP47[language] if language else "",
                        " --variations=" + location if location else "", text, font))
    runner = os.path.join(SCRATCH, "run.sh")
    with open(runner, "w", encoding="ascii") as h:
        h.write("set -e\n" + "\n".join(lines) + "\n")
    ref = subprocess.run(oracle_env.command("harfbuzz", ["sh", runner], scratch=SCRATCH),
                         capture_output=True, text=True)
    if ref.returncode:
        sys.stderr.write("hb-shape failed: %s\n" % ref.stderr[-300:])
        return 2
    compared = bad = 0
    kinds = {"a form": 0, "none or several": 0, "itself": 0}
    for seed in range(first, first + seeds):
        font = os.path.join(SCRATCH, "s%d.ttf" % seed)
        with open(font + ".hb", encoding="utf-8") as h:
            hb = [json.loads(l) if l.startswith("[") else [] for l in h.read().split("\n")[:-1]]
        ours = subprocess.run([G.DRIVER, "--rtlm"] + asked[seed] + [font], capture_output=True, text=True)
        if ours.returncode or len(hb) != len(CMAP):
            bad += 1
            print("seed %d: exit %d, %d answers from HarfBuzz %s"
                  % (seed, ours.returncode, len(hb), ours.stderr[-200:]))
            continue
        mine = dict(map(int, l.split()) for l in ours.stdout.splitlines())
        for glyph, run in zip(CMAP.values(), hb):
            compared += 1
            theirs = run[0]["g"] if len(run) == 1 else glyph
            kinds["none or several" if len(run) != 1 else "itself" if theirs == glyph else "a form"] += 1
            if mine.get(glyph, glyph) != theirs:
                bad += 1
                if "-v" in argv:
                    print("seed", seed, asked[seed], "glyph", glyph, "hb", [x["g"] for x in run],
                          "ours", mine.get(glyph))
    print("rtlm_random_diff: %d seeds from %d, %d glyphs (%s), %d differ" % (seeds, first, compared,
          ", ".join("%d %s" % (n, k) for k, n in kinds.items()), bad))
    return 1 if bad or not kinds["a form"] else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
