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
 * A static instance of a variable font: every variation resolved at one location
 * and written as a font with no variation tables (::gfnt_write_instance()).
 *
 * A `glyf` face stays `glyf`: each glyph's points and composite offsets are moved
 * by `gvar` and rounded to the integers the format stores, and the bounding boxes
 * and side bearings are made from what was written. A `CFF2` face becomes a
 * CID-keyed `CFF ` with glyph id as CID: the outline and the stem hints are read
 * at the location and written as Type 2 charstrings, and each Private DICT's
 * blended parameters as numbers.
 */

#include <ghoti.io/font/charstring.h>
#include <ghoti.io/font/cvt.h>
#include <ghoti.io/font/metrics.h>
#include <ghoti.io/font/name.h>
#include <ghoti.io/font/outline.h>
#include <ghoti.io/font/write.h>
#include <stdio.h>
#include <string.h>
#include "../core/fixed.h"
#include "../glyf/glyf.h"
#include "../outline/outline.h"
#include "../reader/reader.h"
#include "../sfnt/sfnt.h"
#include "../var/gvar.h"
#include "../var/metvar.h"
#include "write.h"

#define T(a, b, c, d) GFNT_TAG(a, b, c, d)
#define MAX_TABLES 40

/** A table of the instance that is rewritten rather than borrowed. */
enum {
  B_HEAD, B_HHEA, B_MAXP, B_HMTX, B_OS2, B_POST, B_VHEA, B_VMTX, B_VORG,
  B_GLYF, B_LOCA, B_CFF, B_CVT, B_GASP, B_COUNT
};

typedef struct Instance {
  const GFNT_Face * face;
  const GFNT_Variation * variation;  // NULL at the default
  const GFNT_Limits * limits;
  const GFNT_Allocator * a;
  GFNT_Error * error;
  size_t count;                       // glyphs
  uint16_t upem;
  GFNT_WBuf b[B_COUNT];
  uint32_t * offsets;                 // glyf: count + 1
  int32_t * boxes;                    // x_min, y_min, x_max, y_max per glyph
  uint8_t * empty;                    // nothing drawn
  int32_t * advances;
  int32_t * bearings;
  int32_t * pp1;                      // glyf: the first phantom point, moved
  uint8_t * composite;
} Instance;

static GFNT_Result fail(Instance * s, GFNT_Result code, GFNT_Tag table, uint32_t glyph,
    const char * why) {
  return gfnt_error_set(s->error, code, table, 0, glyph, why);
}

static bool table_bytes(const GFNT_Face * face, GFNT_Tag tag, const uint8_t ** out,
    size_t * out_length) {
  GFNT_Reader reader;

  if (!gfnt_face_has_table(face, tag)
      || gfnt_face_table_reader(face, tag, &reader, NULL) != GFNT_OK
      || gfnt_read_bytes(&reader, reader.length, out) != GFNT_OK) {
    return false;
  }
  *out_length = reader.length;
  return true;
}

/** Copy a source table into its buffer, when the face has it with at least @p need bytes. */
static bool copy_in(Instance * s, int which, GFNT_Tag tag, size_t need) {
  const uint8_t * p;
  size_t n;

  if (!table_bytes(s->face, tag, &p, &n) || n < need) {
    return false;
  }
  gfnt_wbuf_bytes(&s->b[which], p, n);
  return !s->b[which].oom;
}

static uint32_t get16(const uint8_t * p) {
  return ((uint32_t)p[0] << 8) | p[1];
}

static int32_t gets16(const uint8_t * p) {
  return (int16_t)get16(p);
}

/** A delta of ::GFNT_GVAR_FRACTION_BITS fraction added to a value, rounded once. */
static int32_t moved(const Instance * s, int32_t value, int64_t delta) {
  return gfnt_saturate32((int64_t)value
      + gfnt_round_shift_mode(delta, GFNT_GVAR_FRACTION_BITS,
          s->variation ? s->variation->delta_rounding : (GFNT_DeltaRounding)0));
}

static int32_t clamp_s16(int32_t v) {
  return v < -32768 ? -32768 : v > 32767 ? 32767 : v;
}

static int32_t floor64(int32_t v) {
  return (v >= 0 ? v : v - (GFNT_F26DOT6_ONE - 1)) / GFNT_F26DOT6_ONE;
}

static int32_t ceil64(int32_t v) {
  return (v > 0 ? v + (GFNT_F26DOT6_ONE - 1) : v) / GFNT_F26DOT6_ONE;
}

/** The integer box around every point of an outline, or false when it has none. */
static bool outline_box(const GFNT_Outline * o, int32_t box[4]) {
  int32_t x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
  size_t i;

  for (i = 0; i < o->point_count; ++i) {
    x0 = o->points[i].x < x0 ? o->points[i].x : x0;
    y0 = o->points[i].y < y0 ? o->points[i].y : y0;
    x1 = o->points[i].x > x1 ? o->points[i].x : x1;
    y1 = o->points[i].y > y1 ? o->points[i].y : y1;
  }
  if (!o->point_count) {
    memset(box, 0, 4 * sizeof box[0]);
    return false;
  }
  box[0] = floor64(x0);
  box[1] = floor64(y0);
  box[2] = ceil64(x1);
  box[3] = ceil64(y1);
  return true;
}

/* ---- TrueType outlines ---------------------------------------------------- */

/** The source bytes of one glyph's description; empty when it draws nothing. */
static GFNT_Result glyph_bytes(Instance * s, uint32_t glyph, const uint8_t ** out,
    size_t * out_length) {
  const uint8_t * table;
  size_t n;
  size_t offset = 0;
  size_t length = 0;
  GFNT_Result result = gfnt_loca_range(s->face, glyph, &offset, &length, s->error);

  if (result != GFNT_OK) {
    return result;
  }
  *out = NULL;
  *out_length = 0;
  if (!length) {
    return GFNT_OK;
  }
  if (!table_bytes(s->face, T('g', 'l', 'y', 'f'), &table, &n) || offset > n
      || length > n - offset || length < 10) {
    return fail(s, GFNT_ERR_CORRUPT, T('g', 'l', 'y', 'f'), glyph,
        "a glyph description that is cut short");
  }
  *out = table + offset;
  *out_length = length;
  return GFNT_OK;
}

static void box_bytes(GFNT_WBuf * out, const int32_t box[4]) {
  size_t i;

  for (i = 0; i < 4; ++i) {
    gfnt_wbuf_u16(out, (uint32_t)clamp_s16(box[i]));
  }
}

