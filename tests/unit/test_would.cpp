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
 * Whether a lookup would substitute, asked through the Indic shaper, against
 * HarfBuzz's recorded answers (tools/oracle/hb_would_golden.py).
 */

#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <ghoti.io/font/blob.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/shape.h>
#include <ghoti.io/font/write.h>

#include <gtest/gtest.h>

#include "../test_helpers.h"

namespace {

std::vector<uint8_t> from_hex(const std::string & hex) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i + 1 < hex.size(); i += 2) {
    out.push_back(static_cast<uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
  }
  return out;
}

struct Loaded {
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;
  ~Loaded() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
  bool load(const std::vector<uint8_t> & bytes) {
    return gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_COPY, nullptr,
               nullptr, &blob, nullptr) == GFNT_OK
        && gfnt_face_load(blob, 0, nullptr, nullptr, &face, nullptr) == GFNT_OK;
  }
};

}  // namespace

TEST(Would, TheIndicShaperPlacesAConsonantAsHarfBuzzDoes) {
  static const uint32_t kTexts[][4] = {{0x915, 0x94D, 0x930, 0x915}, {0x915, 0x94D, 0x915},
      {0x930, 0x94D, 0x915}, {0x915, 0x94D, 0x930}, {0x915, 0x94D, 0x916, 0x915}};
  static const size_t kLengths[] = {4, 3, 3, 3, 4};

  std::ifstream golden(gfnttest::data("golden/would.txt"));
  ASSERT_TRUE(golden.good());
  Loaded base;
  std::vector<GFNT_WriteTable> tables;
  std::string line;
  size_t cases = 0;
  while (std::getline(golden, line)) {
    std::istringstream words(line);
    std::string word;
    words >> word;
    if (word == "base") {
      words >> word;
      ASSERT_TRUE(base.load(from_hex(word)));
      for (size_t i = 0; i < gfnt_face_table_count(base.face); ++i) {
        GFNT_WriteTable table{};
        ASSERT_EQ(gfnt_face_table_tag_at(base.face, i, &table.tag), GFNT_OK);
        ASSERT_EQ(gfnt_face_table_data(base.face, table.tag, &table.data, &table.length), GFNT_OK);
        tables.push_back(table);
      }
    }
    if (word != "case" && line.compare(0, 5, "case ") != 0) {
      continue;
    }
    int kind = 0, seed = 0;
    std::string hex, answers;
    words >> kind >> seed >> hex >> answers;
    const std::vector<uint8_t> gsub = from_hex(hex);
    std::vector<GFNT_WriteTable> with = tables;
    with.push_back({GFNT_TAG('G', 'S', 'U', 'B'), gsub.data(), gsub.size()});
    GFNT_Blob * written = nullptr;
    ASSERT_EQ(gfnt_write_sfnt(0x00010000u, with.data(), with.size(), nullptr, nullptr, &written,
                  nullptr),
        GFNT_OK);
    const uint8_t * data = gfnt_blob_data(written);
    Loaded font;
    ASSERT_TRUE(font.load({data, data + gfnt_blob_size(written)}));
    gfnt_blob_destroy(written);

    std::istringstream strings(answers);
    std::string expected;
    for (size_t t = 0; t < 5; ++t) {
      ASSERT_TRUE(std::getline(strings, expected, ';'));
      GFNT_ShapedRun run{};
      ASSERT_EQ(gfnt_face_shape(font.face, kTexts[t], kLengths[t], nullptr, nullptr, &run, nullptr),
          GFNT_OK);
      std::string got;
      for (size_t i = 0; i < run.count; ++i) {
        got += (i ? "," : "") + std::to_string(run.glyphs[i].glyph);
      }
      gfnt_shaped_run_free(&run);
      EXPECT_EQ(got, expected) << "kind " << kind << " seed " << seed << " string " << t;
    }
    ++cases;
  }
  EXPECT_EQ(cases, 92u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
