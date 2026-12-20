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
 * The cases of rewriting layout tables under renumbering that the fixtures do not
 * reach, on fonts built here: a subtable too big for 16-bit offsets once its shared
 * parts are written out (split in two), a `GSUB` with `FeatureVariations`, and every
 * form of `kern` the shaper reads. Each compares the subset's shaping with the
 * source's through the glyph map the subsetter reports.
 */

#include "test_helpers.h"
#include "sfnt_builder.h"

#include <fstream>
#include <sstream>
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <ghoti.io/font/blob.h>
#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/shape.h>
#include <ghoti.io/font/write.h>

#include <gtest/gtest.h>

using gfnttest::put_u16;
using gfnttest::put_s16;
using gfnttest::put_u32;

namespace {

constexpr uint32_t kFirstChar = 0x4E00;   // glyph g (g >= 1) is U+4E00 + g - 1

struct Font {
  std::vector<uint8_t> bytes;
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;
  Font() = default;
  Font(const Font &) = delete;
  Font & operator=(const Font &) = delete;
  ~Font() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
  GFNT_Result open(std::vector<uint8_t> data) {
    bytes = std::move(data);
    GFNT_Result r = gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_COPY,
        nullptr, nullptr, &blob, nullptr);
    if (r != GFNT_OK) {
      return r;
    }
    return gfnt_face_load(blob, 0, nullptr, nullptr, &face, nullptr);
  }
};

/** A font of @p n empty glyphs, glyph g reached by U+4E00 + g - 1, plus @p extra tables. */
std::vector<uint8_t> glyph_font(uint16_t n, std::vector<gfnttest::Table> extra) {
  std::vector<uint8_t> hmtx;
  std::vector<uint8_t> loca;
  for (uint16_t g = 0; g < n; ++g) {
    put_u16(hmtx, 500);
    put_s16(hmtx, 0);
  }
  for (uint16_t g = 0; g <= n; ++g) {
    put_u16(loca, 0);
  }
  std::vector<gfnttest::Table> tables = {
      {GFNT_TAG('h', 'e', 'a', 'd'), gfnttest::build_head(1000, 0)},
      {GFNT_TAG('h', 'h', 'e', 'a'), gfnttest::build_hhea(800, -200, 0, n)},
      {GFNT_TAG('m', 'a', 'x', 'p'), gfnttest::build_maxp(n)},
      {GFNT_TAG('h', 'm', 't', 'x'), hmtx},
      {GFNT_TAG('l', 'o', 'c', 'a'), loca},
      {GFNT_TAG('g', 'l', 'y', 'f'), {}},
      {GFNT_TAG('c', 'm', 'a', 'p'), gfnttest::build_cmap({{3, 10,
          gfnttest::build_cmap_format12({{kFirstChar, kFirstChar + n - 2u, 1}})}})},
  };
  for (auto & t : extra) {
    tables.push_back(std::move(t));
  }
  return gfnttest::build_sfnt(0x00010000, tables);
}

/** A layout table: one script (DFLT), the features given, and the lookups given. */
struct LookupSpec {
  uint16_t type;
  uint16_t flags = 0;
  std::vector<std::vector<uint8_t>> subtables;
};

std::vector<uint8_t> layout_table(const std::vector<std::pair<std::string, std::vector<uint16_t>>> & features,
    const std::vector<LookupSpec> & lookups, const std::vector<uint8_t> & variations = {}) {
  std::vector<uint8_t> scripts;
  put_u16(scripts, 1);
  scripts.insert(scripts.end(), {'D', 'F', 'L', 'T'});
  put_u16(scripts, 8);
  put_u16(scripts, 4);          // default LangSys
  put_u16(scripts, 0);
  put_u16(scripts, 0);          // lookupOrder
  put_u16(scripts, 0xFFFF);     // required feature
  put_u16(scripts, static_cast<uint16_t>(features.size()));
  for (size_t i = 0; i < features.size(); ++i) {
    put_u16(scripts, static_cast<uint16_t>(i));
  }

  std::vector<uint8_t> flist;
  std::vector<uint8_t> ftabs;
  put_u16(flist, static_cast<uint16_t>(features.size()));
  size_t base = 2 + 6 * features.size();
  for (const auto & f : features) {
    flist.insert(flist.end(), f.first.begin(), f.first.end());
    put_u16(flist, static_cast<uint16_t>(base + ftabs.size()));
    put_u16(ftabs, 0);
    put_u16(ftabs, static_cast<uint16_t>(f.second.size()));
    for (uint16_t l : f.second) {
      put_u16(ftabs, l);
    }
  }
  flist.insert(flist.end(), ftabs.begin(), ftabs.end());

  std::vector<uint8_t> llist;
  std::vector<uint8_t> ltabs;
  put_u16(llist, static_cast<uint16_t>(lookups.size()));
  size_t lbase = 2 + 2 * lookups.size();
  for (const LookupSpec & l : lookups) {
    put_u16(llist, static_cast<uint16_t>(lbase + ltabs.size()));
    std::vector<uint8_t> lt;
    put_u16(lt, l.type);
    put_u16(lt, l.flags);
    put_u16(lt, static_cast<uint16_t>(l.subtables.size()));
    size_t sbase = 6 + 2 * l.subtables.size();
    std::vector<uint8_t> body;
    for (const auto & s : l.subtables) {
      put_u16(lt, static_cast<uint16_t>(sbase + body.size()));
      body.insert(body.end(), s.begin(), s.end());
    }
    lt.insert(lt.end(), body.begin(), body.end());
    ltabs.insert(ltabs.end(), lt.begin(), lt.end());
  }
  llist.insert(llist.end(), ltabs.begin(), ltabs.end());

  std::vector<uint8_t> out;
  put_u32(out, variations.empty() ? 0x00010000u : 0x00010001u);
  put_u16(out, variations.empty() ? 10 : 14);
  put_u16(out, static_cast<uint16_t>((variations.empty() ? 10 : 14) + scripts.size()));
  put_u16(out, static_cast<uint16_t>((variations.empty() ? 10 : 14) + scripts.size() + flist.size()));
  size_t fv_at = (variations.empty() ? 10 : 14) + scripts.size() + flist.size() + llist.size();
  if (!variations.empty()) {
    put_u32(out, static_cast<uint32_t>(fv_at));
  }
  out.insert(out.end(), scripts.begin(), scripts.end());
  out.insert(out.end(), flist.begin(), flist.end());
  out.insert(out.end(), llist.begin(), llist.end());
  out.insert(out.end(), variations.begin(), variations.end());
  return out;
}