/** One simple glyph, with its points moved. */
static GFNT_Result write_simple(Instance * s, uint32_t glyph, const uint8_t * data,
    size_t length, GFNT_Outline * o) {
  const size_t nc = o->contour_count;
  const size_t n = o->point_count;
  const GFNT_Allocator * a = s->a;
  GFNT_GvarPoints points = {0};
  int32_t * original = NULL;
  int64_t * delta = NULL;
  size_t * ends = NULL;
  uint8_t * flags = NULL;
  GFNT_WBuf * out = &s->b[B_GLYF];
  int32_t box[4];
  size_t ilen_at = 10 + 2 * nc;
  size_t ilen;
  size_t first_flag;
  GFNT_Result result = GFNT_OK;
  size_t i;
  int32_t previous_x = 0;
  int32_t previous_y = 0;

  if (ilen_at + 2 > length) {
    return fail(s, GFNT_ERR_CORRUPT, T('g', 'l', 'y', 'f'), glyph, "a cut simple glyph");
  }
  ilen = get16(data + ilen_at);
  first_flag = ilen_at + 2 + ilen;
  if (first_flag > length) {
    return fail(s, GFNT_ERR_CORRUPT, T('g', 'l', 'y', 'f'), glyph,
        "instructions that run past the glyph");
  }
  original = a->calloc_fn(a->ctx, n * 2 + 1, sizeof *original);
  delta = a->calloc_fn(a->ctx, (n + GFNT_GVAR_PHANTOM_POINTS) * 2, sizeof *delta);
  ends = a->calloc_fn(a->ctx, nc + 1, sizeof *ends);
  flags = a->calloc_fn(a->ctx, n + 1, 1);
  if (!original || !delta || !ends || !flags) {
    result = fail(s, GFNT_ERR_OOM, T('g', 'l', 'y', 'f'), glyph, "a glyph's points");
    goto done;
  }
  for (i = 0; i < n; ++i) {
    original[i] = o->points[i].x / GFNT_F26DOT6_ONE;
    original[n + i] = o->points[i].y / GFNT_F26DOT6_ONE;
  }
  if (nc) {
    memcpy(ends, o->contours, nc * sizeof *ends);
  }
  if (s->variation && gfnt_face_has_table(s->face, T('g', 'v', 'a', 'r')) && n) {
    points.count = n;
    points.x = original;
    points.y = original + n;
    points.contour_ends = ends;
    points.contour_count = nc;
    result = gfnt_gvar_glyph_deltas(s->face, glyph, s->variation->coords,
        s->variation->count, &points, delta, delta + n + GFNT_GVAR_PHANTOM_POINTS,
        s->error);
    if (result != GFNT_OK) {
      goto done;
    }
  }
  for (i = 0; i < n; ++i) {
    o->points[i].x = gfnt_saturate32((int64_t)clamp_s16(moved(s, original[i], delta[i]))
        * GFNT_F26DOT6_ONE);
    o->points[i].y = gfnt_saturate32((int64_t)clamp_s16(moved(s, original[n + i],
        delta[n + GFNT_GVAR_PHANTOM_POINTS + i])) * GFNT_F26DOT6_ONE);
  }
  (void)outline_box(o, box);
  memcpy(s->boxes + 4 * (size_t)glyph, box, sizeof box);
  s->empty[glyph] = n == 0;

  gfnt_wbuf_u16(out, (uint32_t)nc);
  box_bytes(out, box);
  for (i = 0; i < nc; ++i) {
    gfnt_wbuf_u16(out, (uint32_t)(o->contours[i] - 1));
  }
  gfnt_wbuf_u16(out, (uint32_t)ilen);
  gfnt_wbuf_bytes(out, data + ilen_at + 2, ilen);
  // Flags first, then every x, then every y.
  for (i = 0; i < n; ++i) {
    const int32_t x = o->points[i].x / GFNT_F26DOT6_ONE;
    const int32_t y = o->points[i].y / GFNT_F26DOT6_ONE;
    const int32_t dx = x - previous_x;
    const int32_t dy = y - previous_y;
    uint8_t f = o->tags[i] == GFNT_POINT_ON ? 0x01 : 0;

    if (dx == 0) {
      f |= 0x10;
    }
    else if (dx >= -255 && dx <= 255) {
      f |= (uint8_t)(0x02 | (dx > 0 ? 0x10 : 0));
    }
    if (dy == 0) {
      f |= 0x20;
    }
    else if (dy >= -255 && dy <= 255) {
      f |= (uint8_t)(0x04 | (dy > 0 ? 0x20 : 0));
    }
    // OVERLAP_SIMPLE, which only the first flag carries.
    if (i == 0 && first_flag < length) {
      f |= (uint8_t)(data[first_flag] & 0x40);
    }
    flags[i] = f;
    previous_x = x;
    previous_y = y;
  }
  for (i = 0; i < n;) {
    size_t run = 1;

    while (i + run < n && run < 256 && flags[i + run] == flags[i]) {
      ++run;
    }
    if (run > 1) {
      gfnt_wbuf_u8(out, flags[i] | 0x08u);
      gfnt_wbuf_u8(out, (uint32_t)(run - 1));
    }
    else {
      gfnt_wbuf_u8(out, flags[i]);
    }
    i += run;
  }
  for (int axis = 0; axis < 2; ++axis) {
    const uint8_t shortbit = axis ? 0x04 : 0x02;
    const uint8_t samebit = axis ? 0x20 : 0x10;
    int32_t previous = 0;

    for (i = 0; i < n; ++i) {
      const int32_t v = (axis ? o->points[i].y : o->points[i].x) / GFNT_F26DOT6_ONE;
      const int32_t d = v - previous;

      if (flags[i] & shortbit) {
        gfnt_wbuf_u8(out, (uint32_t)(d < 0 ? -d : d));
      }
      else if (!(flags[i] & samebit)) {
        if (d < -32768 || d > 32767) {
          result = fail(s, GFNT_ERR_UNSUPPORTED, T('g', 'l', 'y', 'f'), glyph,
              "a step between points wider than glyf can state");
          goto done;
        }
        gfnt_wbuf_u16(out, (uint32_t)d);
      }
      previous = v;
    }
  }
done:
  a->free_fn(a->ctx, original);
  a->free_fn(a->ctx, delta);
  a->free_fn(a->ctx, ends);
  a->free_fn(a->ctx, flags);
  return result;
}

/** Bytes of one component record after its flags and glyph, from its flags. */
static size_t transform_bytes(uint16_t flags) {
  if (flags & GFNT_GLYF_HAVE_SCALE) {
    return 2;
  }
  if (flags & GFNT_GLYF_HAVE_XY_SCALE) {
    return 4;
  }
  return (flags & GFNT_GLYF_HAVE_TWO_BY_TWO) ? 8 : 0;
}

/** One composite glyph, with its components' offsets moved. Its box is filled in later. */
static GFNT_Result write_composite(Instance * s, uint32_t glyph, const uint8_t * data,
    size_t length) {
  const GFNT_Allocator * a = s->a;
  GFNT_GvarPoints points = {0};
  GFNT_WBuf * out = &s->b[B_GLYF];
  int64_t * delta = NULL;
  size_t n = 0;
  size_t at = 10;
  uint16_t flags;
  GFNT_Result result = GFNT_OK;
  bool instructions = false;
  size_t i;
  static const int32_t none[4] = {0, 0, 0, 0};

  do {
    size_t need;

    if (at + 4 > length) {
      return fail(s, GFNT_ERR_CORRUPT, T('g', 'l', 'y', 'f'), glyph, "a cut composite glyph");
    }
    flags = (uint16_t)get16(data + at);
    need = 4 + ((flags & GFNT_GLYF_ARGS_ARE_WORDS) ? 4 : 2) + transform_bytes(flags);
    if (at + need > length) {
      return fail(s, GFNT_ERR_CORRUPT, T('g', 'l', 'y', 'f'), glyph, "a cut composite glyph");
    }
    instructions = instructions || (flags & GFNT_GLYF_HAVE_INSTRUCTIONS);
    at += need;
    ++n;
  } while (flags & GFNT_GLYF_MORE_COMPONENTS);

  delta = a->calloc_fn(a->ctx, (n + GFNT_GVAR_PHANTOM_POINTS) * 2, sizeof *delta);
  if (!delta) {
    return fail(s, GFNT_ERR_OOM, T('g', 'l', 'y', 'f'), glyph, "a composite's deltas");
  }
  if (s->variation && gfnt_face_has_table(s->face, T('g', 'v', 'a', 'r'))) {
    points.count = n;
    result = gfnt_gvar_glyph_deltas(s->face, glyph, s->variation->coords,
        s->variation->count, &points, delta, delta + n + GFNT_GVAR_PHANTOM_POINTS,
        s->error);
    if (result != GFNT_OK) {
      a->free_fn(a->ctx, delta);
      return result;
    }
  }
  gfnt_wbuf_u16(out, 0xFFFFu);
  box_bytes(out, none);
  at = 10;
  for (i = 0; i < n; ++i) {
    const uint8_t * record = data + at;
    int32_t arg1;
    int32_t arg2;
    size_t args;

    flags = (uint16_t)get16(record);
    args = (flags & GFNT_GLYF_ARGS_ARE_WORDS) ? 4 : 2;
    if (flags & GFNT_GLYF_ARGS_ARE_WORDS) {
      arg1 = (flags & GFNT_GLYF_ARGS_ARE_XY) ? gets16(record + 4) : (int32_t)get16(record + 4);
      arg2 = (flags & GFNT_GLYF_ARGS_ARE_XY) ? gets16(record + 6) : (int32_t)get16(record + 6);
    }
    else {
      arg1 = (flags & GFNT_GLYF_ARGS_ARE_XY) ? (int8_t)record[4] : record[4];
      arg2 = (flags & GFNT_GLYF_ARGS_ARE_XY) ? (int8_t)record[5] : record[5];
    }
    if (flags & GFNT_GLYF_ARGS_ARE_XY) {
      arg1 = clamp_s16(moved(s, arg1, delta[i]));
      arg2 = clamp_s16(moved(s, arg2, delta[n + GFNT_GVAR_PHANTOM_POINTS + i]));
      if (arg1 < -128 || arg1 > 127 || arg2 < -128 || arg2 > 127) {
        flags |= GFNT_GLYF_ARGS_ARE_WORDS;
      }
    }
    gfnt_wbuf_u16(out, flags);
    gfnt_wbuf_bytes(out, record + 2, 2);
    if (flags & GFNT_GLYF_ARGS_ARE_WORDS) {
      gfnt_wbuf_u16(out, (uint32_t)arg1);
      gfnt_wbuf_u16(out, (uint32_t)arg2);
    }
    else {
      gfnt_wbuf_u8(out, (uint32_t)arg1);
      gfnt_wbuf_u8(out, (uint32_t)arg2);
    }
    gfnt_wbuf_bytes(out, record + 4 + args, transform_bytes(flags));
    at += 4 + args + transform_bytes(flags);
  }
  if (instructions) {
    if (at + 2 > length || get16(data + at) > length - at - 2) {
      result = fail(s, GFNT_ERR_CORRUPT, T('g', 'l', 'y', 'f'), glyph,
          "a composite's instructions run past it");
    }
    else {
      gfnt_wbuf_bytes(out, data + at, 2 + get16(data + at));
    }
  }
  s->composite[glyph] = 1;
  a->free_fn(a->ctx, delta);
  return result;
}

