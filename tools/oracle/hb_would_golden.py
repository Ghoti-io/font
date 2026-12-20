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
#
# Ghoti.io Font is distributed in the hope that it will be useful, but
# WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
# or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
# License for more details.
#
# You should have received a copy of the GNU Lesser General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
"""Record HarfBuzz's answers for fonts that ask "would this lookup substitute?".

The Indic shaper places a consonant by whether `pref` would act on it and the
halant. Each case is a small Devanagari font whose one `pref` lookup is a random
subtable of one of the six GSUB kinds, plain or behind an Extension, under the
old script tag or the new one. The golden file holds the font without its GSUB,
then each case's GSUB and the glyph ids HarfBuzz gives five strings, so that the
unit test replays them with no reference.

Usage: hb_would_golden.py [OUT]
"""

import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import oracle_env
import gsub_random_diff as G
from gsub_random_diff import u16, u32, base_font, lookup_table

OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    oracle_env.ROOT, 'tests', 'data', 'golden', 'would.txt')
W = os.path.join(oracle_env.ROOT, 'build', 'oracle', 'would-golden')
os.makedirs(W, exist_ok=True)
TEXTS = ['क्रक', 'क्क', 'र्क', 'क्र', 'क्खक']
SEEDS = {1: 4, 2: 4, 3: 4, 4: 10, 5: 30, 6: 40}


def gsub_of(kind, seed, extension, tag):
    gen = G.Gen(seed, G.GLYPHS)
    sub = gen.simple(kind) if kind < 5 else gen.context(kind, [], 3)
    if extension:
        lookup = lookup_table(7, 0, [u16(1, kind) + u32(8) + sub])
    else:
        lookup = lookup_table(kind, 0, [sub])
    features = u16(1) + b'pref' + u16(8) + u16(0, 1, 0)
    script = u16(4, 0) + u16(0, 0xffff, 1, 0)
    scripts = u16(1) + tag + u16(8) + script
    lookups = u16(1, 4) + lookup
    return (u32(0x10000) + u16(10, 10 + len(scripts), 10 + len(scripts) + len(features))
            + scripts + features + lookups)


def main():
    open(os.path.join(W, 't.txt'), 'w', encoding='utf-8').write(''.join(t + '\n' for t in TEXTS))
    cases = []
    run = []
    for kind, seeds in sorted(SEEDS.items()):
        for seed in range(seeds):
            extension = seed % 5 == 4
            tag = b'dev2' if seed % 2 else b'deva'
            gsub = gsub_of(kind, seed, extension, tag)
            font = os.path.join(W, 'k%d-%d.ttf' % (kind, seed))
            open(font, 'wb').write(base_font(nglyphs=30, cmap_map=G.DEVA, extra={'GSUB': gsub}))
            run.append('hb-shape --font-file=%s --output-format=json --no-glyph-names '
                       '--script=Deva --text-file=%s/t.txt > %s.hb' % (font, W, font))
            cases.append((kind, seed, font, gsub))
    open(os.path.join(W, 'w.sh'), 'w').write('set -e\n' + '\n'.join(run) + '\n')
    subprocess.run(oracle_env.command('harfbuzz', ['sh', os.path.join(W, 'w.sh')], scratch=W),
                   check=True)
    lines = ['# %s' % oracle_env.provenance(['harfbuzz']),
             '# base <font without GSUB>; case <kind> <seed> <GSUB> <glyphs of each string>',
             'base ' + base_font(nglyphs=30, cmap_map=G.DEVA).hex()]
    for kind, seed, font, gsub in cases:
        answers = [[g['g'] for g in json.loads(line)]
                   for line in open(font + '.hb').read().split('\n') if line.startswith('[')]
        assert len(answers) == len(TEXTS), font
        lines.append('case %d %d %s %s' % (
            kind, seed, gsub.hex(), ';'.join(','.join(map(str, a)) for a in answers)))
    open(OUT, 'w').write('\n'.join(lines) + '\n')
    print('hb_would_golden: %d cases written' % len(cases))


if __name__ == '__main__':
    main()
