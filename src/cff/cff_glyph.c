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
 * One CFF glyph: which program draws it, which subroutines it may call, and
 * which Private DICT's widths apply to it.
 *
 * documentation/design.md section 7.4. Everything interesting here is a
 * *binding*: the interpreter knows nothing about CFF, so this file is what turns
 * "subroutine 42" into bytes and "Standard Encoding code 65" into a glyph.
 */

#include <ghoti.io/font/macros.h>
#include <ghoti.io/font/metrics.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "../charstring/charstring.h"
#include "../core/fixed.h"
#include "../core/matrix.h"
#include "../outline/outline.h"
#include "../reader/reader.h"
#include "../sfnt/sfnt.h"
#include "../var/ivs.h"
#include "cff_glyph.h"
#include "cff_strings.h"

/** What one INDEX's element accessor needs: the table, and which INDEX. */
typedef struct GFNT_CffSubrs {
  GFNT_Reader table;      ///< A reader over the whole `CFF ` table.
  GFNT_CffIndex index;    ///< The INDEX the subroutines are in.
} GFNT_CffSubrs;

/** What the `seac` resolver needs, which is the whole font. */
typedef struct GFNT_CffSeac {
  const GFNT_Face * face; ///< The face.
  const GFNT_Cff * cff;   ///< Its parsed CFF.
  GFNT_Reader table;      ///< A reader over the `CFF ` table.
} GFNT_CffSeac;

/** Borrow one INDEX element's bytes, for ::GFNT_CharstringSubrs::at. */
static GFNT_Result gfnt_cff_element_bytes(const GFNT_Reader * table,
    const GFNT_CffIndex * index, uint32_t element, const uint8_t ** out_bytes,
    size_t * out_length) {
  GFNT_Reader reader;
  size_t length;
  GFNT_Result result = gfnt_cff_index_at(table, index, element, &reader, NULL);

  if (result != GFNT_OK) {
    return result;
  }
  length = gfnt_reader_remaining(&reader);
  *out_length = length;
  *out_bytes = NULL;
  if (length == 0) {
    // A zero-length charstring draws nothing, which `space` in a subsetted font
    // legitimately is. gfnt_read_bytes writes NULL for a zero-length request,
    // and the interpreter accepts that pair.
    return GFNT_OK;
  }
  return gfnt_read_bytes(&reader, length, out_bytes);
}

static GFNT_Result gfnt_cff_subr_at(void * user, uint32_t index,
    const uint8_t ** out_bytes, size_t * out_length) {
  GFNT_CffSubrs * subrs = (GFNT_CffSubrs *)user;

  return gfnt_cff_element_bytes(&subrs->table, &subrs->index, index, out_bytes,
      out_length);
}

/**
 * The charstring of the glyph a Standard Encoding code names.
 *
 * Two lookups, and the first is the one that is easy to get wrong: the code is
 * **not** an index into the font's own encoding. It names a glyph *name* through
 * the Standard Encoding, and that name is what the charset is searched for. A
 * re-encoded font - which is most of the interesting ones - maps the same code
 * to something else entirely.
 */
static GFNT_Result gfnt_cff_standard_code(void * user, uint8_t code,
    const uint8_t ** out_bytes, size_t * out_length) {
  GFNT_CffSeac * seac = (GFNT_CffSeac *)user;
  uint32_t glyph = 0;
  uint32_t sid = gfnt_cff_standard_encoding[code];
  GFNT_Result result;

  if (sid == 0) {
    return GFNT_ERR_CORRUPT;
  }
  result = gfnt_cff_glyph_for_sid(seac->face, seac->cff, sid, &glyph, NULL);
  if (result != GFNT_OK) {
    return result;
  }
  return gfnt_cff_element_bytes(&seac->table, &seac->cff->charstrings, glyph,
      out_bytes, out_length);
}

/** Whether this CFF's `FontMatrix` and an em stated elsewhere agree. */
static bool gfnt_cff_matrix_agrees(const GFNT_Cff * cff, size_t upem) {
  return gfnt_matrix_agrees_with_em(cff->font_matrix, cff->font_matrix_stated,
      upem);
}

bool gfnt_cff_units_per_em(const GFNT_Cff * cff, size_t * out_upem) {
  if (!cff) {
    return false;
  }
  // The rule itself is in core/matrix.c, because a Type 1 font program states
  // the same matrix and means the same thing by it.
  return gfnt_matrix_units_per_em(cff->font_matrix, cff->font_matrix_stated,
      out_upem);
}