static GFNT_Result build_glyf(Instance * s) {
  GFNT_Outline * o = NULL;
  GFNT_Result result = gfnt_outline_create(s->a, &o, s->error);
  // A face may vary only its other tables, and then every outline is the default's.
  const GFNT_Variation * moving = gfnt_face_has_table(s->face, T('g', 'v', 'a', 'r'))
      ? s->variation : NULL;
  uint32_t g;

  for (g = 0; result == GFNT_OK && g < s->count; ++g) {
    const uint8_t * data = NULL;
    size_t length = 0;

    s->offsets[g] = (uint32_t)s->b[B_GLYF].length;
    s->empty[g] = 1;
    {
      int32_t stored = 0;
      int64_t delta = 0;

      result = gfnt_glyf_placement(s->face, g, moving, &stored, &delta, s->error);
      s->pp1[g] = moved(s, stored, delta);
    }
    if (result == GFNT_OK) {
      result = glyph_bytes(s, g, &data, &length);
    }
    if (result != GFNT_OK || !length) {
      continue;
    }
    if (gets16(data) < 0) {
      result = write_composite(s, g, data, length);
    }
    else {
      gfnt_outline_clear(o);
      result = gfnt_glyf_load_unplaced(s->face, g, NULL, o, s->error);
      if (result == GFNT_OK) {
        result = write_simple(s, g, data, length, o);
      }
    }
    gfnt_wbuf_align(&s->b[B_GLYF], 4);
    if (result == GFNT_OK
        && (s->b[B_GLYF].oom || s->b[B_GLYF].length > s->limits->max_blob_bytes)) {
      result = fail(s, s->b[B_GLYF].oom ? GFNT_ERR_OOM : GFNT_ERR_LIMIT,
          T('g', 'l', 'y', 'f'), g, "building glyf");
    }
  }
  s->offsets[s->count] = (uint32_t)s->b[B_GLYF].length;
  gfnt_outline_destroy(o);
  return result;
}

static GFNT_Result build_loca(Instance * s) {
  const bool wide = s->b[B_GLYF].length > 0x1FFFEu;
  size_t i;

  for (i = 0; i <= s->count; ++i) {
    if (wide) {
      gfnt_wbuf_u32(&s->b[B_LOCA], s->offsets[i]);
    }
    else {
      gfnt_wbuf_u16(&s->b[B_LOCA], s->offsets[i] / 2);
    }
  }
  if (s->b[B_LOCA].oom) {
    return fail(s, GFNT_ERR_OOM, T('l', 'o', 'c', 'a'), GFNT_GLYPH_NONE, "building loca");
  }
  gfnt_write_put16(s->b[B_HEAD].data + 50, wide ? 1u : 0u);
  return GFNT_OK;
}

/* ---- CFF ------------------------------------------------------------------ */

/** A Type 2 number: the shortest integer form, or 16.16 when it has a fraction. */
static void cs_number(GFNT_WBuf * out, int32_t fixed) {
  const int32_t v = fixed / 65536;

  if (fixed % 65536 != 0) {
    gfnt_wbuf_u8(out, 255);
    gfnt_wbuf_u32(out, (uint32_t)fixed);
  }
  else if (v >= -107 && v <= 107) {
    gfnt_wbuf_u8(out, (uint32_t)(v + 139));
  }
  else if (v >= 108 && v <= 1131) {
    gfnt_wbuf_u8(out, (uint32_t)(247 + (v - 108) / 256));
    gfnt_wbuf_u8(out, (uint32_t)((v - 108) & 255));
  }
  else if (v <= -108 && v >= -1131) {
    gfnt_wbuf_u8(out, (uint32_t)(251 + (-v - 108) / 256));
    gfnt_wbuf_u8(out, (uint32_t)((-v - 108) & 255));
  }
  else {
    gfnt_wbuf_u8(out, 28);
    gfnt_wbuf_u16(out, (uint32_t)v);
  }
}

/** A difference of 26.6 coordinates as a 16.16 operand, or false when it does not fit. */
static bool cs_delta(GFNT_WBuf * out, int32_t to, int32_t from) {
  const int64_t d = ((int64_t)to - from) * 1024;

  if (d < INT32_MIN || d > INT32_MAX) {
    return false;
  }
  cs_number(out, (int32_t)d);
  return true;
}

/** The stem operators, in the order the hints were declared, at most 23 pairs apiece. */
static bool cs_stems(GFNT_WBuf * out, const GFNT_CharstringHints * h, bool masked) {
  size_t i = 0;

  while (i < h->stem_count) {
    const bool vertical = h->stems[i].vertical;
    int64_t position = 0;
    size_t pairs = 0;

    while (i < h->stem_count && h->stems[i].vertical == vertical && pairs < 23) {
      const int64_t edge = (int64_t)h->stems[i].edge - position;

      if (edge < INT32_MIN || edge > INT32_MAX) {
        return false;
      }
      cs_number(out, (int32_t)edge);
      cs_number(out, h->stems[i].width);
      position = (int64_t)h->stems[i].edge + h->stems[i].width;
      ++pairs;
      ++i;
    }
    gfnt_wbuf_u8(out, masked ? (vertical ? 23u : 18u) : (vertical ? 3u : 1u));
  }
  return true;
}

/** Write one glyph's charstring from its outline and hints. */
static GFNT_Result cs_glyph(Instance * s, uint32_t glyph, const GFNT_Outline * o,
    const GFNT_CharstringHints * h, int32_t advance, GFNT_WBuf * out) {
  const bool hinted = h->valid && h->stem_count;
  const bool masked = hinted && h->mask_count;
  const size_t mask_bytes = (h->stem_count + 7) / 8;
  int32_t x = 0;
  int32_t y = 0;
  size_t mask = 0;
  size_t start = 0;
  size_t c;
  bool fits = true;

  // The width, under the first operator. A charstring's number ends at 32767; `hmtx` has the
  // advance whole, and is what is read.
  cs_number(out, (int32_t)((int64_t)(advance > 32767 ? 32767 : advance) * 65536));
  if (hinted) {
    fits = cs_stems(out, h, masked);
  }
#define MASK_BEFORE(point) \
  do { \
    bool changed_ = false; \
    while (masked && mask < h->mask_count && h->masks[mask].first_point <= (point)) { \
      ++mask; \
      changed_ = true; \
    } \
    if (changed_) { \
      gfnt_wbuf_u8(out, 19); \
      gfnt_wbuf_bytes(out, h->masks[mask - 1].bits, mask_bytes); \
    } \
  } while (0)
  for (c = 0; c < o->contour_count && fits; ++c) {
    const size_t end = o->contours[c];
    size_t i = start + 1;

    if (end <= start) {
      continue;
    }
    MASK_BEFORE(start);
    fits = cs_delta(out, o->points[start].x, x) && cs_delta(out, o->points[start].y, y);
    gfnt_wbuf_u8(out, 21);
    x = o->points[start].x;
    y = o->points[start].y;
    while (i < end && fits) {
      if (o->tags[i] == GFNT_POINT_CUBIC) {
        const GFNT_Point c1 = o->points[i];
        GFNT_Point c2;
        GFNT_Point to;

        if (i + 1 >= end) {
          return fail(s, GFNT_ERR_CORRUPT, GFNT_TAG_CFF2, glyph, "a curve with one control");
        }
        c2 = o->points[i + 1];
        to = i + 2 < end ? o->points[i + 2] : o->points[start];
        MASK_BEFORE(i);
        fits = cs_delta(out, c1.x, x) && cs_delta(out, c1.y, y)
            && cs_delta(out, c2.x, c1.x) && cs_delta(out, c2.y, c1.y)
            && cs_delta(out, to.x, c2.x) && cs_delta(out, to.y, c2.y);
        gfnt_wbuf_u8(out, 8);
        x = to.x;
        y = to.y;
        i += 3;
      }
      else {
        MASK_BEFORE(i);
        fits = cs_delta(out, o->points[i].x, x) && cs_delta(out, o->points[i].y, y);
        gfnt_wbuf_u8(out, 5);
        x = o->points[i].x;
        y = o->points[i].y;
        ++i;
      }
    }
    start = end;
  }
#undef MASK_BEFORE
  gfnt_wbuf_u8(out, 14);
  return fits ? GFNT_OK : fail(s, GFNT_ERR_UNSUPPORTED, GFNT_TAG_CFF2, glyph,
      "a step between points wider than a charstring can state");
}

