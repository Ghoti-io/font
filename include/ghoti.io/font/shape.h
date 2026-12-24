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
 * Shaping: code points in, positioned glyphs out, through `GSUB` and `GPOS`.
 *
 * documentation/design.md section 9. This is the OpenType Layout engine and the
 * *default* shaper's pipeline around it: map the code points through `cmap`, run
 * the `GSUB` lookups of the default features, take advances from the metric
 * tables, run the `GPOS` lookups, then do what the specification leaves to the
 * shaper (zero the advance of a mark, hide a default-ignorable). The order lookups
 * run in, the way a context lookup recurses, and which glyph a mark attaches to
 * are HarfBuzz's, held to it by `tools/oracle/hb_diff.py`.
 *
 * **What it does not do, stated rather than approximated:**
 *
 *   * **Scripts with a shaper of their own.** Arabic and the scripts that join
 *     like it (Syriac, Mongolian, N'Ko, Mandaic and the rest) are shaped with
 *     HarfBuzz's joining state machine and, for a font with no joining features,
 *     from the Unicode presentation forms; Hebrew has its own composition of
 *     letters and points; Thai and Lao move their SARA AM, and a Thai font whose `GSUB` says
 *     nothing about Thai gets the private-use forms old fonts carry (Windows'
 *     code points, else the Mac's); Hangul jamo become the
 *     syllable the font has; the Indic scripts, Khmer, Myanmar and the Universal
 *     Shaping Engine's scripts cut a run into syllables, reorder them and select
 *     the forms the font's features make.
 *   * **One direction per run.** ::gfnt_face_shape() and ::gfnt_faces_shape()
 *     take a run that is left to right, right to left, top to bottom or bottom
 *     to top; ::gfnt_faces_shape_bidi() splits a mixed paragraph into such runs.
 *     Vertical text is shaped as HarfBuzz shapes it, including at a location in
 *     the design space: the origin follows `gvar`'s top phantom point or `VVAR`'s
 *     origin delta, and the advance `VVAR` or `gvar`.
 *   * **Apple's tables in part.** A font with `morx` (or the older `mort`) is
 *     substituted by it and not by `GSUB`, as HarfBuzz does, and a version 2
 *     `kerx` kerns and attaches by its subtables (formats 0, 1, 2, 4 and 6) in
 *     place of `GPOS` and `kern`; `trak` tracks by the point size when one is
 *     given. The rest of AAT is not read.
 *   * **A device table is read for a pixel size only when `ppem` is given.**
 *     Positions are in font units; a hinting `Device` table's pixels are scaled
 *     back to font units, and a `VariationIndex` one is read when a location is
 *     given.
 *
 * Reference: OpenType Specification 1.9, "GSUB", "GPOS", "GDEF" and "OpenType
 * Layout Common Table Formats".
 */

#ifndef GHOTI_IO_GFNT_SHAPE_H
#define GHOTI_IO_GFNT_SHAPE_H

#include <ghoti.io/font/allocator.h>
#include <ghoti.io/font/core.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/macros.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The end of a feature's range, meaning "to the end of the run". */
#define GFNT_SHAPE_END ((size_t)-1)

/** @brief Which way a run reads. */
typedef enum GFNT_Direction {
  GFNT_DIRECTION_LTR = 0, ///< Left to right: the glyphs come back in text order.
  GFNT_DIRECTION_RTL,     ///< Right to left: they come back in visual order.
  /**
   * Top to bottom: the glyphs come back in text order, and each one moves the pen
   * down by `y_advance`, which is negative because y points up. The `vert`
   * feature is on in place of the horizontal ones, advances come from `vmtx` and
   * every offset puts the glyph's vertical origin, from `VORG` or `vmtx`, where
   * the pen is.
   */
  GFNT_DIRECTION_TTB,
  GFNT_DIRECTION_BTT      ///< Bottom to top: as top to bottom, in visual order.
} GFNT_Direction;

/**
 * @brief The tag of a run's kerning, whichever way it is set: `kern`, or `vkrn` in a vertical run.
 *
 * For a caller that asks for kerning without choosing the feature, as `font-kerning` does (CSS Fonts 4, 6.3). It is not a tag a
 * font can have, and it is read by the functions that shape. Its values are its own:
 *
 * - 0, `none`: no kerning.
 * - 1, `normal`: kerning, by the section's "horizontally kern" and "vertically kern". Where the font has proportional widths for
 *   its full-width glyphs (`palt`, or `vpal` in a vertical run) those are on, and the kerning made for them (`apkn` or `vapk`)
 *   with them. A later entry for one of these tags holds over it.
 * - ::GFNT_KERNING_AUTO, `auto`: the run's own default, but no kerning of Han, kana, Hangul and Bopomofo, whose glyphs have
 *   fixed widths.
 */
#define GFNT_FEATURE_KERNING GFNT_TAG(0, 'k', 'r', 'n')
/** @brief The value of ::GFNT_FEATURE_KERNING that is `font-kerning: auto`. */
#define GFNT_KERNING_AUTO 2u

/**
 * @brief One feature the caller turns on or off, for the whole run or a stretch of it.
 *
 * Without any of these the default features apply. A feature with @p value 0 is
 * off, with 1 on, and with more than 1 it is the *alternate* a `salt`- or
 * `aalt`-style lookup picks.
 */
typedef struct GFNT_ShapeFeature {
  GFNT_Tag tag;    ///< The feature, as GFNT_TAG('l','i','g','a'), or ::GFNT_FEATURE_KERNING.
  uint32_t value;  ///< 0 off, 1 on, or the alternate number; what ::GFNT_FEATURE_KERNING says for that one.
  size_t start;    ///< The first code point it applies to.
  size_t end;      ///< One past the last, or ::GFNT_SHAPE_END.
} GFNT_ShapeFeature;

/**
 * @brief Which capitals a run asks for: CSS Fonts 4, 6.5, `font-variant-caps`.
 *
 * Each value turns on the features CSS names for it. Where the face lacks one,
 * the shaper falls back as that section says: petite capitals to small ones,
 * unicase to small capitals of the uppercase letters only, titling capitals to
 * nothing, and small capitals to *synthetic* ones (see ::GFNT_ShapeOptions).
 */
typedef enum GFNT_ShapeCaps {
  GFNT_CAPS_NORMAL = 0,     ///< No capitals feature.
  GFNT_CAPS_SMALL,          ///< `small-caps`: `smcp`.
  GFNT_CAPS_ALL_SMALL,      ///< `all-small-caps`: `c2sc` and `smcp`.
  GFNT_CAPS_PETITE,         ///< `petite-caps`: `pcap`.
  GFNT_CAPS_ALL_PETITE,     ///< `all-petite-caps`: `c2pc` and `pcap`.
  GFNT_CAPS_UNICASE,        ///< `unicase`: `unic`.
  GFNT_CAPS_TITLING         ///< `titling-caps`: `titl`.
} GFNT_ShapeCaps;

/** @brief Which position a run asks for: CSS Fonts 4, 6.4, `font-variant-position`. */
typedef enum GFNT_ShapePosition {
  GFNT_POSITION_NORMAL = 0, ///< No position feature.
  GFNT_POSITION_SUB,        ///< `sub`: `subs`.
  GFNT_POSITION_SUPER       ///< `super`: `sups`.
} GFNT_ShapePosition;

/** @brief ::GFNT_ShapeOptions::forbid_synthesis: no synthetic small capitals (CSS `font-synthesis-small-caps: none`). */
#define GFNT_SYNTHESIS_NO_SMALL_CAPS 1u
/** @brief ::GFNT_ShapeOptions::forbid_synthesis: no synthetic sub- and superscripts (CSS `font-synthesis-position: none`). */
#define GFNT_SYNTHESIS_NO_POSITION 2u

/** @brief What a run is shaped as. A zeroed one is valid. */
typedef struct GFNT_ShapeOptions {
  GFNT_Tag script;    ///< The OpenType script tag ('latn'), or 0 for the default.
  GFNT_Tag language;  ///< The OpenType language system tag ('TRK '), or 0.
  GFNT_Direction direction;           ///< The direction the run is set in; zero is left to right.
  const GFNT_ShapeFeature * features; ///< Or NULL.
  size_t feature_count;               ///< How many entries @p features has.
  const GFNT_Variation * variation;   ///< The location in the design space, or NULL.
  /**
   * For ::gfnt_faces_shape() and ::gfnt_faces_shape_bidi(): each face's own location, one entry per face
   * of the list (NULL for that face's default), in place of @p variation, for a list whose faces are
   * located apart (CSS clamps `font-weight` and the other axes to each face's own range). NULL to use
   * @p variation for every face. ::gfnt_face_shape() ignores it.
   */
  const GFNT_Variation * const * face_variations;
  /**
   * For ::gfnt_faces_shape() and ::gfnt_faces_shape_bidi(): each face's own features, one list per face
   * of the list in place of @p features, with each list's length in @p face_feature_counts (CSS
   * `@font-feature-values` names an alternate differently for each family). Ranges are into the whole
   * text, as in @p features. NULL to apply @p features to every face; a face with a count of 0 gets
   * none, and its list may be NULL. ::gfnt_face_shape() ignores both.
   */
  const GFNT_ShapeFeature * const * face_features;
  const size_t * face_feature_counts; ///< How many entries each list of @p face_features has.
  float point_size;                   ///< The size in points, or 0 for none: Apple's `trak` tracks by it.
  uint32_t ppem;                      ///< The size in pixels per em, or 0 for none: a hinting `Device` table is read for it.
  /**
   * The capitals asked for. A face that lacks small capitals (no `smcp`, or for
   * the uppercase letters of `all-small-caps` no `c2sc`, in the feature list of
   * the run's script) gets synthetic ones, unless @p forbid_synthesis says
   * otherwise: the letters that would have been small capitals are mapped to
   * uppercase with the full case mappings of the language's tailoring (the
   * ones `text-transform` uses), shaped on their own and drawn smaller. Caseless
   * characters are never synthesized. A feature the caller turns off in
   * @p features is off, and a face that has it then shows no small capitals at
   * all (CSS Fonts 4, 6.5's example).
   */
  GFNT_ShapeCaps caps;
  /**
   * The position asked for. When the face has no `sups` (or `subs`) glyph for
   * some visible character of the run, the whole run is synthesized, unless
   * @p forbid_synthesis says otherwise: the default glyphs, drawn smaller and
   * moved up (or down) from the baseline (CSS Fonts 4, 6.4).
   */
  GFNT_ShapePosition position;
  unsigned forbid_synthesis;          ///< GFNT_SYNTHESIS_NO_SMALL_CAPS and GFNT_SYNTHESIS_NO_POSITION, or 0.
  /**
   * The font size in CSS pixels, in 26.6, which the scale of a synthetic sub-
   * or superscript depends on (smaller text is reduced less), or 0 to use
   * @p ppem; with both 0, the scale of large text.
   */
  GFNT_F26Dot6 font_size_px;
  /**
   * In vertical text, put the vertical origin of every glyph of a face with neither `VORG` nor `vmtx` at the face's ascender,
   * so that the glyphs share a baseline whatever their own boxes are, as web browsers set upright text. False: each such glyph is
   * centered by its own box, as HarfBuzz does.
   */
  bool vertical_origin_ascender;
  /**
   * Shape the run as one horizontal composition that takes the space of a
   * single character in vertical text (CSS Writing Modes 4,
   * `text-combine-upright`): from right to left where @p direction is
   * ::GFNT_DIRECTION_RTL, else from left to right, and no wider than one em. When it would be wider, the face's width variants are
   * used if the feature changes the glyph of every visible character (`hwid`
   * for two characters, `twid` for three, `qwid` for four or more: "OpenType
   * implementations must use width-specific variants ... in cases where those
   * variants are available for all typographic character units"), and what is
   * still too wide is compressed: ::GFNT_ShapedRun::combine_scale is the
   * horizontal scale, already applied to the advances and offsets.
   */
  bool combine_upright;
  /**
   * The text that stands before the run and is not shaped with it, in the text's order, or NULL: what is left on the line
   * before, or is set in another size or face. A letter of a script that joins has the form its neighbour gives it, here as inside
   * the run (CSS Text 3, #word-break-shaping). Nothing else is read of it: no ligature, kerning or contextual form of the
   * font reaches out of the run, and the letter is looked for among the 32 code points nearest to the run. NULL, the default, begins the run as a text begins.
   */
  const uint32_t * context_before;
  size_t context_before_count;        ///< How many code points @p context_before has.
  const uint32_t * context_after;     ///< The text that stands after the run, as @p context_before.
  size_t context_after_count;         ///< How many code points @p context_after has.
} GFNT_ShapeOptions;

/**
 * @brief One glyph of a shaped run. Distances are in font units.
 *
 * The pen is moved by @p x_advance after the glyph is drawn at its offset; the
 * offset does not move the pen.
 */
typedef struct GFNT_ShapedGlyph {
  uint32_t glyph;     ///< The glyph ID in the face.
  uint32_t cluster;   ///< The index of the first code point this glyph stands for.
  int32_t x_advance;  ///< How far the pen moves horizontally after this glyph.
  int32_t y_advance;  ///< How far the pen moves vertically after this glyph.
  int32_t x_offset;   ///< Horizontal displacement of the drawn glyph from the pen.
  int32_t y_offset;   ///< Vertical displacement of the drawn glyph from the pen.
  /**
   * GFNT_SYNTHETIC_SMALL_CAP and GFNT_SYNTHETIC_POSITION, or 0: the glyph is a
   * synthetic form, to be drawn at the run's ::GFNT_ShapedRun::small_caps_scale
   * or ::GFNT_ShapedRun::position_scale (both, when both are set) of the size.
   * Its advance and offsets are already scaled, and a synthetic sub- or
   * superscript's offset already holds its shift.
   */
  uint8_t synthetic;
  /**
   * GFNT_GLYPH_UNSAFE_TO_BREAK, or 0. See that flag.
   */
  uint8_t flags;
} GFNT_ShapedGlyph;

/**
 * @brief ::GFNT_ShapedGlyph::flags: breaking the text just before this glyph's cluster is unsafe.
 *
 * If the text is cut at the first code point of this glyph's cluster and the two halves are shaped on their own,
 * the glyphs may differ from the whole run's (a ligature, a contextual form, a kerning pair, a joining form
 * or a mark's attachment crosses the cut), so a caller that wraps lines there has to shape each side again.
 * A cut at the first code point of a cluster none of whose glyphs has the flag is safe: the halves shaped alone are
 * the whole run's glyphs, the same advances and offsets, split there. A cut at a code point that begins no
 * cluster (inside a ligature or a composed character) is not safe either, and is not flagged, as no glyph
 * begins there. HarfBuzz's HB_GLYPH_FLAG_UNSAFE_TO_BREAK, with the same meaning; the flag may be set where a
 * cut would in fact be safe (it is a guarantee one way only), never left off where it would not.
 */
#define GFNT_GLYPH_UNSAFE_TO_BREAK 1u

/** @brief ::GFNT_ShapedGlyph::synthetic: a synthetic small capital. */
#define GFNT_SYNTHETIC_SMALL_CAP 1u
/** @brief ::GFNT_ShapedGlyph::synthetic: a synthetic sub- or superscript. */
#define GFNT_SYNTHETIC_POSITION 2u

/**
 * @brief The result of shaping a run. Free with ::gfnt_shaped_run_free().
 *
 * Clusters are non-decreasing in text order (so, for a right-to-left run, they
 * run backwards through the array) and a ligature takes the smallest cluster of
 * its components.
 */
typedef struct GFNT_ShapedRun {
  GFNT_ShapedGlyph * glyphs;  ///< The glyphs, in the order described above.
  size_t count;               ///< How many entries @p glyphs has.
  const GFNT_Allocator * allocator; ///< What @p glyphs was allocated with.
  GFNT_Tag script;    ///< The script the font's tables were searched with, or 0.
  GFNT_Tag language;  ///< The language system, or 0 for the script's default.
  size_t gsub_lookups; ///< How many `GSUB` lookups ran.
  size_t gpos_lookups; ///< How many `GPOS` lookups ran.
  GFNT_F2Dot14 small_caps_scale; ///< The scale of the run's synthetic small capitals, or 0 when it has none.
  GFNT_F2Dot14 position_scale;   ///< The scale of its synthetic sub- or superscripts, or 0 when it has none.
  /**
   * For a run shaped with ::GFNT_ShapeOptions::combine_upright: the horizontal
   * scale its glyphs are drawn at to fit one em, or 0 when they fit as they
   * are. The advances and offsets are already scaled; the caller draws each
   * outline narrower by this much.
   */
  GFNT_F2Dot14 combine_scale;
} GFNT_ShapedRun;

/**
 * @brief Shape a run of code points.
 *
 * @param face The face.
 * @param codepoints The text, as Unicode code points.
 * @param count How many. 0 gives an empty run.
 * @param options What to shape it as, or NULL for left to right Latin with the
 *   default features.
 * @param allocator Where the run's glyphs come from, or NULL for the default. The
 *   run keeps the pointer.
 * @param out_run Receives the run; its previous contents are not freed. Written
 *   only on success.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GFNT_OK; ::GFNT_ERR_INVALID for a NULL argument or a feature range
 *   that is backwards; ::GFNT_ERR_UNSUPPORTED if the face has no `cmap` or
 *   `hmtx`; ::GFNT_ERR_CORRUPT, naming the table and the offset, for a layout
 *   table that reads past itself; ::GFNT_ERR_LIMIT for a run longer than the
 *   engine shapes; ::GFNT_ERR_OOM.
 */
GFNT_API GFNT_Result gfnt_face_shape(const GFNT_Face * face,
    const uint32_t * codepoints, size_t count, const GFNT_ShapeOptions * options,
    const GFNT_Allocator * allocator, GFNT_ShapedRun * out_run,
    GFNT_Error * error);

/** @brief Release a run's glyphs. A zeroed run, or one already freed, is harmless. */
GFNT_API void gfnt_shaped_run_free(GFNT_ShapedRun * run);

/**
 * @brief One stretch of a text, shaped with one face of a fallback list.
 *
 * The clusters of @p run are indices into the whole text, not into the stretch.
 */
typedef struct GFNT_FaceRun {
  size_t face;     ///< The index into the list of faces that shaped this stretch.
  size_t start;    ///< The first code point of the stretch.
  size_t length;   ///< How many code points it has.
  GFNT_ShapedRun run; ///< The glyphs, positioned as ::gfnt_face_shape() does.
} GFNT_FaceRun;

/**
 * @brief A text shaped with a list of faces. Free with ::gfnt_face_runs_free().
 *
 * The stretches are in visual order: for a right-to-left or bottom-to-top run the
 * last stretch of the text comes first, so drawing them one after another, each
 * where the last one's pen stopped, draws the text.
 */
typedef struct GFNT_FaceRuns {
  GFNT_FaceRun * runs; ///< The stretches.
  size_t count;        ///< How many.
  const GFNT_Allocator * allocator; ///< What @p runs was allocated with.
} GFNT_FaceRuns;

/**
 * @brief A script's baseline from the `BASE` table, such as `ideo` or `romn`.
 *
 * The script is looked up by its own tag and then as `DFLT`. A reference-point
 * coordinate (format 2) is read as its stated value, as for a `GPOS` anchor.
 *
 * @param face The face.
 * @param baseline The baseline's tag, as GFNT_TAG('i','d','e','o').
 * @param vertical Non-zero for the vertical axis' baselines, 0 for the horizontal's.
 * @param script The OpenType script tag.
 * @param variation The location in the design space, or NULL.
 * @param ppem The size in pixels per em for a hinting device table, or 0.
 * @param out Receives the coordinate in font units. Written only on success.
 * @return true when the table gives that baseline for that script.
 */
GFNT_API bool gfnt_face_baseline(const GFNT_Face * face, GFNT_Tag baseline,
    int vertical, GFNT_Tag script, const GFNT_Variation * variation,
    uint32_t ppem, int32_t * out);

/**
 * @brief The caret positions `GDEF` gives inside a ligature glyph.
 *
 * A text editor puts the cursor between the components of a ligature at these
 * positions. A caret given by a coordinate, or by a coordinate and a device
 * table, is read as such; one given by a contour point is the point's coordinate
 * in the glyph's outline, and is left out when the face has no outline to read.
 * A hinting device table is applied when @p ppem is not 0, and a variation index
 * when @p variation is given.
 *
 * @param face The face.
 * @param glyph The ligature glyph.
 * @param vertical Non-zero for the y coordinates of vertical text, 0 for the x.
 * @param variation The location in the design space, or NULL.
 * @param ppem The size in pixels per em, or 0.
 * @param out Receives the carets in font units, left to right as the font lists
 *   them, or is NULL to count only.
 * @param capacity How many entries @p out holds.
 * @return How many carets the glyph has, which may be more than @p capacity;
 *   0 for a face with no `GDEF`, no caret list, or no entry for the glyph.
 */
GFNT_API size_t gfnt_face_ligature_carets(const GFNT_Face * face, uint32_t glyph,
    int vertical, const GFNT_Variation * variation, uint32_t ppem, int32_t * out,
    size_t capacity);

/**
 * @brief The form the font's `rtlm` feature gives one glyph in right-to-left text.
 *
 * For a caller that picks a glyph itself instead of shaping text, as a typesetter of
 * formulas does for a stretched parenthesis or a radical sign. ::gfnt_face_shape()
 * replaces a character by its Unicode mirror image first and asks `rtlm` about the
 * others; this asks about any glyph, and the caller decides which comes first.
 *
 * The answer is what the feature's `GSUB` lookups, run in the order shaping runs them,
 * make of the glyph with nothing beside it. A lookup that needs a neighbour does not
 * act, and where the lookups leave no glyph, or several, there is no variant. A font may
 * give a symmetrical glyph itself: then @p out_present is true and the variant is the
 * same glyph. The `GSUB` is read whether or not the face also has Apple's `morx`.
 *
 * The script and language system are looked for as ::gfnt_face_shape() looks for them,
 * the default ones standing in for those the font does not have. The little memory it
 * needs comes from the face's allocator and is given back before it returns.
 *
 * @param face The face.
 * @param glyph The glyph.
 * @param script The OpenType script tag, such as `math` or `arab`, or 0 for the default.
 * @param language The OpenType language system tag, or 0 for the default.
 * @param variation The location in the design space, or NULL.
 * @param out_present Receives whether the feature acts on the glyph. Written only on
 *   success.
 * @param out_variant Receives the variant, or @p glyph when there is none. Written only
 *   on success.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GFNT_OK, also for a face with no `GSUB` or no such feature;
 *   ::GFNT_ERR_INVALID for a NULL argument; ::GFNT_ERR_UNSUPPORTED for a `GSUB` version
 *   this library does not read; ::GFNT_ERR_CORRUPT, naming the table and the offset;
 *   ::GFNT_ERR_LIMIT for a lookup that makes far too many glyphs of one; ::GFNT_ERR_OOM.
 */
GFNT_API GFNT_Result gfnt_face_rtlm_variant(const GFNT_Face * face, uint32_t glyph,
    GFNT_Tag script, GFNT_Tag language, const GFNT_Variation * variation,
    bool * out_present, uint32_t * out_variant, GFNT_Error * error);

/**
 * @brief Shape a text with the first face of a list that has each character.
 *
 * Font fallback. Each cluster (a character and the marks that follow it) goes to
 * the first face whose `cmap` maps all of it, or the characters it composes to (`a` and U+0300 go to a face with
 * U+00E0 and no U+0300, as CSS Fonts 4 has it). When none does, the base character
 * goes to the first face that has it and each mark the base's face lacks goes to
 * the first face that has the mark, so a stack of combining marks over a letter
 * is drawn with whichever fonts hold the marks. A character no face has is shaped
 * by the first face and comes out as its `.notdef`.
 * A line break or a tab draws nothing and stays in the face of the text before it,
 * whichever face maps it.
 *
 * Consecutive characters of one face are shaped together, so a face's own
 * substitution and positioning run across them. They do not run across a change
 * of face: a ligature cannot span two fonts. The letters of a script that joins keep the forms they
 * have beside each other whatever faces they are in (::GFNT_ShapeOptions::context_before). A mark set apart
 * from its base this way is given no advance and is centred over the base's
 * glyph, from the extents of the two, and stacked on the ink the cluster has so far:
 * a mark that hangs below the baseline under it, any other over it, so marks
 * from fallback faces form chains above and below the base. A mark that was
 * shaped with its base keeps what the font's own anchors give it. This is done
 * for a horizontal run; a vertical one is left where its own face puts it.
 *
 * @param faces The faces, most preferred first.
 * @param face_count How many. At least one.
 * @param codepoints The text.
 * @param count How many code points.
 * @param options As for ::gfnt_face_shape(). When it names no script, the text's
 *   own is used for every stretch, so they agree. A feature's range is cut to
 *   each stretch. A variation location applies to every face, unless
 *   ::GFNT_ShapeOptions::face_variations gives each face its own (and the extents
 *   that place a borrowed mark are read at its face's location).
 * @param allocator Or NULL for the default. The result keeps the pointer.
 * @param out Receives the stretches; written only on success.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return As ::gfnt_face_shape(); ::GFNT_ERR_INVALID also for no faces, a NULL face, or @p options with
 *   ::GFNT_ShapeOptions::face_features and no counts, or a NULL list with a count.
 */
GFNT_API GFNT_Result gfnt_faces_shape(const GFNT_Face * const * faces,
    size_t face_count, const uint32_t * codepoints, size_t count,
    const GFNT_ShapeOptions * options, const GFNT_Allocator * allocator,
    GFNT_FaceRuns * out, GFNT_Error * error);

/** @brief The direction of a paragraph's base level, for ::gfnt_faces_shape_bidi(). */
typedef enum GFNT_BidiDirection {
  GFNT_BIDI_LTR = 0,  ///< Paragraph level 0.
  GFNT_BIDI_RTL,      ///< Paragraph level 1.
  GFNT_BIDI_AUTO      ///< The first strong character decides (UAX #9, P2 and P3).
} GFNT_BidiDirection;

/**
 * @brief Shape a paragraph that mixes left-to-right and right-to-left text.
 *
 * Runs the Unicode Bidirectional Algorithm (UAX #9) over the text, shapes each
 * run of one embedding level as ::gfnt_faces_shape() does, in its own direction
 * (an odd level reads right to left), and returns the stretches in visual order
 * for one line: drawing them one after another, each where the last one's pen
 * stopped, draws the paragraph. @p options->direction is not read, except that a
 * vertical one shapes the text as a single run with no reordering. The clusters
 * and starts are indices into the whole text.
 *
 * The text is one paragraph on one line: the caller splits paragraphs and
 * breaks lines (the levels of a line are what a line break would reorder). A
 * ligature or a join does not span two level runs, and a character's mirror image
 * is chosen as in ::gfnt_faces_shape() for a right-to-left run.
 *
 * @param paragraph The paragraph's base direction.
 * @return As ::gfnt_faces_shape(); ::GFNT_ERR_LIMIT for a text the algorithm will
 *   not take, and ::GFNT_ERR_INVALID for a direction that is not one of the three.
 */
GFNT_API GFNT_Result gfnt_faces_shape_bidi(const GFNT_Face * const * faces,
    size_t face_count, const uint32_t * codepoints, size_t count,
    GFNT_BidiDirection paragraph, const GFNT_ShapeOptions * options,
    const GFNT_Allocator * allocator, GFNT_FaceRuns * out, GFNT_Error * error);

/** @brief Release the stretches and their glyphs. A zeroed one is harmless. */
GFNT_API void gfnt_face_runs_free(GFNT_FaceRuns * runs);

/**
 * @brief Print a face's layout tables: scripts, language systems, features and the
 * type of every lookup.
 *
 * @param face The face.
 * @param table `GSUB` or `GPOS`.
 * @param out The stream.
 * @return ::GFNT_OK, ::GFNT_ERR_UNSUPPORTED for a face without the table, or
 *   ::GFNT_ERR_CORRUPT.
 */
GFNT_API GFNT_Result gfnt_face_layout_dump(const GFNT_Face * face, GFNT_Tag table,
    FILE * out);

/**
 * @brief The script a run of text is written in, as an OpenType tag.
 *
 * The first character that belongs to a script of its own, which is how
 * HarfBuzz guesses it: a digit or a space (Common) and a combining mark
 * (Inherited) say nothing. It is what ::gfnt_face_shape() uses when the options
 * name no script.
 *
 * @param codepoints The text.
 * @param count How many.
 * @return The tag (`GFNT_TAG('a','r','a','b')`), or 0 if the text has none.
 */
GFNT_API GFNT_Tag gfnt_shape_script_of(const uint32_t * codepoints,
    size_t count);

/**
 * @brief The OpenType script and language-system tags a BCP 47 language tag selects.
 *
 * For the `lang` or `xml:lang` of text about to be shaped. The tag is read case-insensitively
 * as language, extended language, script, region, variants, extensions and private use; only
 * the language, script and region decide the answer. Chinese is split the way OpenType splits
 * it: `zh-Hans`, `zh-CN`, `zh-SG` and a bare `zh` give `ZHS `, `zh-Hant` and `zh-TW` give
 * `ZHT `, and `zh-HK`, `zh-MO` and `yue` give `ZHH ` (a script subtag outranks a region).
 *
 * @p out_script is the script the tag states (`Hant` and `Hans` are `hani`, `Hira`, `Kana`
 * and `Jpan` are `kana`, `Kore` is `hang`, Common and Inherited are 0), or else the language's
 * usual script (`ja` is `kana`, `ko` is `hang`, `zh` is `hani`, `sr` is `cyrl`, `tr` is
 * `latn`), or 0.
 *
 * A well-formed tag for a language the table does not hold is not an error: ::GFNT_OK with
 * @p out_found false, @p out_language 0 and @p out_script only what a script subtag states.
 * `x-...` and `i-...` tags are well formed and give that same answer.
 *
 * @param tag The tag, UTF-8 (it is ASCII), not necessarily terminated.
 * @param length Its length in bytes.
 * @param out_script Receives the script tag, or 0.
 * @param out_language Receives the language-system tag, or 0 for the script's default.
 * @param out_found Receives whether the language is one the table knows.
 * @return ::GFNT_OK, or ::GFNT_ERR_INVALID for a NULL argument, an empty tag, or a tag that is
 *   not well formed (an empty subtag, one over eight characters, or a character that is not
 *   a letter, digit or hyphen).
 */
GFNT_API GFNT_Result gfnt_language_from_bcp47(const char * tag, size_t length, GFNT_Tag * out_script,
    GFNT_Tag * out_language, bool * out_found);

/**
 * @brief The direction a script is written in.
 *
 * @param script An OpenType script tag, or 0.
 * @return ::GFNT_DIRECTION_RTL for Arabic, Hebrew, Syriac and the other
 *   right-to-left scripts, ::GFNT_DIRECTION_LTR for everything else.
 */
GFNT_API GFNT_Direction gfnt_shape_script_direction(GFNT_Tag script);

/**
 * @brief A source of faces for characters a run's own faces lack.
 *
 * Asked once for each such character of an item, before it is shaped; a face it returns joins
 * the item's face list after the caller's own faces. The faces must outlive whatever the caller
 * keeps of the result. Paragraph layout asks one for every character outside its span's faces
 * except controls and spaces; ::gfnt_fontfallback_provider (`provider.h`) answers one from a
 * scanned set.
 */
typedef struct GFNT_FontProvider {
  void * ctx; ///< Passed to the callback untouched.
  /**
   * @brief A face that maps @p codepoint, or NULL for none.
   *
   * @param script The OpenType script tag of the item, or 0.
   * @param language The language tag of the text, or 0.
   * @param primary The first of the faces the text was given, whose style (weight, width,
   *   slant, family) a fallback should match; NULL when it has none.
   */
  const GFNT_Face * (*font_for)(void * ctx, uint32_t codepoint, GFNT_Tag script,
      GFNT_Tag language, const GFNT_Face * primary);
} GFNT_FontProvider;

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GFNT_SHAPE_H
