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
 * Shaping random fonts, against HarfBuzz's recorded answers
 * (tools/oracle/hb_random_golden.py): GSUB, GPOS, morx, mort and kerx, Indic
 * syllables, composing, fallback mark placement, variation sequences and
 * variable fonts, in several scripts, directions and language systems. A font with OpenType layout is then
 * subset to the characters of its strings, and the subset has to shape them as
 * the whole font does.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <ghoti.io/font/blob.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/shape.h>
#include <ghoti.io/font/variation.h>
#include <ghoti.io/font/write.h>

#include <gtest/gtest.h>

#include "../test_helpers.h"

namespace {

GFNT_Tag tag_of(const std::string & text) {
  if (text == "-") {
    return 0;
  }
  unsigned char b[4] = {' ', ' ', ' ', ' '};
  for (size_t i = 0; i < text.size() && i < 4; ++i) {
    b[i] = text[i] == '_' ? ' ' : static_cast<unsigned char>(text[i]);
  }
  return GFNT_TAG(b[0], b[1], b[2], b[3]);
}

/** A face over bytes held by the object. */
struct Font {
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;

  bool load(GFNT_Blob * from) {
    blob = from;
    return blob && gfnt_face_load(blob, 0, nullptr, nullptr, &face, nullptr) == GFNT_OK;
  }
  ~Font() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
};

/** The run as "glyph,cluster,ax,ay,dx,dy;...", with glyphs renamed by @p names when given. */
std::string shaped(const GFNT_Face * face, const std::vector<uint32_t> & text,
    const GFNT_ShapeOptions & options, const GFNT_SubsetMap * names) {
  GFNT_ShapedRun run{};
  if (gfnt_face_shape(face, text.data(), text.size(), &options, nullptr, &run, nullptr)
      != GFNT_OK) {
    return "failed";
  }
  std::string out;
  for (size_t i = 0; i < run.count; ++i) {
    const GFNT_ShapedGlyph & g = run.glyphs[i];
    uint32_t glyph = names && g.glyph < names->count ? names->old_of_new[g.glyph] : g.glyph;
    out += (i ? ";" : "") + std::to_string(glyph) + "," + std::to_string(g.cluster) + ","
        + std::to_string(g.x_advance) + "," + std::to_string(g.y_advance) + ","
        + std::to_string(g.x_offset) + "," + std::to_string(g.y_offset);
  }
  gfnt_shaped_run_free(&run);
  return out;
}

/** Whether a run names a glyph the face does not have, which a subset cannot keep. */
bool names_missing_glyph(const std::string & run, size_t glyphs) {
  std::istringstream list(run);
  for (std::string one; std::getline(list, one, ';');) {
    if (std::stoul(one) >= glyphs) {
      return true;
    }
  }
  return false;
}

bool has_table(const std::vector<uint8_t> & font, const char * tag) {
  const size_t count = font.size() > 6 ? (font[4] << 8 | font[5]) : 0;
  for (size_t i = 0; i < count && 16 + 16 * i <= font.size(); ++i) {
    if (!std::memcmp(font.data() + 12 + 16 * i, tag, 4)) {
      return true;
    }
  }
  return false;
}

}  // namespace