/** A DICT integer of five bytes, so that an offset's size does not depend on its value. */
static void dict_int(GFNT_WBuf * b, int32_t v) {
  gfnt_wbuf_u8(b, 29);
  gfnt_wbuf_u32(b, (uint32_t)v);
}

/** A DICT number from 16.16: an integer, or a real in packed decimal. */
static void dict_fixed(GFNT_WBuf * b, double value) {
  char text[32];
  uint8_t nibbles[64];
  size_t n = 0;
  size_t i;

  if (value >= -32768 && value <= 32767 && value == (double)(int32_t)value) {
    dict_int(b, (int32_t)value);
    return;
  }
  (void)snprintf(text, sizeof text, "%.9g", value);
  for (i = 0; text[i] && n < 60; ++i) {
    const char c = text[i];

    if (c >= '0' && c <= '9') {
      nibbles[n++] = (uint8_t)(c - '0');
    }
    else if (c == '-') {
      nibbles[n++] = 0xE;
    }
    else if (c == 'e') {
      if (text[i + 1] == '-') {
        nibbles[n++] = 0xC;
        ++i;
      }
      else {
        nibbles[n++] = 0xB;
        i += text[i + 1] == '+';
      }
    }
    else {
      nibbles[n++] = 0xA;      // the decimal point, however the locale spells it
    }
  }
  nibbles[n++] = 0xF;
  if (n & 1) {
    nibbles[n++] = 0xF;
  }
  gfnt_wbuf_u8(b, 30);
  for (i = 0; i < n; i += 2) {
    gfnt_wbuf_u8(b, (uint32_t)((nibbles[i] << 4) | nibbles[i + 1]));
  }
}

static void dict_op(GFNT_WBuf * b, uint32_t op) {
  if (op >= 1200) {
    gfnt_wbuf_u8(b, 12);
    gfnt_wbuf_u8(b, op - 1200);
  }
  else {
    gfnt_wbuf_u8(b, op);
  }
}

/** A DICT array, which states each number as its difference from the one before. */
static void dict_deltas(GFNT_WBuf * b, const GFNT_F16Dot16 * values, size_t count, uint32_t op) {
  int64_t previous = 0;
  size_t i;

  if (!count) {
    return;
  }
  for (i = 0; i < count; ++i) {
    dict_fixed(b, (double)((int64_t)values[i] - previous) / 65536.0);
    previous = values[i];
  }
  dict_op(b, op);
}

static void private_dict(GFNT_WBuf * b, const GFNT_CharstringHintParams * p) {
  dict_deltas(b, p->blue_values, p->blue_value_count, 6);
  dict_deltas(b, p->other_blues, p->other_blue_count, 7);
  dict_deltas(b, p->family_blues, p->family_blue_count, 8);
  dict_deltas(b, p->family_other_blues, p->family_other_blue_count, 9);
  dict_fixed(b, p->blue_scale / 65536.0);
  dict_op(b, 1209);
  dict_fixed(b, p->blue_shift / 65536.0);
  dict_op(b, 1210);
  dict_fixed(b, p->blue_fuzz / 65536.0);
  dict_op(b, 1211);
  if (p->std_hw) {
    dict_fixed(b, p->std_hw / 65536.0);
    dict_op(b, 10);
  }
  if (p->std_vw) {
    dict_fixed(b, p->std_vw / 65536.0);
    dict_op(b, 11);
  }
  dict_deltas(b, p->stem_snap_h, p->stem_snap_h_count, 1212);
  dict_deltas(b, p->stem_snap_v, p->stem_snap_v_count, 1213);
  if (p->force_bold) {
    dict_int(b, 1);
    dict_op(b, 1214);
  }
  if (p->language_group) {
    dict_int(b, p->language_group);
    dict_op(b, 1217);
  }
  dict_int(b, 0);
  dict_op(b, 20);          // defaultWidthX
  dict_int(b, 0);
  dict_op(b, 21);          // nominalWidthX
}

/** An INDEX with four-byte offsets. */
static void cff_index(GFNT_WBuf * out, const uint8_t * data, const size_t * at, size_t count) {
  size_t i;

  gfnt_wbuf_u16(out, (uint32_t)count);
  if (!count) {
    return;
  }
  gfnt_wbuf_u8(out, 4);
  for (i = 0; i <= count; ++i) {
    gfnt_wbuf_u32(out, (uint32_t)(at[i] - at[0] + 1));
  }
  gfnt_wbuf_bytes(out, data + at[0], at[count] - at[0]);
}

static void cff_one(GFNT_WBuf * out, const uint8_t * data, size_t length) {
  const size_t at[2] = {0, length};

  cff_index(out, data, at, 1);
}

#define MAX_FDS 255

