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
 * The automatic hinter, from the shapes of the face's own letters: the light target (y only) and, for
 * ::GFNT_HINT_MODE_AUTO_XY, the normal one (both axes, stem widths snapped).
 *
 * A face with no hint data of its own is fitted from its outlines. Recovered by experiment against
 * FreeType's light automatic hinter (tools/oracle/autohint_*.py, `autohint_edges_model.py` being this
 * file's prototype), in the order the code does it:
 *
 *   1. **Blue zones**, once per face: for the six zones (capital top and bottom, small f top, small
 *      top, small bottom, small descender) the extreme of each letter the zone is named for, flat or
 *      round, a reference from the flat ones and an overshoot from the round (the element at half
 *      the count). The **standard width** is the thinnest horizontal stem of the script's standard
 *      letter (`o` in Latin), and the widest stem bounds the free distance of a pair (step 3).
 *   2. **Scale**, once per size: the x-height, the overshoot of the small-top zone, is rounded up from
 *      three eighths of a pixel and the whole outline's y scale is corrected to put it there (unless
 *      that would move the tallest zone by two pixels). A zone more than three quarters of a pixel
 *      tall is inactive; its overshoot is kept in steps of half a pixel.
 *   3. **Segments**: runs of points whose outgoing vectors are horizontal, linked across a stem to the
 *      opposite segment above or below that scores best (::af_link_score); one whose best is paired
 *      elsewhere is a serif of that best's partner. **Edges**: segments of one direction within a fifth
 *      of the standard width, with the link or serif of their segments.
 *   4. **Fitting**: an edge near a zone is aligned to its fitted position and its stem partner follows
 *      at the scaled width; the first remaining stem is the anchor and stems narrower than a pixel and
 *      a half are centred on a pixel's middle (or a little off it), the rest placed from the anchor;
 *      serifs follow their base within 80/64, and what is left is interpolated or snapped to half pixels.
 *   5. **Points**: those on an edge take its position, the others between edges by their font-unit
 *      distance, and off-curve points and those in a straight run along their contour between the
 *      touched points.
 *
 * Everything is 26.6 and 16.16 integers as FreeType's, so that the rounding agrees. In the light target x is
 * scaled and not moved. Fitting both axes (FreeType's normal target), x is fitted by the same code on the outline
 * turned a quarter, with no zones, the uncorrected scale and the thinnest vertical stem of the standard letter; in
 * both axes a stem's width is snapped (af_snap_width) instead of kept, an edge with a fitted neighbour on one side
 * only moves with it in x, and the origin and advance follow the outermost x edges. Latin, Greek and Cyrillic have zones of their own, found from the face's letters of each;
 * a glyph of any other script, or of one the face has no letters of, is fitted with the Latin ones.
 */

#include "autofit.h"

#include <stdlib.h>
#include <string.h>

#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/metrics.h>
#include "../core/fixed.h"
#include "../outline/outline.h"
#include "../sfnt/sfnt.h"
#include "autofit_scripts.h"

#define AF_ZONES 6
#define AF_DIR_UP 1
#define AF_DIR_DOWN (-1)
#define AF_DIR_LEFT (-2)
#define AF_DIR_RIGHT 2

typedef struct AfZone {
  int32_t ref;      ///< Font units.
  int32_t shoot;
  bool top;
  bool present;
  int32_t ref_fit;  ///< 26.6 at the size.
  int32_t shoot_fit;
  bool active;
  bool covered;     ///< Another zone of its side has its reference inside this one: never active (af_script_build).
} AfZone;

/** What is read from a face's letters of one script: its zones, standard stem width and corrected scale. */
typedef struct AfScript {
  bool present;       ///< The face has letters of the script to take the zones from.
  int32_t yscale;     ///< The scale with the x-height correction.
  int32_t stdw;       ///< The standard horizontal stem width, font units.
  int32_t xstdw;      ///< The standard vertical stem width, font units (for ::GFNT_HINT_MODE_AUTO_XY).
  int32_t widest;     ///< The widest horizontal stem of the standard letter, font units (::af_link_score).
  int32_t xwidest;    ///< The widest vertical one.
  AfZone zones[AF_ZONES];
} AfScript;

enum {
  AF_LATIN, AF_GREEK, AF_CYRILLIC, AF_HEBREW, AF_ARABIC, AF_GEORGIAN, AF_ARMENIAN,
#define AF_X_ENUM(name, standard, t0, t1, t2, t3, t4, r0, r1, r2, r3, r4, r5, r6, r7, r8, r9) AF_GEN_##name,
  AF_GENERATED_SCRIPTS(AF_X_ENUM)
#undef AF_X_ENUM
  AF_SCRIPTS
};

struct GFNT_Autofit {
  const GFNT_Allocator * allocator;
  uint32_t ppem;
  uint16_t upem;
  GFNT_F2Dot14 * coords;
  GFNT_Variation variation;
  int32_t scale;      ///< 26.6 pixels per font unit, 16.16, uncorrected.
  bool xy;            ///< Fit x as well, and snap stem widths (::GFNT_HINT_MODE_AUTO_XY).
  AfScript scripts[AF_SCRIPTS];
  uint8_t * script_of;  ///< The script of each glyph; absent for a face with no cmap letters of another script.
  uint32_t glyph_count;
  /** Per glyph: AF_NONBASE for one FreeType does not fit to the blue zones (a mark or an accent), AF_ADJUST_UP and
   *  AF_ADJUST_DOWN for a letter whose mark is kept a pixel clear of it (af_adjust_marks), AF_NO_DESCENDER for one
   *  fitted without the descender zone; absent when none. */
  uint8_t * nonbase;
};

/**
 * The letters each zone is named for, per script, and the letters the standard stem widths come from: the first the
 * face maps (a mapped glyph with no stems gives none, and there is no next). Read from FreeType: a probe bar on feet,
 * which it pairs with the bar only below the widest standard stem, with the script's letters replaced in halving groups
 * by rings of a thick stroke until the one that moves that switch is found; and the fallback with that letter taken out
 * of the cmap (latin-pairs.ttf without `o` pairs as its box `O` says; with `O` gone too, as with no standard stem).
 */
static const struct {
  const uint32_t * letters[AF_ZONES];
  uint32_t standard[2];
} af_blue_strings[AF_SCRIPTS] = {
  {{U"THEZOCQS", U"HEZLOCUS", U"fijkdbh", U"uvxzoesc", U"nrxzoesc", U"pqgjy"}, {U'o', U'O'}},
  {{U"ΓΒΕΖΘΟΩ", U"ΒΔΖΞΘΟ", U"βθδζλξ", U"αεοσωιπτ", U"αεοσωιπτ", U"βγημρφχψ"}, {U'ο', U'Ο'}},
  {{U"БВЕПЗОСЭ", U"БВЕШЗОСЭ", U"", U"хпншезос", U"хпншезос", U"руф"}, {U'о', U'О'}},
  {{U"אבדהחכםרתמסצ", U"אבדהחכםרתמסצ", U"", U"", U"", U"ךןףץק"}, {U'ם', 0}},
  {{U"اكلطظ", U"ادذ", U"", U"", U"", U"جحخرزصعغ"}, {U'ل', 0}},
  {{U"", U"აზმპსშძხ", U"ზმსქშჩწხ", U"გდევთიოღ", U"", U"ევჟტუფქყ"}, {U'ი', U'ე'}},
  {{U"ԲԴԸԼԿՂՈՊՌՐՒԱԵԺՍՏՕ", U"ԲԴԸԼԿՂՈՊՌՐՒԱԵԺՍՏՕ", U"եէժիխկձհճմնվփ", U"ապոռսւօտ", U"ապոռսւօտ", U"բգդզըթլղշչպջրցքիխկվփ"}, {U'ս', 0}},
#define AF_X_ZONES(name, standard, t0, t1, t2, t3, t4, r0, r1, r2, r3, r4, r5, r6, r7, r8, r9) \
  {{t0, t1, t2, t3, U"", t4}, {standard, 0}},
  AF_GENERATED_SCRIPTS(AF_X_ZONES)
#undef AF_X_ZONES
};
static const bool af_zone_top[AF_ZONES] = {true, false, true, true, false, false};
enum { AF_CAP_TOP, AF_CAP_BOT, AF_F_TOP, AF_SMALL_TOP, AF_SMALL_BOT, AF_DESC };

/** FreeType's rounded multiply of an integer by a 16.16 value. */
static int64_t af_mulfix(int64_t a, int64_t b) {
  int64_t p = a * b;

  return p >= 0 ? (p + 0x8000) >> 16 : -((-p + 0x8000) >> 16);
}

/** a * b / c, rounded to nearest, half away from zero. */
static int64_t af_muldiv(int64_t a, int64_t b, int64_t c) {
  int64_t p = a * b;
  int64_t half = c / 2;

  return p >= 0 ? (p + half) / c : -((-p + half) / c);
}

/** FreeType's rounded 16.16 quotient, half away from zero. */
static int64_t af_divfix(int64_t a, int64_t b) {
  bool negative = false;
  int64_t q;

  if (a < 0) {
    a = -a;
    negative = !negative;
  }
  if (b < 0) {
    b = -b;
    negative = !negative;
  }
  q = ((a << 16) + (b >> 1)) / b;
  return negative ? -q : q;
}

static int64_t af_pixround(int64_t v) {
  return (v + 32) & ~(int64_t)63;
}

/** Half, rounded toward negative infinity. */
static int64_t af_half(int64_t v) {
  return v >= 0 ? v / 2 : -((-v + 1) / 2);
}

static int af_direction(int64_t dx, int64_t dy) {
  int64_t ax = dx < 0 ? -dx : dx;
  int64_t ay = dy < 0 ? -dy : dy;

  if (ax == 0 && ay == 0) {
    return 0;
  }
  if (ax > 14 * ay) {
    return dx > 0 ? AF_DIR_RIGHT : AF_DIR_LEFT;
  }
  if (ay > 14 * ax) {
    return dy > 0 ? AF_DIR_UP : AF_DIR_DOWN;
  }
  return 0;
}

/* ------------------------------------------------------------------------------------------------ */
/* One glyph's points, segments and edges                                                           */
/* ------------------------------------------------------------------------------------------------ */

typedef struct AfSeg {
  int dir;
  size_t first;      ///< Offset into the shared point list.
  size_t count;
  int64_t min_x;
  int64_t max_x;
  int64_t pos;
  bool round;
  bool top;
  /** With AfGlyph::x_axis: its length along its run, 26.6 at AfGlyph::run_scale, from halfway along the leg into
   *  its first point to halfway along the leg out of its last (see af_edges). */
  int64_t runlen;
  bool dead;         ///< Left out of the edges.
  ptrdiff_t link;
  ptrdiff_t serif;
  ptrdiff_t edge;
} AfSeg;

typedef struct AfEdge {
  int64_t fpos;
  int64_t opos;
  int64_t pos;
  bool top;
  bool round;
  bool done;
  bool has_blue;
  bool blue_pulls;   ///< Its zone is a top zone or one fitted at 0, the baseline: see ::af_zone_pull.
  int64_t blue;
  ptrdiff_t link;
  ptrdiff_t serif;
} AfEdge;

typedef struct AfGlyph {
  size_t n;
  size_t contours;
  int64_t * x;
  int64_t * y;
  bool * on;
  int8_t * in_dir;
  int8_t * out_dir;
  size_t * far_prev;  ///< The nearest earlier point on the contour that is not near.
  size_t * far_next;  ///< The nearest later point that is not near.
  size_t * prev;
  size_t * next;
  size_t * first;      ///< First point of each contour.
  size_t * count;      ///< Points in it.
  bool clockwise;
  bool x_axis;         ///< The outline is turned a quarter and its "y" is x (::GFNT_HINT_MODE_AUTO_XY).
  /** With x_axis: the corrected y scale, 16.16, by which the length of a segment along its run is taken. */
  int64_t run_scale;
  bool no_descender;   ///< A letter FreeType fits without the descender zone (see af_no_descender_ranges).
  int64_t up;          ///< Font units per em.
  AfSeg * segs;
  size_t seg_count;
  size_t * seg_points;
  size_t seg_point_count;
  AfEdge * edges;
  size_t edge_count;
  int64_t * out_y;     ///< The hinted y, 26.6.
  bool * touched;
  /** Near the last point before it, along its contour, that is not near its own: weak (see af_weak). */
  bool * near_prev;
  void * block;
} AfGlyph;

static void af_glyph_free(const GFNT_Allocator * a, AfGlyph * g) {
  if (g && g->block) {
    a->free_fn(a->ctx, g->block);
    g->block = NULL;
  }
}

/*
 * The most points of a glyph that is fitted, and how far from the origin they may be in font units.
 *
 * Points, segments and edges are each compared with all the others, so a glyph costs the square of its points; a
 * letter has a few hundred, and a glyph traced from a picture a few thousand. A glyf coordinate has 16 bits, and one
 * that composites have scaled past twice that is no letter; the bound keeps every product here in 64 bits.
 */
#define AF_MAX_POINTS 10000u
#define AF_MAX_COORD ((int64_t)1 << 17)
/** Squares of points that all the letters the scripts are measured by may come to. */
#define AF_MEASURE_BUDGET ((size_t)1 << 29)

/** Whether an outline is one this hinter fits. */
static bool af_fits(const GFNT_Outline * outline) {
  const size_t n = gfnt_outline_point_count(outline);

  if (n > AF_MAX_POINTS) {
    return false;
  }
  for (size_t i = 0; i < n; ++i) {
    GFNT_Point p;
    GFNT_PointTag tag = GFNT_POINT_ON;

    gfnt_outline_point_at(outline, i, &p, &tag);
    if (p.x / 64 >= AF_MAX_COORD || p.x / 64 <= -AF_MAX_COORD || p.y / 64 >= AF_MAX_COORD
        || p.y / 64 <= -AF_MAX_COORD) {
      return false;
    }
  }
  return true;
}

/** Whether a letter is one to measure, and @p budget has room for it, which it then takes. */
static bool af_measurable(const GFNT_Outline * outline, size_t * budget) {
  const size_t n = gfnt_outline_point_count(outline);

  if (!af_fits(outline) || n * n > *budget) {
    return false;
  }
  *budget -= n * n;
  return true;
}

/** Read an outline into a glyph's point arrays, in font units. */
static GFNT_Result af_glyph_load(const GFNT_Allocator * a, const GFNT_Outline * outline, bool rotate, AfGlyph * g) {
  size_t n = gfnt_outline_point_count(outline);
  size_t contours = gfnt_outline_contour_count(outline);
  size_t cap = n ? n : 1u;
  size_t bytes;
  uint8_t * block;
  int64_t area = 0;

  memset(g, 0, sizeof *g);
  g->n = n;
  g->contours = contours;
  bytes = cap * (sizeof(int64_t) * 3u + sizeof(bool) * 3u + sizeof(int8_t) * 2u + sizeof(size_t) * 4u)
      + (contours ? contours : 1u) * sizeof(size_t) * 2u
      + cap * (sizeof(AfSeg) + sizeof(AfEdge)) + (cap * 2u + 4u) * sizeof(size_t) + 64u;
  block = a->calloc_fn(a->ctx, 1, bytes);
  if (!block) {
    return GFNT_ERR_OOM;
  }
  g->block = block;
#define AF_TAKE(field, type, count) \
  do { g->field = (type *)(void *)block; block += (count) * sizeof(type); } while (0)
  /* Largest alignment first. */
  AF_TAKE(segs, AfSeg, cap);
  AF_TAKE(edges, AfEdge, cap);
  AF_TAKE(x, int64_t, cap);
  AF_TAKE(y, int64_t, cap);
  AF_TAKE(out_y, int64_t, cap);
  AF_TAKE(prev, size_t, cap);
  AF_TAKE(far_prev, size_t, cap);
  AF_TAKE(far_next, size_t, cap);
  AF_TAKE(next, size_t, cap);
  AF_TAKE(first, size_t, contours ? contours : 1u);
  AF_TAKE(count, size_t, contours ? contours : 1u);
  AF_TAKE(seg_points, size_t, cap * 2u + 4u);
  AF_TAKE(on, bool, cap);
  AF_TAKE(touched, bool, cap);
  AF_TAKE(near_prev, bool, cap);
  AF_TAKE(in_dir, int8_t, cap);
  AF_TAKE(out_dir, int8_t, cap);
#undef AF_TAKE
  for (size_t c = 0; c < contours; ++c) {
    size_t f = 0;
    size_t len = 0;

    gfnt_outline_contour_at(outline, c, &f, &len);
    g->first[c] = f;
    g->count[c] = len;
    for (size_t i = f; i < f + len; ++i) {
      g->next[i] = i == f + len - 1u ? f : i + 1u;
      g->prev[i] = i == f ? f + len - 1u : i - 1u;
    }
  }
  for (size_t i = 0; i < n; ++i) {
    GFNT_Point p;
    GFNT_PointTag tag = GFNT_POINT_ON;

    gfnt_outline_point_at(outline, i, &p, &tag);
    // The outline is 26.6 of a font unit; the hinter works in whole units.
    g->x[i] = ((int64_t)p.x + 32) >> 6;
    g->y[i] = ((int64_t)p.y + 32) >> 6;
    if (rotate) {
      // A quarter turn, which keeps the contours' orientation: the y code then fits what was x.
      int64_t t = g->x[i];

      g->x[i] = -g->y[i];
      g->y[i] = t;
    }
    g->on[i] = tag == GFNT_POINT_ON;
  }
  for (size_t i = 0; i < n; ++i) {
    size_t j = g->next[i];
    size_t k = g->prev[i];

    g->out_dir[i] = (int8_t)af_direction(g->x[j] - g->x[i], g->y[j] - g->y[i]);
    g->in_dir[i] = (int8_t)af_direction(g->x[i] - g->x[k], g->y[i] - g->y[k]);
    area += g->x[i] * g->y[j] - g->x[j] * g->y[i];
  }
  g->clockwise = area < 0;
  return GFNT_OK;
}

static bool af_horizontal(int d) {
  return d == AF_DIR_LEFT || d == AF_DIR_RIGHT;
}

/** Horizontal segments: maximal runs of consecutive points whose outgoing vector has one horizontal direction, of any
 *  length. A run whose points are all near each other has none (its vectors are taken past them), and in x the length
 *  decides in af_edges: in FreeType's light target a plateau 9 units long between two legs at 1000 per em, the near
 *  distance, is already a segment at every size from 9 to 32 px and with legs of any slope, as is a tip of 9 units,
 *  flat or round. */
/* Two points are near each other when their coordinates differ by less than this many 2048ths of an em in all, the
 * two differences added, in whole font units. The direction of a vector that ends on a near point is taken to the
 * point after it, a flat run goes across them, and a point near the one before it is weak. Measured with the crotch of
 * Liberation Sans y, whose off-curve point before the vertex FreeType skips when it is |dx| + |dy| = 19 units away and
 * not at 20 (2048 units), at 8 and not 9 (1000 units), at every size and in every direction tried. */
#define AF_NEAR_NUM 20
#define AF_NEAR_DEN 2048

/** Whether a vector is shorter than the near limit. */
static bool af_near(int64_t dx, int64_t dy, int64_t up) {
  int64_t ax = dx < 0 ? -dx : dx;
  int64_t ay = dy < 0 ? -dy : dy;

  return ax + ay < up * AF_NEAR_NUM / AF_NEAR_DEN;
}

/** The first point after p, along its contour, that is not near it; the next one when every other point is. */
static size_t af_reach(const AfGlyph * g, size_t p, int64_t up) {
  size_t j = g->next[p];
  size_t guard = 0;

  while (j != p && guard++ < g->n) {
    int64_t dx = g->x[j] - g->x[p];
    int64_t dy = g->y[j] - g->y[p];

    if (!af_near(dx, dy, up)) {
      return j;
    }
    j = g->next[j];
  }
  return g->next[p];
}

/** Directions seen past points that sit very close to each other: a point's vectors reach the nearest point that is not near. */
static void af_near_directions(AfGlyph * g, int64_t up) {
  for (size_t i = 0; i < g->n; ++i) {
    size_t j = af_reach(g, i, up);
    size_t k = g->prev[i];
    size_t guard = 0;

    while (k != i && guard++ < g->n) {
      if (!af_near(g->x[i] - g->x[k], g->y[i] - g->y[k], up)) {
        break;
      }
      k = g->prev[k];
    }
    g->far_next[i] = j;
    g->far_prev[i] = k;
    g->out_dir[i] = (int8_t)af_direction(g->x[j] - g->x[i], g->y[j] - g->y[i]);
    g->in_dir[i] = (int8_t)af_direction(g->x[i] - g->x[k], g->y[i] - g->y[k]);
  }
}

static void af_segments(AfGlyph * g, int64_t up) {
  g->up = up;
  af_near_directions(g, up);
  // A run of points near each other is measured from the point it starts at: Liberation Sans p's stem joins the bowl
  // through three points 19 and 4 units apart, and only the middle one is near (the third is 23 from the first). A
  // point near the one its run starts at has no vector of its own: it takes that point's, which reaches past the run.
  // So a corner whose next point is near is no end of a segment when the vector from the run's start is not straight
  // (a slab end 36 units tall followed by a point 4 to 8 units along the slab top at 1000 per em: (4, -36) is no
  // vertical, (2, -36) is, and from 9 units the point is no longer near), and a round tip reached through near points
  // (Nimbus Roman v) is no segment while the same tip run the other way, or reached without them, is one.
  for (size_t c = 0; c < g->contours; ++c) {
    size_t start = g->first[c];
    size_t n = g->count[c];
    size_t anchor = start + (n ? n - 1u : 0u);

    for (size_t k = 0; k < n; ++k) {
      size_t i = start + k;

      g->near_prev[i] = k > 0 && af_near(g->x[i] - g->x[anchor], g->y[i] - g->y[anchor], up);
      if (k == 0) {
        g->near_prev[i] = af_near(g->x[i] - g->x[g->prev[i]], g->y[i] - g->y[g->prev[i]], up);
      }
      if (!g->near_prev[i]) {
        anchor = i;
      }
      else if (k > 0) {
        g->out_dir[i] = g->out_dir[anchor];
      }
    }
  }
  // A point's incoming direction is its predecessor's outgoing one, so a point after a near one sees the vector that
  // point took from its run's start: Nimbus Roman s's bottom stroke has a near pair before an on-curve point with a
  // horizontal tangent, and that point is strong in FreeType (between the x edges at 12, 17 and 24 px, its in vector
  // being the pair's diagonal), while the same tangent point at its top, reached without near points, is weak.
  for (size_t i = 0; i < g->n; ++i) {
    g->in_dir[i] = g->out_dir[g->prev[i]];
  }
  g->seg_count = 0;
  g->seg_point_count = 0;
  for (size_t c = 0; c < g->contours; ++c) {
    size_t start = g->first[c];
    size_t n = g->count[c];
    size_t begin = n;
    size_t count = 0;

    for (size_t k = 0; k < n; ++k) {
      size_t i = start + k;

      if (af_horizontal(g->out_dir[i]) && g->out_dir[g->prev[i]] != g->out_dir[i]) {
        begin = k;
        break;
      }
    }
    if (n == 0 || begin == n) {
      continue;
    }
    if (af_horizontal(g->out_dir[start]) && g->out_dir[g->prev[start]] == g->out_dir[start]) {
      // The contour starts inside a run: begin at that run's first point, so that it is the contour's first segment
      // and an edge it shares takes its position from it (Liberation Sans a's bowl bottom, at -20 across the first
      // point, before its tail's at -10: the stem on that edge is FreeType's height only from -20).
      size_t k = n - 1u;

      while (k > begin && g->out_dir[start + k] == g->out_dir[start] && g->out_dir[start + k - 1u] == g->out_dir[start]) {
        --k;
      }
      begin = k;
    }
    while (count < n) {
      size_t i = start + (begin + count) % n;

      if (af_horizontal(g->out_dir[i])) {
        int d = g->out_dir[i];
        AfSeg * s = &g->segs[g->seg_count];
        size_t m = count + 1u;
        int64_t min_y;
        int64_t max_y;
        int64_t min_x;
        int64_t max_x;

        size_t at = i;

        s->first = g->seg_point_count;
        g->seg_points[g->seg_point_count++] = i;
        for (;;) {
          size_t reach = af_reach(g, at, up);

          while (at != reach && m < n) {
            at = g->next[at];
            g->seg_points[g->seg_point_count++] = at;
            ++m;
          }
          if (m >= n || g->out_dir[at] != d) {
            break;
          }
        }
        s->count = g->seg_point_count - s->first;
        min_y = max_y = g->y[g->seg_points[s->first]];
        min_x = max_x = g->x[g->seg_points[s->first]];
        for (size_t k = 1; k < s->count; ++k) {
          size_t p = g->seg_points[s->first + k];

          min_y = g->y[p] < min_y ? g->y[p] : min_y;
          max_y = g->y[p] > max_y ? g->y[p] : max_y;
          min_x = g->x[p] < min_x ? g->x[p] : min_x;
          max_x = g->x[p] > max_x ? g->x[p] : max_x;
        }
        s->runlen = 0;
        if (g->x_axis) {
          size_t first = g->seg_points[s->first];
          size_t last = g->seg_points[s->first + s->count - 1u];
          int64_t in = g->x[first] - g->x[g->prev[first]];
          int64_t out = g->x[g->next[last]] - g->x[last];

          s->runlen = af_mulfix(2 * (max_x - min_x) + (in < 0 ? -in : in) + (out < 0 ? -out : out), g->run_scale) / 2;
        }
        s->dead = false;
        s->dir = d;
        s->pos = af_half(min_y + max_y);
        s->min_x = min_x;
        s->max_x = max_x;
        // Round when it starts or ends off the curve, unless its on-curve points span a fourteenth of an em or more,
        // as a zone letter's extreme (af_letter_extreme): a serif stem's side that runs from its bracket's control
        // point up the stem (Nimbus Roman Bold N's thin stem, 402 units of on-curve points) is flat, and keeps the
        // least width of 56/64 where a round one is given 64. The fourteenth is whole units: at 1000 per em a run of 71
        // is flat and 70 round (a stem side starting at a control point, 28 and 36 px).
        s->round = !g->on[g->seg_points[s->first]] || !g->on[g->seg_points[s->first + s->count - 1u]];
        if (s->round) {
          bool any_on = false;
          int64_t on_min = 0;
          int64_t on_max = 0;

          for (size_t k = 0; k < s->count; ++k) {
            size_t p = g->seg_points[s->first + k];

            if (g->on[p]) {
              on_min = !any_on || g->x[p] < on_min ? g->x[p] : on_min;
              on_max = !any_on || g->x[p] > on_max ? g->x[p] : on_max;
              any_on = true;
            }
          }
          s->round = !(any_on && on_max - on_min >= up / 14);
        }
        s->top = (d == AF_DIR_RIGHT) == g->clockwise;
        s->link = -1;
        s->serif = -1;
        s->edge = -1;
        g->seg_count += 1u;
        count = m;
      }
      else {
        count += 1u;
      }
    }
  }
}

/**
 * The score of a pair of segments that could be a stem, lower is better: a demerit for their distance @p dist and
 * one for their overlap @p overlap, font units. Against the widest stem of the standard letter @p maxw the distance
 * costs nothing up to it and the square of the excess beyond it (in 1024ths of @p maxw, over 3000); the overlap costs
 * 6000/2048 em over it. A pair scoring 32000 or more is no candidate.
 *
 * Measured with a bar resting on a long bottom whose ends are feet of another height (a foot 10 units up, its top W
 * units long, the bar's T): FreeType pairs the bottom with the bar, whatever the feet, until T passes 75 units for W =
 * 100, 83 for W = 50 and 67 for W = 200, with a standard of 60 - where the excess's square equals the difference of the
 * two overlaps' costs (75.5, 83.5, 67.1) - and with the standard letter's strokes 60 and 90, or 60 and 120, either way
 * up, at 114 and 152 (113.3, 151): the widest stroke. A capital O or a digit 0 of another width changes nothing. The
 * cap is the 32000: a stem top 633 units above a bar, against a standard of 60, still lands on it as a serif, and 634
 * does not, for standards from 30 to 96, at every size and any overlap (`autohint_probe.py` L shapes).
 *
 * While the standard width is itself measured (@p maxw 0) the distance is scored in proportion, 3000 per em, and the
 * score is in 16.16.
 */
static int64_t af_link_score(int64_t dist, int64_t overlap, int64_t up, int64_t maxw) {
  int64_t demerit;

  if (maxw <= 0) {
    return dist + 6000 * up / 2048 / overlap;
  }
  demerit = (dist << 10) / maxw - 1024;
  if (demerit > 10000) {
    demerit = 32000;
  }
  else if (demerit > 0) {
    demerit = demerit * demerit / 3000;
  }
  else {
    demerit = 0;
  }
  return demerit + 6000 * up / 2048 / overlap;
}

/**
 * Pair each segment with the best one facing it (::af_link_score, with the widest stem of the standard letter @p maxw;
 * 0 while the standard width is itself being measured). A segment whose best is paired with another is a serif, and
 * its serif is that other: the segment it would have paired with's own partner. A foot whose top lies under a bar's,
 * both on one bottom, is a serif of the bar's top and is placed from it (the bar 40 units tall, the foot's top 10 to
 * 30 up: FreeType keeps the foot that many units under the bar's fitted top, at 20, 28 and 36 px, on the baseline or
 * off it). Taken in order, so that a segment whose best has already given up its own link is no serif.
 */
static void af_link_segments(AfGlyph * g, int64_t up, int64_t maxw) {
  for (size_t i = 0; i < g->seg_count; ++i) {
    g->segs[i].link = -1;
    g->segs[i].serif = -1;
  }
  for (int pass = 0; pass < 2; ++pass) {
    // Pass 0: from each bottom edge up to a top edge; pass 1: from each top edge down to a bottom one.
    for (size_t i = 0; i < g->seg_count; ++i) {
      AfSeg * a = &g->segs[i];
      ptrdiff_t best = -1;
      int64_t best_score = 0;

      if ((pass == 0) == a->top) {
        continue;
      }
      for (size_t j = 0; j < g->seg_count; ++j) {
        const AfSeg * b = &g->segs[j];
        int64_t lo;
        int64_t hi;
        int64_t overlap;
        int64_t dist;
        int64_t score;

        if (pass == 0 ? (!b->top || b->pos <= a->pos) : (b->top || b->pos >= a->pos)) {
          continue;
        }
        lo = a->min_x > b->min_x ? a->min_x : b->min_x;
        hi = a->max_x < b->max_x ? a->max_x : b->max_x;
        overlap = hi - lo;
        if (overlap * 2048 < 12 * up) {
          continue;
        }
        dist = pass == 0 ? b->pos - a->pos : a->pos - b->pos;
        score = af_link_score(dist, overlap, up, maxw);
        if (score >= 32000) {
          continue;
        }
        if (best < 0 || score < best_score) {
          best = (ptrdiff_t)j;
          best_score = score;
        }
      }
      a->link = best;
    }
  }
  for (size_t i = 0; i < g->seg_count; ++i) {
    AfSeg * s = &g->segs[i];

    if (s->link >= 0 && g->segs[s->link].link != (ptrdiff_t)i) {
      s->serif = g->segs[s->link].link;
      s->link = -1;
    }
  }
}

/** Group segments into edges. @return the number of edges. */
static void af_edges(AfGlyph * g, int64_t yscale, int64_t stdw) {
  // A segment joins an edge less than a fifth of the standard width away, at most a quarter pixel, measured in font
  // units: the limit is scaled, capped and scaled back, and the distance is not rounded to the pixel grid. C059's п
  // has its bar's underside at 422 and the flags beside it at 429, a standard width of 43: 7 units is under the limit
  // of 8 (5/64 at 11 px, back in units), though both 7 and the limit scale to 5/64, which the rounded comparison took
  // as apart.
  int64_t threshold = af_mulfix(stdw / 5, yscale);

  if (threshold > 16) {
    threshold = 16;
  }
  threshold = yscale ? af_divfix(threshold, yscale) : 0;
  g->edge_count = 0;
  // In x a segment under a pixel long (AfSeg::runlen) is left out, round or flat. The length is taken on the scaled
  // outline, with the corrected y scale, and reaches halfway along the leg into the segment's first point and halfway
  // along the leg out of its last, whatever those legs are: in FreeType's fitting a serif's round end 26 units tall
  // between legs of 12 and 13 at 1000 per em is an edge from 26 px, a flat one 40 tall above a diagonal 100 tall from
  // 12 px. Measured on generated shapes, each varying one thing: the segment's height at every size from 8 to 40 px
  // (each switches where its length passes 64/64, and only with the corrected scale), the leg on either side (0 to
  // 160 units tall, on-curve or not: each moves the switch by half its height, a square corner by nothing), the
  // segment's place in the glyph (no effect, so the y fitting plays no part), and flat against round (the same).
  for (size_t i = 0; i < g->seg_count; ++i) {
    AfSeg * s = &g->segs[i];

    s->dead = g->x_axis && s->runlen < 64;
    s->edge = -1;
  }
  // The segments that start edges first. Then a serif segment under a pixel and a half by the same measure starts
  // none: E's and r's arm ends of that size move with what is around them rather than as edges (a stem with an arm 30
  // to 150 units thick along its top, at two heights, 11 to 32 px: an edge from 96/64 of the scaled length; with the
  // arm end bevelled, each leg counts half as above). It joins an edge only at that edge's very
  // position (a serif И's stem side above the diagonal, on the stem's own edge); a lone segment, with no stem to be
  // a serif of, is an edge as before (c's terminal).
  for (int pass = 0; pass < 2; ++pass) {
    for (size_t i = 0; i < g->seg_count; ++i) {
      AfSeg * s = &g->segs[i];
      ptrdiff_t found = -1;
      bool joins = g->x_axis && s->link < 0 && s->serif >= 0 && s->runlen < 96;

      if (s->dead || joins != (pass == 1)) {
        continue;
      }
      for (size_t e = 0; e < g->edge_count; ++e) {
        int64_t d = g->edges[e].fpos - s->pos;

        if (g->edges[e].top == s->top && (joins ? d == 0 : (d < 0 ? -d : d) < threshold)) {
          found = (ptrdiff_t)e;
          break;
        }
      }
      if (found >= 0) {
        s->edge = found;
        continue;
      }
      if (joins) {
        s->dead = true;
        continue;
      }
      {
        // Insert in order of position, after any edge at the same one.
        size_t at = g->edge_count;

        while (at > 0 && g->edges[at - 1u].fpos > s->pos) {
          --at;
        }
        memmove(&g->edges[at + 1u], &g->edges[at], (g->edge_count - at) * sizeof g->edges[0]);
        for (size_t k = 0; k < g->seg_count; ++k) {
          if (g->segs[k].edge >= (ptrdiff_t)at) {
            g->segs[k].edge += 1;
          }
        }
        memset(&g->edges[at], 0, sizeof g->edges[0]);
        g->edges[at].fpos = s->pos;
        g->edges[at].top = s->top;
        g->edges[at].link = -1;
        g->edges[at].serif = -1;
        s->edge = (ptrdiff_t)at;
        g->edge_count += 1u;
      }
    }
  }
  for (size_t e = 0; e < g->edge_count; ++e) {
    size_t rounds = 0;
    size_t total = 0;
    AfEdge * ed = &g->edges[e];

    for (size_t i = 0; i < g->seg_count; ++i) {
      if (g->segs[i].edge == (ptrdiff_t)e) {
        total += 1u;
        rounds += g->segs[i].round ? 1u : 0u;
      }
    }
    ed->round = rounds > 0 && rounds >= total - rounds;
    for (size_t i = 0; i < g->seg_count; ++i) {
      const AfSeg * s = &g->segs[i];
      bool serif;
      const AfSeg * other;
      ptrdiff_t edge2;

      if (s->edge != (ptrdiff_t)e) {
        continue;
      }
      serif = s->serif >= 0 && g->segs[s->serif].edge >= 0 && g->segs[s->serif].edge != (ptrdiff_t)e;
      if (!((s->link >= 0 && g->segs[s->link].edge >= 0) || serif)) {
        continue;
      }
      other = &g->segs[serif ? s->serif : s->link];
      edge2 = serif ? ed->serif : ed->link;
      if (edge2 >= 0) {
        int64_t sd = s->pos - other->pos;
        int64_t ed2 = ed->fpos - g->edges[edge2].fpos;

        if ((sd < 0 ? -sd : sd) < (ed2 < 0 ? -ed2 : ed2)) {
          edge2 = other->edge;
        }
      }
      else {
        edge2 = other->edge;
      }
      if (serif) {
        ed->serif = edge2;
      }
      else {
        ed->link = edge2;
      }
    }
    if (ed->serif >= 0 && ed->link >= 0) {
      ed->serif = -1;
    }
  }
}

/** Off the curve, or on it with the same direction in and out. */
static bool af_weak(const AfGlyph * g, size_t i) {
  if (!g->on[i]) {
    return true;
  }
  // A point near the one before it, on the curve or off it, is weak: the vertex of Liberation Sans y's crotch, an
  // off-curve point 13 units before it, is interpolated along the contour, not between edges.
  if (g->near_prev[i]) {
    return true;
  }
  if (g->in_dir[i] == g->out_dir[i] && g->out_dir[i] != 0) {
    return true;
  }
  if (g->in_dir[i] == 0 && g->out_dir[i] == 0) {
    // The first point of a contour has no incoming vector for FreeType's corner test, so a corner there is
    // always weak, however sharp it is (the apex of the counter of an A that starts a contour).
    for (size_t c = 0; c < g->contours; ++c) {
      if (g->first[c] == i && g->count[c] > 0) {
        return true;
      }
    }
    // Two diagonals: weak when they lie in one quadrant (neither coordinate changes sign at the point), however
    // sharp the turn; strong when the contour turns back in x or in y there. Measured by making one such point at a
    // time weak or strong over ten faces and keeping what FreeType's y for that point agreed with: a corner of a
    // serif bracket turning 70 degrees (Liberation Serif T, E, F) is weak, as is every corner between two diagonals
    // that keep their quadrant; the arm junctions of Liberation Sans К and Ж, which turn back in y, are strong
    // though only a short leg makes them. The flat test it replaces (the two legs no more than 1/16 longer than
    // their chord) took the bracket corners as strong and the junctions as weak.
    size_t p = g->far_prev[i];
    size_t n = g->far_next[i];
    int64_t ix = g->x[i] - g->x[p];
    int64_t iy = g->y[i] - g->y[p];
    int64_t ox = g->x[n] - g->x[i];
    int64_t oy = g->y[n] - g->y[i];

    return (ix < 0) == (ox < 0) && (iy < 0) == (oy < 0);
  }
  return false;
}

/* ------------------------------------------------------------------------------------------------ */
/* The face's zones and the scale                                                                   */
/* ------------------------------------------------------------------------------------------------ */

static int af_compare_int(const void * a, const void * b) {
  const int32_t * pa = a;
  const int32_t * pb = b;
  int32_t x = pa[0];
  int32_t y = pb[0];

  return x < y ? -1 : x > y ? 1 : 0;
}

/**
 * Whether point @p q joins the run at a letter's extreme @p y: its depth past the extreme is at most a twentieth of
 * its horizontal distance from @p xf, the x of the run's first point at the extreme's height, or 5/2048 em at any
 * distance. Measured on a letter whose top is a run (off, on, off) followed by an on-curve point w further and d
 * below, through the zone FreeType builds from it: at 2048 per em, d up to 18, 20, 23, 28, 33 and 38 joins the run
 * at distances 360, 412, 460, 560, 660 and 760, and 5 (not 6) before the run at distances 0 and 52.
 */
static bool af_run_joins(const AfGlyph * g, size_t q, int64_t y, int64_t xf, bool top, int64_t up) {
  int64_t depth = top ? y - g->y[q] : g->y[q] - y;
  int64_t dx = g->x[q] - xf;

  dx = dx < 0 ? -dx : dx;
  return depth >= 0 && (20 * depth <= dx || depth * 2048 <= 5 * up);
}

/**
 * The extreme of a letter, in font units, and whether it is round. false when the face has no such glyph, and also,
 * with @p oom set, when there was no memory to read it.
 *
 * The extreme's run is the points at its height next to it along the contour, widened by the points that join it
 * (af_run_joins). It is flat when its on-curve points span a fourteenth of an em or more (Liberation Sans Bold f's
 * top, an off/on/off run and an on-curve point 16 below and 178 along, is flat; DejaVu Sans j's foot, two on-curve
 * points 70 apart between curves, is round), and otherwise round when it holds an off-curve point. Read per letter
 * from FreeType's zones in ten faces (each other letter of the zone made a box just inside the letter's extreme, so
 * the zone FreeType builds says flat or round): 1134 of 1137 letters.
 */
static bool af_letter_extreme(const GFNT_Face * face, const GFNT_Variation * variation, uint32_t cp, bool top,
    int64_t up, int32_t * out_y, bool * out_round, size_t * budget, bool * oom) {
  uint32_t glyph = 0;
  GFNT_Outline * outline = NULL;
  AfGlyph g;
  const GFNT_Allocator * a = face->allocator;
  bool found = false;

  if (gfnt_face_glyph_in_file(face, cp, &glyph, NULL) != GFNT_OK || glyph == 0) {
    return false;
  }
  GFNT_Result loaded = gfnt_face_glyph_outline(face, glyph, variation, NULL, &outline, NULL);

  if (loaded != GFNT_OK) {
    *oom = *oom || loaded == GFNT_ERR_OOM;
    return false;
  }
  if (!af_measurable(outline, budget)) {
    gfnt_outline_destroy(outline);
    return false;
  }
  loaded = af_glyph_load(a, outline, false, &g);
  *oom = *oom || loaded == GFNT_ERR_OOM;
  if (loaded == GFNT_OK && g.n > 0) {
    size_t best = 0;

    for (size_t i = 1; i < g.n; ++i) {
      if (top ? g.y[i] > g.y[best] : g.y[i] < g.y[best]) {
        best = i;
      }
    }
    {
      int64_t y = g.y[best];
      size_t len = 1;
      size_t cn = 0;
      size_t a = best;
      size_t b = best;
      int64_t xf;
      int64_t min_x = 0;
      int64_t max_x = 0;
      bool any_on = false;
      bool any_off = false;

      for (size_t c = 0; c < g.contours; ++c) {
        if (best >= g.first[c] && best < g.first[c] + g.count[c]) {
          cn = g.count[c];
        }
      }
      while (len < cn && g.y[g.prev[a]] == y) {
        a = g.prev[a];
        ++len;
      }
      while (len < cn && g.y[g.next[b]] == y) {
        b = g.next[b];
        ++len;
      }
      xf = g.x[a];
      while (len < cn && af_run_joins(&g, g.prev[a], y, xf, top, up)) {
        a = g.prev[a];
        ++len;
      }
      while (len < cn && af_run_joins(&g, g.next[b], y, xf, top, up)) {
        b = g.next[b];
        ++len;
      }
      for (size_t p = a, k = 0; k < len; p = g.next[p], ++k) {
        if (!g.on[p]) {
          any_off = true;
        }
        else if (!any_on) {
          min_x = max_x = g.x[p];
          any_on = true;
        }
        else {
          min_x = g.x[p] < min_x ? g.x[p] : min_x;
          max_x = g.x[p] > max_x ? g.x[p] : max_x;
        }
      }
      *out_y = (int32_t)y;
      *out_round = any_off && !(any_on && max_x - min_x >= up / 14);
    }
    found = true;
  }
  af_glyph_free(a, &g);
  gfnt_outline_destroy(outline);
  return found;
}

/** The thinnest horizontal stem (or, with @p rotate, vertical stem) of a script's standard letter (`o` in Latin), font
 *  units, and in @p widest the widest; 0 when the face has none. */
static int32_t af_standard_width(const GFNT_Face * face, const GFNT_Variation * variation, int64_t up, uint32_t cp,
    bool rotate, int32_t * widest, size_t * budget, bool * oom) {
  uint32_t glyph = 0;
  GFNT_Outline * outline = NULL;
  AfGlyph g;
  int32_t best = 0;

  *widest = 0;
  if (gfnt_face_glyph_in_file(face, cp, &glyph, NULL) != GFNT_OK || glyph == 0) {
    return 0;
  }
  GFNT_Result loaded = gfnt_face_glyph_outline(face, glyph, variation, NULL, &outline, NULL);

  if (loaded != GFNT_OK) {
    *oom = *oom || loaded == GFNT_ERR_OOM;
    return 0;
  }
  if (!af_measurable(outline, budget)) {
    gfnt_outline_destroy(outline);
    return 0;
  }
  loaded = af_glyph_load(face->allocator, outline, rotate, &g);
  *oom = *oom || loaded == GFNT_ERR_OOM;
  if (loaded == GFNT_OK) {
    af_segments(&g, up);
    af_link_segments(&g, up, 0);
    for (size_t i = 0; i < g.seg_count; ++i) {
      if (g.segs[i].link >= 0) {
        int64_t d = g.segs[i].pos - g.segs[g.segs[i].link].pos;

        d = d < 0 ? -d : d;
        if (best == 0 || d < best) {
          best = (int32_t)d;
        }
        if (d > *widest) {
          *widest = (int32_t)d;
        }
      }
    }
  }
  af_glyph_free(face->allocator, &g);
  gfnt_outline_destroy(outline);
  return best;
}

/** A zone's fits at a scale: the reference on a pixel and the overshoot in steps of half a pixel. */
static void af_zone_fit(AfZone * z, int64_t yscale) {
  int64_t dist = af_mulfix((int64_t)z->ref - z->shoot, yscale);
  int64_t delta2;

  z->active = !z->covered && dist <= 48 && dist >= -48;
  if (!z->active) {
    return;
  }
  delta2 = af_mulfix((int64_t)z->shoot - z->ref, yscale);
  delta2 = delta2 < 0 ? -delta2 : delta2;
  if (delta2 < 32) {
    delta2 = 0;
  }
  else if (delta2 < 64) {
    delta2 = 32 + (((delta2 - 32) + 16) & ~(int64_t)31);
  }
  else {
    delta2 = af_pixround(delta2);
  }
  z->ref_fit = (int32_t)af_pixround(af_mulfix(z->ref, yscale));
  z->shoot_fit = (int32_t)(z->shoot > z->ref ? z->ref_fit + delta2 : z->ref_fit - delta2);
}

bool gfnt_autofit_applies(const GFNT_Face * face) {
  int p = face ? (int)gfnt_sfnt_producer(face) : (int)GFNT_PRODUCER_NONE;

  return p == GFNT_PRODUCER_GLYF || p == GFNT_PRODUCER_CFF || p == GFNT_PRODUCER_CFF2 || p == GFNT_PRODUCER_TYPE1;
}

/** One script's zones, standard stem width and corrected scale, from the face's letters of it. */
static void af_script_build(const GFNT_Face * face, GFNT_Autofit * af, int sc, int64_t scale, size_t * budget, bool * oom) {
  AfScript * script = &af->scripts[sc];
  const GFNT_Variation * variation = af->variation.count ? &af->variation : NULL;
  int64_t scaled;
  int64_t fitted;

  script->yscale = (int32_t)scale;
  for (int z = 0; z < AF_ZONES; ++z) {
    int32_t flats[64];
    int32_t rounds[64];
    size_t nf = 0;
    size_t nr = 0;

    for (const uint32_t * c = af_blue_strings[sc].letters[z]; *c; ++c) {
      int32_t y = 0;
      bool is_round = false;

      if (!af_letter_extreme(face, variation, *c, af_zone_top[z], af->upem, &y, &is_round, budget, oom)) {
        continue;
      }
      if (is_round && nr < 64u) {
        rounds[nr++] = y;
      }
      else if (!is_round && nf < 64u) {
        flats[nf++] = y;
      }
    }
    script->zones[z].top = af_zone_top[z];
    if (nf == 0 && nr == 0) {
      continue;
    }
    qsort(flats, nf, sizeof flats[0], af_compare_int);
    qsort(rounds, nr, sizeof rounds[0], af_compare_int);
    script->zones[z].present = true;
    script->present = true;
    script->zones[z].ref = nf ? flats[nf / 2u] : rounds[nr / 2u];
    script->zones[z].shoot = nr ? rounds[nr / 2u] : flats[nf / 2u];
    // An overshoot on the wrong side of its flat (a round top below the flat ones) is no overshoot: both
    // go to the middle.
    if (script->zones[z].shoot != script->zones[z].ref
        && ((script->zones[z].shoot > script->zones[z].ref) != af_zone_top[z])) {
      script->zones[z].ref = script->zones[z].shoot = (int32_t)(((int64_t)script->zones[z].ref + script->zones[z].shoot) / 2);
    }
  }
  // A zone that holds another zone's reference fits nothing. In DejaVu Sans the Greek capital bottom runs from 0 down
  // to Θ's overshoot at -29, where the small letters' bottom zone is: FreeType fits a flat edge 4 to 24 units under the
  // baseline to that zone (-64 at 36 px), as if the capital zone were not there. Measured on DejaVu Sans with the capital
  // bottom kept at (0, -29) and the small bottom's letters made flat at a chosen height: at -25, -27 and -29 the capital
  // zone is off, at -31 and -33 it is on. The interval is open at the reference (Latin's two baseline zones, both with
  // their reference at 0, stay on) and closed at the overshoot; a top zone is the same upside down (C059's capital top,
  // 722 to 737, holds the ascender zone's 726).
  for (int b = 0; b < AF_ZONES; ++b) {
    AfZone * zb = &script->zones[b];

    zb->covered = false;
    for (int a = 0; a < AF_ZONES && zb->present; ++a) {
      const AfZone * za = &script->zones[a];

      if (a != b && za->present && za->top == zb->top
          && (zb->top ? zb->ref < za->ref && za->ref <= zb->shoot : zb->shoot <= za->ref && za->ref < zb->ref)) {
        zb->covered = true;
      }
    }
  }
  uint32_t standard = af_blue_strings[sc].standard[0];
  uint32_t mapped = 0;

  if (standard && af_blue_strings[sc].standard[1]
      && (gfnt_face_glyph_in_file(face, standard, &mapped, NULL) != GFNT_OK || mapped == 0)) {
    standard = af_blue_strings[sc].standard[1];
  }
  script->stdw = af_standard_width(face, variation, af->upem, standard, false, &script->widest, budget, oom);
  if (script->stdw == 0) {
    script->stdw = 50 * af->upem / 2048;
  }
  script->xstdw = af_standard_width(face, variation, af->upem, standard, true, &script->xwidest, budget, oom);
  if (script->xstdw == 0) {
    script->xstdw = 50 * af->upem / 2048;
  }
  if (script->zones[AF_SMALL_TOP].present) {
    int64_t tallest = 0;

    scaled = af_mulfix(script->zones[AF_SMALL_TOP].shoot, scale);
    fitted = (scaled + 40) & ~(int64_t)63;
    if (scaled != 0 && scaled != fitted) {
      int64_t corrected = af_muldiv(scale, fitted, scaled);

      for (int z = 0; z < AF_ZONES; ++z) {
        int64_t r = script->zones[z].ref < 0 ? -(int64_t)script->zones[z].ref : script->zones[z].ref;
        int64_t s = script->zones[z].shoot < 0 ? -(int64_t)script->zones[z].shoot : script->zones[z].shoot;

        if (script->zones[z].present) {
          tallest = r > tallest ? r : tallest;
          tallest = s > tallest ? s : tallest;
        }
      }
      {
        int64_t moved = af_mulfix(tallest, corrected) - af_mulfix(tallest, scale);

        if ((moved < 0 ? -moved : moved) < 128) {
          script->yscale = (int32_t)corrected;
        }
      }
    }
  }
  for (int z = 0; z < AF_ZONES; ++z) {
    if (script->zones[z].present) {
      af_zone_fit(&script->zones[z], script->yscale);
    }
  }
}

/** The code points a script's letters are looked up from, as inclusive pairs; Latin is the default. */
static const uint32_t af_ranges[AF_SCRIPTS][10] = {
  {0x20, 0x7E, 0xA0, 0x24F, 0x1E00, 0x1EFF, 0x2C60, 0x2C7F, 0xA720, 0xA7FF},
  {0x370, 0x3FF, 0x1F00, 0x1FFF, 0, 0, 0, 0, 0, 0},
  {0x400, 0x52F, 0x1C80, 0x1C8F, 0x2DE0, 0x2DFF, 0xA640, 0xA69F, 0, 0},
  {0x590, 0x5FF, 0xFB1D, 0xFB4F, 0, 0, 0, 0, 0, 0},
  {0x600, 0x6FF, 0x750, 0x77F, 0xFB50, 0xFDFF, 0xFE70, 0xFEFF, 0, 0},
  {0x10D0, 0x10FF, 0x1C90, 0x1CBF, 0x2D00, 0x2D2F, 0, 0, 0, 0},
  {0x530, 0x58F, 0xFB13, 0xFB17, 0, 0, 0, 0, 0, 0},
#define AF_X_RANGES(name, standard, t0, t1, t2, t3, t4, r0, r1, r2, r3, r4, r5, r6, r7, r8, r9) \
  {r0, r1, r2, r3, r4, r5, r6, r7, r8, r9},
  AF_GENERATED_SCRIPTS(AF_X_RANGES)
#undef AF_X_RANGES
};

/** Which glyphs belong to which script: the first script whose range reaches the glyph through the cmap. */
static GFNT_Result af_script_map(const GFNT_Face * face, GFNT_Autofit * af) {
  size_t count = 0;
  const GFNT_Allocator * a = face->allocator;

  bool any = false;

  for (int sc = AF_GREEK; sc < AF_SCRIPTS; ++sc) {
    any = any || af->scripts[sc].present;
  }
  if (!any) {
    return GFNT_OK;
  }
  if (gfnt_face_num_glyphs(face, &count, NULL) != GFNT_OK || count == 0) {
    return GFNT_OK;
  }
  af->script_of = a->calloc_fn(a->ctx, count, 1);
  if (!af->script_of) {
    return GFNT_ERR_OOM;
  }
  memset(af->script_of, 0xFF, count);
  af->glyph_count = (uint32_t)count;
  for (int sc = 0; sc < AF_SCRIPTS; ++sc) {
    for (size_t r = 0; r + 1 < 10u; r += 2) {
      for (uint32_t cp = af_ranges[sc][r]; af_ranges[sc][r] && cp <= af_ranges[sc][r + 1]; ++cp) {
        uint32_t glyph = 0;

        if (gfnt_face_glyph_in_file(face, cp, &glyph, NULL) == GFNT_OK && glyph != 0 && glyph < count
            && af->script_of[glyph] == 0xFF) {
          af->script_of[glyph] = (uint8_t)sc;
        }
      }
    }
  }
  return GFNT_OK;
}

/**
 * The code points of glyphs that are marks or accents and not letters. FreeType fits them without the blue zones:
 * a macron, a dieresis, a tilde or a cedilla sits where its own stem rule puts it, and not on the ascender or the
 * descender the nearest zone would give it. Found by measurement, over the real faces, with the zones taken off
 * each range in turn: the spacing and combining marks of the Latin script, the ASCII circumflex, low line and grave,
 * and the Latin-1 marks that look like them, the Greek tonos and dialytika tonos and ypogegrammeni, and the
 * combining marks of Cyrillic. The superscript digits and the ordinal indicators are letters.
 */
static const uint32_t af_nonbase_ranges[][2] = {
  {0x5E, 0x60}, {0x7E, 0x7E}, {0xA8, 0xA9}, {0xAE, 0xB0}, {0xB4, 0xB4}, {0xB7, 0xB9}, {0xBC, 0xBE},
  {0x2B9, 0x2DF}, {0x2E5, 0x2FF}, {0x300, 0x36F}, {0x37A, 0x37A}, {0x384, 0x385}, {0x483, 0x489}, {0x1AB0, 0x1AFF},
  {0x1DC0, 0x1DFF}, {0x20D0, 0x20FF}, {0xFE20, 0xFE2F},
};

#define AF_NONBASE 1u
#define AF_ADJUST_UP 2u
#define AF_ADJUST_DOWN 4u
#define AF_NO_DESCENDER 8u

/*
 * The letters whose mark FreeType keeps at least a pixel clear of the rest of the glyph: above for these (a dot, an
 * accent, a ring), below for the next table (a comma, a dot, a line, a ring below). Measured, not taken from FreeType:
 * one i-shaped glyph, its dot a separate contour that the fitting puts under a pixel above its stem, placed at each
 * code point of Basic Latin, Latin-1, Latin Extended-A and -B, Latin Extended Additional, -C and -D, Greek and
 * Coptic, Greek Extended, Cyrillic and Cyrillic Supplement in turn, in a face with that script's own letters
 * (`autohint_probe.py` with code points of its own, FreeType 2.14.3); these are the code points where FreeType moves
 * the dot up to a pixel above the stem, and, with a contour under a pixel below the baseline instead, down. The
 * letters with a tilde (and the Greek ones with a perispomeni) are adjusted another way, not yet reproduced.
 */
static const uint32_t af_adjust_up_ranges[][2] = {
  {0x0069, 0x006A}, {0x00A1, 0x00A1}, {0x00BF, 0x00C2}, {0x00C4, 0x00C5}, {0x00C8, 0x00CF}, {0x00D2, 0x00D4},
  {0x00D6, 0x00D6}, {0x00D9, 0x00DD}, {0x00E0, 0x00E2}, {0x00E4, 0x00E5}, {0x00E8, 0x00EF}, {0x00F2, 0x00F4},
  {0x00F6, 0x00F6}, {0x00F9, 0x00FD}, {0x00FF, 0x0103}, {0x0106, 0x010E}, {0x0112, 0x0117}, {0x011A, 0x0121},
  {0x0123, 0x0125}, {0x012A, 0x012D}, {0x012F, 0x0130}, {0x0133, 0x0135}, {0x0139, 0x013A}, {0x0143, 0x0144},
  {0x0147, 0x0148}, {0x014C, 0x0151}, {0x0154, 0x0155}, {0x0158, 0x015D}, {0x0160, 0x0161}, {0x0164, 0x0164},
  {0x016A, 0x0171}, {0x0174, 0x017E}, {0x01C4, 0x01C4}, {0x01CC, 0x01D4}, {0x01E2, 0x01E3}, {0x01E6, 0x01E9},
  {0x01EC, 0x01F0}, {0x01F4, 0x01F5}, {0x01F8, 0x01F9}, {0x01FC, 0x0217}, {0x021E, 0x021F}, {0x0226, 0x0227},
  {0x022E, 0x022F}, {0x0232, 0x0233}, {0x0249, 0x0249}, {0x03AA, 0x03AF}, {0x03CA, 0x03CE}, {0x03D4, 0x03D4},
  {0x03F3, 0x03F3}, {0x0400, 0x0401}, {0x0403, 0x0403}, {0x0407, 0x0407}, {0x040C, 0x040E}, {0x0419, 0x0419},
  {0x0439, 0x0439}, {0x0450, 0x0451}, {0x0453, 0x0453}, {0x0456, 0x0458}, {0x045C, 0x045E}, {0x0476, 0x0477},
  {0x047E, 0x047F}, {0x048A, 0x048B}, {0x04C1, 0x04C2}, {0x04D0, 0x04D3}, {0x04D6, 0x04D7}, {0x04DA, 0x04DF},
  {0x04E2, 0x04E7}, {0x04EA, 0x04F5}, {0x04F8, 0x04F9}, {0x1E02, 0x1E03}, {0x1E08, 0x1E0B}, {0x1E1C, 0x1E23},
  {0x1E26, 0x1E27}, {0x1E2D, 0x1E2D}, {0x1E30, 0x1E31}, {0x1E38, 0x1E39}, {0x1E3E, 0x1E41}, {0x1E44, 0x1E45},
  {0x1E54, 0x1E59}, {0x1E5C, 0x1E5D}, {0x1E60, 0x1E61}, {0x1E64, 0x1E6B}, {0x1E80, 0x1E87}, {0x1E8A, 0x1E91},
  {0x1E97, 0x1E9B}, {0x1EA2, 0x1EA3}, {0x1EAC, 0x1EAD}, {0x1EB6, 0x1EB7}, {0x1EBA, 0x1EBB}, {0x1EC6, 0x1EC9},
  {0x1ECB, 0x1ECB}, {0x1ECE, 0x1ECF}, {0x1ED8, 0x1EDF}, {0x1EE6, 0x1EED}, {0x1EF2, 0x1EF3}, {0x1EF6, 0x1EF7},
  {0x1F00, 0x1F05}, {0x1F10, 0x1F15}, {0x1F20, 0x1F25}, {0x1F30, 0x1F35}, {0x1F40, 0x1F45}, {0x1F50, 0x1F55},
  {0x1F60, 0x1F65}, {0x1F70, 0x1F7D}, {0x1F80, 0x1F85}, {0x1F90, 0x1F95}, {0x1FA0, 0x1FA5}, {0x1FB0, 0x1FB2},
  {0x1FB4, 0x1FB4}, {0x1FB8, 0x1FB9}, {0x1FC2, 0x1FC2}, {0x1FC4, 0x1FC4}, {0x1FD0, 0x1FD1}, {0x1FD8, 0x1FD9},
  {0x1FE0, 0x1FE1}, {0x1FE4, 0x1FE5}, {0x1FE8, 0x1FE9}, {0x1FF2, 0x1FF2}, {0x1FF4, 0x1FF4}, {0x2C7C, 0x2C7C},
};

/*
 * The letters FreeType fits without the descender zone: the Latin ones with a cedilla, an ogonek, a hook or a tail
 * below (Ç, Ą, Ş, Ų, Ø), the Cyrillic capitals with a descender (Ц, Щ, Џ, Қ), and a few others (Ϗ, Ϣ, Ꙁ). Measured,
 * not taken from FreeType: Liberation Sans Ц with its tail's bottom moved onto the descender zone, placed at each
 * code point of the ranges the table above was measured over, and of Latin Extended-E and Cyrillic Extended-A, -B and
 * -C, in a face with that script's own letters (`autohint_probe.py` with code points of its own); these are
 * the code points where its tail's bottom keeps its own place (-172/64 at 12 px) and does not go to the zone (-192).
 * The small Cyrillic letters with a descender (ц, щ) take the zone. The ordinal indicators, the superscript digits and
 * the modifier letters come out at other heights again: FreeType fits them with zones of their own, not reproduced.
 */
static const uint32_t af_no_descender_ranges[][2] = {
  {0x00C7, 0x00C7}, {0x00D8, 0x00D8}, {0x00E7, 0x00E7}, {0x00F8, 0x00F8}, {0x0104, 0x0105}, {0x0118, 0x0119},
  {0x012E, 0x012F}, {0x015E, 0x015F}, {0x0162, 0x0163}, {0x0172, 0x0173}, {0x01AB, 0x01AB}, {0x01AE, 0x01AE},
  {0x01EA, 0x01ED}, {0x0224, 0x0225}, {0x0228, 0x0229}, {0x023A, 0x023B}, {0x023F, 0x0240}, {0x03CF, 0x03CF},
  {0x03E2, 0x03E2}, {0x040F, 0x040F}, {0x0426, 0x0426}, {0x0429, 0x0429}, {0x0480, 0x0480}, {0x048A, 0x048A},
  {0x0496, 0x0496}, {0x0498, 0x0498}, {0x049A, 0x049A}, {0x04A2, 0x04A2}, {0x04AA, 0x04AA}, {0x04AC, 0x04AC},
  {0x04B2, 0x04B2}, {0x04B4, 0x04B4}, {0x04B6, 0x04B6}, {0x04BE, 0x04BE}, {0x04C5, 0x04C5}, {0x04C9, 0x04C9},
  {0x04CB, 0x04CB}, {0x04CD, 0x04CD}, {0x04F6, 0x04F6}, {0x04FA, 0x04FA}, {0x0506, 0x0506}, {0x0524, 0x0524},
  {0x0526, 0x0526}, {0x052E, 0x052E}, {0x1E08, 0x1E09}, {0x1E1C, 0x1E1D}, {0x1E28, 0x1E29}, {0x2C64, 0x2C64},
  {0x2C67, 0x2C6C}, {0x2C6E, 0x2C6E}, {0x2C7E, 0x2C7F}, {0xA640, 0xA640}, {0xA642, 0xA642}, {0xA688, 0xA688},
  {0xA68A, 0xA68A}, {0xA68E, 0xA68E}, {0xA690, 0xA690}, {0xA696, 0xA696}, {0xA726, 0xA727}, {0xA756, 0xA756},
  {0xA758, 0xA758}, {0xA771, 0xA774}, {0xA776, 0xA776}, {0xA790, 0xA791}, {0xA794, 0xA795}, {0xA7C0, 0xA7C1},
  {0xA7C4, 0xA7C6}, {0xA7CC, 0xA7CD}, {0xAB3C, 0xAB3C}, {0xAB46, 0xAB46}, {0xAB66, 0xAB67},
};

static const uint32_t af_adjust_down_ranges[][2] = {
  {0x0122, 0x0122}, {0x0136, 0x0137}, {0x013B, 0x013C}, {0x0145, 0x0146}, {0x0156, 0x0157}, {0x0218, 0x021B},
  {0x1E00, 0x1E01}, {0x1E04, 0x1E07}, {0x1E0C, 0x1E13}, {0x1E18, 0x1E1B}, {0x1E24, 0x1E25}, {0x1E2A, 0x1E2C},
  {0x1E32, 0x1E37}, {0x1E3A, 0x1E3D}, {0x1E42, 0x1E43}, {0x1E46, 0x1E4B}, {0x1E5A, 0x1E5B}, {0x1E5E, 0x1E5F},
  {0x1E62, 0x1E63}, {0x1E6C, 0x1E77}, {0x1E7E, 0x1E7F}, {0x1E88, 0x1E89}, {0x1E92, 0x1E96}, {0x1EA0, 0x1EA1},
  {0x1EB8, 0x1EB9}, {0x1ECA, 0x1ECA}, {0x1ECC, 0x1ECD}, {0x1EE2, 0x1EE5}, {0x1EF0, 0x1EF1}, {0x1EF4, 0x1EF5},
  {0x1F86, 0x1F8F}, {0x1F96, 0x1F9F}, {0x1FA6, 0x1FAF}, {0x1FB3, 0x1FB3}, {0x1FBC, 0x1FBC}, {0x1FC3, 0x1FC3},
  {0x1FCC, 0x1FCC}, {0x1FF3, 0x1FF3}, {0x1FFC, 0x1FFC},
};

/** Which glyphs of the face are marks, and which letters keep their marks clear, through its cmap. */
static GFNT_Result af_nonbase_map(const GFNT_Face * face, GFNT_Autofit * af) {
  size_t count = 0;
  const GFNT_Allocator * a = face->allocator;

  if (gfnt_face_num_glyphs(face, &count, NULL) != GFNT_OK || count == 0) {
    return GFNT_OK;
  }
  af->nonbase = a->calloc_fn(a->ctx, count, 1);
  if (!af->nonbase) {
    return GFNT_ERR_OOM;
  }
  af->glyph_count = (uint32_t)count;
  for (size_t r = 0; r < sizeof af_nonbase_ranges / sizeof af_nonbase_ranges[0]; ++r) {
    for (uint32_t cp = af_nonbase_ranges[r][0]; cp <= af_nonbase_ranges[r][1]; ++cp) {
      uint32_t glyph = 0;

      if (gfnt_face_glyph_in_file(face, cp, &glyph, NULL) == GFNT_OK && glyph != 0 && glyph < count) {
        af->nonbase[glyph] |= AF_NONBASE;
      }
    }
  }
  for (int t = 0; t < 3; ++t) {
    static const unsigned flags[3] = {AF_ADJUST_UP, AF_ADJUST_DOWN, AF_NO_DESCENDER};
    const uint32_t (*ranges)[2] = t == 0 ? af_adjust_up_ranges : t == 1 ? af_adjust_down_ranges : af_no_descender_ranges;
    size_t n = t == 0   ? sizeof af_adjust_up_ranges / sizeof af_adjust_up_ranges[0]
               : t == 1 ? sizeof af_adjust_down_ranges / sizeof af_adjust_down_ranges[0]
                        : sizeof af_no_descender_ranges / sizeof af_no_descender_ranges[0];

    for (size_t r = 0; r < n; ++r) {
      for (uint32_t cp = ranges[r][0]; cp <= ranges[r][1]; ++cp) {
        uint32_t glyph = 0;

        if (gfnt_face_glyph_in_file(face, cp, &glyph, NULL) == GFNT_OK && glyph != 0 && glyph < count) {
          af->nonbase[glyph] |= (uint8_t)flags[t];
        }
      }
    }
  }
  return GFNT_OK;
}

/** The script a glyph is fitted with: its own when the face has that script's letters, else Latin. */
static const AfScript * af_script_of(const GFNT_Autofit * af, uint32_t glyph) {
  if (af->script_of && glyph < af->glyph_count && af->script_of[glyph] < AF_SCRIPTS
      && af->scripts[af->script_of[glyph]].present) {
    return &af->scripts[af->script_of[glyph]];
  }
  return &af->scripts[AF_LATIN];
}

GFNT_Result gfnt_autofit_create(const GFNT_Face * face, uint32_t ppem, const GFNT_Variation * variation, bool xy,
    GFNT_Autofit ** out, GFNT_Error * error) {
  GFNT_Autofit * af;
  const GFNT_Allocator * a;
  uint16_t upem = 0;
  int64_t scale;

  gfnt_error_clear(error);
  if (!face || !out) {
    return GFNT_ERR_INVALID;
  }
  *out = NULL;
  if (!gfnt_autofit_applies(face)) {
    return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, 0, 0, 0, "the automatic hinter fits outline faces");
  }
  if (gfnt_face_units_per_em(face, &upem, error) != GFNT_OK || upem == 0) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, 0, 0, 0, "a face with no em");
  }
  a = face->allocator;
  af = a->calloc_fn(a->ctx, 1, sizeof *af);
  if (!af) {
    return gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, 0, "no memory for the automatic hinter");
  }
  af->allocator = a;
  af->ppem = ppem;
  af->upem = upem;
  af->xy = xy;
  if (variation && variation->count) {
    af->coords = a->calloc_fn(a->ctx, variation->count, sizeof *af->coords);
    if (!af->coords) {
      a->free_fn(a->ctx, af);
      return gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, 0, "no memory for the automatic hinter");
    }
    memcpy(af->coords, variation->coords, variation->count * sizeof *af->coords);
    af->variation = *variation;
    af->variation.coords = af->coords;
  }
  scale = (((int64_t)ppem * 64 << 16) + upem / 2) / upem;
  af->scale = (int32_t)scale;
  // A face with no cmap builds a map from its glyph names on the first question;
  // asked here, so that no memory for it fails the hinter rather than leaving it
  // with no letters to measure.
  uint32_t first = 0;
  bool oom = gfnt_face_glyph_in_file(face, 'o', &first, NULL) == GFNT_ERR_OOM;

  size_t budget = AF_MEASURE_BUDGET;

  for (int sc = 0; sc < AF_SCRIPTS; ++sc) {
    af_script_build(face, af, sc, scale, &budget, &oom);
  }
  if (oom || af_script_map(face, af) != GFNT_OK || af_nonbase_map(face, af) != GFNT_OK) {
    gfnt_autofit_destroy(af);
    return gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, 0, "no memory for the automatic hinter");
  }
  *out = af;
  return GFNT_OK;
}

