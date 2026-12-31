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
 * Small fonts that ask the writers, the shaper, the hinter and the font scan
 * for a great deal of work, and text and strikes they once got wrong.
 *
 * The tests of work have no clock. Before the budgets they cover, each took from
 * ten seconds to longer than anybody waited, or gigabytes.
 */

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include <ghoti.io/cutil/dir.h>
#include <ghoti.io/font/bitmap.h>
#include <ghoti.io/font/blob.h>
#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/discover.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/hint.h>
#include <ghoti.io/font/match.h>
#include <ghoti.io/font/outline.h>
#include <ghoti.io/font/raster.h>
#include <ghoti.io/font/shape.h>
#include <ghoti.io/font/write.h>

#include "failing_allocator.h"

extern "C" {
#include "../../src/bitmap/eblc.h"
}

#include "sfnt_builder.h"
#include "test_helpers.h"

namespace {

using namespace gfnttest;
using Bytes = std::vector<uint8_t>;

constexpr GFNT_Tag tag(const char (&s)[5]) {
  return GFNT_TAG((uint8_t)s[0], (uint8_t)s[1], (uint8_t)s[2], (uint8_t)s[3]);
}

Bytes read_file(const std::filesystem::path & path) {
  std::ifstream in(path, std::ios::binary);
  return Bytes(std::istreambuf_iterator<char>(in), {});
}

Bytes bytes_of(const std::string & s) {
  return Bytes(s.begin(), s.end());
}

struct Font {
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;
  GFNT_Error error{};
  GFNT_Result result;

  explicit Font(const Bytes & b) {
    result = gfnt_blob_create_memory(b.data(), b.size(), GFNT_BLOB_COPY, nullptr,
        nullptr, &blob, &error);
    if (result == GFNT_OK) {
      result = gfnt_face_load(blob, 0, nullptr, nullptr, &face, &error);
    }
    EXPECT_EQ(result, GFNT_OK) << error.message;
  }
  Font(const Font &) = delete;
  Font & operator=(const Font &) = delete;
  ~Font() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }

  /** A subset for `A`, and for every glyph when @p all. */
  GFNT_Result subset(Bytes * out = nullptr, bool all = false,
      const GFNT_Allocator * allocator = nullptr, const char * family = nullptr,
      bool retain = false) {
    GFNT_SubsetOptions options;
    GFNT_Blob * made = nullptr;
    const uint32_t a = 'A';
    std::vector<uint32_t> glyphs;
    size_t count = 0;

    gfnt_subset_options_init(&options);
    options.codepoints = &a;
    options.codepoint_count = 1;
    options.family_name = family;
    options.retain_gids = retain;
    if (all) {
      gfnt_face_num_glyphs(face, &count, nullptr);
      for (uint32_t g = 0; g < count; ++g) {
        glyphs.push_back(g);
      }
      options.glyphs = glyphs.data();
      options.glyph_count = glyphs.size();
    }
    const GFNT_Result r = gfnt_subset(face, &options, nullptr, allocator, &made, &error);
    if (r == GFNT_OK && out) {
      out->assign(gfnt_blob_data(made), gfnt_blob_data(made) + gfnt_blob_size(made));
    }
    gfnt_blob_destroy(made);
    return r;
  }

  GFNT_Result write(GFNT_BitmapFormat format, Bytes * out) {
    GFNT_Blob * made = nullptr;
    const GFNT_Result r = gfnt_write_bitmap_font(face, 0, format, nullptr, nullptr,
        &made, &error);
    if (r == GFNT_OK) {
      out->assign(gfnt_blob_data(made), gfnt_blob_data(made) + gfnt_blob_size(made));
    }
    gfnt_blob_destroy(made);
    return r;
  }

  std::vector<GFNT_ShapedGlyph> shape(const std::vector<uint32_t> & text,
      GFNT_Direction direction = GFNT_DIRECTION_LTR) {
    GFNT_ShapeOptions options{};
    GFNT_ShapedRun run{};
    std::vector<GFNT_ShapedGlyph> out;

    options.direction = direction;
    EXPECT_EQ(gfnt_face_shape(face, text.data(), text.size(), &options, nullptr, &run, &error),
        GFNT_OK) << error.message;
    out.assign(run.glyphs, run.glyphs + run.count);
    gfnt_shaped_run_free(&run);
    return out;
  }
};

/** A font of @p count empty glyphs, `A` the last of them, and @p extra tables. */
Bytes empty_glyphs(size_t count, std::vector<Table> extra) {
  std::vector<Table> tables{
      {tag("cmap"), build_cmap({{3, 10,
          build_cmap_format12({{'A', 'A', (uint32_t)(count - 1)}})}})},
      {tag("glyf"), Bytes(4, 0)},
      {tag("head"), build_head(1000, 0)},
      {tag("hhea"), build_hhea(800, -200, 0, 1)},
      {tag("hmtx"), build_hmtx({{500, 0}}, std::vector<int16_t>(count - 1, 0))},
      {tag("loca"), Bytes((count + 1) * 2, 0)},
      {tag("maxp"), build_maxp((uint16_t)count)}};
  for (auto & table : extra) {
    tables.push_back(table);
  }
  std::sort(tables.begin(), tables.end(),
      [](const Table & a, const Table & b) { return a.tag < b.tag; });
  return build_sfnt(0x00010000, tables);
}

void put(Bytes & out, std::initializer_list<int> words) {
  for (int w : words) {
    put_u16(out, (uint16_t)w);
  }
}

void put_u24(Bytes & out, size_t value) {
  put_u8(out, (uint8_t)(value >> 16));
  put_u16(out, (uint16_t)value);
}

/** A `GSUB` whose one feature calls lookups 0 to @p lookups - 1; the list comes next. */
Bytes gsub_head(size_t lookups) {
  Bytes t;
  put_u32(t, 0x00010000);
  put(t, {10, 30, 0});
  put(t, {1});
  put_u32(t, tag("DFLT"));
  put(t, {8, 4, 0, 0, 0xFFFF, 1, 0});
  put(t, {1});
  put_u32(t, tag("liga"));
  put(t, {8, 0, (int)lookups});
  for (size_t i = 0; i < lookups; ++i) {
    put_u16(t, (uint16_t)i);
  }
  patch_u16(t, 8, (uint16_t)t.size());
  return t;
}

/* --- subsetting ------------------------------------------------------------ */

TEST(Bounded, AConditionTreeThatSharesItsBranchesIsNotWrittenOut) {
  // Eight levels of "and", each naming the next one five times: 5^8 conditions.
  const int width = 5;
  Bytes t;
  put_u32(t, 0x00010001);
  put(t, {14, 34, 36, 0, 38});
  put(t, {1});
  put_u32(t, tag("DFLT"));
  put(t, {8, 4, 0, 0, 0xFFFF, 0, 0, 0});
  t.resize(38);
  put_u32(t, 0x00010000);
  put_u32(t, 1);
  put_u32(t, 16);
  put_u32(t, 0);
  put(t, {1});
  put_u32(t, 6);
  for (int level = 0; level < 8; ++level) {
    put_u16(t, 3);
    put_u8(t, width);
    for (int i = 0; i < width; ++i) {
      put_u24(t, 3 + 3 * width);
    }
  }
  put(t, {1, 0, 0xC000, 0x4000});
  Font font(empty_glyphs(3, {{tag("GSUB"), t}}));
  EXPECT_EQ(font.subset(), GFNT_ERR_LIMIT) << font.error.message;
}