std::vector<uint8_t> coverage1(const std::vector<uint16_t> & glyphs) {
  std::vector<uint8_t> c;
  put_u16(c, 1);
  put_u16(c, static_cast<uint16_t>(glyphs.size()));
  for (uint16_t g : glyphs) {
    put_u16(c, g);
  }
  return c;
}

using Shaped = std::vector<std::array<int64_t, 6>>;

Shaped shape(const GFNT_Face * face, const std::vector<uint32_t> & text) {
  GFNT_ShapedRun run{};
  Shaped out;
  EXPECT_EQ(gfnt_face_shape(face, text.data(), text.size(), nullptr, nullptr, &run, nullptr), GFNT_OK);
  for (size_t i = 0; i < run.count; ++i) {
    const GFNT_ShapedGlyph & g = run.glyphs[i];
    out.push_back({g.glyph, g.cluster, g.x_advance, g.y_advance, g.x_offset, g.y_offset});
  }
  gfnt_shaped_run_free(&run);
  return out;
}

struct Subset {
  Font font;
  GFNT_SubsetMap map{};
  GFNT_Result result = GFNT_OK;
  GFNT_Error error{};
  ~Subset() { gfnt_subset_map_free(&map, nullptr); }
};

/** Subset @p src for @p chars, renumbered. */
void make_subset(Subset & out, const Font & src, std::vector<uint32_t> chars,
    bool drop_layout = false) {
  GFNT_SubsetOptions o;
  gfnt_subset_options_init(&o);
  o.codepoints = chars.data();
  o.codepoint_count = chars.size();
  o.drop_layout = drop_layout;
  o.map = &out.map;
  GFNT_Blob * blob = nullptr;
  out.result = gfnt_subset(src.face, &o, nullptr, nullptr, &blob, &out.error);
  if (out.result != GFNT_OK) {
    return;
  }
  out.font.blob = blob;
  ASSERT_EQ(gfnt_face_load(blob, 0, nullptr, nullptr, &out.font.face, nullptr), GFNT_OK);
}

/** Shape @p text in the source and in the subset; every glyph must agree under the map. */
void expect_same(const Font & src, const Subset & sub, const std::vector<uint32_t> & text,
    const std::string & note) {
  const Shaped want = shape(src.face, text);
  const Shaped got = shape(sub.font.face, text);
  ASSERT_EQ(got.size(), want.size()) << note;
  for (size_t i = 0; i < want.size(); ++i) {
    ASSERT_LT(static_cast<size_t>(got[i][0]), sub.map.count) << note;
    EXPECT_EQ(static_cast<int64_t>(sub.map.old_of_new[got[i][0]]), want[i][0]) << note;
    for (size_t k = 1; k < 6; ++k) {
      EXPECT_EQ(got[i][k], want[i][k]) << note << " glyph " << i << " field " << k;
    }
  }
}

std::vector<uint8_t> table_of(const Font & f, const char * t) {
  size_t offset = 0, length = 0;
  EXPECT_EQ(gfnt_face_table_range(f.face, GFNT_TAG(t[0], t[1], t[2], t[3]), &offset, &length),
      GFNT_OK) << t;
  const uint8_t * p = gfnt_blob_data(f.blob);
  return std::vector<uint8_t>(p + offset, p + offset + length);
}

uint16_t u16_at(const std::vector<uint8_t> & v, size_t at) {
  return static_cast<uint16_t>((v[at] << 8) | v[at + 1]);
}

}  // namespace

// --- a subtable too big once its shared parts are written out ----------------

TEST(SubsetLayout, ASubtableThatDoesNotFitIsSplitAndShapesAsBefore) {
  // 300 first glyphs all point at one 200-pair PairSet, so the source is small and
  // the rewrite, which writes each set where it is used, is 240 KB.
  constexpr uint16_t kFirsts = 300;
  constexpr uint16_t kSeconds = 200;
  std::vector<uint8_t> set;
  put_u16(set, kSeconds);
  for (uint16_t k = 0; k < kSeconds; ++k) {
    put_u16(set, static_cast<uint16_t>(kFirsts + 1 + k));
    put_s16(set, static_cast<int16_t>(-10 - k));
  }
  std::vector<uint16_t> firsts;
  for (uint16_t g = 1; g <= kFirsts; ++g) {
    firsts.push_back(g);
  }
  std::vector<uint8_t> pair;
  put_u16(pair, 1);
  put_u16(pair, static_cast<uint16_t>(10 + 2 * kFirsts));
  put_u16(pair, 0x0004);   // XAdvance of the first glyph
  put_u16(pair, 0);
  put_u16(pair, kFirsts);
  const size_t set_at = 10 + 2 * kFirsts + 4 + 2 * kFirsts;
  for (uint16_t i = 0; i < kFirsts; ++i) {
    put_u16(pair, static_cast<uint16_t>(set_at));
  }
  const std::vector<uint8_t> cov = coverage1(firsts);
  pair.insert(pair.end(), cov.begin(), cov.end());
  ASSERT_EQ(pair.size(), set_at);
  pair.insert(pair.end(), set.begin(), set.end());

  const uint16_t glyphs = kFirsts + kSeconds + 1;
  Font src;
  ASSERT_EQ(src.open(glyph_font(glyphs, {{GFNT_TAG('G', 'P', 'O', 'S'),
      layout_table({{"kern", {0}}}, {{2, 0, {pair}}})}})), GFNT_OK);

  std::vector<uint32_t> chars;
  for (uint16_t g = 1; g < glyphs; ++g) {
    chars.push_back(kFirstChar + g - 1);
  }
  Subset sub;
  make_subset(sub, src, chars);
  ASSERT_EQ(sub.result, GFNT_OK) << (sub.error.message ? sub.error.message : "");
  const std::vector<uint8_t> gpos = table_of(sub.font, "GPOS");
  const size_t lookups = u16_at(gpos, 8);
  const size_t first_lookup = lookups + u16_at(gpos, lookups + 2);
  EXPECT_GE(u16_at(gpos, first_lookup + 4), 2u) << "the pair table was split";
  for (uint16_t a : {1, 2, 150, 299, 300}) {
    for (uint16_t b : {301, 302, 400, 500}) {
      expect_same(src, sub, {kFirstChar + a - 1u, kFirstChar + b - 1u},
          "pair " + std::to_string(a) + "," + std::to_string(b));
    }
  }
}

