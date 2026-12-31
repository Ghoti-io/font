/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Font.
 *
 * Ghoti.io Font is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Font is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * Fuzz the reader of Adobe font metrics files. What it checks beside not crashing: every glyph and every pair the
 * reader lists is found again by its own name, so the lists and the lookups are one table.
 */

#include <cstdint>

#include <ghoti.io/font/afm.h>
#include <ghoti.io/font/font.h>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size) {
  GFNT_Limits limits;
  gfnt_limits_default(&limits);
  limits.max_blob_bytes = 1u << 20;
  GFNT_Afm * afm = nullptr;
  if (gfnt_afm_parse(data, size, &limits, nullptr, &afm, nullptr) != GFNT_OK) {
    return 0;
  }
  gfnt_afm_info(afm);
  const size_t glyphs = gfnt_afm_glyph_count(afm);
  const size_t pairs = gfnt_afm_kern_count(afm);
  GFNT_AfmGlyph glyph;
  GFNT_AfmGlyph again;
  for (size_t i = 0; i < glyphs && i < 256; i++) {
    if (gfnt_afm_glyph_at(afm, i, &glyph) != GFNT_OK ||
        (glyph.name && !gfnt_afm_glyph_for_name(afm, glyph.name, &again))) {
      __builtin_trap();
    }
  }
  for (int32_t code = -1; code < 257; code++) {
    gfnt_afm_glyph_for_code(afm, code, &again);
  }
  for (size_t i = 0; i < pairs && i < 256; i++) {
    const char * first = nullptr;
    const char * second = nullptr;
    int32_t kern = 0;
    if (gfnt_afm_kern_at(afm, i, &first, &second, &kern) != GFNT_OK || !gfnt_afm_kern(afm, first, second, &kern)) {
      __builtin_trap();
    }
  }
  gfnt_afm_free(afm);
  return 0;
}
