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
 * The Thai and Lao shaper: HarfBuzz's `hb-ot-shape-complex-thai.cc`.
 *
 * SARA AM is a vowel that is drawn as two things, a ring above the consonant and
 * a vowel after it, and written as one character. Uniscribe pulls it apart before
 * a font sees it, putting the ring (NIKHAHIT) in front of any tone mark on the
 * consonant so that the tone sits above it; fonts are made for that, so this does
 * the same.
 *
 * **Fonts with no Thai `GSUB`.** Older Thai fonts have no layout rules and carry,
 * in the private use area, copies of the marks drawn lower or further left, and
 * of two consonants without their descenders. Windows and the old Mac OS put them
 * at different code points. The rules that pick them were recovered from
 * HarfBuzz's answers (tools/oracle/hb_thai_golden.py), which is what this is held
 * to: two small machines read the run in the order it was written, one for what
 * is above a consonant and one for what is below it.
 */

#include <ghoti.io/font/cmap.h>
#include <string.h>
#include "plan.h"
#include "uprops.h"

/** SARA AM in Thai (U+0E33) or in Lao (U+0EB3). */
static bool gfnt_thai_is_sara_am(uint32_t u) {
  return (u & ~0x0080u) == 0x0E33u;
}

/**
 * The tone marks and the other signs above a consonant, which NIKHAHIT goes
 * below. Lao's U+0EBB counts, though it has no Thai twin.
 */
static bool gfnt_thai_is_tone_mark(uint32_t u) {
  uint32_t x = u & ~0x0080u;

  return (x >= 0x0E34 && x <= 0x0E37) || (x >= 0x0E47 && x <= 0x0E4E)
      || x == 0x0E31 || x == 0x0E3B;
}

/** What the private-use rules need to know about a consonant. */
typedef enum GFNT_ThaiConsonant {
  GFNT_THAI_PLAIN,      ///< Nothing sticks out.
  GFNT_THAI_ASCENDER,   ///< PO PLA, FO FA, FO FAN: a mark above has to move left.
  GFNT_THAI_REMOVABLE,  ///< YO YING, THO THAN: the descender gives way to a mark below.
  GFNT_THAI_DESCENDER,  ///< DO CHADA, TO PATAK: a mark below has to move down.
  GFNT_THAI_OTHER       ///< Not a consonant.
} GFNT_ThaiConsonant;

static GFNT_ThaiConsonant gfnt_thai_consonant(uint32_t u) {
  if (u == 0x0E1B || u == 0x0E1D || u == 0x0E1F) {
    return GFNT_THAI_ASCENDER;
  }
  if (u == 0x0E0D || u == 0x0E10) {
    return GFNT_THAI_REMOVABLE;
  }
  if (u == 0x0E0E || u == 0x0E0F) {
    return GFNT_THAI_DESCENDER;
  }
  return u >= 0x0E01 && u <= 0x0E2E ? GFNT_THAI_PLAIN : GFNT_THAI_OTHER;
}

/** A private-use form: the Windows code point, then the Mac one. */
typedef struct GFNT_ThaiForm {
  uint16_t from;
  uint16_t windows;
  uint16_t mac;
} GFNT_ThaiForm;

/** Moved down: the tone marks with nothing under them, and the vowels below. */
static const GFNT_ThaiForm gfnt_thai_down[] = {
  {0x0E48, 0xF70A, 0xF88B}, {0x0E49, 0xF70B, 0xF88E},
  {0x0E4A, 0xF70C, 0xF891}, {0x0E4B, 0xF70D, 0xF894},
  {0x0E4C, 0xF70E, 0xF897}, {0x0E38, 0xF718, 0xF89B},
  {0x0E39, 0xF719, 0xF89C}, {0x0E3A, 0xF71A, 0xF89D}, {0, 0, 0},
};

/** Moved down and left: a tone mark straight after an ascender. */
static const GFNT_ThaiForm gfnt_thai_down_left[] = {
  {0x0E48, 0xF705, 0xF88C}, {0x0E49, 0xF706, 0xF88F},
  {0x0E4A, 0xF707, 0xF892}, {0x0E4B, 0xF708, 0xF895},
  {0x0E4C, 0xF709, 0xF898}, {0, 0, 0},
};