// --- FeatureVariations --------------------------------------------------------

namespace {

std::vector<uint8_t> single_subst(uint16_t from, uint16_t to) {
  std::vector<uint8_t> s;
  put_u16(s, 2);
  put_u16(s, 8);
  put_u16(s, 1);
  put_u16(s, to);
  const std::vector<uint8_t> cov = coverage1({from});
  s.insert(s.end(), cov.begin(), cov.end());
  return s;
}

/** FeatureVariations: one record whose condition set holds the given condition, swapping feature 0. */
std::vector<uint8_t> variations(const std::vector<uint8_t> & condition) {
  std::vector<uint8_t> v;
  put_u16(v, 1);
  put_u16(v, 0);
  put_u32(v, 1);
  put_u32(v, 16);                      // condition set
  put_u32(v, 16 + 6 + static_cast<uint32_t>(condition.size()));  // substitution
  put_u16(v, 1);                       // ConditionSet: one condition
  put_u32(v, 6);
  v.insert(v.end(), condition.begin(), condition.end());
  put_u16(v, 1);                       // FeatureTableSubstitution
  put_u16(v, 0);
  put_u16(v, 1);
  put_u16(v, 0);                       // feature 0
  put_u32(v, 12);
  put_u16(v, 0);                       // the alternate feature: one lookup, index 1
  put_u16(v, 1);
  put_u16(v, 1);
  return v;
}

std::vector<uint8_t> axis_condition() {
  std::vector<uint8_t> c;
  put_u16(c, 1);
  put_u16(c, 0);
  put_s16(c, -0x4000);
  put_s16(c, 0x4000);
  return c;
}

}  // namespace

TEST(SubsetLayout, FeatureVariationsAreCarriedWithTheirLookupsRenumbered) {
  // Lookup 0 turns glyph 1 into glyph 2; lookup 1 would turn it into glyph 3; lookup 2 is
  // never called. The variation swaps feature 'ccmp' to lookup 1.
  Font src;
  const auto gsub = layout_table({{"ccmp", {0}}},
      {{1, 0, {single_subst(1, 2)}}, {1, 0, {single_subst(1, 3)}}, {1, 0, {single_subst(2, 3)}}},
      variations(axis_condition()));
  ASSERT_EQ(src.open(glyph_font(5, {{GFNT_TAG('G', 'S', 'U', 'B'), gsub}})), GFNT_OK);
  Subset sub;
  make_subset(sub, src, {kFirstChar});
  ASSERT_EQ(sub.result, GFNT_OK) << (sub.error.message ? sub.error.message : "");
  const std::vector<uint8_t> out = table_of(sub.font, "GSUB");
  EXPECT_EQ((static_cast<uint32_t>(u16_at(out, 0)) << 16) | u16_at(out, 2), 0x00010001u);
  const std::vector<uint8_t> orig = table_of(src, "GSUB");
  EXPECT_NE(u16_at(out, 12) | u16_at(out, 10), 0) << "the FeatureVariations offset is set";
  EXPECT_LT(out.size(), orig.size() + 64);
  expect_same(src, sub, {kFirstChar}, "glyph 1 under the variation");
}

TEST(SubsetLayout, AConditionOfAnUnknownFormatIsRefusedAndDropLayoutSubsetsAnyway) {
  std::vector<uint8_t> weird;
  put_u16(weird, 6);     // a format the specification does not define
  weird.push_back(0);
  Font src;
  const auto gsub = layout_table({{"ccmp", {0}}},
      {{1, 0, {single_subst(1, 2)}}, {1, 0, {single_subst(1, 3)}}}, variations(weird));
  ASSERT_EQ(src.open(glyph_font(5, {{GFNT_TAG('G', 'S', 'U', 'B'), gsub}})), GFNT_OK);
  Subset refused;
  make_subset(refused, src, {kFirstChar});
  EXPECT_EQ(refused.result, GFNT_ERR_UNSUPPORTED);
  Subset kept;
  make_subset(kept, src, {kFirstChar}, true);
  EXPECT_EQ(kept.result, GFNT_OK);
  EXPECT_FALSE(gfnt_face_has_table(kept.font.face, GFNT_TAG('G', 'S', 'U', 'B')));
}

// --- kern ---------------------------------------------------------------------

