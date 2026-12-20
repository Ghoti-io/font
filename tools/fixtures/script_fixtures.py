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
"""Fonts that make the script shapers' decisions visible, and the runs for them.

A script shaper decides which syllable a character belongs to, which consonant
is its base, what moves in front of what, and which forms are asked for. With a
font that has no forms, most of those decisions leave no trace in the output.
These fonts give each decision one: every consonant has a distinct half form,
and Ra has a reph, a below form and a pre-base form, each asked for by its own
feature, so a reordering or a wrong feature mask changes a glyph index or a
cluster and HarfBuzz's recorded answer no longer matches.

The runs are syllables built from each script's own characters by a seeded
generator, broken ones included: what a shaper does with a cluster that is not
one is part of its answer.

  * `shaper-indic.ttf`: the Indic scripts under both their old and new script
    tags, Khmer and Myanmar.
  * `shaper-use.ttf`: scripts of the Universal Shaping Engine.
  * `shaper-thai*.ttf`: Thai with the private-use forms old fonts carry in place
    of layout rules: Windows' and the Mac's (`shaper-thai.ttf`), the Mac's alone
    (`-mac`), a few of Windows' beside the Mac's (`-mixed`), and both beside a
    `GSUB` that speaks of Thai, which turns the substitution off (`-gsub`).
  * `shaper-plain.ttf`: no layout tables at all, so Arabic takes its
    presentation-form fallback, Hebrew its composition, Thai and Hangul their
    own preprocessing, and marks are placed from the glyph boxes.
"""

import random
import unicodedata

import layout_fixtures

DOTTED = 0x25CC
ZWNJ = 0x200C
ZWJ = 0x200D

# block start, block end, new tag, old tag, virama, ra, ya, nukta
INDIC = {
    "deva": (0x0900, 0x097F, "dev2", "deva", 0x094D, 0x0930, 0x092F, 0x093C),
    "beng": (0x0980, 0x09FF, "bng2", "beng", 0x09CD, 0x09B0, 0x09AF, 0x09BC),
    "guru": (0x0A00, 0x0A7F, "gur2", "guru", 0x0A4D, 0x0A30, 0x0A2F, 0x0A3C),
    "gujr": (0x0A80, 0x0AFF, "gjr2", "gujr", 0x0ACD, 0x0AB0, 0x0AAF, 0x0ABC),
    "orya": (0x0B00, 0x0B7F, "ory2", "orya", 0x0B4D, 0x0B30, 0x0B2F, 0x0B3C),
    "taml": (0x0B80, 0x0BFF, "tml2", "taml", 0x0BCD, 0x0BB0, 0x0BAF, None),
    "telu": (0x0C00, 0x0C7F, "tel2", "telu", 0x0C4D, 0x0C30, 0x0C2F, 0x0C3C),
    "knda": (0x0C80, 0x0CFF, "knd2", "knda", 0x0CCD, 0x0CB0, 0x0CAF, 0x0CBC),
    "mlym": (0x0D00, 0x0D7F, "mlm2", "mlym", 0x0D4D, 0x0D30, 0x0D2F, None),
}

# ISO 15924 tag, block start, block end
OTHERS_INDIC = {"khmr": (0x1780, 0x17FF), "mym2": (0x1000, 0x109F)}

USE = {
    "tibt": (0x0F00, 0x0FBC), "sinh": (0x0D80, 0x0DFF), "bali": (0x1B00, 0x1B73),
    "java": (0xA980, 0xA9D9), "cham": (0xAA00, 0xAA5F), "lana": (0x1A20, 0x1AAD),
    "batk": (0x1BC0, 0x1BF3), "mtei": (0xABC0, 0xABF9), "sund": (0x1B80, 0x1BBF),
    "lepc": (0x1C00, 0x1C4F), "bugi": (0x1A00, 0x1A1F), "rjng": (0xA930, 0xA95F),
    "kali": (0xA900, 0xA92F), "tglg": (0x1700, 0x171F), "limb": (0x1900, 0x194F),
    "brah": (0x11000, 0x11075), "kthi": (0x11080, 0x110C2),
    "shrd": (0x11180, 0x111DF), "takr": (0x11680, 0x116C9),
    "sidd": (0x11580, 0x115DD), "newa": (0x11400, 0x11461),
    "modi": (0x11600, 0x11659), "gran": (0x11300, 0x11374),
}

