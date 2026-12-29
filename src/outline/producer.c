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
 * Which producer answers for a glyph: `glyf`, or a charstring.
 *
 * documentation/design.md sections 7.3 and 7.4. This file exists because
 * ::gfnt_face_glyph_outline() is one question with two implementations, and
 * putting the choice in either implementation would make that one include the
 * other. Until phase 2 the choice was inside `glyf.c`, where the `CFF ` arm was
 * a sentence saying the charstrings arrive later.
 *
 * Which format a face carries is ::gfnt_sfnt_producer(), in `sfnt.c`, because
 * ::gfnt_face_has_outlines() is tier 0 and has to answer the same question
 * without including `outline.h` - and two answers to it would be two answers.
 */

#include <ghoti.io/font/macros.h>
#include <ghoti.io/font/outline.h>
#include <stdbool.h>
#include "../cff/cff_glyph.h"
#include "../glyf/glyf.h"
#include <string.h>
#include "../sfnt/sfnt.h"
#include "../type1/type1.h"
#include "../var/gvar.h"
#include "../var/var.h"
#include "outline.h"

/** The tag of the table holding TrueType glyph descriptions. */
#define GFNT_TAG_GLYF GFNT_TAG('g', 'l', 'y', 'f')
/** The tag of the table holding their offsets. */
#define GFNT_TAG_LOCA GFNT_TAG('l', 'o', 'c', 'a')

/** The refusal a face with no outlines this library reads gets, by name. */
static GFNT_Result gfnt_producer_refuse(const GFNT_Face * face, uint32_t glyph,
    GFNT_Error * error) {
  {
    const GFNT_SfntTable * glyf = gfnt_sfnt_find(face, GFNT_TAG_GLYF);
    const GFNT_SfntTable * loca = gfnt_sfnt_find(face, GFNT_TAG_LOCA);

    // Before the "one and not the other" sentence, because for the bitmap-only
    // `.otb` both are there and that sentence would be false. The right one is
    // narrower and it is the fact: the table exists and is empty, so there are no
    // outline bytes to index.
    if (glyf && loca && loca->length < 4) {
      return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_LOCA, 0, glyph,
          "this face's loca table is too short to name even one glyph's extent, "
          "so no glyf entry can be indexed - which is how a bitmap-only sfnt is "
          "written");
    }
    if (glyf || loca) {
      return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_GLYF, 0, glyph,
          "this face has one of glyf and loca and not the other, so neither "
          "indexes a glyph");
    }
  }
  return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, 0, 0, glyph,
      "this face has no outlines at all");
}

/**
 * Whether a variation can be honoured for this face, and the one to pass down.
 *
 * Decided **once, here**, so that `glyf.c` can read `gvar` without asking whether
 * it should and a CFF face is not asked at all. Three answers, and the third is
 * the one that matters:
 *
 *   * No variation, or one with no coordinates: the default instance, and nothing
 *     is consulted.
 *   * A variation that moves nothing - every coordinate zero - is **also** the
 *     default instance and is answered as one, whether or not the face could have
 *     honoured a real one. A caller that asks for the default by name has asked
 *     for something this library can give.
 *   * `CFF2` moves through its own `blend` operators, so a location is passed
 *     down and the charstrings read the variation store themselves.
 *   * `glyf` moves by `gvar`. A face with an `fvar` and no `gvar` says that no
 *     outline moves through its design space (its axes choose glyphs, or move what
 *     `GPOS` places), so its outlines at any location are the stored ones.
 *   * Anything else is refused by name: a `CFF ` font has no blend operators.
 *     Drawing the default and reporting success would hand back a shape for a
 *     location it is not at.
 */