namespace {

/** Format 0 pairs as the subtable body after its header. */
std::vector<uint8_t> kern0_body(const std::vector<std::array<int, 3>> & pairs) {
  std::vector<uint8_t> b;
  put_u16(b, static_cast<uint16_t>(pairs.size()));
  put_u16(b, 0);
  put_u16(b, 0);
  put_u16(b, 0);
  for (const auto & p : pairs) {
    put_u16(b, static_cast<uint16_t>(p[0]));
    put_u16(b, static_cast<uint16_t>(p[1]));
    put_s16(b, static_cast<int16_t>(p[2]));
  }
  return b;
}

/**
 * A format 2 body: left glyphs 1..3 in rows 0, 1, 2 and right glyphs 4..5 in columns 0, 1.
 * A left class value is the offset from the subtable's start to its row, a right one the
 * offset of its column in the row (HarfBuzz's reading, which the shaper now shares).
 */
std::vector<uint8_t> kern2_body(size_t header) {
  std::vector<uint8_t> b;
  const uint16_t row_width = 4;
  const size_t left_at = header + 8;
  const size_t right_at = left_at + 4 + 2 * 3;
  const size_t array_at = right_at + 4 + 2 * 2;
  put_u16(b, row_width);
  put_u16(b, static_cast<uint16_t>(left_at));
  put_u16(b, static_cast<uint16_t>(right_at));
  put_u16(b, static_cast<uint16_t>(array_at));
  put_u16(b, 1);
  put_u16(b, 3);
  for (uint16_t row : {0, 1, 2}) {
    put_u16(b, static_cast<uint16_t>(array_at + row * row_width));
  }
  put_u16(b, 4);
  put_u16(b, 2);
  for (uint16_t col : {0, 1}) {
    put_u16(b, static_cast<uint16_t>(col * 2));
  }
  const int16_t values[3][2] = {{-20, -40}, {-60, -80}, {-100, -120}};
  for (const auto & row : values) {
    for (int16_t v : row) {
      put_s16(b, v);
    }
  }
  return b;
}

/**
 * An Apple format 3 body over eight glyphs: left glyphs 1..3 in classes 1, 2, 1 and right
 * glyphs 4 and 5 in classes 1 and 2; class 0 (every other glyph) is a class like another,
 * and kerns where the matrix says. Four values and a three-by-three matrix of indices.
 */
std::vector<uint8_t> kern3_body() {
  std::vector<uint8_t> b;
  put_u16(b, 8);
  b.insert(b.end(), {4, 3, 3, 0});
  for (int16_t v : {0, -30, -60, -90}) {
    put_s16(b, v);
  }
  b.insert(b.end(), {0, 1, 2, 1, 0, 0, 0, 0});     // left classes
  b.insert(b.end(), {0, 0, 0, 0, 1, 2, 0, 0});     // right classes
  b.insert(b.end(), {0, 0, 0, 0, 1, 2, 3, 3, 1});  // the matrix: index of the value
  return b;
}

std::vector<uint8_t> kern_table(bool apple, const std::vector<std::pair<int, std::vector<uint8_t>>> & subs) {
  std::vector<uint8_t> t;
  if (apple) {
    put_u16(t, 1);
    put_u16(t, 0);
    put_u32(t, static_cast<uint32_t>(subs.size()));
  }
  else {
    put_u16(t, 0);
    put_u16(t, static_cast<uint16_t>(subs.size()));
  }
  for (const auto & s : subs) {
    const size_t header = apple ? 8 : 6;
    if (apple) {
      put_u32(t, static_cast<uint32_t>(header + s.second.size()));
      put_u16(t, static_cast<uint16_t>(s.first));
      put_u16(t, 0);
    }
    else {
      put_u16(t, 0);
      put_u16(t, static_cast<uint16_t>(header + s.second.size()));
      put_u16(t, static_cast<uint16_t>(1 | (s.first << 8)));
    }
    t.insert(t.end(), s.second.begin(), s.second.end());
  }
  return t;
}

void check_kern(bool apple, bool format2, bool format3 = false) {
  const auto body = format3 ? kern3_body() : format2 ? kern2_body(apple ? 8 : 6)
      : kern0_body({{1, 4, -30}, {1, 5, -31}, {2, 4, -32}, {2, 5, -34}, {3, 5, -33}});
  const auto kern = kern_table(apple, {{format3 ? 3 : format2 ? 2 : 0, body}});
  Font src;
  ASSERT_EQ(src.open(glyph_font(8, {{GFNT_TAG('k', 'e', 'r', 'n'), kern}})), GFNT_OK);
  // Keep glyphs 1, 2, 4 and 5, and 6 and 7, which the class tables of format 2 do not
  // list; glyph 3 goes.
  Subset sub;
  make_subset(sub, src, {kFirstChar, kFirstChar + 1, kFirstChar + 3, kFirstChar + 4,
      kFirstChar + 5, kFirstChar + 6});
  ASSERT_EQ(sub.result, GFNT_OK) << (sub.error.message ? sub.error.message : "");
  ASSERT_TRUE(gfnt_face_has_table(sub.font.face, GFNT_TAG('k', 'e', 'r', 'n')));
  size_t distinct = 0;
  for (uint32_t a : {1u, 2u, 6u}) {
    for (uint32_t b : {4u, 5u, 7u}) {
      expect_same(src, sub, {kFirstChar + a - 1, kFirstChar + b - 1},
          std::string(apple ? "apple " : "ot ") + (format3 ? "f3 " : format2 ? "f2 " : "f0 ") + std::to_string(a)
          + "," + std::to_string(b));
      const Shaped s = shape(src.face, {kFirstChar + a - 1, kFirstChar + b - 1});
      if (s.size() == 2 && s[0][2] != 500) {
        ++distinct;
      }
    }
  }
  EXPECT_GT(distinct, 0u) << "the source kerns these pairs, so the comparison means something";
  EXPECT_LT(table_of(sub.font, "kern").size(), kern.size());
}

/**
 * A format 1 (state machine) body: glyphs 1 and 4 and 7 are class 4, which pushes them, 2 and 5
 * class 5, which applies the one value (-30) to the pushed glyph, and 6 class 1, out of bounds.
 * Glyph 3, which the subset drops, is class 4.
 */
std::vector<uint8_t> kern1_body() {
  std::vector<uint8_t> b;
  const uint16_t classes = 6;
  const uint16_t states_at = 10 + 4 + 7 + 1;
  const uint16_t entries_at = states_at + 2 * classes;
  const uint16_t values_at = entries_at + 12;

  for (uint16_t v : {classes, uint16_t(10), states_at, entries_at, values_at, uint16_t(1),
                     uint16_t(7)}) {
    put_u16(b, v);
  }
  b.insert(b.end(), {4, 5, 4, 4, 5, 1, 4, 0});
  b.insert(b.end(), {0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 2});
  for (uint16_t v : {states_at, uint16_t(0), uint16_t(states_at + classes), uint16_t(0x8000),
                     states_at, values_at}) {
    put_u16(b, v);
  }
  put_s16(b, -29);
  return b;
}

void check_kern1(bool apple) {
  const auto kern = kern_table(apple, {{1, kern1_body()}});
  Font src;
  ASSERT_EQ(src.open(glyph_font(8, {{GFNT_TAG('k', 'e', 'r', 'n'), kern}})), GFNT_OK);
  Subset sub;
  make_subset(sub, src, {kFirstChar, kFirstChar + 1, kFirstChar + 3, kFirstChar + 4,
      kFirstChar + 5, kFirstChar + 6});
  ASSERT_EQ(sub.result, GFNT_OK) << (sub.error.message ? sub.error.message : "");
  ASSERT_TRUE(gfnt_face_has_table(sub.font.face, GFNT_TAG('k', 'e', 'r', 'n')));
  size_t distinct = 0;
  for (uint32_t a : {1u, 2u, 4u, 6u}) {
    for (uint32_t b : {2u, 4u, 5u, 7u}) {
      expect_same(src, sub, {kFirstChar + a - 1, kFirstChar + b - 1},
          std::string(apple ? "apple " : "ot ") + std::to_string(a) + "," + std::to_string(b));
      const Shaped s = shape(src.face, {kFirstChar + a - 1, kFirstChar + b - 1});
      if (s.size() == 2 && s[0][2] != 500) {
        ++distinct;
      }
    }
  }
  // Three glyphs, so that the class of the one in the middle and of the last one decides who
  // takes the value.
  for (const std::vector<uint32_t> & run : {std::vector<uint32_t>{1, 7, 5}, {4, 7, 5}, {1, 4, 2},
                                           {7, 1, 5}, {2, 1, 4, 5}}) {
    std::vector<uint32_t> text;
    std::string label = apple ? "apple" : "ot";

    for (uint32_t g : run) {
      text.push_back(kFirstChar + g - 1);
      label += " " + std::to_string(g);
    }
    expect_same(src, sub, text, label);
    const Shaped s = shape(src.face, text);
    for (const auto & glyph : s) {
      if (glyph[2] != 500) {
        ++distinct;
      }
    }
  }
  EXPECT_GT(distinct, 0u) << "the source kerns these pairs, so the comparison means something";
  // The machine is carried as it is; only the class array, which names glyphs, is written again.
  const auto out = table_of(sub.font, "kern");
  EXPECT_EQ(out.size(), kern.size());
  const size_t body = out.size() - kern1_body().size();
  EXPECT_EQ(std::vector<uint8_t>(out.begin() + body + 24, out.end()),
      std::vector<uint8_t>(kern.begin() + body + 24, kern.end()))
      << "the states, transitions and values are byte for byte";
}

}  // namespace