void gfnt_autofit_destroy(GFNT_Autofit * af) {
  if (!af) {
    return;
  }
  if (af->coords) {
    af->allocator->free_fn(af->allocator->ctx, af->coords);
  }
  if (af->script_of) {
    af->allocator->free_fn(af->allocator->ctx, af->script_of);
  }
  if (af->nonbase) {
    af->allocator->free_fn(af->allocator->ctx, af->nonbase);
  }
  af->allocator->free_fn(af->allocator->ctx, af);
}

/* ------------------------------------------------------------------------------------------------ */
/* Fitting one glyph                                                                                */
/* ------------------------------------------------------------------------------------------------ */

/**
 * The centre of a stem under a pixel and a half wide: a pixel's middle, or a little off it. Halfway between the two, the
 * upper one, except with @p lower, which the anchor stem in x takes: a stem 60 units wide at 83/1000 em goes to the
 * pixel left of it at 17 px, as Nimbus Sans l does at 9 (single stems swept across a probe face). Every stem placed
 * later, and in y, keeps the upper one: the lower one there costs the normal target 0.6 points of Cyrillic glyphs
 * and the light target 0.9.
 */
static int64_t af_stem_center(int64_t org_center, int64_t cur_len, bool lower) {
  int64_t u = cur_len <= 64 ? 32 : 38;
  int64_t d = cur_len <= 64 ? 32 : 26;
  int64_t p1 = af_pixround(org_center);
  int64_t e1 = org_center - (p1 - u);
  int64_t e2 = org_center - (p1 + d);

  e1 = e1 < 0 ? -e1 : e1;
  e2 = e2 < 0 ? -e2 : e2;
  return e1 < e2 || (lower && e1 == e2) ? p1 - u : p1 + d;
}

