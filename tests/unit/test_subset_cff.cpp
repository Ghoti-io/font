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
 * The subsetter and `CFF ` outlines: the kept glyphs keep their drawing and their
 * advance, subroutines are flattened away, an accented character brings its parts,
 * a CID-keyed font keeps only the Font DICTs in use. `make check-oracle-subset`
 * reads the same subsets through fontTools and HarfBuzz over every CFF font in the
 * oracle image. Then the variable fonts: CFF2's blend, the tables around it, and
 * `gvar` and `cvar` of a TrueType one.
 */

#include "test_helpers.h"
#include "failing_allocator.h"

#include <algorithm>
#include <set>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include <ghoti.io/font/blob.h>
#include <ghoti.io/font/charstring.h>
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
    open();
  }
  explicit Font(std::vector<uint8_t> b) : bytes(std::move(b)) {
    open();
  }
  void open() {
    ASSERT_EQ(gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_BORROWED,
                  nullptr, nullptr, &blob, nullptr), GFNT_OK);
    ASSERT_EQ(gfnt_face_load(blob, 0, nullptr, nullptr, &face, nullptr), GFNT_OK);
  }
  Font(const Font &) = delete;
  Font & operator=(const Font &) = delete;
  ~Font() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
  size_t glyphs() const {
    size_t n = 0;
    EXPECT_EQ(gfnt_face_num_glyphs(face, &n, nullptr), GFNT_OK);
    return n;
  }
};

struct Subset {
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;
  GFNT_SubsetMap map{};
  GFNT_Result result = GFNT_OK;
  GFNT_Error error;
  size_t size = 0;

  Subset(const GFNT_Face * source, std::vector<uint32_t> glyphs, bool retain = false,
      bool drop_hinting = false, std::vector<uint32_t> characters = {},
      bool whole = false) {
    GFNT_SubsetOptions o;
    gfnt_subset_options_init(&o);
    o.codepoints = characters.data();
    o.codepoint_count = characters.size();
    o.glyphs = glyphs.data();
    o.glyph_count = glyphs.size();
    o.retain_gids = retain;
    o.drop_hinting = drop_hinting;
    o.no_subroutines = whole;
    o.map = &map;
    result = gfnt_subset(source, &o, nullptr, nullptr, &blob, &error);
    if (result == GFNT_OK) {
      size = gfnt_blob_size(blob);
      EXPECT_EQ(gfnt_face_load(blob, 0, nullptr, nullptr, &face, nullptr), GFNT_OK);
    }
  }
  Subset(const Subset &) = delete;
  Subset & operator=(const Subset &) = delete;
  ~Subset() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
    gfnt_subset_map_free(&map, nullptr);
  }
  long new_of(uint32_t old) const {
    for (size_t i = 0; i < map.count; ++i) {
      if (map.old_of_new[i] == old) {
        return static_cast<long>(i);
      }
    }
    return -1;
  }
};

std::vector<uint32_t> all_glyphs(size_t n) {
  std::vector<uint32_t> g;
  for (uint32_t i = 0; i < n; ++i) {
    g.push_back(i);
  }
  return g;
}

/** Every point of a glyph's outline, flattened with its tag. */
std::vector<int64_t> outline_of(const GFNT_Face * face, uint32_t glyph) {
  std::vector<int64_t> out;
  GFNT_Outline * outline = nullptr;
  if (gfnt_face_glyph_outline(face, glyph, nullptr, nullptr, &outline, nullptr) != GFNT_OK) {
    out.push_back(-1);
    return out;
  }
  const size_t n = gfnt_outline_point_count(outline);
  for (size_t i = 0; i < n; ++i) {
    GFNT_Point p;
    GFNT_PointTag tag;
    EXPECT_EQ(gfnt_outline_point_at(outline, i, &p, &tag), GFNT_OK);
    out.push_back(p.x);
    out.push_back(p.y);
    out.push_back(static_cast<int64_t>(tag));
  }
  out.push_back(static_cast<int64_t>(gfnt_outline_contour_count(outline)));
  gfnt_outline_destroy(outline);
  return out;
}

GFNT_CharstringMetrics metrics_of(const GFNT_Face * face, uint32_t glyph) {
  GFNT_CharstringMetrics m{};
  EXPECT_EQ(gfnt_face_glyph_charstring_metrics(face, glyph, &m, nullptr), GFNT_OK);
  return m;
}

/** The program of a glyph's charstring, one operator a line. */
std::string program_of(const GFNT_Face * face, uint32_t glyph) {
  GFNT_CharstringType type;
  const uint8_t * bytes = nullptr;
  size_t length = 0;
  EXPECT_EQ(gfnt_face_glyph_charstring(face, glyph, &type, &bytes, &length, nullptr), GFNT_OK);
  const GFNT_CharstringMetrics m = metrics_of(face, glyph);
  FILE * f = std::tmpfile();
  EXPECT_NE(f, nullptr);
  EXPECT_EQ(gfnt_charstring_dump(type, bytes, length, &m, f), GFNT_OK);
  const long end = std::ftell(f);
  std::string text(static_cast<size_t>(end), '\0');
  std::rewind(f);
  EXPECT_EQ(std::fread(text.data(), 1, text.size(), f), text.size());
  std::fclose(f);
  return text;
}

bool has_table(const GFNT_Face * face, const char * tag) {
  return gfnt_face_has_table(face, GFNT_TAG(tag[0], tag[1], tag[2], tag[3]));
}

/** One subset glyph is the source glyph it stands for: the drawing, the widths. */
void expect_same_glyph(const GFNT_Face * source, uint32_t old, const GFNT_Face * sub,
    uint32_t now) {
  SCOPED_TRACE(old);
  EXPECT_EQ(outline_of(sub, now), outline_of(source, old));
  const GFNT_CharstringMetrics a = metrics_of(source, old);
  const GFNT_CharstringMetrics b = metrics_of(sub, now);
  EXPECT_EQ(b.width, a.width);
  EXPECT_EQ(b.width_stated, a.width_stated);
  EXPECT_EQ(b.seac, a.seac);
  int32_t adv_a = -1;
  int32_t adv_b = -1;
  EXPECT_EQ(gfnt_face_glyph_advance(source, old, nullptr, &adv_a, nullptr), GFNT_OK);
  EXPECT_EQ(gfnt_face_glyph_advance(sub, now, nullptr, &adv_b, nullptr), GFNT_OK);
  EXPECT_EQ(adv_b, adv_a);
  // And its name, or the same reason for having none.
  char * name_a = nullptr;
  char * name_b = nullptr;
  size_t len = 0;
  const GFNT_Result ra = gfnt_face_glyph_name(source, old, nullptr, &name_a, &len, nullptr);
  const GFNT_Result rb = gfnt_face_glyph_name(sub, now, nullptr, &name_b, &len, nullptr);
  EXPECT_EQ(rb, ra);
  if (ra == GFNT_OK && rb == GFNT_OK) {
    EXPECT_STREQ(name_b, name_a);
  }
  if (ra == GFNT_OK) {
    gfnt_glyph_name_free(nullptr, name_a);
  }
  if (rb == GFNT_OK) {
    gfnt_glyph_name_free(nullptr, name_b);
  }
}

const char * const kFonts[] = {"cff.otf", "cff-subrs.otf", "cff-cid.otf", "cff-hints.otf",
    "cff-seac.otf", "cff-arith.otf", "cff-curves.otf", "cff-cid3.otf", "cff-subset.otf"};

}  // namespace