PLAIN = {
    "arab": [(0x0621, 0x065F), (0x0670, 0x06D3), (0xFB50, 0xFBFF),
             (0xFE70, 0xFEFC)],
    "hebr": [(0x0591, 0x05F4), (0xFB1D, 0xFB4E)],
    "thai": [(0x0E01, 0x0E5B)],
    "lao ": [(0x0E81, 0x0EDF)],
    "hang": [(0x1100, 0x11FF), (0x302E, 0x302F), (0x3131, 0x3163),
             (0xAC00, 0xAC60)],
    "latn": [(0x0041, 0x005A), (0x0061, 0x007A), (0x00C0, 0x00FF),
             (0x0300, 0x036F)],
}


def assigned(lo, hi):
    return [c for c in range(lo, hi + 1)
            if unicodedata.category(chr(c)) not in ("Cn", "Co", "Cs")]


def letters(chars):
    return [c for c in chars if unicodedata.category(chr(c)) == "Lo"]


def marks(chars):
    return [c for c in chars if unicodedata.category(chr(c))[0] == "M"]


def name(cp):
    return "u%04X" % cp


def indic_features(tag, spec, chars):
    """The feature file text for one Indic script tag, and the glyphs it adds."""
    lo, _, new, _, virama, ra, ya, nukta = spec
    cons = [c for c in letters(chars) if lo + 0x15 <= c <= lo + 0x39]
    old = tag != new
    glyphs = []

    def made(stem):
        glyph = "%s.%s" % (stem, tag)
        glyphs.append(glyph)
        return glyph

    v, r, y = name(virama), name(ra), name(ya)
    lines = {}

    def rule(feature, text):
        lines.setdefault(feature, []).append(text)

    if nukta:
        for c in cons[:4]:
            rule("nukt", "sub %s %s by %s;" % (name(c), name(nukta),
                                             made(name(c) + ".nukt")))
    if len(cons) > 3:
        rule("akhn", "sub %s %s %s by %s;" % (name(cons[0]), v, name(cons[-3]),
                                             made("akhn")))
    rule("rphf", "sub %s %s by %s;" % (r, v, made("reph")))
    # The old script tags ask for the consonant and then the virama.
    pair = (lambda c: "%s %s" % (c, v)) if old else (lambda c: "%s %s" % (v, c))
    rule("blwf", "sub %s by %s;" % (pair(r), made("rakar")))
    rule("pref", "sub %s by %s;" % (pair(name(cons[2])), made("prebase")))
    rule("pstf", "sub %s by %s;" % (pair(y), made("yaphala")))
    for c in cons:
        if c != ra:
            rule("half", "sub %s %s by %s;" % (name(c), v,
                                             made(name(c) + ".half")))
    for c in cons[:5]:
        rule("vatu", "sub %s rakar.%s by %s;" % (name(c), tag,
                                                made(name(c) + ".vatu")))
    rule("cjct", "sub %s %s %s by %s;" % (name(cons[4]), v, name(cons[5]),
                                        made("cjct")))
    rule("init", "sub %s by %s;" % (name(cons[0]), made("init")))
    rule("pres", "sub %s.half.%s by %s;" % (name(cons[1]), tag, made("pres")))
    rule("abvs", "sub reph.%s by %s;" % (tag, made("abvs")))
    rule("blws", "sub rakar.%s by %s;" % (tag, made("blws")))
    rule("psts", "sub yaphala.%s by %s;" % (tag, made("psts")))
    rule("haln", "sub %s %s by %s;" % (name(cons[6]), v, made("haln")))
    out = []
    for feature, rules in lines.items():
        out.append("feature %s { script %s; %s } %s;"
                   % (feature, tag, " ".join(rules), feature))
    return out, glyphs


def context_rphf(tag, spec):
    """Ra and virama become a reph through a context, not a ligature, so that
    "would this substitute?" has to read a chain."""
    _, _, _, _, virama, ra, _, _ = spec
    made = "reph.%s" % tag
    text = [
        "lookup make_%s { sub %s %s by %s; } make_%s;"
        % (tag, name(ra), name(virama), made, tag),
        "feature rphf { script %s; sub %s' lookup make_%s %s'; } rphf;"
        % (tag, name(ra), tag, name(virama)),
    ]
    return text, [made]


