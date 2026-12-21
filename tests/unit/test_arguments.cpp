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
 * A query asked of no face, or with nowhere to put its answer, is refused as a
 * bad argument (GFNT_ERR_INVALID) and writes nothing.
 */

#include <cstdint>
#include <cstdio>

#include <ghoti.io/font/bitmap.h>
#include <ghoti.io/font/blob.h>
#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/color.h>
#include <ghoti.io/font/cvt.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/featurevar.h>
#include <ghoti.io/font/math.h>
#include <ghoti.io/font/name.h>
#include <ghoti.io/font/shape.h>
#include <ghoti.io/font/stat.h>
#include <ghoti.io/font/variation.h>

#include <gtest/gtest.h>

#include "../test_helpers.h"

namespace {

struct Loaded {
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;
  explicit Loaded(const char * name) {
    gfnt_blob_create_file(gfnttest::data(std::string("fonts/") + name).c_str(), nullptr, nullptr,
        &blob, nullptr);
    gfnt_face_load(blob, 0, nullptr, nullptr, &face, nullptr);
  }
  ~Loaded() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
};

#define REFUSED(call) EXPECT_EQ((call), GFNT_ERR_INVALID)

}  // namespace

TEST(Arguments, MathQueries) {
  Loaded font("math.ttf");
  ASSERT_NE(font.face, nullptr);
  int32_t value = 0;
  uint32_t overlap = 0;
  bool present = false;
  size_t count = 0;
  GFNT_MathVariant variant{};
  GFNT_MathPart part{};
  for (const GFNT_Face * face : {static_cast<const GFNT_Face *>(nullptr),
           static_cast<const GFNT_Face *>(font.face)}) {
    const bool none = face == nullptr;
    int32_t * out = none ? &value : nullptr;
    size_t * sizes = none ? &count : nullptr;
    bool * flag = none ? &present : nullptr;
    REFUSED(gfnt_face_math_constant(face, nullptr, GFNT_MATH_RADICAL_KERN_AFTER_DEGREE, out,
        nullptr));
    REFUSED(gfnt_face_math_glyph_value(face, nullptr, 1, GFNT_MATH_ITALICS_CORRECTION, flag, out,
        nullptr));
    REFUSED(gfnt_face_math_is_extended_shape(face, 1, flag, nullptr));
    REFUSED(gfnt_face_math_kern_count(face, 1, GFNT_MATH_KERN_TOP_LEFT, flag, sizes, nullptr));
    REFUSED(gfnt_face_math_kern_height_at(face, nullptr, 1, GFNT_MATH_KERN_TOP_LEFT, 0, out,
        nullptr));
    REFUSED(gfnt_face_math_kern_value_at(face, nullptr, 1, GFNT_MATH_KERN_TOP_LEFT, 0, out,
        nullptr));
    REFUSED(gfnt_face_math_min_connector_overlap(face, none ? &overlap : nullptr, nullptr));
    REFUSED(gfnt_face_math_variant_count(face, 1, true, sizes, nullptr));
    REFUSED(gfnt_face_math_variant_at(face, 1, true, 0, none ? &variant : nullptr, nullptr));
    REFUSED(gfnt_face_math_assembly_count(face, 1, true, sizes, nullptr));
    REFUSED(gfnt_face_math_assembly_italics_correction(face, nullptr, 1, true, out, nullptr));
    REFUSED(gfnt_face_math_assembly_part_at(face, 1, true, 0, none ? &part : nullptr, nullptr));
  }
  REFUSED(gfnt_face_math_kern_count(font.face, 1, static_cast<GFNT_MathKernCorner>(9), &present,
      &count, nullptr));
}

TEST(Arguments, OneGlyphsMirroredForm) {
  Loaded font("layout-gsub.ttf");
  ASSERT_NE(font.face, nullptr);
  bool present = true;
  uint32_t variant = 99;
  GFNT_Error error;
  REFUSED(gfnt_face_rtlm_variant(nullptr, 1, 0, 0, nullptr, &present, &variant, &error));
  EXPECT_EQ(error.result, GFNT_ERR_INVALID);
  REFUSED(gfnt_face_rtlm_variant(font.face, 1, 0, 0, nullptr, nullptr, &variant, nullptr));
  REFUSED(gfnt_face_rtlm_variant(font.face, 1, 0, 0, nullptr, &present, nullptr, nullptr));
  EXPECT_TRUE(present);
  EXPECT_EQ(variant, 99u);
}

