/**
 * @file
 *
 * A face that a style sheet describes: the descriptors of `@font-face` that change what it answers
 * (::gfnt_face_load_described()).
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include "test_helpers.h"
#include "sfnt_builder.h"

#include <vector>

#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/match.h>
#include <ghoti.io/font/metrics.h>
#include <ghoti.io/font/variation.h>

using gfnttest::Table;

namespace {

/** One font file that maps U+0041 to U+005A to glyphs 1 to 26, and faces of it. */
struct File {
  std::vector<uint8_t> bytes;
  GFNT_Blob * blob = nullptr;
  std::vector<GFNT_Face *> faces;

  explicit File(const gfnttest::Os2Spec & spec = {}) {
    std::vector<Table> tables = {
        {GFNT_TAG('O', 'S', '/', '2'), gfnttest::build_os2(spec)},
        {GFNT_TAG('c', 'm', 'a', 'p'), gfnttest::build_cmap({{3, 1,
             gfnttest::build_cmap_format4({{0x41, 0x5A, 1 - 0x41, {}}, {0xFFFF, 0xFFFF, 1, {}}})}})},
        {GFNT_TAG('h', 'e', 'a', 'd'), gfnttest::build_head(1000)},
        {GFNT_TAG('h', 'h', 'e', 'a'), gfnttest::build_hhea(1000, -300, 50, 2)}};
    bytes = gfnttest::build_sfnt(GFNT_FLAVOUR_TRUETYPE, tables);
    EXPECT_EQ(gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_BORROWED, nullptr, nullptr, &blob, nullptr),
        GFNT_OK);
  }
  ~File() {
    for (GFNT_Face * face : faces) gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
  File(const File &) = delete;

  const GFNT_Face * load(const GFNT_FaceDescriptors * d) {
    GFNT_Face * face = nullptr;
    EXPECT_EQ(gfnt_face_load_described(blob, 0, d, nullptr, nullptr, &face, nullptr), GFNT_OK);
    faces.push_back(face);
    return face;
  }
};

uint32_t glyph(const GFNT_Face * face, uint32_t codepoint) {
  uint32_t out = 0xFFFFFFFFu;
  EXPECT_EQ(gfnt_face_glyph_for_codepoint(face, codepoint, &out, nullptr), GFNT_OK);
  return out;
}

} // namespace

TEST(Described, AFaceMapsOnlyTheCharactersItIsFor) {
  File file;
  const GFNT_CodeRange ranges[] = {{0x30, 0x42}, {0x44, 0x44}, {0x59, 0x10FFFF}};
  GFNT_FaceDescriptors d{};
  d.ranges = ranges;
  d.range_count = 3;
  const GFNT_Face * some = file.load(&d), * all = file.load(nullptr);
  for (uint32_t c = 0x2F; c <= 0x5C; c++) {
    const bool is_for = c == 0x41 || c == 0x42 || c == 0x44 || c == 0x59 || c == 0x5A;
    const uint32_t mapped = c >= 0x41 && c <= 0x5A ? c - 0x40 : 0;
    EXPECT_EQ(glyph(some, c), is_for ? mapped : 0u) << c;
    EXPECT_EQ(glyph(all, c), mapped) << c;
  }
}

TEST(Described, AnOverrideTakesThePlaceOfItsOwnMetricUnderEveryPolicy) {
  File file;
  for (int which = 0; which < 8; which++) {
    GFNT_FaceDescriptors d{};
    d.has_ascent = which & 1;
    d.has_descent = which & 2;
    d.has_line_gap = which & 4;
    d.ascent = 0x10000 * 5 / 4;   // 125%
    d.descent = 0x8000;           // 50%, positive as CSS has it
    d.line_gap = 0;
    const GFNT_Face * described = file.load(&d), * plain = file.load(nullptr);
    for (GFNT_LineMetricsPolicy policy :
        {GFNT_LINE_METRICS_FONT, GFNT_LINE_METRICS_TYPO, GFNT_LINE_METRICS_HHEA, GFNT_LINE_METRICS_WIN}) {
      GFNT_LineMetrics a{}, b{};
      ASSERT_EQ(gfnt_face_line_metrics(described, policy, nullptr, &a, nullptr), GFNT_OK);
      ASSERT_EQ(gfnt_face_line_metrics(plain, policy, nullptr, &b, nullptr), GFNT_OK);
      EXPECT_EQ(a.ascent, d.has_ascent ? 1250 : b.ascent);
      EXPECT_EQ(a.descent, d.has_descent ? -500 : b.descent);
      EXPECT_EQ(a.line_gap, d.has_line_gap ? 0 : b.line_gap);
      EXPECT_EQ(a.source, b.source);
    }
  }
}