TEST(Bounded, ARuleNamedManyTimesByOneSetIsNotCopiedEachTime) {
  // 15,000 references to one rule of 15,000 glyphs.
  const int rules = 15000;
  const int glyphs = 15000;
  Bytes t = gsub_head(1);
  put(t, {1, 4, 5, 0, 1, 8});
  put(t, {2, 10, 16, 1, 20, 1, 1, 2, 2, 0});
  put(t, {rules});
  for (int i = 0; i < rules; ++i) {
    put_u16(t, (uint16_t)(2 + 2 * rules));
  }
  put(t, {glyphs, 0});
  t.resize(t.size() + 2 * (glyphs - 1));
  Font font(empty_glyphs(3, {{tag("GSUB"), t}}));
  EXPECT_EQ(font.subset(), GFNT_ERR_LIMIT) << font.error.message;
}

TEST(Bounded, AClosureThatAddsOneGlyphARoundStops) {
  // Each glyph becomes the one before it, over 8,000 of them, in 200 lookups.
  const int count = 8000;
  const int lookups = 200;
  Bytes t = gsub_head(lookups);
  put(t, {lookups, 2 + 2 * lookups});
  for (int i = 1; i < lookups; ++i) {
    put_u16(t, (uint16_t)(2 + 2 * lookups + 24));
  }
  for (int delta : {-1, 0}) {
    put(t, {1, 0, 1, 8, 1, 6, delta, 2, 1, 1, count - 1, 0});
  }
  Font font(empty_glyphs(count, {{tag("GSUB"), t}}));
  EXPECT_EQ(font.subset(), GFNT_ERR_LIMIT) << font.error.message;
}

TEST(Bounded, AVariationStoreOfRowsThatTakeNoBytesIsRefused) {
  const size_t sets = 5000;   // one ItemVariationData of 65,535 empty rows, 5,000 times
  Bytes hvar;
  put_u32(hvar, 0x00010000);
  put_u32(hvar, 20);
  for (int i = 0; i < 3; ++i) {
    put_u32(hvar, 0);
  }
  put(hvar, {1});
  put_u32(hvar, (uint32_t)(8 + 4 * sets));
  put_u16(hvar, (uint16_t)sets);
  for (size_t i = 0; i < sets; ++i) {
    put_u32(hvar, (uint32_t)(8 + 4 * sets + 4));
  }
  put(hvar, {1, 0, 0xFFFF, 0, 0});
  Bytes fvar;
  put_u32(fvar, 0x00010000);
  put(fvar, {16, 2, 1, 20, 0, 8});
  put_u32(fvar, tag("wght"));
  put_u32(fvar, 100 << 16);
  put_u32(fvar, 400 << 16);
  put_u32(fvar, 900 << 16);
  put(fvar, {0, 256});
  Font font(empty_glyphs(3, {{tag("HVAR"), hvar}, {tag("fvar"), fvar}}));
  EXPECT_EQ(font.subset(), GFNT_ERR_CORRUPT) << font.error.message;
}

/** A `COLR` whose @p layers squared layers all paint with one gradient of @p stops. */
Bytes shared_gradient(size_t glyph, int layers, int stops, size_t clips = 0) {
  Bytes t;
  const uint32_t paints = (uint32_t)(44 + 4 + 8 * layers);
  put(t, {1, 0});
  put_u32(t, 0);
  put_u32(t, 0);
  put_u16(t, 0);
  put_u32(t, 34);
  put_u32(t, 44);
  for (int i = 0; i < 3; ++i) {
    put_u32(t, 0);
  }
  put_u32(t, 1);
  put_u16(t, (uint16_t)glyph);
  put_u32(t, paints - 34);
  put_u32(t, (uint32_t)(2 * layers));
  for (uint32_t at : {paints + 6 - 44, paints + 12 - 44}) {
    for (int i = 0; i < layers; ++i) {
      put_u32(t, at);
    }
  }
  for (int first : {0, layers}) {
    put_u8(t, 1);
    put_u8(t, (uint8_t)layers);
    put_u32(t, (uint32_t)first);
  }
  put_u8(t, 4);
  put_u24(t, 16);
  put(t, {0, 10, 20, 30, 40, 50});
  put_u8(t, 0);
  put_u16(t, (uint16_t)stops);
  for (int i = 0; i < stops; ++i) {
    put(t, {i * 16384 / stops, 0, 0x4000});
  }
  if (clips) {
    patch_u32(t, 22, (uint32_t)t.size());
    put_u8(t, 1);
    put_u32(t, (uint32_t)clips);
    for (size_t i = 0; i < clips; ++i) {
      put(t, {0, 65534});
      put_u24(t, 5 + 7 * clips);
    }
    put_u8(t, 1);
    put(t, {0, 0, 100, 100});
  }
  return t;
}

TEST(Bounded, AColorLineThatPaintsShareIsWrittenOnce) {
  // 1,600 paints and one line of 18,003 bytes, which was 28.8 megabytes.
  Font font(empty_glyphs(100, {{tag("COLR"), shared_gradient(99, 40, 3000)}}));
  Bytes out;
  ASSERT_EQ(font.subset(&out), GFNT_OK) << font.error.message;
  EXPECT_LT(out.size(), 100000u);
  Font again(out);
  Bytes twice;
  EXPECT_EQ(again.subset(&twice), GFNT_OK) << again.error.message;
  EXPECT_EQ(twice.size(), out.size());
}

TEST(Bounded, LayersAndClipsThatOverlapAreCounted) {
  const int count = 8000;
  Bytes t;
  put(t, {0, count});
  put_u32(t, 14);
  put_u32(t, 14 + 6 * count);
  put(t, {count});
  for (int i = 0; i < count; ++i) {
    put(t, {i, 0, count});
  }
  t.resize(t.size() + 4 * count);
  Font layers(empty_glyphs(count, {{tag("COLR"), t}}));
  EXPECT_EQ(layers.subset(nullptr, true), GFNT_ERR_LIMIT) << layers.error.message;

  Font clips(empty_glyphs(65535,
      {{tag("COLR"), shared_gradient(65534, 1, 1, 40000)}}));
  EXPECT_EQ(clips.subset(), GFNT_ERR_LIMIT) << clips.error.message;
}

TEST(Bounded, ColrThatRunsOutOfMemorySaysSo) {
  const Bytes input = read_file(data("fonts/color-v1-var.ttf"));
  size_t requests;
  {
    FailingAllocator all((size_t)-1);
    Font font(input);
    ASSERT_EQ(font.subset(nullptr, true, all.get()), GFNT_OK) << font.error.message;
    requests = all.requests();
  }
  for (size_t at = 0; at < requests; ++at) {
    FailingAllocator one(at);
    Font font(input);
    EXPECT_EQ(font.subset(nullptr, true, one.get()), GFNT_ERR_OOM) << at;
    EXPECT_EQ(one.live(), 0u) << at;
  }
}

