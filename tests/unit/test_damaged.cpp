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
 * One byte at a time: every byte of the tables the per-table readers walk is set
 * to a few values, and the queries over that table are asked again. Each answers
 * or refuses by name; none reports an internal error, and none crashes. The
 * fixtures are the ones the queries are tested on when undamaged.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

#include <ghoti.io/font/blob.h>
#include <ghoti.io/font/bitmap.h>
#include <ghoti.io/font/charstring.h>
#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/color.h>
#include <ghoti.io/font/cvt.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/featurevar.h>
#include <ghoti.io/font/glyph.h>
#include <ghoti.io/font/math.h>
#include <ghoti.io/font/metrics.h>
#include <ghoti.io/font/name.h>
#include <ghoti.io/font/outline.h>
#include <ghoti.io/font/shape.h>
#include <ghoti.io/font/stat.h>
#include <ghoti.io/font/variation.h>

#include <gtest/gtest.h>

#include "../test_helpers.h"

namespace {

std::vector<uint8_t> read_font(const std::string & name) {
  std::ifstream file(gfnttest::data("fonts/" + name), std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(file)),
      std::istreambuf_iterator<char>());
}

bool find_table(const std::vector<uint8_t> & font, const char * tag, size_t * offset,
    size_t * length) {
  const auto u32 = [&](size_t at) {
    return static_cast<size_t>(font[at]) << 24 | font[at + 1] << 16 | font[at + 2] << 8
        | font[at + 3];
  };
  if (font.size() < 12) {
    return false;
  }
  for (size_t i = 0; i < static_cast<size_t>(font[4] << 8 | font[5]); ++i) {
    if (!std::memcmp(font.data() + 12 + 16 * i, tag, 4)) {
      *offset = u32(12 + 16 * i + 8);
      *length = u32(12 + 16 * i + 12);
      return *offset + *length <= font.size();
    }
  }
  return false;
}

/** Damage each byte of @p tag in turn and run @p ask on the face that results. */
size_t damage(std::vector<uint8_t> bytes, const char * tag,
    const std::function<void(GFNT_Face *)> & ask) {
  size_t offset = 0, length = 0, faces = 0;
  EXPECT_TRUE(find_table(bytes, tag, &offset, &length)) << tag;
  // A long table is sampled, by a stride that visits both halves of 16-bit fields.
  const size_t stride = length > 600 ? (length / 600) | 1u : 1;
  for (size_t at = offset; at < offset + length; at += stride) {
    const uint8_t was = bytes[at];
    const uint8_t values[] = {0x00, 0x01, 0x03, 0x7F, 0x80, 0xFF,
        static_cast<uint8_t>(was + 1u)};
    for (const uint8_t value : values) {
      bytes[at] = value;
      GFNT_Blob * blob = nullptr;
      GFNT_Face * face = nullptr;
      if (gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_COPY, nullptr, nullptr,
              &blob, nullptr) == GFNT_OK
          && gfnt_face_load(blob, 0, nullptr, nullptr, &face, nullptr) == GFNT_OK) {
        ask(face);
        ++faces;
      }
      gfnt_face_free(face);
      gfnt_blob_destroy(blob);
    }
    bytes[at] = was;
  }
  return faces;
}

#define ANSWERED(call) EXPECT_NE((call), GFNT_ERR_INTERNAL)

FILE * sink() {
  static FILE * out = std::fopen("/dev/null", "w") ? std::fopen("/dev/null", "w") : std::tmpfile();
  return out;
}

/** The variation half way along every axis the face states. */
struct Halfway {
  std::vector<GFNT_F2Dot14> coords;
  std::vector<GFNT_F16Dot16> user;
  GFNT_Variation variation{};

  explicit Halfway(const GFNT_Face * face) {
    size_t axes = 0;
    if (gfnt_face_axis_count(face, &axes, nullptr) != GFNT_OK || axes == 0 || axes > 16) {
      return;
    }
    for (size_t k = 0; k < axes; ++k) {
      GFNT_Axis axis{};
      ANSWERED(gfnt_face_axis_at(face, k, &axis, nullptr));
      user.push_back(axis.def / 2 + axis.max / 2);
    }
    coords.resize(axes);
    if (gfnt_face_normalize(face, user.data(), axes, coords.data(), axes, nullptr) != GFNT_OK) {
      coords.assign(axes, 0x2000);
    }
    variation.coords = coords.data();
    variation.count = axes;
  }
  const GFNT_Variation * get() const { return variation.count ? &variation : nullptr; }
};

