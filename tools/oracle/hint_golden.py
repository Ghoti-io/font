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
"""Record FreeType's hinted outlines for the hint batteries, for the unit tests.

Runs tools/oracle/hint_batteries.py and keeps what FreeType answered for every
font it built: the fonts go under tests/data/golden/hint/ and their outlines into
tests/data/golden/hint-batteries.txt, so that test_hint_golden.cpp replays them
with no reference. A battery that disagrees fails the run and nothing is written.

Usage: hint_golden.py [OUT-DIRECTORY]   (default: tests/data/golden)
"""

import os
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hint_batteries
import hint_diff
import oracle_env

GOLDEN = os.path.join(oracle_env.ROOT, 'tests', 'data', 'golden')


def main():
    golden = sys.argv[1] if len(sys.argv) > 1 else GOLDEN
    answers = []
    theirs = hint_diff.theirs

    def record(path, version, ppem, stride, coords='-', target='normal'):
        parsed, error = theirs(path, version, ppem, stride, coords, target)
        if parsed is None or stride != 1:
            raise RuntimeError('no answer to record for %s: %s' % (path, error))
        answers.append((path, version, ppem, coords, parsed))
        return parsed, error

    hint_diff.theirs = record
    if hint_batteries.main(['hint_batteries']):
        return 1
    fonts = os.path.join(golden, 'hint')
    shutil.rmtree(fonts, ignore_errors=True)
    os.makedirs(fonts)
    lines = ['# %s' % oracle_env.provenance(['freetype']),
             '# run <font> <interpreter> <ppem> <coords>; g <glyph> <advance> <ends> <x,y,on ...> (u: not hinted)']
    for path, version, ppem, coords, parsed in answers:
        name = os.path.basename(path)
        shutil.copyfile(path, os.path.join(fonts, name))
        lines.append('run %s %d %d %s' % (name, version, ppem, coords))
        for glyph, answer in sorted(parsed.items()):
            if isinstance(answer, str):
                lines.append('g %d u' % glyph)
                continue
            points = ' '.join('%d,%d,%d' % p for p in answer[1])
            lines.append(('g %d %d %s %s' % (glyph, answer[0],
                          ','.join(map(str, answer[2])) or '-', points)).rstrip())
    with open(os.path.join(golden, 'hint-batteries.txt'), 'w') as out:
        out.write('\n'.join(lines) + '\n')
    print('hint_golden: %d runs written' % len(answers))
    return 0


if __name__ == '__main__':
    sys.exit(main())