TEST(Bounded, AnInstanceThatCannotReadItsNameForMemoryFails) {
  const Bytes input = read_file(data("fonts/variable-cff2.otf"));
  GFNT_F2Dot14 at = 8000;
  GFNT_Variation variation{};
  size_t requests = 1;

  variation.coords = &at;
  variation.count = 1;
  for (size_t i = 0; i <= requests; ++i) {
    // The first round refuses nothing and counts.
    FailingAllocator one(i == 0 ? (size_t)-1 : i - 1);
    Font font(input);
    GFNT_Blob * made = nullptr;
    EXPECT_EQ(gfnt_write_instance(font.face, &variation, nullptr, one.get(), &made, nullptr),
        i == 0 ? GFNT_OK : GFNT_ERR_OOM) << i;
    gfnt_blob_destroy(made);
    if (i == 0) {
      requests = one.requests();
    }
  }
}

/** @p table of the font in @p file, or nothing. */
Bytes table_of(const Bytes & file, const char (&name)[5]) {
  Font font(file);
  const uint8_t * bytes = nullptr;
  size_t length = 0;
  if (gfnt_face_table_data(font.face, tag(name), &bytes, &length) != GFNT_OK) {
    return {};
  }
  return Bytes(bytes, bytes + length);
}

uint32_t be16(const Bytes & b, size_t at) {
  return (uint32_t)b.at(at) << 8 | b.at(at + 1);
}

/** {platform, language, id, string} for each record of a `name`. */
struct Name {
  uint32_t platform;
  uint32_t id;
  std::string text;
};

std::vector<Name> names_of(const Bytes & t) {
  std::vector<Name> out;
  for (size_t i = 0; i < be16(t, 2); ++i) {
    const size_t r = 6 + 12 * i;
    const size_t at = be16(t, 4) + be16(t, r + 10);
    out.push_back({be16(t, r), be16(t, r + 6),
        std::string(t.begin() + (ptrdiff_t)at, t.begin() + (ptrdiff_t)(at + be16(t, r + 8)))});
  }
  return out;
}

TEST(Bounded, LanguageTagsPastTheNameTableAreNotRead) {
  Bytes name;
  put(name, {1, 1, 20, 3, 1, 0x409, 2, 0, 0, 0xFFFF});
  Font font(empty_glyphs(3, {{tag("name"), name}}));
  Bytes out;
  ASSERT_EQ(font.subset(&out, false, nullptr, "New"), GFNT_OK) << font.error.message;
  const Bytes made = table_of(out, "name");
  // No tags, and the strings after the count of them.
  EXPECT_EQ(be16(made, 6 + 12 * be16(made, 2)), 0u);
  EXPECT_EQ(be16(made, 4), 8 + 12 * be16(made, 2));
}

TEST(Bounded, RenamingKeepsStringsSharedAndCountsRecords) {
  Bytes shared;
  put(shared, {0, 300, 6 + 12 * 300});
  for (int i = 0; i < 300; ++i) {
    put(shared, {3, 1, 0x409, 256 + i, 300, 0});
  }
  shared.resize(shared.size() + 300, 'a');
  Font font(empty_glyphs(3, {{tag("name"), shared}}));
  Bytes out;
  ASSERT_EQ(font.subset(&out, false, nullptr, "New"), GFNT_OK) << font.error.message;
  const Bytes made = table_of(out, "name");
  EXPECT_LT(made.size(), shared.size() + 200);
  size_t kept = 0;
  for (const Name & n : names_of(made)) {
    kept += n.id >= 256 && n.text == std::string(300, 'a');
  }
  EXPECT_EQ(kept, 300u);

  Bytes many;
  put(many, {0, 5460, 0});
  for (int i = 0; i < 5460; ++i) {
    put(many, {3, 1, 0x409, 256 + i, 0, 0});
  }
  Font records(empty_glyphs(3, {{tag("name"), many}}));
  EXPECT_EQ(records.subset(nullptr, false, nullptr, "New"), GFNT_ERR_LIMIT);
}

TEST(Bounded, AStyleNameThatIsNotAsciiIsWrittenInItsEncoding) {
  Bytes mac;
  put(mac, {0, 1, 18, 1, 0, 0, 2, 7, 0});
  for (int c : std::vector<int>{'K', 'r', 0x8A, 'f', 't', 'i', 'g'}) {
    mac.push_back((uint8_t)c);
  }
  Font font(empty_glyphs(3, {{tag("name"), mac}}));
  Bytes out;
  ASSERT_EQ(font.subset(&out, false, nullptr, "New"), GFNT_OK) << font.error.message;
  bool full = false;
  for (const Name & n : names_of(table_of(out, "name"))) {
    full = full || (n.platform == 3 && n.id == 4
        && n.text == std::string("\0N\0e\0w\0 \0K\0r\0\xE4\0f\0t\0i\0g", 22));
  }
  EXPECT_TRUE(full);

  // A Windows style with an accent, in a font that has Macintosh names: none is written wrong.
  Bytes both;
  put(both, {0, 2, 30, 1, 0, 0, 1, 1, 1, 3, 1, 0x409, 2, 4, 0});
  put(both, {0xE9, 'a'});
  Font mixed(empty_glyphs(3, {{tag("name"), both}}));
  ASSERT_EQ(mixed.subset(&out, false, nullptr, "New"), GFNT_OK) << mixed.error.message;
  size_t macs = 0;
  for (const Name & n : names_of(table_of(out, "name"))) {
    if (n.platform == 1) {
      ++macs;
      for (char c : n.text) {
        EXPECT_GT(c, 0) << n.id;
      }
    }
  }
  EXPECT_GT(macs, 0u);
}

TEST(Bounded, AKernSubtableEndsWithItsTable) {
  Bytes kern;
  put_u32(kern, 0x00010000);
  put_u32(kern, 1);
  put_u32(kern, 0x7000000);          // the length of a state machine of 14 bytes
  put(kern, {1, 0});
  put(kern, {4, 10, 10, 10});
  put(kern, {0, 0, 0});
  Font font(empty_glyphs(3, {{tag("kern"), kern}}));
  Bytes out;
  if (font.subset(&out) == GFNT_OK) {
    EXPECT_LT(out.size(), 2000u);
  }
}

TEST(Bounded, KernSubtablesThatShareTheirPairsAreRefused) {
  const int tables = 20000;
  Bytes kern;
  put_u32(kern, 0x00010000);
  put_u32(kern, tables);
  for (int i = 0; i < tables; ++i) {
    put_u32(kern, 10);
    put(kern, {0, 0, 3000});
  }
  kern.resize(kern.size() + 6 * 3002);
  Font font(empty_glyphs(3, {{tag("kern"), kern}}));
  EXPECT_EQ(font.subset(), GFNT_ERR_CORRUPT) << font.error.message;
}