/** Set up everything one glyph's run needs. */
static GFNT_Result gfnt_cff_context(const GFNT_Face * face, uint32_t glyph,
    const GFNT_Cff ** out_cff, GFNT_CffSubrs * local, GFNT_CffSubrs * global,
    GFNT_CffSeac * seac, GFNT_CharstringContext * context,
    GFNT_CharstringType * out_type, GFNT_Error * error) {
  const GFNT_Cff * cff = NULL;
  const GFNT_Head * head = NULL;
  GFNT_CffPrivate priv;
  size_t glyphs = 0;
  GFNT_Result result;

  result = gfnt_face_cff(face, &cff, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_face_num_glyphs(face, &glyphs, error);
  if (result != GFNT_OK) {
    return result;
  }
  if (glyph >= glyphs) {
    return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_CFF, 0, glyph,
        "this glyph index is past the face's glyph count");
  }
  result = gfnt_face_head(face, &head, error);
  if (result == GFNT_ERR_UNSUPPORTED) {
    size_t upem = 0;

    // No `head` to disagree with: the FontMatrix is the only statement of the em
    // this font makes, and it is refused for the same reason a disagreeing one
    // is - a matrix that does not reduce to an em would have to be applied, and
    // applying it would put these coordinates in a space no reference pen
    // reports.
    if (!gfnt_cff_units_per_em(cff, &upem)) {
      return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_CFF, 0, glyph,
          "a CFF FontMatrix that does not reduce to an em, in a container with "
          "no head to state one, so this font's charstring coordinates are in a "
          "space this library would have to transform them out of rather than "
          "report");
    }
    gfnt_error_clear(error);
  }
  else if (result != GFNT_OK) {
    return result;
  }
  else if (!gfnt_cff_matrix_agrees(cff, head->units_per_em)) {
    return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_CFF, 0, glyph,
        "a CFF FontMatrix that is not head.unitsPerEm's own scale, so this "
        "font's charstring coordinates are in a space this library would have "
        "to transform them out of rather than report");
  }
  result = gfnt_cff_private_for_glyph(face, cff, glyph, &priv, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_face_table_reader(face, GFNT_TAG_CFF, &local->table, error);
  if (result != GFNT_OK) {
    return result;
  }
  global->table = local->table;
  seac->table = local->table;
  local->index = priv.subrs;
  global->index = cff->gsubrs;
  seac->face = face;
  seac->cff = cff;

  memset(context, 0, sizeof *context);
  context->local.at = gfnt_cff_subr_at;
  context->local.user = local;
  context->local.count = priv.subrs.count;
  context->global.at = gfnt_cff_subr_at;
  context->global.user = global;
  context->global.count = cff->gsubrs.count;
  context->standard_code = gfnt_cff_standard_code;
  context->standard_user = seac;
  context->nominal_width = priv.nominal_width;
  context->default_width = priv.default_width;
  context->limits = &face->limits;

  // CharstringType 1 means Type 1 programs inside a CFF container - rare, and
  // the format allows it, so the language comes from the DICT rather than from
  // the table's name.
  *out_type = cff->charstring_type == 1
      ? GFNT_CHARSTRING_TYPE1 : GFNT_CHARSTRING_TYPE2;
  *out_cff = cff;
  return GFNT_OK;
}

GFNT_Result gfnt_cff_load_upright(const GFNT_Face * face, uint32_t glyph,
    GFNT_Outline * outline, GFNT_CharstringMetrics * out_metrics,
    GFNT_Error * error) {
  const GFNT_Cff * cff = NULL;
  GFNT_CffSubrs local;
  GFNT_CffSubrs global;
  GFNT_CffSeac seac;
  GFNT_CharstringContext context;
  GFNT_CharstringType type = GFNT_CHARSTRING_TYPE2;
  const uint8_t * bytes = NULL;
  size_t length = 0;
  GFNT_Result result;

  if (!face || !outline) {
    return GFNT_ERR_INVALID;
  }
  result = gfnt_cff_context(face, glyph, &cff, &local, &global, &seac, &context,
      &type, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_cff_element_bytes(&local.table, &cff->charstrings, glyph,
      &bytes, &length);
  if (result != GFNT_OK) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF, 0, glyph,
        "a CharStrings entry whose bytes are not in the table");
  }
  return gfnt_charstring_run(type, bytes, length, &context, outline,
      out_metrics, error);
}