static GFNT_Result gfnt_producer_variation(const GFNT_Face * face,
    uint32_t glyph, const GFNT_Variation * variation,
    const GFNT_Variation ** out_active, GFNT_Error * error) {
  bool moved = false;
  GFNT_Result result;

  *out_active = NULL;
  result = gfnt_variation_moves(face, glyph, variation, &moved, error);
  if (result != GFNT_OK || !moved) {
    return result;
  }
  if (gfnt_sfnt_producer(face) == GFNT_PRODUCER_CFF2) {
    *out_active = variation;
    return GFNT_OK;
  }
  if (gfnt_sfnt_producer(face) != GFNT_PRODUCER_GLYF) {
    return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, 0, 0, glyph,
        "this face's outlines are charstrings with no blend operators - only a "
        "CFF2 varies - so a location other than the default cannot be honoured");
  }
  if (gfnt_face_has_table(face, GFNT_TAG_GVAR)) {
    *out_active = variation;
  }
  return GFNT_OK;
}

/**
 * ::gfnt_face_glyph_outline(), and its unplaced twin when @p place is false.
 *
 * One body for both, so that the choice between them is one flag at one call and
 * not a second copy of the producer switch.
 */
static GFNT_Result gfnt_producer_outline(const GFNT_Face * face, uint32_t glyph,
    const GFNT_Variation * variation, const GFNT_Allocator * allocator,
    bool place, GFNT_Outline ** out_outline, GFNT_Error * error) {
  GFNT_Outline * outline = NULL;
  const GFNT_Variation * active = NULL;
  GFNT_Result result;

  gfnt_error_clear(error);
  if (!face || !out_outline) {
    return GFNT_ERR_INVALID;
  }
  if (gfnt_sfnt_producer(face) == GFNT_PRODUCER_NONE) {
    return gfnt_producer_refuse(face, glyph, error);
  }
  result = gfnt_producer_variation(face, glyph, variation, &active, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_outline_create(allocator ? allocator : face->allocator,
      &outline, error);
  if (result != GFNT_OK) {
    return result;
  }
  gfnt_outline_set_limits(outline, &face->limits);
  switch (gfnt_sfnt_producer(face)) {
    case GFNT_PRODUCER_GLYF:
      result = place
          ? gfnt_glyf_load(face, glyph, active, outline, error)
          : gfnt_glyf_load_unplaced(face, glyph, active, outline, error);
      break;
    case GFNT_PRODUCER_CFF:
      // Unplaced is where the charstring puts the points, before the
      // FontMatrix's stretch and slant.
      result = place
          ? gfnt_cff_load(face, glyph, outline, NULL, error)
          : gfnt_cff_load_upright(face, glyph, outline, NULL, error);
      break;
    case GFNT_PRODUCER_CFF2:
      result = gfnt_cff2_load(face, glyph, active, outline, NULL, error);
      break;
    case GFNT_PRODUCER_TYPE1:
      result = place
          ? gfnt_type1_load(face, glyph, outline, NULL, error)
          : gfnt_type1_load_hinted(face, glyph, outline, NULL, NULL, error);
      break;
    default:
      // Unreachable: GFNT_PRODUCER_NONE was refused above. A switch that
      // enumerates the producers is what made adding one a compile error rather
      // than a silent fall-through to the CFF arm, which is what the `if`/`else`
      // this replaced would have done.
      result = gfnt_producer_refuse(face, glyph, error);
      break;
  }
  if (result != GFNT_OK) {
    gfnt_outline_destroy(outline);
    return result;
  }
  *out_outline = outline;
  return GFNT_OK;
}

GFNT_Result gfnt_face_glyph_outline(const GFNT_Face * face, uint32_t glyph,
    const GFNT_Variation * variation, const GFNT_Allocator * allocator,
    GFNT_Outline ** out_outline, GFNT_Error * error) {
  return gfnt_producer_outline(face, glyph, variation, allocator, true,
      out_outline, error);
}

GFNT_Result gfnt_face_glyph_outline_unplaced(const GFNT_Face * face,
    uint32_t glyph, const GFNT_Variation * variation,
    const GFNT_Allocator * allocator, GFNT_Outline ** out_outline,
    GFNT_Error * error) {
  return gfnt_producer_outline(face, glyph, variation, allocator, false,
      out_outline, error);
}

GFNT_Result gfnt_face_glyph_is_composite(const GFNT_Face * face, uint32_t glyph,
    bool * out_composite, GFNT_Error * error) {
  gfnt_error_clear(error);
  if (!face || !out_composite) {
    return GFNT_ERR_INVALID;
  }
  switch (gfnt_sfnt_producer(face)) {
    case GFNT_PRODUCER_GLYF:
      return gfnt_glyf_is_composite(face, glyph, out_composite, error);
    case GFNT_PRODUCER_TYPE1:
      // Type 1 spells the same construction `seac` rather than as an `endchar`
      // with four operands, and it is the same fact either way: this glyph is
      // drawn out of two others.
      return gfnt_type1_is_composite(face, glyph, out_composite, error);
    case GFNT_PRODUCER_CFF:
      // A CFF glyph is "composite" when its charstring assembles an accented
      // character out of two others. That is the same *fact* a `glyf` composite
      // reports - this glyph is drawn out of other glyphs - reached by a
      // different construction, which is why one predicate answers for both.
      return gfnt_cff_is_composite(face, glyph, out_composite, error);
    case GFNT_PRODUCER_CFF2:
      // There is no `seac` in a CFF2: the construction was removed with `endchar`.
      *out_composite = false;
      return GFNT_OK;
    case GFNT_PRODUCER_NONE:
      break;
  }
  return gfnt_producer_refuse(face, glyph, error);
}

GFNT_Result gfnt_face_glyph_stated_box(const GFNT_Face * face, uint32_t glyph,
    GFNT_Box * out_box, GFNT_Error * error) {
  gfnt_error_clear(error);
  if (!face || !out_box) {
    return GFNT_ERR_INVALID;
  }
  switch (gfnt_sfnt_producer(face)) {
    case GFNT_PRODUCER_GLYF:
      return gfnt_glyf_stated_box(face, glyph, out_box, error);
    case GFNT_PRODUCER_TYPE1:
      return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_TYPE1, 0,
          glyph, "a Type 1 glyph states no bounding box of its own; the font's "
          "own /FontBBox is the whole font's, and this glyph's bounds come from "
          "gfnt_outline_bounds()");
    case GFNT_PRODUCER_CFF:
      // There is no per-glyph box in a CFF at all: the Top DICT's `FontBBox`
      // covers the whole font, and a per-glyph one would have to be computed
      // from the charstring - which is ::gfnt_outline_bounds(), a different
      // fact. Answering the font's box here would be answering a question
      // nobody asked with a number that looks like the one they did.
      return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_CFF, 0, glyph,
          "a CFF glyph states no bounding box of its own; the Top DICT's "
          "FontBBox is the whole font's, and this glyph's own bounds come from "
          "gfnt_outline_bounds()");
    case GFNT_PRODUCER_CFF2:
      return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_CFF2, 0, glyph,
          "a CFF2 glyph states no bounding box of its own, and its outline moves "
          "with the location; its bounds come from gfnt_outline_bounds()");
    case GFNT_PRODUCER_NONE:
      break;
  }
  return gfnt_producer_refuse(face, glyph, error);
}