/**
 * A stem's fitted width, 26.6, in ::GFNT_HINT_MODE_AUTO_XY (the light target keeps the scaled width): at least 56, or
 * with @p round (::af_fitted_width) 64 when under 80;
 * with no @p standard (0), that alone; the standard width when within 40 of it (and then at least 48); under three pixels, the fraction of a pixel kept
 * below 10, made 10 below a half, 54 below 54 and kept above; from three pixels, a whole number of pixels.
 * Measured with one bar against a range of standard widths and sizes (`autohint_probe.py`, `xy_width`).
 *
 * @p toward is the part of a zone's pull on the stem's edge that the width gives up (::af_zone_pull); from three
 * pixels the width is rounded from @p dist less it.
 */
static int64_t af_snap_width(int64_t dist, int64_t standard, int64_t toward, bool round) {
  int64_t delta;
  int64_t frac;

  if (round) {
    if (dist < 80) {
      dist = 64;
    }
  }
  else if (dist < 56) {
    dist = 56;
  }
  if (standard <= 0) {
    return dist;
  }
  delta = dist - standard;
  if ((delta < 0 ? -delta : delta) < 40) {
    return standard < 48 ? 48 : standard;
  }
  if (dist >= 3 * 64) {
    return af_pixround(dist - toward);
  }
  frac = dist & 63;
  dist &= ~(int64_t)63;
  if (frac < 10) {
    return dist + frac;
  }
  if (frac < 32) {
    return dist + 10;
  }
  if (frac < 54) {
    return dist + 54;
  }
  return dist + frac;
}