TEST(Bounded, GlyphsThatShareVariationDataAreRefused) {
  const int count = 6000;            // offsets 0, L, 0, L, ... and only the even glyphs kept
  const uint32_t shared = 100000;
  Bytes gvar;
  put(gvar, {1, 0, 1, 0});
  put_u32(gvar, 20);
  put(gvar, {count, 1});
  put_u32(gvar, 20 + 4 * (count + 1));
  for (int i = 0; i <= count; ++i) {
    put_u32(gvar, i % 2 ? shared : 0);
  }
  gvar.resize(gvar.size() + shared);
  Bytes fvar;
  put_u32(fvar, 0x00010000);
  put(fvar, {16, 2, 1, 20, 0, 8});
  put_u32(fvar, tag("wght"));
  put_u32(fvar, 100 << 16);
  put_u32(fvar, 400 << 16);
  put_u32(fvar, 900 << 16);
  put(fvar, {0, 256});
  Font font(empty_glyphs(count, {{tag("fvar"), fvar}, {tag("gvar"), gvar}}));
  GFNT_SubsetOptions options;
  GFNT_Blob * made = nullptr;
  std::vector<uint32_t> even;
  for (uint32_t g = 0; g < (uint32_t)count; g += 2) {
    even.push_back(g);
  }
  gfnt_subset_options_init(&options);
  options.glyphs = even.data();
  options.glyph_count = even.size();
  EXPECT_EQ(gfnt_subset(font.face, &options, nullptr, nullptr, &made, &font.error),
      GFNT_ERR_CORRUPT) << font.error.message;
  gfnt_blob_destroy(made);
}

TEST(Bounded, AnSvgDocumentThatRecordsShareIsWrittenOnce) {
  const int records = 100;
  const std::string document = "<svg>" + std::string(100000, ' ') + "</svg>";
  Bytes svg;
  put_u16(svg, 0);
  put_u32(svg, 10);
  put_u32(svg, 0);
  put_u16(svg, records);
  for (int i = 0; i < records; ++i) {
    put(svg, {i, i});
    put_u32(svg, 2 + 12 * records);
    put_u32(svg, (uint32_t)document.size());
  }
  svg.insert(svg.end(), document.begin(), document.end());
  Font font(empty_glyphs(records, {{tag("SVG "), svg}}));
  Bytes out;
  ASSERT_EQ(font.subset(&out, true, nullptr, nullptr, true), GFNT_OK) << font.error.message;
  EXPECT_EQ(table_of(out, "SVG "), svg);
}

TEST(Bounded, GdefListsThatOverlapStopAtTheirBudget) {
  // 10,000 ligatures share one list of 32,000 carets, and those one caret.
  const int ligatures = 10000;
  const int carets = 32000;
  Bytes gdef;
  put(gdef, {1, 0, 0, 0, 12, 0});
  put(gdef, {4 + 2 * ligatures, ligatures});
  for (int i = 0; i < ligatures; ++i) {
    put_u16(gdef, (uint16_t)(4 + 2 * ligatures + 10));
  }
  put(gdef, {2, 1, 1, ligatures, 0});
  put(gdef, {carets});
  for (int i = 0; i < carets; ++i) {
    put_u16(gdef, (uint16_t)(2 + 2 * carets));
  }
  put(gdef, {1, 500});
  Font font(empty_glyphs(ligatures + 1, {{tag("GDEF"), gdef}}));
  EXPECT_EQ(font.subset(nullptr, true), GFNT_ERR_LIMIT) << font.error.message;
}

/* --- hinting --------------------------------------------------------------- */

struct Hinted {
  GFNT_HintStatus status{};
  GFNT_Result result;

  /** Glyph @p glyph of a font with 65,535 twilight points. */
  Hinted(const std::vector<Bytes> & glyphs, uint32_t glyph, const Bytes & fpgm) {
    Bytes maxp = build_maxp((uint16_t)glyphs.size());
    Bytes glyf;
    Bytes loca;
    bool is_long;
    GFNT_HintContext * context = nullptr;
    GFNT_Outline * outline = nullptr;
    GFNT_F26Dot6 advance;

    for (auto [at, value] : {std::pair<size_t, uint16_t>{14, 2}, {16, 65535}, {18, 4},
             {20, 1}, {24, 65535}}) {
      patch_u16(maxp, at, value);
    }
    build_glyf_and_loca(glyphs, &glyf, &loca, &is_long);
    Font font(build_sfnt(0x00010000, {{tag("cvt "), Bytes(4, 0)}, {tag("fpgm"), fpgm},
        {tag("glyf"), glyf}, {tag("head"), build_head(1000, is_long)},
        {tag("hhea"), build_hhea(800, -200, 0, 1)},
        {tag("hmtx"), build_hmtx({{500, 0}}, std::vector<int16_t>(glyphs.size() - 1, 0))},
        {tag("loca"), loca}, {tag("maxp"), maxp}}));
    result = gfnt_hint_context_create(font.face, 16, GFNT_HINT_VERSION_40,
        GFNT_HINT_MODE_FONT, nullptr, &context, &font.error);
    EXPECT_EQ(result, GFNT_OK) << font.error.message;
    result = gfnt_face_hinted_outline(font.face, context, glyph, nullptr, &outline,
        &status, &advance, &font.error);
    gfnt_outline_destroy(outline);
    gfnt_hint_context_destroy(context);
  }
};

/** Function 0 is @p body sixteen times. */
Bytes sixteen_times(const Bytes & body) {
  Bytes out{0xB0, 0, 0x2C};
  for (int i = 0; i < 16; ++i) {
    out.insert(out.end(), body.begin(), body.end());
  }
  out.push_back(0x2D);
  return out;
}

const std::vector<std::vector<GlyfPoint>> kTriangle{
    {{0, 0, true}, {0, 100, true}, {100, 100, true}}};

TEST(Bounded, AShiftOfAZoneCostsWhatItMoves) {
  // SHZ over the twilight zone, 400,000 times.
  const Bytes program{0x00, 0xB0, 0, 0x16, 0xB8, 25000 >> 8, 25000 & 255, 0xB0, 0, 0x2A};
  const Hinted hinted({{}, build_glyf_glyph(kTriangle, program)}, 1,
      sixteen_times({0xB0, 0, 0x36}));
  EXPECT_EQ(hinted.result, GFNT_OK);
  EXPECT_NE(hinted.status, GFNT_HINT_STATUS_HINTED);
}

TEST(Bounded, TheProgramsOfACompositeShareABudget) {
  // 1,000 components, each of which runs for three million instructions or so.
  const Bytes program{0xB8, 25000 >> 8, 25000 & 255, 0xB0, 0, 0x2A};
  Bytes body;
  for (int i = 0; i < 4; ++i) {
    body.insert(body.end(), {0xB0, 0, 0x21});
  }
  const std::vector<GlyfComponent> parts(1000, GlyfComponent{1, 0x0002, 0, 0});
  const Hinted hinted({{}, build_glyf_glyph(kTriangle, program), build_glyf_composite(parts)}, 2,
      sixteen_times(body));
  EXPECT_EQ(hinted.result, GFNT_OK);
  EXPECT_NE(hinted.status, GFNT_HINT_STATUS_HINTED);
}

