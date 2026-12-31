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
 * Fonts made for one weakness each: a committed fixture with one table replaced
 * or one field changed.
 *
 * Two kinds. A small font whose tables share their parts, so that a reader that
 * follows every reference does millions of times the work its size suggests:
 * those are answered with ::GFNT_ERR_LIMIT or finish at once, and a reader
 * without the bound does not finish this file at all. And a font whose numbers
 * are legal and unusual, which has one right answer.
 */

#include "test_helpers.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include <ghoti.io/font/bitmap.h>
#include <ghoti.io/font/blob.h>
#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/color.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/featurevar.h>
#include <ghoti.io/font/glyph.h>
#include <ghoti.io/font/metrics.h>
#include <ghoti.io/font/outline.h>
#include <ghoti.io/font/shape.h>
#include <ghoti.io/font/variation.h>

namespace {

using Bytes = std::vector<uint8_t>;
using Tables = std::map<std::string, Bytes>;

Bytes read_fixture(const std::string & name) {
  std::ifstream in(gfnttest::data("fonts/" + name), std::ios::binary);
  Bytes out((std::istreambuf_iterator<char>(in)),
      std::istreambuf_iterator<char>());
  EXPECT_FALSE(out.empty()) << name;
  return out;
}

Bytes operator+(Bytes a, const Bytes & b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

Bytes operator*(const Bytes & a, size_t n) {
  Bytes out;
  while (n--) {
    out.insert(out.end(), a.begin(), a.end());
  }
  return out;
}

Bytes u8(std::initializer_list<int> values) {
  Bytes out;
  for (int v : values) {
    out.push_back(static_cast<uint8_t>(v));
  }
  return out;
}

Bytes u16(std::initializer_list<int64_t> values) {
  Bytes out;
  for (int64_t v : values) {
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
  }
  return out;
}

Bytes u32(std::initializer_list<int64_t> values) {
  Bytes out;
  for (int64_t v : values) {
    out = out + u16({v >> 16, v});
  }
  return out;
}

uint32_t be(const Bytes & b, size_t at, size_t n) {
  uint32_t v = 0;
  for (size_t i = 0; i < n; ++i) {
    v = v << 8 | b.at(at + i);
  }
  return v;
}

void put(Bytes & b, size_t at, const Bytes & v) {
  ASSERT_LE(at + v.size(), b.size());
  std::copy(v.begin(), v.end(), b.begin() + static_cast<ptrdiff_t>(at));
}

Bytes text(const std::string & s) {
  return Bytes(s.begin(), s.end());
}

Tables tables_of(const std::string & fixture) {
  Bytes b = read_fixture(fixture);
  Tables out;
  for (size_t i = 0; i < be(b, 4, 2); ++i) {
    const size_t e = 12 + 16 * i;
    const auto at = b.begin() + be(b, e + 8, 4);
    out[std::string(b.begin() + static_cast<ptrdiff_t>(e),
        b.begin() + static_cast<ptrdiff_t>(e) + 4)]
        = Bytes(at, at + be(b, e + 12, 4));
  }
  return out;
}

Bytes sfnt(const Tables & tables) {
  Bytes out = u32({0x00010000}) + u16({(int64_t)tables.size(), 0, 0, 0});
  Bytes body;
  const size_t start = 12 + 16 * tables.size();
  for (const auto & [tag, data] : tables) {
    out = out + text(tag)
        + u32({0, (int64_t)(start + body.size()), (int64_t)data.size()});
    body = body + data;
    body.resize((body.size() + 3) & ~size_t{3});
  }
  return out + body;
}

/** The glyph latin-boxes.ttf gives `a`. */
constexpr int A = 44;

Tables boxes() {
  Tables t = tables_of("latin-boxes.ttf");
  t.erase("GSUB");
  t.erase("GPOS");
  t.erase("kern");
  return t;
}

Bytes coverage(int glyph) {
  return u16({1, 1, glyph});
}

/** `GSUB` or `GPOS` of one script, one feature and one lookup. */
Bytes layout(const std::string & feature, const Bytes & lookup,
    const Bytes & variations = {}) {
  const int head = variations.empty() ? 10 : 14;
  const Bytes script = u16({1}) + text("DFLT") + u16({8, 4, 0, 0, 0xFFFF, 1, 0});
  const Bytes features = u16({1}) + text(feature) + u16({8, 0, 1, 0});
  const Bytes lookups = u16({1, 4}) + lookup;
  const int f = head + (int)script.size();
  const int l = f + (int)features.size();
  Bytes out = u16({1, variations.empty() ? 0 : 1, head, f, l});
  if (!variations.empty()) {
    out = out + u32({l + (int)lookups.size()});
  }
  return out + script + features + lookups + variations;
}

Bytes boxes_with(const std::string & tag, const Bytes & table) {
  Tables t = boxes();
  t[tag] = table;
  return sfnt(t);
}

struct Font {
  Bytes bytes;
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;
  GFNT_Error error{};
  GFNT_Result result;

  explicit Font(Bytes data, const GFNT_Limits * limits = nullptr)
      : bytes(std::move(data)) {
    result = gfnt_blob_create_memory(bytes.data(), bytes.size(),
        GFNT_BLOB_BORROWED, nullptr, nullptr, &blob, &error);
    if (result == GFNT_OK) {
      result = gfnt_face_load(blob, 0, limits, nullptr, &face, &error);
    }
  }
  Font(const Font &) = delete;
  Font & operator=(const Font &) = delete;
  ~Font() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }

  GFNT_Result shape(const std::vector<uint32_t> & codepoints,
      std::vector<uint32_t> * glyphs = nullptr) {
    GFNT_ShapedRun run{};
    GFNT_Result r = gfnt_face_shape(face, codepoints.data(), codepoints.size(),
        nullptr, nullptr, &run, &error);
    if (r == GFNT_OK) {
      for (size_t i = 0; glyphs && i < run.count; ++i) {
        glyphs->push_back(run.glyphs[i].glyph);
      }
      gfnt_shaped_run_free(&run);
    }
    return r;
  }

  GFNT_Result outline(uint32_t glyph, std::vector<GFNT_Point> * points = nullptr) {
    GFNT_Outline * o = nullptr;
    GFNT_Result r = gfnt_face_glyph_outline(face, glyph, nullptr, nullptr, &o,
        &error);
    for (size_t i = 0; r == GFNT_OK && points && i < gfnt_outline_point_count(o);
        ++i) {
      GFNT_Point p{};
      EXPECT_EQ(gfnt_outline_point_at(o, i, &p, nullptr), GFNT_OK);
      points->push_back(p);
    }
    gfnt_outline_destroy(o);
    return r;
  }

  uint32_t code(uint8_t c) {
    uint32_t g = 0;
    EXPECT_EQ(gfnt_face_glyph_for_code(face, c, &g, &error), GFNT_OK)
        << error.message;
    return g;
  }
};

/* --- layout -------------------------------------------------------------- */

Bytes extension(int type, int64_t offset) {
  return u16({1, type}) + u32({offset});
}

TEST(Crafted, AnExtensionLookupOfTwoTypesDoesNothing) {
  // The subtables of a lookup are of one type (the specification's words), and a
  // forward walk that meets a reverse subtable never moves on. HarfBuzz leaves
  // the glyphs as they are too.
  const Bytes reverse = u16({1, 12, 0, 0, 1, A}) + coverage(A);
  const Bytes single = u16({1, 6, 1}) + coverage(A + 5);
  const Bytes nothing = u16({1, 8, 1, 14}) + coverage(A) + u16({0});

  for (const Bytes & lookup : {
           u16({7, 0, 2, 10, 18}) + extension(1, 16)
               + extension(8, 8 + (int64_t)single.size()) + single + reverse,
           u16({7, 0, 2, 10, 18}) + extension(8, 16)
               + extension(2, 8 + (int64_t)reverse.size()) + reverse + nothing}) {
    Font font(boxes_with("GSUB", layout("liga", lookup)));
    std::vector<uint32_t> glyphs;

    ASSERT_EQ(font.result, GFNT_OK);
    ASSERT_EQ(font.shape({'a', 'a', 'a'}, &glyphs), GFNT_OK);
    EXPECT_EQ(glyphs, (std::vector<uint32_t>{A, A, A}));
  }
}

TEST(Crafted, ACursiveChainOfTheWholeRunNeedsNoStack) {
  const Bytes cursive = u16({1, 10, 1, 16, 16}) + coverage(A) + u16({1, 0, 0});

  for (int flags : {0, 1}) {
    Font font(boxes_with("GPOS",
        layout("curs", u16({3, flags, 1, 8}) + cursive)));

    ASSERT_EQ(font.result, GFNT_OK);
    EXPECT_EQ(font.shape(std::vector<uint32_t>(200000, 'a')), GFNT_OK)
        << font.error.message;
  }
}

TEST(Crafted, ALigatureSetNamedByEverySubtableIsBounded) {
  // Four thousand subtables that are all one set of thirty thousand ligatures
  // that are all one ligature, which is not there: 120 million tries a glyph.
  const int subtables = 4000;
  const int ligatures = 30000;
  const Bytes set = u16({1, 8, 1, 14}) + coverage(A) + u16({ligatures})
      + u16({2 + 2 * ligatures}) * ligatures + u16({A + 1, 2, A + 7});
  Font font(boxes_with("GSUB", layout("liga",
      u16({7, 0, subtables}) + u16({6 + 2 * subtables}) * subtables
          + extension(4, 8) + set)));
  std::vector<uint32_t> glyphs;

  ASSERT_EQ(font.result, GFNT_OK);
  ASSERT_EQ(font.shape(std::vector<uint32_t>(200, 'a'), &glyphs), GFNT_OK);
  EXPECT_EQ(glyphs, std::vector<uint32_t>(200, A));
}

/** FeatureVariations of one record with one condition. */
Bytes variations(const Bytes & condition) {
  return u16({1, 0}) + u32({1, 16, 0}) + u16({1}) + u32({6}) + condition;
}

const Bytes kPlusOne = u16({1, 0, 1, 8}) + u16({1, 6, 1}) + coverage(A);

TEST(Crafted, AConditionTreeThatSharesItsBranchesIsBounded) {
  // Every branch of a level is the one node of the next: 255^8 leaves.
  Bytes tree;
  for (int i = 0; i < 8; ++i) {
    tree = tree + u16({4}) + u8({255})
        + (u8({0}) + u16({3 + 3 * 255})) * 255;
  }
  Font font(boxes_with("GSUB",
      layout("liga", kPlusOne, variations(tree + u16({1, 0, 1, 0})))));

  ASSERT_EQ(font.result, GFNT_OK);
  EXPECT_EQ(font.shape({'a'}), GFNT_ERR_LIMIT);
}

TEST(Crafted, AConditionOfAnUnknownFormatMatchesNothing) {
  // "If a condition of an unknown format is found the set does not match", so
  // text is still shaped, with the features the font has at every location.
  Font font(boxes_with("GSUB",
      layout("liga", kPlusOne, variations(u16({9, 0, 0, 0})))));
  std::vector<uint32_t> glyphs;

  ASSERT_EQ(font.result, GFNT_OK);
  ASSERT_EQ(font.shape({'a'}, &glyphs), GFNT_OK) << font.error.message;
  EXPECT_EQ(glyphs, std::vector<uint32_t>{A + 1});
}

TEST(Crafted, AMorxInsertionThatNeverAdvancesIsBounded) {
  const Bytes classes = u16({8, A, 1, 4});
  const Bytes states = u16({0, 0, 0, 0, 0});
  const Bytes entries = u16({0, 0x4000 | 0x0800 | (31 << 5), 0, 0xFFFF});
  Bytes machine = u32({5, 20, 28, 38, 46}) + classes + states + entries
      + u16({A}) * 31;
  machine.resize((machine.size() + 3) & ~size_t{3});
  const Bytes subtable = u32({12 + (int64_t)machine.size(), 0x20000005, 1})
      + machine;
  Font font(boxes_with("morx", u16({2, 0})
      + u32({1, 1, 16 + (int64_t)subtable.size(), 0, 1}) + subtable));

  ASSERT_EQ(font.result, GFNT_OK);
  EXPECT_EQ(font.shape(std::vector<uint32_t>(1200, 'a')), GFNT_ERR_LIMIT);
}

TEST(Crafted, KerningThatIsAddedForeverDoesNotOverflow) {
  // One state machine entry that pushes the glyph, kerns it and does not
  // advance, as often as the run's budget lets it.
  const Bytes machine = u16({5, 10, 16, 22, 26, A, 1}) + u8({4, 0})
      + u8({0, 0, 0, 0, 0, 0}) + u16({16, 0xC000 | 26, 32767, 0, 0, 0});
  Font font(boxes_with("kern", u16({1, 0})
      + u32({1, 8 + (int64_t)machine.size()}) + u16({1, 0}) + machine));

  ASSERT_EQ(font.result, GFNT_OK);
  EXPECT_EQ(font.shape(std::vector<uint32_t>(500, 'a')), GFNT_OK);
}

TEST(Crafted, ARunLongerThanItsLimitIsRefused) {
  GFNT_Limits limits;
  gfnt_limits_default(&limits);
  limits.max_run_bytes = 40;
  Font font(sfnt(boxes()), &limits);

  ASSERT_EQ(font.result, GFNT_OK);
  EXPECT_EQ(font.shape(std::vector<uint32_t>(10, 'a')), GFNT_OK);
  EXPECT_EQ(font.shape(std::vector<uint32_t>(11, 'a')), GFNT_ERR_LIMIT);
}

TEST(Crafted, ALookupNestsNoDeeperThanItsLimit) {
  // Lookup 0 is a context of one glyph that applies lookup 1, a substitution.
  const Bytes context = u16({5, 0, 1, 8}) + u16({3, 1, 1, 12, 0, 1}) + coverage(A);
  const Bytes single = kPlusOne;
  Bytes table = layout("liga", {});
  table.resize(table.size() - 4);
  table = table + u16({2, 6, 6 + (int64_t)context.size()}) + context + single;
  GFNT_Limits limits;
  gfnt_limits_default(&limits);
  std::vector<uint32_t> glyphs;
  {
    Font font(boxes_with("GSUB", table), &limits);
    ASSERT_EQ(font.shape({'a'}, &glyphs), GFNT_OK);
    EXPECT_EQ(glyphs, std::vector<uint32_t>{A + 1});
  }
  limits.max_lookup_depth = 0;
  glyphs.clear();
  Font font(boxes_with("GSUB", table), &limits);
  ASSERT_EQ(font.shape({'a'}, &glyphs), GFNT_OK);
  EXPECT_EQ(glyphs, std::vector<uint32_t>{A});
}

/* --- glyphs -------------------------------------------------------------- */

TEST(Crafted, CompositesThatShareTheirPartsAreBounded) {
  // Glyph n is 32 of glyph n + 1, sixteen deep, and the last is empty: no point
  // and no contour is ever drawn.
  Tables t = boxes();
  const size_t glyphs = be(t["maxp"], 4, 2);
  Bytes glyf;
  Bytes loca = u32({0});
  for (int level = 0; level < 16; ++level) {
    glyf = glyf + u16({-1, 0, 0, 0, 0});
    for (int i = 0; i < 32; ++i) {
      glyf = glyf + u16({i < 31 ? 0x22 : 0x02, level + 1, 0});
    }
    loca = loca + u32({(int64_t)glyf.size()});
  }
  while (loca.size() < 4 * (glyphs + 1)) {
    loca = loca + u32({(int64_t)glyf.size()});
  }
  t["glyf"] = glyf;
  t["loca"] = loca;
  put(t["head"], 50, u16({1}));
  Font font(sfnt(t));

  ASSERT_EQ(font.result, GFNT_OK);
  EXPECT_EQ(font.outline(0), GFNT_ERR_LIMIT);
}

TEST(Crafted, BitmapCompositesThatShareTheirPartsAreBounded) {
  Bytes data = u32({0x00020000});
  Bytes array;
  Bytes subtables;
  const int depth = 4;
  for (int g = 1; g <= depth + 1; ++g) {
    const int64_t at = (int64_t)data.size();
    data = data + (g <= depth
        ? u8({1, 1, 0, 1, 1, 0}) + u16({200}) + u16({g + 1, 0}) * 200
        : u8({1, 0, 0, 1, 1}));
    array = array + u16({g, g})
        + u32({8 * (depth + 1) + (int64_t)subtables.size()});
    subtables = subtables + u16({1, g <= depth ? 8 : 1})
        + u32({at, 0, (int64_t)data.size() - at});
  }
  const Bytes line = u8({1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0});
  Tables t = boxes();
  t["EBLC"] = u32({0x00020000, 1, 56, (int64_t)(array.size() + subtables.size()),
                  depth + 1, 0})
      + line + line + u16({1, depth + 1}) + u8({12, 12, 1, 1}) + array + subtables;
  t["EBDT"] = data;
  Font font(sfnt(t));
  GFNT_BitmapGlyph glyph{};

  ASSERT_EQ(font.result, GFNT_OK);
  EXPECT_EQ(gfnt_face_glyph_bitmap(font.face, 1, 0, &glyph, &font.error),
      GFNT_ERR_LIMIT) << font.error.message;
}

TEST(Crafted, ACaretAtAContourPointLoadsTheGlyphOnce) {
  // Thirty thousand carets that are all one contour point of a glyph of sixty
  // thousand points.
  const int points = 60000;
  const int carets = 30000;
  Bytes glyph = u16({1, 0, 0, 10, 10, points - 1, 0});
  for (int left = points; left > 0; left -= 256) {
    glyph = glyph + u8({0x39, std::min(left, 256) - 1});
  }
  glyph.resize((glyph.size() + 3) & ~size_t{3});
  Tables t = boxes();
  t["glyf"] = glyph;
  t["loca"] = u32({0}) + u32({(int64_t)glyph.size()}) * be(t["maxp"], 4, 2);
  put(t["head"], 50, u16({1}));
  t["GDEF"] = u16({1, 0, 0, 0, 12, 0}) + u16({6, 1, 12}) + coverage(0)
      + u16({carets}) + u16({2 + 2 * carets}) * carets + u16({2, 0});
  Font font(sfnt(t));
  int32_t out[4];

  ASSERT_EQ(font.result, GFNT_OK);
  EXPECT_EQ(gfnt_face_ligature_carets(font.face, 0, 0, nullptr, 0, out, 4), 30000u);
}

/* --- names and characters ------------------------------------------------ */

TEST(Crafted, ANameIsFoundInAFontOfThirtyThousand) {
  const int extra = 32000;
  Tables t = boxes();
  Bytes indices;
  Bytes names;
  for (int i = 0; i < extra; ++i) {
    indices = u16({258 + i});
    t["post2"] = t["post2"] + indices;
    names = names + u8({5}) + text(std::to_string(10000 + i));
  }
  t["post"] = u32({0x00020000})
      + Bytes(t["post"].begin() + 4, t["post"].begin() + 32) + u16({extra})
      + t["post2"] + names;
  t.erase("post2");
  put(t["maxp"], 4, u16({extra}));
  t["hmtx"] = t["hmtx"] + Bytes(2 * extra);
  const size_t entry = be(t["head"], 50, 2) ? 4 : 2;
  const Bytes last(t["loca"].end() - (ptrdiff_t)entry, t["loca"].end());
  t["loca"] = t["loca"] + last * extra;
  Font font(sfnt(t));
  uint32_t glyph = 0;

  ASSERT_EQ(font.result, GFNT_OK);
  ASSERT_EQ(gfnt_face_glyph_for_name(font.face, "41999", &glyph, &font.error),
      GFNT_OK) << font.error.message;
  EXPECT_EQ(glyph, 31999u);
  EXPECT_NE(gfnt_face_glyph_for_name(font.face, "nosuch", &glyph, &font.error),
      GFNT_OK);
}

TEST(Crafted, AMacintoshRomanCmapIsAskedForItsOwnBytes) {
  // Byte 0x8E is e-acute and byte 0xE9 is E-grave; U+00E9 is the first.
  Bytes map(256);
  map[0x8E] = 5;
  map[0xE9] = 6;
  Font font(boxes_with("cmap",
      u16({0, 1, 1, 0}) + u32({12}) + u16({0, 262, 0}) + map));
  const auto glyph = [&](uint32_t codepoint) {
    uint32_t g = 0;
    EXPECT_EQ(gfnt_face_glyph_for_codepoint(font.face, codepoint, &g, nullptr),
        GFNT_OK);
    return g;
  };

  ASSERT_EQ(font.result, GFNT_OK);
  EXPECT_EQ(glyph(0xE9), 5u);
  EXPECT_EQ(glyph(0xC8), 6u);
  EXPECT_EQ(glyph(0x8E), 0u);
  EXPECT_EQ(glyph(0x4E00), 0u);
}

/* --- variation ----------------------------------------------------------- */

TEST(Crafted, AnItemWithNoVariationDataDoesNotVary) {
  // 0xFFFF, 0xFFFF is the specification's "no variation data".
  Tables t = tables_of("variable-hvar.ttf");
  Bytes & hvar = t["HVAR"];
  put(hvar, 8, u32({(int64_t)hvar.size()}));
  hvar = hvar + u8({0, 0x3F}) + u16({1}) + u32({0xFFFFFFFF});
  Font font(sfnt(t));
  GFNT_F2Dot14 at[1] = {16384};
  GFNT_Variation variation{};
  int32_t still = 0;
  int32_t moved = -1;

  variation.coords = at;
  variation.count = 1;
  ASSERT_EQ(font.result, GFNT_OK);
  ASSERT_EQ(gfnt_face_glyph_advance(font.face, 1, nullptr, &still, &font.error),
      GFNT_OK);
  ASSERT_EQ(gfnt_face_glyph_advance(font.face, 1, &variation, &moved,
                &font.error), GFNT_OK) << font.error.message;
  EXPECT_EQ(moved, still);
}

TEST(Crafted, AStatValueOfMoreAxesThanTheTableHasIsRefused) {
  // Eight thousand values that are all one, of eight thousand pairs.
  const int n = 8000;
  Tables t = tables_of("variable-stat.ttf");
  const Bytes old = t["STAT"];
  const int axes = (int)be(old, 6, 2);
  const auto from = old.begin() + be(old, 8, 4);
  t["STAT"] = u16({1, 2, 8, axes}) + u32({20}) + u16({n}) + u32({20 + 8 * axes})
      + u16({2}) + Bytes(from, from + 8 * axes) + u16({2 * n}) * n
      + u16({4, n, 0, 2}) + (u16({0}) + u32({0x7FFF0000})) * n;
  Font font(sfnt(t));
  std::vector<GFNT_F16Dot16> user(64);
  size_t count = 0;

  ASSERT_EQ(font.result, GFNT_OK);
  EXPECT_EQ(gfnt_face_stat_match(font.face, user.data(), 1, nullptr, 0, &count,
      &font.error), GFNT_ERR_CORRUPT);
}

/* --- font programs ------------------------------------------------------- */

Bytes replaced(const Bytes & in, const Bytes & from, const Bytes & to) {
  const auto at = std::search(in.begin(), in.end(), from.begin(), from.end());
  EXPECT_NE(at, in.end());
  Bytes out(in.begin(), at);
  out = out + to;
  out.insert(out.end(), at + (ptrdiff_t)from.size(), in.end());
  return out;
}

TEST(Crafted, AType1NumberMayHaveManyDigits) {
  const Bytes font = read_fixture("type1.pfa");
  Font plain{Bytes(font)};
  std::vector<GFNT_Point> want;

  ASSERT_EQ(plain.outline(5, &want), GFNT_OK);
  ASSERT_FALSE(want.empty());
  for (const char * matrix : {
           "[0.00100000000000 0 0 0.00100000000000 0 0]",
           "[.000000000000000000001E18 0 0 1000000000000000000000E-24 0 0]"}) {
    Font same(replaced(font, text("[0.001 0 0 0.001 0 0]"), text(matrix)));
    std::vector<GFNT_Point> got;

    ASSERT_EQ(same.outline(5, &got), GFNT_OK) << same.error.message;
    ASSERT_EQ(got.size(), want.size()) << matrix;
    for (size_t i = 0; i < got.size(); ++i) {
      EXPECT_EQ(got[i].x, want[i].x) << matrix;
      EXPECT_EQ(got[i].y, want[i].y) << matrix;
    }
  }
}

TEST(Crafted, AType1EncodingIsReadHoweverItIsSpelled) {
  const Bytes font = read_fixture("type1.pfa");
  const Bytes standard = text("/Encoding StandardEncoding def");
  const uint32_t a = Font{Bytes(font)}.code('A');
  std::string array = "/Encoding [";
  for (int i = 0; i < 256; ++i) {
    array += i == 'A' ? " /A" : " /.notdef";
  }
  const std::string open = "/Encoding 256 array\n"
      "0 1 255 {1 index exch /.notdef put} for\ndup ";

  ASSERT_NE(a, 0u);
  EXPECT_EQ(Font(replaced(font, standard, text(array + "] def"))).code('A'), a);
  EXPECT_EQ(Font(replaced(font, standard,
      text(open + "8#101 /A put\nreadonly def"))).code('A'), a);
  EXPECT_EQ(Font(replaced(font, standard,
      text(open + "16#41 /A put\nreadonly def"))).code('A'), a);
  EXPECT_EQ(Font(replaced(font, standard,
      text("/Encoding ISOLatin1Encoding def"))).code('A'), a);
}

TEST(Crafted, ACffNumberMayHaveManyDigits) {
  // 0.000488281, with and without four more zeros.
  const Bytes font = read_fixture("cff-cid-matrix.cff");
  const auto hex = [](const char * digits) {
    Bytes out;
    for (const char * p = digits; *p; p += 2) {
      out.push_back((uint8_t)std::stoi(std::string(p, 2), nullptr, 16));
    }
    return out;
  };
  const Bytes cell = hex("1e0a000488281f1e0f1e0f1e0a000488281f1e0f1e0f");
  const Bytes digits = hex("1ea0004882810000ff8b8b1ea0004882810000ff8b8b");
  std::vector<GFNT_Point> want;
  std::vector<GFNT_Point> got;

  ASSERT_EQ(cell.size(), digits.size());
  ASSERT_EQ(Font(Bytes(font)).outline(1, &want), GFNT_OK);
  ASSERT_EQ(Font(replaced(font, cell, digits)).outline(1, &got), GFNT_OK);
  ASSERT_FALSE(want.empty());
  ASSERT_EQ(got.size(), want.size());
  for (size_t i = 0; i < got.size(); ++i) {
    EXPECT_EQ(got[i].x, want[i].x);
    EXPECT_EQ(got[i].y, want[i].y);
  }
}

/** One pass of Type 1's cipher over @p in, which has no lead bytes of its own. */
Bytes eexec(const Bytes & in, bool encrypt) {
  uint16_t r = 55665;
  Bytes out;
  for (uint8_t c : in) {
    const uint8_t p = (uint8_t)(c ^ (r >> 8));
    out.push_back(p);
    r = (uint16_t)(((encrypt ? p : c) + r) * 52845u + 22719u);
  }
  return out;
}

TEST(Crafted, ABinaryEexecSectionMayBeginWithANul) {
  // Only blank, tab, carriage return and line feed cannot be the first byte.
  const Bytes font = read_fixture("type1.pfa");
  const Bytes word = text("eexec\n");
  const auto start = std::search(font.begin(), font.end(), word.begin(),
      word.end()) + (ptrdiff_t)word.size();
  const Bytes zeros = Bytes(64, '0');
  const auto end = std::search(start, font.end(), zeros.begin(), zeros.end());
  Bytes cipher;
  int nibble = -1;
  for (auto at = start; at != end; ++at) {
    if (!isxdigit(*at)) {
      continue;
    }
    const int v = std::stoi(std::string(1, (char)*at), nullptr, 16);
    if (nibble < 0) {
      nibble = v;
    }
    else {
      cipher.push_back((uint8_t)(nibble << 4 | v));
      nibble = -1;
    }
  }
  Bytes plain = eexec(cipher, false);
  std::vector<GFNT_Point> want;

  ASSERT_EQ(Font(Bytes(font)).outline(5, &want), GFNT_OK);
  for (int first : {0x00, 0x0C, 0x99}) {
    // Of the four bytes the reader throws away, the first chooses the cipher's.
    plain[0] = (uint8_t)(first ^ (55665 >> 8));
    std::vector<GFNT_Point> got;
    Font binary(Bytes(font.begin(), start) + eexec(plain, true) + text("\n")
        + Bytes(end, font.end()));

    ASSERT_EQ(binary.result, GFNT_OK) << first << binary.error.message;
    EXPECT_EQ(binary.outline(5, &got), GFNT_OK) << first << binary.error.message;
    EXPECT_EQ(got.size(), want.size());
  }
}

/* --- color, files --------------------------------------------------------- */

TEST(Crafted, APaintWalkStopsAtTheFacesOwnDepth) {
  GFNT_Limits limits;
  GFNT_PaintVisitor visitor{};
  uint32_t glyph = 0;

  gfnt_limits_default(&limits);
  visitor.enter = [](void *, const GFNT_ColorPaint *, size_t) { return true; };
  Font deep(read_fixture("color-v1.ttf"), &limits);
  limits.max_paint_depth = 1;
  Font shallow(read_fixture("color-v1.ttf"), &limits);
  size_t refused = 0;
  for (glyph = 0; glyph < 16; ++glyph) {
    if (gfnt_face_color_paint_walk(deep.face, glyph, nullptr, &visitor, nullptr,
            nullptr) == GFNT_OK) {
      refused += gfnt_face_color_paint_walk(shallow.face, glyph, nullptr,
          &visitor, nullptr, nullptr) == GFNT_ERR_LIMIT;
    }
  }
  EXPECT_GT(refused, 0u);
}

TEST(Crafted, AWoff2WhoseShortLocaJustFitsIsRead) {
  Font font(read_fixture("woff2-short-loca.woff2"));
  std::vector<GFNT_Point> points;

  ASSERT_EQ(font.result, GFNT_OK) << font.error.message;
  for (uint32_t glyph : {0u, 1u, 64u, 127u}) {
    points.clear();
    ASSERT_EQ(font.outline(glyph, &points), GFNT_OK) << font.error.message;
    ASSERT_EQ(points.size(), 3u);
    EXPECT_EQ(points[2].x, 640);
    EXPECT_EQ(points[2].y, 640);
  }
}

/* --- strikes ------------------------------------------------------------- */

TEST(Crafted, ABitmapFontOfExtremeMetricsIsMeasuredWithoutOverflow) {
  Font font(text("STARTFONT 2.1\nFONT x\nSIZE 1 75 75\n"
      "FONTBOUNDINGBOX 1 2147483647 0 1\nCHARS 1\nSTARTCHAR a\nENCODING 97\n"
      "SWIDTH 0 0\nDWIDTH 1 0\nBBX 1 1 0 2147483647\nBITMAP\n80\nENDCHAR\n"
      "ENDFONT\n"));
  GFNT_Strike strike{};

  ASSERT_EQ(font.result, GFNT_OK);
  ASSERT_EQ(gfnt_face_strike_at(font.face, 0, &strike, &font.error), GFNT_OK);
  EXPECT_EQ(strike.ascent, INT32_MAX);
}

TEST(Crafted, ABdfCharacterEndedTwiceIsRefused) {
  // The second ENDCHAR has the first character's one row and a box of four
  // bytes by four rows.
  Font font(text("STARTFONT 2.1\nFONT x\nSIZE 1 75 75\n"
      "FONTBOUNDINGBOX 32 4 0 0\nSTARTCHAR a\nENCODING 97\n"
      "SWIDTH 0 0\nDWIDTH 1 0\nBBX 8 4 0 0\nBITMAP\n80\n80\n80\n80\nENDCHAR\n"
      "BBX 32 4 0 0\nENDCHAR\nENDFONT\n"));

  EXPECT_EQ(font.result, GFNT_ERR_CORRUPT);
  EXPECT_NE(std::string(font.error.message).find("ENDCHAR outside"), std::string::npos)
      << font.error.message;
}

} // namespace

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