/**
 * A stem anchor's rounded position. In x a positive side bearing is not rounded away: an anchor from 16/64 to 31/64
 * of a pixel right of the origin goes to one pixel, not onto the origin (a stem swept across a probe face; DejaVu
 * Sans Bold o; Nimbus Sans Z, whose anchor is a bar's end paired one way). A lone edge made the anchor is rounded
 * plainly: the rule there loses more glyphs than it gains.
 */
static int64_t af_anchor_round(int64_t opos, bool x_axis) {
  int64_t pos = af_pixround(opos);

  return x_axis && pos <= 0 && opos > 0 ? 64 : pos;
}

/** The longest of edge @p k's segments along their run (AfSeg::runlen). */
static int64_t af_edge_runlen(const AfGlyph * g, size_t k) {
  int64_t best = 0;

  for (size_t i = 0; i < g->seg_count; ++i) {
    if (g->segs[i].edge == (ptrdiff_t)k && g->segs[i].runlen > best) {
      best = g->segs[i].runlen;
    }
  }
  return best;
}

static void af_clamp(AfGlyph * g, size_t k) {
  AfEdge * e = &g->edges[k];

  if (k > 0 && g->edges[k - 1u].done && e->pos < g->edges[k - 1u].pos) {
    e->pos = g->edges[k - 1u].pos;
  }
}