TEST(Bounded, AGlyphOfTooManyPointsIsDrawnAsItIs) {
  // Every point is near every other, which had each look past all of them.
  for (int count : {9000, 40000}) {
    std::vector<GlyfPoint> points;
    for (int i = 0; i < count; ++i) {
      points.push_back({(int16_t)(i % 5), (int16_t)(i % 3), true});
    }
    Bytes glyf;
    Bytes loca;
    bool is_long;
    build_glyf_and_loca({{}, build_glyf_glyph({points})}, &glyf, &loca, &is_long);
    Font font(build_sfnt(0x00010000, {{tag("glyf"), glyf},
        {tag("head"), build_head(1000, is_long)}, {tag("hhea"), build_hhea(800, -200, 0, 1)},
        {tag("hmtx"), build_hmtx({{500, 0}}, {0})}, {tag("loca"), loca},
        {tag("maxp"), build_maxp(2)}}));
    GFNT_HintContext * context = nullptr;
    GFNT_Outline * outline = nullptr;
    GFNT_HintStatus status{};
    GFNT_F26Dot6 advance = 0;
    ASSERT_EQ(gfnt_hint_context_create(font.face, 16, GFNT_HINT_VERSION_40, GFNT_HINT_MODE_AUTO,
        nullptr, &context, &font.error), GFNT_OK) << font.error.message;
    ASSERT_EQ(gfnt_face_hinted_outline(font.face, context, 1, nullptr, &outline, &status,
        &advance, &font.error), GFNT_OK) << font.error.message;
    EXPECT_EQ(status, count == 9000 ? GFNT_HINT_STATUS_HINTED
        : GFNT_HINT_STATUS_UNHINTED_PROGRAM_FAILED);
    EXPECT_EQ(gfnt_outline_point_count(outline), (size_t)count);
    EXPECT_EQ(advance, 512);
    gfnt_outline_destroy(outline);
    gfnt_hint_context_destroy(context);
  }
}

/* --- finding fonts --------------------------------------------------------- */

struct Directory {
  std::filesystem::path path;
  GFNT_FontSet * set = nullptr;

  Directory() {
    char * created = nullptr;
    EXPECT_EQ(gcu_dir_temp_create(nullptr, "gfnt-bounded", nullptr, &created), GCU_FILE_OK);
    path = created;
    gcu_dir_free_path(nullptr, created);
  }
  ~Directory() {
    gfnt_fontset_free(set);
    std::filesystem::remove_all(path);
  }
  void file(const std::string & name, const Bytes & bytes) {
    std::ofstream(path / name, std::ios::binary)
        .write(reinterpret_cast<const char *>(bytes.data()), (std::streamsize)bytes.size());
  }
  GFNT_Result scan() {
    const std::string s = path.string();
    const char * p = s.c_str();
    return gfnt_fontset_scan(&p, 1, nullptr, 0, nullptr, &set, nullptr);
  }
};

TEST(Bounded, InstancesThatShareALongNameAreNotListed) {
  // 8,000 instances of one 60,000-character name; the face is still found.
  Bytes fvar;
  put_u32(fvar, 0x00010000);
  put(fvar, {16, 2, 1, 20, 8000, 8});
  put_u32(fvar, tag("wght"));
  put_u32(fvar, 100 << 16);
  put_u32(fvar, 400 << 16);
  put_u32(fvar, 900 << 16);
  put(fvar, {0, 256});
  for (int i = 0; i < 8000; ++i) {
    put(fvar, {257, 0});
    put_u32(fvar, 500 << 16);
  }
  Bytes name;
  put(name, {0, 2, 30, 1, 0, 0, 1, 60000, 0, 1, 0, 0, 257, 60000, 0});
  name.resize(30 + 60000, 'a');
  Bytes post = build_post();
  patch_u32(post, 4, 0x80000000u);   // and an angle that has no negation
  Directory dir;
  dir.file("a.ttf", build_sfnt(0x00010000, {{tag("fvar"), fvar}, {tag("head"), build_head()},
      {tag("maxp"), build_maxp(1)}, {tag("name"), name}, {tag("post"), post}}));
  ASSERT_EQ(dir.scan(), GFNT_OK);
  ASSERT_EQ(gfnt_fontset_count(dir.set), 1u);
  EXPECT_EQ(gfnt_fontset_at(dir.set, 0)->instance_count, 0u);
  EXPECT_EQ(gfnt_fontset_at(dir.set, 0)->oblique_angle, INT32_MAX);
}

TEST(Bounded, AliasesAreFoundByNameAndTheFirstStands) {
  std::string text;
  for (int i = 0; i < 60000; ++i) {
    text += std::to_string(i) + " t" + std::to_string(i) + "\n";
  }
  text += "77 other\n";
  Directory dir;
  dir.file("fonts.alias", bytes_of(text));
  ASSERT_EQ(dir.scan(), GFNT_OK);
  ASSERT_EQ(gfnt_fontset_alias_count(dir.set), 60000u);
  EXPECT_STREQ(gfnt_fontset_alias_at(dir.set, 77)->name, "77");
  EXPECT_STREQ(gfnt_fontset_alias_at(dir.set, 77)->target, "t77");
}

TEST(Bounded, ASavedSetWithAnInvertedAxisIsCorrupt) {
  GFNT_FontRecord record{};
  GFNT_FontSet * set = nullptr;
  size_t length = 0;
  record.path = "x";
  record.family = "F";
  record.style = record.full_name = record.postscript_name = "";
  record.wdth_axis = {true, 50 << 16, 200 << 16};
  ASSERT_EQ(gfnt_fontset_from_records(&record, 1, nullptr, &set, nullptr), GFNT_OK);
  gfnt_fontset_serialize(set, nullptr, 0, &length, nullptr);
  Bytes saved(length);
  ASSERT_EQ(gfnt_fontset_serialize(set, saved.data(), length, &length, nullptr), GFNT_OK);
  gfnt_fontset_free(set);
  set = nullptr;

  const Bytes range{0, 0, 50, 0, 0, 0, 200, 0};
  const auto at = std::search(saved.begin(), saved.end(), range.begin(), range.end());
  ASSERT_NE(at, saved.end());
  std::swap(at[2], at[6]);
  uint32_t sum = 2166136261u;
  for (size_t i = 0; i + 4 < length; ++i) {
    sum = (sum ^ saved[i]) * 16777619u;
  }
  for (size_t i = 0; i < 4; ++i) {
    saved[length - 4 + i] = (uint8_t)(sum >> (8 * i));
  }
  EXPECT_EQ(gfnt_fontset_deserialize(saved.data(), length, nullptr, &set, nullptr),
      GFNT_ERR_CORRUPT);
}

/* --- shaping --------------------------------------------------------------- */