TEST(SubsetLayout, KernFormat0InTheMicrosoftHeaderFollowsTheNumbering) { check_kern(false, false); }
TEST(SubsetLayout, KernFormat0InAppleHeaderFollowsTheNumbering) { check_kern(true, false); }
TEST(SubsetLayout, KernFormat2InTheMicrosoftHeaderFollowsTheNumbering) { check_kern(false, true); }
TEST(SubsetLayout, KernFormat2InAppleHeaderFollowsTheNumbering) { check_kern(true, true); }

TEST(SubsetLayout, KernFormat3InAppleHeaderFollowsTheNumbering) { check_kern(true, false, true); }

TEST(SubsetLayout, KernFormat1InTheMicrosoftHeaderFollowsTheNumbering) { check_kern1(false); }
TEST(SubsetLayout, KernFormat1InAppleHeaderFollowsTheNumbering) { check_kern1(true); }

namespace {

/**
 * A format 3 body whose arrays cover glyphs 0..2 only, so every other glyph is in class 0:
 * two values (0 and -55), two classes each way, left glyph 1 in left class 1 and right glyph
 * 2 in right class 1, and the matrix [0][0] = value 1, [0][1] = index 7 (past the values),
 * [1][0] = value 0, [1][1] = value 1. Two bytes follow the matrix that an index 7 would
 * read as a value (-200) if it were not bounded.
 */
std::vector<uint8_t> kern3_short_body() {
  std::vector<uint8_t> b;
  put_u16(b, 3);
  b.insert(b.end(), {2, 2, 2, 0});
  put_s16(b, 0);
  put_s16(b, -55);
  b.insert(b.end(), {0, 1, 0});
  b.insert(b.end(), {0, 0, 1});
  b.insert(b.end(), {1, 7, 0, 1});
  put_s16(b, -200);
  return b;
}

/** The two advances of the pair of glyphs a and c (glyph n is the character kFirstChar + n - 1). */
using Pair = std::pair<int64_t, int64_t>;

Pair pair_advances(const Font & f, uint32_t a, uint32_t c) {
  const Shaped s = shape(f.face, {kFirstChar + a - 1, kFirstChar + c - 1});
  EXPECT_EQ(s.size(), 2u);
  return s.size() == 2 ? Pair(s[0][2], s[1][2]) : Pair(0, 0);
}

}  // namespace

TEST(SubsetLayout, KernFormat3ReadsGlyphsPastItsClassArraysAsClassZero) {
  // The numbers are what HarfBuzz 10.2.0 gives for this table (tools/oracle/kerx_random_diff.py
  // --table kern --apple holds the reading to it over random tables): a value of -55 is split
  // -28 and -27 between the pair, and every glyph has an advance of 500.
  const auto kern = kern_table(true, {{3, kern3_short_body()}});
  Font src;
  ASSERT_EQ(src.open(glyph_font(8, {{GFNT_TAG('k', 'e', 'r', 'n'), kern}})), GFNT_OK);
  const auto kerned = Pair(472, 473);
  const auto plain = Pair(500, 500);
  EXPECT_EQ(pair_advances(src, 5, 6), kerned) << "class 0 against class 0, both past the arrays";
  EXPECT_EQ(pair_advances(src, 1, 2), kerned) << "class 1 against class 1, both in the arrays";
  EXPECT_EQ(pair_advances(src, 1, 5), plain) << "[1][0] holds value 0";
  EXPECT_EQ(pair_advances(src, 5, 2), plain) << "[0][1] names a value that does not exist";
  Subset sub;
  make_subset(sub, src, {kFirstChar, kFirstChar + 1, kFirstChar + 4, kFirstChar + 5});
  ASSERT_EQ(sub.result, GFNT_OK) << (sub.error.message ? sub.error.message : "");
  for (uint32_t a : {1u, 2u, 5u, 6u}) {
    for (uint32_t c : {1u, 2u, 5u, 6u}) {
      expect_same(src, sub, {kFirstChar + a - 1, kFirstChar + c - 1},
          "past the arrays " + std::to_string(a) + "," + std::to_string(c));
    }
  }
}