TEST(SubsetCff, EveryGlyphKeepsItsDrawingAndItsWidth) {
  for (const char * name : kFonts) {
    for (bool retain : {false, true}) {
      SCOPED_TRACE(std::string(name) + (retain ? " retained" : " renumbered"));
      Font source(name);
      Subset sub(source.face, all_glyphs(source.glyphs()), retain);
      ASSERT_EQ(sub.result, GFNT_OK);
      EXPECT_TRUE(has_table(sub.face, "CFF "));
      EXPECT_FALSE(has_table(sub.face, "glyf"));
      EXPECT_FALSE(has_table(sub.face, "loca"));
      ASSERT_EQ(sub.map.count, source.glyphs());
      for (uint32_t old = 0; old < source.glyphs(); ++old) {
        const long now = sub.new_of(old);
        ASSERT_GE(now, 0);
        EXPECT_EQ(static_cast<uint32_t>(now), old) << "all kept: the numbering is the same";
        expect_same_glyph(source.face, old, sub.face, static_cast<uint32_t>(now));
      }
    }
  }
}

TEST(SubsetCff, ASubsetOfSomeGlyphsRenumbersAndIsSmaller) {
  for (const char * name : kFonts) {
    SCOPED_TRACE(name);
    Font source(name);
    const size_t n = source.glyphs();
    ASSERT_GE(n, 3u);
    Subset sub(source.face, {static_cast<uint32_t>(n - 1)});
    ASSERT_EQ(sub.result, GFNT_OK);
    EXPECT_LT(sub.size, source.bytes.size());
    ASSERT_GE(sub.map.count, 2u);
    EXPECT_EQ(sub.map.old_of_new[0], 0u);
    for (size_t now = 0; now < sub.map.count; ++now) {
      expect_same_glyph(source.face, sub.map.old_of_new[now], sub.face,
          static_cast<uint32_t>(now));
    }
    EXPECT_LT(sub.new_of(static_cast<uint32_t>(n - 1)), static_cast<long>(sub.map.count));
  }
}

TEST(SubsetCff, RetainedIdsLeaveTheOtherGlyphsEmpty) {
  Font source("cff-curves.otf");
  const size_t n = source.glyphs();
  ASSERT_GE(n, 4u);
  Subset sub(source.face, {static_cast<uint32_t>(n - 1)}, true);
  ASSERT_EQ(sub.result, GFNT_OK);
  ASSERT_EQ(sub.map.count, n);
  for (uint32_t g = 0; g < n; ++g) {
    if (g == 0 || g == n - 1) {
      expect_same_glyph(source.face, g, sub.face, g);
    }
    else {
      EXPECT_EQ(sub.map.old_of_new[g], 0xFFFFFFFFu) << g;
      EXPECT_EQ(outline_of(sub.face, g).back(), 0) << "no contours: " << g;
    }
  }
}

TEST(SubsetCff, ADroppedGlyphAheadOfAKeptOneRenumbersItsName) {
  Font source("cff-subset.otf");
  Subset sub(source.face, {6});
  ASSERT_EQ(sub.result, GFNT_OK);
  const long now = sub.new_of(6);
  ASSERT_GE(now, 1);
  char * name = nullptr;
  size_t len = 0;
  ASSERT_EQ(gfnt_face_glyph_name(sub.face, static_cast<uint32_t>(now), nullptr, &name, &len,
                nullptr), GFNT_OK);
  EXPECT_STREQ(name, "gamma.sub");
  gfnt_glyph_name_free(nullptr, name);
}

TEST(SubsetCff, ADroppedFontDictShiftsTheOnesAfterIt) {
  Font source("cff-cid3.otf");
  Subset sub(source.face, {3});
  ASSERT_EQ(sub.result, GFNT_OK);
  ASSERT_EQ(sub.map.count, 2u);
  const GFNT_CharstringMetrics a = metrics_of(source.face, 3);
  const GFNT_CharstringMetrics b = metrics_of(sub.face, 1);
  EXPECT_FALSE(a.width_stated);
  EXPECT_EQ(b.width, a.width) << "the default width of the third Font DICT, now the second";
  EXPECT_EQ(a.width, 350 * 65536);
}

TEST(SubsetCff, ARetainedGapIsAnEmptyCharstring) {
  Font source("cff-subset.otf");
  Subset sub(source.face, {6}, true);
  ASSERT_EQ(sub.result, GFNT_OK);
  GFNT_CharstringType type;
  const uint8_t * bytes = nullptr;
  size_t length = 0;
  ASSERT_EQ(gfnt_face_glyph_charstring(sub.face, 3, &type, &bytes, &length, nullptr), GFNT_OK);
  ASSERT_EQ(length, 1u);
  EXPECT_EQ(bytes[0], 14) << "endchar";
}

TEST(SubsetCff, SubroutinesAreFlattenedAwayWhenAskedForWhole) {
  Font source("cff-subrs.otf");
  bool source_calls = false;
  for (uint32_t g = 0; g < source.glyphs(); ++g) {
    const std::string p = program_of(source.face, g);
    source_calls = source_calls || p.find("callsubr") != std::string::npos
        || p.find("callgsubr") != std::string::npos;
  }
  ASSERT_TRUE(source_calls) << "the fixture calls subroutines, or this proves nothing";
  Subset sub(source.face, all_glyphs(source.glyphs()), false, false, {}, true);
  ASSERT_EQ(sub.result, GFNT_OK);
  for (uint32_t g = 0; g < sub.map.count; ++g) {
    const std::string p = program_of(sub.face, g);
    EXPECT_EQ(p.find("callsubr"), std::string::npos) << g << "\n" << p;
    EXPECT_EQ(p.find("callgsubr"), std::string::npos) << g << "\n" << p;
    EXPECT_EQ(p.find("return"), std::string::npos) << g << "\n" << p;
  }
}

namespace {

std::vector<uint8_t> table_of(const GFNT_Face * face, const char * tag);

/** How many glyphs of @p face call a global subroutine. */
size_t callers(const GFNT_Face * face, uint32_t glyphs) {
  size_t n = 0;
  for (uint32_t g = 0; g < glyphs; ++g) {
    n += program_of(face, g).find("callgsubr") != std::string::npos ? 1 : 0;
  }
  return n;
}

}  // namespace

TEST(SubsetCff, RepeatedSequencesBecomeSubroutinesAndTheOutlinesAreUnchanged) {
  Font source("cff-repeats.otf");
  Subset packed(source.face, all_glyphs(source.glyphs()));
  Subset whole(source.face, all_glyphs(source.glyphs()), false, false, {}, true);
  ASSERT_EQ(packed.result, GFNT_OK);
  ASSERT_EQ(whole.result, GFNT_OK);
  ASSERT_EQ(packed.map.count, whole.map.count);
  EXPECT_LT(table_of(packed.face, "CFF ").size(), table_of(whole.face, "CFF ").size());
  EXPECT_GE(callers(packed.face, static_cast<uint32_t>(packed.map.count)), 15u)
      << "the glyphs that share fragments call them";
  EXPECT_EQ(callers(whole.face, static_cast<uint32_t>(whole.map.count)), 0u);
  for (uint32_t g = 0; g < packed.map.count; ++g) {
    EXPECT_EQ(outline_of(packed.face, g), outline_of(whole.face, g)) << g;
    EXPECT_EQ(outline_of(packed.face, g), outline_of(source.face, g)) << g;
    const GFNT_CharstringMetrics a = metrics_of(packed.face, g);
    const GFNT_CharstringMetrics b = metrics_of(whole.face, g);
    EXPECT_EQ(a.width, b.width) << g;
    EXPECT_EQ(a.width_stated, b.width_stated) << g;
  }
}

TEST(SubsetCff, SubroutinesKeepHintMasksOutOfThem) {
  Font source("cff-repeats.otf");
  Subset packed(source.face, all_glyphs(source.glyphs()));
  ASSERT_EQ(packed.result, GFNT_OK);
  for (uint32_t g = 0; g < packed.map.count; ++g) {
    const std::string p = program_of(packed.face, g);
    if (p.find("hintmask") != std::string::npos) {
      EXPECT_EQ(outline_of(packed.face, g), outline_of(source.face, g)) << g << "\n" << p;
    }
  }
}

