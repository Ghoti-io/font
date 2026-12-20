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
"""Record the CFF, Type 1 and automatic hinting outlines FreeType also gives.

Hints the project's CFF, CFF2 and Type 1 fonts with their own hints and, for a
few of them and the Latin box fonts, with the automatic hinter, at several sizes,
and keeps every glyph whose advance and points are FreeType's to the 1/64 pixel.
The gates that state how many are (hint_cff_diff.py, autohint_edges_diff.py)
stay the measure; this is what test_hint_golden.cpp replays.

Usage: hint_cff_golden.py [OUT]
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hint_cff_diff
import hint_diff
import oracle_env

OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    oracle_env.ROOT, 'tests', 'data', 'golden', 'hint-cff.txt')
FONTS = os.path.join(oracle_env.ROOT, 'tests', 'data', 'fonts')
PPEMS = (7, 9, 12, 17, 24, 48, 200)
OWN = ('cff.otf', 'cff-arith.otf', 'cff-cid.otf', 'cff-cid3.otf', 'cff-curves.otf', 'cff-hints.otf',
       'cff-names.otf', 'cff-seac.otf', 'cff-seac-hints.otf', 'cff-stems.otf', 'cff-subrs.otf',
       'cff2-fds.otf', 'variable-cff2.otf', 'variable-cff2-hvar.otf', 'variable-cff2-implicit.otf',
       'type1.pfb', 'type1-big.pfb', 'type1-seac-hints.pfb')
AUTO = ('latin-boxes.ttf', 'latin-boxes-tall.ttf', 'cff-stems.otf', 'cff-hints.otf', 'type1.pfb')


def main():
    lines = ['# %s' % oracle_env.provenance(['freetype']),
             '# run <font> <mode> <ppem>; g <glyph> <advance> <ends> <x,y,on ...>']
    total = 0
    for mode, names, sizes in (('font', OWN, PPEMS), ('auto', AUTO, PPEMS), ('autoxy', AUTO, (9, 16, 40))):
        for name in names:
            path = os.path.join(FONTS, name)
            stride = 7 if name == 'type1-big.pfb' else 1
            for ppem in sizes:
                auto = False if mode == 'font' else mode if mode == 'autoxy' else True
                mine = hint_cff_diff.ours(path, ppem, stride, '-', auto)
                theirs, _ = hint_diff.theirs(path, 35, ppem, stride, '-',
                                             'auto' if mode == 'autoxy' else 'autolight' if auto else 'normal')
                if mine is None or theirs is None:
                    continue
                kept = []
                for glyph, answer in sorted(mine.items()):
                    other = theirs.get(glyph)
                    if isinstance(answer, str) or other is None or isinstance(other, str):
                        continue
                    if answer[0] != other[0] or answer[1] != other[1] or answer[2] != other[2]:
                        continue
                    points = ' '.join('%d,%d,%d' % p for p in answer[1])
                    kept.append(('g %d %d %s %s' % (glyph, answer[0],
                                 ','.join(map(str, answer[2])) or '-', points)).rstrip())
                if kept:
                    lines.append('run %s %s %d' % (name, mode, ppem))
                    lines += kept
                    total += len(kept)
    with open(OUT, 'w') as out:
        out.write('\n'.join(lines) + '\n')
    print('hint_cff_golden: %d glyphs written' % total)
    return 0


if __name__ == '__main__':
    sys.exit(main())