TEST(SubsetLayout, KernFormat3IsReadBehindTheMicrosoftHeaderToo) {
  // HarfBuzz 10.2.0 kerns the same pairs by the same table whichever header carries it.
  const auto kern = kern_table(false, {{3, kern3_short_body()}});
  Font src;
  ASSERT_EQ(src.open(glyph_font(8, {{GFNT_TAG('k', 'e', 'r', 'n'), kern}})), GFNT_OK);
  EXPECT_EQ(pair_advances(src, 5, 6), Pair(472, 473));
  EXPECT_EQ(pair_advances(src, 1, 2), Pair(472, 473));
  EXPECT_EQ(pair_advances(src, 1, 5), Pair(500, 500));
  EXPECT_EQ(pair_advances(src, 5, 2), Pair(500, 500));
}

TEST(SubsetLayout, KernFormat3InTheMicrosoftHeaderFollowsTheNumbering) { check_kern(false, false, true); }

TEST(SubsetLayout, AKernSubtableThatVariesWithTheDesignSpaceIsNotApplied) {
  // HarfBuzz skips an Apple subtable with the variation bit; so does the shaper, and the
  // subset of it keeps shaping the same.
  const auto kern = kern_table(true, {{0x2000 | 0, kern0_body({{1, 4, -30}})}});
  Font src;
  ASSERT_EQ(src.open(glyph_font(8, {{GFNT_TAG('k', 'e', 'r', 'n'), kern}})), GFNT_OK);
  const Shaped s = shape(src.face, {kFirstChar, kFirstChar + 3});
  ASSERT_EQ(s.size(), 2u);
  EXPECT_EQ(s[0][2], 500);
}

TEST(SubsetLayout, AFormatOneKernSubtableWhoseClassArrayIsOutsideItIsCorrupt) {
  auto body = kern1_body();
  body[2] = 0x7F;                       // The class array is said to start far past the end.
  const auto kern = kern_table(false, {{1, body}});
  Font src;
  ASSERT_EQ(src.open(glyph_font(8, {{GFNT_TAG('k', 'e', 'r', 'n'), kern}})), GFNT_OK);
  Subset refused;
  make_subset(refused, src, {kFirstChar, kFirstChar + 3});
  EXPECT_EQ(refused.result, GFNT_ERR_CORRUPT);
}

