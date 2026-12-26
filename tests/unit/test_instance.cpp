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
 * Static instances (::gfnt_write_instance()): what is written draws what the
 * variable font draws at the location, advances as it does, carries no variation
 * table, can be subset, and every allocation failure comes back clean.
 * `make check-oracle-instance` compares the same writer with fontTools' instancer.
 */

#include "test_helpers.h"
#include "failing_allocator.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include <ghoti.io/font/blob.h>
#include <ghoti.io/font/charstring.h>
#include <ghoti.io/font/cvt.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/glyph.h>
#include <ghoti.io/font/metrics.h>
#include <ghoti.io/font/outline.h>
#include <ghoti.io/font/variation.h>
#include <ghoti.io/font/write.h>

#include <gtest/gtest.h>

namespace {

struct Font {
  std::vector<uint8_t> bytes;
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;

  explicit Font(const std::string & name) {
    std::ifstream in(gfnttest::data("fonts/" + name), std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    EXPECT_EQ(gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_BORROWED,
                  nullptr, nullptr, &blob, nullptr), GFNT_OK) << name;
    EXPECT_EQ(gfnt_face_load(blob, 0, nullptr, nullptr, &face, nullptr), GFNT_OK) << name;
  }
  Font(const Font &) = delete;
  Font & operator=(const Font &) = delete;
  ~Font() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
};

/** A written instance, loaded. */
struct Made {
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;
  GFNT_Result result;
  GFNT_Error error;