TEST(Arguments, StyleAndVariationQueries) {
  Loaded font("variable-stat.ttf");
  ASSERT_NE(font.face, nullptr);
  size_t count = 0, found[4];
  uint16_t id = 0, lookup = 0;
  GFNT_StatAxis axis{};
  GFNT_StatValue value{};
  GFNT_Axis fvar{};
  GFNT_NamedInstance instance{};
  GFNT_F16Dot16 user = 0;
  GFNT_F2Dot14 coord = 0;
  int32_t cvt = 0;
  for (const GFNT_Face * face : {static_cast<const GFNT_Face *>(nullptr),
           static_cast<const GFNT_Face *>(font.face)}) {
    const bool none = face == nullptr;
    size_t * sizes = none ? &count : nullptr;
    REFUSED(gfnt_face_stat_axis_count(face, sizes, nullptr));
    REFUSED(gfnt_face_stat_axis_at(face, 0, none ? &axis : nullptr, nullptr));
    REFUSED(gfnt_face_stat_value_count(face, sizes, nullptr));
    REFUSED(gfnt_face_stat_value_at(face, 0, none ? &value : nullptr, nullptr));
    REFUSED(gfnt_face_stat_value_pair(face, 0, 0, none ? &id : nullptr, none ? &user : nullptr,
        nullptr));
    REFUSED(gfnt_face_stat_elided_fallback(face, none ? &id : nullptr, nullptr));
    REFUSED(gfnt_face_stat_match(face, &user, 1, found, 4, sizes, nullptr));
    REFUSED(gfnt_face_axis_count(face, sizes, nullptr));
    REFUSED(gfnt_face_axis_at(face, 0, none ? &fvar : nullptr, nullptr));
    REFUSED(gfnt_face_instance_count(face, sizes, nullptr));
    REFUSED(gfnt_face_instance_at(face, 0, none ? &instance : nullptr, nullptr));
    REFUSED(gfnt_face_normalize(face, &user, 1, none ? &coord : nullptr, 1, nullptr));
    REFUSED(gfnt_face_cvt_count(face, sizes, nullptr));
    REFUSED(gfnt_face_cvt_values(face, nullptr, none ? &cvt : nullptr, 1, nullptr));
    REFUSED(gfnt_face_feature_variations_count(face, GFNT_TAG('G', 'S', 'U', 'B'), sizes, nullptr));
    REFUSED(gfnt_face_feature_variations_match(face, GFNT_TAG('G', 'S', 'U', 'B'), &coord, 1,
        sizes, nullptr));
    REFUSED(gfnt_face_feature_substitution_count(face, GFNT_TAG('G', 'S', 'U', 'B'), 0, sizes,
        nullptr));
    REFUSED(gfnt_face_feature_substitution_at(face, GFNT_TAG('G', 'S', 'U', 'B'), 0, 0,
        none ? &id : nullptr, sizes, nullptr));
    REFUSED(gfnt_face_feature_substitution_lookup(face, GFNT_TAG('G', 'S', 'U', 'B'), 0, 0, 0,
        none ? &lookup : nullptr, nullptr));
  }
  REFUSED(gfnt_face_variation_dump(nullptr, stdout));
  REFUSED(gfnt_face_variation_dump(font.face, nullptr));
  REFUSED(gfnt_face_stat_dump(nullptr, stdout));
  REFUSED(gfnt_face_stat_dump(font.face, nullptr));
  REFUSED(gfnt_face_feature_variations_dump(nullptr, GFNT_TAG('G', 'S', 'U', 'B'), stdout));
  REFUSED(gfnt_face_feature_variations_dump(font.face, GFNT_TAG('G', 'S', 'U', 'B'), nullptr));
}