void ask_math(GFNT_Face * face) {
  const Halfway at(face);
  int32_t value = 0;
  uint32_t overlap = 0;
  gfnt_face_has_math(face);
  for (int c = 0; c < GFNT_MATH_CONSTANT_COUNT; ++c) {
    ANSWERED(gfnt_face_math_constant(face, at.get(), static_cast<GFNT_MathConstant>(c), &value,
        nullptr));
  }
  ANSWERED(gfnt_face_math_min_connector_overlap(face, &overlap, nullptr));
  for (uint32_t glyph = 0; glyph < 24; ++glyph) {
    bool present = false;
    size_t count = 0;
    for (int which = 0; which < 2; ++which) {
      ANSWERED(gfnt_face_math_glyph_value(face, at.get(), glyph,
          static_cast<GFNT_MathGlyphValue>(which), &present, &value, nullptr));
    }
    ANSWERED(gfnt_face_math_is_extended_shape(face, glyph, &present, nullptr));
    for (int corner = 0; corner < 4; ++corner) {
      const GFNT_MathKernCorner which = static_cast<GFNT_MathKernCorner>(corner);
      count = 0;
      ANSWERED(gfnt_face_math_kern_count(face, glyph, which, &present, &count, nullptr));
      for (size_t i = 0; i < count && i < 8; ++i) {
        ANSWERED(gfnt_face_math_kern_height_at(face, at.get(), glyph, which, i, &value, nullptr));
        ANSWERED(gfnt_face_math_kern_value_at(face, at.get(), glyph, which, i, &value, nullptr));
      }
    }
    for (const bool vertical : {false, true}) {
      GFNT_MathVariant variant{};
      GFNT_MathPart part{};
      count = 0;
      ANSWERED(gfnt_face_math_variant_count(face, glyph, vertical, &count, nullptr));
      for (size_t i = 0; i < count && i < 8; ++i) {
        ANSWERED(gfnt_face_math_variant_at(face, glyph, vertical, i, &variant, nullptr));
      }
      count = 0;
      ANSWERED(gfnt_face_math_assembly_count(face, glyph, vertical, &count, nullptr));
      ANSWERED(gfnt_face_math_assembly_italics_correction(face, at.get(), glyph, vertical, &value,
          nullptr));
      for (size_t i = 0; i < count && i < 8; ++i) {
        ANSWERED(gfnt_face_math_assembly_part_at(face, glyph, vertical, i, &part, nullptr));
      }
    }
  }
}

void ask_stat(GFNT_Face * face) {
  size_t axes = 0, values = 0;
  uint16_t name = 0;
  gfnt_face_has_stat(face);
  ANSWERED(gfnt_face_stat_axis_count(face, &axes, nullptr));
  ANSWERED(gfnt_face_stat_value_count(face, &values, nullptr));
  ANSWERED(gfnt_face_stat_elided_fallback(face, &name, nullptr));
  for (size_t i = 0; i < axes && i < 16; ++i) {
    GFNT_StatAxis axis{};
    ANSWERED(gfnt_face_stat_axis_at(face, i, &axis, nullptr));
  }
  for (size_t i = 0; i < values && i < 32; ++i) {
    GFNT_StatValue value{};
    uint16_t index = 0;
    GFNT_F16Dot16 at = 0;
    ANSWERED(gfnt_face_stat_value_at(face, i, &value, nullptr));
    for (size_t p = 0; p < 4; ++p) {
      ANSWERED(gfnt_face_stat_value_pair(face, i, p, &index, &at, nullptr));
    }
  }
  const Halfway at(face);
  size_t found[16];
  size_t count = 0;
  ANSWERED(gfnt_face_stat_match(face, at.user.data(), at.user.size(), found, 16, &count, nullptr));
  ANSWERED(gfnt_face_stat_dump(face, sink()));
}