static GFNT_Result build_cff(Instance * s) {
  const GFNT_Allocator * a = s->a;
  GFNT_WBuf strings, privates, charstrings, top, fdarray, fdselect;
  GFNT_Outline * o = NULL;
  GFNT_CharstringHints * hints = NULL;
  size_t * cs_at = NULL;
  uint8_t * fd_of = NULL;
  size_t private_at[MAX_FDS + 1];
  size_t nfd = 0;
  char * name = NULL;
  size_t name_length = 0;
  int32_t font_box[4] = {0, 0, 0, 0};
  bool any_box = false;
  GFNT_Result result = GFNT_OK;
  GFNT_WBuf * out = &s->b[B_CFF];
  uint32_t g;
  size_t k;

  gfnt_wbuf_init(&strings, a);
  gfnt_wbuf_init(&privates, a);
  gfnt_wbuf_init(&charstrings, a);
  gfnt_wbuf_init(&top, a);
  gfnt_wbuf_init(&fdarray, a);
  gfnt_wbuf_init(&fdselect, a);
  hints = a->calloc_fn(a->ctx, 1, sizeof *hints);
  cs_at = a->calloc_fn(a->ctx, s->count + 1, sizeof *cs_at);
  fd_of = a->calloc_fn(a->ctx, s->count, 1);
  if (!hints || !cs_at || !fd_of) {
    result = fail(s, GFNT_ERR_OOM, GFNT_TAG_CFF2, GFNT_GLYPH_NONE, "building CFF");
    goto done;
  }
  private_at[0] = 0;
  for (g = 0; g < s->count; ++g) {
    GFNT_CharstringHintParams params;
    size_t length;
    int32_t box[4];

    cs_at[g] = charstrings.length;
    result = gfnt_face_glyph_outline(s->face, g, s->variation, a, &o, s->error);
    if (result != GFNT_OK) {
      goto done;
    }
    memset(hints, 0, sizeof *hints);
    result = gfnt_face_glyph_hints(s->face, g, s->variation, hints, &params, s->error);
    if (result == GFNT_OK) {
      result = cs_glyph(s, g, o, hints, s->advances[g], &charstrings);
    }
    if (result != GFNT_OK) {
      goto done;
    }
    s->empty[g] = !outline_box(o, box);
    memcpy(s->boxes + 4 * (size_t)g, box, sizeof box);
    gfnt_outline_destroy(o);
    o = NULL;
    // Glyphs whose Private DICTs say the same share one Font DICT.
    length = privates.length;
    private_dict(&privates, &params);
    if (privates.oom || charstrings.oom || charstrings.length > s->limits->max_blob_bytes) {
      result = fail(s, privates.oom || charstrings.oom ? GFNT_ERR_OOM : GFNT_ERR_LIMIT,
          GFNT_TAG_CFF2, g, "building the CharStrings");
      goto done;
    }
    for (k = 0; k < nfd; ++k) {
      if (private_at[k + 1] - private_at[k] == privates.length - length
          && !memcmp(privates.data + private_at[k], privates.data + length,
              privates.length - length)) {
        break;
      }
    }
    if (k == nfd) {
      if (nfd == MAX_FDS) {
        result = fail(s, GFNT_ERR_UNSUPPORTED, GFNT_TAG_CFF2, g,
            "more Private DICTs than a CFF can select among");
        goto done;
      }
      private_at[++nfd] = privates.length;
    }
    else {
      privates.length = length;
    }
    fd_of[g] = (uint8_t)k;
  }
  cs_at[s->count] = charstrings.length;

  for (g = 0; g < s->count; ++g) {
    const int32_t * box = s->boxes + 4 * (size_t)g;

    if (s->empty[g]) {
      continue;
    }
    for (k = 0; k < 2; ++k) {
      font_box[k] = !any_box || box[k] < font_box[k] ? box[k] : font_box[k];
      font_box[k + 2] = !any_box || box[k + 2] > font_box[k + 2] ? box[k + 2] : font_box[k + 2];
    }
    any_box = true;
  }

  {
    const GFNT_Result named = gfnt_face_name(s->face, 6, GFNT_LANGUAGE_ANY, a, &name, &name_length, NULL);

    if (named == GFNT_ERR_OOM) {
      result = fail(s, named, GFNT_TAG_CFF2, GFNT_GLYPH_NONE, "reading the font's name");
      goto done;
    }
    if (named != GFNT_OK || !name_length || name_length > 63) {
      name_length = 0;
    }
  }
  // FDSelect format 3: a range wherever the Font DICT changes.
  gfnt_wbuf_u8(&fdselect, 3);
  gfnt_wbuf_u16(&fdselect, 0);
  k = 0;
  for (g = 0; g < s->count; ++g) {
    if (g == 0 || fd_of[g] != fd_of[g - 1]) {
      gfnt_wbuf_u16(&fdselect, g);
      gfnt_wbuf_u8(&fdselect, fd_of[g]);
      ++k;
    }
  }
  gfnt_wbuf_u16(&fdselect, (uint32_t)s->count);
  if (!fdselect.oom) {
    gfnt_write_put16(fdselect.data + 1, (uint32_t)k);
  }

  // Header, Name INDEX, Top DICT INDEX, String INDEX, global subroutines, then what the
  // Top DICT points at. Every offset in a DICT is five bytes, so sizes are known.
  {
    static const uint8_t header[4] = {1, 0, 4, 4};
    static const char fallback[] = "Instance";
    static const char registry[] = "AdobeIdentity";
    const size_t string_at[3] = {0, 5, 13};
    size_t top_size;
    size_t charset_at;
    size_t fdselect_at;
    size_t cs_index_at;
    size_t fdarray_at;
    size_t privates_at;
    GFNT_WBuf head;
    int pass;

    gfnt_wbuf_init(&head, a);
    gfnt_wbuf_bytes(&head, header, sizeof header);
    cff_one(&head, name_length ? (const uint8_t *)name : (const uint8_t *)fallback,
        name_length ? name_length : sizeof fallback - 1);
    cff_index(&strings, (const uint8_t *)registry, string_at, 2);
    charset_at = fdselect_at = cs_index_at = fdarray_at = privates_at = 0;
    top_size = 0;
    for (pass = 0; pass < 2; ++pass) {
      top.length = 0;
      dict_int(&top, 391);
      dict_int(&top, 392);
      dict_int(&top, 0);
      dict_op(&top, 1230);                   // ROS
      for (k = 0; k < 4; ++k) {
        dict_int(&top, font_box[k]);
      }
      dict_op(&top, 5);                      // FontBBox
      if (s->upem != 1000) {
        dict_fixed(&top, 1.0 / s->upem);
        dict_int(&top, 0);
        dict_int(&top, 0);
        dict_fixed(&top, 1.0 / s->upem);
        dict_int(&top, 0);
        dict_int(&top, 0);
        dict_op(&top, 1207);                 // FontMatrix
      }
      dict_int(&top, (int32_t)s->count);
      dict_op(&top, 1234);                   // CIDCount
      dict_int(&top, (int32_t)charset_at);
      dict_op(&top, 15);
      dict_int(&top, (int32_t)fdselect_at);
      dict_op(&top, 1237);
      dict_int(&top, (int32_t)cs_index_at);
      dict_op(&top, 17);
      dict_int(&top, (int32_t)fdarray_at);
      dict_op(&top, 1236);
      // INDEX of one element: count, offSize, two offsets, the DICT.
      top_size = 2 + 1 + 8 + top.length;
      charset_at = head.length + top_size + strings.length + 2;
      fdselect_at = charset_at + (s->count > 1 ? 5 : 1);
      cs_index_at = fdselect_at + fdselect.length;
      fdarray_at = cs_index_at + 2 + 1 + 4 * (s->count + 1) + charstrings.length;
    }
    // A Font DICT here is one Private entry: two five-byte integers and the operator.
    privates_at = fdarray_at + 2 + 1 + 4 * (nfd + 1) + 11 * nfd;
    {
      size_t at[MAX_FDS + 1];

      for (k = 0; k < nfd; ++k) {
        at[k] = fdarray.length;
        dict_int(&fdarray, (int32_t)(private_at[k + 1] - private_at[k]));
        dict_int(&fdarray, (int32_t)(privates_at + private_at[k]));
        dict_op(&fdarray, 18);
      }
      at[nfd] = fdarray.length;

      gfnt_wbuf_append(out, &head);
      cff_one(out, top.data, top.length);
      gfnt_wbuf_append(out, &strings);
      gfnt_wbuf_u16(out, 0);                 // no global subroutines
      gfnt_wbuf_u8(out, 2);                  // charset format 2: CID is glyph id
      if (s->count > 1) {
        gfnt_wbuf_u16(out, 1);
        gfnt_wbuf_u16(out, (uint32_t)(s->count - 2));
      }
      gfnt_wbuf_append(out, &fdselect);
      cff_index(out, charstrings.data, cs_at, s->count);
      cff_index(out, fdarray.data, at, nfd);
      gfnt_wbuf_bytes(out, privates.data, privates.length);
    }
    if (head.oom) {
      out->oom = true;
    }
    gfnt_wbuf_free(&head);
  }
  if (out->oom || top.oom || strings.oom || fdarray.oom || fdselect.oom) {
    result = fail(s, GFNT_ERR_OOM, GFNT_TAG_CFF2, GFNT_GLYPH_NONE, "building CFF");
  }
done:
  gfnt_name_free(a, name);
  gfnt_outline_destroy(o);
  a->free_fn(a->ctx, hints);
  a->free_fn(a->ctx, cs_at);
  a->free_fn(a->ctx, fd_of);
  gfnt_wbuf_free(&strings);
  gfnt_wbuf_free(&privates);
  gfnt_wbuf_free(&charstrings);
  gfnt_wbuf_free(&top);
  gfnt_wbuf_free(&fdarray);
  gfnt_wbuf_free(&fdselect);
  return result;
}

/* ---- Metrics -------------------------------------------------------------- */

/** `hmtx`, one full record a glyph, and the `hhea` figures that summarise it. */
static GFNT_Result build_hmetrics(Instance * s) {
  uint8_t * hhea = s->b[B_HHEA].data;
  int32_t max_advance = 0;
  int32_t min_lsb = 0;
  int32_t min_rsb = 0;
  int32_t max_extent = 0;
  bool any = false;
  int64_t sum = 0;
  size_t wide = 0;
  uint32_t g;

  s->b[B_HMTX].length = 0;
  for (g = 0; g < s->count; ++g) {
    const int32_t * box = s->boxes + 4 * (size_t)g;
    const int32_t advance = s->advances[g];

    gfnt_wbuf_u16(&s->b[B_HMTX], (uint32_t)advance);
    gfnt_wbuf_u16(&s->b[B_HMTX], (uint32_t)clamp_s16(s->bearings[g]));
    max_advance = advance > max_advance ? advance : max_advance;
    if (advance) {
      sum += advance;
      ++wide;
    }
    if (!s->empty[g]) {
      const int32_t lsb = s->bearings[g];
      const int32_t extent = lsb + (box[2] - box[0]);
      const int32_t rsb = advance - extent;

      min_lsb = !any || lsb < min_lsb ? lsb : min_lsb;
      min_rsb = !any || rsb < min_rsb ? rsb : min_rsb;
      max_extent = !any || extent > max_extent ? extent : max_extent;
      any = true;
    }
  }
  if (s->b[B_HMTX].oom) {
    return fail(s, GFNT_ERR_OOM, T('h', 'm', 't', 'x'), GFNT_GLYPH_NONE, "building hmtx");
  }
  gfnt_write_put16(hhea + 10, (uint32_t)max_advance);
  gfnt_write_put16(hhea + 12, (uint32_t)clamp_s16(min_lsb));
  gfnt_write_put16(hhea + 14, (uint32_t)clamp_s16(min_rsb));
  gfnt_write_put16(hhea + 16, (uint32_t)clamp_s16(max_extent));
  gfnt_write_put16(hhea + 34, (uint32_t)s->count);
  // xAvgCharWidth is the mean advance of the glyphs that have one.
  if (s->b[B_OS2].length >= 4 && get16(s->b[B_OS2].data) >= 3 && wide) {
    gfnt_write_put16(s->b[B_OS2].data + 2,
        (uint32_t)clamp_s16((int32_t)((sum + (int64_t)wide / 2) / (int64_t)wide)));
  }
  return GFNT_OK;
}

