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
"""Record HarfBuzz's answers for random GSUB, GPOS, morx and kerx fonts.

Runs the random differentials with a few seeds each and keeps, for every font
they build, the font, the options it was shaped with, its strings and what
HarfBuzz gave. tests/unit/test_shape_random.cpp replays them with no reference,
shaping each font and a subset of it. A differential that disagrees fails the run
and nothing is written, except the Indic one, whose disagreeing strings are left
out.

Usage: hb_random_golden.py [OUT]
"""

import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fallback_random_diff
import featvar_random_diff
import gpos_random_diff
import gsub_random_diff
import indic_random_diff
import kerx_random_diff
import mixed_random_diff
import morx_random_diff
import norm_random_diff
import oracle_env
import uvs_random_diff
import var_random_diff
import varvert_random_diff

OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    oracle_env.ROOT, 'tests', 'data', 'golden', 'shape-random.txt')
STRINGS = 6
KEYS = ('g', 'cl', 'ax', 'ay', 'dx', 'dy')

cases = []
run = subprocess.run


def record(argv, *args, **kwargs):
    answered = run(argv, *args, **kwargs)
    if argv and argv[0] == gsub_random_diff.DRIVER:
        font = argv[-1]
        options = {'--script': '-', '--language': '-', '--direction': '-', '--location': '-'}
        given = argv[1:-1]
        for i, a in enumerate(given):
            if a in options:
                options[a] = given[i + 1].replace(' ', '_')
            elif a in ('--rtl', '--ttb', '--btt'):
                options['--direction'] = a[2:]
            elif a == '--features':
                return answered  # not a case the test can replay
        with open(font[:-4] + '.txt', encoding='utf-8') as h:
            texts = h.read().split('\n')[:-1]
        with open(font + '.hb', encoding='utf-8') as h:
            lines = h.read().split('\n')[:-1]
        with open(font, 'rb') as h:
            data = h.read()
        strings = []
        ours = answered.stdout.split('\n')
        for text, line, mine in list(zip(texts, lines, ours))[:STRINGS]:
            glyphs = json.loads(line) if line.startswith('[') else []
            given = json.loads(mine) if mine.startswith('[') else []
            if [[g.get(k, 0) for k in KEYS] for g in glyphs] != [[g.get(k, 0) for k in KEYS] for g in given]:
                continue  # an open difference is not an answer to replay
            strings.append('%s=%s' % (
                ','.join('%X' % ord(c) for c in text),
                ';'.join(','.join(str(g.get(k, 0)) for k in KEYS) for g in glyphs)))
        cases.append((options['--script'], options['--language'], options['--direction'],
                      options['--location'], data.hex(), ' '.join(strings)))
    return answered


base_font = gsub_random_diff.base_font


def with_outlines(nglyphs=40, extra=None, cmap_map=None, adv=None):
    """The differential's font with an empty TrueType outline for each glyph, so it can be subset."""
    maxp = gsub_random_diff.u32(0x10000) + gsub_random_diff.u16(nglyphs) + bytes(26)
    tables = dict(extra or {})
    if 'glyf' not in tables:
        tables.update(maxp=maxp, glyf=b'', loca=bytes(2 * (nglyphs + 1)))
    return base_font(nglyphs=nglyphs, extra=tables, cmap_map=cmap_map, adv=adv)


def main():
    others = (fallback_random_diff, featvar_random_diff, indic_random_diff, mixed_random_diff,
              norm_random_diff, uvs_random_diff, var_random_diff, varvert_random_diff)
    for module in (gsub_random_diff, gpos_random_diff, morx_random_diff, kerx_random_diff) + others:
        module.base_font = with_outlines
    gsub = [['--seeds', '24'], ['--seeds', '24', '--gdef'], ['--seeds', '16', '--with-gpos', '--gdef'],
            ['--seeds', '8', '--languages'], ['--seeds', '8', '--scriptsets'],
            ['--seeds', '6', '--direction', 'rtl'], ['--seeds', '6', '--direction', 'ttb', '--with-vmtx']]
    gsub += [['--seeds', '4', '--script', s] for s in sorted(gsub_random_diff.OTHER)]
    runs = [(gsub_random_diff, a) for a in gsub]
    runs += [(gpos_random_diff, ['--seeds', '24']), (morx_random_diff, ['--seeds', '24']),
             (morx_random_diff, ['--mort', '--seeds', '8']), (kerx_random_diff, ['--seeds', '24'])]
    runs += [(indic_random_diff, ['--seeds', '96']), (indic_random_diff, ['--seeds', '32', '--old', '1']),
             (mixed_random_diff, ['--seeds', '48']), (var_random_diff, ['--seeds', '16']),
             (featvar_random_diff, ['--seeds', '12']), (uvs_random_diff, ['--seeds', '12']),
             (varvert_random_diff, ['--seeds', '12'])]
    runs += [(norm_random_diff, ['--seeds', '4', '--script', s]) for s in sorted(norm_random_diff.SETS)]
    runs += [(fallback_random_diff, ['--seeds', '4', '--set', s]) for s in sorted(fallback_random_diff.SETS)]
    runs += [(fallback_random_diff, ['--seeds', '4', '--set', s, '--direction', 'ttb']) for s in ('latn', 'deva')]
    runs += [(fallback_random_diff, ['--seeds', '4', '--set', s, '--variable']) for s in ('latn', 'deva')]
    subprocess.run = record
    for module, argv in runs:
        gsub_random_diff.GDEF_ON = False
        before = len(cases)
        name = module.__name__
        status = module.main(argv)
        # The unrestricted Indic differential has open reordering differences; the strings
        # that agree are recorded, and every other differential has to agree in full.
        if status and module is not indic_random_diff:
            print('%s %s differs; nothing written' % (name, ' '.join(argv)))
            return 1
        assert len(cases) > before, '%s %s recorded nothing' % (name, argv)
    subprocess.run = run
    with open(OUT, 'w') as out:
        out.write('# %s\n' % oracle_env.provenance(['harfbuzz']))
        out.write('# case <script> <language> <direction> <location> <font> <codepoints>=<g,cl,ax,ay,dx,dy;...> ...\n')
        for case in cases:
            out.write('case %s\n' % ' '.join(case))
    print('hb_random_golden: %d fonts written' % len(cases))
    return 0


if __name__ == '__main__':
    sys.exit(main())