TEST(ShapeRandom, EveryFontShapesAsHarfBuzzShapedItAndSoDoesItsSubset) {
  std::ifstream golden(gfnttest::data("golden/shape-random.txt"));
  ASSERT_TRUE(golden.good());
  std::string line;
  size_t fonts = 0, subsets = 0, failures = 0, number = 0;
  while (std::getline(golden, line)) {
    ++number;
    std::istringstream words(line);
    std::string word, script, language, direction, location, hex;
    words >> word;
    if (word != "case") {
      continue;
    }
    words >> script >> language >> direction >> location >> hex;
    std::vector<uint8_t> bytes(hex.size() / 2);
    for (size_t i = 0; i < bytes.size(); ++i) {
      bytes[i] = static_cast<uint8_t>(std::stoul(hex.substr(2 * i, 2), nullptr, 16));
    }
    Font whole;
    GFNT_Blob * blob = nullptr;
    ASSERT_EQ(gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_COPY, nullptr,
                  nullptr, &blob, nullptr), GFNT_OK);
    ASSERT_TRUE(whole.load(blob)) << "line " << number;
    GFNT_ShapeOptions options{};
    options.script = tag_of(script);
    options.language = tag_of(language);
    options.direction = direction == "rtl" ? GFNT_DIRECTION_RTL
        : direction == "ttb" ? GFNT_DIRECTION_TTB
        : direction == "btt" ? GFNT_DIRECTION_BTT
                             : gfnt_shape_script_direction(options.script);

    std::vector<GFNT_F2Dot14> normalised(64);
    GFNT_Variation variation{};
    if (location != "-") {
      size_t axes = 0;
      ASSERT_EQ(gfnt_face_axis_count(whole.face, &axes, nullptr), GFNT_OK);
      std::vector<GFNT_F16Dot16> user(axes);
      for (size_t k = 0; k < axes; ++k) {
        GFNT_Axis axis{};
        ASSERT_EQ(gfnt_face_axis_at(whole.face, k, &axis, nullptr), GFNT_OK);
        user[k] = axis.def;
      }
      std::istringstream settings(location);
      for (std::string item; std::getline(settings, item, ',');) {
        const double value = std::stod(item.substr(5));
        for (size_t k = 0; k < axes; ++k) {
          GFNT_Axis axis{};
          ASSERT_EQ(gfnt_face_axis_at(whole.face, k, &axis, nullptr), GFNT_OK);
          if (axis.tag == tag_of(item.substr(0, 4))) {
            user[k] = static_cast<GFNT_F16Dot16>(value * 65536.0 + (value < 0 ? -0.5 : 0.5));
          }
        }
      }
      ASSERT_EQ(gfnt_face_normalize(whole.face, user.data(), axes, normalised.data(), 64, nullptr),
          GFNT_OK);
      variation.coords = normalised.data();
      variation.count = axes;
      options.variation = &variation;
    }

    std::vector<std::vector<uint32_t>> texts;
    std::set<uint32_t> characters = {0x20u, 0x25CCu};
    for (std::string string; words >> string;) {
      const size_t equals = string.find('=');
      std::vector<uint32_t> text;
      std::istringstream list(string.substr(0, equals));
      for (std::string value; std::getline(list, value, ',');) {
        text.push_back(static_cast<uint32_t>(std::stoul(value, nullptr, 16)));
        characters.insert(text.back());
      }
      const std::string got = shaped(whole.face, text, options, nullptr);
      if (got != string.substr(equals + 1)) {
        EXPECT_EQ(got, string.substr(equals + 1)) << "line " << number << " " << string;
        ASSERT_LT(++failures, 5u);
      }
      texts.push_back(text);
    }
    ++fonts;
    size_t glyphs = 0;
    ASSERT_EQ(gfnt_face_num_glyphs(whole.face, &glyphs, nullptr), GFNT_OK);

    // A subset drops Apple's shaping tables and variation-sequence cmaps, and without OpenType
    // layout the shaper's own composing decides what a run needs.
    if (has_table(bytes, "morx") || has_table(bytes, "mort") || has_table(bytes, "kerx")
        || !(has_table(bytes, "GSUB") || has_table(bytes, "GPOS"))
        || std::any_of(characters.begin(), characters.end(), [](uint32_t c) {
             return (c >= 0xFE00u && c <= 0xFE0Fu) || c >= 0xE0100u;
           })) {
      continue;
    }
    const std::vector<uint32_t> wanted(characters.begin(), characters.end());
    GFNT_SubsetMap map{};
    GFNT_SubsetOptions subsetting;
    gfnt_subset_options_init(&subsetting);
    subsetting.codepoints = wanted.data();
    subsetting.codepoint_count = wanted.size();
    subsetting.map = &map;
    GFNT_Blob * small = nullptr;
    GFNT_Error error;
    gfnt_error_clear(&error);
    const GFNT_Result made = gfnt_subset(whole.face, &subsetting, nullptr, nullptr, &small, &error);
    if (made != GFNT_OK) {
      gfnt_error_dump(&error, stderr);
    }
    ASSERT_EQ(made, GFNT_OK) << "line " << number;
    Font part;
    ASSERT_TRUE(part.load(small)) << "line " << number;
    for (const std::vector<uint32_t> & text : texts) {
      const std::string expected = shaped(whole.face, text, options, nullptr);
      if (names_missing_glyph(expected, glyphs)) {
        continue;
      }
      const std::string got = shaped(part.face, text, options, &map);
      if (got != expected) {
        EXPECT_EQ(got, expected) << "subset, line " << number;
        ASSERT_LT(++failures, 5u);
      }
    }
    gfnt_subset_map_free(&map, nullptr);
    ++subsets;
  }
  EXPECT_GT(fonts, 200u);
  EXPECT_GT(subsets, 150u);
}

// The font's GDEF states glyph classes and two mark sets, and the sets' offsets point into
// their own header. The subset used to drop the whole GDEF for that, so the marks kept their
// advances. The answer for the whole font is HarfBuzz's.
TEST(ShapeRandom, AMarkSetThatCannotBeReadDoesNotCostTheSubsetItsGlyphClasses) {
  Font whole, part;
  GFNT_Blob * blob = nullptr;
  ASSERT_EQ(gfnt_blob_create_file(gfnttest::data("golden/gdef-bad-mark-set.ttf").c_str(), nullptr,
                nullptr, &blob, nullptr), GFNT_OK);
  ASSERT_TRUE(whole.load(blob));
  GFNT_ShapeOptions options{};
  options.script = GFNT_TAG('l', 'a', 't', 'n');
  const std::vector<uint32_t> text = {0x47, 0x41, 0x45, 0x48};
  const std::string expected =
      "8,0,580,0,0,0;1,1,510,0,0,0;5,2,0,0,-550,0;4,3,0,0,-540,0";
  EXPECT_EQ(shaped(whole.face, text, options, nullptr), expected);

  const std::vector<uint32_t> wanted = {0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48};
  GFNT_SubsetMap map{};
  GFNT_SubsetOptions subsetting;
  gfnt_subset_options_init(&subsetting);
  subsetting.codepoints = wanted.data();
  subsetting.codepoint_count = wanted.size();
  subsetting.map = &map;
  GFNT_Blob * small = nullptr;
  ASSERT_EQ(gfnt_subset(whole.face, &subsetting, nullptr, nullptr, &small, nullptr), GFNT_OK);
  ASSERT_TRUE(part.load(small));
  EXPECT_EQ(shaped(part.face, text, options, &map), expected);
  gfnt_subset_map_free(&map, nullptr);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
