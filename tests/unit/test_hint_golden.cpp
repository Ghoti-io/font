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
 * Hinting against FreeType's recorded outlines, point for point in 26.6: every
 * case of the TrueType hint batteries (tools/oracle/hint_golden.py) in the
 * tolerant mode that is the default, and CFF, Type 1 and automatic hinting
 * (tools/oracle/hint_cff_golden.py).
 */

#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <ghoti.io/font/blob.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/hint.h>
#include <ghoti.io/font/outline.h>

#include <gtest/gtest.h>

#include "../test_helpers.h"

namespace {

/** One font at one size in one interpreter. */
struct Hinter {
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;
  GFNT_HintContext * context = nullptr;

  void close() {
    gfnt_hint_context_destroy(context);
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
    context = nullptr;
    face = nullptr;
    blob = nullptr;
  }
  ~Hinter() { close(); }
};

/** A glyph's hinted outline as a golden line states it, or "u" when it was not hinted. */
std::string hinted(const Hinter & run, uint32_t glyph) {
  GFNT_Outline * outline = nullptr;
  GFNT_HintStatus status = GFNT_HINT_STATUS_HINTED;
  GFNT_F26Dot6 advance = 0;
  if (gfnt_face_hinted_outline(run.face, run.context, glyph, nullptr, &outline, &status, &advance,
          nullptr) != GFNT_OK) {
    return "u";
  }
  std::string out = "u";
  if (status != GFNT_HINT_STATUS_UNHINTED_PROGRAM_FAILED) {
    out = std::to_string(advance) + " ";
    const size_t contours = gfnt_outline_contour_count(outline);
    for (size_t c = 0; c < contours; ++c) {
      size_t first = 0, length = 0;
      gfnt_outline_contour_at(outline, c, &first, &length);
      out += (c ? "," : "") + std::to_string(first + length - 1u);
    }
    if (!contours) {
      out += "-";
    }
    for (size_t p = 0; p < gfnt_outline_point_count(outline); ++p) {
      GFNT_Point point;
      GFNT_PointTag tag;
      gfnt_outline_point_at(outline, p, &point, &tag);
      out += " " + std::to_string(point.x) + "," + std::to_string(point.y) + ","
          + (tag == GFNT_POINT_ON ? "1" : "0");
    }
  }
  gfnt_outline_destroy(outline);
  return out;
}

}  // namespace

TEST(HintGolden, EveryBatteryCaseIsFreeTypesPointForPoint) {
  std::ifstream golden(gfnttest::data("golden/hint-batteries.txt"));
  ASSERT_TRUE(golden.good());
  Hinter run;
  std::string line;
  std::string where;
  size_t glyphs = 0;
  size_t failures = 0;
  while (std::getline(golden, line)) {
    std::istringstream words(line);
    std::string word;
    words >> word;
    if (word == "run") {
      std::string name, coords;
      int version = 0;
      uint32_t ppem = 0;
      words >> name >> version >> ppem >> coords;
      where = line;
      run.close();
      ASSERT_EQ(gfnt_blob_create_file(gfnttest::data("golden/hint/" + name).c_str(), nullptr,
                    nullptr, &run.blob, nullptr), GFNT_OK) << where;
      ASSERT_EQ(gfnt_face_load(run.blob, 0, nullptr, nullptr, &run.face, nullptr), GFNT_OK) << where;
      std::vector<GFNT_F2Dot14> values;
      std::istringstream list(coords == "-" ? "" : coords);
      for (std::string value; std::getline(list, value, ',');) {
        values.push_back(static_cast<GFNT_F2Dot14>(std::stol(value)));
      }
      GFNT_Variation variation{};
      variation.coords = values.data();
      variation.count = values.size();
      ASSERT_EQ(gfnt_hint_context_create(run.face, ppem,
                    version == 35 ? GFNT_HINT_VERSION_35 : GFNT_HINT_VERSION_40,
                    GFNT_HINT_MODE_FONT, values.empty() ? nullptr : &variation, &run.context,
                    nullptr), GFNT_OK) << where;
    }
    else if (word == "g") {
      uint32_t glyph = 0;
      words >> glyph;
      std::string expected;
      std::getline(words >> std::ws, expected);
      const std::string got = hinted(run, glyph);
      if (got != expected) {
        EXPECT_EQ(got, expected) << where << " glyph " << glyph;
        ASSERT_LT(++failures, 5u);
      }
      ++glyphs;
    }
  }
  EXPECT_GT(glyphs, 6000u);
}

