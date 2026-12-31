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
 * Everything a loaded face can be asked that no other harness asks, over a whole font file.
 *
 * Three option bytes, then the font. The first picks how it is loaded (ordinary or as a damaged font, with `loca`
 * entries that run backwards read or not) and the location; the second picks what is written back; the third is the
 * first glyph asked about. The other harnesses each take one table and stop at its reader. This one asks for names,
 * codes and CIDs, `MATH`, `COLR` and `CPAL`, `feat`, baselines, ligature carets, strikes and their images, and hands
 * the face to every writer.
 *
 * Three properties are checked and not only that nothing crashes: a font a writer made loads again, unless the writer
 * only carries the source's bytes; a glyph a lookup
 * answers is one the face has; and a face that loads in the ordinary way loads as a damaged one, with as many glyphs.
 */

#include <cstdint>
#include <cstdio>
#include <vector>

#include <ghoti.io/font/font.h>
#include <ghoti.io/font/outline.h>
#include <ghoti.io/font/pdf.h>
#include <ghoti.io/font/shape.h>
#include <ghoti.io/font/write.h>

namespace {

constexpr uint32_t kGlyphs = 12;

void require(bool holds) {
  if (!holds) {
    __builtin_trap();
  }
}

/** A blob that carries a font's own bytes, which may be damaged: a load may refuse it, and must not crash. */
void try_load(GFNT_Blob * blob) {
  GFNT_Face * again = nullptr;
  if (gfnt_face_load(blob, 0, nullptr, nullptr, &again, nullptr) == GFNT_OK) {
    gfnt_face_free(again);
  }
  gfnt_blob_destroy(blob);
}

/**
 * A blob a writer made: a face again, with @p glyphs glyphs when that is not zero, and an em
 * when @p from has one.
 */
void reload(GFNT_Blob * blob, const GFNT_Face * from, size_t glyphs) {
  GFNT_Face * again = nullptr;
  size_t count = 0;
  GFNT_Error error = {};
  if (gfnt_face_load(blob, 0, nullptr, nullptr, &again, &error) != GFNT_OK) {
    gfnt_error_dump(&error, stderr);
    require(false);
  }
  if (glyphs) {
    require(gfnt_face_num_glyphs(again, &count, nullptr) == GFNT_OK && count == glyphs);
    uint16_t units = 0;
    require(gfnt_face_units_per_em(again, &units, nullptr) == GFNT_OK
        || gfnt_face_units_per_em(from, &units, nullptr) != GFNT_OK);
  }
  gfnt_face_free(again);
  gfnt_blob_destroy(blob);
}

void ask_math(const GFNT_Face * face, const GFNT_Variation * v, uint32_t glyph) {
  int32_t value = 0;
  bool present = false;
  size_t count = 0;
  for (int which = 0; which < 2; which++) {
    gfnt_face_math_glyph_value(face, v, glyph, static_cast<GFNT_MathGlyphValue>(which), &present, &value, nullptr);
  }
  gfnt_face_math_is_extended_shape(face, glyph, &present, nullptr);
  for (int corner = 0; corner < 4; corner++) {
    const auto at = static_cast<GFNT_MathKernCorner>(corner);
    if (gfnt_face_math_kern_count(face, glyph, at, &present, &count, nullptr) == GFNT_OK) {
      for (size_t i = 0; i <= count && i < 8; i++) {
        gfnt_face_math_kern_height_at(face, v, glyph, at, i, &value, nullptr);
        gfnt_face_math_kern_value_at(face, v, glyph, at, i, &value, nullptr);
      }
    }
  }
  for (int vertical = 0; vertical < 2; vertical++) {
    if (gfnt_face_math_variant_count(face, glyph, vertical, &count, nullptr) == GFNT_OK) {
      GFNT_MathVariant variant;
      for (size_t i = 0; i <= count && i < 8; i++) {
        gfnt_face_math_variant_at(face, glyph, vertical, i, &variant, nullptr);
      }
    }
    if (gfnt_face_math_assembly_count(face, glyph, vertical, &count, nullptr) == GFNT_OK) {
      GFNT_MathPart part;
      for (size_t i = 0; i <= count && i < 8; i++) {
        gfnt_face_math_assembly_part_at(face, glyph, vertical, i, &part, nullptr);
      }
    }
    gfnt_face_math_assembly_italics_correction(face, v, glyph, vertical, &value, nullptr);
  }
}

struct Walk {
  const GFNT_Face * face;
  const GFNT_Variation * variation;
  size_t nodes;
};

bool enter_paint(void * user, const GFNT_ColorPaint * paint, size_t) {
  Walk * walk = static_cast<Walk *>(user);
  GFNT_ColorLine line;
  if (gfnt_face_color_line(walk->face, paint, &line, nullptr) == GFNT_OK) {
    GFNT_ColorStop stop;
    for (size_t i = 0; i <= line.stop_count && i < 8; i++) {
      gfnt_face_color_stop(walk->face, paint, i, walk->variation, &stop, nullptr);
    }
  }
  return ++walk->nodes < 512;
}

void leave_paint(void *, const GFNT_ColorPaint *, size_t) {}

void ask_color(const GFNT_Face * face, const GFNT_Variation * v, uint32_t glyph) {
  size_t count = 0;
  bool found = false;
  GFNT_ColorBox box;
  if (gfnt_face_color_layer_count(face, glyph, &count, nullptr) == GFNT_OK) {
    GFNT_ColorLayer layer;
    for (size_t i = 0; i <= count && i < 8; i++) {
      gfnt_face_color_layer(face, glyph, i, &layer, nullptr);
    }
  }
  gfnt_face_color_clip(face, glyph, v, &box, &found, nullptr);
  Walk walk = {face, v, 0};
  const GFNT_PaintVisitor visitor = {enter_paint, leave_paint};
  gfnt_face_color_paint_walk(face, glyph, v, &visitor, &walk, nullptr);
}

void ask_strikes(const GFNT_Face * face, uint32_t glyph, size_t strikes) {
  for (size_t strike = 0; strike < strikes && strike < 3; strike++) {
    GFNT_GlyphImage image;
    GFNT_ColorBitmap bitmap = {};
    gfnt_face_glyph_image(face, glyph, strike, &image, nullptr);
    if (gfnt_face_glyph_color_bitmap(face, glyph, strike, &bitmap, nullptr) == GFNT_OK) {
      gfnt_color_bitmap_to_8bit(&bitmap);
      gfnt_color_bitmap_free(&bitmap);
    }
  }
}

/** The questions about the whole face. */
void ask_face(const GFNT_Face * face, const GFNT_Variation * v, size_t glyphs) {
  uint32_t glyph = 0;
  size_t count = 0;
  int32_t value = 0;
  bool cid = false;

  for (int code = 0; code < 256; code++) {
    if (gfnt_face_glyph_for_code(face, static_cast<uint8_t>(code), &glyph, nullptr) == GFNT_OK) {
      require(glyph == 0 || glyph < glyphs);
    }
  }
  gfnt_face_is_cid_keyed(face, &cid, nullptr);
  for (uint32_t i = 0; i < 40; i++) {
    if (gfnt_face_glyph_for_cid(face, i < 32 ? i : (i - 31) * 8191u, &glyph, nullptr) == GFNT_OK) {
      require(glyph == 0 || glyph < glyphs);
    }
  }
  for (int i = 0; i <= GFNT_MATH_CONSTANT_COUNT; i++) {
    gfnt_face_math_constant(face, v, static_cast<GFNT_MathConstant>(i), &value, nullptr);
  }
  uint32_t overlap = 0;
  gfnt_face_math_min_connector_overlap(face, &overlap, nullptr);

  size_t palettes = 0;
  size_t entries = 0;
  if (gfnt_face_palette_count(face, &palettes, nullptr) == GFNT_OK &&
      gfnt_face_palette_entry_count(face, &entries, nullptr) == GFNT_OK) {
    GFNT_Color color;
    GFNT_PaletteInfo info;
    uint16_t label = 0;
    for (size_t p = 0; p <= palettes && p < 4; p++) {
      gfnt_face_palette_info(face, p, &info, nullptr);
      for (size_t e = 0; e <= entries && e < 8; e++) {
        gfnt_face_palette_color(face, p, e, &color, nullptr);
        gfnt_face_palette_entry_label(face, e, &label, nullptr);
      }
    }
  }
  if (gfnt_face_feat_count(face, &count, nullptr) == GFNT_OK) {
    GFNT_FeatFeature feature;
    GFNT_FeatSelector selector;
    for (size_t i = 0; i <= count && i < 16; i++) {
      gfnt_face_feat_at(face, i, &feature, nullptr);
      for (size_t s = 0; s < 4; s++) {
        gfnt_face_feat_selector_at(face, i, s, &selector, nullptr);
      }
    }
  }
  const GFNT_Tag baselines[] = {
      GFNT_TAG('r', 'o', 'm', 'n'), GFNT_TAG('h', 'a', 'n', 'g'), GFNT_TAG('i', 'd', 'e', 'o')};
  for (GFNT_Tag baseline : baselines) {
    for (int vertical = 0; vertical < 2; vertical++) {
      gfnt_face_baseline(face, baseline, vertical, GFNT_TAG('l', 'a', 't', 'n'), v, 16, &value);
    }
  }
  gfnt_face_gasp_gridfit(face, 12);
  gfnt_face_mvar_value(face, GFNT_TAG('x', 'h', 'g', 't'), 500, v, &value, nullptr);
}

/** The questions about one glyph. */
void ask_glyph(const GFNT_Face * face, const GFNT_Variation * v, uint32_t glyph, size_t glyphs, size_t strikes) {
  char * name = nullptr;
  size_t length = 0;
  if (gfnt_face_glyph_name(face, glyph, nullptr, &name, &length, nullptr) == GFNT_OK) {
    uint32_t back = 0;
    uint32_t text[8];
    size_t count = 0;
    if (gfnt_face_glyph_for_name(face, name, &back, nullptr) == GFNT_OK) {
      require(back < glyphs);
    }
    gfnt_glyph_name_to_unicode(name, glyph & 1u, text, 8, &count, nullptr);
    gfnt_glyph_name_free(nullptr, name);
  }
  int32_t carets[4];
  bool present = false;
  uint32_t variant = 0;
  const uint8_t * program = nullptr;
  GFNT_ProgramReport report;
  gfnt_face_ligature_carets(face, glyph, 0, v, 16, carets, 4);
  gfnt_face_ligature_carets(face, glyph, 1, v, 0, carets, 4);
  if (gfnt_face_rtlm_variant(face, glyph, GFNT_TAG('a', 'r', 'a', 'b'), 0, v, &present, &variant, nullptr) == GFNT_OK &&
      present) {
    require(variant < glyphs);
  }
  if (gfnt_face_glyph_program(face, glyph, &program, &length, nullptr) == GFNT_OK) {
    gfnt_program_validate(program, length, &report);
  }
  GFNT_Outline * outline = nullptr;
  if (gfnt_face_glyph_outline(face, glyph, v, nullptr, &outline, nullptr) == GFNT_OK) {
    gfnt_outline_destroy(outline);
  }
  ask_math(face, v, glyph);
  ask_color(face, v, glyph);
  ask_strikes(face, glyph, strikes);
}

/** Hand the face to the writer @p choice picks. */
void write_back(const GFNT_Face * face, const GFNT_Variation * v, uint8_t choice, size_t glyphs,
    const GFNT_Limits * limits) {
  GFNT_Blob * out = nullptr;
  const uint32_t ids[] = {0, 1, 2, 3, 0xFFFFu};
  const char * const names[] = {"A", ".notdef", nullptr, "uni0041"};

  switch (choice % 8u) {
  case 0:
  case 1:
  case 2: {
    // The tables as they are, in another container. Only a face in an sfnt has a directory to hand over.
    std::vector<GFNT_WriteTable> tables;
    const size_t count = gfnt_face_table_count(face);
    for (size_t i = 0; i < count; i++) {
      GFNT_WriteTable table = {};
      if (gfnt_face_table_tag_at(face, i, &table.tag) == GFNT_OK &&
          gfnt_face_table_data(face, table.tag, &table.data, &table.length) == GFNT_OK) {
        tables.push_back(table);
      }
    }
    if (tables.empty()) {
      return;
    }
    const auto writer = choice % 8u == 0 ? gfnt_write_sfnt : choice % 8u == 1 ? gfnt_write_woff : gfnt_write_woff2;
    if (writer(gfnt_face_flavour(face), tables.data(), tables.size(), limits, nullptr, &out, nullptr) == GFNT_OK) {
      try_load(out);
    }
    return;
  }
  case 3:
    if (gfnt_write_cff(face, limits, nullptr, &out, nullptr) == GFNT_OK) {
      try_load(out);
    }
    return;
  case 4:
    if (gfnt_write_type1(face, static_cast<GFNT_Type1Format>((choice >> 3) & 1u), limits, nullptr, &out, nullptr) ==
        GFNT_OK) {
      reload(out, face, glyphs);
    }
    return;
  case 5:
    if (gfnt_write_bitmap_font(face, 0, static_cast<GFNT_BitmapFormat>((choice >> 3) % GFNT_BITMAP_FORMAT_COUNT),
            limits, nullptr, &out, nullptr) == GFNT_OK) {
      reload(out, face, 0);
    }
    return;
  case 6:
    if (gfnt_pdf_widths(face, ids, 5, v, limits, nullptr, &out, nullptr) == GFNT_OK) {
      gfnt_blob_destroy(out);
    }
    out = nullptr;
    if (gfnt_pdf_simple_widths(face, names, 4, v, limits, nullptr, &out, nullptr) == GFNT_OK) {
      gfnt_blob_destroy(out);
    }
    return;
  default:
    if (gfnt_write_instance(face, v, limits, nullptr, &out, nullptr) == GFNT_OK) {
      reload(out, face, glyphs);
    }
    return;
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size) {
  if (size < 4) {
    return 0;
  }
  const uint8_t options = data[0];
  GFNT_Limits limits;
  gfnt_limits_default(&limits);
  limits.max_blob_bytes = 1u << 20;
  limits.max_glyphs = 2048;
  limits.max_outline_points = 8192;

  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;
  size_t glyphs = 0;
  if (gfnt_blob_create_memory(data + 3, size - 3, GFNT_BLOB_BORROWED, &limits, nullptr, &blob, nullptr) != GFNT_OK) {
    return 0;
  }
  if (options & 1u) {
    GFNT_Face * plain = nullptr;
    size_t before = 0;
    const bool loads = gfnt_face_load(blob, 0, &limits, nullptr, &plain, nullptr) == GFNT_OK;
    const GFNT_Result damaged = gfnt_face_load_damaged(blob, 0, &limits, nullptr, &face, nullptr);
    if (loads) {
      require(damaged == GFNT_OK);
      if (gfnt_face_num_glyphs(plain, &before, nullptr) == GFNT_OK) {
        require(gfnt_face_num_glyphs(face, &glyphs, nullptr) == GFNT_OK && glyphs == before);
      }
      gfnt_face_free(plain);
    }
  } else {
    gfnt_face_load(blob, 0, &limits, nullptr, &face, nullptr);
  }
  if (face && gfnt_face_num_glyphs(face, &glyphs, nullptr) == GFNT_OK) {
    if (options & 2u) {
      gfnt_face_read_unordered_loca(face);
    }
    GFNT_F2Dot14 coords[2] = {static_cast<GFNT_F2Dot14>(((options >> 2) & 7) * 4681 - 16384),
        static_cast<GFNT_F2Dot14>((options >> 5) * 4681 - 16384)};
    size_t axes = 0;
    size_t strikes = 0;
    gfnt_face_axis_count(face, &axes, nullptr);
    gfnt_face_strike_count(face, &strikes, nullptr);
    GFNT_Variation variation = {};
    variation.coords = coords;
    variation.count = axes < 2 ? axes : 2;
    const GFNT_Variation * v = axes ? &variation : nullptr;

    ask_face(face, v, glyphs);
    for (uint32_t g = data[2]; g < data[2] + kGlyphs && g < glyphs + 2; g++) {
      ask_glyph(face, v, g, glyphs, strikes);
    }
    write_back(face, v, data[1], glyphs, &limits);
  }
  gfnt_face_free(face);
  gfnt_blob_destroy(blob);
  return 0;
}