/**
 * Whether a stem placed from @p base keeps its scaled width in y when widths are snapped: when an edge above the base
 * links one way to it (a serif lands on it from above, as the stem top of an L on its bar or the apex of an A on its
 * crossbar). A serif from below onto the base (a Γ), or from above onto the other edge (a top bar with a stem rising
 * from it), leaves the snap in place, and in x no serif does (either sense loses glyphs). Found with
 * `autohint_probe.py` shapes; the width is then kept under three pixels and snapped as any other from three (a
 * bar of 203/64 within 40 of a standard of 195 is fitted at 195, not 192).
 */
static bool af_keeps_width(const AfGlyph * g, const AfEdge * edge) {
  ptrdiff_t k = edge - g->edges;

  if (g->x_axis) {
    return false;
  }
  for (size_t i = 0; i < g->seg_count; ++i) {
    const AfSeg * s = &g->segs[i];

    if (s->edge >= 0 && s->edge != k && s->serif >= 0 && g->segs[s->serif].edge == k
        && g->edges[s->edge].fpos > edge->fpos) {
      return true;
    }
  }
  return false;
}

/**
 * A stem's fitted width: its own under three pixels when @p kept has a serif landing on it from above
 * (::af_keeps_width), else ::af_snap_width, from 64 when @p rounded is a round edge. Which of the stem's edges plays each
 * part depends on how it is placed (af_fit_edges): a bar 10 to 36 units tall, flat below and round above, is 64/64 at
 * 28 px off the zones where round below it is 56, as is any bar under 80/64 (`build/scratch`-style probes at 28 and 36
 * px: 16 to 36 units, 64 for every height under 80/64).
 */