// CFF, CFF2 and Type 1 with their own stem hints, and the automatic hinter: every glyph
// tools/oracle/hint_cff_golden.py found to be FreeType's.
TEST(HintGolden, CffTypeOneAndAutomaticHintingGiveFreeTypesOutlines) {
  std::ifstream golden(gfnttest::data("golden/hint-cff.txt"));
  ASSERT_TRUE(golden.good());
  Hinter run;
  std::string line, where;
  size_t glyphs = 0, failures = 0;
  while (std::getline(golden, line)) {
    std::istringstream words(line);
    std::string word;
    words >> word;
    if (word == "run") {
      std::string name, mode;
      uint32_t ppem = 0;
      words >> name >> mode >> ppem;
      where = line;
      run.close();
      ASSERT_EQ(gfnt_blob_create_file(gfnttest::data("fonts/" + name).c_str(), nullptr, nullptr,
                    &run.blob, nullptr), GFNT_OK) << where;
      ASSERT_EQ(gfnt_face_load(run.blob, 0, nullptr, nullptr, &run.face, nullptr), GFNT_OK);
      ASSERT_EQ(gfnt_hint_context_create(run.face, ppem, GFNT_HINT_VERSION_AUTO,
                    mode == "auto" ? GFNT_HINT_MODE_AUTO
                        : mode == "autoxy" ? GFNT_HINT_MODE_AUTO_XY : GFNT_HINT_MODE_FONT,
                    nullptr, &run.context, nullptr), GFNT_OK) << where;
    }
    else if (word == "g") {
      uint32_t glyph = 0;
      words >> glyph;
      std::string expected;
      std::getline(words >> std::ws, expected);
      const std::string got = hinted(run, glyph);
      if (got != expected) {
        EXPECT_EQ(got, expected) << where << " glyph " << glyph;
        ASSERT_LT(++failures, 5u);
      }
      ++glyphs;
    }
  }
  EXPECT_GT(glyphs, 5000u);
}

// Strict mode is the same interpreter with no forgiveness: what a tolerant context hints
// without an error it hints the same way, and what it hints with one the strict context
// refuses.
TEST(HintGolden, AStrictContextAgreesOrRefusesAndNeverAnswersOtherwise) {
  std::ifstream golden(gfnttest::data("golden/hint-batteries.txt"));
  ASSERT_TRUE(golden.good());
  Hinter tolerant, strict;
  std::string line;
  size_t agreed = 0, refused = 0, failures = 0;
  while (std::getline(golden, line)) {
    std::istringstream words(line);
    std::string word;
    words >> word;
    if (word == "run") {
      std::string name, coords;
      int version = 0;
      uint32_t ppem = 0;
      words >> name >> version >> ppem >> coords;
      std::vector<GFNT_F2Dot14> values;
      std::istringstream list(coords == "-" ? "" : coords);
      for (std::string value; std::getline(list, value, ',');) {
        values.push_back(static_cast<GFNT_F2Dot14>(std::stol(value)));
      }
      GFNT_Variation variation{};
      variation.coords = values.data();
      variation.count = values.size();
      for (Hinter * one : {&tolerant, &strict}) {
        one->close();
        ASSERT_EQ(gfnt_blob_create_file(gfnttest::data("golden/hint/" + name).c_str(), nullptr,
                      nullptr, &one->blob, nullptr), GFNT_OK) << line;
        ASSERT_EQ(gfnt_face_load(one->blob, 0, nullptr, nullptr, &one->face, nullptr), GFNT_OK);
      }
      const GFNT_HintVersion which = version == 35 ? GFNT_HINT_VERSION_35 : GFNT_HINT_VERSION_40;
      const GFNT_Variation * at = values.empty() ? nullptr : &variation;
      ASSERT_EQ(gfnt_hint_context_create(tolerant.face, ppem, which, GFNT_HINT_MODE_FONT, at,
                    &tolerant.context, nullptr), GFNT_OK) << line;
      // A font program or control value program that fails fails the strict context itself.
      if (gfnt_hint_context_create(strict.face, ppem, which, GFNT_HINT_MODE_FONT_STRICT, at,
              &strict.context, nullptr) != GFNT_OK) {
        strict.context = nullptr;
      }
    }
    else if (word == "g" && strict.context) {
      uint32_t glyph = 0;
      words >> glyph;
      GFNT_Outline * outline = nullptr;
      GFNT_HintStatus status = GFNT_HINT_STATUS_HINTED;
      GFNT_F26Dot6 advance = 0;
      const GFNT_Result result = gfnt_face_hinted_outline(strict.face, strict.context, glyph,
          nullptr, &outline, &status, &advance, nullptr);
      gfnt_outline_destroy(outline);
      if (result != GFNT_OK) {
        ++refused;
        continue;
      }
      if (status != GFNT_HINT_STATUS_UNHINTED_PROGRAM_FAILED) {
        const std::string expected = hinted(tolerant, glyph);
        const std::string got = hinted(strict, glyph);
        if (got != expected) {
          EXPECT_EQ(got, expected) << line;
          ASSERT_LT(++failures, 5u);
        }
        ++agreed;
      }
      else {
        ++refused;
      }
    }
  }
  EXPECT_GT(agreed, 1000u);
  EXPECT_GT(refused, 50u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