  Made(const GFNT_Face * source, const GFNT_Variation * variation) {
    gfnt_error_clear(&error);
    result = gfnt_write_instance(source, variation, nullptr, nullptr, &blob, &error);
    if (result == GFNT_OK) {
      EXPECT_EQ(gfnt_face_load(blob, 0, nullptr, nullptr, &face, &error), GFNT_OK)
          << error.message;
    }
  }
  ~Made() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
};

std::vector<GFNT_Point> points(const GFNT_Face * face, uint32_t glyph,
    const GFNT_Variation * variation, std::vector<uint8_t> * tags = nullptr) {
  GFNT_Outline * o = nullptr;
  std::vector<GFNT_Point> out;
  GFNT_Error error;
  EXPECT_EQ(gfnt_face_glyph_outline(face, glyph, variation, nullptr, &o, &error), GFNT_OK)
      << error.message;
  for (size_t i = 0; o && i < gfnt_outline_point_count(o); ++i) {
    GFNT_Point p;
    GFNT_PointTag tag;
    EXPECT_EQ(gfnt_outline_point_at(o, i, &p, &tag), GFNT_OK);
    out.push_back(p);
    if (tags) {
      tags->push_back(static_cast<uint8_t>(tag));
    }
  }
  gfnt_outline_destroy(o);
  return out;
}

const char * const kVarying[] = {"fvar", "gvar", "avar", "cvar", "HVAR", "VVAR", "MVAR",
    "STAT", "CFF2"};

/**
 * Every glyph of @p name at a few locations, against the variable font's own
 * outline and advance there.
 *
 * @param tolerance How far a coordinate may be, in 26.6. `glyf` states integers,
 *   and a composite adds the rounding of its offset to that of its points.
 */
void check(const std::string & name, int tolerance) {
  SCOPED_TRACE(name);
  Font source(name);
  size_t axes = 0;
  size_t glyphs = 0;
  ASSERT_EQ(gfnt_face_axis_count(source.face, &axes, nullptr), GFNT_OK);
  ASSERT_EQ(gfnt_face_num_glyphs(source.face, &glyphs, nullptr), GFNT_OK);
  ASSERT_GT(axes, 0u);
  for (const int at : {0, 16384, -16384, 5000}) {
    SCOPED_TRACE(at);
    std::vector<GFNT_F2Dot14> coords(axes, static_cast<GFNT_F2Dot14>(at));
    GFNT_Variation v = {};
    v.coords = coords.data();
    v.count = axes;
    Made made(source.face, &v);
    ASSERT_EQ(made.result, GFNT_OK) << made.error.message;
    for (const char * tag : kVarying) {
      EXPECT_FALSE(gfnt_face_has_table(made.face, GFNT_TAG(tag[0], tag[1], tag[2], tag[3])))
          << tag;
    }
    size_t count = 0;
    ASSERT_EQ(gfnt_face_num_glyphs(made.face, &count, nullptr), GFNT_OK);
    ASSERT_EQ(count, glyphs);
    for (uint32_t g = 0; g < glyphs; ++g) {
      SCOPED_TRACE(g);
      int32_t expected = 0;
      int32_t got = 0;
      ASSERT_EQ(gfnt_face_glyph_advance(source.face, g, &v, &expected, nullptr), GFNT_OK);
      ASSERT_EQ(gfnt_face_glyph_advance(made.face, g, nullptr, &got, nullptr), GFNT_OK);
      EXPECT_EQ(got, expected < 0 ? 0 : expected);
      const auto want = points(source.face, g, &v);
      const auto have = points(made.face, g, nullptr);
      ASSERT_EQ(have.size(), want.size());
      for (size_t i = 0; i < want.size(); ++i) {
        EXPECT_LE(std::abs(have[i].x - want[i].x), tolerance) << i;
        EXPECT_LE(std::abs(have[i].y - want[i].y), tolerance) << i;
      }
    }
  }
}

TEST(Instance, TrueTypeOutlinesAndAdvancesAreTheLocations) {
  // Half a unit of rounding in each point and in each component offset, which a
  // scaled and a nested component multiply; fontTools' instancer rounds the same.
  for (const char * name : {"variable-gvar.ttf", "variable-hvar.ttf", "variable-cvar.ttf",
           "variable-avar2.ttf", "variable-placement.ttf", "variable-placement-hvar.ttf"}) {
    check(name, 128);
  }
}

TEST(Instance, Cff2BecomesCffAndKeepsTheFractions) {
  for (const char * name : {"variable-cff2.otf", "variable-cff2-hvar.otf",
           "variable-cff2-implicit.otf"}) {
    check(name, 0);
    Font source(name);
    Made made(source.face, nullptr);
    ASSERT_EQ(made.result, GFNT_OK) << made.error.message;
    EXPECT_TRUE(gfnt_face_has_table(made.face, GFNT_TAG('C', 'F', 'F', ' ')));
    bool keyed = false;
    ASSERT_EQ(gfnt_face_is_cid_keyed(made.face, &keyed, nullptr), GFNT_OK);
    EXPECT_TRUE(keyed);
    size_t glyphs = 0;
    ASSERT_EQ(gfnt_face_num_glyphs(made.face, &glyphs, nullptr), GFNT_OK);
    for (uint32_t g = 1; g < glyphs; ++g) {
      uint32_t found = 0;
      ASSERT_EQ(gfnt_face_glyph_for_cid(made.face, g, &found, nullptr), GFNT_OK);
      EXPECT_EQ(found, g);
    }
  }
}

/** Stems, masks and blue values of the instance, against the variable font's there. */
size_t check_hints(const std::string & path) {
  SCOPED_TRACE(path);
  Font source(path);
  size_t axes = 0;
  size_t glyphs = 0;
  size_t stems = 0;
  EXPECT_EQ(gfnt_face_axis_count(source.face, &axes, nullptr), GFNT_OK);
  EXPECT_EQ(gfnt_face_num_glyphs(source.face, &glyphs, nullptr), GFNT_OK);
  std::vector<GFNT_F2Dot14> coords(axes, 5000);
  GFNT_Variation v = {};
  v.coords = coords.data();
  v.count = axes;
  Made made(source.face, &v);
  EXPECT_EQ(made.result, GFNT_OK) << made.error.message;
  for (uint32_t g = 0; made.result == GFNT_OK && g < glyphs; ++g) {
    SCOPED_TRACE(g);
    GFNT_CharstringHints want, have;
    GFNT_CharstringHintParams want_params, have_params;
    EXPECT_EQ(gfnt_face_glyph_hints(source.face, g, &v, &want, &want_params, nullptr), GFNT_OK);
    EXPECT_EQ(gfnt_face_glyph_hints(made.face, g, nullptr, &have, &have_params, nullptr),
        GFNT_OK);
    EXPECT_EQ(have.stem_count, want.stem_count);
    for (size_t i = 0; i < want.stem_count && i < have.stem_count; ++i) {
      EXPECT_EQ(have.stems[i].edge, want.stems[i].edge) << i;
      EXPECT_EQ(have.stems[i].width, want.stems[i].width) << i;
      EXPECT_EQ(have.stems[i].vertical, want.stems[i].vertical) << i;
    }
    EXPECT_EQ(have.mask_count, want.mask_count);
    for (size_t i = 0; i < want.mask_count && i < have.mask_count; ++i) {
      EXPECT_EQ(have.masks[i].first_point, want.masks[i].first_point) << i;
    }
    EXPECT_EQ(have_params.blue_value_count, want_params.blue_value_count);
    for (size_t i = 0; i < want_params.blue_value_count; ++i) {
      // A blended real is restated to nine digits.
      EXPECT_NEAR(have_params.blue_values[i], want_params.blue_values[i], 1) << i;
    }
    EXPECT_NEAR(have_params.std_hw, want_params.std_hw, 1);
    EXPECT_NEAR(have_params.std_vw, want_params.std_vw, 1);
    stems += want.stem_count;
  }
  return stems;
}

TEST(Instance, StemHintsAndBlueValuesAreTheLocations) {
  size_t stems = 0;
  for (const char * name : {"variable-cff2.otf", "variable-cff2-hvar.otf",
           "variable-cff2-implicit.otf"}) {
    stems += check_hints(name);
  }
  printf("stems %zu\n", stems);
}

TEST(Instance, ControlValuesMoveWithTheLocation) {
  Font source("variable-cvar.ttf");
  const GFNT_F2Dot14 coords[1] = {16384};
  GFNT_Variation v = {};
  v.coords = coords;
  v.count = 1;
  Made made(source.face, &v);
  ASSERT_EQ(made.result, GFNT_OK) << made.error.message;
  size_t n = 0;
  ASSERT_EQ(gfnt_face_cvt_count(source.face, &n, nullptr), GFNT_OK);
  ASSERT_GT(n, 0u);
  std::vector<int32_t> want(n), have(n), at_default(n);
  ASSERT_EQ(gfnt_face_cvt_values(source.face, &v, want.data(), n, nullptr), GFNT_OK);
  ASSERT_EQ(gfnt_face_cvt_values(source.face, nullptr, at_default.data(), n, nullptr), GFNT_OK);
  ASSERT_EQ(gfnt_face_cvt_values(made.face, nullptr, have.data(), n, nullptr), GFNT_OK);
  EXPECT_NE(want, at_default);
  EXPECT_EQ(have, want);
}

TEST(Instance, ASubsetOfAnInstanceKeepsIdsAndOutlines) {
  for (const char * name : {"variable-gvar.ttf", "variable-cff2.otf"}) {
    SCOPED_TRACE(name);
    Font source(name);
    const GFNT_F2Dot14 coords[1] = {8192};
    GFNT_Variation v = {};
    v.coords = coords;
    v.count = 1;
    Made made(source.face, &v);
    ASSERT_EQ(made.result, GFNT_OK) << made.error.message;
    const uint32_t wanted[] = {2};
    GFNT_SubsetOptions o;
    gfnt_subset_options_init(&o);
    o.glyphs = wanted;
    o.glyph_count = 1;
    o.retain_gids = true;
    GFNT_Blob * out = nullptr;
    GFNT_Face * cut = nullptr;
    GFNT_Error error;
    ASSERT_EQ(gfnt_subset(made.face, &o, nullptr, nullptr, &out, &error), GFNT_OK)
        << error.message;
    ASSERT_EQ(gfnt_face_load(out, 0, nullptr, nullptr, &cut, nullptr), GFNT_OK);
    const auto want = points(made.face, 2, nullptr);
    const auto have = points(cut, 2, nullptr);
    ASSERT_FALSE(want.empty());
    ASSERT_EQ(have.size(), want.size());
    for (size_t i = 0; i < want.size(); ++i) {
      EXPECT_EQ(have[i].x, want[i].x);
      EXPECT_EQ(have[i].y, want[i].y);
    }
    gfnt_face_free(cut);
    gfnt_blob_destroy(out);
  }
}

// An embedded PDF font is addressed by glyph id and may carry no cmap.
TEST(Subset, AFontWithoutACmapIsSubsetByGlyphId) {
  Font source("variable-gvar.ttf");
  std::vector<GFNT_WriteTable> tables;
  const std::vector<uint8_t> & b = source.bytes;
  auto be32 = [&b](size_t at) {
    return (static_cast<uint32_t>(b[at]) << 24) | (static_cast<uint32_t>(b[at + 1]) << 16)
        | (static_cast<uint32_t>(b[at + 2]) << 8) | b[at + 3];
  };
  for (size_t i = 0; i < ((static_cast<size_t>(b[4]) << 8) | b[5]); ++i) {
    const size_t record = 12 + 16 * i;
    for (const char * keep : {"head", "hhea", "maxp", "hmtx", "loca", "glyf"}) {
      if (!std::memcmp(b.data() + record, keep, 4)) {
        tables.push_back({be32(record), b.data() + be32(record + 8), be32(record + 12)});
      }
    }
  }
  ASSERT_EQ(tables.size(), 6u);
  GFNT_Blob * bare = nullptr;
  GFNT_Face * face = nullptr;
  ASSERT_EQ(gfnt_write_sfnt(0x00010000u, tables.data(), tables.size(), nullptr, nullptr,
                &bare, nullptr), GFNT_OK);
  ASSERT_EQ(gfnt_face_load(bare, 0, nullptr, nullptr, &face, nullptr), GFNT_OK);
  GFNT_SubsetOptions o;
  gfnt_subset_options_init(&o);
  const uint32_t wanted[] = {2};
  o.glyphs = wanted;
  o.glyph_count = 1;
  o.retain_gids = true;
  GFNT_Blob * out = nullptr;
  GFNT_Face * cut = nullptr;
  GFNT_Error error;
  ASSERT_EQ(gfnt_subset(face, &o, nullptr, nullptr, &out, &error), GFNT_OK) << error.message;
  ASSERT_EQ(gfnt_face_load(out, 0, nullptr, nullptr, &cut, nullptr), GFNT_OK);
  EXPECT_FALSE(gfnt_face_has_table(cut, GFNT_TAG('c', 'm', 'a', 'p')));
  EXPECT_EQ(points(cut, 2, nullptr).size(), points(source.face, 2, nullptr).size());
  gfnt_face_free(cut);
  gfnt_blob_destroy(out);
  const uint32_t letter[] = {0x41};
  o.codepoints = letter;
  o.codepoint_count = 1;
  out = nullptr;
  EXPECT_EQ(gfnt_subset(face, &o, nullptr, nullptr, &out, nullptr), GFNT_ERR_UNSUPPORTED);
  gfnt_face_free(face);
  gfnt_blob_destroy(bare);
}

TEST(Instance, WhatIsRefused) {
  Font fixed("cff2-fds.otf");
  Font colored("color-v1-var.ttf");
  Font variable("variable-gvar.ttf");
  Made no_axes(fixed.face, nullptr);
  EXPECT_EQ(no_axes.result, GFNT_ERR_UNSUPPORTED);
  Made varying_paint(colored.face, nullptr);
  EXPECT_EQ(varying_paint.result, GFNT_ERR_UNSUPPORTED);
  const GFNT_F2Dot14 coords[3] = {0, 0, 0};
  GFNT_Variation v = {};
  v.coords = coords;
  v.count = 3;
  Made too_many(variable.face, &v);
  EXPECT_EQ(too_many.result, GFNT_ERR_INVALID);
  GFNT_Blob * out = nullptr;
  EXPECT_EQ(gfnt_write_instance(nullptr, nullptr, nullptr, nullptr, &out, nullptr),
      GFNT_ERR_INVALID);
  EXPECT_EQ(gfnt_write_instance(variable.face, nullptr, nullptr, nullptr, nullptr, nullptr),
      GFNT_ERR_INVALID);
}

TEST(Instance, EveryAllocationFailureIsClean) {
  for (const char * name : {"variable-gvar.ttf", "variable-cff2.otf"}) {
    SCOPED_TRACE(name);
    size_t requests = 0;
    const GFNT_F2Dot14 coords[1] = {8192};
    GFNT_Variation v = {};
    v.coords = coords;
    v.count = 1;
    {
      Font source(name);
      gfnttest::FailingAllocator counting(static_cast<size_t>(-1));
      GFNT_Blob * out = nullptr;
      ASSERT_EQ(gfnt_write_instance(source.face, &v, nullptr, counting.get(), &out, nullptr),
          GFNT_OK);
      requests = counting.requests();
      gfnt_blob_destroy(out);
      EXPECT_EQ(counting.live(), 0u);
    }
    ASSERT_GT(requests, 10u);
    for (size_t fail = 0; fail < requests; ++fail) {
      // A fresh face each time: what the face memoises it owns, not the writer.
      Font source(name);
      gfnttest::FailingAllocator failing(fail);
      GFNT_Blob * out = nullptr;
      const GFNT_Result r = gfnt_write_instance(source.face, &v, nullptr, failing.get(), &out,
          nullptr);
      if (r != GFNT_OK) {
        EXPECT_EQ(r, GFNT_ERR_OOM) << "request " << fail;
        EXPECT_EQ(out, nullptr);
      }
      gfnt_blob_destroy(out);
      EXPECT_EQ(failing.live(), 0u) << "request " << fail << " leaked";
    }
  }
}

}  // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