void ask_variable(GFNT_Face * face) {
  const Halfway at(face);
  size_t count = 0;
  gfnt_face_is_variable(face);
  ANSWERED(gfnt_face_instance_count(face, &count, nullptr));
  for (size_t i = 0; i < count && i < 8; ++i) {
    GFNT_NamedInstance instance{};
    ANSWERED(gfnt_face_instance_at(face, i, &instance, nullptr));
  }
  ANSWERED(gfnt_face_variation_dump(face, sink()));
  for (uint32_t glyph = 0; glyph < 12; ++glyph) {
    int32_t advance = 0;
    GFNT_Outline * outline = nullptr;
    ANSWERED(gfnt_face_glyph_advance(face, glyph, at.get(), &advance, nullptr));
    ANSWERED(gfnt_face_glyph_outline(face, glyph, at.get(), nullptr, &outline, nullptr));
    gfnt_outline_destroy(outline);
  }
  size_t values = 0;
  if (gfnt_face_cvt_count(face, &values, nullptr) == GFNT_OK && values && values < 4096) {
    std::vector<int32_t> cvt(values);
    ANSWERED(gfnt_face_cvt_values(face, at.get(), cvt.data(), values, nullptr));
  }
  for (const GFNT_Tag table : {GFNT_TAG('G', 'S', 'U', 'B'), GFNT_TAG('G', 'P', 'O', 'S')}) {
    size_t records = 0, record = 0;
    ANSWERED(gfnt_face_feature_variations_count(face, table, &records, nullptr));
    ANSWERED(gfnt_face_feature_variations_match(face, table, at.coords.data(), at.coords.size(),
        &record, nullptr));
    for (size_t r = 0; r < records && r < 4; ++r) {
      size_t substitutions = 0;
      ANSWERED(gfnt_face_feature_substitution_count(face, table, r, &substitutions, nullptr));
      for (size_t i = 0; i < substitutions && i < 4; ++i) {
        uint16_t feature = 0, lookup = 0;
        size_t lookups = 0;
        ANSWERED(gfnt_face_feature_substitution_at(face, table, r, i, &feature, &lookups,
            nullptr));
        for (size_t p = 0; p < lookups && p < 4; ++p) {
          ANSWERED(gfnt_face_feature_substitution_lookup(face, table, r, i, p, &lookup, nullptr));
        }
      }
    }
    ANSWERED(gfnt_face_feature_variations_dump(face, table, sink()));
  }
}

void ask_color(GFNT_Face * face) {
  const Halfway at(face);
  size_t palettes = 0, entries = 0, layers = 0;
  uint16_t version = 0, label = 0;
  gfnt_face_has_palettes(face);
  gfnt_face_has_color_layers(face);
  ANSWERED(gfnt_face_palette_count(face, &palettes, nullptr));
  ANSWERED(gfnt_face_palette_entry_count(face, &entries, nullptr));
  for (size_t p = 0; p < palettes && p < 4; ++p) {
    GFNT_PaletteInfo info{};
    ANSWERED(gfnt_face_palette_info(face, p, &info, nullptr));
    for (size_t e = 0; e < entries && e < 8; ++e) {
      GFNT_Color color{};
      ANSWERED(gfnt_face_palette_color(face, p, e, &color, nullptr));
      ANSWERED(gfnt_face_palette_entry_label(face, e, &label, nullptr));
    }
  }
  ANSWERED(gfnt_face_color_version(face, &version, nullptr));
  ANSWERED(gfnt_face_color_layer_list_count(face, &layers, nullptr));
  std::vector<GFNT_PaintRef> pending;
  for (size_t i = 0; i < layers && i < 16; ++i) {
    GFNT_PaintRef ref{};
    if (gfnt_face_color_layer_paint(face, i, &ref, nullptr) == GFNT_OK) {
      pending.push_back(ref);
    }
  }
  for (uint32_t glyph = 0; glyph < 24; ++glyph) {
    size_t count = 0;
    GFNT_PaintRef ref{};
    GFNT_ColorBox box{};
    bool found = false;
    ANSWERED(gfnt_face_color_layer_count(face, glyph, &count, nullptr));
    for (size_t i = 0; i < count && i < 8; ++i) {
      GFNT_ColorLayer layer{};
      ANSWERED(gfnt_face_color_layer(face, glyph, i, &layer, nullptr));
    }
    if (gfnt_face_color_base_paint(face, glyph, &ref, nullptr) == GFNT_OK) {
      pending.push_back(ref);
    }
    ANSWERED(gfnt_face_color_clip(face, glyph, at.get(), &box, &found, nullptr));
  }
  for (const GFNT_PaintRef ref : pending) {
    GFNT_ColorPaint paint{};
    if (gfnt_face_color_paint(face, ref, at.get(), &paint, nullptr) != GFNT_OK) {
      continue;
    }
    GFNT_ColorLine line{};
    if (gfnt_face_color_line(face, &paint, &line, nullptr) == GFNT_OK) {
      for (size_t i = 0; i < line.stop_count && i < 8; ++i) {
        GFNT_ColorStop stop{};
        ANSWERED(gfnt_face_color_stop(face, &paint, i, at.get(), &stop, nullptr));
      }
    }
  }
}