GFNT_Result gfnt_cff_load(const GFNT_Face * face, uint32_t glyph,
    GFNT_Outline * outline, GFNT_CharstringMetrics * out_metrics,
    GFNT_Error * error) {
  const GFNT_Cff * cff = NULL;
  GFNT_CharstringMetrics metrics;
  GFNT_F16Dot16 xx;
  GFNT_F16Dot16 xy;
  GFNT_Result result;

  if (!face || !outline) {
    return GFNT_ERR_INVALID;
  }
  const size_t first_point = gfnt_outline_point_count(outline);

  result = gfnt_cff_load_upright(face, glyph, outline, &metrics, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_face_cff(face, &cff, error);
  if (result != GFNT_OK) {
    return result;
  }
  gfnt_matrix_slant(cff->font_matrix_fine, cff->font_matrix_stated, &xx, &xy);
  gfnt_charstring_slant(outline, first_point, xx, xy, &metrics);
  if (out_metrics) {
    *out_metrics = metrics;
  }
  return GFNT_OK;
}

GFNT_Result gfnt_cff_load_hinted(const GFNT_Face * face, uint32_t glyph, GFNT_Outline * outline,
    GFNT_CharstringMetrics * out_metrics, GFNT_CharstringHints * out_hints,
    GFNT_CharstringHintParams * out_params, GFNT_Error * error) {
  const GFNT_Cff * cff = NULL;
  GFNT_CffSubrs local;
  GFNT_CffSubrs global;
  GFNT_CffSeac seac;
  GFNT_CharstringContext context;
  GFNT_CharstringType type = GFNT_CHARSTRING_TYPE2;
  const uint8_t * bytes = NULL;
  size_t length = 0;
  GFNT_Result result;

  if (!face || !outline || !out_hints) {
    return GFNT_ERR_INVALID;
  }
  result = gfnt_cff_context(face, glyph, &cff, &local, &global, &seac, &context, &type, error);
  if (result != GFNT_OK) {
    return result;
  }
  if (out_params) {
    GFNT_CffPrivate priv;

    result = gfnt_cff_private_for_glyph(face, cff, glyph, &priv, error);
    if (result != GFNT_OK) {
      return result;
    }
    *out_params = priv.hint;
  }
  result = gfnt_cff_element_bytes(&local.table, &cff->charstrings, glyph, &bytes, &length);
  if (result != GFNT_OK) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF, 0, glyph,
        "a CharStrings entry whose bytes are not in the table");
  }
  context.hints = out_hints;
  return gfnt_charstring_run(type, bytes, length, &context, outline, out_metrics, error);
}

GFNT_Result gfnt_cff_is_composite(const GFNT_Face * face, uint32_t glyph,
    bool * out_composite, GFNT_Error * error) {
  GFNT_Outline * outline = NULL;
  GFNT_CharstringMetrics metrics;
  GFNT_Result result;

  if (!face || !out_composite) {
    return GFNT_ERR_INVALID;
  }
  result = gfnt_outline_create(face->allocator, &outline, error);
  if (result != GFNT_OK) {
    return result;
  }
  gfnt_outline_set_limits(outline, &face->limits);
  memset(&metrics, 0, sizeof metrics);
  result = gfnt_cff_load(face, glyph, outline, &metrics, error);
  gfnt_outline_destroy(outline);
  if (result != GFNT_OK) {
    return result;
  }
  *out_composite = metrics.seac;
  return GFNT_OK;
}

GFNT_Result gfnt_cff_glyph_charstring(const GFNT_Face * face, uint32_t glyph,
    GFNT_CharstringType * out_type, const uint8_t ** out_bytes,
    size_t * out_length, GFNT_Error * error) {
  const GFNT_Cff * cff = NULL;
  GFNT_Reader table;
  size_t glyphs = 0;
  GFNT_Result result;

  result = gfnt_face_cff(face, &cff, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_face_num_glyphs(face, &glyphs, error);
  if (result != GFNT_OK) {
    return result;
  }
  if (glyph >= glyphs) {
    return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_CFF, 0, glyph,
        "this glyph index is past the face's glyph count");
  }
  result = gfnt_face_table_reader(face, GFNT_TAG_CFF, &table, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_cff_element_bytes(&table, &cff->charstrings, glyph, out_bytes,
      out_length);
  if (result != GFNT_OK) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF, 0, glyph,
        "a CharStrings entry whose bytes are not in the table");
  }
  if (out_type) {
    *out_type = cff->charstring_type == 1
        ? GFNT_CHARSTRING_TYPE1 : GFNT_CHARSTRING_TYPE2;
  }
  return GFNT_OK;
}