/** Moved left: the marks over an ascender. */
static const GFNT_ThaiForm gfnt_thai_left[] = {
  {0x0E48, 0xF713, 0xF88A}, {0x0E49, 0xF714, 0xF88D},
  {0x0E4A, 0xF715, 0xF890}, {0x0E4B, 0xF716, 0xF893},
  {0x0E4C, 0xF717, 0xF896}, {0x0E31, 0xF710, 0xF884},
  {0x0E34, 0xF701, 0xF885}, {0x0E35, 0xF702, 0xF886},
  {0x0E36, 0xF703, 0xF887}, {0x0E37, 0xF704, 0xF888},
  {0x0E47, 0xF712, 0xF889}, {0x0E4D, 0xF711, 0xF899}, {0, 0, 0},
};

/** The consonants without their descenders. */
static const GFNT_ThaiForm gfnt_thai_cut[] = {
  {0x0E0D, 0xF70F, 0xF89A}, {0x0E10, 0xF700, 0xF89E}, {0, 0, 0},
};

/**
 * Put a form in place of the character, if the table has one for it and the font
 * draws it. The character keeps its properties, so the mark still sorts and is
 * placed as the one it stands for.
 */
static void gfnt_thai_substitute(const GFNT_ShapeCtx * ctx, GFNT_LInfo * info,
    const GFNT_ThaiForm * table) {
  for (; table->from; table++) {
    uint32_t glyph = 0;

    if (table->from != info->unicode) {
      continue;
    }
    if (gfnt_face_glyph_for_codepoint(ctx->face, table->windows, &glyph, NULL)
            == GFNT_OK && glyph) {
      info->unicode = table->windows;
    }
    else if (gfnt_face_glyph_for_codepoint(ctx->face, table->mac, &glyph, NULL)
            == GFNT_OK && glyph) {
      info->unicode = table->mac;
    }
    return;
  }
}

/** How far a consonant's marks have got: above it, then below it. */
typedef enum GFNT_ThaiAbove {
  GFNT_THAI_ABOVE_CLEAR,          ///< Nothing yet over an ordinary consonant.
  GFNT_THAI_ABOVE_ASCENDER,       ///< Nothing yet over an ascender.
  GFNT_THAI_ABOVE_ASCENDER_VOWEL, ///< One mark over an ascender.
  GFNT_THAI_ABOVE_DONE            ///< Nothing more moves.
} GFNT_ThaiAbove;

typedef enum GFNT_ThaiBelow {
  GFNT_THAI_BELOW_CLEAR,      ///< The first mark below stays where it is.
  GFNT_THAI_BELOW_REMOVABLE,  ///< The first mark below takes the descender's place.
  GFNT_THAI_BELOW_TAKEN       ///< A mark below goes down.
} GFNT_ThaiBelow;

static void gfnt_thai_private_use(const GFNT_ShapeCtx * ctx, GFNT_LInfo * info,
    size_t len) {
  // Marks with no consonant are left above, and moved down below.
  GFNT_ThaiAbove above = GFNT_THAI_ABOVE_DONE;
  GFNT_ThaiBelow below = GFNT_THAI_BELOW_TAKEN;
  size_t base = 0;
  bool has_base = false;
  size_t i;

  for (i = 0; i < len; i++) {
    uint32_t u = info[i].unicode;
    bool tone = u >= 0x0E48 && u <= 0x0E4C;
    bool vowel = u == 0x0E31 || (u >= 0x0E34 && u <= 0x0E37) || u == 0x0E47
        || u == 0x0E4D || u == 0x0E4E;

    if (tone || vowel) {
      switch (above) {
        case GFNT_THAI_ABOVE_CLEAR:
          if (tone) {
            gfnt_thai_substitute(ctx, &info[i], gfnt_thai_down);
          }
          above = GFNT_THAI_ABOVE_DONE;
          break;
        case GFNT_THAI_ABOVE_ASCENDER:
          gfnt_thai_substitute(ctx, &info[i],
              tone ? gfnt_thai_down_left : gfnt_thai_left);
          above = GFNT_THAI_ABOVE_ASCENDER_VOWEL;
          break;
        case GFNT_THAI_ABOVE_ASCENDER_VOWEL:
          if (tone) {
            gfnt_thai_substitute(ctx, &info[i], gfnt_thai_left);
          }
          above = GFNT_THAI_ABOVE_DONE;
          break;
        case GFNT_THAI_ABOVE_DONE:
          break;
      }
    }
    else if (u >= 0x0E38 && u <= 0x0E3A) {
      if (below == GFNT_THAI_BELOW_REMOVABLE && has_base) {
        gfnt_thai_substitute(ctx, &info[base], gfnt_thai_cut);
      }
      else if (below == GFNT_THAI_BELOW_TAKEN) {
        gfnt_thai_substitute(ctx, &info[i], gfnt_thai_down);
      }
      below = GFNT_THAI_BELOW_TAKEN;
    }
    else {
      GFNT_ThaiConsonant kind = gfnt_thai_consonant(u);

      above = kind == GFNT_THAI_OTHER ? GFNT_THAI_ABOVE_DONE
          : kind == GFNT_THAI_ASCENDER ? GFNT_THAI_ABOVE_ASCENDER
          : GFNT_THAI_ABOVE_CLEAR;
      below = kind == GFNT_THAI_REMOVABLE ? GFNT_THAI_BELOW_REMOVABLE
          : kind == GFNT_THAI_PLAIN || kind == GFNT_THAI_ASCENDER
          ? GFNT_THAI_BELOW_CLEAR : GFNT_THAI_BELOW_TAKEN;
      base = i;
      has_base = true;
    }
  }
}