GFNT_Result gfnt_face_glyph_charstring(const GFNT_Face * face, uint32_t glyph,
    GFNT_CharstringType * out_type, const uint8_t ** out_bytes,
    size_t * out_length, GFNT_Error * error) {
  gfnt_error_clear(error);
  if (!face || !out_bytes || !out_length) {
    return GFNT_ERR_INVALID;
  }
  switch (gfnt_sfnt_producer(face)) {
    case GFNT_PRODUCER_CFF:
      return gfnt_cff_glyph_charstring(face, glyph, out_type, out_bytes,
          out_length, error);
    case GFNT_PRODUCER_CFF2:
      return gfnt_cff2_glyph_charstring(face, glyph, out_type, out_bytes,
          out_length, error);
    case GFNT_PRODUCER_TYPE1: {
      const GFNT_Type1 * type1 = NULL;
      GFNT_Result result = gfnt_face_type1(face, &type1, error);

      if (result != GFNT_OK) {
        return result;
      }
      if (out_type) {
        *out_type = GFNT_CHARSTRING_TYPE1;
      }
      // Already decrypted, and borrowed from the face's own arena: a Type 1
      // charstring's bytes as the file holds them are ciphertext, and handing
      // those back would give a caller something no interpreter can read.
      result = gfnt_type1_program(type1, glyph, out_bytes, out_length);
      if (result != GFNT_OK) {
        return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_TYPE1, 0, glyph,
            "this glyph index is past the face's glyph count");
      }
      return GFNT_OK;
    }
    case GFNT_PRODUCER_GLYF:
    case GFNT_PRODUCER_NONE:
      break;
  }
  return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, 0, 0, glyph,
      "this face's glyphs are not charstrings");
}