TEST(SubsetCff, SubroutinesAreMadeWithoutHintsToo) {
  Font source("cff-repeats.otf");
  Subset packed(source.face, all_glyphs(source.glyphs()), false, true);
  Subset whole(source.face, all_glyphs(source.glyphs()), false, true, {}, true);
  ASSERT_EQ(packed.result, GFNT_OK);
  ASSERT_EQ(whole.result, GFNT_OK);
  EXPECT_LT(table_of(packed.face, "CFF ").size(), table_of(whole.face, "CFF ").size());
  for (uint32_t g = 0; g < packed.map.count; ++g) {
    EXPECT_EQ(outline_of(packed.face, g), outline_of(whole.face, g)) << g;
  }
}

TEST(SubsetCff, ASubsetWithNothingRepeatedHasNoSubroutines) {
  Font source("cff-repeats.otf");
  // The one glyph that shares nothing, with the notdef.
  const uint32_t alone = source.glyphs() - 1;
  Subset packed(source.face, {alone});
  ASSERT_EQ(packed.result, GFNT_OK);
  EXPECT_EQ(callers(packed.face, static_cast<uint32_t>(packed.map.count)), 0u);
}

TEST(SubsetCff, EverySubroutinisedFixtureDrawsWhatTheWholeOneDraws) {
  for (const char * name : {"cff.otf", "cff-curves.otf", "cff-hints.otf", "cff-subrs.otf",
           "cff-seac.otf", "cff-cid.otf", "cff-cid3.otf", "cff-arith.otf", "cff-subset.otf",
           "cff-repeats.otf", "variable-cff2.otf", "variable-cff2-hvar.otf", "cff2-fds.otf"}) {
    SCOPED_TRACE(name);
    Font source(name);
    Subset packed(source.face, all_glyphs(source.glyphs()));
    Subset whole(source.face, all_glyphs(source.glyphs()), false, false, {}, true);
    ASSERT_EQ(packed.result, GFNT_OK);
    ASSERT_EQ(whole.result, GFNT_OK);
    EXPECT_LE(table_of(packed.face, "CFF ").size() + table_of(packed.face, "CFF2").size(),
        table_of(whole.face, "CFF ").size() + table_of(whole.face, "CFF2").size());
    for (uint32_t g = 0; g < packed.map.count; ++g) {
      EXPECT_EQ(outline_of(packed.face, g), outline_of(whole.face, g)) << g;
    }
  }
}

TEST(SubsetCff, AnAccentedCharacterBringsItsParts) {
  Font source("cff-seac.otf");
  uint32_t accented = 0xFFFFFFFFu;
  for (uint32_t g = 0; g < source.glyphs(); ++g) {
    if (metrics_of(source.face, g).seac) {
      accented = g;
    }
  }
  ASSERT_NE(accented, 0xFFFFFFFFu);
  Subset sub(source.face, {accented});
  ASSERT_EQ(sub.result, GFNT_OK);
  EXPECT_EQ(sub.map.count, 4u) << ".notdef, the accented glyph, its base and its accent";
  const long now = sub.new_of(accented);
  ASSERT_GE(now, 1);
  expect_same_glyph(source.face, accented, sub.face, static_cast<uint32_t>(now));
  EXPECT_TRUE(metrics_of(sub.face, static_cast<uint32_t>(now)).seac);
  // Whatever the glyph draws, its parts were kept to draw it with.
  EXPECT_FALSE(outline_of(sub.face, static_cast<uint32_t>(now)).empty());
  EXPECT_GT(outline_of(sub.face, static_cast<uint32_t>(now)).size(), 1u);
}

TEST(SubsetCff, ACidFontKeepsTheFontDictsInUse) {
  Font source("cff-cid.otf");
  const size_t n = source.glyphs();
  ASSERT_GE(n, 3u);
  size_t smallest = static_cast<size_t>(-1);
  for (uint32_t g = 1; g < n; ++g) {
    Subset one(source.face, {g});
    ASSERT_EQ(one.result, GFNT_OK) << g;
    ASSERT_GE(one.new_of(g), 1);
    expect_same_glyph(source.face, g, one.face, static_cast<uint32_t>(one.new_of(g)));
    smallest = std::min(smallest, one.size);
  }
  Subset all(source.face, all_glyphs(n));
  ASSERT_EQ(all.result, GFNT_OK);
  EXPECT_LT(smallest, all.size) << "a font dict that nothing kept uses is gone";
}

TEST(SubsetCff, DroppingHintingKeepsTheDrawingAndTheWidthAndRemovesTheHints) {
  for (const char * name : {"cff-hints.otf", "cff-subset.otf"}) {
    SCOPED_TRACE(name);
    Font source(name);
    bool source_hinted = false;
    for (uint32_t g = 0; g < source.glyphs(); ++g) {
      const std::string p = program_of(source.face, g);
      source_hinted = source_hinted || p.find("hstem") != std::string::npos
          || p.find("vstem") != std::string::npos || p.find("hintmask") != std::string::npos
          || p.find("cntrmask") != std::string::npos;
    }
    ASSERT_TRUE(source_hinted);
    Subset sub(source.face, all_glyphs(source.glyphs()), false, true);
    ASSERT_EQ(sub.result, GFNT_OK);
    EXPECT_LT(sub.size, source.bytes.size());
    for (uint32_t g = 0; g < sub.map.count; ++g) {
      expect_same_glyph(source.face, g, sub.face, g);
      const std::string p = program_of(sub.face, g);
      for (const char * hint : {"hstem", "vstem", "hintmask", "cntrmask"}) {
        EXPECT_EQ(p.find(hint), std::string::npos) << g << " " << hint << "\n" << p;
      }
    }
  }
}

/** Whether a glyph's program still has a hint operator in it. */
bool hinted(const GFNT_Face * face, uint32_t glyph) {
  const std::string p = program_of(face, glyph);
  for (const char * hint : {"hstem", "vstem", "hintmask", "cntrmask"}) {
    if (p.find(hint) != std::string::npos) {
      return true;
    }
  }
  return false;
}

// A spare operand on a moveto is only a spare after a hint operator, and is the width without
// one. A charstring that has one keeps its hints, and so does one that computes its stems.
TEST(SubsetCff, DroppingHintingDoesNotTurnASpareOperandIntoTheWidth) {
  Font source("cff-stray-hints.otf");
  // Glyph, the first point it draws from (x, y), its advance, and whether its hints can go.
  const struct {
    uint32_t glyph;
    int x, y, width;
    bool dropped;
  } expected[] = {
      {2, 70, 100, 600, false},    // hintmask 70 100 30 rmoveto
      {3, 70, 100, 600, false},    // 100 50 hstem 70 100 30 rmoveto
      {4, 70, 100, 450, false},    // 450 100 50 hstem 70 100 30 rmoveto
      {5, 70, 0, 600, false},      // hintmask 70 100 hmoveto
      {6, 0, 70, 600, false},      // cntrmask 70 100 vmoveto
      {7, 70, 80, 600, false},     // two spares
      {8, 100, 30, 600, true},     // the spare is after the drawing has begun
      {9, 100, 30, 600, false},    // a computed stem and a two-byte mask
      {10, 100, 30, 600, false},   // the same with a stated width
      {11, 100, 30, 600, true},    // a full stack above the width
      {12, 0, 0, 600, false},      // a line, then hintmask 70 40 30 rmoveto
  };
  for (bool whole : {false, true}) {
    Subset sub(source.face, all_glyphs(source.glyphs()), false, true, {}, whole);
    ASSERT_EQ(sub.result, GFNT_OK) << sub.error.message;
    for (const auto & e : expected) {
      SCOPED_TRACE("glyph " + std::to_string(e.glyph) + (whole ? " whole" : " packed"));
      expect_same_glyph(source.face, e.glyph, sub.face, e.glyph);
      const std::vector<int64_t> drawn = outline_of(sub.face, e.glyph);
      ASSERT_GT(drawn.size(), 3u);
      EXPECT_EQ(drawn[0], e.x * 64);
      EXPECT_EQ(drawn[1], e.y * 64);
      EXPECT_EQ(metrics_of(sub.face, e.glyph).width, e.width * 65536);
      EXPECT_EQ(hinted(sub.face, e.glyph), !e.dropped) << program_of(sub.face, e.glyph);
    }
  }
}