TEST(Described, ASizeAdjustIsToldAndZeroIsOne) {
  File file;
  GFNT_FaceDescriptors d{};
  EXPECT_EQ(gfnt_face_size_adjust(nullptr), 0x10000);
  EXPECT_EQ(gfnt_face_size_adjust(file.load(nullptr)), 0x10000);
  EXPECT_EQ(gfnt_face_size_adjust(file.load(&d)), 0x10000);
  d.has_size_adjust = true;
  EXPECT_EQ(gfnt_face_size_adjust(file.load(&d)), 0);
  d.size_adjust = 0x18000;
  EXPECT_EQ(gfnt_face_size_adjust(file.load(&d)), 0x18000);
}

TEST(Described, TheFirstAvailableFaceIsTheFirstForTheSpace) {
  // "The first font for which the character U+0020 (space) is not excluded by a unicode-range" (CSS Fonts 4).
  File file;
  const GFNT_CodeRange letters[] = {{'a', 'z'}}, more[] = {{0x20, 0x20}, {'a', 'z'}};
  GFNT_FaceDescriptors d{};
  d.ranges = letters;
  d.range_count = 1;
  const GFNT_Face * without = file.load(&d);
  d.ranges = more;
  d.range_count = 2;
  const GFNT_Face * with = file.load(&d);
  const GFNT_Face * plain = file.load(nullptr);
  const GFNT_Face * a[] = {without, with, plain}, * b[] = {plain, with}, * c[] = {without, nullptr, plain}, * none[] = {without};
  EXPECT_EQ(gfnt_first_available_face(a, 3), 1u);
  EXPECT_EQ(gfnt_first_available_face(b, 2), 0u);
  EXPECT_EQ(gfnt_first_available_face(c, 3), 2u);
  EXPECT_EQ(gfnt_first_available_face(none, 1), 0u);
  EXPECT_EQ(gfnt_first_available_face(nullptr, 0), 0u);
}

namespace {

GFNT_FontMatch ask(const GFNT_Face * face, int weight, GFNT_Slant slant = GFNT_SLANT_ROMAN, int angle = 0) {
  GFNT_FontQuery q;
  gfnt_fontquery_init(&q);
  q.weight = weight * 65536;
  q.slant = slant;
  q.oblique_angle = angle * 65536;
  q.oblique_angle_set = angle != 0;
  GFNT_FontMatch m{};
  gfnt_face_match(face, &q, &m);
  return m;
}

} // namespace

TEST(Described, TheStyleOfTheRuleStandsInForTheFiles) {
  // "The value for these font face style attributes is used in place of the style implied by the underlying font data."
  gfnttest::Os2Spec spec;
  spec.weight_class = 700;
  spec.fs_selection = GFNT_OS2_FS_ITALIC;
  File bold(spec);
  const GFNT_Face * plain = bold.load(nullptr);
  EXPECT_EQ(ask(plain, 400).weight, 700 * 65536);
  EXPECT_EQ(ask(plain, 400).italic, 65536);
  GFNT_FaceDescriptors d{};
  d.has_style = true;   // every descriptor auto: chosen as a normal face, and a bold is made of it
  EXPECT_EQ(ask(bold.load(&d), 700).weight, 400 * 65536);
  EXPECT_EQ(ask(bold.load(&d), 700).width, 100 * 65536);
  EXPECT_EQ(ask(bold.load(&d), 700, GFNT_SLANT_ITALIC).italic, 0);
  d.weight_min = 300 * 65536;
  d.weight_max = 500 * 65536;
  d.width_min = d.width_max = 75 * 65536;
  d.slope = GFNT_FACE_SLOPE_OBLIQUE;
  d.oblique_min = -5 * 65536;
  d.oblique_max = 10 * 65536;
  const GFNT_Face * ranged = bold.load(&d);
  EXPECT_EQ(ask(ranged, 350).weight, 350 * 65536);
  EXPECT_EQ(ask(ranged, 900).weight, 500 * 65536);
  EXPECT_EQ(ask(ranged, 100).weight, 300 * 65536);
  EXPECT_EQ(ask(ranged, 400).width, 75 * 65536);
  EXPECT_EQ(ask(ranged, 400).oblique, 0);
  EXPECT_EQ(ask(ranged, 400, GFNT_SLANT_ITALIC).oblique, 10 * 65536);
  EXPECT_EQ(ask(ranged, 400, GFNT_SLANT_OBLIQUE, -20).oblique, -5 * 65536);
  EXPECT_EQ(ask(ranged, 400, GFNT_SLANT_OBLIQUE, 7).oblique, 7 * 65536);
  EXPECT_TRUE(ask(ranged, 400, GFNT_SLANT_OBLIQUE, 7).oblique_range);
  EXPECT_FALSE(ask(plain, 400).oblique_range);
  d.slope = GFNT_FACE_SLOPE_ITALIC;
  EXPECT_EQ(ask(bold.load(&d), 400).italic, 65536);
  d.slope = GFNT_FACE_SLOPE_UPRIGHT;
  EXPECT_EQ(ask(bold.load(&d), 400, GFNT_SLANT_ITALIC).italic, 0);
  EXPECT_FALSE(ask(bold.load(&d), 400, GFNT_SLANT_ITALIC).oblique_range);
}