def indic_font(mf, out, old=False):
    """The Indic scripts under one generation of script tags: a font that had
    both would never be asked for the older one."""
    cmap, glyphs, text = {}, [], []
    tags = []
    for key, spec in sorted(INDIC.items()):
        chars = assigned(spec[0], spec[1])
        cmap.update({c: name(c) for c in chars})
        for tag in ((spec[3],) if old else (spec[2],)):
            # Two scripts state their reph through a context.
            if tag in ("tel2", "knda"):
                lines, extra = context_rphf(tag, spec)
                more, added = indic_features(tag, spec, chars)
                more = [m for m in more
                        if not m.startswith(("feature rphf", "feature abvs"))]
                lines += more
                extra = sorted(set(extra + added))
            else:
                lines, extra = indic_features(tag, spec, chars)
            text += lines
            glyphs += extra
            tags.append(tag)
    if old:
        write(mf, out, "Shaper Indic Old", cmap, glyphs, tags, text)
        return
    khmer = assigned(*OTHERS_INDIC["khmr"])
    myanmar = assigned(*OTHERS_INDIC["mym2"])
    cmap.update({c: name(c) for c in khmer + myanmar})
    for feature, rules, extra in (
            ("pref", "sub u17D2 u179A by coro;", "coro"),
            ("blwf", "sub u17D2 u1780 by coka;", "coka"),
            ("abvf", "sub u17D2 u1781 by cokha;", "cokha"),
            ("pstf", "sub u17D2 u1799 by coyo;", "coyo"),
            ("clig", "sub u1780 coka by kakka;", "kakka")):
        text.append("feature %s { script khmr; %s } %s;"
                    % (feature, rules, feature))
        glyphs.append(extra)
    for feature, rules, extra in (
            ("rphf", "sub u1004 u103A u1039 by kinzi;", "kinzi"),
            ("pref", "sub u103C by medialra;", "medialra"),
            ("blwf", "sub u1039 u1000 by stacked;", "stacked"),
            ("pstf", "sub u103B by medialya;", "medialya")):
        text.append("feature %s { script mym2; %s } %s;"
                    % (feature, rules, feature))
        glyphs.append(extra)
    tags += ["khmr", "mym2"]
    write(mf, out, "Shaper Indic", cmap, glyphs, tags, text)


def use_font(mf, out):
    cmap, glyphs, text, tags = {}, [], [], []
    for tag, (lo, hi) in sorted(USE.items()):
        chars = assigned(lo, hi)
        cmap.update({c: name(c) for c in chars})
        cons = letters(chars)
        halants = [c for c in marks(chars)
                   if any(word in unicodedata.name(chr(c), "")
                          for word in ("VIRAMA", "COENG", "HALANTA", "PANGKON",
                                       "SAKOT", "ADEG", "PAMAAEH", "KILLER",
                                       "AL-LAKUNA"))]
        lines = {}

        def made(stem):
            glyph = "%s.%s" % (stem, tag)
            glyphs.append(glyph)
            return glyph

        if halants and len(cons) > 8:
            h = name(halants[0])
            ra = next((c for c in cons
                       if unicodedata.name(chr(c), "").endswith(" RA")), cons[1])
            lines["rphf"] = "sub %s %s by %s;" % (name(ra), h, made("reph"))
            lines["pref"] = "sub %s %s by %s;" % (h, name(ra), made("prebase"))
            lines["blwf"] = "sub %s %s by %s;" % (h, name(cons[3]), made("below"))
            lines["pstf"] = "sub %s %s by %s;" % (h, name(cons[4]), made("post"))
            lines["half"] = " ".join(
                "sub %s %s by %s;" % (name(c), h, made(name(c) + ".half"))
                for c in cons[5:9])
        if len(cons) > 2:
            for position, feature in enumerate(("isol", "init", "medi", "fina")):
                lines[feature] = "sub %s by %s;" % (
                    name(cons[position % 2]), made("form%d" % position))
        for feature, body in lines.items():
            text.append("feature %s { script %s; %s } %s;"
                        % (feature, tag, body, feature))
        if lines:
            tags.append(tag)
    write(mf, out, "Shaper USE", cmap, glyphs, tags, text)