TEST(SubsetCff2, DroppingHintingRemovesTheStemsABlendMade) {
  Font source("variable-cff2.otf");
  bool any = false;
  for (uint32_t g = 0; g < source.glyphs(); ++g) {
    any = any || hinted(source.face, g);
  }
  ASSERT_TRUE(any);
  Subset sub(source.face, all_glyphs(source.glyphs()), false, true);
  ASSERT_EQ(sub.result, GFNT_OK) << sub.error.message;
  for (uint32_t g = 0; g < sub.map.count; ++g) {
    EXPECT_FALSE(hinted(sub.face, g)) << g << "\n" << program_of(sub.face, g);
  }
}

TEST(SubsetCff, ArithmeticOnCoordinatesSurvivesFlattening) {
  // cff-arith computes the coordinates it draws with, so its operands cannot be held back.
  Font ok("cff-arith.otf");
  Subset sub(ok.face, all_glyphs(ok.glyphs()));
  EXPECT_EQ(sub.result, GFNT_OK);
  for (uint32_t g = 0; g < sub.map.count; ++g) {
    expect_same_glyph(ok.face, g, sub.face, g);
  }
}

TEST(SubsetCff, TypeOneCharstringsInACffAreRefusedByName) {
  Font source("cff-type1.otf");
  Subset sub(source.face, {1});
  EXPECT_EQ(sub.result, GFNT_ERR_UNSUPPORTED);
}

// The subsetter rewrites every charstring it keeps. Over a font with one byte of its CFF or
// CFF2 table changed it may refuse, by name; when it accepts, a glyph the damaged font could
// draw is drawn the same from the subset, at the same advance, with its hinting and without.
TEST(SubsetCff, ADamagedTableIsRefusedOrDrawsWhatItDrew) {
  // Zero, a subroutine call, an escape, a hint mask, a number cut short and the largest byte.
  const uint8_t values[] = {0x00, 0x0A, 0x0C, 0x13, 0x1C, 0xFF};
  size_t accepted = 0, refused = 0, failures = 0;
  for (const char * name : {"cff.otf", "cff-arith.otf", "cff-hints.otf", "cff-seac.otf",
           "cff-subrs.otf", "cff-cid.otf", "cff2-fds.otf", "variable-cff2.otf",
           "cff-stray-hints.otf"}) {
    std::ifstream file(gfnttest::data(std::string("fonts/") + name), std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)),
        std::istreambuf_iterator<char>());
    ASSERT_GT(bytes.size(), 12u) << name;
    size_t offset = 0, length = 0;
    for (size_t i = 0; i < static_cast<size_t>(bytes[4] << 8 | bytes[5]); ++i) {
      const uint8_t * record = bytes.data() + 12 + 16 * i;
      if (!std::memcmp(record, "CFF ", 4) || !std::memcmp(record, "CFF2", 4)) {
        offset = static_cast<size_t>(record[8]) << 24 | record[9] << 16 | record[10] << 8
            | record[11];
        length = static_cast<size_t>(record[12]) << 24 | record[13] << 16 | record[14] << 8
            | record[15];
      }
    }
    ASSERT_GT(length, 0u) << name;
    // A long table is sampled: every subset of a damaged font is a whole subsetting run.
    const size_t stride = length > 160 ? (length / 160) | 1u : 1;
    for (size_t at = offset; at < offset + length; at += stride) {
      const uint8_t was = bytes[at];
      for (const uint8_t value : values) {
        if (value == was) {
          continue;
        }
        bytes[at] = value;
        GFNT_Blob * blob = nullptr;
        GFNT_Face * face = nullptr;
        size_t glyphs = 0;
        if (gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_COPY, nullptr, nullptr,
                &blob, nullptr) == GFNT_OK
            && gfnt_face_load(blob, 0, nullptr, nullptr, &face, nullptr) == GFNT_OK
            && gfnt_face_num_glyphs(face, &glyphs, nullptr) == GFNT_OK && glyphs < 512u) {
          for (const bool unhinted : {false, true}) {
            Subset sub(face, all_glyphs(glyphs), false, unhinted, {}, (at & 1u) != 0);
            if (sub.result != GFNT_OK) {
              EXPECT_NE(sub.result, GFNT_ERR_INTERNAL) << name << " " << at - offset;
              ++refused;
            }
            else if (sub.face) {
              ++accepted;
              for (size_t i = 0; i < sub.map.count && failures < 5u; ++i) {
                const std::vector<int64_t> before = outline_of(face, sub.map.old_of_new[i]);
                if (!before.empty() && before[0] == -1) {
                  continue;
                }
                const std::vector<int64_t> after = outline_of(sub.face, static_cast<uint32_t>(i));
                if (after != before
                    || metrics_of(sub.face, static_cast<uint32_t>(i)).width
                        != metrics_of(face, sub.map.old_of_new[i]).width) {
                  ADD_FAILURE() << name << " byte " << at - offset << " set to " << int(value)
                                << (unhinted ? " unhinted" : "") << " glyph "
                                << sub.map.old_of_new[i];
                  ++failures;
                }
              }
            }
          }
        }
        gfnt_face_free(face);
        gfnt_blob_destroy(blob);
        bytes[at] = was;
        if (failures >= 5u) {
          return;
        }
      }
    }
  }
  EXPECT_GT(accepted, 1000u);
  EXPECT_GT(refused, 1000u);
}

TEST(SubsetCff, EveryAllocationFailureIsSurvived) {
  for (const char * name : {"cff-subrs.otf", "cff-cid.otf", "cff-seac.otf", "cff-repeats.otf"}) {
    SCOPED_TRACE(name);
    Font source(name);
    std::vector<uint32_t> glyphs = all_glyphs(source.glyphs());
    GFNT_SubsetOptions o;
    gfnt_subset_options_init(&o);
    o.glyphs = glyphs.data();
    o.glyph_count = glyphs.size();
    size_t requests = 0;
    {
      gfnttest::FailingAllocator counting(static_cast<size_t>(-1));
      GFNT_Blob * out = nullptr;
      ASSERT_EQ(gfnt_subset(source.face, &o, nullptr, counting.get(), &out, nullptr), GFNT_OK);
      requests = counting.requests();
      gfnt_blob_destroy(out);
      EXPECT_EQ(counting.live(), 0u);
    }
    ASSERT_GT(requests, 10u);
    for (size_t fail = 0; fail < requests; ++fail) {
      gfnttest::FailingAllocator failing(fail);
      GFNT_Blob * out = nullptr;
      const GFNT_Result r = gfnt_subset(source.face, &o, nullptr, failing.get(), &out, nullptr);
      if (r != GFNT_OK) {
        EXPECT_EQ(r, GFNT_ERR_OOM) << "request " << fail;
        EXPECT_EQ(out, nullptr);
      }
      gfnt_blob_destroy(out);
      EXPECT_EQ(failing.live(), 0u) << "request " << fail << " leaked";
    }
  }
}

// --- CFF2 and the variation tables ------------------------------------------

