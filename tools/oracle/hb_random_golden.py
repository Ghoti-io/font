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
and nothing is written.

Usage: hb_random_golden.py [OUT]
"""

import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gpos_random_diff
import gsub_random_diff
import kerx_random_diff
import morx_random_diff
import oracle_env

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
        options = {'script': '-', 'language': '-', 'direction': '-'}
        for i, a in enumerate(argv):
            if a in ('--script', '--language'):
                options[a[2:]] = argv[i + 1].replace(' ', '_')
            elif a in ('--rtl', '--ttb', '--btt'):
                options['direction'] = a[2:]
        with open(font[:-4] + '.txt', encoding='utf-8') as h:
            texts = h.read().split('\n')[:-1]
        with open(font + '.hb', encoding='utf-8') as h:
            lines = h.read().split('\n')[:-1]
        with open(font, 'rb') as h:
            data = h.read()
        strings = []
        for text, line in list(zip(texts, lines))[:STRINGS]:
            glyphs = json.loads(line) if line.startswith('[') else []
            strings.append('%s=%s' % (
                ','.join('%X' % ord(c) for c in text),
                ';'.join(','.join(str(g.get(k, 0)) for k in KEYS) for g in glyphs)))
        cases.append((options['script'], options['language'], options['direction'],
                      data.hex(), ' '.join(strings)))
    return answered


base_font = gsub_random_diff.base_font


def with_outlines(nglyphs=40, extra=None, cmap_map=None, adv=None):
    """The differential's font with an empty TrueType outline for each glyph, so it can be subset."""
    maxp = gsub_random_diff.u32(0x10000) + gsub_random_diff.u16(nglyphs) + bytes(26)
    tables = dict(extra or {}, maxp=maxp, glyf=b'', loca=bytes(2 * (nglyphs + 1)))
    return base_font(nglyphs=nglyphs, extra=tables, cmap_map=cmap_map, adv=adv)


def main():
    for module in (gsub_random_diff, gpos_random_diff, morx_random_diff, kerx_random_diff):
        module.base_font = with_outlines
    gsub = [['--seeds', '24'], ['--seeds', '24', '--gdef'], ['--seeds', '16', '--with-gpos', '--gdef'],
            ['--seeds', '8', '--languages'], ['--seeds', '8', '--scriptsets'],
            ['--seeds', '6', '--direction', 'rtl'], ['--seeds', '6', '--direction', 'ttb', '--with-vmtx']]
    gsub += [['--seeds', '4', '--script', s] for s in sorted(gsub_random_diff.OTHER)]
    runs = [(gsub_random_diff, a) for a in gsub]
    runs += [(gpos_random_diff, ['--seeds', '24']), (morx_random_diff, ['--seeds', '24']),
             (morx_random_diff, ['--mort', '--seeds', '8']), (kerx_random_diff, ['--seeds', '24'])]
    subprocess.run = record
    for module, argv in runs:
        gsub_random_diff.GDEF_ON = False
        before = len(cases)
        name = module.__name__
        status = module.main(argv)
        if status:
            print('%s %s differs; nothing written' % (name, ' '.join(argv)))
            return 1
        assert len(cases) > before, '%s %s recorded nothing' % (name, argv)
    subprocess.run = run
    with open(OUT, 'w') as out:
        out.write('# %s\n' % oracle_env.provenance(['harfbuzz']))
        out.write('# case <script> <language> <direction> <font> <codepoints>=<g,cl,ax,ay,dx,dy;...> ...\n')
        for case in cases:
            out.write('case %s\n' % ' '.join(case))
    print('hb_random_golden: %d fonts written' % len(cases))
    return 0


if __name__ == '__main__':
    sys.exit(main())
