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
"""Every glyph's `rtlm` form in real fonts, as fontTools reads the `GSUB`.

Runs inside the fontTools image: fonttools_rtlm.py FONT... Prints a line of JSON for each
script and language system that has an `rtlm`: the font, the tags, and the pairs of glyph
IDs. The lookups run in index order, each on what the last one made. Only substitutions of
one glyph for one are read (types 1 and 2, extended or not); any other kind of lookup is
named, for the caller to report.
"""

import json
import sys

from fontTools.ttLib import TTFont


def glyph_class(font, glyph):
    if "GDEF" in font and font["GDEF"].table.GlyphClassDef:
        return font["GDEF"].table.GlyphClassDef.classDefs.get(glyph, 0)
    return 1


def forms(font, lookups, other):
    order = font.getGlyphOrder()
    now = {}
    for index in sorted(lookups):
        lookup = font["GSUB"].table.LookupList.Lookup[index]
        # IgnoreBaseGlyphs, IgnoreLigatures, IgnoreMarks are bits 1, 2, 3, as the classes are.
        if lookup.LookupFlag & ~0x000F:
            other.add("flag %#x" % lookup.LookupFlag)
        step = {}
        for sub in lookup.SubTable:
            sub = getattr(sub, "ExtSubTable", sub)
            if sub.LookupType not in (1, 2):
                other.add("type %d" % sub.LookupType)
                continue
            for glyph, to in sub.mapping.items():
                to = to if isinstance(to, (list, tuple)) else [to]
                step.setdefault(glyph, to[0] if len(to) == 1 else None)
        for glyph in order:
            at = now.get(glyph, glyph)
            if at in step and not lookup.LookupFlag & (1 << glyph_class(font, at)) & 0x0E:
                now[glyph] = step[at]
    return sorted((font.getGlyphID(a), font.getGlyphID(b)) for a, b in now.items() if b is not None)


def main(paths):
    for path in paths:
        font = TTFont(path, fontNumber=0)
        table = font["GSUB"].table if "GSUB" in font else None
        if not table or not table.ScriptList or not table.FeatureList:
            continue
        for script in table.ScriptList.ScriptRecord:
            systems = [("", script.Script.DefaultLangSys)]
            systems += [(l.LangSysTag, l.LangSys) for l in script.Script.LangSysRecord]
            for language, system in systems:
                if system is None:
                    continue
                listed = [table.FeatureList.FeatureRecord[i] for i in system.FeatureIndex]
                found = next((f for f in listed if f.FeatureTag == "rtlm"), None)
                if found:
                    other = set()
                    pairs = forms(font, found.Feature.LookupListIndex, other)
                    print(json.dumps([path, script.ScriptTag, language, pairs, sorted(other)]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