static int64_t af_fitted_width(const AfGlyph * g, const AfEdge * kept, const AfEdge * rounded, int64_t dist,
                                int64_t standard, int64_t toward) {
  if (af_keeps_width(g, kept) && dist < 3 * 64) {
    return dist;
  }
  return af_snap_width(dist, standard, toward, rounded->round);
}

/**
 * How much of a zone's pull on a stem's edge its fitted width gives up, 26.6. When the zone moves the edge toward the
 * stem's other edge by @p toward, a width from three pixels is rounded as if the stem were shorter by (30 - ppem) / 20
 * of that move: all of it at 10 px, half at 20, none from 30. A move away changes nothing, nor does anything under
 * three pixels. Measured with a lone bar starting under the baseline (2 to 24/1000 em down, 8 to 34 px, three
 * standard widths, x-heights and units per em: the share follows the size alone) and a dot whose top is pulled
 * down into the ascender zone. A bottom zone other than the baseline pulls less or not at all (a bar on the
 * descender at 16 and 20 px; the Arabic boxes of latin-greek-boxes.ttf at 14 px, -300 to 450), by no rule found
 * yet, and is left out.
 */
static int64_t af_zone_pull(int64_t toward, uint32_t ppem) {
  if (toward <= 0 || ppem >= 30) {
    return 0;
  }
  if (ppem <= 10) {
    return toward;
  }
  return toward * (int64_t)(30 - ppem) / 20;
}

/**
 * In x, an m's three stems evenly spaced: with six edges (a stem's two each) or twelve (a stem's two and its feet's
 * two), when the third stem's first edge (edges 4 or 9) lies as far from the second's (2 or 5) as that from the first's
 * (0 or 1), to under 8/64 of a pixel scaled, the third group (edges 4 and 5, or 8 to 11) is moved by the difference
 * the fitting left between the two gaps. Any other number of edges, and y, are left alone; whether the edges are
 * paired as stems is not asked. Measured against FreeType with probe shapes, three bars joined at the top, at 9 to
 * 40 px: a gap 8/64 longer at 25 px is placed from the anchor and 7/64 is not, unequal stem widths
 * measure the first edges, feet 90 units out on the first stem only measure the stems' and not the feet's, and a
 * seventh or eighth edge (one foot, a dot) turns it off. In y the same three bars lose glyphs at every size tried.
 */
static void af_even_stems(AfGlyph * g) {
  size_t first;
  size_t step;
  int64_t d;
  int64_t move;

  if (g->edge_count == 6) {
    first = 0;
    step = 2;
  }
  else if (g->edge_count == 12) {
    first = 1;
    step = 4;
  }
  else {
    return;
  }
  d = (g->edges[first + step].opos - g->edges[first].opos) - (g->edges[first + 2u * step].opos - g->edges[first + step].opos);
  if (d >= 8 || d <= -8) {
    return;
  }
  move = 2 * g->edges[first + step].pos - g->edges[first].pos - g->edges[first + 2u * step].pos;
  for (size_t k = 2u * step; k < g->edge_count; ++k) {
    g->edges[k].pos += move;
  }
}

/**
 * Place @p stem from its linked @p base, which a zone placed: at the scaled distance, or with @p snap at its fitted
 * width.
 */
static void af_align_linked(const AfGlyph * g, AfEdge * base, AfEdge * stem, bool snap, int64_t standard,
                            uint32_t ppem) {
  int64_t dist = stem->opos - base->opos;
  int64_t move = dist < 0 ? base->opos - base->pos : base->pos - base->opos;
  int64_t toward = base->blue_pulls ? af_zone_pull(move, ppem) : 0;

  if (snap) {
    dist = dist < 0 ? -af_fitted_width(g, stem, base, -dist, standard, toward)
                    : af_fitted_width(g, stem, base, dist, standard, toward);
  }
  stem->pos = base->pos + dist;
  stem->done = true;
}