GFNT_Result gfnt_face_glyph_charstring_metrics(const GFNT_Face * face,
    uint32_t glyph, GFNT_CharstringMetrics * out_metrics, GFNT_Error * error) {
  gfnt_error_clear(error);
  if (!face || !out_metrics) {
    return GFNT_ERR_INVALID;
  }
  memset(out_metrics, 0, sizeof *out_metrics);
  switch (gfnt_sfnt_producer(face)) {
    case GFNT_PRODUCER_CFF:
      return gfnt_cff_glyph_metrics(face, glyph, out_metrics, error);
    case GFNT_PRODUCER_CFF2:
      return gfnt_cff2_glyph_metrics(face, glyph, out_metrics, error);
    case GFNT_PRODUCER_TYPE1:
      return gfnt_type1_metrics(face, glyph, out_metrics, error);
    case GFNT_PRODUCER_GLYF:
    case GFNT_PRODUCER_NONE:
      break;
  }
  return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, 0, 0, glyph,
      "this face's glyphs are not charstrings, so nothing about them states an "
      "advance; gfnt_face_glyph_advance() reads the metric table");
}

GFNT_Result gfnt_face_glyph_hints(const GFNT_Face * face, uint32_t glyph,
    const GFNT_Variation * variation, GFNT_CharstringHints * out_hints,
    GFNT_CharstringHintParams * out_params, GFNT_Error * error) {
  GFNT_Outline * scratch = NULL;
  const GFNT_Variation * active = NULL;
  GFNT_Result result;

  gfnt_error_clear(error);
  if (!face || !out_hints) {
    return GFNT_ERR_INVALID;
  }
  if (gfnt_sfnt_producer(face) != GFNT_PRODUCER_CFF && gfnt_sfnt_producer(face) != GFNT_PRODUCER_CFF2
      && gfnt_sfnt_producer(face) != GFNT_PRODUCER_TYPE1) {
    return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, 0, 0, glyph,
        "hint data is read from a CFF, CFF2 or Type 1 face only so far");
  }
  // A location only a CFF2 can honour is refused for the others by name, as for an outline.
  result = gfnt_producer_variation(face, glyph, variation, &active, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_outline_create(face->allocator, &scratch, error);
  if (result != GFNT_OK) {
    return result;
  }
  gfnt_outline_set_limits(scratch, &face->limits);
  if (gfnt_sfnt_producer(face) == GFNT_PRODUCER_TYPE1) {
    const GFNT_Type1 * type1 = NULL;

    result = gfnt_type1_load_hinted(face, glyph, scratch, NULL, out_hints, error);
    if (result == GFNT_OK && out_params && gfnt_face_type1(face, &type1, error) == GFNT_OK) {
      *out_params = type1->hint;
    }
  }
  else if (gfnt_sfnt_producer(face) == GFNT_PRODUCER_CFF2) {
    result = gfnt_cff2_load_hinted(face, glyph, active, scratch, NULL, out_hints, out_params, error);
  }
  else {
    result = gfnt_cff_load_hinted(face, glyph, scratch, NULL, out_hints, out_params, error);
  }
  gfnt_outline_destroy(scratch);
  return result;
}