def write(mf, out, label, cmap, glyphs, tags, features):
    cmap = dict(cmap)
    cmap[DOTTED] = "dotted"
    cmap[ZWNJ] = "zwnj"
    cmap[ZWJ] = "zwj"
    order = ["dotted", "zwnj", "zwj"] + [name(c) for c in sorted(cmap)
                                         if c not in (DOTTED, ZWNJ, ZWJ)]
    order += sorted(set(glyphs))
    advances = {}
    for position, glyph in enumerate(order):
        advances[glyph] = 400 + position % 37 * 10
    for cp, glyph in cmap.items():
        if unicodedata.category(chr(cp)) in ("Mn", "Me", "Cf"):
            advances[glyph] = 0
    fea = "\n".join("languagesystem %s dflt;" % t for t in ["DFLT"] + tags)
    fea += "\n" + "\n".join(features) + "\n"
    build(mf, out, label, order, advances, cmap, fea)


def build(mf, out, label, order, advances, cmap, fea):
    full = [".notdef", "space"] + order
    widths = dict(advances)
    widths.update({".notdef": 600, "space": 300})
    shapes = {}
    for glyph in full:
        width = widths[glyph]
        shapes[glyph] = (layout_fixtures.empty()
                         if glyph in ("space", "zwnj", "zwj")
                         else layout_fixtures.box(width or 200))
    mapping = {0x20: "space"}
    mapping.update(cmap)
    low = {k: v for k, v in mapping.items() if k < 0x10000}
    subtables = [mf.subtable(4, 0, 3, low), mf.subtable(4, 3, 1, low)]
    if len(low) != len(mapping):
        subtables.append(mf.subtable(12, 3, 10, mapping))
    fb = mf.truetype(label, subtables, order=full, glyphs=shapes,
                     advances=widths)
    if fea:
        layout_fixtures.addOpenTypeFeaturesFromString(fb.font, fea)
    fb.save(out)


def plain_font(mf, out):
    cmap = {}
    for ranges in PLAIN.values():
        for lo, hi in ranges:
            cmap.update({c: name(c) for c in assigned(lo, hi)})
    write(mf, out, "Shaper Plain", cmap, [], [], [])


# --- cases ----------------------------------------------------------------

def pick(rng, pool, chance):
    return [rng.choice(pool)] if pool and rng.random() < chance else []


def indic_words(spec, seed, count):
    lo, hi, _, _, virama, ra, ya, nukta = spec
    chars = assigned(lo, hi)
    cons = [c for c in letters(chars) if lo + 0x15 <= c <= lo + 0x39]
    vowels = [c for c in letters(chars) if c < lo + 0x15]
    matras = [c for c in marks(chars) if lo + 0x3E <= c < virama
              or virama < c <= lo + 0x63]
    signs = [c for c in marks(chars) if c < lo + 0x04]
    rng = random.Random(seed)
    favored = [ra, ya, cons[2]]
    out = []

    def consonant():
        c = rng.choice(favored) if rng.random() < 0.4 else rng.choice(cons)
        return [c] + (pick(rng, [nukta], 0.15) if nukta else [])

    for index in range(count):
        word = []
        for _ in range(1 if index % 5 else 2):
            if rng.random() < 0.3:
                word += [ra, virama]
            word += consonant()
            while rng.random() < 0.45:
                word += [virama] + pick(rng, [ZWJ, ZWNJ], 0.2) + consonant()
            if rng.random() < 0.15:
                word += pick(rng, [ZWJ, ZWNJ], 0.5) + [virama]
            word += pick(rng, matras, 0.6) + pick(rng, matras, 0.15)
            word += pick(rng, signs, 0.25)
        out.append(word)
    # Every vowel sign after one consonant, and after a cluster with a reph.
    for m in matras:
        out.append([cons[0], m])
        out.append([ra, virama, cons[1], virama, cons[2], m])
    # Broken clusters: a vowel, then whatever the block holds.
    for _ in range(12):
        out.append(pick(rng, vowels, 0.7)
                   + [rng.choice(chars) for _ in range(rng.randint(1, 4))])
    out.append([ra, virama, ZWJ, cons[0]])
    out.append([cons[0], virama, ZWNJ, ra, virama, ya])
    out.append([virama, cons[0]])
    out.append([DOTTED, virama, cons[0]])
    return out