GFNT_Result gfnt_cff_glyph_metrics(const GFNT_Face * face, uint32_t glyph,
    GFNT_CharstringMetrics * out_metrics, GFNT_Error * error) {
  GFNT_Outline * outline = NULL;
  GFNT_Result result;

  result = gfnt_outline_create(face->allocator, &outline, error);
  if (result != GFNT_OK) {
    return result;
  }
  gfnt_outline_set_limits(outline, &face->limits);
  result = gfnt_cff_load(face, glyph, outline, out_metrics, error);
  gfnt_outline_destroy(outline);
  return result;
}

/** Where a CFF2 charstring's `blend` finds the scalars of the regions it uses. */
typedef struct GFNT_Cff2Scalars {
  const GFNT_Face * face;
  GFNT_Reader store;                  ///< The variation store; length 0 for none.
  const GFNT_F2Dot14 * coordinates;   ///< The location, or NULL for the default.
  size_t coordinate_count;
} GFNT_Cff2Scalars;

static GFNT_Result gfnt_cff2_scalars_at(void * user, uint32_t vsindex,
    int64_t * out_scalars, size_t capacity, size_t * out_count) {
  GFNT_Cff2Scalars * scalars = (GFNT_Cff2Scalars *)user;

  return gfnt_ivs_region_scalars(scalars->face, &scalars->store,
      GFNT_TAG_CFF2, scalars->coordinates, scalars->coordinate_count, vsindex,
      out_scalars, capacity, out_count, NULL);
}

/** Set up everything one CFF2 glyph's run needs. */
static GFNT_Result gfnt_cff2_context(const GFNT_Face * face, uint32_t glyph,
    const GFNT_Variation * variation, const GFNT_Cff2 ** out_cff2,
    GFNT_CffSubrs * local, GFNT_CffSubrs * global, GFNT_Cff2Scalars * scalars,
    GFNT_CharstringBlend * blend, GFNT_CharstringContext * context,
    GFNT_CharstringHintParams * out_params, GFNT_Error * error) {
  const GFNT_Cff2 * cff2 = NULL;
  const GFNT_Head * head = NULL;
  GFNT_Cff2Font font;
  size_t glyphs = 0;
  GFNT_Result result;

  result = gfnt_face_cff2(face, &cff2, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_face_num_glyphs(face, &glyphs, error);
  if (result != GFNT_OK) {
    return result;
  }
  if (glyph >= glyphs) {
    return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_CFF2, 0, glyph,
        "this glyph index is past the face's glyph count");
  }
  result = gfnt_face_head(face, &head, error);
  if (result != GFNT_OK) {
    return result;
  }
  if (!gfnt_matrix_agrees_with_em(cff2->font_matrix, cff2->font_matrix_stated,
          head->units_per_em)
      || (cff2->font_matrix_stated
          && (cff2->font_matrix[0] != cff2->font_matrix[3]
              || cff2->font_matrix[2] != 0))) {
    return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_CFF2, 0, glyph,
        "a CFF2 FontMatrix that is not head.unitsPerEm's own scale, so this "
        "font's charstring coordinates are in a space this library would have "
        "to transform them out of rather than report");
  }
  result = gfnt_face_table_reader(face, GFNT_TAG_CFF2, &local->table, error);
  if (result != GFNT_OK) {
    return result;
  }
  global->table = local->table;

  memset(scalars, 0, sizeof *scalars);
  scalars->face = face;
  scalars->coordinates = variation ? variation->coords : NULL;
  scalars->coordinate_count = variation ? variation->count : 0;
  memset(blend, 0, sizeof *blend);
  memset(context, 0, sizeof *context);
  if (cff2->vstore != 0) {
    result = gfnt_reader_sub(&local->table, cff2->vstore, cff2->vstore_length,
        &scalars->store);
    if (result != GFNT_OK) {
      return result;
    }
    blend->scalars = gfnt_cff2_scalars_at;
    blend->user = scalars;
  }
  // The Private DICT's own blends (its blue values at the location) need the scalars too,
  // so they are set up before it is read.
  result = gfnt_cff2_font_for_glyph(face, cff2, glyph, &font,
      blend->scalars ? blend : NULL, out_params, error);
  if (result != GFNT_OK) {
    return result;
  }
  local->index = font.subrs;
  global->index = cff2->gsubrs;
  if (cff2->vstore != 0) {
    blend->default_vsindex = font.vsindex;
    context->blend = blend;
  }
  context->local.at = gfnt_cff_subr_at;
  context->local.user = local;
  context->local.count = font.subrs.count;
  context->global.at = gfnt_cff_subr_at;
  context->global.user = global;
  context->global.count = cff2->gsubrs.count;
  context->limits = &face->limits;
  *out_cff2 = cff2;
  return GFNT_OK;
}

