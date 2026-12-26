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
 * `loca` and `glyf`: where one glyph's bytes are, and what they draw.
 *
 * documentation/design.md section 7.3. Internal because the public question is
 * "what is this glyph's outline" (`outline.h`), not "where in `glyf` does it
 * live"; a caller who wants the bytes has `gfnt_face_table_range()`.
 */

#ifndef GHOTI_IO_GFNT_GLYF_H
#define GHOTI_IO_GFNT_GLYF_H

#include <ghoti.io/font/macros.h>
#include <ghoti.io/font/outline.h>
#include "../reader/reader.h"
#include "../sfnt/sfnt.h"

#ifdef __cplusplus
extern "C" {
#endif

// Composite glyph flags, OpenType 1.9 table "Component Glyph Flags".
#define GFNT_GLYF_ARGS_ARE_WORDS 0x0001u
#define GFNT_GLYF_ARGS_ARE_XY 0x0002u
#define GFNT_GLYF_ROUND_XY_TO_GRID 0x0004u
#define GFNT_GLYF_HAVE_SCALE 0x0008u
#define GFNT_GLYF_MORE_COMPONENTS 0x0020u
#define GFNT_GLYF_HAVE_XY_SCALE 0x0040u
#define GFNT_GLYF_HAVE_TWO_BY_TWO 0x0080u
#define GFNT_GLYF_HAVE_INSTRUCTIONS 0x0100u
#define GFNT_GLYF_USE_MY_METRICS 0x0200u
#define GFNT_GLYF_OVERLAP_COMPOUND 0x0400u
#define GFNT_GLYF_SCALED_OFFSET 0x0800u
#define GFNT_GLYF_UNSCALED_OFFSET 0x1000u


/** One component of a composite, as its record states it. */
typedef struct GFNT_GlyfComponent {
  uint16_t flags;      ///< The component's own flag word.
  uint16_t glyph;      ///< Which glyph it places.
  int32_t arg1;        ///< x offset, or a point index in the composite.
  int32_t arg2;        ///< y offset, or a point index in the component.
  GFNT_F16Dot16 xx;    ///< Its 2x2, row-major: x' = xx*x + xy*y.
  GFNT_F16Dot16 xy;
  GFNT_F16Dot16 yx;    ///< y' = yx*x + yy*y.
  GFNT_F16Dot16 yy;
  int32_t delta_x;     ///< Not read from the file: a hinter's 16.16 offset delta (`gvar`), 0 as read.
  int32_t delta_y;
} GFNT_GlyfComponent;

/**
 * The components of a composite glyph, in order.
 *
 * @param face The face.
 * @param glyph The glyph index.
 * @param out Receives up to @p capacity components; may be NULL with capacity 0.
 * @param capacity How many @p out holds.
 * @param out_count Receives how many the glyph has, whether or not they fit; 0
 *   for a glyph that is not a composite.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GFNT_OK, ::GFNT_ERR_INVALID, ::GFNT_ERR_UNSUPPORTED or
 *   ::GFNT_ERR_CORRUPT.
 */
GFNT_Result gfnt_glyf_components(const GFNT_Face * face, uint32_t glyph,
    GFNT_GlyfComponent * out, size_t capacity, size_t * out_count,
    GFNT_Error * error);

/**
 * Where glyph @p glyph's description is within `glyf`, per `loca`.
 *
 * A length of zero means the glyph draws nothing, which every font uses for
 * `space` and which is not an error (M11's other half: an empty glyph and a
 * broken one must not be one answer).
 *
 * @param face The face.
 * @param glyph The glyph index.
 * @param out_offset Receives the offset from the start of `glyf`.
 * @param out_length Receives how many bytes the description is.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GFNT_OK; ::GFNT_ERR_INVALID for a glyph past `numGlyphs`;
 *   ::GFNT_ERR_UNSUPPORTED for a face with no `glyf`/`loca`; or
 *   ::GFNT_ERR_CORRUPT when the entry runs backwards or past `glyf`, which
 *   is a fact about *that glyph* and not about the font (M11).
 */
GFNT_Result gfnt_loca_range(const GFNT_Face * face, uint32_t glyph,
    size_t * out_offset, size_t * out_length, GFNT_Error * error);

/**
 * Load one glyph's contours into @p outline, resolving composites.
 *
 * A composite that reaches itself, directly or through another glyph, is
 * ::GFNT_ERR_CORRUPT named as a cycle rather than left to exhaust the depth
 * budget; ::GFNT_ERR_LIMIT is then what an *acyclic* chain nested deeper than
 * ::GFNT_Limits::max_composite_depth gets, which a caller can act on. `ebdt.c`
 * answers the same two ways for the same question, and src/core/chain.h is the
 * walk both use. There is no depth parameter because every call from outside is
 * the top of a walk: see the note on ::gfnt_glyf_load() itself.
 *
 * **The outline is placed.** The points a glyph stores are in its own design
 * coordinates, whose origin is the first phantom point, `xMin` less the left side
 * bearing; the outline returned is moved by the left side bearing less `xMin` so
 * that the origin is at x = 0, as FreeType does and as a renderer drawing the
 * glyph at the pen needs. A composite is moved by its own phantom point, or by
 * that of the component flagged USE_MY_METRICS. At a location, `gvar`'s delta to
 * the first phantom point moves it too, unless the face has an `HVAR`, which then
 * owns the metrics and the stored point stands.
 *
 * @param face The face.
 * @param glyph The glyph index.
 * @param variation Normalised coordinates `gvar` moves the points by, or NULL for
 *   the default instance. **The caller has checked it can be honoured**: this
 *   function reads `gvar` and does not ask whether the face has one, because
 *   ::gfnt_face_glyph_outline() has already refused every case where it does not
 *   and a second refusal here would be a second place to answer it.
 * @param outline Receives the contours, appended to whatever is there.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GFNT_OK, ::GFNT_ERR_INVALID, ::GFNT_ERR_UNSUPPORTED,
 *   ::GFNT_ERR_CORRUPT, ::GFNT_ERR_LIMIT or ::GFNT_ERR_OOM.
 */
GFNT_Result gfnt_glyf_load(const GFNT_Face * face, uint32_t glyph,
    const GFNT_Variation * variation, GFNT_Outline * outline,
    GFNT_Error * error);

/**
 * Where a glyph's **own** first phantom point is: the stored x in font units,
 * and how far `gvar` moves it at @p variation (with ::GFNT_GVAR_FRACTION_BITS
 * fractional bits, unrounded; zero where `HVAR` owns the metrics).
 * ::gfnt_glyf_load() moves an outline by their sum, except where a component
 * lends a composite its own.
 */
GFNT_Result gfnt_glyf_placement(const GFNT_Face * face, uint32_t glyph,
    const GFNT_Variation * variation, int32_t * out_stored, int64_t * out_delta,
    GFNT_Error * error);

/**
 * ::gfnt_glyf_load() with the points where the file and `gvar` put them.
 *
 * ::gfnt_glyf_load() moves the assembled outline so that the glyph's origin, the
 * first phantom point, is at x = 0 (design.md section 7.3). This does not: the
 * hinter places the phantom points itself and moves the hinted outline by its own
 * rounded one, so it needs the points before any of that.
 */
GFNT_Result gfnt_glyf_load_unplaced(const GFNT_Face * face, uint32_t glyph,
    const GFNT_Variation * variation, GFNT_Outline * outline,
    GFNT_Error * error);

/**
 * Whether this glyph's `glyf` description is a composite.
 *
 * The `glyf` half of ::gfnt_face_glyph_is_composite(); `outline/producer.c`
 * decides which producer answers.
 *
 * @param face The face.
 * @param glyph The glyph index.
 * @param out_composite Receives true for a negative contour count.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GFNT_OK, ::GFNT_ERR_INVALID, ::GFNT_ERR_UNSUPPORTED or
 *   ::GFNT_ERR_CORRUPT.
 */
GFNT_Result gfnt_glyf_is_composite(const GFNT_Face * face, uint32_t glyph,
    bool * out_composite, GFNT_Error * error);

/**
 * This glyph's own instructions, borrowed from the face's data.
 *
 * A simple glyph's, or a composite's when the last component says it has some.
 * No instructions is NULL and 0, not an error.
 *
 * @param face The face.
 * @param glyph The glyph index.
 * @param out_bytes Receives the program, or NULL. Written only on success.
 * @param out_length Receives its length. Written only on success.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GFNT_OK, ::GFNT_ERR_INVALID, ::GFNT_ERR_UNSUPPORTED or
 *   ::GFNT_ERR_CORRUPT.
 */
GFNT_Result gfnt_glyf_program(const GFNT_Face * face, uint32_t glyph,
    const uint8_t ** out_bytes, size_t * out_length, GFNT_Error * error);

/**
 * The bounding box this glyph's `glyf` entry states.
 *
 * The `glyf` half of ::gfnt_face_glyph_stated_box().
 *
 * @param face The face.
 * @param glyph The glyph index.
 * @param out_box Receives the box, empty for a glyph with no description.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GFNT_OK, ::GFNT_ERR_INVALID, ::GFNT_ERR_UNSUPPORTED or
 *   ::GFNT_ERR_CORRUPT.
 */
GFNT_Result gfnt_glyf_stated_box(const GFNT_Face * face, uint32_t glyph,
    GFNT_Box * out_box, GFNT_Error * error);

/**
 * How far `gvar` moves a glyph's left and right phantom points in x at a
 * location: the two a font without `HVAR` states a glyph's advance and left side
 * bearing change by.
 *
 * @param face The face.
 * @param glyph The glyph.
 * @param variation The location, which must have coordinates.
 * @param out_left Receives the first phantom point's delta, in font units with
 *   ::GFNT_GVAR_FRACTION_BITS fractional bits.
 * @param out_right Receives the second's.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GFNT_OK, ::GFNT_ERR_INVALID, ::GFNT_ERR_CORRUPT, ::GFNT_ERR_UNSUPPORTED
 *   for a face with no `gvar`, or ::GFNT_ERR_OOM.
 */
GFNT_Result gfnt_glyf_phantom_deltas(const GFNT_Face * face, uint32_t glyph,
    const GFNT_Variation * variation, int64_t * out_left, int64_t * out_right,
    GFNT_Error * error);

/**
 * ::gfnt_glyf_phantom_deltas() and, in @p out_top_y (or NULL), how far `gvar`
 * moves the third phantom point, the top, in y, and (in @p out_bottom_y, or NULL) the
 * fourth, the bottom.
 */
GFNT_Result gfnt_glyf_phantom_deltas_all(const GFNT_Face * face, uint32_t glyph,
    const GFNT_Variation * variation, int64_t * out_left, int64_t * out_right,
    int64_t * out_top_y, int64_t * out_bottom_y, GFNT_Error * error);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GFNT_GLYF_H