/** `vmtx` and `vhea` at the location, and `VORG` when the face has one. */
static GFNT_Result build_vmetrics(Instance * s) {
  const uint8_t * vm;
  size_t vn;
  uint8_t * vhea;
  size_t nlong;
  const bool vvar = gfnt_face_has_table(s->face, T('V', 'V', 'A', 'R'));
  const bool glyf = gfnt_face_has_table(s->face, T('g', 'l', 'y', 'f'));
  int32_t max_advance = 0;
  uint32_t g;

  if (!copy_in(s, B_VHEA, T('v', 'h', 'e', 'a'), 36)
      || !table_bytes(s->face, T('v', 'm', 't', 'x'), &vm, &vn)) {
    s->b[B_VHEA].length = 0;
    return GFNT_OK;
  }
  vhea = s->b[B_VHEA].data;
  nlong = get16(vhea + 34);
  if (!nlong || nlong > s->count || 4 * nlong + 2 * (s->count - nlong) > vn) {
    return fail(s, GFNT_ERR_CORRUPT, T('v', 'm', 't', 'x'), GFNT_GLYPH_NONE,
        "vmtx is shorter than its count of records");
  }
  for (g = 0; g < s->count; ++g) {
    int32_t advance = (int32_t)get16(vm + 4 * ((size_t)(g < nlong ? g : nlong - 1)));
    int32_t tsb = g < nlong ? gets16(vm + 4 * (size_t)g + 2)
        : gets16(vm + 4 * nlong + 2 * (size_t)(g - nlong));
    int64_t delta = 0;

    if (s->variation && vvar) {
      GFNT_Result result = gfnt_vvar_delta(s->face, g, GFNT_VVAR_ADVANCE,
          s->variation->coords, s->variation->count, &delta, s->error);

      if (result != GFNT_OK) {
        return result;
      }
      advance = moved(s, advance, delta);
      delta = 0;
      result = gfnt_vvar_delta(s->face, g, GFNT_VVAR_TSB, s->variation->coords,
          s->variation->count, &delta, s->error);
      if (result == GFNT_OK) {
        tsb = moved(s, tsb, delta);
      }
      else if (result != GFNT_ERR_UNSUPPORTED) {
        return result;
      }
      else {
        gfnt_error_clear(s->error);
      }
    }
    else if (s->variation && glyf && gfnt_face_has_table(s->face, T('g', 'v', 'a', 'r'))) {
      int64_t left = 0, right = 0, top = 0, bottom = 0;
      GFNT_Box box;
      GFNT_Result result = gfnt_glyf_phantom_deltas_all(s->face, g, s->variation,
          &left, &right, &top, &bottom, s->error);

      if (result != GFNT_OK) {
        return result;
      }
      advance = moved(s, advance, top - bottom);
      // The top phantom point is yMax plus the bearing, and both move.
      if (!s->empty[g] && gfnt_glyf_stated_box(s->face, g, &box, NULL) == GFNT_OK) {
        tsb = moved(s, box.y_max / GFNT_F26DOT6_ONE + tsb, top)
            - s->boxes[4 * (size_t)g + 3];
      }
    }
    advance = advance < 0 ? 0 : advance > 0xFFFF ? 0xFFFF : advance;
    max_advance = advance > max_advance ? advance : max_advance;
    gfnt_wbuf_u16(&s->b[B_VMTX], (uint32_t)advance);
    gfnt_wbuf_u16(&s->b[B_VMTX], (uint32_t)clamp_s16(tsb));
  }
  if (s->b[B_VMTX].oom) {
    return fail(s, GFNT_ERR_OOM, T('v', 'm', 't', 'x'), GFNT_GLYPH_NONE, "building vmtx");
  }
  gfnt_write_put16(vhea + 10, (uint32_t)max_advance);
  gfnt_write_put16(vhea + 34, (uint32_t)s->count);
  return GFNT_OK;
}

static GFNT_Result build_vorg(Instance * s) {
  const uint8_t * p;
  size_t n;
  size_t entries;
  size_t at = 8;
  size_t written = 0;
  int32_t fallback;
  uint32_t g;

  if (!table_bytes(s->face, T('V', 'O', 'R', 'G'), &p, &n) || n < 8) {
    return GFNT_OK;
  }
  entries = get16(p + 6);
  if (8 + 4 * entries > n) {
    return fail(s, GFNT_ERR_CORRUPT, T('V', 'O', 'R', 'G'), GFNT_GLYPH_NONE,
        "VORG is shorter than its count of records");
  }
  if (!s->variation || !gfnt_face_has_table(s->face, T('V', 'V', 'A', 'R'))) {
    gfnt_wbuf_bytes(&s->b[B_VORG], p, 8 + 4 * entries);
    return GFNT_OK;
  }
  fallback = gets16(p + 4);
  gfnt_wbuf_bytes(&s->b[B_VORG], p, 8);
  for (g = 0; g < s->count; ++g) {
    int32_t origin = fallback;
    int64_t delta = 0;
    GFNT_Result result;

    if (at + 4 <= 8 + 4 * entries && get16(p + at) == g) {
      origin = gets16(p + at + 2);
      at += 4;
    }
    result = gfnt_vvar_delta(s->face, g, GFNT_VVAR_ORIGIN, s->variation->coords,
        s->variation->count, &delta, s->error);
    if (result == GFNT_OK) {
      origin = moved(s, origin, delta);
    }
    else if (result != GFNT_ERR_UNSUPPORTED) {
      return result;
    }
    else {
      gfnt_error_clear(s->error);
    }
    if (origin != fallback) {
      gfnt_wbuf_u16(&s->b[B_VORG], g);
      gfnt_wbuf_u16(&s->b[B_VORG], (uint32_t)clamp_s16(origin));
      ++written;
    }
  }
  if (!s->b[B_VORG].oom) {
    gfnt_write_put16(s->b[B_VORG].data + 6, (uint32_t)written);
  }
  return GFNT_OK;
}

/** The fields `MVAR` can move, by the table and offset they live at. */
static const struct {
  char tag[5];
  uint8_t table;
  uint8_t offset;
  bool is_unsigned;
} mvar_fields[] = {
  {"hasc", B_OS2, 68, false}, {"hdsc", B_OS2, 70, false}, {"hlgp", B_OS2, 72, false},
  {"hcla", B_OS2, 74, true}, {"hcld", B_OS2, 76, true}, {"xhgt", B_OS2, 86, false},
  {"cpht", B_OS2, 88, false}, {"sbxs", B_OS2, 10, false}, {"sbys", B_OS2, 12, false},
  {"sbxo", B_OS2, 14, false}, {"sbyo", B_OS2, 16, false}, {"spxs", B_OS2, 18, false},
  {"spys", B_OS2, 20, false}, {"spxo", B_OS2, 22, false}, {"spyo", B_OS2, 24, false},
  {"strs", B_OS2, 26, false}, {"stro", B_OS2, 28, false}, {"hcrs", B_HHEA, 18, false},
  {"hcrn", B_HHEA, 20, false}, {"hcof", B_HHEA, 22, false}, {"vasc", B_VHEA, 4, false},
  {"vdsc", B_VHEA, 6, false}, {"vlgp", B_VHEA, 8, false}, {"vcrs", B_VHEA, 18, false},
  {"vcrn", B_VHEA, 20, false}, {"vcof", B_VHEA, 22, false}, {"undo", B_POST, 8, false},
  {"unds", B_POST, 10, false},
};

