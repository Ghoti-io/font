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
"""fontTools' side of code_diff.py: one JSON line per font.

`codes` is the glyph name at each of the 256 codes, `cids` the glyph of each CID.
A font whose encoding fontTools names but does not carry (the Expert encoding)
says `expert`, and a font with no CFF or Type 1 program says `none`.
"""

import io
import json
import sys

from fontTools.cffLib import CFFFontSet
from fontTools.encodings.StandardEncoding import StandardEncoding
from fontTools.t1Lib import T1Font
from fontTools.ttLib import TTFont


def of_names(names, have):
    return [n if n in have else ".notdef" for n in names]


def cff(path):
    with open(path, "rb") as handle:
        data = handle.read()
    if data[:1] == b"\x01":
        fontset = CFFFontSet()
        fontset.decompile(io.BytesIO(data), None)
    else:
        font = TTFont(path, fontNumber=0)
        if "CFF " not in font:
            return {"none": True}
        fontset = font["CFF "].cff
    top = fontset[fontset.fontNames[0]]
    charset = top.charset
    if hasattr(top, "ROS"):
        cids = {}
        for gid, name in enumerate(charset[1:], 1):
            cids.setdefault(int(name[3:]), gid)
        return {"cids": sorted(cids.items())}
    encoding = getattr(top, "Encoding", "StandardEncoding")
    if encoding == "ExpertEncoding":
        return {"expert": True}
    if encoding == "StandardEncoding":
        encoding = StandardEncoding
    return {"codes": of_names(encoding, set(charset))}


def type1(path):
    font = T1Font(path)
    font.parse()
    encoding = font["Encoding"]
    if encoding == "StandardEncoding":
        encoding = StandardEncoding
    return {"codes": of_names(encoding, set(font["CharStrings"].keys()))}


def main(paths):
    for path in paths:
        try:
            with open(path, "rb") as handle:
                head = handle.read(2)
            answer = type1(path) if head in (b"%!", b"\x80\x01") else cff(path)
        except Exception as error:  # reported, never swallowed
            answer = {"refused": "%s: %s" % (type(error).__name__, error)}
        answer["font"] = path
        print(json.dumps(answer))


if __name__ == "__main__":
    main(sys.argv[1:])