void ask_glyphs(GFNT_Face * face) {
  ANSWERED(gfnt_face_glyph_names_dump(face, sink()));
  for (uint32_t glyph = 0; glyph < 10; ++glyph) {
    GFNT_Outline * outline = nullptr;
    GFNT_CharstringType type;
    const uint8_t * bytes = nullptr;
    size_t length = 0;
    GFNT_CharstringMetrics metrics{};
    int32_t advance = 0;
    ANSWERED(gfnt_face_glyph_outline(face, glyph, nullptr, nullptr, &outline, nullptr));
    gfnt_outline_destroy(outline);
    ANSWERED(gfnt_face_glyph_advance(face, glyph, nullptr, &advance, nullptr));
    ANSWERED(gfnt_face_glyph_charstring_metrics(face, glyph, &metrics, nullptr));
    if (gfnt_face_glyph_charstring(face, glyph, &type, &bytes, &length, nullptr) == GFNT_OK) {
      ANSWERED(gfnt_charstring_dump(type, bytes, length, &metrics, sink()));
    }
  }
}

void ask_names(GFNT_Face * face) {
  size_t count = 0;
  ANSWERED(gfnt_face_name_count(face, &count, nullptr));
  ANSWERED(gfnt_face_name_dump(face, sink()));
  ANSWERED(gfnt_face_cmap_dump(face, sink()));
  for (size_t i = 0; i < count && i < 24; ++i) {
    GFNT_NameRecord record{};
    char * text = nullptr;
    size_t length = 0;
    if (gfnt_face_name_at(face, i, &record, nullptr) == GFNT_OK) {
      ANSWERED(gfnt_face_name_decode(face, &record, nullptr, &text, &length, nullptr));
      gfnt_name_free(nullptr, text);
    }
  }
  count = 0;
  ANSWERED(gfnt_face_cmap_count(face, &count, nullptr));
  for (size_t i = 0; i < count && i < 8; ++i) {
    GFNT_CmapSubtable subtable{};
    ANSWERED(gfnt_face_cmap_at(face, i, &subtable, nullptr));
    uint32_t glyph = 0;
    for (const uint32_t c : {0u, 0x20u, 0x41u, 0x4E00u, 0xFFFFu, 0x10000u, 0x1F600u}) {
      ANSWERED(gfnt_cmap_lookup(face, &subtable, c, &glyph, nullptr));
    }
  }
}

void ask_strikes(GFNT_Face * face) {
  size_t strikes = 0, pairs = 0;
  ANSWERED(gfnt_face_strike_count(face, &strikes, nullptr));
  for (size_t s = 0; s < strikes && s < 4; ++s) {
    GFNT_Strike strike{};
    ANSWERED(gfnt_face_strike_at(face, s, &strike, nullptr));
    for (uint32_t glyph = 0; glyph < 10; ++glyph) {
      GFNT_BitmapGlyph bitmap{};
      GFNT_GlyphImage image{};
      ANSWERED(gfnt_face_glyph_bitmap(face, glyph, s, &bitmap, nullptr));
      ANSWERED(gfnt_face_glyph_image(face, glyph, s, &image, nullptr));
    }
  }
  if (gfnt_face_bitmap_encoding_count(face, &pairs, nullptr) == GFNT_OK) {
    for (size_t i = 0; i < pairs && i < 16; ++i) {
      uint32_t code = 0, glyph = 0;
      ANSWERED(gfnt_face_bitmap_encoding_at(face, i, &code, &glyph, nullptr));
    }
  }
  ask_glyphs(face);
}

}  // namespace

TEST(Damaged, Outlines) {
  struct Case {
    const char * font;
    const char * table;
  };
  for (const Case & c : {Case{"basic.ttf", "glyf"}, {"basic.ttf", "loca"}, {"cff.otf", "CFF "},
           {"cff-cid.otf", "CFF "}, {"cff-seac.otf", "CFF "}, {"cff-arith.otf", "CFF "},
           {"cff-subrs.otf", "CFF "}, {"cff2-fds.otf", "CFF2"}}) {
    SCOPED_TRACE(std::string(c.font) + " " + c.table);
    EXPECT_GT(damage(read_font(c.font), c.table, ask_glyphs), 50u);
  }
}

TEST(Damaged, NamesAndMappings) {
  for (const char * table : {"name", "cmap", "post", "OS/2", "hmtx"}) {
    SCOPED_TRACE(table);
    EXPECT_GT(damage(read_font("basic.ttf"), table, ask_names), 20u);
  }
}