/** 1 e, 2 e-acute, 3 A, 4 V, 5 space, 6 zero, 7 acute; `kern` brings A and V together. */
Bytes lettered(bool space, bool vertical) {
  std::vector<Bytes> glyphs(8);
  std::vector<std::pair<uint16_t, int16_t>> across;
  std::vector<std::pair<uint16_t, int16_t>> down;
  Bytes glyf;
  Bytes loca;
  bool is_long;
  Bytes kern;

  for (int i = 0; i < 8; ++i) {
    if (i != 0 && i != 5) {
      glyphs[(size_t)i] = build_glyf_glyph(kTriangle);
    }
    across.push_back({(uint16_t)(500 + i), 0});
    down.push_back({(uint16_t)(1000 + 100 * i), 0});
  }
  build_glyf_and_loca(glyphs, &glyf, &loca, &is_long);
  put(kern, {0, 1, 0, 20, 1, 1, 6, 0, 0, 3, 4, -80});
  std::vector<Group12> map{{'0', '0', 6}, {'A', 'A', 3}, {'V', 'V', 4}, {'e', 'e', 1},
      {0xE9, 0xE9, 2}, {0x301, 0x301, 7}};
  if (space) {
    map.insert(map.begin(), {0x20, 0x20, 5});
  }
  std::vector<Table> tables{{tag("cmap"), build_cmap({{3, 10, build_cmap_format12(map)}})},
      {tag("glyf"), glyf}, {tag("head"), build_head(1000, is_long)},
      {tag("hhea"), build_hhea(800, -200, 0, 8)}, {tag("hmtx"), build_hmtx(across)},
      {tag("kern"), kern}, {tag("loca"), loca}, {tag("maxp"), build_maxp(8)}};
  if (vertical) {
    tables.push_back({tag("vhea"), build_hhea(500, -500, 0, 8)});
    tables.push_back({tag("vmtx"), build_hmtx(down)});
  }
  return build_sfnt(0x00010000, tables);
}

TEST(Bounded, ABreakIsUnsafeAfterTextThatComposed) {
  for (size_t pairs : {0u, 1u, 20u}) {
    Font font(lettered(true, false));
    std::vector<uint32_t> text;
    for (size_t i = 0; i < pairs; ++i) {
      text.insert(text.end(), {'e', 0x301});
    }
    text.insert(text.end(), {'A', 'V'});
    const auto glyphs = font.shape(text);
    ASSERT_EQ(glyphs.size(), pairs + 2);
    EXPECT_EQ(glyphs.back().cluster, 2 * pairs + 1);
    EXPECT_TRUE(glyphs.back().flags & GFNT_GLYPH_UNSAFE_TO_BREAK) << pairs;
  }
}

TEST(Bounded, AFigureSpaceIsAsTallAsADigitInVerticalText) {
  Font font(lettered(true, true));
  const auto glyphs = font.shape({'0', 0x2007, 0x20}, GFNT_DIRECTION_TTB);
  ASSERT_EQ(glyphs.size(), 3u);
  EXPECT_EQ(glyphs[0].y_advance, -1600);
  EXPECT_EQ(glyphs[1].y_advance, -1600);
  EXPECT_EQ(glyphs[2].y_advance, -1500);
}

TEST(Bounded, ALongRunOfOneCharacterTakesTimeInProportion) {
  Font font(lettered(false, false));
  EXPECT_EQ(font.shape(std::vector<uint32_t>(400000, 0x301)).size(), 400000u);
  EXPECT_EQ(font.shape(std::vector<uint32_t>(400000, 0x2060)).size(), 0u);
  const auto thai = font.shape(std::vector<uint32_t>(200000, 0xE33));
  ASSERT_FALSE(thai.empty());
  EXPECT_EQ(thai.back().cluster, 0u);
}

TEST(Bounded, KerningPassesOverWhatItSkips) {
  Font font(lettered(true, false));
  // A word joiner is skipped, before the pair, inside it and after it.
  const auto glyphs = font.shape({0x2060, 0x2060, 'A', 0x2060, 'V', 0x2060, 'A', 'V'});
  ASSERT_EQ(glyphs.size(), 8u);
  EXPECT_EQ(glyphs[2].x_advance, 503 - 40);
  EXPECT_EQ(glyphs[4].x_advance, 504 - 40);
  EXPECT_EQ(glyphs[6].x_advance, 503 - 40);
}

/** A font of a few letters and U+25CC, and @p gsub if it is not empty. */
Bytes script_font(std::vector<uint32_t> letters, const Bytes & gsub = {}) {
  std::vector<Group12> map;
  std::vector<std::pair<uint16_t, int16_t>> advances{{500, 0}};
  letters.push_back(0x25CC);
  std::sort(letters.begin(), letters.end());
  for (uint32_t c : letters) {
    map.push_back({c, c, (uint32_t)advances.size()});
    advances.push_back({500, 0});
  }
  std::vector<Table> tables{{tag("cmap"), build_cmap({{3, 10, build_cmap_format12(map)}})},
      {tag("glyf"), Bytes(4, 0)}, {tag("head"), build_head(1000, 0)},
      {tag("hhea"), build_hhea(800, -200, 0, (uint16_t)advances.size())},
      {tag("hmtx"), build_hmtx(advances)}, {tag("loca"), Bytes(2 * advances.size() + 2, 0)},
      {tag("maxp"), build_maxp((uint16_t)advances.size())}};
  if (!gsub.empty()) {
    tables.insert(tables.begin(), {tag("GSUB"), gsub});
  }
  return build_sfnt(0x00010000, tables);
}

TEST(Bounded, ALongRunOfSyllablesTakesTimeInProportion) {
  struct { std::vector<uint32_t> first; std::vector<uint32_t> repeated; size_t glyphs; } cases[] = {
    {{}, {0x13437}, 1},              // a hieroglyph control that begins a match and ends none
    {{}, {0x1B3C, 0x1B44}, 4},       // a dotted circle for each
    {{}, {0x17B6}, 2},
    {{0x1B13, 0x1B44}, {0x200C}, 1}, // joiners after a virama
    {{0xD9A}, {0xDD9}, 1},           // vowels that each move to the front
    {{0x1000}, {0x1031}, 1},
    {{0x915}, {0x93E, 0x93F}, 2},
  };
  const size_t count = 100000;
  for (const auto & c : cases) {
    std::vector<uint32_t> letters = c.first;
    letters.insert(letters.end(), c.repeated.begin(), c.repeated.end());
    letters.erase(std::remove(letters.begin(), letters.end(), 0x200Cu), letters.end());
    Font font(script_font(letters));
    std::vector<uint32_t> text = c.first;
    for (size_t i = 0; i < count; ++i) {
      text.insert(text.end(), c.repeated.begin(), c.repeated.end());
    }
    const size_t made = font.shape(text).size();
    EXPECT_GE(made + 2, c.glyphs * count) << std::hex << c.repeated[0];
    EXPECT_LE(made, c.glyphs * count + 2) << std::hex << c.repeated[0];
  }
}

TEST(Bounded, ADottedCircleStandsInEachBrokenSyllable) {
  // Glyphs: 1 ka, 2 vowel sign i, 3 virama, 4 the circle.
  Font font(script_font({0x915, 0x93F, 0x94D}));
  std::vector<uint32_t> glyphs;
  std::vector<uint32_t> clusters;
  for (const auto & g : font.shape({0x93F, 0x915, 0x94D, 0x93F, 0x94D})) {
    glyphs.push_back(g.glyph);
    clusters.push_back(g.cluster);
  }
  // The sign alone, then ka with its virama, then a sign with none to carry it.
  EXPECT_EQ(glyphs, (std::vector<uint32_t>{2, 4, 1, 3, 2, 4, 3}));
  EXPECT_EQ(clusters, (std::vector<uint32_t>{0, 0, 1, 1, 1, 1, 1}));
}