static GFNT_Result apply_mvar_at(Instance * s, const char * tag, int which, size_t offset,
    bool is_unsigned) {
  uint8_t * p;
  int32_t value;
  GFNT_Result result;

  if (offset + 2 > s->b[which].length) {
    return GFNT_OK;
  }
  p = s->b[which].data + offset;
  value = is_unsigned ? (int32_t)get16(p) : gets16(p);
  result = gfnt_face_mvar_value(s->face,
      GFNT_TAG((uint8_t)tag[0], (uint8_t)tag[1], (uint8_t)tag[2], (uint8_t)tag[3]),
      value, s->variation, &value, s->error);
  if (result != GFNT_OK) {
    return result;
  }
  if (is_unsigned) {
    value = value < 0 ? 0 : value > 0xFFFF ? 0xFFFF : value;
  }
  else {
    value = clamp_s16(value);
  }
  gfnt_write_put16(p, (uint32_t)value);
  return GFNT_OK;
}

static GFNT_Result apply_mvar(Instance * s) {
  GFNT_Result result = GFNT_OK;
  size_t i;

  if (!s->variation || !gfnt_face_has_table(s->face, T('M', 'V', 'A', 'R'))) {
    return GFNT_OK;
  }
  for (i = 0; result == GFNT_OK && i < sizeof mvar_fields / sizeof mvar_fields[0]; ++i) {
    // xhgt and cpht exist from OS/2 version 2; before it those bytes are something else.
    if (mvar_fields[i].table == B_OS2 && mvar_fields[i].offset >= 86
        && (s->b[B_OS2].length < 90 || get16(s->b[B_OS2].data) < 2)) {
      continue;
    }
    result = apply_mvar_at(s, mvar_fields[i].tag, mvar_fields[i].table,
        mvar_fields[i].offset, mvar_fields[i].is_unsigned);
  }
  // The gasp ranges' upper sizes are gsp0 to gsp9.
  if (result == GFNT_OK && s->b[B_GASP].length >= 4) {
    const size_t ranges = get16(s->b[B_GASP].data + 2);

    for (i = 0; result == GFNT_OK && i < ranges && i < 10; ++i) {
      const char tag[5] = {'g', 's', 'p', (char)('0' + i), 0};

      result = apply_mvar_at(s, tag, B_GASP, 4 + 4 * i, true);
    }
  }
  return result;
}

static GFNT_Result build_cvt(Instance * s) {
  size_t count = 0;
  int32_t * values;
  GFNT_Result result;
  size_t i;

  if (!gfnt_face_has_table(s->face, T('c', 'v', 't', ' '))) {
    return GFNT_OK;
  }
  result = gfnt_face_cvt_count(s->face, &count, s->error);
  if (result != GFNT_OK) {
    return result;
  }
  values = s->a->calloc_fn(s->a->ctx, count + 1, sizeof *values);
  if (!values) {
    return fail(s, GFNT_ERR_OOM, T('c', 'v', 't', ' '), GFNT_GLYPH_NONE, "the control values");
  }
  result = gfnt_face_cvt_values(s->face, s->variation, values, count, s->error);
  for (i = 0; result == GFNT_OK && i < count; ++i) {
    gfnt_wbuf_u16(&s->b[B_CVT], (uint32_t)clamp_s16(values[i]));
  }
  s->a->free_fn(s->a->ctx, values);
  return result;
}

/** The boxes of composites, read back from the glyf that was written. */
static GFNT_Result composite_boxes(Instance * s, const GFNT_WriteTable * tables, size_t ntables) {
  GFNT_Blob * blob = NULL;
  GFNT_Face * face = NULL;
  GFNT_Outline * o = NULL;
  GFNT_Result result;
  uint32_t g;
  size_t k;

  result = gfnt_write_sfnt(0x00010000u, tables, ntables, s->limits, s->a, &blob, s->error);
  if (result == GFNT_OK) {
    result = gfnt_face_load(blob, 0, s->limits, s->a, &face, s->error);
  }
  if (result == GFNT_OK) {
    result = gfnt_outline_create(s->a, &o, s->error);
  }
  for (g = 0; result == GFNT_OK && g < s->count; ++g) {
    int32_t box[4];
    uint8_t * p;

    if (!s->composite[g]) {
      continue;
    }
    gfnt_outline_clear(o);
    result = gfnt_glyf_load_unplaced(face, g, NULL, o, s->error);
    if (result != GFNT_OK) {
      break;
    }
    s->empty[g] = !outline_box(o, box);
    memcpy(s->boxes + 4 * (size_t)g, box, sizeof box);
    p = s->b[B_GLYF].data + s->offsets[g] + 2;
    for (k = 0; k < 4; ++k) {
      gfnt_write_put16(p + 2 * k, (uint32_t)clamp_s16(box[k]));
    }
  }
  gfnt_outline_destroy(o);
  gfnt_face_free(face);
  gfnt_blob_destroy(blob);
  return result;
}

/** `head`'s box over every glyph that draws. */
static void head_box(Instance * s) {
  int32_t all[4] = {0, 0, 0, 0};
  bool any = false;
  uint32_t g;
  size_t k;

  for (g = 0; g < s->count; ++g) {
    const int32_t * box = s->boxes + 4 * (size_t)g;

    if (s->empty[g]) {
      continue;
    }
    for (k = 0; k < 2; ++k) {
      all[k] = !any || box[k] < all[k] ? box[k] : all[k];
      all[k + 2] = !any || box[k + 2] > all[k + 2] ? box[k + 2] : all[k + 2];
    }
    any = true;
  }
  for (k = 0; k < 4; ++k) {
    gfnt_write_put16(s->b[B_HEAD].data + 36 + 2 * k, (uint32_t)clamp_s16(all[k]));
  }
}

/** A `COLR` whose paints vary would need them resolved, which this does not do. */
static GFNT_Result check_colr(Instance * s) {
  const uint8_t * p;
  size_t n;

  if (table_bytes(s->face, T('C', 'O', 'L', 'R'), &p, &n) && n >= 34 && get16(p) >= 1
      && (p[30] || p[31] || p[32] || p[33])) {
    return fail(s, GFNT_ERR_UNSUPPORTED, T('C', 'O', 'L', 'R'), GFNT_GLYPH_NONE,
        "a COLR with a variation store cannot be made static");
  }
  return GFNT_OK;
}