TEST(SubsetLayout, AKernSubtableOfAnotherFormatIsRefused) {
  const auto kern = kern_table(false, {{4, kern0_body({{1, 4, -30}})}});
  Font src;
  ASSERT_EQ(src.open(glyph_font(8, {{GFNT_TAG('k', 'e', 'r', 'n'), kern}})), GFNT_OK);
  Subset refused;
  make_subset(refused, src, {kFirstChar, kFirstChar + 3});
  EXPECT_EQ(refused.result, GFNT_ERR_UNSUPPORTED);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

// --- GDEF --------------------------------------------------------------------

namespace {

void put_all(std::vector<uint8_t> & out, std::initializer_list<uint16_t> words) {
  for (uint16_t w : words) {
    put_u16(out, w);
  }
}

/**
 * A GDEF 1.2 with every list a subset has to renumber. Glyphs 3, 5 and 7 are
 * ligatures with carets in each of the three formats; 4 and 6 are marks; 3 and
 * 7 have attachment points; the two mark sets hold {4} and {6}.
 */
std::vector<uint8_t> full_gdef() {
  std::vector<uint8_t> classes;
  put_all(classes, {1, 3, 5, /* 3..7 */ 2, 3, 2, 3, 2});
  std::vector<uint8_t> attach;
  put_all(attach, {6, 2, 14, 18});          // coverage, two point lists
  const std::vector<uint8_t> attach_cov = coverage1({3, 7});
  // Coverage sits after both point lists: 8 bytes of header, then them.
  attach.clear();
  put_all(attach, {18, 2, 8, 12, /* at 8 */ 1, 11, /* at 12 */ 2, 21, 22});
  attach.insert(attach.end(), attach_cov.begin(), attach_cov.end());

  // LigCaretList: header (coverage, count, three LigGlyph offsets), then each
  // LigGlyph with its carets, then the coverage.
  std::vector<std::vector<uint8_t>> ligs;
  // Glyph 3: one caret by coordinate.
  std::vector<uint8_t> a;
  put_all(a, {1, 4, 1, 250});
  // Glyph 5: two carets, by coordinate and by outline point.
  std::vector<uint8_t> b;
  put_all(b, {2, 6, 10, 1, 100, 2, 4});
  // Glyph 7: one caret with a hinting device table: +2 at 12 ppem, -1 at 13.
  std::vector<uint8_t> c;
  put_all(c, {1, 4, 3, 300, 6, 12, 13, 2});
  put_u16(c, 0x2F00);                       // 4-bit deltas: 2, -1
  ligs = {a, b, c};
  std::vector<uint8_t> carets;
  size_t at = 4 + 2 * ligs.size();
  std::vector<uint16_t> offsets;
  for (const auto & l : ligs) {
    offsets.push_back(static_cast<uint16_t>(at));
    at += l.size();
  }
  put_all(carets, {static_cast<uint16_t>(at), 3});
  for (uint16_t o : offsets) {
    put_u16(carets, o);
  }
  for (const auto & l : ligs) {
    carets.insert(carets.end(), l.begin(), l.end());
  }
  const std::vector<uint8_t> caret_cov = coverage1({3, 5, 7});
  carets.insert(carets.end(), caret_cov.begin(), caret_cov.end());

  std::vector<uint8_t> mark_classes;
  put_all(mark_classes, {1, 4, 3, 1, 0, 2});
  std::vector<uint8_t> sets;
  put_all(sets, {1, 2, 0, 12, 0, 18});
  for (uint16_t g : {4, 6}) {
    const std::vector<uint8_t> cov = coverage1({g});
    sets.insert(sets.end(), cov.begin(), cov.end());
  }

  std::vector<uint8_t> out;
  const size_t header = 14;
  const size_t at_attach = header + classes.size();
  const size_t at_carets = at_attach + attach.size();
  const size_t at_marks = at_carets + carets.size();
  const size_t at_sets = at_marks + mark_classes.size();
  put_all(out, {1, 2, static_cast<uint16_t>(header),
      static_cast<uint16_t>(at_attach), static_cast<uint16_t>(at_carets),
      static_cast<uint16_t>(at_marks), static_cast<uint16_t>(at_sets)});
  for (const auto * part : {&classes, &attach, &carets, &mark_classes, &sets}) {
    out.insert(out.end(), part->begin(), part->end());
  }
  return out;
}

std::vector<int32_t> carets_of(const GFNT_Face * face, uint32_t glyph, uint32_t ppem) {
  std::vector<int32_t> out(8);
  out.resize(gfnt_face_ligature_carets(face, glyph, 0, nullptr, ppem, out.data(), out.size()));
  return out;
}

/** The glyphs of a format 1 or 2 coverage table at @p at. */
std::vector<uint16_t> covered(const std::vector<uint8_t> & t, size_t at) {
  std::vector<uint16_t> out;
  const uint16_t format = u16_at(t, at);
  const uint16_t n = u16_at(t, at + 2);
  for (uint16_t i = 0; i < n; ++i) {
    if (format == 1) {
      out.push_back(u16_at(t, at + 4 + 2 * i));
    } else {
      for (uint16_t g = u16_at(t, at + 4 + 6 * i); g <= u16_at(t, at + 6 + 6 * i); ++g) {
        out.push_back(g);
      }
    }
  }
  return out;
}

/** The class a format 1 or 2 class definition at @p at gives @p glyph. */
uint16_t class_of(const std::vector<uint8_t> & t, size_t at, uint16_t glyph) {
  if (u16_at(t, at) == 1) {
    const uint16_t first = u16_at(t, at + 2);
    const uint16_t n = u16_at(t, at + 4);
    return glyph >= first && glyph < first + n ? u16_at(t, at + 6 + 2 * (glyph - first)) : 0;
  }
  for (uint16_t i = 0; i < u16_at(t, at + 2); ++i) {
    const size_t r = at + 4 + 6 * i;
    if (glyph >= u16_at(t, r) && glyph <= u16_at(t, r + 2)) {
      return u16_at(t, r + 4);
    }
  }
  return 0;
}

}  // namespace

TEST(SubsetLayout, TheGdefListsFollowTheNumbering) {
  Font src;
  ASSERT_EQ(src.open(glyph_font(10, {{GFNT_TAG('G', 'D', 'E', 'F'), full_gdef()}})), GFNT_OK);
  // The source says what was written into it, or the comparison proves nothing.
  ASSERT_EQ(carets_of(src.face, 3, 0), (std::vector<int32_t>{250}));
  // The second caret names an outline point, and these glyphs have no outline,
  // so only the first is reported.
  ASSERT_EQ(carets_of(src.face, 5, 0), (std::vector<int32_t>{100}));
  ASSERT_EQ(carets_of(src.face, 7, 12), (std::vector<int32_t>{300 + 2 * 1000 / 12}));

  // Keep .notdef and glyphs 4, 5, 6, 7: glyph 3 goes, and its entries with it.
  Subset sub;
  make_subset(sub, src, {kFirstChar + 3, kFirstChar + 4, kFirstChar + 5, kFirstChar + 6});
  ASSERT_EQ(sub.result, GFNT_OK) << sub.error.message;
  ASSERT_EQ(sub.map.count, 5u);
  auto now = [&](uint32_t old) {
    for (uint16_t g = 0; g < sub.map.count; ++g) {
      if (sub.map.old_of_new[g] == old) {
        return g;
      }
    }
    ADD_FAILURE() << "glyph " << old << " was dropped";
    return uint16_t{0xFFFF};
  };

  for (uint32_t old : {5u, 7u}) {
    for (uint32_t ppem : {0u, 12u, 13u}) {
      EXPECT_EQ(carets_of(sub.font.face, now(old), ppem), carets_of(src.face, old, ppem))
          << old << " at " << ppem;
    }
  }
  EXPECT_TRUE(carets_of(sub.font.face, now(4), 0).empty());

  const std::vector<uint8_t> gdef = table_of(sub.font, "GDEF");
  ASSERT_EQ(u16_at(gdef, 2), 2u) << "a font with mark sets is version 1.2";
  const size_t classes = u16_at(gdef, 4);
  EXPECT_EQ(class_of(gdef, classes, now(4)), 3u);
  EXPECT_EQ(class_of(gdef, classes, now(5)), 2u);
  EXPECT_EQ(class_of(gdef, classes, now(7)), 2u);
  const size_t attach = u16_at(gdef, 6);
  EXPECT_EQ(covered(gdef, attach + u16_at(gdef, attach)), (std::vector<uint16_t>{now(7)}));
  const size_t points = attach + u16_at(gdef, attach + 4);
  EXPECT_EQ(u16_at(gdef, points), 2u);
  EXPECT_EQ(u16_at(gdef, points + 2), 21u);
  EXPECT_EQ(u16_at(gdef, points + 4), 22u);
  const size_t marks = u16_at(gdef, 10);
  EXPECT_EQ(class_of(gdef, marks, now(4)), 1u);
  EXPECT_EQ(class_of(gdef, marks, now(6)), 2u);
  const size_t sets = u16_at(gdef, 12);
  ASSERT_EQ(u16_at(gdef, sets + 2), 2u) << "lookups name a set by its place";
  EXPECT_EQ(covered(gdef, sets + u16_at(gdef, sets + 6)), (std::vector<uint16_t>{now(4)}));
  EXPECT_EQ(covered(gdef, sets + u16_at(gdef, sets + 10)), (std::vector<uint16_t>{now(6)}));

  // A set whose glyphs are all gone keeps its place, empty; lists with nothing
  // left are dropped.
  Subset bare;
  make_subset(bare, src, {kFirstChar + 3});
  ASSERT_EQ(bare.result, GFNT_OK) << bare.error.message;
  const std::vector<uint8_t> small = table_of(bare.font, "GDEF");
  EXPECT_EQ(u16_at(small, 6), 0u);
  EXPECT_EQ(u16_at(small, 8), 0u);
  const size_t left = u16_at(small, 12);
  ASSERT_EQ(u16_at(small, left + 2), 2u);
  EXPECT_TRUE(covered(small, left + u16_at(small, left + 10)).empty());
}

// --- every fixture's runs, in a subset cut to them ----------------------------------

namespace {

struct TextRun {
  GFNT_Tag script = 0;
  std::vector<uint32_t> text;
  std::string line;
};

GFNT_Tag tag_or_none(const std::string & s) {
  if (s.empty() || s == "-") {
    return 0;
  }
  const std::string t = (s + "   ").substr(0, 4);
  return GFNT_TAG(t[0], t[1], t[2], t[3]);
}

Shaped shape_run(const GFNT_Face * face, const TextRun & run) {
  GFNT_ShapeOptions options{};
  options.script = run.script;
  options.direction = gfnt_shape_script_direction(run.script
      ? run.script : gfnt_shape_script_of(run.text.data(), run.text.size()));
  GFNT_ShapedRun shaped{};
  Shaped out;
  EXPECT_EQ(gfnt_face_shape(face, run.text.data(), run.text.size(), &options,
      nullptr, &shaped, nullptr), GFNT_OK) << run.line;
  for (size_t i = 0; i < shaped.count; ++i) {
    const GFNT_ShapedGlyph & g = shaped.glyphs[i];
    out.push_back({g.glyph, g.cluster, g.x_advance, g.y_advance, g.x_offset, g.y_offset});
  }
  gfnt_shaped_run_free(&shaped);
  return out;
}

/** `[gid=cluster@x,y+advance|...]`, as hb-shape writes a run. */
Shaped parse_glyphs(const std::string & text) {
  Shaped out;
  std::stringstream items(text.substr(1, text.size() - 2));
  std::string item;
  while (std::getline(items, item, '|')) {
    const size_t eq = item.find('=');
    const size_t at = item.find('@');
    const size_t plus = item.find('+');
    int x = 0, y = 0;
    if (at != std::string::npos) {
      EXPECT_EQ(sscanf(item.c_str() + at, "@%d,%d", &x, &y), 2) << text;
    }
    out.push_back({std::stoi(item.substr(0, eq)), std::stoi(item.substr(eq + 1)),
        std::stoi(item.substr(plus + 1)), 0, x, y});
  }
  return out;
}

/**
 * Every run of @p name in tests/data/golden/subset-shape.txt: subset for the
 * run's own characters, it has to shape to what HarfBuzz shapes the subset
 * hb-subset made for them to. That is not always what the whole font gives.
 */
void check_runs_in_subsets(const std::string & name) {
  Font src;
  std::ifstream in(gfnttest::data("fonts/" + name + ".ttf"), std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)),
      std::istreambuf_iterator<char>());
  ASSERT_EQ(src.open(bytes), GFNT_OK) << name;
  std::ifstream golden(gfnttest::data("golden/subset-shape.txt"));
  std::string line;
  size_t seen = 0, wrong = 0;
  while (std::getline(golden, line) && wrong < 5) {
    std::stringstream cells(line);
    std::string font, script, chars, glyphs;
    if (!std::getline(cells, font, '\t') || font != name) {
      continue;
    }
    std::getline(cells, script, '\t');
    std::getline(cells, chars, '\t');
    std::getline(cells, glyphs, '\t');
    ++seen;
    TextRun run;
    run.line = line;
    run.script = tag_or_none(script);
    std::stringstream points(chars);
    std::string hex;
    while (std::getline(points, hex, ',')) {
      run.text.push_back(static_cast<uint32_t>(std::stoul(hex, nullptr, 16)));
    }
    std::vector<uint32_t> wanted = run.text;
    std::sort(wanted.begin(), wanted.end());
    wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());
    Subset sub;
    make_subset(sub, src, wanted);
    ASSERT_EQ(sub.result, GFNT_OK) << name << ": " << sub.error.message;
    Shaped got = shape_run(sub.font.face, run);
    for (auto & g : got) {
      if (g[0] >= 0 && static_cast<size_t>(g[0]) < sub.map.count) {
        g[0] = sub.map.old_of_new[g[0]];
      }
    }
    if (got != parse_glyphs(glyphs)) {
      ++wrong;
      ADD_FAILURE() << line;
    }
  }
  EXPECT_GT(seen, 0u) << name;
}

}  // namespace