TEST(Bounded, AskingWhetherALookupAppliesHasABudget) {
  // `blwf`, whose lookup names one subtable 30,000 times and that one ligature as often.
  const int count = 30000;
  Bytes t;
  put_u32(t, 0x00010000);
  put(t, {10, 30, 44});
  put(t, {1});
  put_u32(t, tag("deva"));
  put(t, {8, 4, 0, 0, 0xFFFF, 1, 0});
  t.resize(30);
  put(t, {1});
  put_u32(t, tag("blwf"));
  put(t, {8, 0, 1, 0});
  put(t, {1, 4});
  put(t, {4, 0, count});
  for (int i = 0; i < count; ++i) {
    put_u16(t, (uint16_t)(6 + 2 * count));
  }
  // A ligature substitution on the virama, glyph 2, whose ligatures all want glyph 9.
  put(t, {1, 8, 1, 14, 1, 1, 2, count});
  for (int i = 0; i < count; ++i) {
    put_u16(t, (uint16_t)(2 + 2 * count));
  }
  put(t, {1, 2, 9});
  Font font(script_font({0x915, 0x94D}, t));
  EXPECT_EQ(font.shape(std::vector<uint32_t>(20, 0x915)).size(), 20u);
}

TEST(Bounded, ShapingThatRunsOutOfMemorySaysSo) {
  // Arabic with no GSUB, whose ligatures are made; Sinhala, whose syllables are matched; Burmese
  // and Khmer of many kinds of character, whose matching meets many states; and a run of signs
  // that each want a dotted circle.
  std::vector<std::vector<uint32_t>> texts{{0x644, 0x627, 0x644, 0x627}, {0xD9A, 0xDD9, 0xD9A, 0xDD9}};
  std::vector<uint32_t> burmese;
  std::vector<uint32_t> khmer;
  for (uint32_t c : {0x1004, 0x103A, 0x1039, 0x1000, 0x1039, 0x1001, 0x103B, 0x103C, 0x103D, 0x103E,
           0x1031, 0x102D, 0x102F, 0x102C, 0x103A, 0x1036, 0x1037, 0x1038, 0x1000, 0x103A, 0x103B,
           0x1000, 0x1031, 0x1036, 0x1037, 0x1000, 0x102C, 0x1038, 0x1000, 0xFE00, 0x1039, 0x1000,
           0x1000, 0x1063, 0x103A, 0x1000, 0x103E, 0x102D, 0x1032, 0x1036}) {
    burmese.push_back(c);
  }
  for (uint32_t c : {0x1780, 0x17D2, 0x1781, 0x17D2, 0x179A, 0x17C1, 0x17B7, 0x17BB, 0x17B6, 0x17C6,
           0x17C7, 0x1780, 0x17CC, 0x17D2, 0x1780, 0x17C9, 0x200D, 0x17B7, 0x17D2, 0x1780, 0x1780,
           0x200C, 0x17C9, 0x17B6}) {
    khmer.push_back(c);
  }
  texts.push_back(burmese);
  texts.push_back(khmer);
  texts.push_back(std::vector<uint32_t>(400, 0x93E));
  for (size_t k = 0; k < texts.size(); ++k) {
    std::vector<uint32_t> letters = texts[k];
    if (k == 0) {
      letters = {0x627, 0x644, 0xFE8D, 0xFE8E, 0xFEDD, 0xFEDF, 0xFEE0, 0xFEFB, 0xFEFC};
    }
    std::sort(letters.begin(), letters.end());
    letters.erase(std::unique(letters.begin(), letters.end()), letters.end());
    const Bytes input = script_font(letters);
    size_t requests = 1;
    for (size_t i = 0; i <= requests; ++i) {
      // The first round refuses nothing and counts.
      FailingAllocator one(i == 0 ? (size_t)-1 : i - 1);
      Font font(input);
      GFNT_ShapeOptions options{};
      GFNT_ShapedRun run{};
      options.direction = k == 0 ? GFNT_DIRECTION_RTL : GFNT_DIRECTION_LTR;
      EXPECT_EQ(gfnt_face_shape(font.face, texts[k].data(), texts[k].size(), &options, one.get(),
          &run, nullptr), i == 0 ? GFNT_OK : GFNT_ERR_OOM) << k << " " << i;
      gfnt_shaped_run_free(&run);
      EXPECT_EQ(one.live(), 0u) << k << " " << i;
      if (i == 0) {
        requests = one.requests();
        EXPECT_GT(requests, 10u);
      }
    }
  }
}

/* --- drawing --------------------------------------------------------------- */

TEST(Bounded, AnOutlineAtTheEndOfItsNumbersIsMeasuredAndRefused) {
  // Composites that double a glyph until its coordinates saturate.
  std::vector<Bytes> glyphs{{}, build_glyf_glyph({{{-16000, -16000, true},
      {16000, 16000, false}, {-16000, -15000, true}}})};
  for (int i = 0; i < 15; ++i) {
    GlyfComponent part{(uint16_t)(glyphs.size() - 1), 0x0002 | 0x0008, 0, 0};
    part.transform = {0x7FFF};
    glyphs.push_back(build_glyf_composite({part}));
  }
  Bytes glyf;
  Bytes loca;
  bool is_long;
  build_glyf_and_loca(glyphs, &glyf, &loca, &is_long);
  Font font(build_sfnt(0x00010000, {{tag("glyf"), glyf}, {tag("head"), build_head(16, is_long)},
      {tag("hhea"), build_hhea(800, -200, 0, 1)},
      {tag("hmtx"), build_hmtx({{500, 0}}, std::vector<int16_t>(glyphs.size() - 1, 0))},
      {tag("loca"), loca}, {tag("maxp"), build_maxp((uint16_t)glyphs.size())}}));
  GFNT_Outline * outline = nullptr;
  GFNT_Box box{};
  ASSERT_EQ(gfnt_face_glyph_outline(font.face, (uint32_t)glyphs.size() - 1, nullptr, nullptr,
                &outline, &font.error), GFNT_OK) << font.error.message;
  ASSERT_EQ(gfnt_outline_bounds(outline, &box), GFNT_OK);
  EXPECT_EQ(box.x_min, INT32_MIN);
  // The curve goes from the least x to the greatest and back, so half way.
  EXPECT_NEAR(box.x_max, 0, 2);
  gfnt_outline_destroy(outline);
}

/* --- bitmap fonts ---------------------------------------------------------- */