GFNT_Result gfnt_write_instance(const GFNT_Face * face, const GFNT_Variation * variation,
    const GFNT_Limits * limits, const GFNT_Allocator * allocator, GFNT_Blob ** out_blob,
    GFNT_Error * error) {
  // Borrowed from the source as they are: none of them varies.
  static const char carried[][5] = {
    "cmap", "name", "fpgm", "prep", "kern", "CPAL", "COLR", "SVG ", "sbix", "CBLC", "CBDT",
    "EBLC", "EBDT", "EBSC",
  };
  Instance s;
  GFNT_Limits default_limits;
  GFNT_WriteTable tables[MAX_TABLES];
  size_t ntables = 0;
  const GFNT_Hhea * hhea = NULL;
  GFNT_Producer producer;
  GFNT_Result result;
  bool glyf;
  uint32_t g;
  size_t i;
  int pass;

  if (!face || !out_blob) {
    return gfnt_error_set(error, GFNT_ERR_INVALID, 0, 0, GFNT_GLYPH_NONE, "a NULL argument");
  }
  if (!limits) {
    gfnt_limits_default(&default_limits);
    limits = &default_limits;
  }
  if (!allocator) {
    allocator = gfnt_allocator_default();
  }
  memset(&s, 0, sizeof s);
  s.face = face;
  s.limits = limits;
  s.a = allocator;
  s.error = error;
  for (i = 0; i < B_COUNT; ++i) {
    gfnt_wbuf_init(&s.b[i], allocator);
  }
  producer = gfnt_sfnt_producer(face);
  glyf = producer == GFNT_PRODUCER_GLYF;
  if ((!glyf && producer != GFNT_PRODUCER_CFF2)
      || !gfnt_face_has_table(face, T('f', 'v', 'a', 'r'))) {
    result = fail(&s, GFNT_ERR_UNSUPPORTED, 0, GFNT_GLYPH_NONE,
        "only a variable font with TrueType or CFF2 outlines has an instance to write");
    goto done;
  }
  if (variation) {
    size_t axes = 0;

    result = gfnt_face_axis_count(face, &axes, error);
    if (result != GFNT_OK) {
      goto done;
    }
    if (variation->count > axes || (variation->count && !variation->coords)) {
      result = fail(&s, GFNT_ERR_INVALID, T('f', 'v', 'a', 'r'), GFNT_GLYPH_NONE,
          "more coordinates than the face has axes");
      goto done;
    }
  }
  s.variation = variation;
  result = check_colr(&s);
  if (result == GFNT_OK) {
    result = gfnt_face_num_glyphs(face, &s.count, error);
  }
  if (result == GFNT_OK && (!s.count || s.count > limits->max_glyphs || s.count > 0xFFFF)) {
    result = fail(&s, s.count ? GFNT_ERR_LIMIT : GFNT_ERR_CORRUPT, T('m', 'a', 'x', 'p'),
        GFNT_GLYPH_NONE, "the face has no glyphs, or more than the limit");
  }
  if (result == GFNT_OK) {
    result = gfnt_face_hhea(face, &hhea, error);
  }
  if (result == GFNT_OK) {
    result = gfnt_face_units_per_em(face, &s.upem, error);
  }
  if (result != GFNT_OK) {
    goto done;
  }
  if (!copy_in(&s, B_HEAD, T('h', 'e', 'a', 'd'), 54)
      || !copy_in(&s, B_HHEA, T('h', 'h', 'e', 'a'), 36)
      || !copy_in(&s, B_MAXP, T('m', 'a', 'x', 'p'), 6)) {
    result = s.b[B_HEAD].oom || s.b[B_HHEA].oom || s.b[B_MAXP].oom
        ? fail(&s, GFNT_ERR_OOM, T('h', 'e', 'a', 'd'), GFNT_GLYPH_NONE, "copying a table")
        : fail(&s, GFNT_ERR_CORRUPT, T('h', 'e', 'a', 'd'), GFNT_GLYPH_NONE,
            "a font without head, hhea and maxp has no instance");
    goto done;
  }
  // A damaged font may have been loaded with another magicNumber; what is written is not damaged.
  gfnt_write_put32(s.b[B_HEAD].data + 12, 0x5F0F3CF5u);
  (void)copy_in(&s, B_OS2, T('O', 'S', '/', '2'), 4);
  (void)copy_in(&s, B_POST, T('p', 'o', 's', 't'), 32);
  (void)copy_in(&s, B_GASP, T('g', 'a', 's', 'p'), 4);
  if (!glyf && s.b[B_POST].length >= 32) {
    s.b[B_POST].length = 32;         // a CFF's names are its own; post states none
    gfnt_write_put32(s.b[B_POST].data, 0x00030000u);
  }

  s.offsets = allocator->calloc_fn(allocator->ctx, s.count + 1, sizeof *s.offsets);
  s.boxes = allocator->calloc_fn(allocator->ctx, s.count * 4, sizeof *s.boxes);
  s.empty = allocator->calloc_fn(allocator->ctx, s.count, 1);
  s.composite = allocator->calloc_fn(allocator->ctx, s.count, 1);
  s.advances = allocator->calloc_fn(allocator->ctx, s.count, sizeof *s.advances);
  s.bearings = allocator->calloc_fn(allocator->ctx, s.count, sizeof *s.bearings);
  s.pp1 = allocator->calloc_fn(allocator->ctx, s.count, sizeof *s.pp1);
  if (!s.offsets || !s.boxes || !s.empty || !s.composite || !s.advances || !s.bearings
      || !s.pp1) {
    result = fail(&s, GFNT_ERR_OOM, 0, GFNT_GLYPH_NONE, "the glyph tables");
    goto done;
  }
  for (g = 0; g < s.count; ++g) {
    result = gfnt_face_glyph_advance(face, g, s.variation, &s.advances[g], error);
    if (result != GFNT_OK) {
      goto done;
    }
    s.advances[g] = s.advances[g] < 0 ? 0 : s.advances[g] > 0xFFFF ? 0xFFFF : s.advances[g];
  }

  result = glyf ? build_glyf(&s) : build_cff(&s);
  if (result == GFNT_OK) {
    result = build_cvt(&s);
  }
  if (result == GFNT_OK && glyf) {
    result = build_loca(&s);
  }
  // Composites read back through the tables as written, so those go in first.
  if (result == GFNT_OK && glyf) {
    static const char needed[][5] = {"head", "hhea", "maxp", "loca", "glyf"};
    static const int from[] = {B_HEAD, B_HHEA, B_MAXP, B_LOCA, B_GLYF};
    GFNT_WriteTable probe[5];

    for (i = 0; i < 5; ++i) {
      probe[i].tag = GFNT_TAG((uint8_t)needed[i][0], (uint8_t)needed[i][1],
          (uint8_t)needed[i][2], (uint8_t)needed[i][3]);
      probe[i].data = s.b[from[i]].data;
      probe[i].length = s.b[from[i]].length;
    }
    result = composite_boxes(&s, probe, 5);
  }
  if (result != GFNT_OK) {
    goto done;
  }
  for (g = 0; g < s.count; ++g) {
    if (glyf) {
      // A glyph that draws nothing has no xMin, and counts it as zero.
      s.bearings[g] = (s.empty[g] ? 0 : s.boxes[4 * (size_t)g]) - s.pp1[g];
    }
    else {
      s.bearings[g] = s.empty[g] ? 0 : s.boxes[4 * (size_t)g];
    }
  }
  head_box(&s);
  result = build_hmetrics(&s);
  if (result == GFNT_OK) {
    result = build_vmetrics(&s);
  }
  if (result == GFNT_OK) {
    result = build_vorg(&s);
  }
  if (result == GFNT_OK) {
    result = apply_mvar(&s);
  }
  if (result != GFNT_OK) {
    goto done;
  }
  for (i = 0; i < B_COUNT; ++i) {
    if (s.b[i].oom) {
      result = fail(&s, GFNT_ERR_OOM, 0, GFNT_GLYPH_NONE, "building the tables");
      goto done;
    }
  }

  {
    static const struct {
      int which;
      char tag[5];
    } built[] = {
      {B_HEAD, "head"}, {B_HHEA, "hhea"}, {B_MAXP, "maxp"}, {B_HMTX, "hmtx"},
      {B_OS2, "OS/2"}, {B_POST, "post"}, {B_VHEA, "vhea"}, {B_VMTX, "vmtx"},
      {B_VORG, "VORG"}, {B_GLYF, "glyf"}, {B_LOCA, "loca"}, {B_CFF, "CFF "},
      {B_CVT, "cvt "}, {B_GASP, "gasp"},
    };

    for (i = 0; i < sizeof built / sizeof built[0]; ++i) {
      // glyf may be empty; every other table is written only when it has bytes.
      if (!s.b[built[i].which].length && !(glyf && built[i].which == B_GLYF)) {
        continue;
      }
      if (built[i].which == B_VHEA && !s.b[B_VMTX].length) {
        continue;
      }
      tables[ntables].tag = GFNT_TAG((uint8_t)built[i].tag[0], (uint8_t)built[i].tag[1],
          (uint8_t)built[i].tag[2], (uint8_t)built[i].tag[3]);
      tables[ntables].data = s.b[built[i].which].data;
      tables[ntables].length = s.b[built[i].which].length;
      ++ntables;
    }
  }
  for (pass = 0; pass < (int)(sizeof carried / sizeof carried[0]); ++pass) {
    const GFNT_Tag tag = GFNT_TAG((uint8_t)carried[pass][0], (uint8_t)carried[pass][1],
        (uint8_t)carried[pass][2], (uint8_t)carried[pass][3]);

    if (table_bytes(face, tag, &tables[ntables].data, &tables[ntables].length)) {
      tables[ntables].tag = tag;
      ++ntables;
    }
  }
  result = gfnt_write_sfnt(glyf ? 0x00010000u : T('O', 'T', 'T', 'O'), tables, ntables, limits,
      allocator, out_blob, error);

done:
  for (i = 0; i < B_COUNT; ++i) {
    gfnt_wbuf_free(&s.b[i]);
  }
  allocator->free_fn(allocator->ctx, s.offsets);
  allocator->free_fn(allocator->ctx, s.boxes);
  allocator->free_fn(allocator->ctx, s.empty);
  allocator->free_fn(allocator->ctx, s.composite);
  allocator->free_fn(allocator->ctx, s.advances);
  allocator->free_fn(allocator->ctx, s.bearings);
  allocator->free_fn(allocator->ctx, s.pp1);
  return result;
}