def free_words(chars, seed, count):
    """Words of a script whose syllables follow no one pattern: a letter, then
    often a mark that joins another, or a mark on it."""
    rng = random.Random(seed)
    base = letters(chars) or chars
    signs = marks(chars)
    out = []
    for _ in range(count):
        word = [rng.choice(base)]
        for _ in range(rng.randint(1, 6)):
            roll = rng.random()
            if roll < 0.3:
                word.append(rng.choice(base))
            elif roll < 0.9 and signs:
                word.append(rng.choice(signs))
            elif roll < 0.94:
                word.append(rng.choice((ZWJ, ZWNJ)))
            else:
                word.append(rng.choice(chars))
        out.append(word)
    for m in signs:
        out.append([base[len(out) % len(base)], m])
    return out


def cases_of(script, words):
    return [(script, None, None, word, "script syllable") for word in words]


def write_cases(out, cases):
    with open(out, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(layout_fixtures.cases_text(cases))


def indic_cases(mf, out, old=False):
    cases = []
    for seed, (key, spec) in enumerate(sorted(INDIC.items())):
        words = indic_words(spec, 100 + seed, 40)
        cases += cases_of(key, words)
    if old:
        write_cases(out, cases)
        return
    khmer = assigned(*OTHERS_INDIC["khmr"])
    myanmar = assigned(*OTHERS_INDIC["mym2"])
    words = free_words(khmer, 7, 60)
    rng = random.Random(8)
    for _ in range(50):
        word = [rng.choice(range(0x1780, 0x17A3))]
        for _ in range(rng.randint(0, 2)):
            word += [0x17D2, rng.choice((0x179A, 0x1780, 0x1781, 0x1799))]
        word += pick(rng, range(0x17B6, 0x17C6), 0.8)
        word += pick(rng, range(0x17C6, 0x17D2), 0.4)
        words.append(word)
    cases += cases_of("khmr", words)
    words = free_words(myanmar, 9, 80)
    rng = random.Random(10)
    for _ in range(80):
        word = []
        if rng.random() < 0.3:
            word += [0x1004, 0x103A, 0x1039]
        word.append(rng.choice(range(0x1000, 0x1021)))
        if rng.random() < 0.3:
            word += [0x1039, rng.choice((0x1000, 0x1001, 0x1010))]
        for medial in (0x103B, 0x103C, 0x103D, 0x103E):
            if rng.random() < 0.25:
                word.append(medial)
        for pool, chance in (([0x1031], 0.4), ([0x102D, 0x102E, 0x1032], 0.3),
                             ([0x102F, 0x1030], 0.3), ([0x102B, 0x102C], 0.3),
                             ([0x1036], 0.2), ([0x1037], 0.2), ([0x103A], 0.2),
                             ([0x1038], 0.2), ([0xFE00, 0x200C], 0.1)):
            word += pick(rng, pool, chance)
        words.append(word)
    cases += cases_of("mymr", words)
    write_cases(out, cases)


def use_cases(mf, out):
    cases = []
    for seed, (tag, (lo, hi)) in enumerate(sorted(USE.items())):
        cases += cases_of(tag, free_words(assigned(lo, hi), 200 + seed, 40))
    write_cases(out, cases)


def plain_cases(mf, out):
    cases = []
    for seed, (tag, ranges) in enumerate(sorted(PLAIN.items())):
        chars = [c for lo, hi in ranges for c in assigned(lo, hi)
                 if not 0xFB50 <= c <= 0xFEFC]
        words = free_words(chars, 300 + seed, 60)
        rng = random.Random(400 + seed)
        if tag == "hang":
            for _ in range(60):
                word = [rng.choice(range(0x1100, 0x1113)),
                        rng.choice(range(0x1161, 0x1176))]
                word += pick(rng, range(0x11A8, 0x11C3), 0.5)
                word += pick(rng, [0x302E, 0x302F], 0.3)
                words.append(word)
                words.append([rng.choice(range(0xAC00, 0xAC60)),
                              rng.choice(range(0x11A8, 0x11C3))])
        if tag == "thai":
            for c in range(0x0E01, 0x0E2F):
                words.append([c, rng.choice((0x0E34, 0x0E48, 0x0E38)),
                              rng.choice((0x0E49, 0x0E33, 0x0E4A))])
        if tag == "arab":
            joiners = list(range(0x0626, 0x064B))
            for _ in range(80):
                word = [rng.choice(joiners)
                        for _ in range(rng.randint(1, 5))]
                if rng.random() < 0.4:
                    word += [0x0644, rng.choice((0x0627, 0x0622, 0x0623,
                                                 0x0625))]
                if rng.random() < 0.3:
                    word += [0x0651, rng.choice((0x064E, 0x064F, 0x0650))]
                words.append(word)
        if tag == "hebr":
            for c in range(0x05D0, 0x05EB):
                words.append([c, 0x05BC, rng.choice((0x05B4, 0x05B9, 0x05C1,
                                                     0x05C2, 0x05BF))])
        cases += cases_of(None, words)
    write_cases(out, cases)


# --- Thai private-use forms -----------------------------------------------

THAI_WINDOWS = list(range(0xF700, 0xF71B))
THAI_MAC = list(range(0xF884, 0xF89F))
# A consonant of each kind: plain, ascender, the two that lose a descender, and
# one with a deep descender.
THAI_KINDS = (0x0E01, 0x0E1B, 0x0E0D, 0x0E10, 0x0E0E)
THAI_MARKS = (0x0E31, 0x0E34, 0x0E35, 0x0E36, 0x0E37, 0x0E38, 0x0E39, 0x0E3A,
              0x0E47, 0x0E48, 0x0E49, 0x0E4A, 0x0E4B, 0x0E4C, 0x0E4D, 0x0E4E,
              0x0E33)


def thai_font(mf, out, pua, gsub=False):
    cmap = {c: name(c) for c in assigned(0x0E01, 0x0E5B)}
    cmap.update({c: name(c) for c in pua})
    cmap.update({c: name(c) for c in (0x0041, 0x0301, 0x034F)})
    features = (["feature liga { script thai; sub u0041 by u0041; } liga;"]
                if gsub else [])
    write(mf, out, "Shaper Thai", cmap, [], ["thai"] if gsub else [], features)


def thai_words():
    """Every pair of marks on a consonant of each kind, longer stacks, what ends
    a consonant's reach, and seeded mixtures."""
    out = []
    for c in THAI_KINDS:
        for m in THAI_MARKS:
            out.append([c, m])
            out += [[c, m, n] for n in THAI_MARKS]
    for c in range(0x0E01, 0x0E2F):
        out += [[c, 0x0E48], [c, 0x0E38], [c, 0x0E34]]
    for c in THAI_KINDS:
        stack = (0x0E31, 0x0E38, 0x0E48, 0x0E3A)
        out += [[c, m, n, o] for m in stack for n in stack for o in stack]
    # No consonant, or something between it and the mark.
    for between in (None, 0x0E40, 0x0E32, 0x0E30, 0x0E46, 0x0E24, 0x0E2F,
                    0x0E50, 0x0041, 0x0301, 0x034F, ZWJ, ZWNJ, 0x0020,
                    DOTTED):
        for base in (None, 0x0E1B, 0x0E0D):
            for m in (0x0E38, 0x0E48, 0x0E34):
                word = [x for x in (base, between, m) if x is not None]
                out += [word, word + [0x0E49]]
    rng = random.Random(500)
    pool = list(THAI_KINDS) + [0x0E40, 0x0E32] + list(THAI_MARKS) * 2
    out += [[rng.choice(pool) for _ in range(rng.randint(2, 7))]
            for _ in range(300)]
    return out


def thai_cases(mf, out):
    write_cases(out, cases_of("thai", thai_words()))


def thai_form_cases(mf, out):
    """Enough to reach every private-use form, for the variant fonts."""
    words = []
    for c in THAI_KINDS:
        for m in THAI_MARKS:
            words += [[c, m], [c, 0x0E31, m]]
    for tone in range(0x0E48, 0x0E4D):
        words += [[0x0E01, tone], [0x0E1B, tone], [0x0E1B, 0x0E34, tone]]
    cases = cases_of("thai", words)
    write_cases(out, cases)
