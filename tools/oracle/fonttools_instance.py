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
"""Compare written instances with fontTools' instancer.

`locate jobs.json` prints for each job {"font", "location"} the location in
user space and in 2.14. `compare jobs.json`, with "ours" added, prints the glyphs whose outline, advance or bearing differ.
fontTools reads our file too, so this is also a second reader of what was
written.
"""

import io
import json
import sys

from fontTools.pens.recordingPen import DecomposingRecordingPen
from fontTools.ttLib import TTFont
from fontTools.varLib import instancer


def contours(glyphs, name):
    """The glyph as closed point lists, without segments of no length."""
    pen = DecomposingRecordingPen(glyphs)
    glyphs[name].draw(pen)
    out, current = [], []
    for op, points in pen.value:
        if op == "moveTo":
            current = [("M",) + points]
        elif op in ("closePath", "endPath"):
            if len(current) > 1 and current[-1][0] == "lineTo" \
                    and current[-1][-1] == current[0][1]:
                current.pop()
            out.append(current)
        elif not (op == "lineTo" and points[0] == current[-1][-1]):
            current.append((op,) + points)
    return out


def near(a, b, tolerance):
    if len(a) != len(b):
        return False
    for x, y in zip(a, b):
        if len(x) != len(y):
            return False
        for s, t in zip(x, y):
            if len(s) != len(t) or s[0] != t[0]:
                return False
            for p, q in zip(s[1:], t[1:]):
                if (p is None) != (q is None):
                    return False
                if p is not None and (abs(p[0] - q[0]) > tolerance
                                      or abs(p[1] - q[1]) > tolerance):
                    return False
    return True


def stored(font, gid):
    """A `glyf` glyph as the table states it: its points, or its components."""
    table = font["glyf"]
    glyph = table[font.getGlyphOrder()[gid]]
    if glyph.isComposite():
        return [(font.getGlyphID(c.glyphName), getattr(c, "x", None),
                 getattr(c, "y", None), getattr(c, "firstPt", None),
                 getattr(c, "secondPt", None), getattr(c, "transform", None))
                for c in glyph.components]
    if not glyph.numberOfContours:
        return []
    points, ends, flags = glyph.getCoordinates(table)
    return (list(points), list(ends), [f & 1 for f in flags])


def locate(job):
    """The location in user space, and the 2.14 coordinates it quantizes to."""
    source = TTFont(job["font"])
    axes = {a.axisTag: a for a in source["fvar"].axes}
    location = {tag: max(a.minValue, min(a.maxValue,
                                         job["location"].get(tag, a.defaultValue)))
                for tag, a in axes.items()}
    normal = source.getGlyphSet(location=location).location
    return location, [round(normal.get(tag, 0) * 16384) for tag in axes]


def compare(job):
    source = TTFont(job["font"])
    location = job["user"]
    # The coordinates ours was written at, so both read one location: this
    # library rounds a normalized coordinate as FreeType does, fontTools not.
    normal = {a.axisTag: c / 16384 for a, c in zip(source["fvar"].axes, job["coords"])}
    ours = TTFont(job["ours"])
    # fontTools' own drawing of the source at the location: HVAR's advances.
    drawn = TTFont(job["font"]).getGlyphSet(location=normal, normalized=True)
    names = source.getGlyphOrder()
    wrong = ["table " + t for t in ours.keys() if t in
             ("fvar", "gvar", "avar", "cvar", "HVAR", "VVAR", "MVAR", "STAT", "CFF2")]
    if len(ours.getGlyphOrder()) != len(names):
        return wrong + ["glyph count"]
    if "CFF " in ours:
        # CFF2 keeps fractions here and in fontTools' drawing alike.
        mine = ours.getGlyphSet()
        for gid, (a, b) in enumerate(zip(ours.getGlyphOrder(), names)):
            x, y = contours(mine, a), contours(drawn, b)
            if not near(x, y, 0.05):
                wrong.append("outline %d: %r / %r" % (gid, x, y))
            if abs(ours["hmtx"][a][0] - drawn[b].width) > 0.5:
                wrong.append("advance %d: %r / %r" % (gid, ours["hmtx"][a][0], drawn[b].width))
        return wrong
    # The instancer takes user values and normalizes them itself; it is handed
    # ours instead, for the reason above.
    exact = instancer.NormalizedAxisLimits(
        {tag: instancer.NormalizedAxisTripleAndDistances(v, v, v)
         for tag, v in normal.items()})
    instancer.AxisLimits.normalize = lambda self, font, usingAvar=True: exact
    theirs = instancer.instantiateVariableFont(source, location)
    buffer = io.BytesIO()
    theirs.save(buffer)
    theirs = TTFont(buffer)
    # Where HVAR speaks, the advance is its delta and the first phantom point
    # stays put; the instancer takes both from gvar instead.
    hvar = "HVAR" in source
    for gid, (a, b) in enumerate(zip(ours.getGlyphOrder(), theirs.getGlyphOrder())):
        if stored(ours, gid) != stored(theirs, gid):
            wrong.append("glyph %d: %r / %r" % (gid, stored(ours, gid), stored(theirs, gid)))
        m, n = ours["hmtx"][a], theirs["hmtx"][b]
        if hvar:
            if abs(m[0] - drawn[names[gid]].width) > 0.5:
                wrong.append("advance %d: %r / %r" % (gid, m[0], drawn[names[gid]].width))
        elif tuple(m) != tuple(n):
            wrong.append("hmtx %d: %r / %r" % (gid, m, n))
    # What MVAR moves, and the vertical metrics.
    if "MVAR" in source:
        for table, fields in (
                ("OS/2", ("sTypoAscender", "sTypoDescender", "sTypoLineGap",
                          "usWinAscent", "usWinDescent", "sxHeight", "sCapHeight",
                          "ySubscriptXSize", "ySuperscriptXSize", "yStrikeoutSize",
                          "yStrikeoutPosition")),
                ("hhea", ("caretSlopeRise", "caretSlopeRun", "caretOffset")),
                ("post", ("underlinePosition", "underlineThickness"))):
            for field in fields:
                m, n = getattr(ours[table], field, None), getattr(theirs[table], field, None)
                if m != n:
                    wrong.append("%s.%s: %r / %r" % (table, field, m, n))
    if "vmtx" in source:
        for gid, (a, b) in enumerate(zip(ours.getGlyphOrder(), theirs.getGlyphOrder())):
            m, n = ours["vmtx"][a], theirs["vmtx"][b]
            if "VVAR" in source:
                if abs(m[0] - drawn[names[gid]].height) > 0.5:
                    wrong.append("vadvance %d: %r / %r" % (gid, m[0], drawn[names[gid]].height))
            elif tuple(m) != tuple(n):
                wrong.append("vmtx %d: %r / %r" % (gid, m, n))
    if "cvt " in theirs and list(ours["cvt "].values) != list(theirs["cvt "].values):
        wrong.append("cvt")
    return wrong


def main():
    mode, path = sys.argv[1:3]
    with open(path) as handle:
        jobs = json.load(handle)
    for job in jobs:
        try:
            if mode == "locate":
                location, coords = locate(job)
                print(json.dumps({"user": location, "coords": coords}))
            else:
                wrong = compare(job)
                print(json.dumps({"ours": job["ours"], "wrong": wrong[:4],
                                  "count": len(wrong)}))
        except Exception as error:  # reported, and counted as a failure
            print(json.dumps({"ours": job.get("ours"), "error": repr(error)[:300]}))


if __name__ == "__main__":
    main()