/** {encoding, advance, width}, 16 rows each, of a BDF whose glyph names are @p name_length long. */
Bytes bdf(const std::vector<std::array<int, 3>> & glyphs, size_t name_length = 1) {
  std::string s = "STARTFONT 2.1\nFONT -a-b-Medium-R-Normal--16-160-75-75-C-80-ISO10646-1\n"
      "SIZE 16 75 75\nFONTBOUNDINGBOX 16 16 0 0\nSTARTPROPERTIES 2\nFONT_ASCENT 16\n"
      "FONT_DESCENT 0\nENDPROPERTIES\nCHARS " + std::to_string(glyphs.size()) + "\n";
  for (const auto & g : glyphs) {
    s += "STARTCHAR " + std::string(name_length, 'n') + "\nENCODING " + std::to_string(g[0])
        + "\nSWIDTH 500 0\nDWIDTH " + std::to_string(g[1]) + " 0\nBBX " + std::to_string(g[2])
        + " 16 0 0\nBITMAP\n";
    for (int row = 0; row < 16; ++row) {
      s += (g[2] > 8 ? "FFF0\n" : "FF\n");
    }
    s += "ENDCHAR\n";
  }
  return bytes_of(s + "ENDFONT\n");
}

TEST(Bounded, ABdfGlyphNameOfAnyLengthKeepsItsLine) {
  for (size_t length : {1u, 500u, 501u, 2000u}) {
    Font font(bdf({{65, 8, 8}, {66, 8, 8}}, length));
    Bytes out;
    ASSERT_EQ(font.write(GFNT_BITMAP_FORMAT_BDF, &out), GFNT_OK) << font.error.message;
    Font again(out);
    size_t pairs = 0;
    EXPECT_EQ(gfnt_face_bitmap_encoding_count(again.face, &pairs, nullptr), GFNT_OK);
    EXPECT_EQ(pairs, 2u) << length;
  }
}

TEST(Bounded, AHexRowHoldsInkPastTheAdvance) {
  Font font(bdf({{65, 8, 12}, {66, 8, 8}}));
  Bytes out;
  ASSERT_EQ(font.write(GFNT_BITMAP_FORMAT_HEX, &out), GFNT_OK) << font.error.message;
  const std::string text(out.begin(), out.end());
  EXPECT_EQ(text.substr(0, 9), "0041:FFF0");
  EXPECT_EQ(text.find('\n'), 5u + 64u);
}

TEST(Bounded, APcfWhoseMetricsDoNotFitIsRefused) {
  Font font(bdf({{65, 40000, 8}, {66, 8, 8}}));
  Bytes out;
  EXPECT_EQ(font.write(GFNT_BITMAP_FORMAT_PCF, &out), GFNT_ERR_UNSUPPORTED);
}

TEST(Bounded, ALargeStrikeIsWrittenWithEveryEncoding) {
  std::vector<std::array<int, 3>> glyphs;
  for (int i = 0; i < 50000; ++i) {
    glyphs.push_back({i + 1, 8, 8});
  }
  Font font(bdf(glyphs));
  for (GFNT_BitmapFormat format : {GFNT_BITMAP_FORMAT_BDF, GFNT_BITMAP_FORMAT_PSF2}) {
    Bytes out;
    ASSERT_EQ(font.write(format, &out), GFNT_OK) << font.error.message;
    Font again(out);
    size_t pairs = 0;
    uint32_t code = 0;
    uint32_t glyph = 0;
    ASSERT_EQ(gfnt_face_bitmap_encoding_count(again.face, &pairs, nullptr), GFNT_OK);
    ASSERT_EQ(pairs, 50000u);
    ASSERT_EQ(gfnt_face_bitmap_encoding_at(again.face, 49999, &code, &glyph, nullptr), GFNT_OK);
    EXPECT_EQ(code, 50000u);
    EXPECT_EQ(glyph, 49999u);
  }
}

TEST(Bounded, EachGlyphOfAStrikeBelongsToTheFirstSubtableThatCoversIt) {
  // Ranges that overlap every way, from a fixed sequence.
  uint32_t state = 1;
  auto next = [&](uint32_t below) {
    state = state * 1103515245u + 12345u;
    return (state >> 8) % below;
  };
  for (int round = 0; round < 40; ++round) {
    std::vector<GFNT_EblcSubtable> subtables(1 + next(60));
    for (auto & s : subtables) {
      const uint32_t first = next(65536);
      s = {};
      s.first_glyph = (uint16_t)first;
      s.last_glyph = (uint16_t)std::min(65535u, first + next(round % 2 ? 20000 : 300));
    }
    uint32_t * owners = gfnt_eblc_owners(subtables.data(), subtables.size(),
        gfnt_allocator_default());
    ASSERT_NE(owners, nullptr);
    for (uint32_t g = 0; g < 65536; ++g) {
      const GFNT_EblcSubtable * s = gfnt_eblc_subtable_for(subtables.data(), subtables.size(), g);
      ASSERT_EQ(owners[g], s ? (uint32_t)(s - subtables.data()) + 1 : 0u) << round << " " << g;
    }
    gfnt_allocator_default()->free_fn(gfnt_allocator_default()->ctx, owners);
  }
  // As many as a face may have, each covering everything.
  std::vector<GFNT_EblcSubtable> all(65535);
  for (auto & s : all) {
    s = {};
    s.last_glyph = 65535;
  }
  uint32_t * owners = gfnt_eblc_owners(all.data(), all.size(), gfnt_allocator_default());
  ASSERT_NE(owners, nullptr);
  EXPECT_EQ(owners[0], 1u);
  EXPECT_EQ(owners[65535], 1u);
  gfnt_allocator_default()->free_fn(gfnt_allocator_default()->ctx, owners);
}

TEST(Bounded, APsfStatesNoCodepointItsTableCannot) {
  Bytes out;
  Font surrogate(bdf({{65, 8, 8}, {0xD800, 8, 8}}));
  EXPECT_EQ(surrogate.write(GFNT_BITMAP_FORMAT_PSF2, &out), GFNT_ERR_UNSUPPORTED);
  Font marker(bdf({{65, 8, 8}, {0xFFFE, 8, 8}}));
  EXPECT_EQ(marker.write(GFNT_BITMAP_FORMAT_PSF1, &out), GFNT_ERR_UNSUPPORTED);
  Font last(bdf({{65, 8, 8}, {0xFFFD, 8, 8}}));
  EXPECT_EQ(last.write(GFNT_BITMAP_FORMAT_PSF1, &out), GFNT_OK) << last.error.message;
}

TEST(Bounded, AFormat12MapOfManyGroupsAnswersForEach) {
  std::vector<Group12> groups;
  for (uint32_t i = 0; i < 30000; ++i) {
    groups.push_back({0x100 + 3 * i, 0x101 + 3 * i, i + 1});
  }
  Font font(build_sfnt(0x00010000, {{tag("cmap"),
      build_cmap({{3, 10, build_cmap_format12(groups)}})}, {tag("head"), build_head()},
      {tag("maxp"), build_maxp(40000)}}));
  for (uint32_t c = 0xF0; c < 0x100 + 3 * 30000 + 10; ++c) {
    const uint32_t i = (c - 0x100) / 3;
    const uint32_t past = (c - 0x100) % 3;
    uint32_t glyph = 99;
    ASSERT_EQ(gfnt_face_glyph_for_codepoint(font.face, c, &glyph, nullptr), GFNT_OK);
    ASSERT_EQ(glyph, c < 0x100 || i >= 30000 || past == 2 ? 0 : i + 1 + past) << c;
  }
}

}  // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
