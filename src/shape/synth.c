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
 * Capitals and positions, and their synthetic forms (CSS Fonts 4, 6.4
 * `font-variant-position` and 6.5 `font-variant-caps`; `font-synthesis-small-caps`
 * and `font-synthesis-position`, in the same module, say when synthesis is allowed).
 *
 * Small capitals. Each kind of letter a value turns into small capitals (the
 * lowercase letters, and for `all-*` the uppercase ones) takes the face's feature
 * for it when the feature list of the run's script has it ("The availability of
 * these glyphs is based on whether a given feature is defined or not in the
 * feature list of the font"), the fallback the section gives when it does not
 * (petite capitals to small ones, unicase to small capitals of the uppercase
 * letters), and otherwise synthetic small capitals: the letter mapped to
 * uppercase with the full case mappings `text-transform` uses (the language's
 * tailoring from the run's OpenType language), shaped as a stretch of its own
 * and drawn at a smaller size. A caseless character is never synthesized, and a
 * mark stays with the letter before it. The size is the face's x-height over its
 * cap height ("reduced to the size of lowercase letters"), or 0.7 where `OS/2`
 * does not give them. (Measured on a face with neither feature: Firefox draws
 * 0.8 of the size and Chromium 0.7, whatever the face; the section fixes no
 * number.)
 *
 * Positions. "if a variant glyph is not available for all the characters in the
 * run, simulated glyphs should be synthesized for all characters": the run is
 * shaped with and without `sups` (or `subs`), and a visible character whose
 * glyphs the feature leaves as they were has no variant. Then every glyph of the
 * run is drawn smaller and moved up by 0.34 em (or down by 0.20 em). The section
 * says how much smaller is for the user agent, "Because font-size: smaller is
 * often used ... the reduction can be much less" for small text: the scale is
 * 0.82 of the size up to 20 CSS pixels, two thirds from 45, and in between on the
 * line that joins them, which is what Firefox was measured to draw (Chromium
 * synthesizes none).
 */

#include "synth.h"

#include <ghoti.io/font/metrics.h>
#include <ghoti.io/unicode/case.h>
#include <ghoti.io/unicode/char.h>
#include <stdint.h>
#include <string.h>
#include "../core/fixed.h"
#include "plan.h"

/* What happens to one character. */
enum {
  SYNTH_KEEP = 0,   // as it is
  SYNTH_SMALL = 1,  // a synthetic small capital
  SYNTH_LOWER = 2   // lowercased, for the face's small capitals (unicase's fallback)
};

/* Whether the face has @p tag for the run's script and language. Want of memory is not "no":
   it is left in @p failed for the caller to report. */
static bool face_has(const GFNT_Face * face, const GFNT_ShapeOptions * options,
    GFNT_Tag tag, const GFNT_Allocator * allocator, GFNT_Result * failed) {
  GFNT_ShapeOptions o = *options;
  GFNT_ShapeFeature f = {tag, 1, 0, GFNT_SHAPE_END};
  GFNT_Plan plan;
  const GFNT_PlanFeature * pf;
  bool found;
  GFNT_Result built;

  o.caps = GFNT_CAPS_NORMAL;
  o.position = GFNT_POSITION_NORMAL;
  o.features = &f;
  o.feature_count = 1;
  built = gfnt_plan_build(face, &o, 1, &plan, allocator, NULL);
  if (built != GFNT_OK) {
    if (built == GFNT_ERR_OOM) {
      *failed = built;
    }
    return false;
  }
  pf = gfnt_plan_find(&plan, tag);
  found = pf && pf->found;
  gfnt_plan_free(&plan);
  return found;
}

/* Scales are 2.14 fixed point, as the library's other fractions of a size are: 1.0 is 16384. */
#define ONE 16384

GFNT_F2Dot14 gfnt_synthetic_small_caps_scale(const GFNT_Face * face) {
  const GFNT_Os2 * os2 = NULL;

  if (gfnt_face_os2(face, &os2, NULL) == GFNT_OK && os2 && os2->version >= 2
      && os2->x_height > 0 && os2->cap_height > 0
      && os2->x_height <= os2->cap_height) {
    return (GFNT_F2Dot14)(((int32_t)os2->x_height * ONE
                              + os2->cap_height / 2)
        / os2->cap_height);
  }
  return 11469;  // 0.7
}

GFNT_F2Dot14 gfnt_synthetic_position_scale(GFNT_F26Dot6 px) {
  const int32_t small = 13435;  // 0.82
  const int32_t large = 10923;  // two thirds
  const int32_t from = 20 * 64, to = 45 * 64;

  if (px <= 0) {
    return (GFNT_F2Dot14)large;
  }
  if (px <= from) {
    return (GFNT_F2Dot14)small;
  }
  if (px >= to) {
    return (GFNT_F2Dot14)large;
  }
  return (GFNT_F2Dot14)(small
      - ((small - large) * (int32_t)(px - from) + (to - from) / 2)
          / (to - from));
}

static GUNI_CaseTailoring tailoring_of(GFNT_Tag language) {
  if (language == GFNT_TAG('T', 'R', 'K', ' ')
      || language == GFNT_TAG('A', 'Z', 'E', ' ')) {
    return GUNI_LANG_TURKIC;
  }
  if (language == GFNT_TAG('L', 'T', 'H', ' ')) {
    return GUNI_LANG_LITHUANIAN;
  }
  return GUNI_LANG_NONE;
}

static bool is_mark(uint32_t cp) {
  GUNI_GeneralCategory gc = guni_general_category(cp);

  return gc == GUNI_GC_MN || gc == GUNI_GC_MC || gc == GUNI_GC_ME;
}

/* A character that has no glyph of its own to be a variant of. */
static bool invisible(uint32_t cp) {
  GUNI_GeneralCategory gc = guni_general_category(cp);

  return guni_has_property(cp, GUNI_PROP_WHITE_SPACE)
      || guni_has_property(cp, GUNI_PROP_DEFAULT_IGNORABLE_CODE_POINT)
      || gc == GUNI_GC_CC || gc == GUNI_GC_CF;
}

/* v times a 2.14 scale, rounded half away from zero. */
static int32_t scaled(int32_t v, GFNT_F2Dot14 s) {
  int64_t p = (int64_t)v * s;

  return (int32_t)(p >= 0 ? (p + ONE / 2) / ONE : -((-p + ONE / 2) / ONE));
}

/* The glyph indices of @p run in order of cluster (stable, so a cluster's own glyphs keep their order), and where each
 * cluster's begin in that order: @p at holds count + 1 entries. A cluster beyond the text is left out. */
static void by_cluster(const GFNT_ShapedRun * run, size_t count, size_t * at, size_t * order) {
  size_t i;

  memset(at, 0, (count + 1) * sizeof *at);
  for (i = 0; i < run->count; i++) {
    if (run->glyphs[i].cluster < count) {
      at[run->glyphs[i].cluster + 1]++;
    }
  }
  for (i = 0; i < count; i++) {
    at[i + 1] += at[i];
  }
  {
    size_t * fill = order + run->count;  // scratch after the order, one per cluster
    memcpy(fill, at, count * sizeof *fill);
    for (i = 0; i < run->count; i++) {
      if (run->glyphs[i].cluster < count) {
        order[fill[run->glyphs[i].cluster]++] = i;
      }
    }
  }
}

/* Whether every visible character of the text has a glyph the feature changed: the run shaped without (@p plain) and
 * with (@p varied) it, clusters compared. A cluster that merged into an earlier one (a ligature) is that cluster's
 * business, and one whose glyph count the feature changed was rewritten by it. Linear in the text and the runs.
 * @return GFNT_OK with @p out_all set, or GFNT_ERR_OOM. */
static GFNT_Result every_visible_varies(const uint32_t * codepoints, size_t count, const GFNT_ShapedRun * plain,
    const GFNT_ShapedRun * varied, const GFNT_Allocator * allocator, bool * out_all) {
  size_t * at_a = allocator->calloc_fn(allocator->ctx, count + 1, sizeof *at_a);
  size_t * at_b = allocator->calloc_fn(allocator->ctx, count + 1, sizeof *at_b);
  size_t * order_a = allocator->calloc_fn(allocator->ctx, plain->count + count + 1, sizeof *order_a);
  size_t * order_b = allocator->calloc_fn(allocator->ctx, varied->count + count + 1, sizeof *order_b);
  GFNT_Result r = GFNT_OK;
  size_t i;

  *out_all = true;
  if (!at_a || !at_b || !order_a || !order_b) {
    r = GFNT_ERR_OOM;
  }
  else {
    by_cluster(plain, count, at_a, order_a);
    by_cluster(varied, count, at_b, order_b);
    for (i = 0; i < count && *out_all; i++) {
      size_t na = at_a[i + 1] - at_a[i], nb = at_b[i + 1] - at_b[i], k;
      bool same = true;

      if (invisible(codepoints[i]) || is_mark(codepoints[i]) || na == 0 || na != nb) {
        continue;
      }
      for (k = 0; k < na && same; k++) {
        same = plain->glyphs[order_a[at_a[i] + k]].glyph == varied->glyphs[order_b[at_b[i] + k]].glyph;
      }
      *out_all = !same;
    }
  }
  allocator->free_fn(allocator->ctx, at_a);
  allocator->free_fn(allocator->ctx, at_b);
  allocator->free_fn(allocator->ctx, order_a);
  allocator->free_fn(allocator->ctx, order_b);
  return r;
}

/* The features of @p options over the stretch [from, to) of the mapped text, as ranges of that stretch. @p orig gives
 * each mapped character's index in the caller's text, @p extra the features this file adds, which come first so that
 * the caller's own can turn them off. */
static GFNT_ShapeFeature * stretch_features(const GFNT_ShapeOptions * options,
    const GFNT_ShapeFeature * extra, size_t extra_count, const size_t * orig,
    size_t from, size_t to, size_t * out_count,
    const GFNT_Allocator * allocator) {
  size_t n = extra_count + options->feature_count, k = 0, i;
  GFNT_ShapeFeature * out;

  *out_count = 0;
  if (n == 0) {
    return NULL;
  }
  out = allocator->calloc_fn(allocator->ctx, n, sizeof *out);
  if (!out) {
    return NULL;
  }
  for (i = 0; i < extra_count; i++) {
    out[k++] = extra[i];
  }
  for (i = 0; i < options->feature_count; i++) {
    const GFNT_ShapeFeature * f = &options->features[i];
    size_t s = from, e = from;

    while (s < to && orig[s] < f->start) {
      s++;
    }
    e = s;
    while (e < to && (f->end == GFNT_SHAPE_END || orig[e] < f->end)) {
      e++;
    }
    if (s == e) {
      continue;
    }
    out[k] = *f;
    out[k].start = s - from;
    out[k].end = e == to ? GFNT_SHAPE_END : e - from;
    k++;
  }
  *out_count = k;
  return out;
}

GFNT_Result gfnt_shape_synthesize(const GFNT_Face * face,
    const uint32_t * codepoints, size_t count,
    const GFNT_ShapeOptions * options, const GFNT_Allocator * allocator,
    GFNT_ShapedRun * out_run, GFNT_Error * error) {
  GFNT_ShapeOptions o;
  GFNT_ShapeFeature extra[4];
  size_t extra_count = 0;
  uint8_t lower_action = SYNTH_KEEP, upper_action = SYNTH_KEEP;
  bool position_synthetic = false;
  GFNT_Tag position_tag = 0;
  uint32_t * mapped = NULL;
  size_t * orig = NULL;
  uint8_t * small = NULL;
  size_t mapped_count = 0;
  GFNT_ShapedRun run;
  GFNT_Result result = GFNT_OK;
  bool rtl;
  size_t i;

  if (!face || !out_run || (count && !codepoints)) {
    return GFNT_ERR_INVALID;
  }
  if (!allocator) {
    allocator = gfnt_allocator_default();
  }
  memset(&run, 0, sizeof run);
  run.allocator = allocator;
  if (count == 0) {
    gfnt_error_clear(error);
    *out_run = run;
    return GFNT_OK;
  }
  // Every buffer below holds at most GUNI_CASE_MAX_EXPANSION entries per character, and one more.
  if (count >= SIZE_MAX / GUNI_CASE_MAX_EXPANSION / sizeof(size_t)) {
    return gfnt_error_set(error, GFNT_ERR_INVALID, 0, 0, GFNT_GLYPH_NONE, "a run too long to map its capitals");
  }
  o = *options;
  o.caps = GFNT_CAPS_NORMAL;
  o.position = GFNT_POSITION_NORMAL;
  if (!o.script) {
    o.script = gfnt_shape_script_of(codepoints, count);
  }
  rtl = o.direction == GFNT_DIRECTION_RTL || o.direction == GFNT_DIRECTION_BTT;

  // Capitals: the feature each kind of letter takes, or what stands in for it.
  {
    const bool may = !(options->forbid_synthesis & GFNT_SYNTHESIS_NO_SMALL_CAPS);
    const GFNT_Tag smcp = GFNT_TAG('s', 'm', 'c', 'p');
    const GFNT_Tag c2sc = GFNT_TAG('c', '2', 's', 'c');
    const GFNT_Tag pcap = GFNT_TAG('p', 'c', 'a', 'p');
    const GFNT_Tag c2pc = GFNT_TAG('c', '2', 'p', 'c');
    const GFNT_Tag unic = GFNT_TAG('u', 'n', 'i', 'c');
    const GFNT_Tag titl = GFNT_TAG('t', 'i', 't', 'l');
    const uint8_t synth = may ? SYNTH_SMALL : SYNTH_KEEP;
    GFNT_Tag lower_tag = 0, upper_tag = 0;

    switch (options->caps) {
    case GFNT_CAPS_SMALL:
    case GFNT_CAPS_ALL_SMALL:
    case GFNT_CAPS_PETITE:
    case GFNT_CAPS_ALL_PETITE: {
      const bool petite = options->caps == GFNT_CAPS_PETITE
          || options->caps == GFNT_CAPS_ALL_PETITE;
      const bool all = options->caps == GFNT_CAPS_ALL_SMALL
          || options->caps == GFNT_CAPS_ALL_PETITE;

      if (petite && face_has(face, &o, pcap, allocator, &result)) {
        lower_tag = pcap;
      }
      else if (face_has(face, &o, smcp, allocator, &result)) {
        lower_tag = smcp;
      }
      else {
        lower_action = synth;
      }
      if (all) {
        if (petite && face_has(face, &o, c2pc, allocator, &result)) {
          upper_tag = c2pc;
        }
        else if (face_has(face, &o, c2sc, allocator, &result)) {
          upper_tag = c2sc;
        }
        else {
          upper_action = synth;
        }
      }
      break;
    }
    case GFNT_CAPS_UNICASE:
      if (face_has(face, &o, unic, allocator, &result)) {
        lower_tag = unic;
      }
      else if (face_has(face, &o, smcp, allocator, &result)) {
        // "as if small-caps was applied only to lowercased uppercase letters"
        upper_action = SYNTH_LOWER;
        lower_tag = smcp;
      }
      else {
        upper_action = synth;
      }
      break;
    case GFNT_CAPS_TITLING:
      if (face_has(face, &o, titl, allocator, &result)) {
        lower_tag = titl;
      }
      break;
    case GFNT_CAPS_NORMAL:
    default:
      break;
    }
    if (result != GFNT_OK) {
      return gfnt_error_set(error, result, 0, 0, GFNT_GLYPH_NONE,
          "no memory to ask a face for its capital features");
    }
    if (lower_tag) {
      extra[extra_count++] = (GFNT_ShapeFeature){lower_tag, 1, 0, GFNT_SHAPE_END};
    }
    if (upper_tag) {
      extra[extra_count++] = (GFNT_ShapeFeature){upper_tag, 1, 0, GFNT_SHAPE_END};
    }
  }

  // Positions: the variant glyphs, if the face has one for every visible
  // character, else (when allowed) the synthetic forms for all of them.
  if (options->position != GFNT_POSITION_NORMAL) {
    GFNT_ShapeFeature f;
    GFNT_ShapeOptions p = o;
    GFNT_ShapedRun plain, varied;
    GFNT_ShapeFeature * both;

    position_tag = options->position == GFNT_POSITION_SUPER
        ? GFNT_TAG('s', 'u', 'p', 's') : GFNT_TAG('s', 'u', 'b', 's');
    f = (GFNT_ShapeFeature){position_tag, 1, 0, GFNT_SHAPE_END};
    if (!(options->forbid_synthesis & GFNT_SYNTHESIS_NO_POSITION)) {
      memset(&plain, 0, sizeof plain);
      memset(&varied, 0, sizeof varied);
      result = gfnt_face_shape_core(face, codepoints, count, &o, allocator,
          &plain, error);
      if (result != GFNT_OK) {
        return result;
      }
      both = allocator->calloc_fn(allocator->ctx, o.feature_count + 1,
          sizeof *both);
      if (!both) {
        gfnt_shaped_run_free(&plain);
        return gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, GFNT_GLYPH_NONE,
            "no memory for the features of a run");
      }
      both[0] = f;
      if (o.feature_count) {
        memcpy(both + 1, o.features, o.feature_count * sizeof *both);
      }
      p.features = both;
      p.feature_count = o.feature_count + 1;
      result = gfnt_face_shape_core(face, codepoints, count, &p, allocator,
          &varied, error);
      allocator->free_fn(allocator->ctx, both);
      if (result != GFNT_OK) {
        gfnt_shaped_run_free(&plain);
        return result;
      }
      {
        bool all = true;

        result = every_visible_varies(codepoints, count, &plain, &varied, allocator, &all);
        position_synthetic = !all;
      }
      gfnt_shaped_run_free(&plain);
      gfnt_shaped_run_free(&varied);
      if (result != GFNT_OK) {
        return gfnt_error_set(error, result, 0, 0, GFNT_GLYPH_NONE, "no memory to compare a run's positions");
      }
    }
    if (!position_synthetic) {
      extra[extra_count++] = f;
    }
  }

  // The text as the shaper sees it: each character, mapped where it is a
  // synthetic small capital (or lowercased), with where it came from.
  mapped = allocator->calloc_fn(allocator->ctx,
      count * GUNI_CASE_MAX_EXPANSION, sizeof *mapped);
  orig = allocator->calloc_fn(allocator->ctx,
      count * GUNI_CASE_MAX_EXPANSION, sizeof *orig);
  small = allocator->calloc_fn(allocator->ctx,
      count * GUNI_CASE_MAX_EXPANSION, sizeof *small);
  if (!mapped || !orig || !small) {
    result = gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, GFNT_GLYPH_NONE,
        "no memory for the capitals of a run");
    goto done;
  }
  {
    const GUNI_CaseTailoring tailoring = tailoring_of(o.language);
    uint8_t last = SYNTH_KEEP;

    for (i = 0; i < count; i++) {
      const uint32_t cp = codepoints[i];
      uint8_t action = SYNTH_KEEP;
      uint32_t out[GUNI_CASE_MAX_EXPANSION];
      size_t n = 1, k;

      out[0] = cp;
      if (i > 0 && is_mark(cp)) {
        action = last == SYNTH_SMALL ? SYNTH_SMALL : SYNTH_KEEP;
      }
      else if (guni_has_property(cp, GUNI_PROP_CHANGES_WHEN_UPPERCASED)) {
        action = lower_action;
        if (action == SYNTH_SMALL
            && guni_to_upper_at(codepoints, count, i, tailoring, out,
                   GUNI_CASE_MAX_EXPANSION, &n) != GUNI_OK) {
          out[0] = cp;
          n = 1;
        }
      }
      else if (guni_has_property(cp, GUNI_PROP_UPPERCASE)
          && guni_has_property(cp, GUNI_PROP_CASED)) {
        action = upper_action;
        if (action == SYNTH_LOWER
            && guni_to_lower_at(codepoints, count, i, tailoring, out,
                   GUNI_CASE_MAX_EXPANSION, &n) != GUNI_OK) {
          out[0] = cp;
          n = 1;
        }
      }
      last = action;
      for (k = 0; k < n; k++) {
        mapped[mapped_count] = out[k];
        orig[mapped_count] = i;
        small[mapped_count] = action == SYNTH_SMALL;
        mapped_count++;
      }
    }
  }

  // Shape each stretch of synthetic small capitals, and each stretch between
  // them, on its own, and put the glyphs together in the order they are drawn.
  {
    const GFNT_F2Dot14 sc_scale = gfnt_synthetic_small_caps_scale(face);
    size_t from = 0, total = 0, at = 0, parts = 0, p;
    GFNT_ShapedRun * pieces;
    size_t * starts;
    bool any_small = false;

    for (i = 0; i < mapped_count; i++) {
      parts += i == 0 || small[i] != small[i - 1];
    }
    pieces = allocator->calloc_fn(allocator->ctx, parts, sizeof *pieces);
    starts = allocator->calloc_fn(allocator->ctx, parts, sizeof *starts);
    if (!pieces || !starts) {
      allocator->free_fn(allocator->ctx, pieces);
      allocator->free_fn(allocator->ctx, starts);
      result = gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, GFNT_GLYPH_NONE,
          "no memory for the stretches of a run");
      goto done;
    }
    for (p = 0; p < parts; p++) {
      size_t to = from + 1, fc = 0;
      GFNT_ShapeOptions s = o;
      GFNT_ShapeFeature * fs;
      uint32_t beside[2];

      while (to < mapped_count && small[to] == small[from]) {
        to++;
      }
      fs = stretch_features(options, extra, extra_count, orig, from, to, &fc,
          allocator);
      if (!fs && extra_count + options->feature_count) {
        result = gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, GFNT_GLYPH_NONE,
            "no memory for the features of a run");
      }
      else {
        s.features = fs;
        s.feature_count = fc;
        gfnt_shape_context_cut(&o, mapped, mapped_count, from, to, beside, &s);
        result = gfnt_face_shape_core(face, mapped + from, to - from, &s,
            allocator, &pieces[p], error);
      }
      allocator->free_fn(allocator->ctx, fs);
      if (result != GFNT_OK) {
        break;
      }
      starts[p] = from;
      total += pieces[p].count;
      from = to;
    }
    if (result == GFNT_OK) {
      run.glyphs = allocator->calloc_fn(allocator->ctx, total ? total : 1,
          sizeof *run.glyphs);
      if (!run.glyphs) {
        result = gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, GFNT_GLYPH_NONE,
            "no memory for the shaped run");
      }
    }
    if (result == GFNT_OK) {
      for (p = 0; p < parts; p++) {
        // Right to left (and bottom to top), the last stretch is drawn first.
        const size_t q = rtl ? parts - 1 - p : p;
        const GFNT_ShapedRun * r = &pieces[q];
        size_t g;

        for (g = 0; g < r->count; g++) {
          GFNT_ShapedGlyph sg = r->glyphs[g];

          sg.cluster = (uint32_t)orig[starts[q] + sg.cluster];
          if (small[starts[q]]) {
            sg.x_advance = scaled(sg.x_advance, sc_scale);
            sg.y_advance = scaled(sg.y_advance, sc_scale);
            sg.x_offset = scaled(sg.x_offset, sc_scale);
            sg.y_offset = scaled(sg.y_offset, sc_scale);
            sg.synthetic |= GFNT_SYNTHETIC_SMALL_CAP;
            any_small = true;
          }
          run.glyphs[at++] = sg;
        }
        run.gsub_lookups += r->gsub_lookups;
        run.gpos_lookups += r->gpos_lookups;
      }
      run.count = at;
      run.script = parts ? pieces[0].script : 0;
      run.language = parts ? pieces[0].language : 0;
      run.small_caps_scale = any_small ? sc_scale : 0;
    }
    for (p = 0; p < parts; p++) {
      gfnt_shaped_run_free(&pieces[p]);
    }
    allocator->free_fn(allocator->ctx, pieces);
    allocator->free_fn(allocator->ctx, starts);
    if (result != GFNT_OK) {
      gfnt_shaped_run_free(&run);
      goto done;
    }
  }

  // Synthetic sub- and superscripts: every glyph smaller, and moved off the baseline.
  if (position_synthetic) {
    const GFNT_F26Dot6 px = options->font_size_px > 0
        ? options->font_size_px
        : (GFNT_F26Dot6)((int64_t)options->ppem * 64);
    const GFNT_F2Dot14 scale = gfnt_synthetic_position_scale(px);
    uint16_t upem = 0;
    int32_t shift;
    const bool vertical = o.direction == GFNT_DIRECTION_TTB
        || o.direction == GFNT_DIRECTION_BTT;

    if (gfnt_face_units_per_em(face, &upem, NULL) != GFNT_OK || upem == 0) {
      upem = 1000;
    }
    shift = options->position == GFNT_POSITION_SUPER
        ? (34 * (int32_t)upem + 50) / 100
        : -((20 * (int32_t)upem + 50) / 100);
    for (i = 0; i < run.count; i++) {
      GFNT_ShapedGlyph * sg = &run.glyphs[i];

      sg->x_advance = scaled(sg->x_advance, scale);
      sg->y_advance = scaled(sg->y_advance, scale);
      sg->x_offset = scaled(sg->x_offset, scale);
      sg->y_offset = scaled(sg->y_offset, scale);
      if (vertical) {
        sg->x_offset = gfnt_add_clamp32(sg->x_offset, shift);
      }
      else {
        sg->y_offset = gfnt_add_clamp32(sg->y_offset, shift);
      }
      sg->synthetic |= GFNT_SYNTHETIC_POSITION;
    }
    run.position_scale = scale;
  }
  gfnt_error_clear(error);
  *out_run = run;
  result = GFNT_OK;