static void gfnt_thai_split_sara_am(GFNT_ShapeCtx * ctx, GFNT_LInfo ** chars,
    size_t * len, size_t * capacity) {
  GFNT_LInfo * in = *chars;
  size_t count = *len;
  size_t extra = 0;
  GFNT_LInfo * out;
  size_t w = 0;
  size_t i;

  for (i = 0; i < count; i++) {
    if (gfnt_thai_is_sara_am(in[i].unicode)) {
      extra++;
    }
  }
  if (!extra) {
    return;
  }
  out = ctx->allocator->calloc_fn(ctx->allocator->ctx, count + extra,
      sizeof *out);
  if (!out) {
    ctx->oom = true;
    return;
  }
  for (i = 0; i < count; i++) {
    uint32_t u = in[i].unicode;
    size_t end;
    size_t start;
    size_t k;
    uint32_t old_cluster;

    if (!gfnt_thai_is_sara_am(u)) {
      out[w++] = in[i];
      continue;
    }
    // NIKHAHIT, then SARA AA in the place of SARA AM.
    old_cluster = in[i].cluster;
    out[w] = in[i];
    out[w].unicode = u - 0x0E33 + 0x0E4D;
    gfnt_u_set_props(&out[w]);
    out[w].flags |= GFNT_GF_CONTINUATION;
    // It is a combining mark whatever the table says of the Lao one.
    out[w].gc = 17;  // GUNI_GC_NONSPACING_MARK
    out[w].flags |= GFNT_GF_MARK;
    w++;
    out[w] = in[i];
    out[w].unicode = u - 1;
    gfnt_u_set_props(&out[w]);
    w++;
    end = w;
    start = end - 2;
    while (start > 0 && gfnt_thai_is_tone_mark(out[start - 1].unicode)) {
      start--;
    }
    if (start + 2 < end) {
      // Move NIKHAHIT in front of the tone marks.
      GFNT_LInfo t;
      size_t m;

      gfnt_merge_clusters(out, w, start, end);
      t = out[end - 2];
      for (m = end - 2; m > start; m--) {
        out[m] = out[m - 1];
      }
      out[start] = t;
    }
    else if (start) {
      // NIKHAHIT is combining: it belongs to the cluster before it.
      gfnt_merge_clusters(out, w, start - 1, end);
    }
    // And what follows in the same cluster, still to be copied, goes with it.
    for (k = i + 1; k < count && in[k].cluster == old_cluster; k++) {
      in[k].cluster = out[w - 1].cluster;
    }
  }
  ctx->allocator->free_fn(ctx->allocator->ctx, in);
  *chars = out;
  *len = w;
  *capacity = count + extra;
}

static void gfnt_thai_preprocess(GFNT_ShapeCtx * ctx, GFNT_LInfo ** chars,
    size_t * len, size_t * capacity) {
  gfnt_thai_split_sara_am(ctx, chars, len, capacity);
  // Thai only, and only when the font's `GSUB` says nothing about Thai.
  if (!ctx->oom && ctx->plan->script == GFNT_TAG('t', 'h', 'a', 'i')
      && ctx->plan->tables[0].script != GFNT_TAG('t', 'h', 'a', 'i')) {
    gfnt_thai_private_use(ctx, *chars, *len);
  }
}

const GFNT_Shaper gfnt_shaper_thai = {
  .name = "thai",
  .preprocess_text = gfnt_thai_preprocess,
  .normalization = GFNT_NORM_COMPOSED_DIACRITICS,
  .zero_width_marks = 2,
  .fallback_position = false,
  .unsafe_everywhere = true,
};