TEST(Described, AVariableFaceIsClampedToItsAxesAndToTheRuleOnlyWhenItSaysSo) {
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;
  ASSERT_EQ(gfnt_blob_create_file((gfnttest::data_dir() + "/fonts/variable-hvar.ttf").c_str(), nullptr, nullptr, &blob, nullptr),
      GFNT_OK);
  ASSERT_EQ(gfnt_face_load(blob, 0, nullptr, nullptr, &face, nullptr), GFNT_OK);
  GFNT_Axis axis{};
  size_t count = 0;
  ASSERT_EQ(gfnt_face_axis_count(face, &count, nullptr), GFNT_OK);
  for (size_t i = 0; i < count && axis.tag != GFNT_TAG('w', 'g', 'h', 't'); i++) {
    ASSERT_EQ(gfnt_face_axis_at(face, i, &axis, nullptr), GFNT_OK);
  }
  ASSERT_EQ(axis.tag, GFNT_TAG('w', 'g', 'h', 't'));
  gfnt_face_free(face);
  GFNT_FaceDescriptors d{};
  d.has_style = true;
  for (int clamped = 0; clamped < 2; clamped++) {
    d.weight_min = clamped ? axis.def : 0;
    d.weight_max = clamped ? axis.def + 65536 : 0;
    ASSERT_EQ(gfnt_face_load_described(blob, 0, &d, nullptr, nullptr, &face, nullptr), GFNT_OK);
    EXPECT_EQ(ask(face, 1000).weight, clamped ? axis.def + 65536 : axis.max);
    EXPECT_EQ(ask(face, 1).weight, clamped ? axis.def : axis.min);
    // Where the rule states no weight the face draws as heavy as it can, and that is not made bolder.
    const GFNT_FontQuery heavy = [] { GFNT_FontQuery q{}; gfnt_fontquery_init(&q); q.weight = 1000 * 65536; return q; }();
    GFNT_FontMatch m = ask(face, 1000);
    GFNT_FontSynthesis made{};
    m.weight = 500 * 65536;                 // a face whose axis ends there
    gfnt_fontmatch_synthesis(&heavy, &m, true, true, &made);
    EXPECT_EQ(made.bold, clamped != 0);
    gfnt_face_free(face);
  }
  gfnt_blob_destroy(blob);
}

TEST(Described, DescriptorsOutOfRangeAreRefused) {
  File file;
  const std::vector<std::vector<GFNT_CodeRange>> bad = {{{5, 4}}, {{1, 9}, {9, 12}}, {{20, 30}, {1, 2}}, {{0, 0x110000}}};
  GFNT_Face * face = nullptr;
  for (const auto & ranges : bad) {
    GFNT_FaceDescriptors d{};
    d.ranges = ranges.data();
    d.range_count = ranges.size();
    EXPECT_EQ(gfnt_face_load_described(file.blob, 0, &d, nullptr, nullptr, &face, nullptr), GFNT_ERR_INVALID);
  }
  for (int i = 0; i < 9; i++) {
    GFNT_FaceDescriptors d{};
    if (i == 4) d.range_count = 1;   // of no ranges
    else if (i == 5) d.weight_min = 2;   // above its most
    else if (i == 6) d.width_min = 2;
    else if (i == 7) d.oblique_max = -1;
    else if (i == 8) d.slope = static_cast<GFNT_FaceSlope>(4);
    else *(i == 0 ? &d.ascent : i == 1 ? &d.descent : i == 2 ? &d.line_gap : &d.size_adjust) = -1;
    EXPECT_EQ(gfnt_face_load_described(file.blob, 0, &d, nullptr, nullptr, &face, nullptr), GFNT_ERR_INVALID) << i;
  }
  EXPECT_EQ(face, nullptr);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