namespace {

struct Place {
  GFNT_F16Dot16 wght;
  GFNT_F16Dot16 wdth;
};

constexpr GFNT_F16Dot16 fx(int v) { return v * 65536; }

const Place kPlaces[] = {{fx(100), fx(75)}, {fx(900), fx(125)}, {fx(700), fx(100)},
    {fx(400), fx(125)}, {fx(900), fx(75)}, {fx(250), fx(90)}, {fx(400), fx(100)}};

/** The outline and advance of a glyph at a place, flattened into numbers. */
std::vector<int64_t> at_place(const GFNT_Face * face, uint32_t glyph, const Place & p) {
  const GFNT_F16Dot16 user[2] = {p.wght, p.wdth};
  GFNT_F2Dot14 norm[2] = {0, 0};
  EXPECT_EQ(gfnt_face_normalize(face, user, 2, norm, 2, nullptr), GFNT_OK);
  GFNT_Variation v{};
  v.coords = norm;
  v.count = 2;
  std::vector<int64_t> out;
  GFNT_Outline * outline = nullptr;
  EXPECT_EQ(gfnt_face_glyph_outline(face, glyph, &v, nullptr, &outline, nullptr), GFNT_OK);
  if (outline) {
    const size_t n = gfnt_outline_point_count(outline);
    for (size_t i = 0; i < n; ++i) {
      GFNT_Point pt;
      GFNT_PointTag tag;
      EXPECT_EQ(gfnt_outline_point_at(outline, i, &pt, &tag), GFNT_OK);
      out.push_back(pt.x);
      out.push_back(pt.y);
    }
    gfnt_outline_destroy(outline);
  }
  int32_t advance = -1;
  EXPECT_EQ(gfnt_face_glyph_advance(face, glyph, &v, &advance, nullptr), GFNT_OK);
  out.push_back(advance);
  return out;
}

std::vector<uint8_t> table_of(const GFNT_Face * face, const char * tag) {
  const uint8_t * data = nullptr;
  size_t length = 0;
  if (gfnt_face_table_data(face, GFNT_TAG(tag[0], tag[1], tag[2], tag[3]), &data, &length)
      != GFNT_OK) {
    return {};
  }
  return std::vector<uint8_t>(data, data + length);
}

const char * const kVariable[] = {"variable-cff2.otf", "variable-cff2-hvar.otf",
    "variable-cff2-implicit.otf"};

}  // namespace

TEST(SubsetCff2, EveryKeptGlyphDrawsAndAdvancesAsItDidAtEveryPlace) {
  for (const char * name : kVariable) {
    for (bool retain : {false, true}) {
     for (bool unhinted : {false, true}) {
      for (std::vector<uint32_t> keep : {std::vector<uint32_t>{}, std::vector<uint32_t>{4, 5},
               std::vector<uint32_t>{7}, std::vector<uint32_t>{3, 6, 7},
               std::vector<uint32_t>{8}, std::vector<uint32_t>{9}}) {
        SCOPED_TRACE(std::string(name) + (retain ? " retained " : " renumbered ")
            + (unhinted ? "unhinted " : "") + std::to_string(keep.size()) + " glyphs");
        Font source(name);
        if (keep.empty()) {
          keep = all_glyphs(source.glyphs());
        }
        if (keep[0] >= source.glyphs()) {
          continue;     // the fixture without the eight-stem glyph
        }
        Subset sub(source.face, keep, retain, unhinted);
        ASSERT_EQ(sub.result, GFNT_OK) << sub.error.message;
        EXPECT_TRUE(has_table(sub.face, "CFF2"));
        EXPECT_FALSE(has_table(sub.face, "CFF "));
        EXPECT_FALSE(has_table(sub.face, "glyf"));
        EXPECT_EQ(table_of(sub.face, "fvar"), table_of(source.face, "fvar"));
        EXPECT_EQ(has_table(sub.face, "HVAR"), has_table(source.face, "HVAR"));
        EXPECT_EQ(has_table(sub.face, "VVAR"), has_table(source.face, "VVAR"));
        EXPECT_EQ(table_of(sub.face, "MVAR"), table_of(source.face, "MVAR"));
        ASSERT_GE(sub.map.count, keep.size() > 0 ? 2u : 1u);
        for (size_t now = 0; now < sub.map.count; ++now) {
          const uint32_t old = sub.map.old_of_new[now];
          if (old == 0xFFFFFFFFu) {
            continue;
          }
          for (const Place & p : kPlaces) {
            EXPECT_EQ(at_place(sub.face, static_cast<uint32_t>(now), p),
                at_place(source.face, old, p))
                << "glyph " << old << " at " << p.wght / 65536 << "," << p.wdth / 65536;
          }
        }
      }
     }
    }
  }
}

TEST(SubsetCff2, TheMetricsStoreIsPrunedToTheRowsTheKeptGlyphsReach) {
  Font source("variable-cff2-hvar.otf");
  Subset sub(source.face, {4, 7});
  ASSERT_EQ(sub.result, GFNT_OK);
  for (const char * tag : {"HVAR", "VVAR"}) {
    SCOPED_TRACE(tag);
    const auto a = table_of(source.face, tag);
    const auto b = table_of(sub.face, tag);
    ASSERT_GT(a.size(), 24u);
    ASSERT_GT(b.size(), 24u);
    EXPECT_LT(b.size(), a.size()) << "rows no kept glyph uses are gone";
    // The rows that are left count as many as the map entries can reach.
    auto u16 = [](const std::vector<uint8_t> & t, size_t at) {
      return static_cast<size_t>((t[at] << 8) | t[at + 1]);
    };
    auto u32 = [](const std::vector<uint8_t> & t, size_t at) {
      return static_cast<size_t>((t[at] << 24) | (t[at + 1] << 16) | (t[at + 2] << 8) | t[at + 3]);
    };
    auto rows = [&](const std::vector<uint8_t> & t) {
      const size_t s = u32(t, 4);
      size_t total = 0;
      for (size_t d = 0; d < u16(t, s + 6); ++d) {
        total += u16(t, s + u32(t, s + 8 + 4 * d));
      }
      return total;
    };
    // Three glyphs (notdef and the two), each in at most as many maps as the table has.
    EXPECT_LE(rows(b), 3u * (std::string(tag) == "HVAR" ? 3u : 4u));
    EXPECT_LT(rows(b), rows(a));
  }
  // What the rows say is unchanged: the glyphs measure the same at every place.
  for (uint32_t old : {4u, 7u}) {
    for (const Place & p : kPlaces) {
      EXPECT_EQ(at_place(sub.face, static_cast<uint32_t>(sub.new_of(old)), p),
          at_place(source.face, old, p)) << "glyph " << old;
    }
  }
}

TEST(SubsetCff2, ARenumberedSubsetStatesTheAdvanceMapTheFontLeftToTheGlyphId) {
  Font source("variable-cff2-implicit.otf");
  Subset sub(source.face, {6, 2});
  ASSERT_EQ(sub.result, GFNT_OK);
  const auto hvar = table_of(sub.face, "HVAR");
  ASSERT_GT(hvar.size(), 20u);
  const uint32_t advance_map = (hvar[8] << 24) | (hvar[9] << 16) | (hvar[10] << 8) | hvar[11];
  EXPECT_NE(advance_map, 0u) << "the glyph id no longer names the row";
  // The rows are the source's: the advance of the glyph that was 6 differs from the one
  // that was 2 at the heavy end, as it did.
  EXPECT_NE(at_place(sub.face, static_cast<uint32_t>(sub.new_of(6)), kPlaces[1]).back(),
      at_place(sub.face, static_cast<uint32_t>(sub.new_of(2)), kPlaces[1]).back());
}