static void af_fit_edges(AfGlyph * g, const GFNT_Autofit * af, const AfScript * script, bool nonbase, bool snap,
    int64_t standard, bool x_axis) {
  int64_t yscale = script->yscale;

  // A face whose standard width is under 40/64 of a pixel at the size is fitted with its stems' own widths, as the
  // light target fits them: measured over ten faces at six sizes, where the scaled standard width of 39 (Liberation
  // Sans at 9 px) snaps nothing and 40 (C059 at 14 px) snaps.
  if (standard < 40) {
    snap = false;
  }
  // A face with no standard stem (its standard letter missing or without stems) decides that by the default width,
  // 50/2048 em, and then snaps a width only up to the least (af_snap_width with no standard): in
  // latin-pairs-no-o.ttf at 30 px feet 10 units tall become 56/64, while a box 400 units wide stays 717/64 at 28 px
  // and a bar 32 units tall 80/64 at 38.
  if (script->widest == 0) {
    standard = 0;
  }
  int64_t best_limit = af_mulfix(af->upem / 40, yscale);
  ptrdiff_t anchor = -1;
  bool have_anchor = false;

  if (best_limit > 32) {
    best_limit = 32;
  }
  for (size_t k = 0; k < g->edge_count; ++k) {
    AfEdge * e = &g->edges[k];

    e->opos = af_mulfix(e->fpos, yscale);
    e->pos = e->opos;
    e->done = false;
    e->has_blue = false;
  }
  // Blue zones: the nearest zone of the edge's side within a fortieth of an em.
  for (size_t k = 0; k < g->edge_count; ++k) {
    AfEdge * e = &g->edges[k];
    int64_t bd = best_limit;

    for (int z = 0; z < AF_ZONES; ++z) {
      const AfZone * zone = &script->zones[z];
      int64_t d;

      if (nonbase || !zone->present || !zone->active || zone->top != e->top || (z == AF_DESC && g->no_descender)) {
        continue;
      }
      d = af_mulfix(e->fpos - zone->ref, yscale);
      d = d < 0 ? -d : d;
      if (d < bd) {
        bd = d;
        e->has_blue = true;
        e->blue = zone->ref_fit;
        e->blue_pulls = zone->top || zone->ref_fit == 0;
      }
      if (e->round && d != 0) {
        bool under = e->fpos < zone->ref;

        if (zone->top != under) {
          d = af_mulfix(e->fpos - zone->shoot, yscale);
          d = d < 0 ? -d : d;
          if (d < bd) {
            bd = d;
            e->has_blue = true;
            e->blue = zone->shoot_fit;
            e->blue_pulls = zone->top || zone->ref_fit == 0;
          }
        }
      }
    }
  }
  // Edges in a zone first, with their stem partner at its scaled width.
  for (size_t k = 0; k < g->edge_count; ++k) {
    AfEdge * e = &g->edges[k];
    AfEdge * edge1 = NULL;
    AfEdge * edge2 = e->link >= 0 ? &g->edges[e->link] : NULL;
    int64_t blue = 0;

    if (e->has_blue) {
      blue = e->blue;
      edge1 = e;
    }
    else if (edge2 && edge2->has_blue) {
      blue = edge2->blue;
      edge1 = edge2;
      edge2 = e;
    }
    if (!edge1) {
      continue;
    }
    edge1->pos = blue;
    edge1->done = true;
    if (edge2 && !edge2->has_blue) {
      af_align_linked(g, edge1, edge2, snap, standard, af->ppem);
    }
    if (!have_anchor) {
      anchor = (ptrdiff_t)k;
      have_anchor = true;
    }
  }
  for (size_t k = 0; k < g->edge_count; ++k) {
    AfEdge * e = &g->edges[k];

    // The first edge in order whose partner is paired with another edge is the odd one out: with no stem
    // ahead of it it is rounded to a pixel and becomes the anchor, and the stems are placed from it.
    if (have_anchor || e->done || e->link < 0) {
      continue;
    }
    if (g->edges[e->link].link == (ptrdiff_t)k) {
      break;
    }
    e->link = -1;
    e->pos = af_anchor_round(e->opos, x_axis);
    e->done = true;
    anchor = (ptrdiff_t)k;
    have_anchor = true;
  }
  // The stems: the first is the anchor, the rest are placed from it.
  for (size_t k = 0; k < g->edge_count; ++k) {
    AfEdge * e = &g->edges[k];
    AfEdge * l;
    int64_t org_len;
    int64_t cur_len;

    if (e->done || e->link < 0) {
      continue;
    }
    l = &g->edges[e->link];
    if (l->has_blue) {
      af_align_linked(g, l, e, snap, standard, af->ppem);
      continue;
    }
    org_len = l->opos - e->opos;
    // A stem placed here keeps its width when a serif lands on its upper edge from above (::af_keeps_width).
    cur_len = snap ? af_fitted_width(g, l, e, org_len, standard, 0) : org_len;
    if (!have_anchor) {
      // Centred on the original edge plus half the fitted width (the same as half the original in the light
      // target, whose widths are not changed): DejaVu Sans h at 14 px, centre 123 and not 121, goes to 154. The
      // anchor's upper edge is then placed again from its lower one, at a width kept when the serif lands on the
      // lower edge instead: a bar 40 units tall whose ends are raised from below to 20, off the zones, is centred
      // as if 105/64 tall at 28 px (so its bottom goes to the pixel) and then given its own 70; feet 10 tall under a
      // bar 100 tall, the feet's top the bar top's serif, are centred at their own height and then given 56.
      int64_t org_center = e->opos + (cur_len >> 1);

      if (cur_len < 96) {
        e->pos = af_stem_center(org_center, cur_len, x_axis) - (cur_len >> 1);
      }
      else {
        e->pos = af_anchor_round(e->opos, x_axis);
      }
      l->pos = e->pos + (snap ? af_fitted_width(g, e, l, org_len, standard, 0) : org_len);
      anchor = (ptrdiff_t)k;
      have_anchor = true;
    }
    else {
      int64_t org_pos = g->edges[anchor].pos + (e->opos - g->edges[anchor].opos);
      int64_t org_center = org_pos + (org_len >> 1);

      if (l->done) {
        e->pos = l->pos - cur_len;
      }
      else if (cur_len < 96) {
        int64_t center = af_stem_center(org_center, cur_len, false);

        e->pos = center - (cur_len >> 1);
        l->pos = center + (cur_len >> 1);
      }
      else {
        int64_t p1 = af_pixround(org_pos);
        int64_t d1 = p1 + (cur_len >> 1) - org_center;
        int64_t p2 = af_pixround(org_pos + org_len) - cur_len;
        int64_t d2 = p2 + (cur_len >> 1) - org_center;

        d1 = d1 < 0 ? -d1 : d1;
        d2 = d2 < 0 ? -d2 : d2;
        e->pos = d1 < d2 ? p1 : p2;
        l->pos = e->pos + cur_len;
      }
    }
    e->done = true;
    l->done = true;
    af_clamp(g, k);
  }
  if (x_axis) {
    af_even_stems(g);
  }
  // Serifs, and what is left.
  for (size_t k = 0; k < g->edge_count; ++k) {
    AfEdge * e = &g->edges[k];
    int64_t delta = 1000;

    if (e->done) {
      continue;
    }
    if (e->serif >= 0) {
      delta = g->edges[e->serif].opos - e->opos;
      delta = delta < 0 ? -delta : delta;
    }
    if (delta < 64 + 16) {
      e->pos = g->edges[e->serif].pos + (e->opos - g->edges[e->serif].opos);
    }
    else if (!have_anchor) {
      e->pos = af_pixround(e->opos);
      anchor = (ptrdiff_t)k;
      have_anchor = true;
    }
    else {
      const AfEdge * before = NULL;
      const AfEdge * after = NULL;

      for (size_t m = k; m-- > 0;) {
        if (g->edges[m].done) {
          before = &g->edges[m];
          break;
        }
      }
      for (size_t m = k + 1u; m < g->edge_count; ++m) {
        if (g->edges[m].done) {
          after = &g->edges[m];
          break;
        }
      }
      if (before && after) {
        e->pos = after->opos == before->opos
            ? before->pos
            : before->pos + af_muldiv(e->opos - before->opos, after->pos - before->pos, after->opos - before->opos);
      }
      else if (x_axis && (before || after) && e->serif >= 0 && af_edge_runlen(g, k) <= 96) {
        // In x a serif edge with a placed neighbour on one side only moves with it while it is at most a pixel and a
        // half long (AfSeg::runlen); a longer one, and a lone edge that is no serif (the terminals of a C), is placed
        // from the anchor in half pixels, as in y. An L's bar end moves with the stem up to 96/64 and goes to half
        // pixels above it, at 24 and 32 px, for every bar length and stem width (`autohint_probe.py` shapes; DejaVu
        // Sans L does the first at 12 to 17 px and the second at 24). Measured by the light target's fitted y
        // instead, as this was, the normal target matched FreeType on 9, 11 and 14 fewer Latin, Greek and Cyrillic
        // glyphs.
        const AfEdge * nearest = before ? before : after;

        e->pos = e->opos + (nearest->pos - nearest->opos);
      }
      else {
        e->pos = g->edges[anchor].pos + ((e->opos - g->edges[anchor].opos + 16) & ~(int64_t)31);
      }
    }
    e->done = true;
    af_clamp(g, k);
  }
}

/** The hinted y of every point. */
static void af_fit_points(AfGlyph * g, const AfScript * script) {
  int64_t yscale = script->yscale;

  for (size_t i = 0; i < g->n; ++i) {
    g->touched[i] = false;
    g->out_y[i] = 0;
  }
  for (size_t s = 0; s < g->seg_count; ++s) {
    const AfSeg * seg = &g->segs[s];

    if (seg->edge < 0) {
      continue;
    }
    for (size_t k = 0; k < seg->count; ++k) {
      size_t p = g->seg_points[seg->first + k];
      const AfEdge * ed = &g->edges[seg->edge];

      g->out_y[p] = ed->pos;
      g->touched[p] = true;
    }
  }
  // Strong points: between edges by their distance in font units.
  for (size_t i = 0; i < g->n; ++i) {
    int64_t org;
    int64_t oy;

    if (g->touched[i] || af_weak(g, i)) {
      continue;
    }
    org = g->y[i];
    oy = af_mulfix(org, yscale);
    g->touched[i] = true;
    if (g->edge_count == 0) {
      g->out_y[i] = oy;
    }
    else if (org <= g->edges[0].fpos) {
      g->out_y[i] = oy + (g->edges[0].pos - g->edges[0].opos);
    }
    else if (org >= g->edges[g->edge_count - 1u].fpos) {
      const AfEdge * e = &g->edges[g->edge_count - 1u];

      g->out_y[i] = oy + (e->pos - e->opos);
    }
    else {
      for (size_t k = 0; k + 1u < g->edge_count; ++k) {
        const AfEdge * a = &g->edges[k];
        const AfEdge * b = &g->edges[k + 1u];

        if (a->fpos <= org && org <= b->fpos) {
          g->out_y[i] = b->fpos != a->fpos
              ? a->pos + af_mulfix(org - a->fpos, af_divfix(b->pos - a->pos, b->fpos - a->fpos))
              : a->pos;
          break;
        }
      }
    }
  }
  // Weak points: along their contour, between the touched ones.
  for (size_t c = 0; c < g->contours; ++c) {
    size_t start = g->first[c];
    size_t n = g->count[c];
    size_t touched_count = 0;
    size_t first_touched = n;

    for (size_t k = 0; k < n; ++k) {
      if (g->touched[start + k]) {
        touched_count += 1u;
        if (first_touched == n) {
          first_touched = k;
        }
      }
    }
    if (n == 0) {
      continue;
    }
    if (touched_count == 0) {
      for (size_t k = 0; k < n; ++k) {
        g->out_y[start + k] = af_mulfix(g->y[start + k], yscale);
      }
      continue;
    }
    if (touched_count == 1u) {
      int64_t d = g->out_y[start + first_touched] - af_mulfix(g->y[start + first_touched], yscale);

      for (size_t k = 0; k < n; ++k) {
        if (!g->touched[start + k]) {
          g->out_y[start + k] = af_mulfix(g->y[start + k], yscale) + d;
        }
      }
      continue;
    }
    {
      size_t a = first_touched;

      for (size_t step = 0; step < touched_count; ++step) {
        size_t b = (a + 1u) % n;
        int64_t u1;
        int64_t u2;
        int64_t c1;
        int64_t c2;
        int64_t d1;
        int64_t d2;

        while (!g->touched[start + b]) {
          b = (b + 1u) % n;
        }
        u1 = af_mulfix(g->y[start + a], yscale);
        u2 = af_mulfix(g->y[start + b], yscale);
        c1 = g->out_y[start + a];
        c2 = g->out_y[start + b];
        if (u1 > u2) {
          int64_t t = u1;

          u1 = u2;
          u2 = t;
          t = c1;
          c1 = c2;
          c2 = t;
        }
        d1 = c1 - u1;
        d2 = c2 - u2;
        for (size_t m = (a + 1u) % n; m != b; m = (m + 1u) % n) {
          int64_t u = af_mulfix(g->y[start + m], yscale);

          if (u <= u1) {
            g->out_y[start + m] = u + d1;
          }
          else if (u >= u2) {
            g->out_y[start + m] = u + d2;
          }
          else {
            g->out_y[start + m] = u2 != u1 ? c1 + af_mulfix(u - u1, af_divfix(c2 - c1, u2 - u1)) : c1;
          }
        }
        a = b;
      }
    }
  }
}

/** The lowest and highest original y of contour @p c. */
static void af_contour_extent(const AfGlyph * g, size_t c, int64_t * lo, int64_t * hi) {
  *lo = INT64_MAX;
  *hi = INT64_MIN;
  for (size_t i = g->first[c]; i < g->first[c] + g->count[c]; ++i) {
    *lo = g->y[i] < *lo ? g->y[i] : *lo;
    *hi = g->y[i] > *hi ? g->y[i] : *hi;
  }
}

/**
 * A letter's mark kept a pixel clear of the rest (AF_ADJUST_UP, AF_ADJUST_DOWN): the contours wholly above every other
 * one (the dot of an i, both dots of an a with dieresis) are moved up, after the fitting, until their lowest point is
 * at least a pixel above the highest of the rest, and for a mark below the contours wholly below, down. FreeType's dot
 * of DejaVu Sans i lands at 384, 448 and 512 at 9, 11 and 12 px, a pixel above the stem each time, and is left where
 * the fitting put it from 13 px, where it is clear already.
 */