TEST(Arguments, ColorQueries) {
  Loaded font("color-v1.ttf");
  ASSERT_NE(font.face, nullptr);
  size_t count = 0;
  uint16_t id = 0;
  GFNT_Color color{};
  GFNT_PaletteInfo info{};
  GFNT_ColorLayer layer{};
  GFNT_PaintRef ref{};
  GFNT_ColorPaint paint{};
  GFNT_ColorLine line{};
  GFNT_ColorStop stop{};
  GFNT_ColorBox box{};
  bool found = false;
  GFNT_PaintVisitor visitor{};
  for (const GFNT_Face * face : {static_cast<const GFNT_Face *>(nullptr),
           static_cast<const GFNT_Face *>(font.face)}) {
    const bool none = face == nullptr;
    size_t * sizes = none ? &count : nullptr;
    REFUSED(gfnt_face_palette_count(face, sizes, nullptr));
    REFUSED(gfnt_face_palette_entry_count(face, sizes, nullptr));
    REFUSED(gfnt_face_palette_color(face, 0, 0, none ? &color : nullptr, nullptr));
    REFUSED(gfnt_face_palette_info(face, 0, none ? &info : nullptr, nullptr));
    REFUSED(gfnt_face_palette_entry_label(face, 0, none ? &id : nullptr, nullptr));
    REFUSED(gfnt_face_color_version(face, none ? &id : nullptr, nullptr));
    REFUSED(gfnt_face_color_layer_count(face, 0, sizes, nullptr));
    REFUSED(gfnt_face_color_layer(face, 0, 0, none ? &layer : nullptr, nullptr));
    REFUSED(gfnt_face_color_base_paint(face, 0, none ? &ref : nullptr, nullptr));
    REFUSED(gfnt_face_color_layer_list_count(face, sizes, nullptr));
    REFUSED(gfnt_face_color_layer_paint(face, 0, none ? &ref : nullptr, nullptr));
    REFUSED(gfnt_face_color_paint(face, ref, nullptr, none ? &paint : nullptr, nullptr));
    REFUSED(gfnt_face_color_line(face, &paint, none ? &line : nullptr, nullptr));
    REFUSED(gfnt_face_color_stop(face, &paint, 0, nullptr, none ? &stop : nullptr, nullptr));
    REFUSED(gfnt_face_color_clip(face, 0, nullptr, none ? &box : nullptr, none ? &found : nullptr,
        nullptr));
    REFUSED(gfnt_face_color_paint_walk(face, 0, nullptr, none ? &visitor : nullptr, nullptr,
        nullptr));
  }
}

TEST(Arguments, NameMappingAndBitmapQueries) {
  Loaded font("color-cbdt.ttf");
  ASSERT_NE(font.face, nullptr);
  size_t count = 0, length = 0;
  uint32_t code = 0, glyph = 0;
  char * text = nullptr;
  GFNT_NameRecord record{};
  GFNT_CmapSubtable subtable{};
  GFNT_Strike strike{};
  GFNT_BitmapGlyph bitmap{};
  GFNT_GlyphImage image{};
  for (const GFNT_Face * face : {static_cast<const GFNT_Face *>(nullptr),
           static_cast<const GFNT_Face *>(font.face)}) {
    const bool none = face == nullptr;
    size_t * sizes = none ? &count : nullptr;
    REFUSED(gfnt_face_name_count(face, sizes, nullptr));
    REFUSED(gfnt_face_name_at(face, 0, none ? &record : nullptr, nullptr));
    REFUSED(gfnt_face_name_decode(face, &record, nullptr, none ? &text : nullptr, &length,
        nullptr));
    REFUSED(gfnt_face_name(face, 1, 0, nullptr, none ? &text : nullptr, &length, nullptr));
    REFUSED(gfnt_face_cmap_count(face, sizes, nullptr));
    REFUSED(gfnt_face_cmap_at(face, 0, none ? &subtable : nullptr, nullptr));
    REFUSED(gfnt_face_cmap_best(face, none ? &subtable : nullptr, nullptr));
    REFUSED(gfnt_cmap_lookup(face, &subtable, 0x41, none ? &glyph : nullptr, nullptr));
    REFUSED(gfnt_face_strike_count(face, sizes, nullptr));
    REFUSED(gfnt_face_strike_at(face, 0, none ? &strike : nullptr, nullptr));
    REFUSED(gfnt_face_glyph_bitmap(face, 0, 0, none ? &bitmap : nullptr, nullptr));
    REFUSED(gfnt_face_glyph_image(face, 0, 0, none ? &image : nullptr, nullptr));
    REFUSED(gfnt_face_bitmap_encoding_count(face, sizes, nullptr));
  }
  // Only a bitmap font has an encoding to be asked for.
  Loaded strikes("bitmap.bdf");
  ASSERT_NE(strikes.face, nullptr);
  REFUSED(gfnt_face_bitmap_encoding_at(nullptr, 0, &code, &glyph, nullptr));
  REFUSED(gfnt_face_name_dump(nullptr, stdout));
  REFUSED(gfnt_face_name_dump(font.face, nullptr));
  REFUSED(gfnt_face_cmap_dump(nullptr, stdout));
  REFUSED(gfnt_face_cmap_dump(font.face, nullptr));
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
