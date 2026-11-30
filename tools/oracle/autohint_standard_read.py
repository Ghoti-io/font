#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Font.
"""Read which letter FreeType's automatic hinter takes a script's standard stem widths from.

    autohint_standard_read.py FONT PROBE LO HI [--bar T] [--stroke S] [--invert]

FreeType pairs two segments without charging for their distance up to the widest stem of the script's standard letter. The
glyph at code point PROBE (hex, mapped in FONT, in the script's range) is replaced by a probe: a long bottom 300/1000 em up,
feet 10/1000 em tall at its ends and a bar T/1000 em tall (110 by default) between them. Below the widest standard stem the
bottom pairs with the bar; above it, with the feet, which the normal target then snaps to 56/64 at 28 px. The letters LO..HI
(hex) are replaced in halving groups by rings of an S/1000 em stroke (100 by default) in their own boxes, and the groups that
move the switch are narrowed down to the letters that do. Choose T just above the switch the face has as it is (so that it
pairs with the feet) and S well above T; with --invert, T below it and S small, a letter being one whose thin ring makes it
pair with the feet. A run that pairs the same way whatever is replaced has nothing to find (an extra-light face, whose stems
are never snapped, or a standard letter outside LO..HI). Run where the fonttools and freetype oracles are.
"""
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
# Where the probe faces are written: inside the tree, which the oracles' containers mount (a /tmp directory they do not).
SCRATCH = os.path.join(os.path.dirname(os.path.dirname(HERE)), "build", "scratch", "standard_read")
import hint_diff
import oracle_env


def build(src, out, probe, bar, stroke, letters):
    """(In the fonttools image.) FONT with PROBE as the probe and each of LETTERS a ring; prints the probe's glyph id."""
    from fontTools.pens.ttGlyphPen import TTGlyphPen
    from fontTools.ttLib import TTFont
    face = TTFont(src)
    up = face["head"].unitsPerEm
    unit = lambda v: round(v * up / 1000)
    cmap = face.getBestCmap()
    glyf = face["glyf"]
    st = unit(stroke)

    def ellipse(pen, left, bottom, right, top, clockwise):
        cx, cy = (left + right) // 2, (bottom + top) // 2
        legs = [((right, top), (right, cy)), ((right, bottom), (cx, bottom)), ((left, bottom), (left, cy)), ((left, top), (cx, top))]
        if not clockwise:
            legs = [((left, top), (left, cy)), ((left, bottom), (cx, bottom)), ((right, bottom), (right, cy)), ((right, top), (cx, top))]
        pen.moveTo((cx, top))
        for control, end in legs:
            pen.qCurveTo(control, end)
        pen.closePath()

    for c in letters:
        name = cmap.get(c)
        if not name:
            continue
        g = glyf[name]
        left, bottom, right, top = (g.xMin, g.yMin, g.xMax, g.yMax) if g.numberOfContours else (0, 0, unit(500), unit(700))
        if right - left < 4 * st:
            left, right = (left + right) // 2 - 2 * st, (left + right) // 2 + 2 * st
        if top - bottom < 4 * st:
            bottom, top = (bottom + top) // 2 - 2 * st, (bottom + top) // 2 + 2 * st
        pen = TTGlyphPen(None)
        ellipse(pen, left, bottom, right, top, True)
        ellipse(pen, left + st, bottom + st, right - st, top - st, False)
        glyf[name] = pen.glyph()
    name = cmap[probe]
    pen = TTGlyphPen(None)
    points = [(0, 300), (0, 310), (100, 310), (100, 300 + bar), (600, 300 + bar), (600, 310), (700, 310), (700, 300)]
    pen.moveTo(tuple(unit(v) for v in points[0]))
    for p in points[1:]:
        pen.lineTo(tuple(unit(v) for v in p))
    pen.closePath()
    glyf[name] = pen.glyph()
    face["hmtx"].metrics[name] = (unit(800), 0)
    face.save(out)
    print(face.getGlyphID(name))


def main(argv):
    if len(argv) > 1 and argv[1] == "--build":
        build(argv[2], argv[3], int(argv[4], 16), int(argv[5]), int(argv[6]), [int(v, 16) for v in argv[7].split(",") if v])
        return 0
    args = argv[1:]
    bar, stroke, invert = 110, 100, False
    rest = []
    while args:
        a = args.pop(0)
        if a == "--bar":
            bar = int(args.pop(0))
        elif a == "--stroke":
            stroke = int(args.pop(0))
        elif a == "--invert":
            invert = True
        else:
            rest.append(a)
    if len(rest) != 4:
        print(__doc__)
        return 2
    src, probe, lo, hi = os.path.abspath(rest[0]), rest[1], int(rest[2], 16), int(rest[3], 16)
    scratch = os.path.join(SCRATCH, "%d" % os.getpid())
    os.makedirs(scratch, exist_ok=True)
    try:
        count = [0]

        def moves(group):
            count[0] += 1
            out = os.path.join(scratch, "probe%d.ttf" % count[0])
            command = oracle_env.command("fonttools", ["python3", os.path.abspath(__file__), "--build", src, out, probe, str(bar),
                                                       str(stroke), ",".join("%X" % c for c in group)], scratch=scratch)
            done = subprocess.run(command, capture_output=True, text=True)
            if done.returncode != 0:
                raise SystemExit(done.stderr[-600:])
            gid = int(done.stdout.split()[-1])
            theirs, _ = hint_diff.theirs(out, 35, 28, 1, "-", "auto")
            points = theirs[gid][1]
            with_bar = points[1][1] - points[0][1] < 48
            return with_bar != invert

        def narrow(group):
            if not moves(group):
                return []
            if len(group) == 1:
                return group
            half = len(group) // 2
            return narrow(group[:half]) + narrow(group[half:])

        if moves([]):
            print("the probe pairs the moved way with nothing replaced: choose another --bar")
            return 1
        found = narrow([c for c in range(lo, hi + 1) if c != int(probe, 16)])
        print("standard letters: %s" % (" ".join("U+%04X" % c for c in found) or "none in range"))
    finally:
        shutil.rmtree(scratch, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