TEST(Damaged, Strikes) {
  struct Case {
    const char * font;
    const char * table;
  };
  for (const Case & c : {Case{"color-sbix.ttf", "sbix"}, {"color-sbix-metrics.ttf", "sbix"},
           {"color-sbix-dupes.ttf", "sbix"}, {"color-cbdt.ttf", "CBLC"},
           {"color-cbdt.ttf", "CBDT"}, {"color-cbdt-metrics.ttf", "CBLC"},
           {"color-cbdt-metrics.ttf", "CBDT"}, {"color-cbdt-deep.ttf", "CBDT"},
           {"color-cbdt-sizes.ttf", "CBLC"}}) {
    SCOPED_TRACE(std::string(c.font) + " " + c.table);
    EXPECT_GT(damage(read_font(c.font), c.table, ask_strikes), 20u);
  }
}

TEST(Damaged, Math) {
  EXPECT_GT(damage(read_font("math.ttf"), "MATH", ask_math), 1000u);
  EXPECT_GT(damage(read_font("math-variable.ttf"), "MATH", ask_math), 1000u);
}

TEST(Damaged, Stat) {
  EXPECT_GT(damage(read_font("variable-stat.ttf"), "STAT", ask_stat), 500u);
}

TEST(Damaged, Variations) {
  struct Case {
    const char * font;
    const char * table;
  };
  for (const Case & c : {Case{"variable-gvar.ttf", "fvar"}, {"variable-gvar.ttf", "gvar"},
           {"variable-avar2.ttf", "avar"}, {"variable-hvar.ttf", "HVAR"},
           {"variable-cvar.ttf", "cvar"}, {"variable-placement.ttf", "gvar"},
           {"variable-placement-hvar.ttf", "HVAR"}, {"variable-featurevars.ttf", "GSUB"},
           {"variable-featurevars-nested.ttf", "GSUB"}, {"variable-cff2.otf", "CFF2"}}) {
    SCOPED_TRACE(std::string(c.font) + " " + c.table);
    EXPECT_GT(damage(read_font(c.font), c.table, ask_variable), 100u);
  }
}

TEST(Damaged, Color) {
  for (const char * name : {"color-v0.ttf", "color-v0-edges.ttf", "color-v1.ttf",
           "color-v1-var.ttf", "color-v1-varmap.ttf"}) {
    SCOPED_TRACE(name);
    EXPECT_GT(damage(read_font(name), "COLR", ask_color), 300u);
  }
  EXPECT_GT(damage(read_font("color-v1.ttf"), "CPAL", ask_color), 100u);
  EXPECT_GT(damage(read_font("color-cpal0.ttf"), "CPAL", ask_color), 100u);
}

// The random shaping fonts carry the tables no fixture does: the first few with each, shaped
// with their own strings.
TEST(Damaged, Shaping) {
  std::ifstream golden(gfnttest::data("golden/shape-random.txt"));
  ASSERT_TRUE(golden.good());
  const char * const tags[] = {"morx", "mort", "kerx", "GPOS", "GSUB", "GDEF"};
  size_t taken[6] = {};
  size_t faces = 0;
  std::string line;
  while (std::getline(golden, line)) {
    std::istringstream words(line);
    std::string word, script, language, direction, location, hex;
    words >> word >> script >> language >> direction >> location >> hex;
    if (word != "case" || location != "-") {
      continue;
    }
    std::vector<uint8_t> bytes(hex.size() / 2);
    for (size_t i = 0; i < bytes.size(); ++i) {
      bytes[i] = static_cast<uint8_t>(std::stoul(hex.substr(2 * i, 2), nullptr, 16));
    }
    std::vector<std::vector<uint32_t>> texts;
    for (std::string string; texts.size() < 3 && words >> string;) {
      std::vector<uint32_t> text;
      std::istringstream list(string.substr(0, string.find('=')));
      for (std::string value; std::getline(list, value, ',');) {
        text.push_back(static_cast<uint32_t>(std::stoul(value, nullptr, 16)));
      }
      texts.push_back(text);
    }
    for (size_t t = 0; t < 6; ++t) {
      size_t offset = 0, length = 0;
      if (taken[t] >= 3 || !find_table(bytes, tags[t], &offset, &length)) {
        continue;
      }
      ++taken[t];
      faces += damage(bytes, tags[t], [&](GFNT_Face * face) {
        for (const std::vector<uint32_t> & text : texts) {
          GFNT_ShapedRun run{};
          const GFNT_Result result = gfnt_face_shape(face, text.data(), text.size(), nullptr,
              nullptr, &run, nullptr);
          ANSWERED(result);
          if (result == GFNT_OK) {
            gfnt_shaped_run_free(&run);
          }
        }
        ANSWERED(gfnt_face_layout_dump(face, GFNT_TAG('G', 'S', 'U', 'B'), sink()));
        ANSWERED(gfnt_face_layout_dump(face, GFNT_TAG('G', 'P', 'O', 'S'), sink()));
      });
    }
  }
  EXPECT_GT(faces, 10000u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