TEST(SubsetCff2, VariablePositioningKeepsItsDeviceTablesAndTheStoreTheyIndex) {
  Font source("variable-cff2-hvar.otf");
  Subset sub(source.face, all_glyphs(source.glyphs()));
  ASSERT_EQ(sub.result, GFNT_OK);
  const auto gdef = table_of(sub.face, "GDEF");
  ASSERT_GE(gdef.size(), 18u);
  EXPECT_EQ(gdef[3], 3) << "GDEF 1.3: it carries an item variation store";
  const uint32_t store = (gdef[14] << 24) | (gdef[15] << 16) | (gdef[16] << 8) | gdef[17];
  EXPECT_GE(store, 18u) << "past a header that has room for the store's offset";
  const auto src_gdef = table_of(source.face, "GDEF");
  const uint32_t src_store = (src_gdef[14] << 24) | (src_gdef[15] << 16) | (src_gdef[16] << 8)
      | src_gdef[17];
  ASSERT_LT(src_store, src_gdef.size());
  ASSERT_LT(store, gdef.size());
  const size_t span = src_gdef.size() - src_store;
  ASSERT_GE(gdef.size() - store, span);
  EXPECT_TRUE(std::equal(src_gdef.begin() + src_store, src_gdef.end(), gdef.begin() + store));
  const auto gpos = table_of(sub.face, "GPOS");
  ASSERT_FALSE(gpos.empty());
  // Both adjustments still carry their variation index (start, end, format 0x8000): the
  // pair's counts its offset from its PairSet, the single's from its subtable.
  const std::vector<uint8_t> pair_index = {0, 0, 0, 0, 0x80, 0x00};
  const std::vector<uint8_t> single_index = {0, 0, 0, 1, 0x80, 0x00};
  EXPECT_NE(std::search(gpos.begin(), gpos.end(), pair_index.begin(), pair_index.end()),
      gpos.end());
  EXPECT_NE(std::search(gpos.begin(), gpos.end(), single_index.begin(), single_index.end()),
      gpos.end());
}

TEST(SubsetCff2, TheGdefStoreKeepsOnlyTheRowsTheKeptGlyphsDeviceTablesName) {
  Font source("variable-cff2-hvar.otf");
  auto rows = [](const std::vector<uint8_t> & t) {
    auto u16 = [&](size_t at) { return static_cast<size_t>((t[at] << 8) | t[at + 1]); };
    auto u32 = [&](size_t at) {
      return static_cast<size_t>((u16(at) << 16) | u16(at + 2));
    };
    if (t.size() < 18 || u16(2) < 3 || u32(14) == 0) {
      return static_cast<size_t>(0);
    }
    const size_t s = u32(14);
    size_t total = 0;
    for (size_t d = 0; d < u16(s + 6); ++d) {
      total += u16(s + u32(s + 8 + 4 * d));
    }
    return total;
  };
  const size_t all = rows(table_of(source.face, "GDEF"));
  ASSERT_GT(all, 1u);
  bool pruned = false;
  for (uint32_t g = 1; g < source.glyphs(); ++g) {
    Subset sub(source.face, {g});
    ASSERT_EQ(sub.result, GFNT_OK);
    const size_t now = rows(table_of(sub.face, "GDEF"));
    EXPECT_LE(now, all) << "glyph " << g;
    pruned = pruned || now < all;
  }
  EXPECT_TRUE(pruned) << "a glyph whose device tables name fewer rows leaves the others out";
}

TEST(SubsetCff2, EveryAllocationFailureIsSurvived) {
  Font source("variable-cff2-hvar.otf");
  std::vector<uint32_t> glyphs = {4, 5, 7};
  GFNT_SubsetOptions o;
  gfnt_subset_options_init(&o);
  o.glyphs = glyphs.data();
  o.glyph_count = glyphs.size();
  size_t requests = 0;
  {
    gfnttest::FailingAllocator counting(static_cast<size_t>(-1));
    GFNT_Blob * out = nullptr;
    ASSERT_EQ(gfnt_subset(source.face, &o, nullptr, counting.get(), &out, nullptr), GFNT_OK);
    requests = counting.requests();
    gfnt_blob_destroy(out);
    EXPECT_EQ(counting.live(), 0u);
  }
  ASSERT_GT(requests, 10u);
  for (size_t fail = 0; fail < requests; ++fail) {
    gfnttest::FailingAllocator failing(fail);
    GFNT_Blob * out = nullptr;
    const GFNT_Result r = gfnt_subset(source.face, &o, nullptr, failing.get(), &out, nullptr);
    if (r != GFNT_OK) {
      EXPECT_EQ(r, GFNT_ERR_OOM) << "request " << fail;
      EXPECT_EQ(out, nullptr);
    }
    gfnt_blob_destroy(out);
    EXPECT_EQ(failing.live(), 0u) << "request " << fail << " leaked";
  }
}

// --- gvar and cvar ----------------------------------------------------------

namespace {

const char * const kGvarFonts[] = {"variable-gvar.ttf", "variable-hvar.ttf",
    "variable-cvar.ttf", "variable-avar2.ttf", "variable-stat.ttf",
    "variable-featurevars.ttf"};

uint32_t be16at(const std::vector<uint8_t> & t, size_t at) {
  return (static_cast<uint32_t>(t[at]) << 8) | t[at + 1];
}

}  // namespace

TEST(SubsetGvar, EveryKeptGlyphDrawsAndAdvancesAsItDidAtEveryPlace) {
  for (const char * name : kGvarFonts) {
    for (bool retain : {false, true}) {
      for (bool unhinted : {false, true}) {
        for (std::vector<uint32_t> keep : {std::vector<uint32_t>{}, std::vector<uint32_t>{4},
                 std::vector<uint32_t>{6}, std::vector<uint32_t>{7},
                 std::vector<uint32_t>{3, 5}}) {
          SCOPED_TRACE(std::string(name) + (retain ? " retained " : " renumbered ")
              + (unhinted ? "unhinted " : "") + std::to_string(keep.size()) + " glyphs");
          Font source(name);
          if (keep.empty()) {
            keep = all_glyphs(source.glyphs());
          }
          Subset sub(source.face, keep, retain, unhinted);
          ASSERT_EQ(sub.result, GFNT_OK) << sub.error.message;
          EXPECT_TRUE(has_table(sub.face, "gvar"));
          EXPECT_TRUE(has_table(sub.face, "glyf"));
          EXPECT_EQ(table_of(sub.face, "fvar"), table_of(source.face, "fvar"));
          EXPECT_EQ(table_of(sub.face, "avar"), table_of(source.face, "avar"));
          EXPECT_EQ(table_of(sub.face, "MVAR"), table_of(source.face, "MVAR"));
          EXPECT_EQ(has_table(sub.face, "HVAR"), has_table(source.face, "HVAR"));
          for (size_t now = 0; now < sub.map.count; ++now) {
            const uint32_t old = sub.map.old_of_new[now];
            if (old == 0xFFFFFFFFu) {
              continue;
            }
            for (const Place & p : kPlaces) {
              EXPECT_EQ(at_place(sub.face, static_cast<uint32_t>(now), p),
                  at_place(source.face, old, p))
                  << "glyph " << old << " at " << p.wght / 65536 << "," << p.wdth / 65536;
            }
          }
        }
      }
    }
  }
}

TEST(SubsetGvar, TheGlyphsAreMovedForRealAtTheseVariationPlaces) {
  // The control for the test above: a font whose glyphs did not vary would pass it.
  Font source("variable-gvar.ttf");
  bool varied = false;
  for (uint32_t g = 0; g < source.glyphs(); ++g) {
    varied = varied || at_place(source.face, g, kPlaces[0]) != at_place(source.face, g, kPlaces[1]);
  }
  EXPECT_TRUE(varied);
}