TEST(SubsetLayout, TheGsubRunsShapeAsInHarfBuzzsSubset) {
  check_runs_in_subsets("layout-gsub");
}
TEST(SubsetLayout, TheGposRunsShapeAsInHarfBuzzsSubset) {
  check_runs_in_subsets("layout-gpos");
}
TEST(SubsetLayout, TheIndicRunsShapeAsInHarfBuzzsSubset) {
  check_runs_in_subsets("shaper-indic");
}
TEST(SubsetLayout, TheOldIndicRunsShapeAsInHarfBuzzsSubset) {
  check_runs_in_subsets("shaper-indic-old");
}
TEST(SubsetLayout, TheUniversalRunsShapeAsInHarfBuzzsSubset) {
  check_runs_in_subsets("shaper-use");
}

/**
 * A subset has the characters asked for and no others a shaper may want: the
 * Bengali shaper composes YA and NUKTA into U+09DF, so a subset cut to the two
 * draws them apart, and one that was also asked for U+09DF draws the whole
 * font's glyph.
 */
TEST(SubsetLayout, AComposedCharacterTheTextDoesNotNameHasToBeAskedFor) {
  Font src;
  std::ifstream in(gfnttest::data("fonts/shaper-indic.ttf"), std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)),
      std::istreambuf_iterator<char>());
  ASSERT_EQ(src.open(bytes), GFNT_OK);
  TextRun run;
  run.script = GFNT_TAG('b', 'e', 'n', 'g');
  run.text = {0x09AF, 0x09BC};
  const Shaped whole = shape_run(src.face, run);
  ASSERT_EQ(whole.size(), 1u);
  for (bool with_composed : {false, true}) {
    std::vector<uint32_t> chars = run.text;
    if (with_composed) {
      chars.push_back(0x09DF);
    }
    Subset sub;
    make_subset(sub, src, chars);
    ASSERT_EQ(sub.result, GFNT_OK) << sub.error.message;
    EXPECT_EQ(shape_run(sub.font.face, run).size(), with_composed ? 1u : 2u);
  }
}