GFNT_Result gfnt_cff2_load(const GFNT_Face * face, uint32_t glyph,
    const GFNT_Variation * variation, GFNT_Outline * outline,
    GFNT_CharstringMetrics * out_metrics, GFNT_Error * error) {
  const GFNT_Cff2 * cff2 = NULL;
  GFNT_CffSubrs local;
  GFNT_CffSubrs global;
  GFNT_Cff2Scalars scalars;
  GFNT_CharstringBlend blend;
  GFNT_CharstringContext context;
  const uint8_t * bytes = NULL;
  size_t length = 0;
  GFNT_Result result;

  if (!face || !outline) {
    return GFNT_ERR_INVALID;
  }
  result = gfnt_cff2_context(face, glyph, variation, &cff2, &local, &global,
      &scalars, &blend, &context, NULL, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_cff_element_bytes(&local.table, &cff2->charstrings, glyph,
      &bytes, &length);
  if (result != GFNT_OK) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF2, 0, glyph,
        "a CharStrings entry whose bytes are not in the table");
  }
  return gfnt_charstring_run(GFNT_CHARSTRING_CFF2, bytes, length, &context,
      outline, out_metrics, error);
}

GFNT_Result gfnt_cff2_load_hinted(const GFNT_Face * face, uint32_t glyph,
    const GFNT_Variation * variation, GFNT_Outline * outline,
    GFNT_CharstringMetrics * out_metrics, GFNT_CharstringHints * out_hints,
    GFNT_CharstringHintParams * out_params, GFNT_Error * error) {
  const GFNT_Cff2 * cff2 = NULL;
  GFNT_CffSubrs local;
  GFNT_CffSubrs global;
  GFNT_Cff2Scalars scalars;
  GFNT_CharstringBlend blend;
  GFNT_CharstringContext context;
  const uint8_t * bytes = NULL;
  size_t length = 0;
  GFNT_Result result;

  if (!face || !outline || !out_hints) {
    return GFNT_ERR_INVALID;
  }
  result = gfnt_cff2_context(face, glyph, variation, &cff2, &local, &global,
      &scalars, &blend, &context, out_params, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_cff_element_bytes(&local.table, &cff2->charstrings, glyph,
      &bytes, &length);
  if (result != GFNT_OK) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF2, 0, glyph,
        "a CharStrings entry whose bytes are not in the table");
  }
  context.hints = out_hints;
  return gfnt_charstring_run(GFNT_CHARSTRING_CFF2, bytes, length, &context,
      outline, out_metrics, error);
}

GFNT_Result gfnt_cff2_glyph_charstring(const GFNT_Face * face, uint32_t glyph,
    GFNT_CharstringType * out_type, const uint8_t ** out_bytes,
    size_t * out_length, GFNT_Error * error) {
  const GFNT_Cff2 * cff2 = NULL;
  GFNT_Reader table;
  size_t glyphs = 0;
  GFNT_Result result;

  result = gfnt_face_cff2(face, &cff2, error);
  if (result == GFNT_OK) {
    result = gfnt_face_num_glyphs(face, &glyphs, error);
  }
  if (result != GFNT_OK) {
    return result;
  }
  if (glyph >= glyphs) {
    return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_CFF2, 0, glyph,
        "this glyph index is past the face's glyph count");
  }
  result = gfnt_face_table_reader(face, GFNT_TAG_CFF2, &table, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_cff_element_bytes(&table, &cff2->charstrings, glyph, out_bytes,
      out_length);
  if (result != GFNT_OK) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF2, 0, glyph,
        "a CharStrings entry whose bytes are not in the table");
  }
  if (out_type) {
    *out_type = GFNT_CHARSTRING_CFF2;
  }
  return GFNT_OK;
}

GFNT_Result gfnt_cff2_glyph_metrics(const GFNT_Face * face, uint32_t glyph,
    GFNT_CharstringMetrics * out_metrics, GFNT_Error * error) {
  GFNT_Outline * outline = NULL;
  GFNT_Result result;

  result = gfnt_outline_create(face->allocator, &outline, error);
  if (result != GFNT_OK) {
    return result;
  }
  gfnt_outline_set_limits(outline, &face->limits);
  result = gfnt_cff2_load(face, glyph, NULL, outline, out_metrics, error);
  gfnt_outline_destroy(outline);
  return result;
}