TEST(SubsetGvar, TheTableHasOneEntryForEachKeptGlyphAndNoDataForADroppedOne) {
  Font source("variable-gvar.ttf");
  const std::vector<uint8_t> full = table_of(source.face, "gvar");
  Subset one(source.face, {4});
  ASSERT_EQ(one.result, GFNT_OK);
  const std::vector<uint8_t> small = table_of(one.face, "gvar");
  ASSERT_GT(small.size(), 20u);
  EXPECT_EQ(be16at(small, 12), one.map.count);
  EXPECT_LT(small.size(), full.size());
  // The shared tuples are kept whole.
  EXPECT_EQ(be16at(small, 6), be16at(full, 6));

  Subset retained(source.face, {4}, true);
  ASSERT_EQ(retained.result, GFNT_OK);
  const std::vector<uint8_t> kept = table_of(retained.face, "gvar");
  // Ids are kept up to the highest glyph kept, and the ones between are empty.
  EXPECT_EQ(be16at(kept, 12), 5u);
  EXPECT_LT(kept.size(), full.size());
}

TEST(SubsetGvar, CvarGoesWithTheControlValuesItVaries) {
  Font source("variable-cvar.ttf");
  ASSERT_TRUE(has_table(source.face, "cvar"));
  ASSERT_TRUE(has_table(source.face, "cvt "));
  Subset hinted(source.face, {1, 2});
  ASSERT_EQ(hinted.result, GFNT_OK);
  EXPECT_EQ(table_of(hinted.face, "cvar"), table_of(source.face, "cvar"));
  EXPECT_EQ(table_of(hinted.face, "cvt "), table_of(source.face, "cvt "));
  Subset unhinted(source.face, {1, 2}, false, true);
  ASSERT_EQ(unhinted.result, GFNT_OK);
  EXPECT_FALSE(has_table(unhinted.face, "cvar"));
  EXPECT_FALSE(has_table(unhinted.face, "cvt "));
}

TEST(SubsetGvar, ACompositeBringsItsPartsAndTheirVariations) {
  Font source("variable-gvar.ttf");
  // acc2 is a composite of the composite acc, which is made of dot.
  Subset sub(source.face, {7});
  ASSERT_EQ(sub.result, GFNT_OK);
  EXPECT_GE(sub.map.count, 3u);
  for (size_t now = 0; now < sub.map.count; ++now) {
    for (const Place & p : kPlaces) {
      EXPECT_EQ(at_place(sub.face, static_cast<uint32_t>(now), p),
          at_place(source.face, sub.map.old_of_new[now], p));
    }
  }
}

TEST(SubsetGvar, EveryAllocationFailureIsSurvived) {
  Font source("variable-hvar.ttf");
  std::vector<uint32_t> glyphs = {4, 6};
  GFNT_SubsetOptions o;
  gfnt_subset_options_init(&o);
  o.glyphs = glyphs.data();
  o.glyph_count = glyphs.size();
  size_t requests = 0;
  {
    gfnttest::FailingAllocator counting(static_cast<size_t>(-1));
    GFNT_Blob * out = nullptr;
    ASSERT_EQ(gfnt_subset(source.face, &o, nullptr, counting.get(), &out, nullptr), GFNT_OK);
    requests = counting.requests();
    gfnt_blob_destroy(out);
    EXPECT_EQ(counting.live(), 0u);
  }
  ASSERT_GT(requests, 10u);
  for (size_t fail = 0; fail < requests; ++fail) {
    gfnttest::FailingAllocator failing(fail);
    GFNT_Blob * out = nullptr;
    const GFNT_Result r = gfnt_subset(source.face, &o, nullptr, failing.get(), &out, nullptr);
    if (r != GFNT_OK) {
      EXPECT_EQ(r, GFNT_ERR_OOM) << "request " << fail;
      EXPECT_EQ(out, nullptr);
    }
    gfnt_blob_destroy(out);
    EXPECT_EQ(failing.live(), 0u) << "request " << fail << " leaked";
  }
}

// --- FDSelect format 4 ------------------------------------------------------

namespace {

/** A DICT read into (operator, operands); an operator 12 x is 1200 + x. */
std::vector<std::pair<int, std::vector<long>>> read_dict(const uint8_t * p, size_t n) {
  std::vector<std::pair<int, std::vector<long>>> out;
  std::vector<long> args;
  size_t i = 0;
  while (i < n) {
    const int b = p[i];
    if (b <= 21) {
      int op = b;
      ++i;
      if (b == 12) {
        op = 1200 + p[i++];
      }
      out.push_back({op, args});
      args.clear();
    }
    else if (b == 28) {
      args.push_back(static_cast<int16_t>((p[i + 1] << 8) | p[i + 2]));
      i += 3;
    }
    else if (b == 29) {
      args.push_back(static_cast<int32_t>((static_cast<uint32_t>(p[i + 1]) << 24)
          | (p[i + 2] << 16) | (p[i + 3] << 8) | p[i + 4]));
      i += 5;
    }
    else if (b == 30) {
      ++i;
      while (i < n && (p[i] & 0x0F) != 0x0F && (p[i] >> 4) != 0x0F) {
        ++i;
      }
      ++i;
      args.push_back(0);
    }
    else if (b >= 32 && b <= 246) {
      args.push_back(b - 139);
      ++i;
    }
    else if (b >= 247 && b <= 250) {
      args.push_back((b - 247) * 256 + p[i + 1] + 108);
      i += 2;
    }
    else if (b >= 251 && b <= 254) {
      args.push_back(-(b - 251) * 256 - p[i + 1] - 108);
      i += 2;
    }
    else {
      ++i;
    }
  }
  return out;
}

long operand_of(const std::vector<std::pair<int, std::vector<long>>> & d, int op, size_t at = 0) {
  for (const auto & e : d) {
    if (e.first == op && at < e.second.size()) {
      return e.second[at];
    }
  }
  return -1;
}

struct FdView {
  int select_format = -1;
  bool sentinel_ok = true;                  ///< the range list ends with the glyph count
  std::vector<int> font_dicts_of_glyph;     ///< the Font DICT each glyph names
  std::vector<long> std_hw;                 ///< per Font DICT, its Private's StdHW
};

FdView fd_view(const std::vector<uint8_t> & t) {
  FdView v;
  const uint32_t top_len = (t[3] << 8) | t[4];
  const auto top = read_dict(t.data() + t[2], top_len);
  const long charstrings = operand_of(top, 17);
  const long fd_array = operand_of(top, 1236);
  const long fd_select = operand_of(top, 1237);
  auto count32 = [&](long at) {
    return (static_cast<uint32_t>(t[at]) << 24) | (t[at + 1] << 16) | (t[at + 2] << 8) | t[at + 3];
  };
  const uint32_t glyphs = count32(charstrings);
  // The Font DICT index.
  const uint32_t n = count32(fd_array);
  const int off_size = t[fd_array + 4];
  auto off = [&](uint32_t k) {
    uint32_t o = 0;
    for (int j = 0; j < off_size; ++j) {
      o = (o << 8) | t[fd_array + 5 + k * off_size + j];
    }
    return o;
  };
  const long data = fd_array + 5 + (n + 1) * off_size - 1;
  for (uint32_t k = 0; k < n; ++k) {
    const auto fd = read_dict(t.data() + data + off(k), off(k + 1) - off(k));
    const long size = operand_of(fd, 18, 0);
    const long where = operand_of(fd, 18, 1);
    const auto priv = read_dict(t.data() + where, size);
    v.std_hw.push_back(operand_of(priv, 10));     // StdHW
  }
  // FDSelect.
  v.select_format = fd_select > 0 ? t[fd_select] : -1;
  v.font_dicts_of_glyph.assign(glyphs, 0);
  if (v.select_format == 0) {
    for (uint32_t g = 0; g < glyphs; ++g) {
      v.font_dicts_of_glyph[g] = t[fd_select + 1 + g];
    }
  }
  else if (v.select_format == 3 || v.select_format == 4) {
    const bool wide = v.select_format == 4;
    size_t at = fd_select + 1;
    const uint32_t ranges = wide ? count32(at) : ((t[at] << 8) | t[at + 1]);
    at += wide ? 4 : 2;
    const size_t step = wide ? 6 : 3;
    for (uint32_t r = 0; r < ranges; ++r) {
      const size_t e = at + r * step;
      const uint32_t first = wide ? count32(e) : ((t[e] << 8) | t[e + 1]);
      const int fd = wide ? ((t[e + 4] << 8) | t[e + 5]) : t[e + 2];
      const size_t n2 = at + (r + 1) * step;
      const uint32_t next = wide ? count32(n2) : ((t[n2] << 8) | t[n2 + 1]);
      for (uint32_t g = first; g < next && g < glyphs; ++g) {
        v.font_dicts_of_glyph[g] = fd;
      }
    }
    const size_t end = at + static_cast<size_t>(ranges) * step;
    v.sentinel_ok = (wide ? count32(end) : ((t[end] << 8) | t[end + 1])) == glyphs;
  }
  return v;
}

}  // namespace