static void af_adjust_marks(AfGlyph * g, unsigned adjust) {
  // A glyph of more contours than this keeps its marks where the fitting put them.
  enum { AF_MARK_CONTOURS = 64 };
  bool in_mark[AF_MARK_CONTOURS];
  size_t nc = g->contours;

  if (nc < 2 || nc > AF_MARK_CONTOURS) {
    return;
  }
  for (int down = 0; down < 2; ++down) {
    int64_t mark_edge = down ? INT64_MIN : INT64_MAX;
    int64_t rest_edge = down ? INT64_MAX : INT64_MIN;
    bool any_mark = false;
    bool any_rest = false;

    if (!(adjust & (down ? AF_ADJUST_DOWN : AF_ADJUST_UP))) {
      continue;
    }
    for (size_t c = 0; c < nc; ++c) {
      in_mark[c] = false;
    }
    // The mark grows from the outermost contour while the next outermost lies wholly beyond all that are left.
    for (;;) {
      size_t best = nc;
      int64_t best_key = 0;
      int64_t rest = down ? INT64_MAX : INT64_MIN;
      bool others = false;

      for (size_t c = 0; c < nc; ++c) {
        int64_t lo;
        int64_t hi;

        if (in_mark[c]) {
          continue;
        }
        af_contour_extent(g, c, &lo, &hi);
        if (best == nc || (down ? hi < best_key : lo > best_key)) {
          best = c;
          best_key = down ? hi : lo;
        }
      }
      if (best == nc) {
        break;
      }
      for (size_t c = 0; c < nc; ++c) {
        int64_t lo;
        int64_t hi;

        if (in_mark[c] || c == best) {
          continue;
        }
        af_contour_extent(g, c, &lo, &hi);
        rest = down ? (lo < rest ? lo : rest) : (hi > rest ? hi : rest);
        others = true;
      }
      if (!others || (down ? best_key >= rest : best_key <= rest)) {
        break;
      }
      in_mark[best] = true;
    }
    for (size_t c = 0; c < nc; ++c) {
      for (size_t i = g->first[c]; i < g->first[c] + g->count[c]; ++i) {
        int64_t y = g->out_y[i];

        if (in_mark[c]) {
          mark_edge = down ? (y > mark_edge ? y : mark_edge) : (y < mark_edge ? y : mark_edge);
          any_mark = true;
        }
        else {
          rest_edge = down ? (y < rest_edge ? y : rest_edge) : (y > rest_edge ? y : rest_edge);
          any_rest = true;
        }
      }
    }
    if (any_mark && any_rest && (down ? rest_edge - mark_edge : mark_edge - rest_edge) < 64) {
      int64_t shift = down ? rest_edge - 64 - mark_edge : rest_edge + 64 - mark_edge;

      for (size_t c = 0; c < nc; ++c) {
        for (size_t i = g->first[c]; in_mark[c] && i < g->first[c] + g->count[c]; ++i) {
          g->out_y[i] += shift;
        }
      }
    }
  }
}

/** A coordinate, 26.6 of a font unit, at a 16.16 scale of 26.6 pixels a unit. */
static int32_t af_scaled(int32_t v, int32_t scale) {
  const int64_t p = af_mulfix(v, scale) / 64;

  return p > INT32_MAX ? INT32_MAX : p < INT32_MIN ? INT32_MIN : (int32_t)p;
}

/** The outline as it is drawn, for a glyph past what is fitted (::af_fits). */
static GFNT_Result af_unfitted(const GFNT_Face * face, const GFNT_Autofit * af, uint32_t glyph,
    const GFNT_Outline * source, const GFNT_Allocator * allocator, GFNT_Outline ** out_outline,
    GFNT_HintStatus * out_status, int32_t * out_advance, GFNT_Error * error) {
  const GFNT_Variation * variation = af->variation.count ? &af->variation : NULL;
  GFNT_Outline * result = NULL;
  int32_t units = 0;
  GFNT_Result r = gfnt_outline_create(allocator, &result, error);

  for (size_t c = 0; r == GFNT_OK && c < gfnt_outline_contour_count(source); ++c) {
    size_t first = 0;
    size_t count = 0;

    gfnt_outline_contour_at(source, c, &first, &count);
    r = gfnt_outline_begin_contour(result, error);
    for (size_t i = first; r == GFNT_OK && i < first + count; ++i) {
      GFNT_Point p;
      GFNT_PointTag tag = GFNT_POINT_ON;

      gfnt_outline_point_at(source, i, &p, &tag);
      p.x = af_scaled(p.x, af->scale);
      p.y = af_scaled(p.y, af->scale);
      r = gfnt_outline_add_point(result, p, tag, error);
    }
  }
  if (r == GFNT_OK && out_advance) {
    const GFNT_Result measured = gfnt_face_glyph_advance(face, glyph, variation, &units, NULL);

    *out_advance = measured == GFNT_OK ? (int32_t)af_pixround(af_mulfix(units, af->scale)) : 0;
    if (measured == GFNT_ERR_OOM) {
      r = gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, glyph, "no memory for a glyph's advance");
    }
  }
  if (r != GFNT_OK) {
    gfnt_outline_destroy(result);
    return r;
  }
  result->space = GFNT_OUTLINE_PIXELS;
  *out_outline = result;
  *out_status = GFNT_HINT_STATUS_UNHINTED_PROGRAM_FAILED;
  return GFNT_OK;
}

GFNT_Result gfnt_autofit_glyph_outline(const GFNT_Face * face, const GFNT_Autofit * af, uint32_t glyph,
    const GFNT_Allocator * allocator, GFNT_Outline ** out_outline, GFNT_HintStatus * out_status,
    int32_t * out_advance, GFNT_Error * error) {
  GFNT_Outline * source = NULL;
  GFNT_Outline * result = NULL;
  AfGlyph g;
  AfGlyph gx;
  AfScript xaxis;
  GFNT_Result r;
  const GFNT_Variation * variation;
  const AfScript * script;
  int64_t advance = -1;
  int64_t xshift = 0;
  bool nonbase;
  unsigned adjust;

  gfnt_error_clear(error);
  if (!face || !af || !out_outline || !out_status) {
    return GFNT_ERR_INVALID;
  }
  *out_outline = NULL;
  memset(&gx, 0, sizeof gx);
  variation = af->variation.count ? &af->variation : NULL;
  r = gfnt_face_glyph_outline(face, glyph, variation, NULL, &source, error);
  if (r != GFNT_OK) {
    return r;
  }
  if (!af_fits(source)) {
    r = af_unfitted(face, af, glyph, source, allocator ? allocator : face->allocator, out_outline, out_status,
        out_advance, error);
    gfnt_outline_destroy(source);
    return r;
  }
  r = af_glyph_load(face->allocator, source, false, &g);
  if (r == GFNT_OK && af->xy) {
    r = af_glyph_load(face->allocator, source, true, &gx);
  }
  if (r != GFNT_OK) {
    af_glyph_free(face->allocator, &g);
    gfnt_outline_destroy(source);
    return gfnt_error_set(error, r, 0, 0, glyph, "no memory for a hinted outline");
  }
  af_segments(&g, af->upem);
  script = af_script_of(af, glyph);
  af_link_segments(&g, af->upem, script->widest);
  nonbase = af->nonbase && glyph < af->glyph_count && (af->nonbase[glyph] & AF_NONBASE);
  adjust = af->nonbase && glyph < af->glyph_count ? af->nonbase[glyph] & (AF_ADJUST_UP | AF_ADJUST_DOWN) : 0;
  g.no_descender = af->nonbase && glyph < af->glyph_count && (af->nonbase[glyph] & AF_NO_DESCENDER);
  af_edges(&g, script->yscale, script->stdw);
  af_fit_edges(&g, af, script, nonbase, af->xy, af_mulfix(script->stdw, script->yscale), false);
  af_fit_points(&g, script);
  af_adjust_marks(&g, adjust);
  if (af->xy) {
    // x is fitted by the same code on the outline turned a quarter: no blue zones, the uncorrected scale and the
    // vertical standard width.
    memset(&xaxis, 0, sizeof xaxis);
    xaxis.present = true;
    xaxis.yscale = af->scale;
    xaxis.stdw = script->xstdw;
    xaxis.widest = script->xwidest;
    gx.x_axis = true;
    gx.run_scale = script->yscale;
    af_segments(&gx, af->upem);
    af_link_segments(&gx, af->upem, script->xwidest);
    af_edges(&gx, xaxis.yscale, xaxis.stdw);
    af_fit_edges(&gx, af, &xaxis, true, true, af_mulfix(xaxis.stdw, xaxis.yscale), true);
    af_fit_points(&gx, &xaxis);
  }
  if (af->xy && gx.edge_count > 1) {
    // The outline moves right by whole pixels only (below); the advance ends at the rightmost edge's fitted position
    // plus its scaled bearing, rounded, and a glyph with no advance (a mark) keeps none. With one x edge or none
    // nothing is moved and the advance is the scaled one, rounded: Liberation Sans Э, whose round right side is its
    // only x edge, has FreeType's advance at 9, 11 and 12 px only so (384, 512, 576), and over the default set this
    // matches FreeType's advance on 79 more glyphs and on 16 fewer, 9 of them Z, z and Greek Ζ, whose bar ends FreeType has
    // as x edges and this hinter does not.
    int32_t units = 0;
    const GFNT_Result measured = gfnt_face_glyph_advance(face, glyph, variation, &units, NULL);

    if (measured == GFNT_ERR_OOM) {
      // Without the advance the outline would be left where it is, a different fit.
      af_glyph_free(face->allocator, &g);
      af_glyph_free(face->allocator, &gx);
      gfnt_outline_destroy(source);
      return gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, glyph, "no memory for a glyph's advance");
    }
    if (measured == GFNT_OK) {
      int64_t old_advance = af_mulfix(units, af->scale);

      // The outline is moved right, by whole pixels, when its leftmost edge has moved left by half a pixel or more
      // (DejaVu Sans J at 12 px, whose hook's end goes 34/64 left: every point is a pixel right of where the fitting
      // put it). Moved the other way it stays: moving it left as well loses glyphs.
      int64_t d = af_pixround(gx.edges[0].pos - gx.edges[0].opos);

      xshift = d < 0 ? -d : 0;
      // A glyph whose leftmost edge began right of the origin keeps a left bearing: when that edge has ended left of
      // the origin, the outline moves one more pixel right (DejaVu Serif T at 11 px, whose bar's end goes from 7/64
      // to -11/64; a stem 4 units right of the origin at 14 px, with or without a point further left). Ended on the
      // origin, it moves only when the edge is the outline's leftmost point (Liberation Sans Bold Л at 12 px, from
      // 3/64 to 0), not when some point lies left of it, as y's arm does of its tail (DejaVu Serif y at 11 px, whose
      // tail's end goes from 23/64 to 0).
      int64_t leftmost = gx.out_y[0];

      for (size_t i = 1; i < g.n; ++i) {
        leftmost = gx.out_y[i] < leftmost ? gx.out_y[i] : leftmost;
      }
      int64_t left = gx.edges[0].pos + xshift;

      if (gx.edges[0].opos > 0 && (left < 0 || (left == 0 && leftmost == gx.edges[0].pos))) {
        xshift += 64;
      }
      // The same holds on the right: a glyph whose rightmost edge began left of the advance keeps a right bearing,
      // and the advance gains a pixel when the rounding has put it on or left of that edge (three stems at U+0259 of
      // latin-serifs at 20 px, the third's right side moved from 742/64 to 704/64 and the advance rounded to 704,
      // comes out at 768). Of the default set's glyphs whose x FreeType's matches, 43 then have another advance than
      // FreeType's, against 453 without the pixel; taking the rightmost point's bearing instead of the edge's gives 48.
      const AfEdge * right = &gx.edges[gx.edge_count - 1u];

      advance = af_pixround(right->pos + xshift + (old_advance - right->opos));
      if (old_advance > right->opos && advance <= right->pos + xshift) {
        advance += 64;
      }
      advance = units == 0 ? 0 : advance;
    }
  }
  r = gfnt_outline_create(allocator ? allocator : face->allocator, &result, error);
  for (size_t c = 0; r == GFNT_OK && c < g.contours; ++c) {
    r = gfnt_outline_begin_contour(result, error);
    for (size_t i = g.first[c]; r == GFNT_OK && i < g.first[c] + g.count[c]; ++i) {
      GFNT_Point p;
      GFNT_PointTag tag = GFNT_POINT_ON;
      GFNT_Point original;

      gfnt_outline_point_at(source, i, &original, &tag);
      p.x = af->xy ? (int32_t)(gx.out_y[i] + xshift) : (int32_t)af_mulfix(g.x[i], af->scale);
      p.y = (int32_t)g.out_y[i];
      r = gfnt_outline_add_point(result, p, tag, error);
    }
  }
  if (r == GFNT_OK) {
    result->space = GFNT_OUTLINE_PIXELS;
    *out_outline = result;
    result = NULL;
    *out_status = GFNT_HINT_STATUS_HINTED;
    if (out_advance) {
      int32_t units = 0;

      *out_advance = 0;
      if (advance >= 0) {
        *out_advance = (int32_t)advance;
      }
      else {
        const GFNT_Result measured = gfnt_face_glyph_advance(face, glyph, variation, &units, NULL);

        if (measured == GFNT_OK) {
          *out_advance = (int32_t)(af_pixround(af_mulfix(units, af->scale)));
        }
        else if (measured == GFNT_ERR_OOM) {
          gfnt_outline_destroy(*out_outline);
          *out_outline = NULL;
          r = gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, glyph, "no memory for a glyph's advance");
        }
      }
    }
  }
  af_glyph_free(face->allocator, &g);
  af_glyph_free(face->allocator, &gx);
  gfnt_outline_destroy(result);
  gfnt_outline_destroy(source);
  return r;
}