done:
  allocator->free_fn(allocator->ctx, mapped);
  allocator->free_fn(allocator->ctx, orig);
  allocator->free_fn(allocator->ctx, small);
  return result;
}

/* --- a horizontal composition in one em (CSS Writing Modes 4, `text-combine-upright`) --- */

static int64_t run_width(const GFNT_ShapedRun * run) {
  int64_t w = 0;
  size_t i;

  for (i = 0; i < run->count; i++) {
    w += run->glyphs[i].x_advance;
  }
  return w;
}

GFNT_Result gfnt_shape_combine(const GFNT_Face * face,
    const uint32_t * codepoints, size_t count,
    const GFNT_ShapeOptions * options, const GFNT_Allocator * allocator,
    GFNT_ShapedRun * out_run, GFNT_Error * error) {
  GFNT_ShapeOptions o = *options;
  GFNT_ShapedRun run, varied;
  GFNT_ShapeFeature * with = NULL;
  uint16_t upem = 0;
  size_t units = 0, i;
  GFNT_Result result;

  if (!face || !out_run || (count && !codepoints)) {
    return GFNT_ERR_INVALID;
  }
  if (!allocator) {
    allocator = gfnt_allocator_default();
  }
  if (gfnt_face_units_per_em(face, &upem, NULL) != GFNT_OK || upem == 0) {
    upem = 1000;
  }
  // "composed horizontally (ignoring letter-spacing and any forced line breaks,
  // but using the specified font settings)": a horizontal run, from right to left where
  // the caller says so, with capitals and positions as asked.
  o.combine_upright = false;
  if (o.direction != GFNT_DIRECTION_RTL) {
    o.direction = GFNT_DIRECTION_LTR;
  }
  memset(&run, 0, sizeof run);
  result = gfnt_face_shape(face, codepoints, count, &o, allocator, &run, error);
  if (result != GFNT_OK || run_width(&run) <= upem) {
    if (result == GFNT_OK) {
      *out_run = run;
    }
    return result;
  }
  // Too wide: the width variant for that many characters, if the face has it
  // for every one of them.
  for (i = 0; i < count; i++) {
    units += !invisible(codepoints[i]) && !is_mark(codepoints[i]);
  }
  if (units >= 2) {
    const GFNT_Tag tag = units == 2 ? GFNT_TAG('h', 'w', 'i', 'd')
        : units == 3 ? GFNT_TAG('t', 'w', 'i', 'd') : GFNT_TAG('q', 'w', 'i', 'd');

    with = allocator->calloc_fn(allocator->ctx, o.feature_count + 1, sizeof *with);
    if (!with) {
      gfnt_shaped_run_free(&run);
      return gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, GFNT_GLYPH_NONE,
          "no memory for the features of a run");
    }
    with[0] = (GFNT_ShapeFeature){tag, 1, 0, GFNT_SHAPE_END};
    if (o.feature_count) {
      memcpy(with + 1, o.features, o.feature_count * sizeof *with);
    }
    o.features = with;
    o.feature_count++;
    memset(&varied, 0, sizeof varied);
    result = gfnt_face_shape(face, codepoints, count, &o, allocator, &varied,
        error);
    allocator->free_fn(allocator->ctx, with);
    if (result != GFNT_OK) {
      gfnt_shaped_run_free(&run);
      return result;
    }
    {
      bool all = false;

      result = every_visible_varies(codepoints, count, &run, &varied, allocator, &all);
      if (result != GFNT_OK) {
        gfnt_shaped_run_free(&run);
        gfnt_shaped_run_free(&varied);
        return gfnt_error_set(error, result, 0, 0, GFNT_GLYPH_NONE,
            "no memory to compare a run's width variants");
      }
      if (all) {
        gfnt_shaped_run_free(&run);
        run = varied;
      }
      else {
        gfnt_shaped_run_free(&varied);
      }
    }
  }
  // Whatever is still wider than the em is compressed to it.
  {
    const int64_t width = run_width(&run);

    if (width > upem) {
      const GFNT_F2Dot14 scale = (GFNT_F2Dot14)(((int64_t)upem * ONE) / width);

      for (i = 0; i < run.count; i++) {
        run.glyphs[i].x_advance = scaled(run.glyphs[i].x_advance, scale);
        run.glyphs[i].x_offset = scaled(run.glyphs[i].x_offset, scale);
      }
      // Rounding each advance can leave the sum a unit or two over: the last takes it.
      // From the last glyph that has that much advance to give: a mark after the last base has none, and must not go negative.
      if (run.count && run_width(&run) > upem) {
        const int32_t excess = (int32_t)(run_width(&run) - upem);
        size_t g = run.count;

        while (g > 0 && run.glyphs[g - 1].x_advance < excess) {
          g--;
        }
        if (g > 0) {
          run.glyphs[g - 1].x_advance = gfnt_add_clamp32(run.glyphs[g - 1].x_advance, -(int64_t)excess);
        }
      }
      run.combine_scale = scale;
    }
  }
  *out_run = run;
  return GFNT_OK;
}