TEST(SubsetCff2, MoreThan256FontDictsNeedFdSelectFormat4AndKeepEachGlyphsPrivate) {
  Font source("cff2-fds.otf");
  ASSERT_EQ(source.glyphs(), 300u);
  const FdView whole = fd_view(table_of(source.face, "CFF2"));
  ASSERT_EQ(whole.select_format, 4);
  ASSERT_EQ(whole.std_hw.size(), 300u);

  for (bool retain : {false, true}) {
    // Every glyph, then enough to need format 4 after pruning, then too few to.
    std::vector<std::vector<uint32_t>> sets = {all_glyphs(300), all_glyphs(280), all_glyphs(257),
        all_glyphs(256), {7, 259, 299}, {0, 255, 256, 257}};
    for (const auto & keep : sets) {
      SCOPED_TRACE(std::string(retain ? "retained " : "renumbered ") + std::to_string(keep.size()));
      Subset sub(source.face, keep, retain);
      ASSERT_EQ(sub.result, GFNT_OK) << sub.error.message;
      const FdView v = fd_view(table_of(sub.face, "CFF2"));
      // Format 4 only where a Font DICT past 255 is still named; the smaller forms otherwise.
      size_t kept_fds = v.std_hw.size();
      EXPECT_TRUE(v.sentinel_ok);
      EXPECT_EQ(v.select_format == 4, kept_fds > 256) << "format " << v.select_format;
      for (size_t now = 0; now < sub.map.count; ++now) {
        const uint32_t old = sub.map.old_of_new[now];
        if (old == 0xFFFFFFFFu) {
          continue;
        }
        ASSERT_LT(static_cast<size_t>(v.font_dicts_of_glyph[now]), v.std_hw.size());
        ASSERT_EQ(whole.std_hw[old], 20 + static_cast<long>(old));    // the control: a real value
        EXPECT_EQ(v.std_hw[v.font_dicts_of_glyph[now]], whole.std_hw[old])
            << "glyph " << old << " now " << now;
      }
    }
  }
}

TEST(SubsetCff2, ASubsetOfFontDictsPastTheByteRangeRenumbersThemIntoIt) {
  Font source("cff2-fds.otf");
  Subset sub(source.face, {299, 270});
  ASSERT_EQ(sub.result, GFNT_OK);
  const FdView v = fd_view(table_of(sub.face, "CFF2"));
  EXPECT_EQ(v.std_hw.size(), 3u);      // .notdef's Font DICT, and the two named
  EXPECT_NE(v.select_format, 4);
  EXPECT_EQ(v.std_hw[v.font_dicts_of_glyph[sub.new_of(299)]], 20 + 299);
  EXPECT_EQ(v.std_hw[v.font_dicts_of_glyph[sub.new_of(270)]], 20 + 270);
}

// --- FeatureVariations conditions -------------------------------------------

#include <ghoti.io/font/shape.h>

namespace {

/** "AB" shaped at a place, as (source glyph, advance) pairs. */
std::vector<std::pair<uint32_t, int>> shaped_at(const GFNT_Face * face, const GFNT_SubsetMap * map,
    GFNT_F16Dot16 wght, GFNT_F16Dot16 wdth) {
  const GFNT_F16Dot16 user[2] = {wght, wdth};
  GFNT_F2Dot14 norm[2] = {0, 0};
  EXPECT_EQ(gfnt_face_normalize(face, user, 2, norm, 2, nullptr), GFNT_OK);
  GFNT_Variation v{norm, 2, GFNT_DELTA_ROUND_HALF_UP};
  GFNT_ShapeOptions options{};
  options.variation = &v;
  const uint32_t text[2] = {0x41, 0x42};
  GFNT_ShapedRun run{};
  std::vector<std::pair<uint32_t, int>> out;
  EXPECT_EQ(gfnt_face_shape(face, text, 2, &options, nullptr, &run, nullptr), GFNT_OK);
  for (size_t i = 0; i < run.count; ++i) {
    const uint32_t g = run.glyphs[i].glyph;
    out.push_back({map ? map->old_of_new[g] : g, run.glyphs[i].x_advance});
  }
  gfnt_shaped_run_free(&run);
  return out;
}

}  // namespace

TEST(SubsetFeatureVariations, AndOrAndNotConditionsHoldAtTheSamePlacesAfterTheRewrite) {
  for (const char * name : {"variable-featurevars.ttf", "variable-featurevars-nested.ttf"}) {
    Font source(name);
    for (bool retain : {false, true}) {
      Subset sub(source.face, {}, retain, false, {0x41, 0x42});
      ASSERT_EQ(sub.result, GFNT_OK) << name << ": " << sub.error.message;
      std::set<std::vector<std::pair<uint32_t, int>>> distinct;
      for (int wght : {100, 250, 400, 560, 575, 700, 900}) {
        for (int wdth : {75, 90, 100, 112, 125}) {
          SCOPED_TRACE(std::string(name) + (retain ? " retained " : " renumbered ")
              + std::to_string(wght) + "," + std::to_string(wdth));
          const auto want = shaped_at(source.face, nullptr, fx(wght), fx(wdth));
          EXPECT_EQ(shaped_at(sub.face, &sub.map, fx(wght), fx(wdth)), want);
          distinct.insert(want);
        }
      }
      // The control: the conditions do something here, or equal answers prove nothing.
      EXPECT_GE(distinct.size(), 3u) << name;
    }
  }
}

TEST(SubsetFeatureVariations, ATreeThatPointsAtItselfIsRefusedNotFollowedForever) {
  Font source("variable-featurevars-nested.ttf");
  // Find the first format 3 condition (an AND) and make its first offset point to itself:
  // the offset 3 bytes in is relative to the condition, so zero is the condition itself.
  std::vector<uint8_t> bytes = source.bytes;
  bool patched = false;
  for (size_t i = 0; i + 8 < bytes.size() && !patched; ++i) {
    // format 3, two conditions, then Offset24 values 0x000008 / 0x00000C seen in the fixture.
    if (bytes[i] == 0 && bytes[i + 1] == 3 && bytes[i + 2] == 2 && bytes[i + 3] == 0
        && bytes[i + 4] == 0 && bytes[i + 5] > 0) {
      bytes[i + 3] = bytes[i + 4] = bytes[i + 5] = 0;
      patched = true;
    }
  }
  ASSERT_TRUE(patched);
  Font mutated(std::move(bytes));
  Subset sub(mutated.face, {}, false, false, {0x41, 0x42});
  EXPECT_NE(sub.result, GFNT_OK);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
