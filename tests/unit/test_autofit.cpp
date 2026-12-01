/**
 * @file
 *
 * The automatic hinter: what it promises of an outline whatever the face declares.
 *
 * The faces are `latin-boxes.ttf`, whose letters are boxes and ellipses with known heights (capitals 700,
 * ascenders 760, small letters 500, descenders -210, round letters overshooting by 12), and the CFF and Type 1
 * fixtures for the other kinds of outline. The agreement with FreeType's light automatic hinter is not asked
 * of this suite: `make check-oracle-autohint` compares every glyph of the boxes and the Latin letters of ten
 * faces point by point. What is asked here is what an outline hinter owes anyone: the zones snap to whole
 * pixels at every size, the baseline stays, x is scaled and not moved, the advance is a whole number of
 * pixels, a glyph keeps its contours, the answer is the same twice, and a face with no outlines is refused.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include "test_helpers.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/hint.h>
#include <ghoti.io/font/metrics.h>
#include <ghoti.io/font/outline.h>
#include <ghoti.io/font/raster.h>

#include <gtest/gtest.h>

namespace {

struct Fixture {
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;
  GFNT_Result result = GFNT_ERR_INTERNAL;

  explicit Fixture(const std::string & name) {
    GFNT_Error error{};
    gfnt_error_clear(&error);
    result = gfnt_blob_create_file(gfnttest::data("fonts/" + name).c_str(), nullptr, nullptr, &blob, &error);
    if (result == GFNT_OK) {
      result = gfnt_face_load(blob, 0, nullptr, nullptr, &face, &error);
    }
  }
  ~Fixture() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
  Fixture(const Fixture &) = delete;
  Fixture & operator=(const Fixture &) = delete;
};

struct Hinted {
  std::vector<std::pair<int32_t, int32_t>> points;
  size_t contours = 0;
  GFNT_HintStatus status = GFNT_HINT_STATUS_UNHINTED_NO_PROGRAM;
  GFNT_F26Dot6 advance = 0;
  GFNT_OutlineSpace space = GFNT_OUTLINE_UNITS;
  GFNT_Result result = GFNT_ERR_INTERNAL;
};

uint32_t glyph_of(const GFNT_Face * face, char32_t letter) {
  uint32_t glyph = 0;
  EXPECT_EQ(gfnt_face_glyph_for_codepoint(face, (uint32_t)letter, &glyph, nullptr), GFNT_OK);
  return glyph;
}

Hinted hinted(const GFNT_Face * face, uint32_t glyph, uint32_t ppem, GFNT_HintMode mode = GFNT_HINT_MODE_AUTO) {
  Hinted out;
  GFNT_HintContext * context = nullptr;
  GFNT_Outline * outline = nullptr;

  out.result = gfnt_hint_context_create(face, ppem, GFNT_HINT_VERSION_AUTO, mode, nullptr, &context, nullptr);
  if (out.result != GFNT_OK) {
    return out;
  }
  out.result = gfnt_face_hinted_outline(face, context, glyph, nullptr, &outline, &out.status, &out.advance, nullptr);
  if (out.result == GFNT_OK) {
    out.space = gfnt_outline_space(outline);
    out.contours = gfnt_outline_contour_count(outline);
    for (size_t i = 0; i < gfnt_outline_point_count(outline); ++i) {
      GFNT_Point p;
      EXPECT_EQ(gfnt_outline_point_at(outline, i, &p, nullptr), GFNT_OK);
      out.points.push_back({p.x, p.y});
    }
  }
  gfnt_outline_destroy(outline);
  gfnt_hint_context_destroy(context);
  return out;
}

int32_t top_of(const Hinted & h) {
  int32_t top = INT32_MIN;
  for (const auto & p : h.points) {
    top = p.second > top ? p.second : top;
  }
  return top;
}

int32_t bottom_of(const Hinted & h) {
  int32_t bottom = INT32_MAX;
  for (const auto & p : h.points) {
    bottom = p.second < bottom ? p.second : bottom;
  }
  return bottom;
}

}  // namespace

TEST(Autofit, AFlatTopOrBottomOfEveryZoneIsOnAWholePixelAtEverySize) {
  Fixture font("latin-boxes.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (uint32_t ppem : {9u, 10u, 11u, 12u, 13u, 14u, 16u, 17u, 20u, 24u, 32u}) {
    SCOPED_TRACE(ppem);
    for (char letter : {'H', 'T', 'E', 'x', 'z', 'd', 'b', 'p'}) {
      Hinted h = hinted(font.face, glyph_of(font.face, letter), ppem);
      ASSERT_EQ(h.result, GFNT_OK) << letter;
      EXPECT_EQ(h.status, GFNT_HINT_STATUS_HINTED) << letter;
      EXPECT_EQ(h.space, GFNT_OUTLINE_PIXELS) << letter;
      EXPECT_EQ(top_of(h) % 64, 0) << letter << " top " << top_of(h);
      EXPECT_EQ(bottom_of(h) % 64, 0) << letter << " bottom " << bottom_of(h);
    }
  }
}

TEST(Autofit, TheXHeightIsRoundedUpFromThreeEighthsAndTheCapitalsFollowIt) {
  // 1000 units to the em, small letters to 500 with a round overshoot of 12: at 11 ppem the round top is
  // 512 * 11 / 1000 = 5.63 px and goes to 6, and the capitals, 700 units, are carried by the same correction
  // (6 / 5.63): 7.70 * 1.066 = 8.2 and round to 8.
  Fixture font("latin-boxes.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted o = hinted(font.face, glyph_of(font.face, 'o'), 11);
  Hinted x = hinted(font.face, glyph_of(font.face, 'x'), 11);
  Hinted H = hinted(font.face, glyph_of(font.face, 'H'), 11);
  ASSERT_EQ(o.result, GFNT_OK);
  EXPECT_EQ(top_of(o), 6 * 64);
  EXPECT_EQ(top_of(x), 6 * 64);
  EXPECT_EQ(top_of(H), 8 * 64);
  // At 9 ppem 512 units are 4.61 px and go to 5; at 10, 5.12 px stays 5.
  EXPECT_EQ(top_of(hinted(font.face, glyph_of(font.face, 'o'), 9)), 5 * 64);
  EXPECT_EQ(top_of(hinted(font.face, glyph_of(font.face, 'o'), 10)), 5 * 64);
}

TEST(Autofit, TheXHeightCorrectionIsNotAppliedWhenItWouldMoveTheTallestZoneByTwoPixels) {
  // x-height 150 and round top 160 under ascenders of 1000. At 10 ppem the round top is 1.6 px and would go
  // to 2, a correction of 1.25 that would carry the ascenders from 10 px to 12.5: a move of 2.5 px, so the
  // correction is dropped and the ascender stays at 10.
  Fixture font("latin-boxes-tall.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  EXPECT_EQ(top_of(hinted(font.face, glyph_of(font.face, 'd'), 10)), 10 * 64);
  // At 11 ppem 1.76 px goes to 2, a correction of 1.14 that moves the ascenders by 1.5 px: applied, 11 -> 12.5 -> 13
  // (and the round top is 2).
  Hinted at11 = hinted(font.face, glyph_of(font.face, 'o'), 11);
  EXPECT_EQ(top_of(at11), 2 * 64);
  EXPECT_NE(top_of(hinted(font.face, glyph_of(font.face, 'd'), 11)), 11 * 64);
}

TEST(Autofit, TheRasterRendersAGlyphFittedByItWithTheTopOnAWholePixel) {
  // The capitals are 700 units of 1000: 7.7 px at 11 ppem, which unhinted leaves the top row 70% covered; fitted
  // by the automatic hinter the top is 8 px and the row is full.
  Fixture font("latin-boxes.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  const uint32_t glyph = glyph_of(font.face, 'H');
  GFNT_RasterOptions options{};
  GFNT_Coverage fitted{};
  GFNT_Coverage plain{};
  GFNT_Error error{};

  options.hint_mode = GFNT_HINT_MODE_AUTO;
  ASSERT_EQ(gfnt_face_render_glyph(font.face, glyph, 11, &options, nullptr, &fitted, &error), GFNT_OK);
  options.hint_mode = GFNT_HINT_MODE_NONE;
  ASSERT_EQ(gfnt_face_render_glyph(font.face, glyph, 11, &options, nullptr, &plain, &error), GFNT_OK);
  ASSERT_GT(fitted.width, 2u);
  ASSERT_GT(plain.width, 2u);
  EXPECT_EQ(fitted.top, 8);
  EXPECT_EQ(fitted.data[fitted.width / 2], 255);
  EXPECT_LT(plain.data[plain.width / 2], 255);
  EXPECT_EQ(fitted.height, 8u);
  gfnt_coverage_destroy(&fitted);
  gfnt_coverage_destroy(&plain);
}

TEST(Autofit, XIsScaledAndNeverMovedAndTheAdvanceIsAWholePixel) {
  Fixture font("latin-boxes.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  GFNT_HintContext * context = nullptr;
  ASSERT_EQ(gfnt_hint_context_create(font.face, 12, GFNT_HINT_VERSION_AUTO, GFNT_HINT_MODE_AUTO, nullptr, &context,
      nullptr), GFNT_OK);
  for (char letter : {'H', 'x', 'o', 'p'}) {
    const uint32_t glyph = glyph_of(font.face, letter);
    GFNT_Outline * plain = nullptr;
    GFNT_Outline * fitted = nullptr;
    GFNT_HintStatus status = GFNT_HINT_STATUS_UNHINTED_NO_PROGRAM;
    GFNT_F26Dot6 advance = 0;
    ASSERT_EQ(gfnt_face_glyph_outline(font.face, glyph, nullptr, nullptr, &plain, nullptr), GFNT_OK);
    ASSERT_EQ(gfnt_face_hinted_outline(font.face, context, glyph, nullptr, &fitted, &status, &advance, nullptr), GFNT_OK);
    EXPECT_EQ(advance % 64, 0) << letter;
    ASSERT_EQ(gfnt_outline_point_count(plain), gfnt_outline_point_count(fitted));
    EXPECT_EQ(gfnt_outline_contour_count(plain), gfnt_outline_contour_count(fitted));
    for (size_t i = 0; i < gfnt_outline_point_count(plain); ++i) {
      GFNT_Point a, b;
      ASSERT_EQ(gfnt_outline_point_at(plain, i, &a, nullptr), GFNT_OK);
      ASSERT_EQ(gfnt_outline_point_at(fitted, i, &b, nullptr), GFNT_OK);
      // The plain outline is in 26.6 of a font unit: x of 1000 units to the em at 12 px is x * 12 / 1000 pixels.
      const int64_t want = ((int64_t)a.x * 12 * 64 / 64 + 500) / 1000;   // 26.6 of a unit -> 26.6 of a pixel
      EXPECT_NEAR(b.x, want, 1) << letter << " point " << i;
    }
    gfnt_outline_destroy(plain);
    gfnt_outline_destroy(fitted);
  }
  gfnt_hint_context_destroy(context);
}

namespace {

int32_t x_extent(const Hinted & h) {
  int32_t lo = INT32_MAX;
  int32_t hi = INT32_MIN;
  for (const auto & p : h.points) {
    lo = p.first < lo ? p.first : lo;
    hi = p.first > hi ? p.first : hi;
  }
  return hi - lo;
}

}  // namespace

// Fitting both axes: H (400 units across) is within 40/64 of a pixel of the standard width, the 380 of `o`, at every
// size up to 30 px, so it takes that width; the light target leaves it at its own.
TEST(Autofit, BothAxesGiveAStemNearTheStandardWidthTheStandardWidth) {
  Fixture font("latin-boxes.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (uint32_t ppem : {9u, 11u, 12u, 14u, 17u, 20u, 24u, 30u}) {
    SCOPED_TRACE(ppem);
    Hinted h = hinted(font.face, glyph_of(font.face, 'H'), ppem, GFNT_HINT_MODE_AUTO_XY);
    Hinted o = hinted(font.face, glyph_of(font.face, 'o'), ppem, GFNT_HINT_MODE_AUTO_XY);
    Hinted light = hinted(font.face, glyph_of(font.face, 'H'), ppem, GFNT_HINT_MODE_AUTO);
    ASSERT_EQ(h.result, GFNT_OK);
    ASSERT_EQ(o.result, GFNT_OK);
    EXPECT_EQ(h.status, GFNT_HINT_STATUS_HINTED);
    EXPECT_EQ(x_extent(h), x_extent(o));
    EXPECT_NE(x_extent(light), x_extent(o));
    EXPECT_EQ(h.advance % 64, 0);
    EXPECT_EQ(top_of(h) % 64, 0);
  }
}

// A stem far from the standard width and three pixels or wider is a whole number of pixels across: f, 200 units, from
// 15 px.
TEST(Autofit, BothAxesPutAWideStemOnAWholeNumberOfPixels) {
  Fixture font("latin-boxes.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (uint32_t ppem : {15u, 16u, 17u, 20u, 24u, 32u}) {
    SCOPED_TRACE(ppem);
    Hinted f = hinted(font.face, glyph_of(font.face, 'f'), ppem, GFNT_HINT_MODE_AUTO_XY);
    Hinted light = hinted(font.face, glyph_of(font.face, 'f'), ppem, GFNT_HINT_MODE_AUTO);
    ASSERT_EQ(f.result, GFNT_OK);
    EXPECT_EQ(x_extent(f) % 64, 0);
    EXPECT_EQ(x_extent(light), (int32_t)((200 * ppem * 64 + 500) / 1000));
  }
}

// `latin-serifs.ttf`: a standard width of 60, a u at U+0253 (below) and three L shapes (stem 100..180, bar 0..70, bar end at 500) whose stem
// tops are 600, 633 and 634 units up, at U+0250..U+0252. Points: 0 (100, 0), 1 and 2 the stem top, 3 (180, 70), 4
// (500, 70), 5 (500, 0). Every value below is FreeType's too (`make check-oracle-autohint`).

// A stem top within 169/16 standard widths of the bar is a serif on it, and the bar keeps its height (105/64 at 24
// px); 634 units up it is not, and the bar is snapped to the standard width.
TEST(Autofit, BothAxesKeepABarsHeightOnlyUnderAStemTopWithinTenAndAHalfStandardWidths) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted close_one = hinted(font.face, glyph_of(font.face, 0x250), 24, GFNT_HINT_MODE_AUTO_XY);
  Hinted edge = hinted(font.face, glyph_of(font.face, 0x251), 24, GFNT_HINT_MODE_AUTO_XY);
  Hinted distant = hinted(font.face, glyph_of(font.face, 0x252), 24, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(close_one.points.size(), 6u);
  ASSERT_EQ(edge.points.size(), 6u);
  ASSERT_EQ(distant.points.size(), 6u);
  EXPECT_EQ(close_one.points[3].second, 105);
  EXPECT_EQ(edge.points[3].second, 105);
  EXPECT_EQ(distant.points[3].second, 90);
}

// A u whose left stem top lands on the bowl's bottom as a serif, while the right stem (a contour of its own, U+0253)
// links the same top edge down to its own bottom: the bowl keeps its height (105/64 at 24 px; snapped it would be 90).
TEST(Autofit, BothAxesKeepABowlsHeightUnderASerifWhoseEdgeAlsoLinksElsewhere) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted u = hinted(font.face, glyph_of(font.face, 0x253), 24, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(u.points.size(), 10u);
  EXPECT_EQ(u.points[3].second, 105);
  EXPECT_EQ(u.points[4].second, 105);
}

// A point less than 20/2048 em (|dx| + |dy|) after the one before it is weak, interpolated along its contour rather than
// between edges: the vertex of a V that follows a control point 8 units away (U+0254) is placed with its neighbours, at
// 99/64 at 12 px; 24 units away (U+0255) it is a strong point between the edges, at 92/64. FreeType agrees on both.
TEST(Autofit, APointNearTheOneBeforeItIsInterpolatedAlongItsContour) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (GFNT_HintMode mode : {GFNT_HINT_MODE_AUTO, GFNT_HINT_MODE_AUTO_XY}) {
    Hinted nearv = hinted(font.face, glyph_of(font.face, 0x254), 12, mode);
    Hinted farv = hinted(font.face, glyph_of(font.face, 0x255), 12, mode);
    ASSERT_EQ(nearv.points.size(), 8u);
    ASSERT_EQ(farv.points.size(), 8u);
    EXPECT_EQ(nearv.points[3].second, 99) << mode;
    EXPECT_EQ(farv.points[3].second, 92) << mode;
  }
}

// A letter whose mark FreeType keeps a pixel clear of the rest: one i, its dot 80 units above its stem, at U+00EC (i
// with grave) and at U+0256 (not such a letter). At 9 px the fitting leaves the dot's bottom at 335, 15/64 above the
// stem's top at 320; U+00EC's dot is moved up to 384, a pixel above it, and U+0256's stays. FreeType agrees on both.
TEST(Autofit, ALettersMarkIsKeptAPixelClearOfTheRestOfIt) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (GFNT_HintMode mode : {GFNT_HINT_MODE_AUTO, GFNT_HINT_MODE_AUTO_XY}) {
    Hinted marked = hinted(font.face, glyph_of(font.face, 0xEC), 9, mode);
    Hinted plain = hinted(font.face, glyph_of(font.face, 0x256), 9, mode);
    ASSERT_EQ(marked.points.size(), 8u);
    ASSERT_EQ(plain.points.size(), 8u);
    EXPECT_EQ(marked.points[1].second, 320) << mode;
    EXPECT_EQ(marked.points[4].second, 384) << mode;
    EXPECT_EQ(plain.points[4].second, 335) << mode;
  }
}

// A bar from 14 units under the baseline, 182 tall (U+0257): the baseline zone pulls its bottom up about 17/64 at 20
// px, and from three pixels its width is rounded as if it were shorter by (30 - 20) / 20 of that pull, so its scaled
// 227/64 goes to three pixels and not four; at 19 px the same. FreeType agrees.
TEST(Autofit, BothAxesGiveUpPartOfAZonesPullOnAStemFromThreePixels) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (uint32_t ppem : {19u, 20u}) {
    Hinted bar = hinted(font.face, glyph_of(font.face, 0x257), ppem, GFNT_HINT_MODE_AUTO_XY);
    ASSERT_EQ(bar.points.size(), 4u);
    EXPECT_EQ(bar.points[0].second, 0) << ppem;
    EXPECT_EQ(bar.points[1].second, 192) << ppem;
  }
}

// An E whose arm ends are at 599, 580 and 610, its arms 142 units thick (U+0258). At 16 px an arm is fitted more
// than a pixel and a half thick, so its end is an edge; the top and bottom ends, 11 units apart, are grouped as one,
// and every point on it takes the edge's place, 512, rather than keeping its own 11 units from the other. FreeType
// agrees, and puts the middle end there too.
TEST(Autofit, BothAxesPutEveryPointOfAnArmEndEdgeOnTheEdge) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted e = hinted(font.face, glyph_of(font.face, 0x258), 16, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(e.points.size(), 12u);
  EXPECT_EQ(e.points[2].first, 512);
  EXPECT_EQ(e.points[6].first, 512);
  EXPECT_EQ(e.points[10].first, 512);
}

// The same E at 10 px, where an arm is fitted under a pixel and a half thick: its ends are no edges, and each moves
// with the stem by its own scaled place (324, 312, 332), rather than the bottom one being grouped with the top.
TEST(Autofit, BothAxesMoveAThinArmsEndWithTheStem) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted e = hinted(font.face, glyph_of(font.face, 0x258), 10, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(e.points.size(), 12u);
  EXPECT_EQ(e.points[2].first, 324);
  EXPECT_EQ(e.points[6].first, 312);
  EXPECT_EQ(e.points[10].first, 332);
}

// A stem 6 units right of the origin, its xMin its left side bearing (U+025A): at 17 px the fitting puts its left
// side at -6/64, left of the origin, so the outline moves a pixel right, to 58. A point further left, 2 units right of
// the origin (U+025B), changes nothing: the stem still goes to 58 and the point to 53, not -11. FreeType agrees.
TEST(Autofit, BothAxesKeepALeftBearingAStemBeganWith) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted stem = hinted(font.face, glyph_of(font.face, 0x25A), 17, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(stem.points.size(), 4u);
  EXPECT_EQ(stem.points[0].first, 58);
  EXPECT_EQ(stem.points[2].first, 123);
  Hinted further = hinted(font.face, glyph_of(font.face, 0x25B), 17, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(further.points.size(), 7u);
  EXPECT_EQ(further.points[0].first, 58);
  EXPECT_EQ(further.points[4].first, 53);
}

// One box from 200 units under the baseline, 10 above the descender zone, at U+025C and at U+00C7 (C with cedilla),
// which FreeType fits without the descender zone: at 13 px the first box's bottom goes to the zone, -192, and the
// second's keeps its stem's own place, -160. In both targets. FreeType agrees.
TEST(Autofit, BothTargetsFitACedillaLetterWithoutTheDescenderZone) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (GFNT_HintMode mode : {GFNT_HINT_MODE_AUTO, GFNT_HINT_MODE_AUTO_XY}) {
    Hinted zone = hinted(font.face, glyph_of(font.face, 0x25C), 13, mode);
    Hinted cedilla = hinted(font.face, glyph_of(font.face, 0xC7), 13, mode);
    ASSERT_EQ(zone.points.size(), 4u);
    ASSERT_EQ(cedilla.points.size(), 4u);
    EXPECT_EQ(zone.points[0].second, -192);
    EXPECT_EQ(cedilla.points[0].second, -160);
  }
}

// A corner between two diagonals is weak when they keep one quadrant, however sharp: U+025D's point 3 turns 74 degrees
// and is fitted along its contour, to 369 at 11 px (between the edges it went to 366). One where the contour turns back
// in y is strong, however short its leg: U+025E's point 1, on a leg of 13 units, is fitted between the baseline and
// the bar to 126 (118 once x is fitted too); along its contour it went to 150. FreeType agrees.
TEST(Autofit, BothTargetsTakeACornerAsWeakOnlyWithinOneQuadrant) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (GFNT_HintMode mode : {GFNT_HINT_MODE_AUTO, GFNT_HINT_MODE_AUTO_XY}) {
    Hinted same = hinted(font.face, glyph_of(font.face, 0x25D), 11, mode);
    Hinted back = hinted(font.face, glyph_of(font.face, 0x25E), 11, mode);
    ASSERT_EQ(same.points.size(), 9u);
    ASSERT_EQ(back.points.size(), 8u);
    EXPECT_EQ(same.points[3].second, 369);
    EXPECT_EQ(back.points[1].second, mode == GFNT_HINT_MODE_AUTO ? 126 : 118);
  }
}

// A segment joins an edge under a fifth of the standard width away, measured in font units: U+025F's bar underside is
// at 440 between its stems and at 451 under its flags, 11 units, one edge. At 8 px both 11 and the limit of 12 scale
// to the same 64ths, and a comparison after rounding kept them apart (the counter's top at 226, the flags at 232).
// FreeType agrees.
TEST(Autofit, BothTargetsJoinASegmentToAnEdgeByItsDistanceInFontUnits) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (GFNT_HintMode mode : {GFNT_HINT_MODE_AUTO, GFNT_HINT_MODE_AUTO_XY}) {
    Hinted s = hinted(font.face, glyph_of(font.face, 0x25F), 8, mode);
    ASSERT_EQ(s.points.size(), 12u);
    EXPECT_EQ(s.points[1].second, 232);
    EXPECT_EQ(s.points[9].second, 232);
  }
}

// An edge takes its position from its first segment, and a contour's first segment is the one that holds its first
// point when the contour starts inside a run: U+0260's underside is a segment at 0 across the first point and one at
// 10, one edge at 0, so its bar is 150 units tall: 131/64 at 13 px in both targets. From the segment at 10 it was 122.
// FreeType agrees.
TEST(Autofit, BothTargetsPlaceAnEdgeByTheSegmentHoldingTheFirstPoint) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (GFNT_HintMode mode : {GFNT_HINT_MODE_AUTO, GFNT_HINT_MODE_AUTO_XY}) {
    Hinted s = hinted(font.face, glyph_of(font.face, 0x260), 13, mode);
    ASSERT_EQ(s.points.size(), 7u);
    EXPECT_EQ(s.points[2].second, 131);
  }
}

// An x segment is an edge only from a pixel long, its length taken on the scaled outline (with the corrected y scale)
// from halfway along the leg before it to halfway along the leg after it. U+0261's counter side is a curve 60 units
// tall at 200 with legs 40 units tall either side, 100 in all, which at 9 px is under a pixel: no edge, so the bowl's
// right side goes to 126 (as an edge with that side it went to 136). FreeType agrees.
TEST(Autofit, BothAxesDropASegmentUnderAPixelWithHalfItsLegs) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, 0x261), 9, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(s.points.size(), 14u);
  EXPECT_EQ(s.points[2].first, 126);
  EXPECT_EQ(s.points[10].first, 122);
}

// The same length makes a lone round segment an edge: U+0262 is an arm whose serif ends in a round segment 26 units
// tall between legs of 12 and 13, 38.5 in all, which at 32 px is over a pixel; the whole outline then sits at 496
// (left out, the serif's end was no edge and the outline started at 512). FreeType agrees.
TEST(Autofit, BothAxesKeepASegmentFromAPixelWithHalfItsLegs) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, 0x262), 32, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(s.points.size(), 10u);
  EXPECT_EQ(s.points[0].first, 496);
  EXPECT_EQ(s.points[4].first, 1024);
}

// Flat or round makes no difference, and a long leg counts half: U+0264's flat side is 40 units tall, with a flat
// top and a diagonal leg 100 units tall below it, 90 in all, so at 14 px it is an edge and its points go to 256.
// Measured by the side alone (31/64 of a pixel) it was left out. FreeType agrees.
TEST(Autofit, BothAxesKeepAFlatSegmentThatHalfItsLongLegMakesAPixel) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, 0x264), 14, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(s.points.size(), 6u);
  EXPECT_EQ(s.points[1].first, 256);
  EXPECT_EQ(s.points[2].first, 256);
}

// A point near the one its run starts at takes that point's vector: U+0265's foot slab has a point 6 units in from
// each corner along its top, so the right end's corner, which follows its point, has the vector (6, -36) from it, no
// vertical, and the right end is no segment; it moves with the stem, to 548 at 32 px (as a segment it went to 512, a
// whole pixel). The left end's point follows its corner and changes nothing. FreeType agrees.
TEST(Autofit, BothAxesGiveANearPointTheVectorOfItsRunsFirstPoint) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, 0x265), 32, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(s.points.size(), 10u);
  EXPECT_EQ(s.points[8].first, 548);
  EXPECT_EQ(s.points[9].first, 548);
  EXPECT_EQ(s.points[0].first, 32);
}

// A letter's extreme is the run at its height widened by the points that join it: latin-runs.ttf's e, s, c, u and v
// end in a run at 530 (off, on, off) and an on-curve point 6 below and 50 along, which joins (6 is under a twentieth of
// its distance from the run's first point), so the run's on-curve points span 180 units and the top is flat. The five
// flat tops at 530 outvote x and z at 500, and o's round 512 below them puts the zone at 521, its reference and its
// overshoot one: at 18 px x's flat top and e's are both at 640. Read as round, the zone was 500 with an overshoot to 530
// and e stood half a pixel above x. FreeType agrees, at every size from 8 to 40 px.
TEST(Autofit, ALetterTopIsTheRunAtItsHeightWidenedByThePointsThatJoinIt) {
  Fixture font("latin-runs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (uint32_t cp : {U'x', U'e', U'o'}) {
    Hinted s = hinted(font.face, glyph_of(font.face, cp), 18);
    int32_t top = INT32_MIN;
    for (const auto & p : s.points) {
      top = p.second > top ? p.second : top;
    }
    EXPECT_EQ(top, 640) << "U+" << std::hex << cp;
  }
}

// The Latin small-bottom zone is read from n r x z o e s c: in latin-runs.ttf x, z, n and r stand on feet at -30 and
// e, s and c on the baseline, so the four feet are the reference, and o's round bottom at -12, on the wrong side of it,
// takes both to -21. At 20 px x's foot is in that zone, on the baseline pixel (0). Without n the baseline letters were
// the reference and the overshoot -12, and x's foot, 30 units under it, was left at -12/64. FreeType agrees.
TEST(Autofit, TheLatinSmallBottomZoneIsReadFromNRXZOESC) {
  Fixture font("latin-runs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, U'x'), 20);
  ASSERT_EQ(s.points.size(), 4u);
  EXPECT_EQ(s.points[0].second, 0);
}

// A zone that holds another zone's reference fits nothing: in latin-overlap.ttf the capital bottom zone runs from 0 to
// O's overshoot at -14, and the small-bottom zone has its reference at -10 (x, z, n and r on feet there), inside it. So
// U+0268, a box from -4, nearer the capital zone's reference, goes to the small zone: at 52 px its bottom is at -64.
// With the capital zone on it stayed at 0. FreeType agrees, at every size from 8 to 60 px.
TEST(Autofit, AZoneHoldingAnotherZonesReferenceFitsNothing) {
  Fixture font("latin-overlap.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, 0x268), 52);
  ASSERT_EQ(s.points.size(), 4u);
  EXPECT_EQ(s.points[0].second, -64);
  EXPECT_EQ(s.points[3].second, -64);
}

// `latin-pairs.ttf`: the Latin boxes with a 60-unit o and, from U+0250, a long bottom (x 0 to 700) with a bar over its
// middle (100 to 600) and feet at its ends. Points 0 and 7 are the bottom, 1, 2, 5 and 6 the feet's top, 3 and 4 the
// bar's top. Every value below, at 28 px in the normal target, is FreeType's.

// The bottom pairs with the bar, not the nearer feet: a distance costs nothing up to the widest stem of the standard
// letter, so the longer overlap wins. The bar is snapped to the standard width (617 - 512 = 105) and the feet, a serif
// of their link's partner, hang 30 units under its top (564). Pairing the feet, the bar stayed at its own 70 (606).
TEST(Autofit, ASegmentPairsByOverlapWithinTheWidestStandardStem) {
  Fixture font("latin-pairs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, 0x250), 28, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(s.points.size(), 8u);
  EXPECT_EQ(s.points[0].second, 512);
  EXPECT_EQ(s.points[1].second, 564);
  EXPECT_EQ(s.points[3].second, 617);
}

// On the baseline the bar is aligned from the zone and snapped: the feet's top is a serif on the bar's top from below,
// which keeps no width (bar 105, feet 52). Taken as a serif of the bottom, it kept the bar at 70 and the feet at 17.
TEST(Autofit, ASerifFromBelowLeavesAZoneStemSnapped) {
  Fixture font("latin-pairs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, 0x251), 28, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(s.points.size(), 8u);
  EXPECT_EQ(s.points[1].second, 52);
  EXPECT_EQ(s.points[3].second, 105);
}

// A serif follows its base only within 64 + 16: U+0253's bar top is 46 units (79/64) over the feet's at 28 px and
// carries them (530 under a bar at 617), where at 80/64 or more they are placed between the edges.
TEST(Autofit, ASerifFollowsItsBaseWithinAPixelAndAQuarter) {
  Fixture font("latin-pairs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, 0x253), 28, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(s.points.size(), 8u);
  EXPECT_EQ(s.points[1].second, 530);
  EXPECT_EQ(s.points[3].second, 617);
}

// A serif landing on a stem's lower edge from above keeps the width of a stem placed from that edge, not of one aligned
// from a zone: U+0254 and U+0255 are a bar 40 tall whose ends are raised from below to 20. On the baseline the bar is
// snapped (105); off the zones it is centred as if snapped, which puts its bottom on a pixel (512), and keeps its own
// 70 (582).
TEST(Autofit, ASerifOnTheLowerEdgeKeepsAFreeStemsWidthOnly) {
  Fixture font("latin-pairs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted zone = hinted(font.face, glyph_of(font.face, 0x254), 28, GFNT_HINT_MODE_AUTO_XY);
  Hinted free = hinted(font.face, glyph_of(font.face, 0x255), 28, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(zone.points.size(), 8u);
  ASSERT_EQ(free.points.size(), 8u);
  EXPECT_EQ(zone.points[1].second, 105);
  EXPECT_EQ(free.points[5].second, 512);
  EXPECT_EQ(free.points[1].second, 582);
}

// The distance a pair is not charged for is the standard letter's widest stem: U+0256 has feet 10 tall under a bar
// 100 tall. With the o's strokes all 60 the bottom pairs with the feet (snapped to 56: 536 to 592); with its bottom
// stroke 90 (`latin-pairs-wide.ttf`) it pairs with the bar, and the feet hang from it (530).
TEST(Autofit, ThePairingDistanceIsTheWidestStandardStem) {
  Fixture thin("latin-pairs.ttf");
  Fixture wide("latin-pairs-wide.ttf");
  ASSERT_EQ(thin.result, GFNT_OK);
  ASSERT_EQ(wide.result, GFNT_OK);
  Hinted t = hinted(thin.face, glyph_of(thin.face, 0x256), 28, GFNT_HINT_MODE_AUTO_XY);
  Hinted w = hinted(wide.face, glyph_of(wide.face, 0x256), 28, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(t.points.size(), 8u);
  ASSERT_EQ(w.points.size(), 8u);
  EXPECT_EQ(t.points[0].second, 536);
  EXPECT_EQ(t.points[1].second, 592);
  EXPECT_EQ(w.points[1].second, 530);
}

// A stem under 80/64 whose round edge is the one its width is measured against is 64/64, not the least of 56: U+0258,
// a bar 20 tall off the zones, flat below and round above, is 516 to 580 at 28 px.
TEST(Autofit, AFreeStemWithARoundUpperEdgeIsAPixelUnder80) {
  Fixture font("latin-pairs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, 0x258), 28, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(s.points.size(), 7u);
  EXPECT_EQ(s.points[0].second, 516);
  EXPECT_EQ(s.points[3].second, 580);
}

// A segment that ends off the curve is round unless its on-curve points span a fourteenth of an em, in whole units:
// U+0259 and U+025A are a stem 20 wide whose right side starts at a control point and runs 70 and 71 units on the
// curve. At 36 px the first is round (64/64 wide, its right side at 132) and the second flat (56, at 124).
TEST(Autofit, ASegmentOffTheCurveIsFlatFromAFourteenthOfAnEm) {
  Fixture font("latin-pairs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted round = hinted(font.face, glyph_of(font.face, 0x259), 36, GFNT_HINT_MODE_AUTO_XY);
  Hinted flat = hinted(font.face, glyph_of(font.face, 0x25A), 36, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(round.points.size(), 7u);
  ASSERT_EQ(flat.points.size(), 7u);
  EXPECT_EQ(round.points[0].first, 68);
  EXPECT_EQ(round.points[3].first, 132);
  EXPECT_EQ(flat.points[0].first, 68);
  EXPECT_EQ(flat.points[3].first, 124);
}

// With no o in the cmap the standard letter is O: in `latin-pairs-no-small-o.ttf` it is a filled ellipse whose one stem
// is 724 units, so U+0256's bottom pairs with its bar of 100 and the feet hang from it (530 at 28 px), where with the
// 60-unit o of latin-pairs.ttf the bottom pairs with the feet (592).
TEST(Autofit, TheCapitalIsTheStandardLetterWhenTheSmallOneIsMissing) {
  Fixture font("latin-pairs-no-small-o.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, 0x256), 28, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(s.points.size(), 8u);
  EXPECT_EQ(s.points[0].second, 512);
  EXPECT_EQ(s.points[1].second, 530);
}

// `latin-pairs-no-o.ttf` has an empty o, so no standard stem: a pair's distance is charged in full and a width is
// snapped to nothing past the least. U+0257's feet are 10 tall under a bar 32 tall, off the zones: the bottom pairs with
// the bar (32 units and the bar's overlap against 10 and the feet's), so at 28 px the feet hang 17/64 over the bottom
// rather than being a stem of 56; at 38 px the bar keeps its own 80/64 (754 to 834), where the default standard width
// of 50/2048 em would have made it 58.
TEST(Autofit, AFaceWithNoStandardStemChargesDistanceInFullAndKeepsWidths) {
  Fixture font("latin-pairs-no-o.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted small = hinted(font.face, glyph_of(font.face, 0x257), 28, GFNT_HINT_MODE_AUTO_XY);
  Hinted large = hinted(font.face, glyph_of(font.face, 0x257), 38, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(small.points.size(), 8u);
  ASSERT_EQ(large.points.size(), 8u);
  EXPECT_EQ(small.points[0].second, 516);
  EXPECT_EQ(small.points[1].second, 533);
  EXPECT_EQ(large.points[0].second, 754);
  EXPECT_EQ(large.points[3].second, 834);
}

// A segment has no least length: U+0266 is a roof whose top is a plateau 9 units long (at 1000 per em, the near
// distance) in the x-height zone, which takes it, so at 12 px its top is at 384 in both targets. Left out as shorter
// than a hundredth of an em, it was placed between the other edges instead. FreeType agrees.
TEST(Autofit, BothTargetsTakeAPlateauOfAnyLengthAsASegment) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (GFNT_HintMode mode : {GFNT_HINT_MODE_AUTO, GFNT_HINT_MODE_AUTO_XY}) {
    Hinted s = hinted(font.face, glyph_of(font.face, 0x266), 12, mode);
    ASSERT_EQ(s.points.size(), 6u);
    EXPECT_EQ(s.points[2].second, 384);
    EXPECT_EQ(s.points[3].second, 384);
  }
}

// A point's incoming direction is its predecessor's outgoing one: U+0267 joins two stems along the bottom through a
// flat run (230 off, 260 on, 290 off at y 100) whose first point follows a near point at (226, 97). That point takes
// the vector of the point before it, which is no horizontal, so the run's middle point has no straight run into it and
// is strong: at 17 px it is fitted between the x edges, at 268 (as a weak point along the contour it went to 270).
// FreeType agrees.
TEST(Autofit, BothAxesTakeAPointsIncomingDirectionFromItsPredecessor) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, 0x267), 17, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(s.points.size(), 18u);
  EXPECT_EQ(s.points[7].first, 268);
}

// With one x edge the advance is the scaled one, rounded: U+0263's round outer side, 20 units from its advance of
// 600, is its only x edge, and at 12 px the advance is 448 (from that edge it was 512). FreeType agrees.
TEST(Autofit, BothAxesKeepTheRoundedAdvanceOfAGlyphWithOneXEdge) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, 0x263), 12, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(s.points.size(), 8u);
  EXPECT_EQ(s.advance, 448);
}

// Three stems, each a contour of its own (U+0259), 200 and 300 units apart: the third is placed from the anchor, the
// first. At 11 px its left side goes to 392; from the second it went to 328. FreeType agrees.
TEST(Autofit, BothAxesPlaceAStemOfItsOwnContourFromTheAnchor) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, 0x259), 11, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(s.points.size(), 12u);
  EXPECT_EQ(s.points[8].first, 392);
}

// An m whose stems' left sides are 250 and 256 units apart (latin-pairs.ttf U+025B, six x edges): at 14 px the gaps
// differ by under 8/64, and the third stem is moved to make them equal, its left side to 517 (from the anchor, 453).
// At 21 px they differ by 8/64 exactly, and it stays where the anchor puts it, 690 (evened, 626). FreeType agrees.
TEST(Autofit, BothAxesEvenAnMsStemsWhenTheirGapsDifferByUnderAnEighthOfAPixel) {
  Fixture font("latin-pairs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted small = hinted(font.face, glyph_of(font.face, 0x25B), 14, GFNT_HINT_MODE_AUTO_XY);
  Hinted large = hinted(font.face, glyph_of(font.face, 0x25B), 21, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(small.points.size(), 12u);
  ASSERT_EQ(large.points.size(), 12u);
  EXPECT_EQ(small.points[0].first, 5);
  EXPECT_EQ(small.points[8].first, 261);
  EXPECT_EQ(small.points[4].first, 517);
  EXPECT_EQ(small.points[3].first, 571);
  EXPECT_EQ(large.points[8].first, 306);
  EXPECT_EQ(large.points[4].first, 690);
}

// The same m with the third stem 270 units from the second (U+025C), and U+025B with a dot beside it (U+025E, eight x
// edges): at 14 px the third stem is placed from the anchor, its left side at 453. FreeType agrees.
TEST(Autofit, BothAxesPlaceAnUnevenOrDottedMsThirdStemFromTheAnchor) {
  Fixture font("latin-pairs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted uneven = hinted(font.face, glyph_of(font.face, 0x25C), 14, GFNT_HINT_MODE_AUTO_XY);
  Hinted dotted = hinted(font.face, glyph_of(font.face, 0x25E), 14, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(uneven.points.size(), 12u);
  ASSERT_EQ(dotted.points.size(), 16u);
  EXPECT_EQ(uneven.points[4].first, 453);
  EXPECT_EQ(dotted.points[4].first, 453);
}

// An m with feet (U+025D, twelve x edges): the stems' left sides are 250 units apart and the feet's are not (the first
// stem's left foot is 90 out, the others 60). The stems are what is measured, and at 14 px the third stem and both its
// feet move by 64, its left side to 581 and its feet's ends to 522 and 704. FreeType agrees.
TEST(Autofit, BothAxesEvenAnMWithFeetByItsStemsAndMoveTheFeet) {
  Fixture font("latin-pairs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, 0x25D), 14, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(s.points.size(), 24u);
  EXPECT_EQ(s.points[2].first, 69);
  EXPECT_EQ(s.points[18].first, 325);
  EXPECT_EQ(s.points[10].first, 581);
  EXPECT_EQ(s.points[8].first, 522);
  EXPECT_EQ(s.points[6].first, 704);
}

// A lone stem 60 units wide at 83 (latin-pairs.ttf U+025F): at 17 px its centre is halfway between the middle of a
// pixel and the one right of it, and as the anchor in x it goes to the left one, its sides at 58 and 123 (122 and 187
// taking the right). FreeType agrees.
TEST(Autofit, BothAxesCentreAnAnchorStemHalfwayBetweenPixelsOnTheLowerOne) {
  Fixture font("latin-pairs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, 0x25F), 17, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(s.points.size(), 4u);
  EXPECT_EQ(s.points[0].first, 58);
  EXPECT_EQ(s.points[2].first, 123);
}

// In y a free bar halfway between two pixels goes to the upper one: a bar 60 units tall at 306 (U+0260), off the
// zones, at 17 px has its bottom at 376 in both targets (312 taking the lower). FreeType agrees.
TEST(Autofit, AFreeBarHalfwayBetweenPixelsInYTakesTheUpperOne) {
  Fixture font("latin-pairs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (GFNT_HintMode mode : {GFNT_HINT_MODE_AUTO, GFNT_HINT_MODE_AUTO_XY}) {
    Hinted s = hinted(font.face, glyph_of(font.face, 0x260), 17, mode);
    ASSERT_EQ(s.points.size(), 4u);
    EXPECT_EQ(s.points[0].second, 376);
    EXPECT_EQ(s.points[1].second, 444);
  }
}

// The same stems at 20 px: the third's right side moves from 742/64 to 704/64, and its bearing of 26/64 rounds the
// advance to 704, onto the edge; a glyph that began with a right bearing keeps one, so the advance is 768. FreeType
// agrees.
TEST(Autofit, BothAxesKeepARightBearingTheRightmostEdgeBeganWith) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted s = hinted(font.face, glyph_of(font.face, 0x259), 20, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(s.points.size(), 12u);
  EXPECT_EQ(s.points[10].first, 704);
  EXPECT_EQ(s.advance, 768);
}

// A bottom zone other than the baseline does not pull so: an Arabic box from the descender (-300) to 450, whose
// bottom the zone moves up 13/64 at 14 px, keeps its scaled 672/64 rounded to eleven pixels (top at 448, not 384).
TEST(Autofit, BothAxesTakeNoPullFromADescenderZone) {
  Fixture font("latin-greek-boxes.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted box = hinted(font.face, glyph_of(font.face, 0x62C), 14, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(box.points.size(), 4u);
  EXPECT_EQ(box.points[0].second, -256);
  EXPECT_EQ(box.points[1].second, 448);
}

// From three pixels a bar with such a serif is snapped like any other: at 48 px the 215/64 bar goes to the standard
// width's 187, not to 192.
TEST(Autofit, BothAxesSnapAKeptBarFromThreePixels) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted l = hinted(font.face, glyph_of(font.face, 0x250), 48, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(l.points.size(), 6u);
  EXPECT_EQ(l.points[3].second, 187);
}

// In x the bar end is a serif of the stem with nothing placed beyond it. Fitted at most a pixel and a half tall in y it
// moves with the stem (12 px: 246/64 right of the stem's right side, its scaled distance); taller, it is placed from the
// stem's left side in half pixels (24 px).
TEST(Autofit, BothAxesMoveAShortBarEndWithItsStemAndPutATallOneOnHalfPixels) {
  Fixture font("latin-serifs.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted small = hinted(font.face, glyph_of(font.face, 0x250), 12, GFNT_HINT_MODE_AUTO_XY);
  Hinted large = hinted(font.face, glyph_of(font.face, 0x250), 24, GFNT_HINT_MODE_AUTO_XY);
  ASSERT_EQ(small.points.size(), 6u);
  ASSERT_EQ(large.points.size(), 6u);
  EXPECT_EQ(small.points[4].first - small.points[3].first, 246);
  EXPECT_EQ(large.points[4].first - large.points[0].first, 19 * 32);
}

TEST(Autofit, TheSameGlyphAskedTwiceGivesTheSameOutline) {
  Fixture font("latin-boxes.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (char letter : {'H', 'o', 'p', 'd'}) {
    Hinted a = hinted(font.face, glyph_of(font.face, letter), 14);
    Hinted b = hinted(font.face, glyph_of(font.face, letter), 14);
    ASSERT_EQ(a.result, GFNT_OK);
    EXPECT_EQ(a.points, b.points) << letter;
    EXPECT_EQ(a.advance, b.advance) << letter;
  }
}

TEST(Autofit, ACffAndATypeOneFaceAreFittedToo) {
  for (const char * name : {"cff-hints.otf", "type1.pfb", "basic.ttf"}) {
    Fixture font(name);
    ASSERT_EQ(font.result, GFNT_OK) << name;
    size_t glyphs = 0;
    ASSERT_EQ(gfnt_face_num_glyphs(font.face, &glyphs, nullptr), GFNT_OK);
    for (uint32_t g = 0; g < glyphs && g < 6; ++g) {
      GFNT_Outline * plain = nullptr;
      if (gfnt_face_glyph_outline(font.face, g, nullptr, nullptr, &plain, nullptr) != GFNT_OK) {
        continue;
      }
      Hinted h = hinted(font.face, g, 12);
      ASSERT_EQ(h.result, GFNT_OK) << name << " glyph " << g;
      EXPECT_EQ(h.status, GFNT_HINT_STATUS_HINTED) << name << " glyph " << g;
      EXPECT_EQ(h.points.size(), gfnt_outline_point_count(plain)) << name << " glyph " << g;
      EXPECT_EQ(h.contours, gfnt_outline_contour_count(plain)) << name << " glyph " << g;
      EXPECT_EQ(h.advance % 64, 0) << name << " glyph " << g;
      gfnt_outline_destroy(plain);
    }
  }
}

TEST(Autofit, AFaceWithNoLettersIsStillFittedFromWhatItHas) {
  // basic.ttf has A and B only: no zone is known and no stem width, and the glyphs are scaled and kept whole.
  Fixture font("basic.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted a = hinted(font.face, glyph_of(font.face, 'A'), 17);
  ASSERT_EQ(a.result, GFNT_OK);
  EXPECT_EQ(a.status, GFNT_HINT_STATUS_HINTED);
  EXPECT_FALSE(a.points.empty());
}

TEST(Autofit, ASizeOfZeroAndAGlyphThatIsNotThereAreRefused) {
  Fixture font("latin-boxes.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  GFNT_HintContext * context = nullptr;
  EXPECT_EQ(gfnt_hint_context_create(font.face, 0, GFNT_HINT_VERSION_AUTO, GFNT_HINT_MODE_AUTO, nullptr, &context,
      nullptr), GFNT_ERR_INVALID);
  ASSERT_EQ(gfnt_hint_context_create(font.face, 12, GFNT_HINT_VERSION_AUTO, GFNT_HINT_MODE_AUTO, nullptr, &context,
      nullptr), GFNT_OK);
  GFNT_Outline * outline = nullptr;
  EXPECT_NE(gfnt_face_hinted_outline(font.face, context, 100000, nullptr, &outline, nullptr, nullptr, nullptr), GFNT_OK);
  gfnt_hint_context_destroy(context);
}

TEST(Autofit, TheFontsOwnProgramIsStillWhatTheOtherModesRun) {
  // GFNT_HINT_MODE_FONT on a glyf face runs its program and not the automatic hinter: the two differ on a face
  // whose tops the program leaves where scaling puts them.
  Fixture font("latin-boxes.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted automatic = hinted(font.face, glyph_of(font.face, 'H'), 11, GFNT_HINT_MODE_AUTO);
  Hinted programmed = hinted(font.face, glyph_of(font.face, 'H'), 11, GFNT_HINT_MODE_FONT);
  ASSERT_EQ(automatic.result, GFNT_OK);
  ASSERT_EQ(programmed.result, GFNT_OK);
  EXPECT_EQ(top_of(automatic), 8 * 64);
  EXPECT_EQ(programmed.status, GFNT_HINT_STATUS_UNHINTED_NO_PROGRAM);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

TEST(Autofit, AGreekLetterIsFittedToTheGreekZonesAndALatinOneToTheLatinZones) {
  // Latin capitals reach 700 and small letters 500; the Greek ones 740 and 560. At 8 ppem the Greek
  // small-letter tops are 4.5 px and are fitted to a whole pixel by their own zone; under the Latin zones they
  // are 60 units from the nearest, outside the fortieth of an em that an edge is aligned within, and stay
  // where the scale leaves them.
  Fixture font("latin-greek-boxes.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (uint32_t ppem : {8u, 9u, 11u, 12u, 17u}) {
    SCOPED_TRACE(ppem);
    for (char32_t letter : {U'ι', U'π', U'Γ', U'Ε', U'β', U'ο', U'γ'}) {
      Hinted h = hinted(font.face, glyph_of(font.face, letter), ppem);
      ASSERT_EQ(h.result, GFNT_OK);
      EXPECT_EQ(top_of(h) % 64, 0) << (unsigned)letter << " top " << top_of(h);
      EXPECT_EQ(bottom_of(h) % 64, 0) << (unsigned)letter << " bottom " << bottom_of(h);
    }
  }
}

TEST(Autofit, AFaceWithNoGreekLettersIsFittedWithTheLatinZones) {
  Fixture font("latin-boxes.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Hinted h = hinted(font.face, glyph_of(font.face, U'H'), 12);
  ASSERT_EQ(h.result, GFNT_OK);
  EXPECT_EQ(top_of(h) % 64, 0);
}

TEST(Autofit, AHebrewLetterIsFittedToTheHebrewZones) {
  // The Hebrew letters reach 640 and the final forms -250, heights no Latin zone has, and the script has no
  // x-height to correct the scale by: the top, the baseline and the descender land on whole pixels by their
  // own zones.
  Fixture font("latin-greek-boxes.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (uint32_t ppem : {8u, 9u, 11u, 12u, 17u}) {
    SCOPED_TRACE(ppem);
    for (char32_t letter : {U'ב', U'ד', U'ר', U'ם', U'ך', U'ק'}) {
      Hinted h = hinted(font.face, glyph_of(font.face, letter), ppem);
      ASSERT_EQ(h.result, GFNT_OK);
      EXPECT_EQ(top_of(h) % 64, 0) << (unsigned)letter << " top " << top_of(h);
      EXPECT_EQ(bottom_of(h) % 64, 0) << (unsigned)letter << " bottom " << bottom_of(h);
    }
  }
}

TEST(Autofit, AnArabicLetterIsFittedToTheArabicZones) {
  // The tall letters reach 900, the others 450 and the hanging ones -300: no Latin zone is there, and the
  // script has no x-height, so the scale is left as it is and each end lands on a whole pixel by its own zone.
  Fixture font("latin-greek-boxes.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (uint32_t ppem : {8u, 9u, 11u, 12u, 17u}) {
    SCOPED_TRACE(ppem);
    for (char32_t letter : {U'ا', U'ل', U'د', U'ج', U'ع'}) {
      Hinted h = hinted(font.face, glyph_of(font.face, letter), ppem);
      ASSERT_EQ(h.result, GFNT_OK);
      EXPECT_EQ(bottom_of(h) % 64, 0) << (unsigned)letter << " bottom " << bottom_of(h);
    }
    for (char32_t letter : {U'ا', U'ل'}) {
      Hinted h = hinted(font.face, glyph_of(font.face, letter), ppem);
      EXPECT_EQ(top_of(h) % 64, 0) << (unsigned)letter << " top " << top_of(h);
    }
  }
}

TEST(Autofit, AGeorgianLetterIsFittedToTheGeorgianZones) {
  // The round letters reach 552 and the tall ones 780: the script has an x-height of its own, which
  // corrects the scale, so each end lands on a whole pixel by its own zone.
  Fixture font("latin-greek-boxes.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (uint32_t ppem : {8u, 9u, 11u, 12u, 17u}) {
    SCOPED_TRACE(ppem);
    for (char32_t letter : {U'ბ', U'მ', U'თ', U'გ', U'ფ'}) {
      Hinted h = hinted(font.face, glyph_of(font.face, letter), ppem);
      ASSERT_EQ(h.result, GFNT_OK);
      EXPECT_EQ(top_of(h) % 64, 0) << (unsigned)letter << " top " << top_of(h);
      EXPECT_EQ(bottom_of(h) % 64, 0) << (unsigned)letter << " bottom " << bottom_of(h);
    }
  }
}

TEST(Autofit, AnArmenianLetterIsFittedToTheArmenianZones) {
  // The capitals reach 690, the tall letters 770 and the small ones 500, heights no Latin zone of this face
  // has: each end lands on a whole pixel by its own zone.
  Fixture font("latin-greek-boxes.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (uint32_t ppem : {8u, 9u, 11u, 12u, 17u}) {
    SCOPED_TRACE(ppem);
    for (char32_t letter : {U'Բ', U'Ա', U'ե', U'ո', U'ա', U'բ'}) {
      Hinted h = hinted(font.face, glyph_of(font.face, letter), ppem);
      ASSERT_EQ(h.result, GFNT_OK);
      EXPECT_EQ(top_of(h) % 64, 0) << (unsigned)letter << " top " << top_of(h);
      EXPECT_EQ(bottom_of(h) % 64, 0) << (unsigned)letter << " bottom " << bottom_of(h);
    }
  }
}
