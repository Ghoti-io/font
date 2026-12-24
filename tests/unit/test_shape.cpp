/**
 * @file
 *
 * Shaping: the lookups, the order they run in, and what the run comes back as.
 *
 * Four kinds of test, in the order of what each can find:
 *
 *   * **Hand-worked** answers on the two layout fixtures, each derived from the
 *     specification and the fixture's own tables, with the arithmetic in a
 *     comment. These are the only expectations in this file that nobody else
 *     computed.
 *   * **The golden file**, which is what HarfBuzz says every case of both
 *     fixtures shapes to (`tests/data/golden/shape.txt`, written by the
 *     differential and checked against the container by `make check-oracle-hb`).
 *     It holds this library to HarfBuzz with no container, and it is where the
 *     many cases the hand-worked tests do not cover are held.
 *   * **Corruption**: every byte of both layout tables overwritten, in turn, and
 *     every case shaped on the result. The answer may be anything *but* a crash or
 *     a read outside the table; what a corrupt table is allowed to say is
 *     ::GFNT_ERR_CORRUPT with a table and an offset.
 *   * **Allocation failure**: every allocation of a shaping call refused in turn.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include "test_helpers.h"
#include "sfnt_builder.h"
#include "../failing_allocator.h"

#include <cstdint>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <tuple>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <ghoti.io/font/shape.h>

namespace {

struct Glyph {
  uint32_t glyph, cluster;
  int32_t x_advance, y_advance, x_offset, y_offset;
  bool operator==(const Glyph & o) const {
    return glyph == o.glyph && cluster == o.cluster && x_advance == o.x_advance
        && y_advance == o.y_advance && x_offset == o.x_offset
        && y_offset == o.y_offset;
  }
};

std::ostream & operator<<(std::ostream & out, const Glyph & g) {
  return out << g.glyph << "/" << g.cluster << "/" << g.x_advance << "/"
             << g.y_advance << "/" << g.x_offset << "/" << g.y_offset;
}

using Glyphs = std::vector<Glyph>;

GFNT_Tag tag4(const std::string & s) {
  unsigned char b[4] = {' ', ' ', ' ', ' '};
  for (size_t i = 0; i < 4 && i < s.size(); ++i) {
    b[i] = static_cast<unsigned char>(s[i]);
  }
  return GFNT_TAG(b[0], b[1], b[2], b[3]);
}

/** A font loaded from a fixture, or from bytes. */
struct Font {
  std::vector<uint8_t> bytes;
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;
  GFNT_Result result = GFNT_ERR_INTERNAL;

  explicit Font(const std::string & name) {
    std::ifstream in(gfnttest::data("fonts/" + name), std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in),
        std::istreambuf_iterator<char>());
    open();
  }
  explicit Font(std::vector<uint8_t> data) : bytes(std::move(data)) { open(); }
  Font(const Font &) = delete;
  Font & operator=(const Font &) = delete;
  ~Font() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }

  void open() {
    GFNT_Error error;
    gfnt_error_clear(&error);
    result = gfnt_blob_create_memory(bytes.data(), bytes.size(),
        GFNT_BLOB_BORROWED, nullptr, nullptr, &blob, &error);
    if (result == GFNT_OK) {
      result = gfnt_face_load(blob, 0, nullptr, nullptr, &face, &error);
    }
  }
};

/** HarfBuzz's feature syntax: [+-]tag[=value][[start:end]], comma separated. */
std::vector<GFNT_ShapeFeature> parse_features(const std::string & list) {
  std::vector<GFNT_ShapeFeature> out;
  if (list.empty() || list == "-") {
    return out;
  }
  std::stringstream stream(list);
  std::string item;
  while (std::getline(stream, item, ',')) {
    GFNT_ShapeFeature f{};
    f.value = 1;
    f.start = 0;
    f.end = GFNT_SHAPE_END;
    size_t i = 0;
    if (item[i] == '-') {
      f.value = 0;
      ++i;
    }
    else if (item[i] == '+') {
      ++i;
    }
    size_t j = i;
    while (j < item.size() && item[j] != '[' && item[j] != '=') {
      ++j;
    }
    f.tag = tag4(item.substr(i, j - i));
    if (j < item.size() && item[j] == '[') {
      size_t close = item.find(']', j);
      std::string range = item.substr(j + 1, close - j - 1);
      size_t colon = range.find(':');
      if (colon == std::string::npos) {
        if (!range.empty()) {
          f.start = std::stoul(range);
          f.end = f.start + 1;
        }
      }
      else {
        f.start = colon == 0 ? 0 : std::stoul(range.substr(0, colon));
        f.end = colon + 1 == range.size() ? GFNT_SHAPE_END
                                          : std::stoul(range.substr(colon + 1));
      }
      j = close + 1;
    }
    if (j < item.size() && item[j] == '=') {
      f.value = static_cast<uint32_t>(std::stoul(item.substr(j + 1)));
    }
    out.push_back(f);
  }
  return out;
}

struct Request {
  std::string script = "latn";
  std::string language;
  std::string features;
  std::string location;  ///< `tag=value,...` in user coordinates, or empty.
  bool rtl = false;
  GFNT_Direction vertical = GFNT_DIRECTION_LTR;  ///< TTB or BTT, to override rtl.
  float point_size = 0;  ///< For `trak`, or 0.
  uint32_t ppem = 0;     ///< For a hinting device table, or 0.
  bool ascender_origin = false;
  std::vector<uint32_t> before = {};  ///< The text beside the run.
  std::vector<uint32_t> after = {};
};

/** The normalised coordinates of a location: every axis at its default but the named. */
std::vector<GFNT_F2Dot14> normalised_location(const GFNT_Face * face,
    const std::string & location) {
  std::vector<GFNT_F2Dot14> out;
  size_t axes = 0;
  if (location.empty() || location == "-"
      || gfnt_face_axis_count(face, &axes, nullptr) != GFNT_OK) {
    return out;
  }
  std::vector<GFNT_F16Dot16> user(axes);
  std::vector<GFNT_Axis> info(axes);
  for (size_t i = 0; i < axes; ++i) {
    gfnt_face_axis_at(face, i, &info[i], nullptr);
    user[i] = info[i].def;
  }
  std::stringstream stream(location);
  std::string item;
  while (std::getline(stream, item, ',')) {
    size_t equals = item.find('=');
    GFNT_Tag t = tag4(item.substr(0, equals));
    double value = std::stod(item.substr(equals + 1));
    for (size_t i = 0; i < axes; ++i) {
      if (info[i].tag == t) {
        user[i] = static_cast<GFNT_F16Dot16>(value * 65536.0 + (value < 0 ? -0.5 : 0.5));
      }
    }
  }
  out.resize(axes);
  EXPECT_EQ(gfnt_face_normalize(face, user.data(), axes, out.data(), axes,
                nullptr), GFNT_OK);
  return out;
}

/** Shape, returning the result and (on success) the glyphs. */
GFNT_Result shape(const Font & font, const std::vector<uint32_t> & text,
    const Request & request, Glyphs * out, GFNT_Error * error = nullptr,
    const GFNT_Allocator * allocator = nullptr) {
  std::vector<GFNT_ShapeFeature> features = parse_features(request.features);
  GFNT_ShapeOptions options{};
  options.script = request.script.empty() || request.script == "-"
      ? 0 : tag4(request.script);
  options.language = request.language.empty() || request.language == "-"
      ? 0 : tag4(request.language);
  options.direction = request.vertical != GFNT_DIRECTION_LTR ? request.vertical
      : request.rtl ? GFNT_DIRECTION_RTL : GFNT_DIRECTION_LTR;
  options.features = features.empty() ? nullptr : features.data();
  options.feature_count = features.size();
  options.point_size = request.point_size;
  options.ppem = request.ppem;
  options.vertical_origin_ascender = request.ascender_origin;
  options.context_before = request.before.data();
  options.context_before_count = request.before.size();
  options.context_after = request.after.data();
  options.context_after_count = request.after.size();
  std::vector<GFNT_F2Dot14> coordinates =
      normalised_location(font.face, request.location);
  GFNT_Variation located{coordinates.data(), coordinates.size(), GFNT_DELTA_ROUND_HALF_UP };
  if (!coordinates.empty()) {
    options.variation = &located;
  }
  GFNT_ShapedRun run{};
  GFNT_Error local;
  gfnt_error_clear(&local);
  GFNT_Result result = gfnt_face_shape(font.face, text.data(), text.size(),
      &options, allocator, &run, error ? error : &local);
  if (result == GFNT_OK && out) {
    out->clear();
    for (size_t i = 0; i < run.count; ++i) {
      const GFNT_ShapedGlyph & g = run.glyphs[i];
      out->push_back({g.glyph, g.cluster, g.x_advance, g.y_advance,
          g.x_offset, g.y_offset});
    }
  }
  gfnt_shaped_run_free(&run);
  return result;
}

std::vector<uint32_t> cps(const std::string & ascii) {
  return std::vector<uint32_t>(ascii.begin(), ascii.end());
}

/** Just the glyph ids of a result. */
std::vector<uint32_t> ids(const Glyphs & g) {
  std::vector<uint32_t> out;
  for (const Glyph & x : g) {
    out.push_back(x.glyph);
  }
  return out;
}

Glyphs run_of(const Font & font, const std::vector<uint32_t> & text,
    const std::string & features = "") {
  Glyphs out;
  Request request;
  request.features = features;
  EXPECT_EQ(shape(font, text, request, &out), GFNT_OK);
  return out;
}

using V = std::vector<uint32_t>;

// layout-gsub.ttf: glyph ids are .notdef 0, space 1, a..z 2..27, a.alt1..3 28..30,
// f_i 31, f_f 32, f_f_i 33, f_l 34, o_o 35, acute 36, grave 37. Advances are
// 500 + 10 * (the glyph's index among the glyphs after space) for the letters, so
// a is 500 and f 550, with the ligatures at 900, 880, 1300, 910 and 1100.
constexpr uint32_t kA = 2, kB = 3, kC = 4, kD = 5, kF = 7, kH = 9, kI = 10,
    kL = 13, kM = 14, kO = 16, kP = 17, kQ = 18, kX = 25, kY = 26, kZ = 27,
    kAAlt2 = 29, kFI = 31, kFF = 32, kFFI = 33, kFL = 34, kOO = 35,
    kAcute = 36, kGrave = 37;

/** A `vhea` of @p count long metrics, and a `vmtx` giving each one 700 and tsb 50. */
std::vector<gfnttest::Table> vertical_tables(uint16_t count, bool vorg) {
  std::vector<uint8_t> vhea;
  gfnttest::put_u16(vhea, 1);
  gfnttest::put_u16(vhea, 0x1000);
  for (int i = 0; i < 15; ++i) {
    gfnttest::put_u16(vhea, 0);
  }
  gfnttest::put_u16(vhea, count);
  std::vector<uint8_t> vmtx;
  for (uint16_t i = 0; i < count; ++i) {
    gfnttest::put_u16(vmtx, 700);
    gfnttest::put_s16(vmtx, 50);
  }
  std::vector<gfnttest::Table> out = {{GFNT_TAG('v', 'h', 'e', 'a'), vhea},
      {GFNT_TAG('v', 'm', 't', 'x'), vmtx}};
  if (vorg) {
    std::vector<uint8_t> v;
    gfnttest::put_u16(v, 1);
    gfnttest::put_u16(v, 0);
    gfnttest::put_s16(v, 880);   // the default origin
    gfnttest::put_u16(v, 1);     // one exception
    gfnttest::put_u16(v, 2);     // glyph 2 ...
    gfnttest::put_s16(v, 760);   // ... sits higher up
    out.push_back({GFNT_TAG('V', 'O', 'R', 'G'), v});
  }
  return out;
}

Glyphs shape_vertical(std::vector<uint8_t> bytes, const std::vector<uint32_t> & text,
    GFNT_Direction direction, const std::string & features = "") {
  Font font(std::move(bytes));
  EXPECT_EQ(font.result, GFNT_OK);
  Request request;
  request.vertical = direction;
  request.features = features;
  Glyphs g;
  EXPECT_EQ(shape(font, text, request, &g), GFNT_OK);
  return g;
}

}  // namespace

// --- ligatures -------------------------------------------------------------

TEST(Shape, ALigatureTakesTheClusterOfItsFirstComponentAndItsWidth) {
  Font font("layout-gsub.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  // liga: f i -> f_i, whose advance is 900 (not 550 + 580).
  EXPECT_EQ(run_of(font, cps("fi")), (Glyphs{{kFI, 0, 900, 0, 0, 0}}));
}

TEST(Shape, TheLongestLigatureTheFontListsFirstWins) {
  Font font("layout-gsub.ttf");
  // f f i could be f_f + i or f f_i; the font lists f_f_i first, so it is one glyph.
  EXPECT_EQ(run_of(font, cps("ffi")), (Glyphs{{kFFI, 0, 1300, 0, 0, 0}}));
  // f f then l: there is no f f l ligature, so the f_f ligature forms and l stays.
  EXPECT_EQ(run_of(font, cps("ffl")),
      (Glyphs{{kFF, 0, 880, 0, 0, 0}, {kL, 2, 610, 0, 0, 0}}));
}

TEST(Shape, ALigatureTurnedOffLeavesTheLetters) {
  Font font("layout-gsub.ttf");
  EXPECT_EQ(ids(run_of(font, cps("fi"), "-liga")), (V{kF, kI}));
}

// --- multiple, single, alternate ---------------------------------------------

TEST(Shape, AMultipleSubstitutionKeepsEveryOutputOnTheOriginalCluster) {
  Font font("layout-gsub.ttf");
  // ccmp is on by default: h -> h i, and m -> m m m.
  Glyphs g = run_of(font, cps("hm"));
  EXPECT_EQ(ids(g), (V{kH, kI, kM, kM, kM}));
  EXPECT_EQ(g[0].cluster, 0u);
  EXPECT_EQ(g[1].cluster, 0u);
  EXPECT_EQ(g[2].cluster, 1u);
  EXPECT_EQ(g[4].cluster, 1u);
}

TEST(Shape, ASingleSubstitutionOfADeltaAndOfAList) {
  Font font("layout-gsub.ttf");
  // ss01: [a c e] -> [b d f], one delta of +1 (format 1).
  EXPECT_EQ(ids(run_of(font, cps("aceb"), "+ss01")), (V{3, 5, 7, 3}));
  // ss02: [g k] -> [x y], which no single delta describes (format 2).
  EXPECT_EQ(ids(run_of(font, cps("gk"), "+ss02")), (V{kX, kY}));
}

TEST(Shape, AFeatureOnARangeOnlyReachesThatRange) {
  Font font("layout-gsub.ttf");
  // ss01[1:3]: only the code points at 1 and 2 are substituted.
  EXPECT_EQ(ids(run_of(font, cps("aaaa"), "+ss01[1:3]")), (V{kA, kB, kB, kA}));
}

TEST(Shape, AnAlternateIsChosenByTheFeaturesValue) {
  Font font("layout-gsub.ttf");
  EXPECT_EQ(ids(run_of(font, cps("aba"), "salt=2")), (V{kAAlt2, kB, kAAlt2}));
  EXPECT_EQ(ids(run_of(font, cps("a"), "salt=1")), (V{28}));
  // The font has three alternates; a fourth is no alternate at all.
  EXPECT_EQ(ids(run_of(font, cps("a"), "salt=4")), (V{kA}));
  // Turned on without a value it is the first.
  EXPECT_EQ(ids(run_of(font, cps("a"), "+salt")), (V{28}));
}

// --- lookup flags -----------------------------------------------------------

TEST(Shape, IgnoreMarksLetsALigatureForm_OverAMark) {
  Font font("layout-gsub.ttf");
  // o acute o with IgnoreMarks: the acute sits between the components and is
  // skipped, so o_o forms and the acute stays, in the ligature's cluster.
  Glyphs g = run_of(font, V{'o', 0x301, 'o'}, "+dlig");
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].glyph, kOO);
  EXPECT_EQ(g[1].glyph, kAcute);
  EXPECT_EQ(g[0].cluster, 0u);
  EXPECT_EQ(g[1].cluster, 0u);
  // With no flags the same mark stops it.
  EXPECT_EQ(ids(run_of(font, V{'o', 0x301, 'o'}, "+hlig")),
      (V{kO, kAcute, kO}));
}

TEST(Shape, AMarkFilteringSetSkipsTheMarksOutsideIt) {
  Font font("layout-gsub.ttf");
  // The set is {acute}: grave is outside it and is skipped, acute is inside and
  // stops the ligature.
  EXPECT_EQ(ids(run_of(font, V{'o', 0x300, 'o'}, "+cswh")), (V{kOO, kGrave}));
  EXPECT_EQ(ids(run_of(font, V{'o', 0x301, 'o'}, "+cswh")),
      (V{kO, kAcute, kO}));
}

TEST(Shape, AMarkAttachmentTypeSkipsTheMarksOfOtherTypes) {
  Font font("layout-gsub.ttf");
  // The lookup keeps marks of the attachment class of grave; acute is another class.
  EXPECT_EQ(ids(run_of(font, V{'o', 0x301, 'o'}, "+cv01")),
      (V{kOO, kAcute}));
  EXPECT_EQ(ids(run_of(font, V{'o', 0x300, 'o'}, "+cv01")),
      (V{kO, kGrave, kO}));
}

// --- contexts and nested lookups ---------------------------------------------

TEST(Shape, ANestedLookupsPositionsFollowTheRunAsItGrows) {
  Font font("layout-gsub.ttf");
  // ss13 is a context over a b c whose records are indexed into the *current*
  // sequence: a -> a a at 0; then b, now at index 2, -> x; then c, now at 3,
  // -> c c c. So a a x c c c.
  EXPECT_EQ(ids(run_of(font, cps("abc"), "+ss13")),
      (V{kA, kA, kX, kC, kC, kC}));
  // The feature file's own ss03 names the original indices, so after the first
  // lookup grows the run its second and third reach the wrong glyphs, and only
  // the first has an effect.
  EXPECT_EQ(ids(run_of(font, cps("abc"), "+ss03")), (V{kA, kA, kB, kC}));
}

TEST(Shape, ANestedLookupThatDeletesStopsLaterOnesFromReachingPastTheEnd) {
  Font font("layout-gsub.ttf");
  // ss14: d e f, delete e at index 1, then f -> x at index 1. After the deletion
  // index 1 is the f, so d x.
  EXPECT_EQ(ids(run_of(font, cps("def"), "+ss14")), (V{kD, kX}));
}

TEST(Shape, AChainNeedsItsBacktrackAndItsLookahead) {
  Font font("layout-gsub.ttf");
  // ss04: [a b] c' [d e], the c tripled.
  EXPECT_EQ(ids(run_of(font, cps("acd"), "+ss04")), (V{kA, kC, kC, kC, kD}));
  EXPECT_EQ(ids(run_of(font, cps("cd"), "+ss04")), (V{kC, kD}));
  // ss05, glyph rules: p x' q, and r x' q; x -> y.
  EXPECT_EQ(ids(run_of(font, cps("pxq"), "+ss05")), (V{kP, kY, kQ}));
  EXPECT_EQ(ids(run_of(font, cps("rxq"), "+ss05")), (V{19, kY, kQ}));
  EXPECT_EQ(ids(run_of(font, cps("sxq"), "+ss05")), (V{20, kX, kQ}));
}

TEST(Shape, AContextTriesItsRulesInTheOrderTheFontGivesThem) {
  Font font("layout-gsub.ttf");
  // ss09, format 1: j k l has the longer rule first (l -> x at index 2) and j k
  // the shorter (k -> b at index 1).
  EXPECT_EQ(ids(run_of(font, cps("jkl"), "+ss09")), (V{11, 12, kX}));
  EXPECT_EQ(ids(run_of(font, cps("jk"), "+ss09")), (V{11, kB}));
  // ss10, format 2: a class-1 glyph then a class-2 one doubles the second.
  EXPECT_EQ(ids(run_of(font, cps("ac"), "+ss10")), (V{kA, kC, kC}));
  EXPECT_EQ(ids(run_of(font, cps("ab"), "+ss10")), (V{kA, kB}));
  EXPECT_EQ(ids(run_of(font, cps("ad"), "+ss10")), (V{kA, kD, kD}));
}

TEST(Shape, AReverseChainSeesWhatItHasAlreadyReplacedToItsRight) {
  Font font("layout-gsub.ttf");
  // ss06: rsub p' q by z.
  EXPECT_EQ(ids(run_of(font, cps("pq"), "+ss06")), (V{kZ, kQ}));
  // ss07: rsub [p q]' [q r] by [x y], run from the end: in p p q r the q (before
  // an r) becomes y first; the second p's right neighbour is now y, which is
  // not in [q r], so it stays.
  EXPECT_EQ(ids(run_of(font, cps("ppqr"), "+ss07")),
      (V{kP, kP, kY, 19}));
}

TEST(Shape, ALookupBehindAnExtensionAppliesLikeAnyOther) {
  Font font("layout-gsub.ttf");
  // ss08: [s t] -> [u v].
  EXPECT_EQ(ids(run_of(font, cps("stst"), "+ss08")), (V{22, 23, 22, 23}));
  // ss24: reverse chaining behind an extension is still run from the end, so in
  // p p q r the q before the r goes first and the p before it then sees a y.
  EXPECT_EQ(ids(run_of(font, cps("ppqr"), "+ss24")), (V{kP, kP, kY, 19}));
}

TEST(Shape, AMultipleSubstitutionToNothingDeletesTheGlyph) {
  Font font("layout-gsub.ttf");
  // ss11, chain format 2: s before, t u as the input, v after; the u goes.
  EXPECT_EQ(ids(run_of(font, cps("stuv"), "+ss11")), (V{20, 21, 23}));
  EXPECT_EQ(ids(run_of(font, cps("ktuv"), "+ss11")), (V{12, 21, 22, 23}));
  // ss12: e -> nothing.
  EXPECT_EQ(ids(run_of(font, cps("aeb"), "+ss12")), (V{kA, kB}));
  // A deleted glyph's cluster is not lost: the neighbour that remains takes the
  // smaller of the two.
  Glyphs g = run_of(font, cps("aeb"), "+ss12");
  EXPECT_EQ(g[1].cluster, 2u);
}

// --- GPOS ---------------------------------------------------------------------

// layout-gpos.ttf: A 2 (700), V 3 (700), T 4 (600), a 5 (500), o 6 (520),
// x 7 (480), y 8 (480), f 9 (330), i 10 (260), f_i 11 (560), c1 12, c2 13, c3 14
// (600 each), acute 15, grave 16, dotbelow 17 (zero width).

TEST(Shape, APairValueMovesTheFirstGlyphsAdvance) {
  Font font("layout-gpos.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  // pos A V -80: A's advance is 700 - 80.
  EXPECT_EQ(run_of(font, cps("AV")),
      (Glyphs{{2, 0, 620, 0, 0, 0}, {3, 1, 700, 0, 0, 0}}));
  // pos T o <-30 0 -60 0>: T is placed 30 left and loses 60 of advance.
  EXPECT_EQ(run_of(font, cps("To")),
      (Glyphs{{4, 0, 540, 0, -30, 0}, {6, 1, 520, 0, 0, 0}}));
  // A pair that is not listed is not adjusted.
  EXPECT_EQ(run_of(font, cps("TA")),
      (Glyphs{{4, 0, 600, 0, 0, 0}, {2, 1, 700, 0, 0, 0}}));
}

TEST(Shape, APairWithAValueForEachGlyphAdjustsBoth) {
  Font font("layout-gpos.ttf");
  // pos A <10 0 -50 0> T <0 5 5 0>: A is 10 right and 50 narrower; T is 5 up and
  // 5 wider.
  EXPECT_EQ(run_of(font, cps("AT")),
      (Glyphs{{2, 0, 650, 0, 10, 0}, {4, 1, 605, 0, 0, 5}}));
}

TEST(Shape, AClassPairAppliesToEveryMemberOfBothClasses) {
  Font font("layout-gpos.ttf");
  // pos @C1 @C2 -40 with C1 = [a o], C2 = [x y]; and pos [a] [y] -10 beside it,
  // which a glyph pair takes precedence for: a y is -10, o x is -40.
  EXPECT_EQ(run_of(font, cps("ay"))[0].x_advance, 490);
  EXPECT_EQ(run_of(font, cps("ox"))[0].x_advance, 480);
  EXPECT_EQ(run_of(font, cps("oy"))[0].x_advance, 480);
}

TEST(Shape, KerningTurnedOffIsNotApplied) {
  Font font("layout-gpos.ttf");
  EXPECT_EQ(run_of(font, cps("AV"), "-kern")[0].x_advance, 700);
  // Off on a range: a pair is kerned only if both its glyphs have the feature, so
  // A V A V with the last two off keeps the first pair and loses the second.
  Glyphs g = run_of(font, cps("AVAV"), "kern[2:4]=0");
  EXPECT_EQ(g[0].x_advance, 620);
  EXPECT_EQ(g[2].x_advance, 700);
  // Turned *on* over a range of a feature that is on already changes nothing.
  g = run_of(font, cps("AVAV"), "kern[1:3]");
  EXPECT_EQ(g[0].x_advance, 620);
  EXPECT_EQ(g[2].x_advance, 620);
}

TEST(Shape, CursiveGlyphsAreJoinedAndTheChildRidesItsParent) {
  Font font("layout-gpos.ttf");
  // c d e: c1 exits at (100, 20), c2 enters at (0, -10) and exits at (120, 10),
  // c3 enters at (-20, 0). The first advances by its exit x (100); the second by
  // its own exit x (120); the third takes the 20 its entry x sticks out. Each
  // child sits at its parent's exit height minus its own entry height: c2 30
  // above the baseline, c3 10 above c2, so 40.
  EXPECT_EQ(run_of(font, cps("cde")),
      (Glyphs{{12, 0, 100, 0, 0, 0}, {13, 1, 120, 0, 0, 30},
              {14, 2, 620, 0, 20, 40}}));
}

TEST(Shape, AMarkIsPlacedByTheAnchorOfItsBaseMinusItsOwn) {
  Font font("layout-gpos.ttf");
  // a has its top anchor at (250, 520) and acute's own is (0, 650): the mark is
  // moved (250, -130) from the base's origin, which is (250 - 500, -130) once the
  // base's advance - the pen has moved on - is taken back.
  EXPECT_EQ(run_of(font, V{'a', 0x301}),
      (Glyphs{{5, 0, 500, 0, 0, 0}, {15, 0, 0, 0, -250, -130}}));
  // Below: o's bottom anchor (250, -10) against dotbelow's own (50, 0): (200, -10),
  // less o's advance of 520.
  EXPECT_EQ(run_of(font, V{'o', 0x323}),
      (Glyphs{{6, 0, 520, 0, 0, 0}, {17, 0, 0, 0, -320, -10}}));
}

TEST(Shape, AMarkOnAMarkRidesTheMarkItIsOn) {
  Font font("layout-gpos.ttf");
  // grave on the acute that is on a: the acute is at (-250, -130); grave's anchor
  // on it is (0, 140) against its own (0, 0), so the grave is 140 higher.
  EXPECT_EQ(run_of(font, V{'a', 0x301, 0x300}),
      (Glyphs{{5, 0, 500, 0, 0, 0}, {15, 0, 0, 0, -250, -130},
              {16, 0, 0, 0, -250, 10}}));
}

TEST(Shape, AMarkOnALigatureGoesToTheComponentItBelongedTo) {
  Font font("layout-gpos.ttf");
  // f acute i ligates (IgnoreMarks), leaving the acute as the first component's:
  // anchor (200, 700) against its own (0, 650): (200, 50), less the ligature's 560.
  EXPECT_EQ(run_of(font, V{'f', 0x301, 'i'}),
      (Glyphs{{11, 0, 560, 0, 0, 0}, {15, 0, 0, 0, -360, 50}}));
  // After the ligature the mark is the last component's, whose anchor is (450, 700).
  EXPECT_EQ(run_of(font, V{'f', 'i', 0x301}),
      (Glyphs{{11, 0, 560, 0, 0, 0}, {15, 0, 0, 0, -110, 50}}));
}

TEST(Shape, ASingleAdjustmentIsAddedToTheGlyphsOwnMetrics) {
  Font font("layout-gpos.ttf");
  // pos a <10 20 30 40>: 10 right, 20 up, 30 wider. The 40 is a *vertical*
  // advance and horizontal text does not use it.
  EXPECT_EQ(run_of(font, cps("a"), "+ss01"),
      (Glyphs{{5, 0, 530, 0, 10, 20}}));
}

TEST(Shape, ALookupsOwnAdjustmentsAddToTheKerning) {
  Font font("layout-gpos.ttf");
  // ss02: A -10 wider, V 20 wider and 5 right. With kerning (A V -80): A is
  // 700 - 80 - 10, and V 700 + 20 at offset 5.
  EXPECT_EQ(run_of(font, cps("AV"), "+ss02"),
      (Glyphs{{2, 0, 610, 0, 0, 0}, {3, 1, 720, 0, 5, 0}}));
}

TEST(Shape, AContextAppliesItsNestedLookupToTheGlyphItNames) {
  Font font("layout-gpos.ttf");
  // ss09, format 1: T a o has the longer rule first (o loosened by 25 at index
  // 2); T a the shorter (a tightened by 35 at index 1).
  EXPECT_EQ(run_of(font, cps("Tao"), "+ss09")[2].x_advance, 545);
  EXPECT_EQ(run_of(font, cps("Ta"), "+ss09")[1].x_advance, 465);
  // ss10, format 2: A then a: the a is loosened.
  EXPECT_EQ(run_of(font, cps("Aa"), "+ss10")[1].x_advance, 525);
}

TEST(Shape, ALookupBehindAnExtensionAppliesLikeAnyOtherPosition) {
  Font font("layout-gpos.ttf");
  // ss05: pos A T -25 behind an extension, on top of the kern table's A T pair.
  EXPECT_EQ(run_of(font, cps("AT"), "+ss05")[0].x_advance, 625);
}

// --- direction ---------------------------------------------------------------

TEST(Shape, ARightToLeftRunInALeftToRightScriptIsShapedInReadingOrder) {
  Font font("layout-gpos.ttf");
  Request rtl;
  rtl.rtl = true;
  Glyphs g;
  // The glyphs come back in visual order. Latin reads left to right, so the
  // text is turned round first and the lookups see V A: no pair, no kerning.
  ASSERT_EQ(shape(font, cps("AV"), rtl, &g), GFNT_OK);
  EXPECT_EQ(g, (Glyphs{{3, 1, 700, 0, 0, 0}, {2, 0, 700, 0, 0, 0}}));
  // And V A, turned round, is the kerned pair A V.
  ASSERT_EQ(shape(font, cps("VA"), rtl, &g), GFNT_OK);
  EXPECT_EQ(g, (Glyphs{{2, 1, 620, 0, 0, 0}, {3, 0, 700, 0, 0, 0}}));
}

// --- the run -------------------------------------------------------------------

TEST(Shape, AnEmptyTextIsAnEmptyRun) {
  Font font("layout-gpos.ttf");
  GFNT_ShapedRun run{};
  GFNT_Error error;
  ASSERT_EQ(gfnt_face_shape(font.face, nullptr, 0, nullptr, nullptr, &run,
                &error), GFNT_OK);
  EXPECT_EQ(run.count, 0u);
  gfnt_shaped_run_free(&run);
  gfnt_shaped_run_free(&run);  // twice is harmless
  gfnt_shaped_run_free(nullptr);
}

TEST(Shape, ACharacterTheFontLacksIsNotdefAndStaysInTheRun) {
  Font font("layout-gpos.ttf");
  Glyphs g = run_of(font, V{'A', 0x4E2D, 'V'});
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(g[1].glyph, 0u);
  EXPECT_EQ(g[1].cluster, 1u);
}

TEST(Shape, TheRunSaysWhichScriptAndHowManyLookupsRan) {
  Font font("layout-gpos.ttf");
  GFNT_ShapeOptions options{};
  options.script = tag4("latn");
  GFNT_ShapedRun run{};
  GFNT_Error error;
  std::vector<uint32_t> text = cps("AV");
  ASSERT_EQ(gfnt_face_shape(font.face, text.data(), text.size(), &options,
                nullptr, &run, &error), GFNT_OK);
  EXPECT_EQ(run.script, tag4("latn"));
  EXPECT_GT(run.gpos_lookups, 0u);
  gfnt_shaped_run_free(&run);
}

TEST(Shape, ABadArgumentIsRefusedAndAStrayRangeIsRefused) {
  Font font("layout-gpos.ttf");
  GFNT_ShapedRun run{};
  GFNT_Error error;
  std::vector<uint32_t> text = cps("A");
  EXPECT_EQ(gfnt_face_shape(nullptr, text.data(), 1, nullptr, nullptr, &run,
                &error), GFNT_ERR_INVALID);
  EXPECT_EQ(gfnt_face_shape(font.face, text.data(), 1, nullptr, nullptr,
                nullptr, &error), GFNT_ERR_INVALID);
  EXPECT_EQ(gfnt_face_shape(font.face, nullptr, 1, nullptr, nullptr, &run,
                &error), GFNT_ERR_INVALID);
  GFNT_ShapeFeature backwards{tag4("kern"), 1, 3, 1};
  GFNT_ShapeOptions options{};
  options.features = &backwards;
  options.feature_count = 1;
  EXPECT_EQ(gfnt_face_shape(font.face, text.data(), 1, &options, nullptr, &run,
                &error), GFNT_ERR_INVALID);
}

// --- FeatureVariations ---------------------------------------------------------

// variable-featurevars.ttf: glyphs .notdef 0, space 1, tri 2, bar 3, ring 4, dot 5,
// acc 6, acc2 7. 'A' is tri and 'B' is bar. Its GSUB 1.1 has three records, tried in
// order: wght >= 0.5 turns bar into dot; wght <= -0.5 with wdth >= 0.25 turns tri
// into ring; wdth <= -0.5 turns bar into acc and tri into acc2. fontTools writes a
// record of its own for a place where two rules overlap, overlaying them in the
// order given, so there the later rule wins where both name a glyph. Conditions are
// on *normalised* coordinates, after avar, which bends wght: 575 is 0.35 of the way
// up and avar maps that to 0.525.
TEST(ShapeVariation, TheFirstRecordWhoseConditionsHoldSubstitutesItsFeature) {
  Font font("variable-featurevars.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  auto at = [&](const char * location) {
    Request request;
    request.script = "";
    request.location = location;
    Glyphs g;
    EXPECT_EQ(shape(font, cps("AB"), request, &g), GFNT_OK) << location;
    return ids(g);
  };
  EXPECT_EQ(at(""), (V{2, 3}));                  // no record holds
  EXPECT_EQ(at("wght=900"), (V{2, 5}));          // record 1: bar -> dot
  EXPECT_EQ(at("wght=100,wdth=125"), (V{4, 3})); // record 2: tri -> ring
  EXPECT_EQ(at("wdth=75"), (V{7, 6}));           // record 3: acc2, acc
  // Rules 1 and 3 overlap here, and the overlap's record has both: bar is named by
  // each and the later (acc) wins, and tri comes from rule 3 alone.
  EXPECT_EQ(at("wght=900,wdth=75"), (V{7, 6}));
  EXPECT_EQ(at("wght=560"), (V{2, 3}));          // avar: 0.48, just short
  EXPECT_EQ(at("wght=575"), (V{2, 5}));          // avar: 0.525
}

TEST(ShapeVariation, VerticalTextAtALocationPutsTheOriginAtTheTopPhantomPoint) {
  // variable-gvar.ttf has no vmtx, so the location may move vertical text; the
  // origin is then the glyph's stated top plus what gvar adds to the top phantom
  // point, which for this glyph is nothing, so it does not change with the weight
  // (and is not the 700 the default location puts it at). (HarfBuzz 10.2.0, for
  // the weights below.)
  Font font("variable-gvar.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  for (const char * location : {"wght=400", "wght=900", "wght=100"}) {
    Request request;
    Glyphs g;

    request.vertical = GFNT_DIRECTION_TTB;
    request.location = location;
    ASSERT_EQ(shape(font, cps("A"), request, &g), GFNT_OK) << location;
    ASSERT_EQ(g.size(), 1u);
    EXPECT_EQ(g[0].y_offset, -400) << location;
    EXPECT_EQ(g[0].x_offset, -200) << location;
    EXPECT_EQ(g[0].y_advance, -1000) << location;
  }
}

TEST(Shape, VerticalOriginAtTheAscenderForAFaceWithNoVerticalMetrics) {
  // variable-gvar.ttf has neither VORG nor vmtx: asked for, every origin is the ascender, not the glyph's own box.
  Font font("variable-gvar.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  GFNT_LineMetrics metrics;
  ASSERT_EQ(gfnt_face_line_metrics(font.face, GFNT_LINE_METRICS_FONT, nullptr, &metrics, nullptr), GFNT_OK);
  Request request;
  Glyphs g;
  request.vertical = GFNT_DIRECTION_TTB;
  request.ascender_origin = true;
  ASSERT_EQ(shape(font, cps("A"), request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 1u);
  EXPECT_EQ(g[0].y_offset, -metrics.ascent);
  EXPECT_EQ(g[0].x_offset, -200);
}

// --- the kern table, default ignorables, and marks without a GPOS ----------------

namespace {

/** A font of glyphs 0..N whose cmap maps 'A'+i to glyph i+1, every advance 500. */
std::vector<uint8_t> small_font(const std::vector<gfnttest::Table> & extra,
    uint16_t glyphs = 8,
    const std::vector<std::pair<uint32_t, uint16_t>> & more_cmap = {}) {
  std::vector<gfnttest::Segment4> segments;
  segments.push_back({'A', static_cast<uint16_t>('A' + glyphs - 2),
      static_cast<int16_t>(1 - 'A'), {}});
  for (const auto & m : more_cmap) {
    segments.push_back({static_cast<uint16_t>(m.first),
        static_cast<uint16_t>(m.first),
        static_cast<int16_t>(m.second - m.first), {}});
  }
  std::sort(segments.begin(), segments.end(),
      [](const gfnttest::Segment4 & a, const gfnttest::Segment4 & b) {
        return a.start < b.start;
      });
  segments.push_back({0xFFFF, 0xFFFF, 1, {}});
  std::vector<std::pair<uint16_t, int16_t>> metrics(glyphs, {500, 0});
  std::vector<gfnttest::Table> tables = {
      {GFNT_TAG('h', 'e', 'a', 'd'), gfnttest::build_head(1000, 0)},
      {GFNT_TAG('h', 'h', 'e', 'a'), gfnttest::build_hhea(800, -200, 0, glyphs)},
      {GFNT_TAG('h', 'm', 't', 'x'), gfnttest::build_hmtx(metrics)},
      {GFNT_TAG('m', 'a', 'x', 'p'), gfnttest::build_maxp(glyphs)},
      {GFNT_TAG('c', 'm', 'a', 'p'),
          gfnttest::build_cmap({{3, 1, gfnttest::build_cmap_format4(segments)}})},
  };
  for (const gfnttest::Table & t : extra) {
    // A test's own `maxp` (a TrueType one, for outlines) replaces the plain one.
    if (t.tag == GFNT_TAG('m', 'a', 'x', 'p')) {
      tables.erase(tables.begin() + 3);
    }
  }
  tables.insert(tables.end(), extra.begin(), extra.end());
  return gfnttest::build_sfnt(GFNT_FLAVOUR_TRUETYPE, tables);
}

/** An `fvar` of one axis, `wght` from 100 through 400 to 900. */
std::vector<uint8_t> one_axis_fvar() {
  std::vector<uint8_t> fvar;
  auto u16 = [&](unsigned v) { fvar.push_back(v >> 8); fvar.push_back(v & 0xFF); };
  auto fixed = [&](unsigned v) { u16(v); u16(0); };
  u16(1); u16(0); u16(16); u16(2); u16(1); u16(20); u16(0); u16(8);
  for (char c : std::string("wght")) {
    fvar.push_back(static_cast<uint8_t>(c));
  }
  fixed(100); fixed(400); fixed(900); u16(0); u16(256);
  return fvar;
}

/** A `kern` table, Microsoft header, one horizontal format 0 subtable. */
std::vector<uint8_t> kern_format0(
    const std::vector<std::tuple<uint16_t, uint16_t, int16_t>> & pairs,
    uint16_t coverage = 0x0001) {
  std::vector<uint8_t> out;
  gfnttest::put_u16(out, 0);  // version
  gfnttest::put_u16(out, 1);  // one subtable
  gfnttest::put_u16(out, 0);  // subtable version
  gfnttest::put_u16(out, static_cast<uint16_t>(14 + 6 * pairs.size()));
  gfnttest::put_u16(out, coverage);
  gfnttest::put_u16(out, static_cast<uint16_t>(pairs.size()));
  gfnttest::put_u16(out, 0);  // searchRange, entrySelector, rangeShift: not read
  gfnttest::put_u16(out, 0);
  gfnttest::put_u16(out, 0);
  for (const auto & p : pairs) {
    gfnttest::put_u16(out, std::get<0>(p));
    gfnttest::put_u16(out, std::get<1>(p));
    gfnttest::put_s16(out, std::get<2>(p));
  }
  return out;
}

/**
 * A `kern` table, Microsoft header, one class-based (format 2) subtable: left glyphs
 * A, B, C (1..3) in rows 0..2 and right glyphs D, E (4, 5) in columns 0, 1. Left class
 * values count from the subtable's start, so each includes the array's offset.
 */
std::vector<uint8_t> kern_format2() {
  const uint16_t row_width = 4;
  const uint16_t left_at = 6 + 8;
  const uint16_t right_at = left_at + 4 + 6;
  const uint16_t array_at = right_at + 4 + 4;
  std::vector<uint8_t> out;
  gfnttest::put_u16(out, 0);
  gfnttest::put_u16(out, 1);
  gfnttest::put_u16(out, 0);
  gfnttest::put_u16(out, static_cast<uint16_t>(array_at + 12));
  gfnttest::put_u16(out, 0x0201);   // horizontal, format 2
  gfnttest::put_u16(out, row_width);
  gfnttest::put_u16(out, left_at);
  gfnttest::put_u16(out, right_at);
  gfnttest::put_u16(out, array_at);
  gfnttest::put_u16(out, 1);
  gfnttest::put_u16(out, 3);
  for (uint16_t row = 0; row < 3; ++row) {
    gfnttest::put_u16(out, static_cast<uint16_t>(array_at + row * row_width));
  }
  gfnttest::put_u16(out, 4);
  gfnttest::put_u16(out, 2);
  gfnttest::put_u16(out, 0);
  gfnttest::put_u16(out, 2);
  for (int16_t v : {-20, -40, -60, -80, -100, -120}) {
    gfnttest::put_s16(out, v);
  }
  return out;
}

Glyphs shape_bytes(std::vector<uint8_t> bytes, const std::vector<uint32_t> & text,
    const std::string & features = "", const std::string & script = "latn") {
  Font font(std::move(bytes));
  EXPECT_EQ(font.result, GFNT_OK);
  Request request;
  request.script = script;
  request.features = features;
  Glyphs g;
  EXPECT_EQ(shape(font, text, request, &g), GFNT_OK);
  return g;
}

}  // namespace

TEST(ShapeKern, APairIsSharedBetweenTheTwoGlyphsAndTheSecondMovesWithItsShare) {
  // Glyphs A 1, B 2, C 3, D 4. Pairs A B -50, B C +20, C D -51. A kern value is
  // split in two with an arithmetic shift, so -51 is -26 for the first glyph and
  // -25 for the second, and the second glyph's offset takes its share too. B is
  // second in the first pair and first in the second, so it gets both.
  Glyphs g = shape_bytes(
      small_font({{GFNT_TAG('k', 'e', 'r', 'n'),
          kern_format0({{1, 2, -50}, {2, 3, 20}, {3, 4, -51}})}}),
      cps("ABCD"));
  ASSERT_EQ(g.size(), 4u);
  EXPECT_EQ(g[0].x_advance, 475);            // 500 - 25
  EXPECT_EQ(g[1].x_advance, 485);            // 500 - 25 + 10
  EXPECT_EQ(g[1].x_offset, -25);
  EXPECT_EQ(g[2].x_advance, 484);            // 500 + 10 - 26
  EXPECT_EQ(g[2].x_offset, 10);
  EXPECT_EQ(g[3].x_advance, 475);            // 500 - 25
  EXPECT_EQ(g[3].x_offset, -25);
}

TEST(ShapeKern, ATablePairFlagsTheGlyphItKernsAgainstAndNoOtherCutIsUnsafe) {
  // A B -50, B C +20, C D -51: a cut before B, C or D would shape the halves apart and lose the pair. A cut before
  // A is no cut. "AC" has no pair, so it is safe to cut between them.
  Font font(small_font({{GFNT_TAG('k', 'e', 'r', 'n'),
      kern_format0({{1, 2, -50}, {2, 3, 20}, {3, 4, -51}})}}));
  auto flags = [&](const std::vector<uint32_t> & text) {
    GFNT_ShapeOptions options{};
    GFNT_ShapedRun run{};
    std::vector<int> out;

    options.script = tag4("latn");
    EXPECT_EQ(gfnt_face_shape(font.face, text.data(), text.size(), &options, nullptr, &run, nullptr), GFNT_OK);
    for (size_t i = 0; i < run.count; i++) {
      out.push_back((run.glyphs[i].flags & GFNT_GLYPH_UNSAFE_TO_BREAK) != 0);
    }
    gfnt_shaped_run_free(&run);
    return out;
  };

  EXPECT_EQ(flags(cps("ABCD")), (std::vector<int>{0, 1, 1, 1}));
  EXPECT_EQ(flags(cps("AC")), (std::vector<int>{0, 0}));
  EXPECT_EQ(flags(cps("ABD")), (std::vector<int>{0, 1, 0}));
}

TEST(ShapeKern, KerningOffLeavesTheTableAlone) {
  Glyphs g = shape_bytes(
      small_font({{GFNT_TAG('k', 'e', 'r', 'n'), kern_format0({{1, 2, -50}})}}),
      cps("AB"), "-kern");
  EXPECT_EQ(g[0].x_advance, 500);
  EXPECT_EQ(g[1].x_offset, 0);
}

TEST(ShapeKern, ACrossStreamOrVerticalSubtableIsNotAppliedToHorizontalText) {
  // Coverage bit 0 is horizontal, bit 2 cross-stream: only horizontal and not
  // cross-stream moves the pen.
  EXPECT_EQ(shape_bytes(small_font({{GFNT_TAG('k', 'e', 'r', 'n'),
                kern_format0({{1, 2, -50}}, 0x0000)}}), cps("AB"))[0].x_advance,
      500);
  EXPECT_EQ(shape_bytes(small_font({{GFNT_TAG('k', 'e', 'r', 'n'),
                kern_format0({{1, 2, -50}}, 0x0005)}}), cps("AB"))[0].x_advance,
      500);
}

namespace {

/**
 * A format 1 (state machine) `kern` subtable body in the 16-bit form: glyphs A and D are class 4,
 * B class 5, C class 1 (out of bounds). In the start state an A pushes itself and stays on the
 * stack; a B after one applies the value list to the stack and goes back to the start. So "AB"
 * kerns the A by the one value, "AAB" has two glyphs to give values to and "ACB" none.
 */
std::vector<uint8_t> kern_machine(const std::vector<int16_t> & values) {
  std::vector<uint8_t> out;
  const uint16_t classes = 6;
  const uint16_t class_at = 10;
  const uint16_t states_at = class_at + 4 + 4;      // First glyph, count, four classes.
  const uint16_t entries_at = states_at + 2 * classes;
  const uint16_t values_at = entries_at + 3 * 4;

  for (uint16_t v : {classes, class_at, states_at, entries_at, values_at}) {
    gfnttest::put_u16(out, v);
  }
  for (uint16_t v : {uint16_t(1), uint16_t(4)}) {
    gfnttest::put_u16(out, v);
  }
  for (uint8_t c : {4, 5, 1, 4}) {
    gfnttest::put_u8(out, c);
  }
  for (uint8_t e : {0, 0, 0, 0, 1, 0,       // The start state: an A or D pushes (entry 1).
                    0, 0, 0, 0, 1, 2}) {    // After one: another pushes, a B applies (entry 2).
    gfnttest::put_u8(out, e);
  }
  gfnttest::put_u16(out, states_at);                  // Entry 0: nothing, to the start.
  gfnttest::put_u16(out, 0);
  gfnttest::put_u16(out, states_at + classes);        // Entry 1: push, to the second state.
  gfnttest::put_u16(out, 0x8000);
  gfnttest::put_u16(out, states_at);                  // Entry 2: apply the values, to the start.
  gfnttest::put_u16(out, values_at);
  for (int16_t v : values) {
    gfnttest::put_s16(out, v);
  }
  return out;
}

/** A `kern` table, Microsoft header, of subtables each given as (coverage, body). */
std::vector<uint8_t> kern_subtables(
    const std::vector<std::pair<uint16_t, std::vector<uint8_t>>> & subs) {
  std::vector<uint8_t> out;

  gfnttest::put_u16(out, 0);
  gfnttest::put_u16(out, static_cast<uint16_t>(subs.size()));
  for (const auto & sub : subs) {
    gfnttest::put_u16(out, 0);
    gfnttest::put_u16(out, static_cast<uint16_t>(6 + sub.second.size()));
    gfnttest::put_u16(out, sub.first);
    out.insert(out.end(), sub.second.begin(), sub.second.end());
  }
  return out;
}

const uint16_t kHorizontalMachine = 0x0101;   // Format 1, horizontal.
const uint16_t kCrossMachine = 0x0105;        // ... and cross-stream.
const uint16_t kVerticalCrossMachine = 0x0104;

}  // namespace

// The state machines below were each run through HarfBuzz 10.2.0 and the offsets and advances
// compared (tools/oracle/kerx_random_diff.py --table kern --apple holds the reading to it over
// random tables, behind both headers, in all three directions).

TEST(ShapeKern, AFormatOneStateMachineKernsWhatItsTransitionsSay) {
  const auto font = small_font({{GFNT_TAG('k', 'e', 'r', 'n'),
      kern_subtables({{kHorizontalMachine, kern_machine({-49})}})}});
  // The value's low bit marks the last glyph to take it and is not part of it: -49 is -50.
  Glyphs g = shape_bytes(font, cps("AB"));
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].x_advance, 450);
  EXPECT_EQ(g[0].x_offset, -50) << "HarfBuzz moves the glyph with its advance";
  EXPECT_EQ(g[1].x_advance, 500);
  EXPECT_EQ(g[1].x_offset, 0);
  g = shape_bytes(font, cps("ABDB"));
  ASSERT_EQ(g.size(), 4u);
  EXPECT_EQ(g[0].x_advance, 450);
  EXPECT_EQ(g[2].x_advance, 450) << "D is in A's class";
  g = shape_bytes(font, cps("ACB"));
  EXPECT_EQ(g[0].x_advance, 500) << "C is out of bounds, which starts the machine over";
  g = shape_bytes(font, cps("BA"));
  EXPECT_EQ(g[1].x_advance, 500);
  EXPECT_EQ(shape_bytes(font, cps("AB"), "-kern")[0].x_advance, 500) << "`kern` turned off";
  // A cross-stream machine is not governed by the feature, which HarfBuzz leaves it to say.
  const auto cross = small_font({{GFNT_TAG('k', 'e', 'r', 'n'),
      kern_subtables({{kCrossMachine, kern_machine({-49})}})}});
  EXPECT_EQ(shape_bytes(cross, cps("AB"), "-kern")[0].y_offset, -50);
}

TEST(ShapeKern, AValueListShorterThanTheStackAppliesNothing) {
  // Two glyphs are on the stack at the B and the list has one value, with no end mark to stop
  // at: HarfBuzz checks that a value is there for every glyph and applies none when it is not.
  const auto font = small_font({{GFNT_TAG('k', 'e', 'r', 'n'),
      kern_subtables({{kHorizontalMachine, kern_machine({-50})}})}});
  Glyphs g = shape_bytes(font, cps("AAB"));
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(g[0].x_advance, 500);
  EXPECT_EQ(g[1].x_advance, 500);
  EXPECT_EQ(g[1].x_offset, 0);
  // With the end mark the single A is reached first, as the top of the stack.
  g = shape_bytes(small_font({{GFNT_TAG('k', 'e', 'r', 'n'),
      kern_subtables({{kHorizontalMachine, kern_machine({-49})}})}}), cps("AB"));
  EXPECT_EQ(g[0].x_advance, 450);
}

TEST(ShapeKern, ASubtablesValueListEndsWhereTheSubtableDoes) {
  // The list is one value long, so "AAB" would read a second one - from the bytes of the
  // subtable that follows, if the list's bound were the table's end rather than its own.
  const auto machine = kern_machine({-50});
  const auto font = small_font({{GFNT_TAG('k', 'e', 'r', 'n'),
      kern_subtables({{kHorizontalMachine, machine}, {kHorizontalMachine, machine}})}});
  Glyphs g = shape_bytes(font, cps("AAB"));
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(g[0].x_advance, 500);
  EXPECT_EQ(g[1].x_advance, 500);
}

TEST(ShapeKern, ACrossStreamStateMachineHangsEveryGlyphFromTheOneBeforeIt) {
  const auto font = small_font({{GFNT_TAG('k', 'e', 'r', 'n'),
      kern_subtables({{kCrossMachine, kern_machine({-49})}})}});
  Glyphs g = shape_bytes(font, cps("ABAB"));
  ASSERT_EQ(g.size(), 4u);
  // The A is moved down 50, and the B, which was not given a value, goes with it: they hang from
  // one another all along the line, so the next pair starts 50 lower still.
  EXPECT_EQ(g[0].y_offset, -50);
  EXPECT_EQ(g[1].y_offset, -50);
  EXPECT_EQ(g[2].y_offset, -100);
  EXPECT_EQ(g[3].y_offset, -100);
  EXPECT_EQ(g[0].x_advance, 500) << "across the line, so the advance is left";
  // With no pair in the text nothing is written, and nothing hangs.
  g = shape_bytes(font, cps("ACB"));
  EXPECT_EQ(g[2].y_offset, 0);
}

TEST(ShapeKern, AVerticalCrossStreamStateMachineMovesVerticalTextSideways) {
  const auto kerned = shape_vertical(small_font({{GFNT_TAG('k', 'e', 'r', 'n'),
      kern_subtables({{kVerticalCrossMachine, kern_machine({-49})}})}}), cps("ABAB"),
      GFNT_DIRECTION_TTB);
  const auto plain = shape_vertical(small_font({}), cps("ABAB"), GFNT_DIRECTION_TTB);
  ASSERT_EQ(kerned.size(), 4u);
  ASSERT_EQ(plain.size(), 4u);
  EXPECT_EQ(kerned[0].x_offset, plain[0].x_offset - 50);
  // The B hangs from the A and so adds its own place to where the A went.
  EXPECT_EQ(kerned[1].x_offset, plain[1].x_offset + kerned[0].x_offset);
  EXPECT_EQ(kerned[0].y_advance, plain[0].y_advance);
  // A state machine not marked cross-stream does nothing in vertical text, nor does one not
  // marked vertical, as the pair formats do nothing there either.
  const auto plain_machine = shape_vertical(small_font({{GFNT_TAG('k', 'e', 'r', 'n'),
      kern_subtables({{0x0100, kern_machine({-49})}})}}), cps("ABAB"), GFNT_DIRECTION_TTB);
  for (size_t i = 0; i < 4; ++i) {
    EXPECT_EQ(plain_machine[i].x_offset, plain[i].x_offset) << i;
    EXPECT_EQ(plain_machine[i].y_advance, plain[i].y_advance) << i;
  }
  const auto horizontal = shape_vertical(small_font({{GFNT_TAG('k', 'e', 'r', 'n'),
      kern_subtables({{kCrossMachine, kern_machine({-49})}})}}), cps("ABAB"),
      GFNT_DIRECTION_TTB);
  for (size_t i = 0; i < 4; ++i) {
    EXPECT_EQ(horizontal[i].x_offset, plain[i].x_offset) << i;
  }
}

TEST(ShapeKern, ATableWithAStateMachineLeavesMarksTheirAdvance) {
  // GDEF calls C a mark. Marks lose their advance, except that HarfBuzz treats a `kern` table
  // with a state machine in it as Apple's and does not take them away.
  std::vector<uint8_t> gdef;
  for (uint16_t v : {1, 0, 12, 0, 0, 0, 1, 1, 4, 1, 1, 3, 1}) {
    gfnttest::put_u16(gdef, v);
  }
  const gfnttest::Table gdef_table{GFNT_TAG('G', 'D', 'E', 'F'), gdef};
  std::vector<uint8_t> pairs;
  for (uint16_t v : {0, 0, 0, 0}) {
    gfnttest::put_u16(pairs, v);
  }
  Glyphs g = shape_bytes(small_font({gdef_table, {GFNT_TAG('k', 'e', 'r', 'n'),
      kern_subtables({{0x0001, pairs}})}}), cps("ACB"));
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(g[1].x_advance, 0) << "with only pairs the mark is zeroed";
  g = shape_bytes(small_font({gdef_table, {GFNT_TAG('k', 'e', 'r', 'n'),
      kern_subtables({{kHorizontalMachine, kern_machine({-49})}})}}), cps("ACB"));
  EXPECT_EQ(g[1].x_advance, 500);
}

TEST(ShapeKern, AClassBasedSubtableCountsItsClassValuesFromTheSubtableStart) {
  // HarfBuzz's reading, found by experiment: a left class value is the offset of its
  // row from the start of the subtable, so A D is the first cell and C E the last.
  const auto font = small_font({{GFNT_TAG('k', 'e', 'r', 'n'), kern_format2()}});
  Glyphs ad = shape_bytes(font, cps("AD"));
  EXPECT_EQ(ad[0].x_advance, 490);   // -20 shared: -10 each
  EXPECT_EQ(ad[1].x_advance, 490);
  Glyphs be = shape_bytes(font, cps("BE"));
  EXPECT_EQ(be[0].x_advance, 460);   // -80
  Glyphs ce = shape_bytes(font, cps("CE"));
  EXPECT_EQ(ce[0].x_advance, 440);   // -120
}

TEST(ShapeKern, AGlyphOutsideAClassTableIsNotKernedByIt) {
  const auto font = small_font({{GFNT_TAG('k', 'e', 'r', 'n'), kern_format2()}});
  // F (6) has no row, so nothing follows it; G (7) is outside the right table, so
  // nothing precedes it either, whatever the left glyph's row would have given.
  EXPECT_EQ(shape_bytes(font, cps("FD"))[0].x_advance, 500);
  EXPECT_EQ(shape_bytes(font, cps("FE"))[0].x_advance, 500);
  EXPECT_EQ(shape_bytes(font, cps("AG"))[0].x_advance, 500);
  EXPECT_EQ(shape_bytes(font, cps("CG"))[0].x_advance, 500);
}

TEST(ShapeKern, AGposWithNoKernFeatureLeavesKerningToTheTable) {
  // A stub GPOS: a header whose script, feature and lookup lists are empty. The
  // font has nothing to say about kerning there, so the kern table does.
  std::vector<uint8_t> gpos;
  gfnttest::put_u16(gpos, 1);
  gfnttest::put_u16(gpos, 0);
  gfnttest::put_u16(gpos, 10);  // scripts
  gfnttest::put_u16(gpos, 12);  // features
  gfnttest::put_u16(gpos, 14);  // lookups
  gfnttest::put_u16(gpos, 0);
  gfnttest::put_u16(gpos, 0);
  gfnttest::put_u16(gpos, 0);
  Glyphs g = shape_bytes(
      small_font({{GFNT_TAG('G', 'P', 'O', 'S'), gpos},
                  {GFNT_TAG('k', 'e', 'r', 'n'), kern_format0({{1, 2, -50}})}}),
      cps("AB"));
  EXPECT_EQ(g[0].x_advance, 475);
}

TEST(ShapeKern, AnAppleHeaderIsReadToo) {
  std::vector<uint8_t> kern;
  gfnttest::put_u32(kern, 0x00010000);
  gfnttest::put_u32(kern, 1);
  gfnttest::put_u32(kern, 8 + 8 + 6);   // subtable length
  gfnttest::put_u16(kern, 0x0000);      // horizontal, format 0
  gfnttest::put_u16(kern, 0);           // tuple index
  gfnttest::put_u16(kern, 1);
  gfnttest::put_u16(kern, 0);
  gfnttest::put_u16(kern, 0);
  gfnttest::put_u16(kern, 0);
  gfnttest::put_u16(kern, 1);
  gfnttest::put_u16(kern, 2);
  gfnttest::put_s16(kern, -50);
  Glyphs g = shape_bytes(small_font({{GFNT_TAG('k', 'e', 'r', 'n'), kern}}),
      cps("AB"));
  EXPECT_EQ(g[0].x_advance, 475);
  EXPECT_EQ(g[1].x_offset, -25);
}

TEST(ShapeIgnorables, AJoinerIsDrawnAsTheSpaceGlyphWhenTheFontHasOneAndDroppedWhenItDoesNot) {
  // U+200D is default-ignorable: it has no ink and no width. A font with a space
  // glyph (here 7, from U+0020) keeps the run's length by showing that, with no
  // advance; a font without one drops it, and the cluster it was in goes with it.
  Glyphs with_space = shape_bytes(
      small_font({}, 8, {{0x20, 7}, {0x200D, 6}}), V{'A', 0x200D, 'B'});
  ASSERT_EQ(with_space.size(), 3u);
  EXPECT_EQ(with_space[1].glyph, 7u);
  EXPECT_EQ(with_space[1].x_advance, 0);
  // A joiner is part of the grapheme before it, so it shares its cluster.
  EXPECT_EQ(with_space[1].cluster, 0u);
  EXPECT_EQ(with_space[2].cluster, 2u);
  Glyphs without = shape_bytes(small_font({}, 8, {{0x200D, 6}}),
      V{'A', 0x200D, 'B'});
  ASSERT_EQ(without.size(), 2u);
  EXPECT_EQ(without[0].cluster, 0u);
  EXPECT_EQ(without[1].cluster, 2u);
}

TEST(ShapeMarks, AMarkWithNoGposIsZeroWidthAndPulledBackOverItsBase) {
  // GDEF with a glyph class definition giving glyph 6 the class mark. Without a
  // GPOS nothing says where it goes: its advance is taken away and it is moved
  // back over the base by that much (HarfBuzz then places it from the glyph's
  // extents, which this library does not do - hb_diff.py names the gap).
  std::vector<uint8_t> gdef;
  gfnttest::put_u16(gdef, 1);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 12);  // glyph class def
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 2);   // class def format 2
  gfnttest::put_u16(gdef, 1);
  gfnttest::put_u16(gdef, 6);
  gfnttest::put_u16(gdef, 6);
  gfnttest::put_u16(gdef, 3);   // mark
  Glyphs g = shape_bytes(small_font({{GFNT_TAG('G', 'D', 'E', 'F'), gdef}}, 8,
                             {{0x301, 6}}),
      V{'A', 0x301});
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].x_advance, 500);
  EXPECT_EQ(g[1].x_advance, 0);
  EXPECT_EQ(g[1].x_offset, -500);
  // A mark belongs to its base's cluster: a grapheme is never split.
  EXPECT_EQ(g[1].cluster, 0u);
}

TEST(ShapeDirection, ARightToLeftScriptIsShapedAsItIsReadAndComesBackInVisualOrder) {
  std::vector<uint8_t> bytes = small_font({});
  Glyphs rtl;
  {
    Font font(bytes);
    Request request;
    request.script = "hebr";
    request.rtl = true;
    EXPECT_EQ(shape(font, cps("AB"), request, &rtl), GFNT_OK);
  }
  ASSERT_EQ(rtl.size(), 2u);
  EXPECT_EQ(rtl[0].glyph, 2u);   // B first: the last letter is the leftmost
  EXPECT_EQ(rtl[0].cluster, 1u);
  EXPECT_EQ(rtl[1].glyph, 1u);
  EXPECT_EQ(rtl[1].cluster, 0u);
  // The same script given left-to-right text comes back in text order.
  Glyphs ltr;
  {
    Font font(bytes);
    Request request;
    request.script = "hebr";
    EXPECT_EQ(shape(font, cps("AB"), request, &ltr), GFNT_OK);
  }
  EXPECT_EQ(ids(ltr), (V{1, 2}));
}

// --- more of what the engine decides ---------------------------------------------

// layout-gsub.ttf gained a mark ligature glyph "ag" (38), and layout-gpos.ttf pair
// sets and cases of its own; see tools/fixtures/layout_fixtures.py.

TEST(Shape, ARuleOverMarksMayNotReachAcrossALigatureTheyBelongTo) {
  Font font("layout-gsub.ttf");
  // o acute o grave: dlig (IgnoreMarks) ligates the o's with the acute between
  // them, so the acute is the ligature's first component's and the grave its
  // second's. A rule over acute grave sees marks of two different components and
  // does not match; one that skips ligatures may look past the ligature to them.
  constexpr uint32_t kAG = 38;
  V text{'o', 0x301, 'o', 0x300};
  EXPECT_EQ(ids(run_of(font, text, "+dlig,+ss15")), (V{kOO, kAcute, kGrave}));
  EXPECT_EQ(ids(run_of(font, text, "+dlig,+ss16")), (V{kOO, kAG}));
  // Two marks that were never in a ligature do ligate.
  EXPECT_EQ(ids(run_of(font, V{0x301, 0x300}, "+ss15")), (V{kAG}));
  // A lookup that skips marks cannot match a rule made of them, whether the rule
  // starts on a mark (ss17) or has one as its second glyph (ss25: o acute -> x).
  EXPECT_EQ(ids(run_of(font, V{0x301, 0x300}, "+ss17")), (V{kAcute, kGrave}));
  EXPECT_EQ(ids(run_of(font, V{'o', 0x301}, "+ss25")), (V{kO, kAcute}));
}

TEST(Shape, AMarkReplacedByABaseIsABaseAndTakesRoom) {
  Font font("layout-gsub.ttf");
  // ss18: acute -> a. The substituted glyph has the class its new glyph has, so
  // it is no longer a mark to the lookups. The font has no GPOS, though, so the
  // shaper places marks itself, and it goes by the character: U+0301 is still a
  // combining mark, its advance is taken away and it is set over the o.
  Glyphs g = run_of(font, V{'o', 0x301}, "+ss18");
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[1].glyph, kA);
  EXPECT_EQ(g[1].x_advance, 0);
  EXPECT_EQ(g[1].x_offset, -510);
  EXPECT_EQ(g[1].y_offset, 662);
}

TEST(Shape, AChainOnlyAppliesToGlyphsItsFirstInputCoverageHolds) {
  Font font("layout-gsub.ttf");
  // ss19: [a b] c' [d e], with a nested lookup that turns x into y. The glyph after
  // the a is an x, not a c, so the rule does not apply to it and the x stays.
  EXPECT_EQ(ids(run_of(font, cps("axd"), "+ss19")), (V{kA, kX, kD}));
}

TEST(Shape, JoinersAreSkippedWhereAContextLooksAndNotInsideAMatch) {
  Font font("layout-gsub.ttf");
  // A ZWNJ between the f and the i stops the ligature, and a ZWJ does not. The
  // joiner itself is drawn as the space glyph, 1, with no advance.
  EXPECT_EQ(ids(run_of(font, V{'f', 0x200C, 'i'})), (V{kF, 1, kI}));
  EXPECT_EQ(ids(run_of(font, V{'f', 0x200D, 'i'})), (V{kFI, 1}));
  // In a chain's lookahead and backtrack a ZWNJ is skipped, so the rule applies.
  EXPECT_EQ(ids(run_of(font, V{'a', 'c', 0x200C, 'd'}, "+ss04")),
      (V{kA, kC, kC, kC, 1, kD}));
  EXPECT_EQ(ids(run_of(font, V{'a', 0x200C, 'c', 'd'}, "+ss04")),
      (V{kA, 1, kC, kC, kC, kD}));
}

TEST(Shape, NestedRecordsMayRewindAndMayAimAtWhatAnEarlierOneInserted) {
  Font font("layout-gsub.ttf");
  // ss20: records (2: c -> c c c) then (1: b -> x). The second rewinds over the
  // first's output to the b, which is now in the middle of it: a x c c c.
  EXPECT_EQ(ids(run_of(font, cps("abc"), "+ss20")), (V{kA, kX, kC, kC, kC}));
  EXPECT_EQ(ids(run_of(font, cps("abcabc"), "+ss20")),
      (V{kA, kX, kC, kC, kC, kA, kX, kC, kC, kC}));
  // ss21: records (0: a -> a a) then (1: a -> x), and index 1 is now the a the
  // first just inserted: a x b c.
  EXPECT_EQ(ids(run_of(font, cps("abc"), "+ss21")), (V{kA, kX, kB, kC}));
}

TEST(Shape, ALigatureOfOneComponentIsAReplacementAndAReverseLookupCannotBeCalled) {
  Font font("layout-gsub.ttf");
  // ss22: one-component ligature j -> k.
  EXPECT_EQ(ids(run_of(font, cps("j"), "+ss22")), (V{12}));
  // ss23: a context whose record names the reverse chaining lookup (rsub p' q by
  // z). A reverse lookup cannot be nested, so nothing happens.
  EXPECT_EQ(ids(run_of(font, cps("pq"), "+ss23")), (V{kP, kQ}));
}

TEST(Shape, AFeatureOffOnTheSecondGlyphOfAPairStopsThePair) {
  Font font("layout-gpos.ttf");
  // Both glyphs have to carry the feature: with it off on the V there is no A V.
  EXPECT_EQ(run_of(font, cps("AV"), "kern[1:2]=0")[0].x_advance, 700);
  EXPECT_EQ(run_of(font, cps("AV"))[0].x_advance, 620);
}

TEST(Shape, APairSetIsSearchedForItsSecondGlyph) {
  Font font("layout-gpos.ttf");
  // f has five partners (x -11, y -12, a -13, o -14, T -15) in one pair set.
  EXPECT_EQ(run_of(font, cps("fx"))[0].x_advance, 319);
  EXPECT_EQ(run_of(font, cps("fy"))[0].x_advance, 318);
  EXPECT_EQ(run_of(font, cps("fa"))[0].x_advance, 317);
  EXPECT_EQ(run_of(font, cps("fo"))[0].x_advance, 316);
  EXPECT_EQ(run_of(font, cps("fT"))[0].x_advance, 315);
  // A is not one of them.
  EXPECT_EQ(run_of(font, cps("fA"))[0].x_advance, 330);
}

TEST(Shape, AGlyphGivenAValueAsTheSecondOfAPairIsNotTheFirstOfTheNext) {
  Font font("layout-gpos.ttf");
  // A T carries a value for the T, so T is consumed; T o, which would shrink the T
  // by another 60 and shift it 30, is not tried. T keeps 605 (600 + 5 from A T).
  Glyphs g = run_of(font, cps("ATo"));
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(g[1].x_advance, 605);
  EXPECT_EQ(g[1].x_offset, 0);
  // Without the A in front, T o is a pair like any other.
  EXPECT_EQ(run_of(font, cps("To"))[0].x_advance, 540);
}

TEST(Shape, MarksOnTwoComponentsOfOneLigatureAreNotOnEachOther) {
  Font font("layout-gpos.ttf");
  // f acute i grave: the ligature takes both, the acute on its first component
  // (200, 700) and the grave on its last (450, 700); the mark-to-mark lookup does
  // not hang the grave on the acute, because they belong to different components.
  Glyphs g = run_of(font, V{'f', 0x301, 'i', 0x300});
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(g[1].x_offset, -360);   // acute: 200 - 560
  EXPECT_EQ(g[2].x_offset, -110);   // grave: 450 - 560
  EXPECT_EQ(g[2].y_offset, 50);
}

TEST(Shape, LigatureIdsAreReusedAndMarksStillFindTheirComponent) {
  Font font("layout-gpos.ttf");
  // Nine of f acute i. A ligature id is three bits, and the eighth would be 0,
  // which means "no ligature", so it takes the next one instead; every acute must
  // be on its ligature's first component.
  V text;
  for (int i = 0; i < 9; ++i) {
    text.insert(text.end(), {'f', 0x301, 'i'});
  }
  Glyphs g = run_of(font, text);
  ASSERT_EQ(g.size(), 18u);
  for (size_t i = 1; i < g.size(); i += 2) {
    EXPECT_EQ(g[i].glyph, 15u) << i;
    EXPECT_EQ(g[i].x_offset, -360) << "ligature " << i / 2;
  }
}

TEST(Shape, AMarkToMarkLookupThatSkipsLigaturesStillStopsAtTheLigature) {
  Font font("layout-gpos.ttf");
  // ss08: mark to mark, skipping ligatures. acute f_i grave: the grave's
  // predecessor is the ligature, which is not a mark, so it does not attach to
  // the acute on the far side of it.
  Glyphs g = run_of(font, V{0x301, 'f', 'i', 0x300}, "+ss08");
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(g[2].glyph, 16u);
}

TEST(ShapeDirection, AnIgnorableDeletedFromAReversedRunMergesItsClusterBackward) {
  // A Latin run read right to left is turned round first: C Z B A with Z a
  // zero-width space. The font has no space glyph, so Z is dropped; its cluster
  // (2) is less than the C before it (3), which then takes it, as it would if the
  // run had been left to right and C had come after.
  std::vector<uint8_t> bytes = small_font({}, 8, {{0x200B, 6}});
  Font font(bytes);
  Request request;
  request.rtl = true;
  Glyphs g;
  ASSERT_EQ(shape(font, V{'A', 'B', 0x200B, 'C'}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(g[0].glyph, 3u);
  EXPECT_EQ(g[0].cluster, 2u);
  EXPECT_EQ(g[1].cluster, 1u);
  EXPECT_EQ(g[2].cluster, 0u);
}

// --- hand-built layout tables: the plan --------------------------------------------

namespace {

struct HandLookup {
  uint16_t type;
  uint16_t flag;
  std::vector<uint8_t> subtable;
};

struct HandFeature {
  const char * tag;
  std::vector<uint16_t> lookups;
};

/** A single substitution, format 1: each glyph in @p glyphs gets @p delta added. */
std::vector<uint8_t> single_delta(const std::vector<uint16_t> & glyphs,
    int16_t delta) {
  std::vector<uint8_t> out;
  gfnttest::put_u16(out, 1);
  gfnttest::put_u16(out, 6);
  gfnttest::put_s16(out, delta);
  gfnttest::put_u16(out, 1);
  gfnttest::put_u16(out, static_cast<uint16_t>(glyphs.size()));
  for (uint16_t g : glyphs) {
    gfnttest::put_u16(out, g);
  }
  return out;
}

/**
 * A `GSUB` or `GPOS` with one script, one language system that lists every feature
 * (and names @p required, if it is not -1, as its required feature), and the given
 * lookups. Offsets are computed here so that a test names what it wants and not
 * where it goes.
 */
std::vector<uint8_t> layout_table(const char * script, int required,
    const std::vector<HandFeature> & features,
    const std::vector<HandLookup> & lookups) {
  std::vector<uint8_t> scripts;
  gfnttest::put_u16(scripts, 1);
  for (int i = 0; i < 4; ++i) {
    scripts.push_back(static_cast<uint8_t>(script[i]));
  }
  gfnttest::put_u16(scripts, 8);       // script table
  gfnttest::put_u16(scripts, 4);       // default language system
  gfnttest::put_u16(scripts, 0);       // no others
  gfnttest::put_u16(scripts, 0);       // lookup order
  gfnttest::put_u16(scripts, required < 0 ? 0xFFFF : static_cast<uint16_t>(required));
  gfnttest::put_u16(scripts, static_cast<uint16_t>(features.size()));
  for (size_t i = 0; i < features.size(); ++i) {
    gfnttest::put_u16(scripts, static_cast<uint16_t>(i));
  }

  std::vector<uint8_t> feature_list;
  gfnttest::put_u16(feature_list, static_cast<uint16_t>(features.size()));
  size_t at = 2 + 6 * features.size();
  std::vector<uint8_t> feature_tables;
  for (const HandFeature & f : features) {
    for (int i = 0; i < 4; ++i) {
      feature_list.push_back(static_cast<uint8_t>(f.tag[i]));
    }
    gfnttest::put_u16(feature_list, static_cast<uint16_t>(at + feature_tables.size()));
    gfnttest::put_u16(feature_tables, 0);
    gfnttest::put_u16(feature_tables, static_cast<uint16_t>(f.lookups.size()));
    for (uint16_t l : f.lookups) {
      gfnttest::put_u16(feature_tables, l);
    }
  }
  feature_list.insert(feature_list.end(), feature_tables.begin(),
      feature_tables.end());

  std::vector<uint8_t> lookup_list;
  gfnttest::put_u16(lookup_list, static_cast<uint16_t>(lookups.size()));
  std::vector<uint8_t> bodies;
  size_t base = 2 + 2 * lookups.size();
  for (const HandLookup & l : lookups) {
    gfnttest::put_u16(lookup_list, static_cast<uint16_t>(base + bodies.size()));
    gfnttest::put_u16(bodies, l.type);
    gfnttest::put_u16(bodies, l.flag);
    gfnttest::put_u16(bodies, 1);
    gfnttest::put_u16(bodies, 8);
    bodies.insert(bodies.end(), l.subtable.begin(), l.subtable.end());
  }
  lookup_list.insert(lookup_list.end(), bodies.begin(), bodies.end());

  std::vector<uint8_t> out;
  gfnttest::put_u16(out, 1);
  gfnttest::put_u16(out, 0);
  gfnttest::put_u16(out, 10);
  gfnttest::put_u16(out, static_cast<uint16_t>(10 + scripts.size()));
  gfnttest::put_u16(out, static_cast<uint16_t>(10 + scripts.size() + feature_list.size()));
  out.insert(out.end(), scripts.begin(), scripts.end());
  out.insert(out.end(), feature_list.begin(), feature_list.end());
  out.insert(out.end(), lookup_list.begin(), lookup_list.end());
  return out;
}

const GFNT_Tag kGSUB = GFNT_TAG('G', 'S', 'U', 'B');
const GFNT_Tag kGPOS = GFNT_TAG('G', 'P', 'O', 'S');

}  // namespace

TEST(ShapePlan, TheFeatureThatRunsBeforeTheOthersRunsBeforeThemWhateverItsLookupIndex) {
  // calt -> lookup 0 (A -> B), rvrn -> lookup 1 (B -> C). rvrn is the one feature
  // that has a pass to itself, ahead of everything: so lookup 1 runs first, finds no
  // B, and then lookup 0 makes the A a B. Run in index order it would be a C.
  Glyphs g = shape_bytes(small_font({{kGSUB,
          layout_table("latn", -1, {{"calt", {0}}, {"rvrn", {1}}},
              {{1, 0, single_delta({1}, 1)}, {1, 0, single_delta({2}, 1)}})}}),
      cps("A"));
  ASSERT_EQ(g.size(), 1u);
  EXPECT_EQ(g[0].glyph, 2u);
}

TEST(ShapePlan, ALookupSharedByTwoFeaturesRunsWhereEitherAppliesIt) {
  // ss01 and ss02 both name lookup 0 (A -> B). ss01 is on for the first code point
  // and ss02 for the second: the lookup's mask is the union of the two, so both are
  // substituted.
  Glyphs g = shape_bytes(small_font({{kGSUB,
          layout_table("latn", -1, {{"ss01", {0}}, {"ss02", {0}}},
              {{1, 0, single_delta({1}, 1)}})}}),
      cps("AA"), "ss01[0:1],ss02[1:2]");
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].glyph, 2u);
  EXPECT_EQ(g[1].glyph, 2u);
}

TEST(ShapePlan, TheFeatureALanguageSystemRequiresRunsWithoutBeingAsked) {
  Glyphs g = shape_bytes(small_font({{kGSUB,
          layout_table("latn", 0, {{"xxxx", {0}}},
              {{1, 0, single_delta({1}, 1)}})}}),
      cps("A"));
  ASSERT_EQ(g.size(), 1u);
  EXPECT_EQ(g[0].glyph, 2u);
}

TEST(ShapePlan, ARequiredFeatureIsNotMovedByARequestToTurnItsTagOff) {
  // calt (lookup 0, A -> B) is required and is also on by default, so it runs in the
  // stage after rvrn (lookup 1, B -> C) and the B stays. `-calt` is not a request
  // for a stage: the required feature goes back to the first stage with rvrn and, in
  // lookup order, A -> B -> C. (HarfBuzz 10.2.0.)
  std::vector<uint8_t> font = small_font({{kGSUB,
      layout_table("latn", 0, {{"calt", {0}}, {"rvrn", {1}}},
          {{1, 0, single_delta({1}, 1)}, {1, 0, single_delta({2}, 1)}})}});

  EXPECT_EQ(shape_bytes(font, cps("A"), "")[0].glyph, 2u);
  EXPECT_EQ(shape_bytes(font, cps("A"), "-calt")[0].glyph, 3u);
}

TEST(ShapePlan, ARequiredFeatureReadsOnlyTheGlobalBitOfAnAlternateLookup) {
  // The required feature names an alternate lookup for A (alternates 5 to 8). A
  // value of 3 for ss01 gives the glyphs bits beyond the global one, which the
  // required feature's mask does not include, so the first alternate is still the
  // one taken. (HarfBuzz 10.2.0.)
  std::vector<uint8_t> alternates;
  gfnttest::put_u16(alternates, 1);
  gfnttest::put_u16(alternates, 8);
  gfnttest::put_u16(alternates, 1);
  gfnttest::put_u16(alternates, 14);
  gfnttest::put_u16(alternates, 1);   // coverage: glyph 1
  gfnttest::put_u16(alternates, 1);
  gfnttest::put_u16(alternates, 1);
  gfnttest::put_u16(alternates, 4);   // the alternate set
  for (uint16_t g : {5, 6, 7, 8}) {
    gfnttest::put_u16(alternates, g);
  }
  std::vector<uint8_t> font = small_font({{kGSUB,
      layout_table("latn", 0, {{"xxxx", {0}}, {"ss01", {1}}},
          {{3, 0, alternates}, {1, 0, single_delta({2}, 1)}})}});

  EXPECT_EQ(shape_bytes(font, cps("A"), "")[0].glyph, 5u);
  EXPECT_EQ(shape_bytes(font, cps("A"), "ss01=3")[0].glyph, 5u);
}

TEST(ShapeKern, AGraphemeJoinerAtTheEndOfTheTextStopsNothingAndIsSkipped) {
  // The joiner stands in the way of reordering only where a mark follows it. At
  // the end of the text it is skipped like any default ignorable, so the pair
  // A + joiner is not a pair and A keeps its advance; before another letter it is
  // skipped too. (HarfBuzz 10.2.0, which reads the kern table.)
  Font font(small_font({{GFNT_TAG('k', 'e', 'r', 'n'), kern_format0({{1, 6, -50}})}},
      8, {{0x34F, 6}}));
  ASSERT_EQ(font.result, GFNT_OK);
  Request request;
  Glyphs g;

  ASSERT_EQ(shape(font, V{'A', 0x34F}, request, &g), GFNT_OK);
  ASSERT_GE(g.size(), 1u);
  EXPECT_EQ(g[0].x_advance, 500);
}

TEST(ShapeMarks, AMarkLeftAloneByALigatureOfItsNeighbourIsStillZeroedByTheFallback) {
  // FATHA, BEH, SHADDA with a `ccmp` ligature of the first two (glyphs 6 and 2 to
  // 5): the ligature has a base in it and is no longer a mark to the fallback that
  // places marks, so the shadda is one over it and loses its advance, though a
  // `GDEF` that classes it a base would not zero it. (HarfBuzz 10.2.0.)
  std::vector<uint8_t> ligature;
  gfnttest::put_u16(ligature, 1);
  gfnttest::put_u16(ligature, 8);          // coverage
  gfnttest::put_u16(ligature, 1);          // one set
  gfnttest::put_u16(ligature, 14);         // the set
  gfnttest::put_u16(ligature, 1);          // coverage: glyph 6
  gfnttest::put_u16(ligature, 1);
  gfnttest::put_u16(ligature, 6);
  gfnttest::put_u16(ligature, 1);          // the set: one ligature
  gfnttest::put_u16(ligature, 4);
  gfnttest::put_u16(ligature, 5);          // the glyph
  gfnttest::put_u16(ligature, 2);          // two components
  gfnttest::put_u16(ligature, 2);          // ... the second is glyph 2
  std::vector<uint8_t> gdef;               // classes: glyphs 1 to 7 are all bases
  gfnttest::put_u16(gdef, 1);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 12);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 1);
  gfnttest::put_u16(gdef, 1);
  gfnttest::put_u16(gdef, 7);
  for (int i = 0; i < 7; ++i) {
    gfnttest::put_u16(gdef, 1);
  }
  Font font(small_font({{kGSUB,
          layout_table("arab", -1, {{"ccmp", {0}}}, {{4, 0, ligature}})},
          {GFNT_TAG('G', 'D', 'E', 'F'), gdef}},
          8, {{0x64E, 6}, {0x628, 2}, {0x651, 7}}));
  ASSERT_EQ(font.result, GFNT_OK);
  Request request;
  Glyphs g;

  request.script = "arab";
  request.rtl = true;
  ASSERT_EQ(shape(font, V{0x64E, 0x628, 0x651}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].glyph, 7u);
  EXPECT_EQ(g[0].x_advance, 0);
  EXPECT_EQ(g[1].glyph, 5u);
  EXPECT_EQ(g[1].x_advance, 500);
}

TEST(ShapePlan, AScriptTheFontLacksFallsBackToLatinWhenThatIsAllItHas) {
  std::vector<uint8_t> font = small_font({{kGSUB,
      layout_table("latn", -1, {{"liga", {0}}}, {{1, 0, single_delta({1}, 1)}})}});
  // No script asked for, and one the font does not have: both reach latn.
  EXPECT_EQ(shape_bytes(font, cps("A"), "", "")[0].glyph, 2u);
  EXPECT_EQ(shape_bytes(font, cps("A"), "", "cyrl")[0].glyph, 2u);
}

TEST(ShapePlan, AGposThatKernsLeavesTheKernTableAlone) {
  // The GPOS has a kern feature, with no lookups: the font says it has taken over
  // kerning, so the kern table is not applied on top.
  Glyphs g = shape_bytes(small_font({{kGPOS, layout_table("latn", -1,
                                           {{"kern", {}}}, {})},
                                     {GFNT_TAG('k', 'e', 'r', 'n'),
                                      kern_format0({{1, 2, -50}})}}),
      cps("AB"));
  EXPECT_EQ(g[0].x_advance, 500);
}

TEST(ShapeSubstitution, AGlyphNumberThatWrapsPastTheEndOfTheRangeWraps) {
  // Format 1 adds a delta to the glyph modulo 65,536: glyph 1 plus -3 is 65534.
  Glyphs g = shape_bytes(small_font({{kGSUB, layout_table("latn", -1,
                                           {{"liga", {0}}},
                                           {{1, 0, single_delta({1}, -3)}})}}),
      cps("A"));
  ASSERT_EQ(g.size(), 1u);
  EXPECT_EQ(g[0].glyph, 65534u);
}

TEST(ShapeKern, AMarkBetweenTheTwoGlyphsOfAPairIsSkipped) {
  // A, a mark (glyph 6, class mark through GDEF), then B: the pair is A B across it.
  std::vector<uint8_t> gdef;
  gfnttest::put_u16(gdef, 1);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 12);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 2);
  gfnttest::put_u16(gdef, 1);
  gfnttest::put_u16(gdef, 6);
  gfnttest::put_u16(gdef, 6);
  gfnttest::put_u16(gdef, 3);
  Glyphs g = shape_bytes(small_font({{GFNT_TAG('G', 'D', 'E', 'F'), gdef},
                                     {GFNT_TAG('k', 'e', 'r', 'n'),
                                      kern_format0({{1, 2, -50}})}},
                             8, {{0x301, 6}}),
      V{'A', 0x301, 'B'});
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(g[0].x_advance, 475);
  EXPECT_EQ(g[2].x_offset, -25);
}

TEST(ShapeMarks, AMarkInAFontWithNoGlyphClassesIsAMarkByItsCharacter) {
  // No GDEF at all: which glyphs are marks has to come from the characters, and
  // U+0301 is a combining mark.
  Glyphs g = shape_bytes(small_font({}, 8, {{0x301, 6}}), V{'A', 0x301});
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[1].x_advance, 0);
  EXPECT_EQ(g[1].x_offset, -500);
}

// --- HarfBuzz's recorded answers ----------------------------------------------

namespace {

struct GoldenRow {
  std::string font, script, language, features, location, flag;
  std::vector<uint32_t> text;
  Glyphs want;
  std::string line;
};

std::vector<GoldenRow> golden_rows() {
  std::vector<GoldenRow> rows;
  std::ifstream in(gfnttest::data("golden/shape.txt"));
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') {
      continue;
    }
    std::vector<std::string> f;
    std::stringstream stream(line);
    std::string cell;
    while (std::getline(stream, cell, '\t')) {
      f.push_back(cell);
    }
    if (f.size() < 8) {
      f.resize(8);
    }
    GoldenRow row;
    row.line = line;
    row.font = f[0];
    row.script = f[1];
    row.language = f[2];
    row.features = f[3];
    row.location = f[4];
    row.flag = f[6];
    std::stringstream points(f[5]);
    std::string hex;
    while (points >> hex) {
      row.text.push_back(static_cast<uint32_t>(std::stoul(hex, nullptr, 16)));
    }
    if (f[7] != "-") {
      std::stringstream glyphs(f[7]);
      std::string one;
      while (glyphs >> one) {
        Glyph g{};
        long v[6];
        std::stringstream parts(one);
        std::string number;
        size_t i = 0;
        while (std::getline(parts, number, '/') && i < 6) {
          v[i++] = std::stol(number);
        }
        g = {static_cast<uint32_t>(v[0]), static_cast<uint32_t>(v[1]),
            static_cast<int32_t>(v[2]), static_cast<int32_t>(v[3]),
            static_cast<int32_t>(v[4]), static_cast<int32_t>(v[5])};
        row.want.push_back(g);
      }
    }
    rows.push_back(row);
  }
  return rows;
}

}  // namespace

TEST(ShapeGolden, EveryCaseShapesToWhatHarfBuzzSays) {
  std::vector<GoldenRow> rows = golden_rows();
  ASSERT_GT(rows.size(), 100u) << "the golden file is missing or empty";
  std::map<std::string, std::unique_ptr<Font>> fonts;
  size_t compared = 0;
  for (const GoldenRow & row : rows) {
    if (!fonts.count(row.font)) {
      fonts[row.font].reset(new Font(row.font));
      ASSERT_EQ(fonts[row.font]->result, GFNT_OK) << row.font;
    }
    Request request;
    request.script = row.script;
    request.language = row.language;
    request.features = row.features;
    request.location = row.location;
    // The direction the script is written in, as the driver that was held to
    // HarfBuzz chose it; a case that names no script takes its text's.
    request.rtl = gfnt_shape_script_direction(row.script == "-"
        ? gfnt_shape_script_of(row.text.data(), row.text.size())
        : tag4(row.script)) == GFNT_DIRECTION_RTL;
    Glyphs got;
    GFNT_Error error;
    ASSERT_EQ(shape(*fonts[row.font], row.text, request, &got, &error), GFNT_OK)
        << row.line;
    ++compared;
    EXPECT_EQ(got, row.want) << row.line;
  }
  EXPECT_EQ(compared, rows.size());
}

// --- corrupt layout tables ---------------------------------------------------

namespace {

/** Shape every golden case of a font and report the worst result seen. */
void shape_all(const Font & font, const std::vector<GoldenRow> & rows,
    const std::string & name) {
  for (const GoldenRow & row : rows) {
    if (row.font != name) {
      continue;
    }
    Request request;
    request.script = row.script;
    request.language = row.language;
    request.features = row.features;
    request.location = row.location;
    GFNT_Error error;
    Glyphs got;
    GFNT_Result result = shape(font, row.text, request, &got, &error);
    // A corrupt table may be shaped to anything the bytes happen to say, or
    // refused; it may not be anything else.
    EXPECT_TRUE(result == GFNT_OK || result == GFNT_ERR_CORRUPT
        || result == GFNT_ERR_UNSUPPORTED || result == GFNT_ERR_LIMIT)
        << gfnt_result_string(result) << " on " << row.line;
    if (result == GFNT_ERR_CORRUPT) {
      EXPECT_NE(error.table, 0u) << "a corrupt table is named";
    }
  }
}

}  // namespace

TEST(ShapeCorruption, EveryByteOfTheLayoutTablesOverwrittenInTurn) {
  std::vector<GoldenRow> rows = golden_rows();
  for (const char * name : {"layout-gsub.ttf", "layout-gpos.ttf",
           "variable-featurevars.ttf"}) {
    Font clean(name);
    ASSERT_EQ(clean.result, GFNT_OK);
    for (const char * table : {"GSUB", "GPOS"}) {
      size_t offset = 0;
      size_t length = 0;
      if (gfnt_face_table_range(clean.face, tag4(table), &offset, &length)
          != GFNT_OK) {
        continue;
      }
      for (size_t at = offset; at < offset + length; ++at) {
        for (uint8_t value : {uint8_t(0xFF), uint8_t(0x00), uint8_t(0x80)}) {
          std::vector<uint8_t> bytes = clean.bytes;
          if (bytes[at] == value) {
            continue;
          }
          bytes[at] = value;
          Font mutated(std::move(bytes));
          if (mutated.result != GFNT_OK) {
            continue;
          }
          shape_all(mutated, rows, name);
          if (HasFailure()) {
            FAIL() << "after setting byte " << (at - offset) << " of " << table
                   << " in " << name << " to " << int(value);
          }
        }
      }
    }
  }
}

TEST(ShapeCorruption, ATableShortenedAtEveryLengthIsRefusedOrShaped) {
  std::vector<GoldenRow> rows = golden_rows();
  for (const char * name : {"layout-gsub.ttf", "layout-gpos.ttf"}) {
    Font clean(name);
    ASSERT_EQ(clean.result, GFNT_OK);
    // Overwrite the tail of the file's layout tables with zeros from each point:
    // a table whose offsets point into emptiness.
    for (const char * table : {"GSUB", "GPOS"}) {
      size_t offset = 0;
      size_t length = 0;
      if (gfnt_face_table_range(clean.face, tag4(table), &offset, &length)
          != GFNT_OK) {
        continue;
      }
      for (size_t keep = 0; keep < length; keep += 3) {
        std::vector<uint8_t> bytes = clean.bytes;
        std::memset(bytes.data() + offset + keep, 0, length - keep);
        Font mutated(std::move(bytes));
        if (mutated.result != GFNT_OK) {
          continue;
        }
        shape_all(mutated, rows, name);
        if (HasFailure()) {
          FAIL() << "after zeroing " << table << " from " << keep << " in " << name;
        }
      }
    }
  }
}

// --- allocation failure ------------------------------------------------------

TEST(ShapeAllocation, EveryAllocationRefusedInTurnIsRefusedCleanly) {
  Font font("layout-gsub.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"-", "ffi hm"}, {"+ss13", "abc"}, {"+ss12", "aeb"}, {"+ss07", "ppqr"},
      {"salt=2", "aba"}};
  for (const auto & c : cases) {
    Request request;
    request.features = c.first == "-" ? "" : c.first;
    std::vector<uint32_t> text = cps(c.second);
    size_t requests = 0;
    {
      gfnttest::FailingAllocator counting(static_cast<size_t>(-1));
      Glyphs g;
      ASSERT_EQ(shape(font, text, request, &g, nullptr, counting.get()),
          GFNT_OK);
      requests = counting.requests();
      EXPECT_EQ(counting.live(), 0u) << "the run is freed by the caller's free";
    }
    ASSERT_GT(requests, 0u);
    for (size_t fail = 0; fail < requests; ++fail) {
      gfnttest::FailingAllocator failing(fail);
      Glyphs g;
      GFNT_Result result = shape(font, text, request, &g, nullptr,
          failing.get());
      EXPECT_TRUE(result == GFNT_OK || result == GFNT_ERR_OOM)
          << gfnt_result_string(result) << " failing request " << fail;
      EXPECT_EQ(failing.live(), 0u) << "request " << fail << " leaked";
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}


// --- normalisation, space fallback and the order of a reversed run -----------------

namespace {

/**
 * A font with 'A' (glyph 1), 'B' (2), a combining acute U+0301 (6), a combining
 * dot below U+0323 (5), and optionally the precomposed U+00C1 (7) and a space (3).
 */
std::vector<uint8_t> accent_font(bool with_composite, bool with_space = true) {
  std::vector<std::pair<uint32_t, uint16_t>> more = {{0x301, 6}, {0x323, 5}};
  if (with_composite) {
    more.push_back({0xC1, 7});
  }
  if (with_space) {
    more.push_back({0x20, 3});
  }
  return small_font({}, 8, more);
}

}  // namespace

TEST(ShapeNormalise, ABaseAndAMarkBecomeTheCompositeTheFontHas) {
  Font font(accent_font(true));
  Glyphs g = run_of(font, V{'A', 0x301});
  ASSERT_EQ(g.size(), 1u);
  EXPECT_EQ(g[0].glyph, 7u);
  EXPECT_EQ(g[0].cluster, 0u);
}

TEST(ShapeNormalise, ACompositeTheFontLacksIsTakenApart) {
  Font font(accent_font(false));
  Glyphs g = run_of(font, V{0xC1});
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].glyph, 1u);
  EXPECT_EQ(g[1].glyph, 6u);
  EXPECT_EQ(g[0].cluster, 0u);
  EXPECT_EQ(g[1].cluster, 0u);
}

TEST(ShapeNormalise, ACompositeTheFontHasIsKept) {
  Font font(accent_font(true));
  Glyphs g = run_of(font, V{0xC1});
  ASSERT_EQ(g.size(), 1u);
  EXPECT_EQ(g[0].glyph, 7u);
}

TEST(ShapeNormalise, MarksAreSortedByCombiningClassWhateverOrderTheyCameIn) {
  Font font(accent_font(false));
  // The dot below (class 220) goes before the acute (230) either way round.
  EXPECT_EQ(ids(run_of(font, V{'A', 0x301, 0x323})), (V{1, 5, 6}));
  EXPECT_EQ(ids(run_of(font, V{'A', 0x323, 0x301})), (V{1, 5, 6}));
}

TEST(ShapeNormalise, AMarkThatWillNotComposeKeepsItsPlace) {
  Font font(accent_font(true));
  // The dot below blocks nothing that matters here: A + acute composes past it.
  Glyphs g = run_of(font, V{'A', 0x323, 0x301});
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].glyph, 7u);
  EXPECT_EQ(g[1].glyph, 5u);
}

TEST(ShapeSpaces, ASpaceTheFontLacksIsSizedAsAFractionOfTheEm) {
  Font font(accent_font(false));
  // U+2003 EM SPACE is the whole em (1000 units), U+2002 EN SPACE half of it, U+2009
  // THIN SPACE a fifth, U+200A HAIR SPACE a sixteenth. All are the font's space glyph.
  Glyphs g = run_of(font, V{0x2003, 0x2002, 0x2009, 0x200A});
  ASSERT_EQ(g.size(), 4u);
  for (const Glyph & x : g) {
    EXPECT_EQ(x.glyph, 3u);
  }
  EXPECT_EQ(g[0].x_advance, 1000);
  EXPECT_EQ(g[1].x_advance, 500);
  EXPECT_EQ(g[2].x_advance, 200);
  EXPECT_EQ(g[3].x_advance, 63);
}

TEST(ShapeSpaces, ANoBreakSpaceTheFontLacksIsTheSpacesOwnWidth) {
  Font font(accent_font(false));
  Glyphs g = run_of(font, V{0xA0});
  ASSERT_EQ(g.size(), 1u);
  EXPECT_EQ(g[0].glyph, 3u);
  EXPECT_EQ(g[0].x_advance, 500);
}

TEST(ShapeDirection, AReversedRunKeepsEachMarkAfterItsBase) {
  Font font(accent_font(false));
  Glyphs g;
  Request request;
  request.rtl = true;
  // Text A, acute, B shaped right to left in a left to right script: the run is
  // turned round a grapheme at a time, so B comes first and the mark still follows
  // the A it belongs to.
  ASSERT_EQ(shape(font, V{'A', 0x301, 'B'}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(ids(g), (V{2, 1, 6}));
  EXPECT_EQ(g[0].cluster, 2u);
  EXPECT_EQ(g[1].cluster, 0u);
  EXPECT_EQ(g[2].cluster, 0u);
}


// --- script shapers ----------------------------------------------------------------

TEST(ShapeScript, TheScriptOfATextIsItsFirstCharacterThatBelongsToOne) {
  const uint32_t latin[] = {'1', ' ', 'a'};
  const uint32_t arabic[] = {'(', 0x627, 'a'};
  const uint32_t none[] = {'1', ' ', 0x301};

  EXPECT_EQ(gfnt_shape_script_of(latin, 3), GFNT_TAG('l', 'a', 't', 'n'));
  EXPECT_EQ(gfnt_shape_script_of(arabic, 3), GFNT_TAG('a', 'r', 'a', 'b'));
  EXPECT_EQ(gfnt_shape_script_of(none, 3), 0u);
  EXPECT_EQ(gfnt_shape_script_direction(GFNT_TAG('a', 'r', 'a', 'b')),
      GFNT_DIRECTION_RTL);
  EXPECT_EQ(gfnt_shape_script_direction(GFNT_TAG('l', 'a', 't', 'n')),
      GFNT_DIRECTION_LTR);
  EXPECT_EQ(gfnt_shape_script_direction(0), GFNT_DIRECTION_LTR);
}

namespace {

/**
 * A font that knows Arabic only as its pre-OpenType self does: BEH (glyph 4) and
 * its four presentation forms, isolated 5, final 6, initial 7, medial 8, and no
 * layout table at all.
 */
std::vector<uint8_t> beh_font() {
  return small_font({}, 10, {{0x628, 4}, {0xFE8F, 5}, {0xFE90, 6}, {0xFE91, 7},
      {0xFE92, 8}});
}

}  // namespace

TEST(ShapeArabic, AFontWithNoLayoutIsJoinedFromItsPresentationForms) {
  Font font(beh_font());
  Glyphs g;
  Request request;
  request.script = "arab";
  request.rtl = true;
  // One letter alone is its isolated form.
  ASSERT_EQ(shape(font, V{0x628}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{5}));
  // Three in a row: initial, medial, final in reading order - which, as the glyphs
  // come back in visual order, is last to first.
  ASSERT_EQ(shape(font, V{0x628, 0x628, 0x628}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{6, 8, 7}));
  EXPECT_EQ(g[0].cluster, 2u);
  EXPECT_EQ(g[2].cluster, 0u);
}

TEST(ShapeArabic, ALetterTakesTheFormTheTextBesideTheRunGivesIt) {
  // Glyphs 5 to 8 are the isolated, final, initial and medial forms.
  Font font(beh_font());
  struct Case {
    V before;
    V after;
    uint32_t form;
    uint32_t turned;  // set left to right by an override: the letter before is on its left, and joins it there
  };
  const Case cases[] = {
    {{}, {}, 5, 5}, {{0x628}, {}, 6, 7}, {{}, {0x628}, 7, 6}, {{0x628}, {0x628}, 8, 8},
    // Marks are looked past, at any number; only the nearest letter counts.
    {{0x628, 0x64E, 0x651, 0x64E, 0x651, 0x64E, 0x651, 0x64E}, {}, 6, 7},
    {{}, {0x64E, 0x628}, 7, 6}, {{0x628, 0x200C}, {}, 5, 5}, {{0x628, ' '}, {' ', 0x628}, 5, 5},
    {{0x200D}, {0x200D}, 8, 8},
    // Alef joins to the letter before it and to none after.
    {{0x627}, {0x627}, 7, 7},
  };
  for (const Case & c : cases) {
    Request request;
    Glyphs g;
    request.script = "arab";
    request.before = c.before;
    request.after = c.after;
    for (bool rtl : {true, false}) {
      request.rtl = rtl;
      ASSERT_EQ(shape(font, V{0x628}, request, &g), GFNT_OK);
      EXPECT_EQ(ids(g), (V{rtl ? c.form : c.turned})) << &c - cases << " " << rtl;
    }
  }
  // Only the ends of the run look out of it.
  Request request;
  Glyphs g;
  request.script = "arab";
  request.rtl = true;
  request.before = {0x628};
  ASSERT_EQ(shape(font, V{0x628, 0x628}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{6, 8}));
}

TEST(ShapeArabic, LettersInTwoFacesKeepTheFormsTheyHaveBesideEachOther) {
  // The second letter is only in the second face.
  Font first(beh_font());
  Font second(small_font({}, 10, {{0x62A, 4}, {0xFE95, 5}, {0xFE96, 6}, {0xFE97, 7}, {0xFE98, 8}}));
  const GFNT_Face * faces[2] = {first.face, second.face};
  const V text = {0x628, 0x62A, 0x628};
  GFNT_ShapeOptions options{};
  GFNT_FaceRuns out{};
  options.script = tag4("arab");
  options.direction = GFNT_DIRECTION_RTL;
  ASSERT_EQ(gfnt_faces_shape(faces, 2, text.data(), text.size(), &options, nullptr, &out, nullptr), GFNT_OK);
  ASSERT_EQ(out.count, 3u);
  EXPECT_EQ(out.runs[0].run.glyphs[0].glyph, 6u);
  EXPECT_EQ(out.runs[1].run.glyphs[0].glyph, 8u);
  EXPECT_EQ(out.runs[2].run.glyphs[0].glyph, 7u);
  gfnt_face_runs_free(&out);
}

TEST(ShapeArabic, AZeroWidthNonJoinerStopsTheJoin) {
  Font font(beh_font());
  Glyphs g;
  Request request;
  request.script = "arab";
  request.rtl = true;
  // beh, ZWNJ, beh: each is alone, and the joiner draws as nothing (the font has no
  // space either, so it is dropped from the run).
  ASSERT_EQ(shape(font, V{0x628, 0x200C, 0x628}, request, &g), GFNT_OK);
  std::vector<uint32_t> out = ids(g);
  EXPECT_EQ(std::count(out.begin(), out.end(), 5u), 2);
}

TEST(ShapeArabic, FormatCharactersTheDataListsAsNonJoiningBreakTheJoinAndTheRestAreSkipped) {
  Font font(beh_font());
  Request request;
  request.script = "arab";
  request.rtl = true;
  // Found by shaping each format character between two letters under HarfBuzz: these split
  // the word into two isolated letters.
  const uint32_t breaking[] = {0x600, 0x605, 0x6DD, 0x890, 0x891, 0x8E2, 0x180E, 0x2066, 0x2069};
  for (uint32_t u : breaking) {
    Glyphs g;
    ASSERT_EQ(shape(font, V{0x628, u, 0x628}, request, &g), GFNT_OK);
    std::vector<uint32_t> out = ids(g);
    EXPECT_EQ(std::count(out.begin(), out.end(), 5u), 2) << std::hex << u;
  }
  // The word joiner, the soft hyphen and the bidi marks are transparent: initial and final.
  const uint32_t skipped[] = {0x2060, 0xAD, 0x200E, 0x061C};
  for (uint32_t u : skipped) {
    Glyphs g;
    ASSERT_EQ(shape(font, V{0x628, u, 0x628}, request, &g), GFNT_OK);
    std::vector<uint32_t> out = ids(g);
    EXPECT_EQ(std::count(out.begin(), out.end(), 5u), 0) << std::hex << u;
    EXPECT_EQ(std::count(out.begin(), out.end(), 6u), 1) << std::hex << u;
    EXPECT_EQ(std::count(out.begin(), out.end(), 7u), 1) << std::hex << u;
  }
}

TEST(Shape, TheShorthandFormatControlsAreNotIgnorableAndAreDrawnAsNotdef) {
  Font font(beh_font());
  Request request;
  request.script = "arab";
  request.rtl = true;
  // HarfBuzz keeps U+1BCA0 to U+1BCA3 (unlike every other default-ignorable format character)
  // and draws the ones the font lacks as glyph 0.
  for (uint32_t u = 0x1BCA0; u <= 0x1BCA3; ++u) {
    Glyphs g;
    ASSERT_EQ(shape(font, V{0x628, u, 0x628}, request, &g), GFNT_OK);
    std::vector<uint32_t> out = ids(g);
    EXPECT_EQ(std::count(out.begin(), out.end(), 0u), 1) << std::hex << u;
  }
}

static const std::vector<uint8_t> k_medi_alternates = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x24, 0x00, 0x32, 0x00, 0x02,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x0E, 0x61, 0x72, 0x61, 0x62, 0x00, 0x0E,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x01, 0x6D, 0x65, 0x64, 0x69, 0x00, 0x08, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x04, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x08, 0x00, 0x01, 0x00, 0x12, 0x00, 0x01, 0x00, 0x08, 0x00, 0x04,
       0x00, 0x14, 0x00, 0x15, 0x00, 0x16, 0x00, 0x17, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x04};

TEST(ShapeArabic, ARangeOfAnotherValueDoesNotChangeTheFormTheJoiningGave) {
  // `medi` holds an alternate lookup for glyph 4 (alternates 20 to 23). A letter
  // joined on both sides is set to `medi` once, which picks the first alternate;
  // asking for `medi=2` over the first letter gives the field two bits, and the
  // middle letter must still be set to one, not to every bit of the field.
  // (HarfBuzz 10.2.0.)
  Font font(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_medi_alternates}}, 40,
      {{0x628, 4}}));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.script = "arab";
  request.rtl = true;
  ASSERT_EQ(shape(font, V{0x628, 0x628, 0x628}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{4, 20, 4}));
  request.features = "medi[0:1]=2";
  ASSERT_EQ(shape(font, V{0x628, 0x628, 0x628}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{4, 20, 21}));
}

TEST(ShapeArabic, ADualJoiningLetterBeforeAJoinerTakesItsInitialForm) {
  Font font(beh_font());
  Glyphs g;
  Request request;
  request.script = "arab";
  request.rtl = true;
  // beh, ZWJ: the joiner joins to its right in reading order, so beh is initial.
  ASSERT_EQ(shape(font, V{0x628, 0x200D}, request, &g), GFNT_OK);
  std::vector<uint32_t> out = ids(g);
  EXPECT_NE(std::find(out.begin(), out.end(), 7u), out.end());
}

TEST(ShapeHebrew, ALetterAndItsPointBecomeThePresentationFormTheFontHas) {
  Font composed(small_font({}, 6, {{0x5D1, 2}, {0x5BC, 3}, {0xFB31, 4}}));
  Font bare(small_font({}, 6, {{0x5D1, 2}, {0x5BC, 3}}));
  Glyphs g;
  Request request;
  request.script = "hebr";
  request.rtl = true;
  ASSERT_EQ(shape(composed, V{0x5D1, 0x5BC}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{4}));
  // A font without the form keeps the two: the point follows its letter in
  // reading order, so it comes first in the visual order the glyphs are returned in.
  ASSERT_EQ(shape(bare, V{0x5D1, 0x5BC}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 2}));
}

TEST(ShapeThai, SaraAmIsSplitAndItsNikhahitMovesBeforeAToneMark) {
  // KO KAI 2, MAI EK 3, NIKHAHIT 4, SARA AA 5.
  Font font(small_font({}, 8, {{0xE01, 2}, {0xE48, 3}, {0xE4D, 4}, {0xE32, 5}}));
  Glyphs g;
  Request request;
  request.script = "thai";
  ASSERT_EQ(shape(font, V{0xE01, 0xE33}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 4, 5}));
  // The tone mark that came before the vowel stays between the nikhahit and the
  // SARA AA it was written ahead of; one written after it stays after.
  ASSERT_EQ(shape(font, V{0xE01, 0xE48, 0xE33}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 4, 3, 5}));
  ASSERT_EQ(shape(font, V{0xE01, 0xE33, 0xE48}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 4, 5, 3}));
}

TEST(ShapeThai, LaoMaiKonGoesAfterTheNikhahitOfASaraAmToo) {
  // KO 2, MAI KON 3, NIGGAHITA 4, SARA AA 5.
  Font font(small_font({}, 8, {{0xE81, 2}, {0xEBB, 3}, {0xECD, 4}, {0xEB2, 5}}));
  Glyphs g;
  Request request;
  request.script = "lao ";
  ASSERT_EQ(shape(font, V{0xE81, 0xEBB, 0xEB3}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 4, 3, 5}));
}

TEST(ShapeUniversal, SignsHarfBuzzSortsDifferentlyFromTheDataAreSortedAsItDoes) {
  // Each case was found by shaping every pair of the script's characters against HarfBuzz.
  Glyphs g;
  Request request;
  {
    // The Devanagari spacing candrabindu is a sign: it stands alone with no circle and a vowel
    // sign after it has no base, so it takes one.
    Font font(small_font({}, 8, {{0xA8F2, 2}, {0x946, 3}, {0x25CC, 5}}));
    request.script = "deva";
    ASSERT_EQ(shape(font, V{0xA8F2}, request, &g), GFNT_OK);
    EXPECT_EQ(ids(g), (V{2}));
    ASSERT_EQ(shape(font, V{0xA8F2, 0x946}, request, &g), GFNT_OK);
    EXPECT_EQ(ids(g), (V{2, 5, 3}));
  }
  {
    // The Tibetan visarga takes a vowel sign as a letter does, with no circle.
    Font font(small_font({}, 8, {{0xF7F, 2}, {0xF71, 3}, {0x25CC, 5}}));
    request.script = "tibt";
    ASSERT_EQ(shape(font, V{0xF7F, 0xF71}, request, &g), GFNT_OK);
    EXPECT_EQ(ids(g), (V{2, 3}));
  }
  {
    // A Takri independent vowel does not take the dependent vowel signs that would remake it.
    Font font(small_font({}, 8, {{0x25CC, 5}}));
    request.script = "takr";
    ASSERT_EQ(shape(font, V{0x11680, 0x116AD}, request, &g), GFNT_OK);
    EXPECT_EQ(ids(g), (V{0, 5, 0}));
  }
}

TEST(ShapeKhmer, ADigitAfterACoengIsASyllableOfItsOwn) {
  // A consonant 2, the coeng 3, a digit 4, the vowel sign OE 5 (which splits into the pre-base
  // E 6 and the above-base sign 5). HarfBuzz sets the vowel in front of the digit and not in
  // front of the consonant: the digit has no subscript to take, so it starts a syllable.
  Font font(small_font({}, 8, {{0x1792, 2}, {0x17D2, 3}, {0x17E0, 4}, {0x17BE, 5}, {0x17C1, 6}}));
  Glyphs g;
  Request request;
  request.script = "khmr";
  ASSERT_EQ(shape(font, V{0x1792, 0x17D2, 0x17E0, 0x17BE}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 3, 6, 4, 5}));
}

TEST(ShapeMyanmar, ADigitAfterAViramaIsASyllableOfItsOwn) {
  // A consonant 2, the virama 3, a digit 4, the vowel sign E (written before) 5.
  Font font(small_font({}, 8, {{0x1028, 2}, {0x1039, 3}, {0x1040, 4}, {0x1031, 5}}));
  Glyphs g;
  Request request;
  request.script = "mym2";
  ASSERT_EQ(shape(font, V{0x1028, 0x1039, 0x1040, 0x1031}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 3, 5, 4}));
}

TEST(ShapeUniversal, ALoneRephaIsBrokenAndALoneStackerIsNot) {
  // Masaram Gondi REPHA (a repha) and Zanabazar CLUSTER-INITIAL RA (a stacker), against a font
  // whose cmap holds only the dotted circle 5 and the space 6 (the characters are outside the
  // plane the fixture's cmap reaches, so they draw as glyph 0). Each set against HarfBuzz in a
  // real font that has the circle.
  Font font(small_font({}, 8, {{0x25CC, 5}, {0x20, 6}}));
  Glyphs g;
  Request request;
  request.script = "gonm";
  ASSERT_EQ(shape(font, V{0x11D46}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{5, 0})) << "the circle stands in front of a lone repha";
  // A space is no base for it: the repha is broken and the space is set apart, after.
  ASSERT_EQ(shape(font, V{0x11D46, 0x20}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{5, 0, 6}));
  request.script = "zanb";
  ASSERT_EQ(shape(font, V{0x11A3A}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{0}));
  ASSERT_EQ(shape(font, V{0x11A3A, 0x20}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{0, 6}));
}

namespace {

/**
 * A font that knows a few Javanese characters and nothing of layout: the letter
 * A98F is glyph 2, the vowel sign TALING (written before its letter) 3, the vowel
 * sign TARUNG (written after) 4, the dotted circle 5, the space 6.
 */
std::vector<uint8_t> javanese_font() {
  return small_font({}, 8, {{0xA98F, 2}, {0xA9BA, 3}, {0xA9B4, 4}, {0x25CC, 5},
      {0x20, 6}});
}

}  // namespace

TEST(ShapeUniversal, AMarkWithNoBaseIsGivenTheDottedCircle) {
  Font font(javanese_font());
  Glyphs g;
  Request request;
  request.script = "java";
  ASSERT_EQ(shape(font, V{0xA9B4}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{5, 4}));
  EXPECT_EQ(g[0].cluster, 0u);
  // On its base it needs none.
  ASSERT_EQ(shape(font, V{0xA98F, 0xA9B4}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 4}));
}

TEST(ShapeUniversal, AVowelSignWrittenBeforeItsLetterIsMovedAheadOfIt) {
  Font font(javanese_font());
  Glyphs g;
  Request request;
  request.script = "java";
  ASSERT_EQ(shape(font, V{0xA98F, 0xA9BA}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 2}));
}

TEST(ShapeUniversal, AJoinerBetweenALetterAndItsMarkDoesNotBreakTheSyllable) {
  Font font(javanese_font());
  Glyphs g;
  Request request;
  request.script = "java";
  // The joiner is drawn as the space glyph, and no dotted circle appears.
  ASSERT_EQ(shape(font, V{0xA98F, 0x200C, 0xA9B4}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 6, 4}));
  // On its own a non-joiner is a broken syllable, as HarfBuzz has it.
  ASSERT_EQ(shape(font, V{0x200C}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{5, 6}));
}

TEST(ShapeUniversal, AMarkAfterASpaceIsLeftWithoutACircle) {
  Font font(javanese_font());
  Glyphs g;
  Request request;
  request.script = "java";
  ASSERT_EQ(shape(font, V{0x20, 0xA9B4}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{6, 4}));
}

namespace {

/**
 * A font that knows a few Devanagari characters and nothing of layout: KA is glyph
 * 2, the vowel sign I (written before its consonant) 3, the vowel sign AA 4, the
 * virama 5, the dotted circle 6.
 */
std::vector<uint8_t> devanagari_font() {
  return small_font({}, 8, {{0x915, 2}, {0x93F, 3}, {0x93E, 4}, {0x94D, 5},
      {0x25CC, 6}});
}

}  // namespace

TEST(ShapeIndic, ALeftVowelSignIsDrawnBeforeItsConsonant) {
  Font font(devanagari_font());
  Glyphs g;
  Request request;
  request.script = "deva";
  ASSERT_EQ(shape(font, V{0x915, 0x93F}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 2}));
  // The right-hand one stays where it is.
  ASSERT_EQ(shape(font, V{0x915, 0x93E}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 4}));
}

TEST(ShapeIndic, AVowelSignWithNoConsonantIsGivenTheDottedCircle) {
  Font font(devanagari_font());
  Glyphs g;
  Request request;
  request.script = "deva";
  ASSERT_EQ(shape(font, V{0x93E}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{6, 4}));
  // A left-hand one is moved ahead of the circle it stands on.
  ASSERT_EQ(shape(font, V{0x93F}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 6}));
}

TEST(ShapeIndic, TwoLeftVowelSignsComeBeforeTheirConsonantInTheOppositeOrder) {
  // KA 2, vowel sign E 3, vowel sign EE 4: HarfBuzz puts the one typed second
  // first.
  Font font(small_font({}, 8, {{0xB95, 2}, {0xBC6, 3}, {0xBC7, 4}, {0x25CC, 5}}));
  Glyphs g;
  Request request;
  request.script = "taml";
  ASSERT_EQ(shape(font, V{0xB95, 0xBC6, 0xBC7}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{4, 3, 2}));
}

TEST(ShapeIndic, ANuktaStaysWithTheLeftVowelSignItFollows) {
  // KA 2, vowel sign I 3, nukta 4 (Bengali): the nukta follows its vowel sign
  // to the front, but a nukta that followed the consonant stays behind it.
  Font font(small_font({}, 8, {{0x995, 2}, {0x9BF, 3}, {0x9BC, 4}, {0x25CC, 5}}));
  Glyphs g;
  Request request;
  request.script = "beng";
  ASSERT_EQ(shape(font, V{0x995, 0x9BF, 0x9BC}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 4, 2}));
  ASSERT_EQ(shape(font, V{0x995, 0x9BC, 0x9BF}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 2, 4}));
}

TEST(ShapeKhmer, TheLeftVowelAndTheCoengRaGoToTheFrontOfTheSyllable) {
  // KA 2, the left-hand vowel SRA E 3, the coeng 4, RA 5, the dotted circle 6.
  Font font(small_font({}, 8, {{0x1780, 2}, {0x17C1, 3}, {0x17D2, 4},
      {0x179A, 5}, {0x25CC, 6}}));
  Glyphs g;
  Request request;
  request.script = "khmr";
  ASSERT_EQ(shape(font, V{0x1780, 0x17C1}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 2}));
  ASSERT_EQ(shape(font, V{0x1780, 0x17D2, 0x179A}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{4, 5, 2}));
  // A sign with no base is given the circle.
  ASSERT_EQ(shape(font, V{0x17C1}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 6}));
}

TEST(ShapeMyanmar, TheLeftVowelAndTheMedialRaGoBeforeTheConsonant) {
  // KA 2, vowel sign E 3, medial RA 4, the dotted circle 5.
  Font font(small_font({}, 8, {{0x1000, 2}, {0x1031, 3}, {0x103C, 4},
      {0x25CC, 5}}));
  Glyphs g;
  Request request;
  request.script = "mymr";
  ASSERT_EQ(shape(font, V{0x1000, 0x1031}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 2}));
  ASSERT_EQ(shape(font, V{0x1000, 0x103C, 0x1031}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 4, 2}));
  // A joiner by itself is not a broken syllable.
  ASSERT_EQ(shape(font, V{0x200C}, request, &g), GFNT_OK);
  std::vector<uint32_t> out = ids(g);
  EXPECT_EQ(std::count(out.begin(), out.end(), 5u), 0);
}

TEST(ShapeMyanmar, TwoLeftVowelsComeOutInTheOppositeOrderToTheOneWritten) {
  // VOWEL SIGN E 2, SHAN E 3, the dotted circle 4.
  Font font(small_font({}, 8, {{0x1031, 2}, {0x1084, 3}, {0x25CC, 4}}));
  Glyphs g;
  Request request;
  request.script = "mym2";
  ASSERT_EQ(shape(font, V{0x1031, 0x1084}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 2, 4}));
  ASSERT_EQ(shape(font, V{0x1084, 0x1031}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 3, 4}));
}

TEST(ShapeMyanmar, UuStaysTheTwoLettersItWasMadeIntoUnlessAMarkFollows) {
  // LETTER U 2, LETTER UU 3, VOWEL SIGN II 4, KA 5.
  Font font(small_font({}, 8, {{0x1025, 2}, {0x1026, 3}, {0x102E, 4}, {0x1000, 5}}));
  Glyphs g;
  Request request;
  request.script = "mym2";
  ASSERT_EQ(shape(font, V{0x1026}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 4}));
  ASSERT_EQ(shape(font, V{0x1026, 0x1000}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 4, 5}));
  ASSERT_EQ(shape(font, V{0x1026, 0x102E}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 4}));
}

TEST(ShapeHangul, ATrailingJamoJoinsTheClusterOfASyllableTheFontHasButNotOtherwise) {
  // HIEUH 3, A 4, NIEUN 5, and the syllable HA 2 in one font and not in the other.
  Font with(small_font({}, 8, {{0xD558, 2}, {0x1112, 3}, {0x1161, 4},
      {0x11AB, 5}}));
  Font without(small_font({}, 8, {{0x1112, 3}, {0x1161, 4}, {0x11AB, 5}}));
  Glyphs g;
  Request request;
  request.script = "hang";
  // HarfBuzz: the font has HA but nothing for HA+NIEUN, so HA is taken apart and
  // the jamo that followed is part of the syllable.
  ASSERT_EQ(shape(with, V{0xD558, 0x11AB}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(g[2].cluster, 0u);
  // A font without HA only takes it apart: the NIEUN after it stands alone.
  ASSERT_EQ(shape(without, V{0xD558, 0x11AB}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(ids(g), (V{3, 4, 5}));
  EXPECT_EQ(g[1].cluster, 0u);
  EXPECT_EQ(g[2].cluster, 1u);
}

TEST(ShapeHangul, AJoinerAfterASyllableOfJamoIsInItsCluster) {
  Font font(small_font({}, 8, {{0x1112, 3}, {0x1161, 4}, {0x11AB, 5}, {0x20, 7}}));
  Glyphs g;
  Request request;
  request.script = "hang";
  ASSERT_EQ(shape(font, V{0x1112, 0x1161, 0x11AB, 0x200D}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 4u);
  for (const Glyph & x : g) {
    EXPECT_EQ(x.cluster, 0u);
  }
}

TEST(ShapeHangul, TheFillersAreDrawnWithTheFontsOwnGlyphsNotHidden) {
  // U+115F, U+1160, U+3164 and U+FFA0 are default-ignorable in Unicode and are
  // not so for HarfBuzz: it keeps the glyph the font has for them.
  Font font(small_font({}, 8, {{0x115F, 5}, {0x1160, 6}, {0x3164, 4}, {0xFFA0, 3},
      {0x20, 7}}));
  Glyphs g;
  Request request;
  request.script = "hang";
  ASSERT_EQ(shape(font, V{0x115F, 0x1160, 0x3164, 0xFFA0}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{5, 6, 4, 3}));
}

TEST(ShapeHangul, JamoBecomeTheSyllableTheFontHasAndStayJamoWhenItHasNone) {
  // HAN 2, the jamo HIEUH 3, A 4, NIEUN 5, the tone mark 6.
  Font composed(small_font({}, 8, {{0xD55C, 2}, {0x1112, 3}, {0x1161, 4},
      {0x11AB, 5}, {0x302E, 6}}));
  Font jamo_only(small_font({}, 8, {{0x1112, 3}, {0x1161, 4}, {0x11AB, 5}}));
  Glyphs g;
  Request request;
  request.script = "hang";
  ASSERT_EQ(shape(composed, V{0x1112, 0x1161, 0x11AB}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2}));
  EXPECT_EQ(g[0].cluster, 0u);
  // The syllable and a trailing jamo make the syllable with it.
  ASSERT_EQ(shape(composed, V{0xD558, 0x11AB}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2}));
  // A font with only the jamo keeps them, and a syllable it lacks is taken apart.
  ASSERT_EQ(shape(jamo_only, V{0x1112, 0x1161, 0x11AB}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 4, 5}));
  ASSERT_EQ(shape(jamo_only, V{0xD55C}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 4, 5}));
  // A tone mark with width goes in front of its syllable.
  ASSERT_EQ(shape(composed, V{0xD55C, 0x302E}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{6, 2}));
  // And in a run written right to left, where the tone mark came first, it and
  // the syllable are one cluster, as HarfBuzz has them.
  request.rtl = true;
  ASSERT_EQ(shape(composed, V{0x302F, 0xD55C}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].cluster, g[1].cluster);
}

TEST(ShapeAllocation, EveryAllocationRefusedInTurnInTheScriptShapersToo) {
  struct Case {
    const char * script;
    std::vector<std::pair<uint32_t, uint16_t>> cmap;
    std::vector<uint32_t> text;
  };
  const std::vector<Case> cases = {
      {"deva", {{0x915, 2}, {0x93F, 3}, {0x94D, 4}, {0x930, 5}, {0x25CC, 6},
          {0x200D, 7}}, {0x930, 0x94D, 0x915, 0x93F, 0x94D, 0x200D, 0x93F, 0x93F}},
      {"java", {{0xA98F, 2}, {0xA9BA, 3}, {0xA9B4, 4}, {0xA9C0, 5}, {0x25CC, 6}},
          {0xA9B4, 0xA98F, 0xA9BA, 0xA9C0, 0xA9C0, 0x200C}},
      {"khmr", {{0x1780, 2}, {0x17C1, 3}, {0x17D2, 4}, {0x179A, 5}, {0x25CC, 6}},
          {0x1780, 0x17D2, 0x179A, 0x17C1, 0x17C1, 0x17D2}},
      {"mymr", {{0x1000, 2}, {0x1031, 3}, {0x103C, 4}, {0x1039, 5}, {0x25CC, 6}},
          {0x1000, 0x103C, 0x1031, 0x1039, 0x1000, 0x103C}},
      {"hang", {{0xD55C, 2}, {0x1112, 3}, {0x1161, 4}, {0x11AB, 5}, {0x302E, 6}},
          {0x1112, 0x1161, 0x11AB, 0xD558, 0x11AB, 0x302E}},
      {"thai", {{0xE01, 2}, {0xE33, 3}, {0xE4D, 4}, {0xE32, 5}, {0xE48, 6}},
          {0xE01, 0xE48, 0xE33, 0xE01, 0xE33}},
  };
  for (const auto & c : cases) {
    Font font(small_font({}, 8, c.cmap));
    Request request;
    size_t requests = 0;
    request.script = c.script;
    {
      gfnttest::FailingAllocator counting(static_cast<size_t>(-1));
      Glyphs g;
      ASSERT_EQ(shape(font, c.text, request, &g, nullptr, counting.get()),
          GFNT_OK) << c.script;
      requests = counting.requests();
      EXPECT_EQ(counting.live(), 0u) << c.script;
    }
    ASSERT_GT(requests, 0u) << c.script;
    for (size_t fail = 0; fail < requests; ++fail) {
      gfnttest::FailingAllocator failing(fail);
      Glyphs g;
      GFNT_Result result = shape(font, c.text, request, &g, nullptr,
          failing.get());
      EXPECT_TRUE(result == GFNT_OK || result == GFNT_ERR_OOM)
          << c.script << ": " << gfnt_result_string(result)
          << " failing request " << fail;
      EXPECT_EQ(failing.live(), 0u) << c.script << ": request " << fail
          << " leaked";
    }
  }
}

// --- vertical text and mirroring ---------------------------------------------------

static const std::vector<uint8_t> k_vertxadv = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x24, 0x00, 0x32, 0x00, 0x02,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x0E, 0x6C, 0x61, 0x74, 0x6E, 0x00, 0x0E,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x01, 0x6B, 0x65, 0x72, 0x6E, 0x00, 0x08, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x08, 0x00, 0x01, 0x00, 0x08, 0x00, 0x04, 0x00, 0x32, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x01};

TEST(ShapeVertical, AnXAdvanceAdjustmentIsLeftOutOfVerticalText) {
  // A `kern` single adjustment of 50 units of x advance to glyph A. In horizontal
  // text A is 550 wide; in vertical text the pen moves along y only and the value
  // is dropped. (HarfBuzz 10.2.0.)
  Glyphs h = shape_vertical(small_font({{GFNT_TAG('G', 'P', 'O', 'S'), k_vertxadv}}),
      cps("A"), GFNT_DIRECTION_LTR);
  Glyphs v = shape_vertical(small_font({{GFNT_TAG('G', 'P', 'O', 'S'), k_vertxadv}}),
      cps("A"), GFNT_DIRECTION_TTB);

  ASSERT_EQ(h.size(), 1u);
  EXPECT_EQ(h[0].x_advance, 550);
  ASSERT_EQ(v.size(), 1u);
  EXPECT_EQ(v[0].x_advance, 0);
}

TEST(ShapeVertical, AdvancesComeFromVmtxAndTheOriginFromVorg) {
  Glyphs g = shape_vertical(small_font(vertical_tables(8, true)), cps("AB"),
      GFNT_DIRECTION_TTB);
  // Down is negative. The pen sits half the glyph's width across and at VORG's
  // height, so the glyph moves left by 250 and down by that height.
  EXPECT_EQ(g, (Glyphs{{1, 0, 0, -700, -250, -880}, {2, 1, 0, -700, -250, -760}}));
}

TEST(ShapeVertical, TheOriginOfAColorGlyphComesFromItsOutlineNotItsColorBox) {
  // color-v0-edges.ttf: B is two empty layers, which HarfBuzz measures as a unit box at
  // the origin, but the glyph's own outline is 0..720 high and vmtx gives a top side
  // bearing of 30, so the pen sits 750 above it. A origin from the color box would be
  // 30. (HarfBuzz 10.2.0; Bungee Spice, a real font, holds the same in hb_diff.)
  Font font("color-v0-edges.ttf");
  ASSERT_EQ(font.result, GFNT_OK);
  Request request;
  request.vertical = GFNT_DIRECTION_TTB;
  Glyphs g;
  ASSERT_EQ(shape(font, cps("B"), request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 1u);
  EXPECT_EQ(g[0].y_offset, -750);
}

TEST(ShapeVertical, AVvarMovesTheAdvanceHeightAtALocation) {
  // vmtx gives every glyph 700; the VVAR's one region, full at wght=900, adds
  // 100 to glyph 1 and takes 50 from glyph 2 (no advance mapping, so the glyph
  // number is the row). The origin has no mapping and does not move. The
  // horizontal pen position, half the hmtx advance, does not either.
  // (HarfBuzz 10.2.0.)
  std::vector<uint8_t> vvar;
  gfnttest::put_u16(vvar, 1);
  gfnttest::put_u16(vvar, 0);
  gfnttest::put_u32(vvar, 24);                     // the store
  for (int i = 0; i < 4; ++i) {
    gfnttest::put_u32(vvar, 0);                    // no mappings
  }
  gfnttest::put_u16(vvar, 1);                      // store format
  gfnttest::put_u32(vvar, 12);                     // region list
  gfnttest::put_u16(vvar, 1);                      // one data set
  gfnttest::put_u32(vvar, 22);
  gfnttest::put_u16(vvar, 1);                      // one axis
  gfnttest::put_u16(vvar, 1);                      // one region
  gfnttest::put_u16(vvar, 0);                      // start
  gfnttest::put_u16(vvar, 0x4000);                 // peak
  gfnttest::put_u16(vvar, 0x4000);                 // end
  gfnttest::put_u16(vvar, 4);                      // items
  gfnttest::put_u16(vvar, 1);                      // short deltas
  gfnttest::put_u16(vvar, 1);                      // regions used
  gfnttest::put_u16(vvar, 0);
  gfnttest::put_s16(vvar, 0);
  gfnttest::put_s16(vvar, 100);
  gfnttest::put_s16(vvar, -50);
  gfnttest::put_s16(vvar, 0);
  std::vector<gfnttest::Table> tables = vertical_tables(8, true);
  tables.push_back({GFNT_TAG('f', 'v', 'a', 'r'), one_axis_fvar()});
  tables.push_back({GFNT_TAG('V', 'V', 'A', 'R'), vvar});
  Font font(small_font(tables, 8, {}));
  ASSERT_EQ(font.result, GFNT_OK);
  Request request;
  Glyphs g;

  request.vertical = GFNT_DIRECTION_TTB;
  ASSERT_EQ(shape(font, cps("AB"), request, &g), GFNT_OK);
  EXPECT_EQ(g, (Glyphs{{1, 0, 0, -700, -250, -880}, {2, 1, 0, -700, -250, -760}}));
  request.location = "wght=900";
  ASSERT_EQ(shape(font, cps("AB"), request, &g), GFNT_OK);
  EXPECT_EQ(g, (Glyphs{{1, 0, 0, -800, -250, -880}, {2, 1, 0, -650, -250, -760}}));
}

namespace {

/** Glyphs 1 and 2 are boxes 300 wide and 600 high, and the head says short offsets. */
std::vector<gfnttest::Table> box_outlines() {
  std::vector<std::vector<uint8_t>> glyphs(1);   // .notdef is empty
  for (int i = 0; i < 7; ++i) {
    glyphs.push_back(gfnttest::build_glyf_glyph(
        {{{0, 0, true}, {300, 0, true}, {300, 600, true}, {0, 600, true}}}));
  }
  std::vector<uint8_t> glyf, loca;
  bool long_form = false;
  gfnttest::build_glyf_and_loca(glyphs, &glyf, &loca, &long_form);
  return {{GFNT_TAG('m', 'a', 'x', 'p'), gfnttest::build_maxp(8)},
      {GFNT_TAG('g', 'l', 'y', 'f'), glyf}, {GFNT_TAG('l', 'o', 'c', 'a'), loca}};
}

}  // namespace

TEST(ShapeVertical, AFontWithFvarAndOutlinesButNoGvarKeepsItsOriginAtALocation) {
  // Nothing moves the outlines, so the origin is the box's top (600) plus vmtx's
  // top side bearing (50) at the default and at a location alike, and not the
  // ascender the font falls back to when it has no outline to measure.
  // (HarfBuzz 10.2.0.)
  std::vector<gfnttest::Table> tables = vertical_tables(8, false);
  tables.push_back({GFNT_TAG('f', 'v', 'a', 'r'), one_axis_fvar()});
  for (const gfnttest::Table & t : box_outlines()) {
    tables.push_back(t);
  }
  Font font(small_font(tables, 8, {}));
  ASSERT_EQ(font.result, GFNT_OK);
  Request request;
  Glyphs g;

  request.vertical = GFNT_DIRECTION_TTB;
  ASSERT_EQ(shape(font, cps("A"), request, &g), GFNT_OK);
  EXPECT_EQ(g, (Glyphs{{1, 0, 0, -700, -250, -650}}));
  request.location = "wght=900";
  ASSERT_EQ(shape(font, cps("A"), request, &g), GFNT_OK);
  EXPECT_EQ(g, (Glyphs{{1, 0, 0, -700, -250, -650}}));
}

TEST(ShapeVertical, AtALocationAFontWithNoVmtxHangsAGlyphFromItsBoxAndAnEmptyOneFromZero) {
  // No vmtx, so the top side bearing is 0: the origin is the box's top (600), and
  // .notdef, which has no outline, is at 0. At the default the glyph is centred in
  // the line instead. (HarfBuzz 10.2.0.)
  std::vector<gfnttest::Table> tables = {{GFNT_TAG('f', 'v', 'a', 'r'), one_axis_fvar()}};
  for (const gfnttest::Table & t : box_outlines()) {
    tables.push_back(t);
  }
  Font font(small_font(tables, 8, {{'0', 0}}));
  ASSERT_EQ(font.result, GFNT_OK);
  Request request;
  Glyphs g;

  request.vertical = GFNT_DIRECTION_TTB;
  request.location = "wght=900";
  ASSERT_EQ(shape(font, V{'A', '0'}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].y_offset, -600);
  EXPECT_EQ(g[1].y_offset, 0);
}

TEST(ShapeVertical, AVvarMovesTheTopSideBearingThatTheOriginIsBuiltFrom) {
  // Glyph 1's box tops out at 600 and vmtx's top side bearing is 50. The VVAR's
  // top-bearing mapping sends glyph 1 to the row that adds 100 at wght=900 and
  // glyph 2 to the one that takes 50, so the origin goes from 650 to 750 and 600.
  // A VVAR with no such mapping leaves the bearing alone. (HarfBuzz 10.2.0.)
  auto build = [](bool with_map) {
    std::vector<uint8_t> vvar;
    gfnttest::put_u16(vvar, 1);
    gfnttest::put_u16(vvar, 0);
    gfnttest::put_u32(vvar, 24);                   // the store
    gfnttest::put_u32(vvar, 0);                    // no advance mapping
    gfnttest::put_u32(vvar, with_map ? 62 : 0);    // top side bearing mapping
    gfnttest::put_u32(vvar, 0);
    gfnttest::put_u32(vvar, 0);
    gfnttest::put_u16(vvar, 1);                    // store format
    gfnttest::put_u32(vvar, 12);                   // region list
    gfnttest::put_u16(vvar, 1);                    // one data set
    gfnttest::put_u32(vvar, 22);
    gfnttest::put_u16(vvar, 1);                    // one axis
    gfnttest::put_u16(vvar, 1);                    // one region
    gfnttest::put_u16(vvar, 0);                    // start
    gfnttest::put_u16(vvar, 0x4000);               // peak
    gfnttest::put_u16(vvar, 0x4000);               // end
    gfnttest::put_u16(vvar, 4);                    // items
    gfnttest::put_u16(vvar, 1);                    // short deltas
    gfnttest::put_u16(vvar, 1);                    // regions used
    gfnttest::put_u16(vvar, 0);
    gfnttest::put_s16(vvar, 0);
    gfnttest::put_s16(vvar, 100);
    gfnttest::put_s16(vvar, -50);
    gfnttest::put_s16(vvar, 0);
    if (with_map) {
      gfnttest::put_u16(vvar, 0x0001);             // two inner bits, one byte each
      gfnttest::put_u16(vvar, 8);
      for (uint8_t row : {0, 1, 2, 3, 0, 0, 0, 0}) {
        vvar.push_back(row);
      }
    }
    std::vector<gfnttest::Table> tables = vertical_tables(8, false);
    tables.push_back({GFNT_TAG('f', 'v', 'a', 'r'), one_axis_fvar()});
    for (const gfnttest::Table & t : box_outlines()) {
      tables.push_back(t);
    }
    tables.push_back({GFNT_TAG('V', 'V', 'A', 'R'), vvar});
    return small_font(tables, 8, {});
  };
  Request request;
  Glyphs g;

  request.vertical = GFNT_DIRECTION_TTB;
  request.location = "wght=900";
  Font mapped(build(true));
  ASSERT_EQ(mapped.result, GFNT_OK);
  ASSERT_EQ(shape(mapped, cps("AB"), request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].y_offset, -750);
  EXPECT_EQ(g[1].y_offset, -600);
  Font plain(build(false));
  ASSERT_EQ(plain.result, GFNT_OK);
  ASSERT_EQ(shape(plain, cps("AB"), request, &g), GFNT_OK);
  EXPECT_EQ(g[0].y_offset, -650);
  EXPECT_EQ(g[1].y_offset, -650);
}

TEST(ShapeMarks, AFontWithFvarAndOutlinesButNoGvarPlacesItsMarksAsAtTheDefault) {
  // Nothing moves the outlines, so a mark is put over its base by the same boxes at
  // a location as without one: the base's box starts at x=50 and the mark's at 150
  // while hmtx gives both a side bearing of 0. (HarfBuzz 10.2.0.)
  std::vector<std::vector<uint8_t>> glyphs(1);
  for (int i = 1; i < 8; ++i) {
    int16_t x0 = i == 6 ? 150 : 50;
    int16_t x1 = i == 6 ? 250 : 350;
    glyphs.push_back(gfnttest::build_glyf_glyph(
        {{{x0, 0, true}, {x1, 0, true}, {x1, 600, true}, {x0, 600, true}}}));
  }
  std::vector<uint8_t> glyf, loca;
  bool long_form = false;
  gfnttest::build_glyf_and_loca(glyphs, &glyf, &loca, &long_form);
  std::vector<gfnttest::Table> tables = {
      {GFNT_TAG('m', 'a', 'x', 'p'), gfnttest::build_maxp(8)},
      {GFNT_TAG('g', 'l', 'y', 'f'), glyf}, {GFNT_TAG('l', 'o', 'c', 'a'), loca},
      {GFNT_TAG('f', 'v', 'a', 'r'), one_axis_fvar()}};
  Font font(small_font(tables, 8, {{0x301, 6}}));
  ASSERT_EQ(font.result, GFNT_OK);
  Request request;
  Glyphs plain, moved;

  ASSERT_EQ(shape(font, V{'A', 0x301}, request, &plain), GFNT_OK);
  request.location = "wght=900";
  ASSERT_EQ(shape(font, V{'A', 0x301}, request, &moved), GFNT_OK);
  ASSERT_EQ(plain.size(), 2u);
  EXPECT_EQ(moved, plain);
  EXPECT_NE(plain[1].x_offset, 0);
}

TEST(ShapeVertical, AGlyphThatVmtxHasNoMetricForHasNoAdvance) {
  // vmtx here holds one long metric and nothing after it: glyph 0 has the advance,
  // glyphs 1 and 2 are past what the table says and have none, and a glyph the font
  // does not have has none either. (HarfBuzz 10.2.0.)
  Glyphs g = shape_vertical(small_font(vertical_tables(1, false), 8,
      {{'0', 100}}), V{'A', '0'}, GFNT_DIRECTION_TTB);
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].y_advance, 0);
  EXPECT_EQ(g[1].y_advance, 0);
}

TEST(ShapeVertical, WithoutVorgTheOriginIsTheAscender) {
  Glyphs g = shape_vertical(small_font(vertical_tables(8, false)), cps("A"),
      GFNT_DIRECTION_TTB);
  EXPECT_EQ(g, (Glyphs{{1, 0, 0, -700, -250, -800}}));
}

TEST(ShapeVertical, WithoutVmtxAnAdvanceIsTheHeightOfTheLine) {
  Glyphs g = shape_vertical(small_font({}), cps("A"), GFNT_DIRECTION_TTB);
  EXPECT_EQ(g[0].y_advance, -1000);
  EXPECT_EQ(g[0].x_advance, 0);
}

TEST(ShapeVertical, BottomToTopComesBackInVisualOrder) {
  Glyphs g = shape_vertical(small_font(vertical_tables(8, true)), cps("AB"),
      GFNT_DIRECTION_BTT);
  EXPECT_EQ(g, (Glyphs{{2, 1, 0, -700, -250, -760}, {1, 0, 0, -700, -250, -880}}));
}

TEST(ShapeVertical, TheVertFeatureReplacesTheHorizontalOnes) {
  Font font("layout-gpos.ttf");
  Request request;
  request.vertical = GFNT_DIRECTION_TTB;
  Glyphs vertical, horizontal;
  ASSERT_EQ(shape(font, cps("AV"), request, &vertical), GFNT_OK);
  ASSERT_EQ(shape(font, cps("AV"), Request{}, &horizontal), GFNT_OK);
  // The font kerns A V; vertical text does not ask for `kern`.
  EXPECT_NE(horizontal[0].x_advance, vertical[0].x_advance);
  EXPECT_EQ(vertical[0].x_advance, 0);
}

TEST(ShapeVertical, KerningAskedForIsTheFeatureOfTheRunsDirection) {
  // `kern` makes glyph 1 (A) glyph 3 and `vkrn` makes it glyph 4; each feature has a lookup of its own.
  const std::vector<HandLookup> lookups = {{1, 0, single_delta({1}, 2)}, {1, 0, single_delta({1}, 3)}};
  Font f(small_font({{tag4("GSUB"), layout_table("DFLT", -1, {{"kern", {0}}, {"vkrn", {1}}}, lookups)}}));
  auto first = [&](GFNT_Direction direction, std::vector<GFNT_ShapeFeature> features) {
    GFNT_ShapeOptions options{};
    options.direction = direction;
    options.features = features.data();
    options.feature_count = features.size();
    const uint32_t text[] = {'A', 'B'};
    GFNT_ShapedRun run{};
    EXPECT_EQ(gfnt_face_shape(f.face, text, 2, &options, nullptr, &run, nullptr), GFNT_OK);
    const uint32_t glyph = run.count ? run.glyphs[0].glyph : 0;
    gfnt_shaped_run_free(&run);
    return glyph;
  };
  const GFNT_ShapeFeature on{GFNT_FEATURE_KERNING, 1, 0, GFNT_SHAPE_END}, off{GFNT_FEATURE_KERNING, 0, 0, GFNT_SHAPE_END};
  const GFNT_ShapeFeature part{GFNT_FEATURE_KERNING, 1, 0, 1}, later{GFNT_FEATURE_KERNING, 1, 1, GFNT_SHAPE_END};
  const GFNT_ShapeFeature vkrn_off{tag4("vkrn"), 0, 0, GFNT_SHAPE_END};
  EXPECT_EQ(first(GFNT_DIRECTION_LTR, {}), 3u);
  EXPECT_EQ(first(GFNT_DIRECTION_LTR, {on}), 3u);
  EXPECT_EQ(first(GFNT_DIRECTION_LTR, {off}), 1u);
  EXPECT_EQ(first(GFNT_DIRECTION_TTB, {}), 1u);
  EXPECT_EQ(first(GFNT_DIRECTION_TTB, {on}), 4u);
  EXPECT_EQ(first(GFNT_DIRECTION_TTB, {off}), 1u);
  EXPECT_EQ(first(GFNT_DIRECTION_TTB, {part}), 4u);
  EXPECT_EQ(first(GFNT_DIRECTION_TTB, {later}), 1u);
  // A tag of the font is one feature with it, and the later of the two holds.
  EXPECT_EQ(first(GFNT_DIRECTION_TTB, {on, vkrn_off}), 1u);
  EXPECT_EQ(first(GFNT_DIRECTION_TTB, {vkrn_off, on}), 4u);
}

TEST(ShapeKerning, NormalTakesTheProportionalWidthsAndAutoLeavesFixedOnesAlone) {
  // The glyph A becomes says which features ran: glyph 1, and 1 more for `palt`, 2 for `apkn`, 4 for `kern`; 8 more for the vertical ones.
  const std::vector<HandLookup> lookups = {{1, 0, single_delta({1}, 1)}, {1, 0, single_delta({1, 2}, 2)}, {1, 0, single_delta({1, 2, 3, 4}, 4)},
      {1, 0, single_delta({1}, 9)}, {1, 0, single_delta({1}, 10)}, {1, 0, single_delta({10}, 2)}, {1, 0, single_delta({1}, 12)},
      {1, 0, single_delta({10, 11, 12}, 4)}};
  const Font whole(small_font({{tag4("GSUB"), layout_table("DFLT", -1, {{"apkn", {1}}, {"kern", {2}}, {"palt", {0}}, {"vapk", {5}},
      {"vkrn", {7}}, {"vpal", {3}}}, lookups)}}, 20));
  const Font older(small_font({{tag4("GSUB"), layout_table("DFLT", -1, {{"kern", {2}}, {"palt", {0}}}, lookups)}}, 20));
  const Font fixed(small_font({{tag4("GSUB"), layout_table("DFLT", -1, {{"apkn", {1}}, {"kern", {2}}, {"vapk", {4}}, {"vkrn", {6}}}, lookups)}}, 20));
  auto ran = [](const Font & f, const char * script, std::vector<GFNT_ShapeFeature> features, GFNT_Direction direction = GFNT_DIRECTION_LTR,
                 size_t at = 0) {
    GFNT_ShapeOptions options{};
    options.script = tag4(script);
    options.direction = direction;
    options.features = features.data();
    options.feature_count = features.size();
    const uint32_t text[] = {'A', 'A'};
    GFNT_ShapedRun run{};
    EXPECT_EQ(gfnt_face_shape(f.face, text, 2, &options, nullptr, &run, nullptr), GFNT_OK);
    const int glyph = run.count == 2 ? static_cast<int>(run.glyphs[at].glyph) - 1 : -1;
    gfnt_shaped_run_free(&run);
    return glyph;
  };
  auto kerning = [](uint32_t value, size_t end = GFNT_SHAPE_END) { return GFNT_ShapeFeature{GFNT_FEATURE_KERNING, value, 0, end}; };
  const GFNT_ShapeFeature palt_off{tag4("palt"), 0, 0, GFNT_SHAPE_END}, palt{tag4("palt"), 1, 0, GFNT_SHAPE_END};
  const auto down = GFNT_DIRECTION_TTB;
  EXPECT_EQ(ran(whole, "kana", {}), 4);
  EXPECT_EQ(ran(whole, "kana", {kerning(1)}), 7);
  EXPECT_EQ(ran(older, "kana", {kerning(1)}), 5);
  EXPECT_EQ(ran(fixed, "kana", {kerning(1)}), 4);
  EXPECT_EQ(ran(whole, "latn", {kerning(1)}), 7);
  EXPECT_EQ(ran(older, "kana", {kerning(1), palt_off}), 4);
  EXPECT_EQ(ran(older, "kana", {palt_off, kerning(1)}), 5);
  EXPECT_EQ(ran(older, "kana", {kerning(0), palt}), 1);
  EXPECT_EQ(ran(older, "kana", {kerning(1, 1)}), 5);
  EXPECT_EQ(ran(older, "kana", {kerning(1, 1)}, GFNT_DIRECTION_LTR, 1), 4);
  EXPECT_EQ(ran(whole, "kana", {kerning(1)}, down), 15);
  EXPECT_EQ(ran(fixed, "kana", {kerning(1)}, down), 12);
  EXPECT_EQ(ran(whole, "kana", {}, down), 0);
  EXPECT_EQ(ran(whole, "kana", {kerning(GFNT_KERNING_AUTO)}, down), 0);
  for (const char * script : {"hani", "kana", "hang", "jamo", "bopo"}) {
    EXPECT_EQ(ran(whole, script, {kerning(GFNT_KERNING_AUTO)}), 0) << script;
  }
  EXPECT_EQ(ran(whole, "latn", {kerning(GFNT_KERNING_AUTO)}), 4);
  EXPECT_EQ(ran(whole, "yi  ", {kerning(GFNT_KERNING_AUTO)}), 4);
  EXPECT_EQ(ran(whole, "kana", {kerning(GFNT_KERNING_AUTO), {tag4("kern"), 1, 0, GFNT_SHAPE_END}}), 4);
}

TEST(ShapeVertical, AVerticalFormStandsInWhereTheFontHasNoVertFeature) {
  Glyphs g = shape_vertical(small_font(vertical_tables(8, false), 8,
                                {{0xFF08, 6}, {0xFE35, 7}}),
      {0xFF08}, GFNT_DIRECTION_TTB);
  EXPECT_EQ(g[0].glyph, 7u);
}

TEST(ShapeMirror, ABracketTurnsRoundInABackwardsRunIfTheFontHasItsMirror) {
  auto font = small_font({}, 8, {{'(', 6}, {')', 7}});
  Font f(font);
  Request request;
  request.rtl = true;
  Glyphs g;
  ASSERT_EQ(shape(f, cps("(A"), request, &g), GFNT_OK);
  EXPECT_EQ(g[0].glyph, 1u);
  EXPECT_EQ(g[1].glyph, 7u);
  ASSERT_EQ(shape(f, cps("(A"), Request{}, &g), GFNT_OK);
  EXPECT_EQ(g[0].glyph, 6u);
}

// --- Apple's morx ------------------------------------------------------------------
//
// Every expected value below is what HarfBuzz 10.2.0 gives for the same bytes,
// from a font built with the same tables: A is glyph 1, B glyph 2, and so on, and
// the glyphs the tables make are 30 and up.

namespace {

using Bytes = std::vector<uint8_t>;

Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const Bytes & p : parts) {
    out.insert(out.end(), p.begin(), p.end());
  }
  return out;
}

Bytes words(std::initializer_list<uint32_t> values) {
  Bytes out;
  for (uint32_t v : values) {
    gfnttest::put_u16(out, static_cast<uint16_t>(v));
  }
  return out;
}

Bytes longs(std::initializer_list<uint32_t> values) {
  Bytes out;
  for (uint32_t v : values) {
    gfnttest::put_u32(out, v);
  }
  return out;
}

/** An AAT lookup table, format 6: glyph and value pairs. */
Bytes lookup6(std::vector<std::pair<uint16_t, uint16_t>> pairs) {
  std::sort(pairs.begin(), pairs.end());
  Bytes out = words({6, 4, static_cast<uint32_t>(pairs.size()), 0, 0, 0});
  for (const auto & p : pairs) {
    gfnttest::put_u16(out, p.first);
    gfnttest::put_u16(out, p.second);
  }
  gfnttest::put_u16(out, 0xFFFF);
  gfnttest::put_u16(out, 0);
  return out;
}

Bytes pad4(Bytes b) {
  while (b.size() % 4) {
    b.push_back(0);
  }
  return b;
}

/**
 * A state table: the header, the class lookup (class of glyph g = classes[g-1]
 * for the first glyphs), the states and the entries. @p extra is the subtable's
 * own offsets (4 bytes each), which the caller patches afterwards.
 */
Bytes state_table(uint32_t classes, const std::vector<uint16_t> & class_of,
    const std::vector<std::vector<uint16_t>> & states,
    const std::vector<Bytes> & entries, size_t extra_longs) {
  Bytes lookup = words({8, 1, static_cast<uint32_t>(class_of.size())});
  for (uint16_t c : class_of) {
    gfnttest::put_u16(lookup, c);
  }
  lookup = pad4(lookup);
  Bytes array;
  for (const auto & row : states) {
    for (uint16_t e : row) {
      gfnttest::put_u16(array, e);
    }
  }
  array = pad4(array);
  Bytes table;
  for (const Bytes & e : entries) {
    table.insert(table.end(), e.begin(), e.end());
  }
  size_t header = 16 + 4 * extra_longs;
  size_t at_classes = header;
  size_t at_states = at_classes + lookup.size();
  size_t at_entries = at_states + array.size();
  Bytes out = longs({classes, static_cast<uint32_t>(at_classes),
      static_cast<uint32_t>(at_states), static_cast<uint32_t>(at_entries)});
  for (size_t i = 0; i < extra_longs; ++i) {
    gfnttest::put_u32(out, 0);
  }
  return cat({out, lookup, array, table});
}

void patch32(Bytes & b, size_t at, uint32_t v) {
  b[at] = static_cast<uint8_t>(v >> 24);
  b[at + 1] = static_cast<uint8_t>(v >> 16);
  b[at + 2] = static_cast<uint8_t>(v >> 8);
  b[at + 3] = static_cast<uint8_t>(v);
}

Bytes morx_subtable(uint8_t type, uint8_t coverage, uint32_t flags, Bytes body) {
  Bytes out;
  uint32_t length = static_cast<uint32_t>(12 + body.size());
  length += (4 - length % 4) % 4;
  gfnttest::put_u32(out, length);
  gfnttest::put_u32(out, (static_cast<uint32_t>(coverage) << 24) | type);
  gfnttest::put_u32(out, flags);
  out.insert(out.end(), body.begin(), body.end());
  out.resize(length);
  return out;
}

struct MorxFeature {
  uint16_t type, setting;
  uint32_t enable, disable;
};

Bytes morx_table(uint32_t defaults, const std::vector<MorxFeature> & features,
    const std::vector<Bytes> & subtables) {
  Bytes chain;
  for (const MorxFeature & f : features) {
    gfnttest::put_u16(chain, f.type);
    gfnttest::put_u16(chain, f.setting);
    gfnttest::put_u32(chain, f.enable);
    gfnttest::put_u32(chain, f.disable);
  }
  for (const Bytes & s : subtables) {
    chain.insert(chain.end(), s.begin(), s.end());
  }
  Bytes out = words({2, 0});
  gfnttest::put_u32(out, 1);
  gfnttest::put_u32(out, defaults);
  gfnttest::put_u32(out, static_cast<uint32_t>(16 + chain.size()));
  gfnttest::put_u32(out, static_cast<uint32_t>(features.size()));
  gfnttest::put_u32(out, static_cast<uint32_t>(subtables.size()));
  out.insert(out.end(), chain.begin(), chain.end());
  return out;
}

/** The `feat` table naming the feature types a test uses, sorted, non-exclusive. */
Bytes feat_table(const std::vector<std::pair<uint16_t, std::vector<uint16_t>>> & types,
    const std::vector<uint16_t> & exclusive = {}) {
  Bytes out;
  gfnttest::put_u32(out, 0x00010000);
  gfnttest::put_u16(out, static_cast<uint16_t>(types.size()));
  gfnttest::put_u16(out, 0);
  gfnttest::put_u32(out, 0);
  Bytes settings;
  size_t base = 12 + 12 * types.size();
  for (const auto & t : types) {
    gfnttest::put_u16(out, t.first);
    gfnttest::put_u16(out, static_cast<uint16_t>(t.second.size()));
    gfnttest::put_u32(out, static_cast<uint32_t>(base + settings.size()));
    gfnttest::put_u16(out, std::count(exclusive.begin(), exclusive.end(), t.first) ? 0x8000 : 0);
    gfnttest::put_u16(out, 0);
    for (uint16_t s : t.second) {
      gfnttest::put_u16(settings, s);
      gfnttest::put_u16(settings, 0);
    }
  }
  out.insert(out.end(), settings.begin(), settings.end());
  return out;
}

Bytes morx_font(const Bytes & morx, const Bytes & feat = {}) {
  std::vector<gfnttest::Table> tables = {{GFNT_TAG('m', 'o', 'r', 'x'), morx}};
  if (!feat.empty()) {
    tables.push_back({GFNT_TAG('f', 'e', 'a', 't'), feat});
  }
  return small_font(tables, 40);
}

struct Placed {
  uint32_t glyph, cluster;
  bool operator==(const Placed & o) const {
    return glyph == o.glyph && cluster == o.cluster;
  }
};

std::ostream & operator<<(std::ostream & out, const Placed & p) {
  return out << p.glyph << "/" << p.cluster;
}

std::vector<Placed> morx_run(const Bytes & font_bytes, const std::string & text,
    const std::string & features = "", bool rtl = false,
    const std::string & script = "latn") {
  Font font(font_bytes);
  EXPECT_EQ(font.result, GFNT_OK);
  Request request;
  request.script = script;
  request.features = features;
  request.rtl = rtl;
  Glyphs g;
  EXPECT_EQ(shape(font, cps(text), request, &g), GFNT_OK);
  std::vector<Placed> out;
  for (const Glyph & x : g) {
    out.push_back({x.glyph, x.cluster});
  }
  return out;
}

using P = std::vector<Placed>;

}  // namespace

TEST(ShapeMorx, ANoncontextualSubtableMapsGlyphToGlyph) {
  Bytes sub = morx_subtable(4, 0, 1, lookup6({{1, 30}, {5, 32}}));
  Bytes font = morx_font(morx_table(1, {}, {sub}));
  EXPECT_EQ(morx_run(font, "ABE"), (P{{30, 0}, {2, 1}, {32, 2}}));
}

TEST(ShapeMorx, ALigatureFormsAndItsComponentsAreRemovedWithTheirClusters) {
  // A then B: push A, push B and perform; actions pop B then A, A storing.
  Bytes body = state_table(8, {4, 5}, {{0, 0, 0, 0, 1, 0, 0, 0},
                                       {0, 0, 0, 0, 0, 2, 0, 0}},
      {words({0, 0, 0}), words({1, 0x8000, 0}), words({0, 0xA000, 0})}, 3);
  Bytes actions = longs({0, 0xC0000000u});
  Bytes components = words({0, 0, 1, 2});
  Bytes ligatures = words({0, 30, 0, 31, 0, 0});
  size_t at_actions = body.size();
  size_t at_components = at_actions + actions.size();
  size_t at_ligatures = at_components + components.size();
  patch32(body, 16, static_cast<uint32_t>(at_actions));
  patch32(body, 20, static_cast<uint32_t>(at_components));
  patch32(body, 24, static_cast<uint32_t>(at_ligatures));
  body = cat({body, actions, components, ligatures});
  Bytes font = morx_font(morx_table(1, {}, {morx_subtable(2, 0, 1, body)}));
  EXPECT_EQ(morx_run(font, "XABY"), (P{{24, 0}, {30, 1}, {25, 3}}));
  EXPECT_EQ(morx_run(font, "ABABC"), (P{{30, 0}, {30, 2}, {3, 4}}));
  // A subtable that wants to run against the text runs on the reversed run: for
  // a right-to-left run that is the way the text is read.
  Bytes backwards = morx_subtable(2, 0x40, 1, body);
  Bytes font2 = morx_font(morx_table(1, {}, {backwards}));
  EXPECT_EQ(morx_run(font2, "AB", "", true, "arab"), (P{{30, 0}}));
  EXPECT_EQ(morx_run(font2, "BA", "", true, "arab"), (P{{1, 1}, {2, 0}}));
}

TEST(ShapeMorx, ARearrangementMovesGlyphsAndMergesTheirClusters) {
  // From an A, mark first; at a D, mark last and rearrange: ABxCD -> DCxBA.
  Bytes body = state_table(8, {4, 5, 6, 7}, {{0, 0, 0, 0, 1, 0, 0, 0},
                                             {2, 2, 2, 2, 2, 2, 2, 3}},
      {words({0, 0}), words({1, 0x8000}), words({1, 0}),
          words({0, 0x2000 | 15})}, 0);
  Bytes font = morx_font(morx_table(1, {}, {morx_subtable(0, 0, 1, body)}));
  EXPECT_EQ(morx_run(font, "ABEFCD"),
      (P{{4, 0}, {3, 0}, {5, 0}, {6, 0}, {2, 0}, {1, 0}}));
  EXPECT_EQ(morx_run(font, "AEFD"), (P{{4, 0}, {6, 0}, {5, 0}, {1, 0}}));
}

TEST(ShapeMorx, ARearrangementReachesAtMostSixtyFourGlyphs) {
  // From a B, mark first; at a C, mark last and rearrange Ax -> xA over what lies
  // between. HarfBuzz 10.2.0 does it over 64 glyphs and not over 65.
  Bytes body = state_table(7, {4, 5, 6}, {{0, 0, 0, 0, 0, 1, 0},
                                         {0, 0, 0, 0, 2, 0, 3}},
      {words({0, 0}), words({1, 0x8000}), words({1, 0}),
          words({0, 0x2000 | 1})}, 0);
  Bytes font = morx_font(morx_table(1, {}, {morx_subtable(0, 0, 1, body)}));
  auto glyphs = [&](size_t between) {
    std::vector<uint32_t> out;
    for (const Placed & p : morx_run(font, "B" + std::string(between, 'A') + "C")) {
      out.push_back(p.glyph);
    }
    return out;
  };
  std::vector<uint32_t> moved = glyphs(62);
  ASSERT_EQ(moved.size(), 64u);
  EXPECT_EQ(moved.front(), 1u);
  EXPECT_EQ(moved[62], 3u);
  EXPECT_EQ(moved.back(), 2u);
  std::vector<uint32_t> still = glyphs(63);
  ASSERT_EQ(still.size(), 65u);
  EXPECT_EQ(still.front(), 2u);
  EXPECT_EQ(still.back(), 3u);
}

TEST(ShapeMorx, AMergeIsNotExtendedBackPastTheMachinesOwnPosition) {
  // The first subtable swaps B and C, which joins their clusters. The second runs
  // from the end of the text backwards over C B A, marks the C and swaps it with
  // the A at the end of the text: the merge covers C and A, and does not reach back
  // to the B that shares the C's cluster, so the B keeps its own.
  Bytes first = state_table(5, {4, 4, 4},
      {{0, 0, 0, 0, 1}, {0, 0, 0, 0, 2}, {0, 0, 0, 0, 3}, {0, 0, 0, 0, 0}},
      {words({0, 0}), words({1, 0}), words({2, 0x8000}), words({3, 0x2001})}, 0);
  Bytes second = state_table(5, {4, 4, 4},
      {{0, 0, 0, 0, 1}, {0, 0, 0, 0, 2}, {0, 0, 0, 0, 3}, {4, 0, 0, 0, 0},
          {0, 0, 0, 0, 0}},
      {words({0, 0}), words({1, 0}), words({2, 0x8000}), words({3, 0}),
          words({4, 0x2001})}, 0);
  Bytes font = morx_font(morx_table(1, {}, {morx_subtable(0, 0, 1, first),
      morx_subtable(0, 0x40, 1, second)}));
  EXPECT_EQ(morx_run(font, "ABC"), (P{{3, 0}, {1, 0}, {2, 1}}));
}

TEST(ShapeMorx, AnInsertionPutsGlyphsAfterTheCurrentGlyphInItsCluster) {
  // An A inserts two glyphs, 30 and 31, behind itself.
  Bytes body = state_table(6, {4, 5}, {{0, 0, 0, 0, 1, 0}},
      {words({0, 0, 0xFFFF, 0xFFFF}), words({0, 0x0040, 0, 0xFFFF})}, 1);
  patch32(body, 16, static_cast<uint32_t>(body.size()));
  body = cat({body, words({30, 31, 32, 33})});
  Bytes font = morx_font(morx_table(1, {}, {morx_subtable(5, 0, 1, body)}));
  EXPECT_EQ(morx_run(font, "XAY"),
      (P{{24, 0}, {1, 1}, {30, 1}, {31, 1}, {25, 2}}));
}

TEST(ShapeMorx, AnInsertionThatDoesNotAdvanceStandsWhereItWasNotPastWhatItInserted) {
  // An A in state 0 inserts glyph 30 (list index 0) and does not advance. State 1
  // inserts 31 behind a 30 (a glyph outside the class table is class 1) and 29
  // behind an A. Put in front of the A, the 30 is the glyph the machine runs on
  // again; put behind it, the A is. Values from HarfBuzz 10.2.0.
  auto font = [](uint16_t flags) {
    Bytes body = state_table(6, {4, 5},
        {{0, 0, 0, 0, 1, 0}, {0, 2, 0, 0, 3, 0}, {0, 0, 0, 0, 0, 0}},
        {words({2, 0, 0xFFFF, 0xFFFF}), words({1, flags, 0, 0xFFFF}),
            words({2, 0x0020, 1, 0xFFFF}), words({2, 0x0020, 2, 0xFFFF})}, 1);
    patch32(body, 16, static_cast<uint32_t>(body.size()));
    body = cat({body, words({30, 31, 29})});
    return morx_font(morx_table(1, {}, {morx_subtable(5, 0, 1, body)}));
  };
  EXPECT_EQ(morx_run(font(0x4820), "A"), (P{{30, 0}, {31, 0}, {1, 0}}));
  EXPECT_EQ(morx_run(font(0x4020), "A"), (P{{1, 0}, {29, 0}, {30, 0}}));
}

TEST(ShapeMorx, AMarkSetAfterAnInsertionThatDidNotAdvanceIsWhereTheMachineStands) {
  // A sets the mark on a 30 that the machine runs again after a non-advancing
  // insertion before the A; a later B inserts 31 after the mark, which is right
  // behind the 30 and not further on. Values from HarfBuzz 10.2.0.
  Bytes body = state_table(6, {4, 5},
      {{0, 0, 0, 0, 1, 0}, {0, 2, 0, 0, 0, 0}, {0, 0, 0, 0, 4, 3},
          {0, 0, 0, 0, 0, 0}},
      {words({3, 0, 0xFFFF, 0xFFFF}), words({1, 0x4820, 0, 0xFFFF}),
          words({2, 0x8000, 0xFFFF, 0xFFFF}), words({3, 0x0001, 0xFFFF, 1}),
          words({2, 0, 0xFFFF, 0xFFFF})}, 1);
  patch32(body, 16, static_cast<uint32_t>(body.size()));
  body = cat({body, words({30, 31})});
  Bytes font = morx_font(morx_table(1, {}, {morx_subtable(5, 0, 1, body)}));
  EXPECT_EQ(morx_run(font, "AB"), (P{{30, 0}, {31, 0}, {1, 0}, {2, 1}}));
}

TEST(ShapeMorx, AContextualSubtableSubstitutesTheMarkedAndTheCurrentGlyph) {
  // An A sets the mark; a B or C after it substitutes the A through lookup 0 and
  // itself through lookup 1.
  Bytes body = state_table(8, {4, 5, 6}, {{0, 0, 0, 0, 1, 0, 0, 0},
                                          {0, 0, 0, 0, 1, 2, 3, 0}},
      {words({0, 0, 0xFFFF, 0xFFFF}), words({1, 0x8000, 0xFFFF, 0xFFFF}),
          words({0, 0, 0, 1}), words({0, 0, 0xFFFF, 1})}, 1);
  Bytes lookup0 = lookup6({{1, 30}, {2, 34}});
  Bytes lookup1 = lookup6({{2, 31}, {3, 32}});
  patch32(body, 16, static_cast<uint32_t>(body.size()));
  body = cat({body, longs({8, static_cast<uint32_t>(8 + lookup0.size())}),
      lookup0, lookup1});
  Bytes font = morx_font(morx_table(1, {}, {morx_subtable(1, 0, 1, body)}));
  EXPECT_EQ(morx_run(font, "AB"), (P{{30, 0}, {31, 1}}));
  EXPECT_EQ(morx_run(font, "XAC"), (P{{24, 0}, {1, 1}, {32, 2}}));
}

TEST(ShapeMorx, ARunawayMachineStopsAtAThousandAndTwentyFourStepsAGlyphSharedByTheSubtables) {
  // Every glyph is substituted by the next of A, B, C and the entry does not
  // advance, so the machine never stops of itself. HarfBuzz lets it take
  // 1024 steps per glyph of the run, at least 16384, once for the whole chain; the
  // glyph the first A ends as shows how many it was allowed.
  Bytes body = state_table(5, {4, 4, 4}, {{0, 0, 0, 0, 0}, {0, 0, 0, 0, 0}},
      {words({0, 0x4000, 0xFFFF, 0})}, 1);
  Bytes cycle = lookup6({{1, 2}, {2, 3}, {3, 1}});
  patch32(body, 16, static_cast<uint32_t>(body.size()));
  body = cat({body, longs({4}), cycle});
  Bytes one = morx_font(morx_table(1, {}, {morx_subtable(1, 0, 1, body)}));
  Bytes two = morx_font(morx_table(1, {},
      {morx_subtable(1, 0, 1, body), morx_subtable(1, 0, 1, body)}));
  EXPECT_EQ(morx_run(one, "A")[0].glyph, 3u);
  EXPECT_EQ(morx_run(one, std::string(17, 'A'))[0].glyph, 1u);
  EXPECT_EQ(morx_run(one, std::string(30, 'A'))[0].glyph, 2u);
  // The second subtable has nothing left: it takes one step on each glyph.
  EXPECT_EQ(morx_run(two, "A")[0].glyph, 1u);
  EXPECT_EQ(morx_run(two, std::string(17, 'A'))[0].glyph, 2u);
}

TEST(ShapeMorx, AnInsertionThatFeedsItselfStopsAtTheLimitEvenInSpareCapacity) {
  // An A inserts thirty-one glyphs behind itself and does not advance, so it
  // runs on the A again until the step budget is gone. The run's room grows by
  // doubling from the text's twenty glyphs to twenty thousand, which is more than the
  // limit allows, and the step budget (a thousand a glyph) is more than it too;
  // the limit is still what stops it.
  Bytes body = state_table(6, {4, 5}, {{0, 0, 0, 0, 1, 0}},
      {words({0, 0, 0xFFFF, 0xFFFF}), words({0, 0x43E0, 0, 0xFFFF})}, 1);
  patch32(body, 16, static_cast<uint32_t>(body.size()));
  for (int i = 0; i < 31; ++i) {
    body = cat({body, words({30})});
  }
  Bytes font_bytes = morx_font(morx_table(1, {}, {morx_subtable(5, 0, 1, body)}));
  Font font(font_bytes);
  Glyphs g;
  Request request;
  GFNT_Result result;

  ASSERT_EQ(font.result, GFNT_OK);
  result = shape(font, cps("AAAAAAAAAAAAAAAAAAAA"), request, &g);
  EXPECT_TRUE(result == GFNT_OK || result == GFNT_ERR_LIMIT);
  if (result == GFNT_OK) {
    EXPECT_LE(g.size(), 16384u);
  }
}

TEST(ShapeMorx, AnInsertionThatDoesNotAdvanceRunsAgainOverWhatItAppendedAtTheEnd) {
  // A and B each put glyph 5 (list index 2) behind the marked glyph; at the end of
  // the text state 1 takes entry 0, which appends glyph 8 and does not advance.
  // HarfBuzz then runs the machine again from state 0 with the appended glyph as
  // the current one, which inserts one more 5.
  Bytes body = state_table(5, {4, 4}, {{2, 1, 2, 2, 2}, {0, 2, 0, 2, 2}},
      {words({0, 0x4420, 0, 0xFFFF}), words({0, 0x0400, 4, 4}),
          words({1, 0x0001, 2, 2})}, 1);
  patch32(body, 16, static_cast<uint32_t>(body.size()));
  body = cat({body, words({8, 11, 5, 9, 9, 11, 8, 12, 3, 4})});
  Bytes font = morx_font(morx_table(1, {}, {morx_subtable(5, 0, 1, body)}));
  std::vector<uint32_t> glyphs;
  for (const Placed & p : morx_run(font, "AB")) {
    glyphs.push_back(p.glyph);
  }
  EXPECT_EQ(glyphs, (std::vector<uint32_t>{1, 5, 5, 5, 2, 8}));
}

TEST(ShapeMorx, FeaturesSelectSubtablesFirstRequestWinsAndRangesAreHonoured) {
  // Subtable 1 (flag 1, on by default) maps A; subtable 2 (flag 2) maps B and is
  // turned on by the common-ligatures selector of the ligature feature.
  std::vector<MorxFeature> features = {{1, 2, 0x2, 0xFFFFFFFF},
      {1, 3, 0, 0xFFFFFFFD}};
  Bytes first = morx_subtable(4, 0, 1, lookup6({{1, 30}}));
  Bytes second = morx_subtable(4, 0, 2, lookup6({{2, 31}}));
  Bytes font = morx_font(morx_table(1, features, {first, second}),
      feat_table({{1, {2, 3}}}));
  EXPECT_EQ(morx_run(font, "AB"), (P{{30, 0}, {2, 1}}));
  EXPECT_EQ(morx_run(font, "AB", "liga"), (P{{30, 0}, {31, 1}}));
  EXPECT_EQ(morx_run(font, "AB", "-liga"), (P{{30, 0}, {2, 1}}));
  // Whichever of two requests for one setting came first is the one that holds.
  EXPECT_EQ(morx_run(font, "AB", "liga,-liga"), (P{{30, 0}, {31, 1}}));
  EXPECT_EQ(morx_run(font, "AB", "-liga,liga"), (P{{30, 0}, {2, 1}}));
  // A range reaches the glyphs whose clusters it holds.
  EXPECT_EQ(morx_run(font, "BB", "liga[1:2]"), (P{{2, 0}, {31, 1}}));
}

TEST(ShapeMorx, AnEndedRangeTakesOutTheFirstRequestOfItsSettingAndNotItself) {
  // hwid and fwid are settings 2 and 1 of the exclusive type 22, and only fwid has
  // an entry in the chain (flag 2, which maps A to 30). Asked for as hwid, fwid and
  // hwid[1:4], the first request of a type holds, so fwid is held off while hwid is
  // in force. When the range ends HarfBuzz takes out the first hwid it finds, which
  // is the global one, so what is left is fwid and the stale ranged hwid, and fwid
  // is first: it applies from cluster 4 on. Values from HarfBuzz 10.2.0.
  std::vector<MorxFeature> features = {{22, 1, 0x2, 0xFFFFFFFF}};
  Bytes font = morx_font(morx_table(1, features,
      {morx_subtable(4, 0, 2, lookup6({{1, 30}}))}),
      feat_table({{22, {0, 1, 2}}}, {22}));
  EXPECT_EQ(morx_run(font, "AAAAAAAA", "hwid,fwid,hwid[1:4]"),
      (P{{1, 0}, {1, 1}, {1, 2}, {1, 3}, {30, 4}, {30, 5}, {30, 6}, {30, 7}}));
  // Without the range, the first request holds everywhere.
  EXPECT_EQ(morx_run(font, "AAAA", "hwid,fwid"), (P{{1, 0}, {1, 1}, {1, 2}, {1, 3}}));
}

TEST(ShapeMorx, FeaturesWithNoOpenTypeTwinMapToTheirSettingsAndSmcpToTwo) {
  // hist is setting 0 of type 40; smcp is setting 1 of type 37 and also setting
  // 3 of type 3. Flag 1 is on by default; the others each turn one on.
  std::vector<MorxFeature> features = {{40, 0, 0x2, 0xFFFFFFFF},
      {37, 1, 0x4, 0xFFFFFFFF}, {3, 3, 0x8, 0xFFFFFFFF}};
  Bytes font = morx_font(morx_table(1, features,
      {morx_subtable(4, 0, 1, lookup6({{1, 30}})),
       morx_subtable(4, 0, 2, lookup6({{2, 31}})),
       morx_subtable(4, 0, 4, lookup6({{3, 32}})),
       morx_subtable(4, 0, 8, lookup6({{4, 33}}))}),
      feat_table({{3, {3}}, {37, {1}}, {40, {0}}}));
  EXPECT_EQ(morx_run(font, "BCD", "hist"), (P{{31, 0}, {3, 1}, {4, 2}}));
  EXPECT_EQ(morx_run(font, "BCD", "smcp"), (P{{2, 0}, {32, 1}, {33, 2}}));
}

TEST(ShapeMorx, ItReplacesTheScriptsOwnShaperAndNoClassIsMadeUpForAMark) {
  // A mark of an Arabic run keeps its advance: no class is made up for it and no
  // script shaper reorders or joins; the font's tables do it all.
  Bytes sub = morx_subtable(4, 0, 1, lookup6({{1, 30}}));
  Bytes font = morx_font(morx_table(1, {}, {sub}));
  EXPECT_EQ(morx_run(font, "A", "", true, "arab"), (P{{30, 0}}));
}

TEST(ShapeMorx, AContextualSubstitutionIsNotMadeAtTheEndOfTheTextWithNoMark) {
  // After an A the machine reaches the end of the text with a substitution of
  // the last glyph in its entry: with no mark ever set, HarfBuzz makes none.
  Bytes font = morx_font(Bytes {
    0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x7C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x6C, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x14, 0x00, 0x00, 0x00, 0x1C,
    0x00, 0x00, 0x00, 0x30, 0x00, 0x00, 0x00, 0x48, 0x00, 0x08, 0x00, 0x01,
    0x00, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x04, 0x00, 0x06, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x1E, 0xFF, 0xFF, 0x00, 0x00});
  EXPECT_EQ(morx_run(font, "A"), (P{{1, 0}}));
  EXPECT_EQ(morx_run(font, "AAA"), (P{{1, 0}, {1, 1}, {1, 2}}));
}

TEST(ShapeMorx, ALigatureSumIsNotClearedBetweenStores) {
  // Two B's wait on the stack and an A runs a storing action, then the last one.
  // The second store adds its component to the first one's sum: 2 + 2 selects 24.
  Bytes font = morx_font(Bytes {
    0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x8C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x7C, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x1C, 0x00, 0x00, 0x00, 0x28,
    0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x52, 0x00, 0x00, 0x00, 0x5A,
    0x00, 0x00, 0x00, 0x66, 0x00, 0x08, 0x00, 0x01, 0x00, 0x02, 0x00, 0x04,
    0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
    0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x40, 0x00,
    0x00, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x14, 0x00, 0x15, 0x00, 0x16,
    0x00, 0x17, 0x00, 0x18});
  EXPECT_EQ(morx_run(font, "BBA"), (P{{24, 0}, {1, 2}}));
  EXPECT_EQ(morx_run(font, "BA"), (P{{22, 0}, {1, 1}}));
}

// --- Hinting device tables ----------------------------------------------------------

TEST(ShapeDevice, APixelDeltaIsScaledToFontUnitsAndTruncatedTowardZero) {
  // A's advance of 500 plus 10, and a device table for sizes 8 to 13 (8-bit
  // deltas 1 -1 2 -2 3 -3). Every expected advance is what HarfBuzz 10.2.0 gives
  // for the same bytes at that --font-ppem: delta * 1000 / ppem, cut toward zero.
  std::vector<uint8_t> font_bytes = small_font({{GFNT_TAG('G', 'P', 'O', 'S'),
      {0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x6B, 0x65, 0x72, 0x6E,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0A,
       0x00, 0x44, 0x00, 0x0A, 0x00, 0x10, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x08, 0x00, 0x0D, 0x00, 0x03, 0x01, 0xFF, 0x02, 0xFE, 0x03, 0xFD}}});
  Font font(font_bytes);
  ASSERT_EQ(font.result, GFNT_OK);
  auto advance_at = [&](uint32_t ppem) {
    Request request;
    request.ppem = ppem;
    Glyphs g;
    EXPECT_EQ(shape(font, cps("A"), request, &g), GFNT_OK);
    return g.size() == 1 ? g[0].x_advance : -1;
  };
  EXPECT_EQ(advance_at(0), 510);
  EXPECT_EQ(advance_at(7), 510);
  EXPECT_EQ(advance_at(8), 635);
  EXPECT_EQ(advance_at(9), 399);
  EXPECT_EQ(advance_at(11), 329);
  EXPECT_EQ(advance_at(13), 280);
  EXPECT_EQ(advance_at(14), 510);
}

// --- Ligature carets ----------------------------------------------------------------

TEST(ShapeCarets, AGdefListsWhereTheCursorGoesInsideALigature) {
  // Glyph 5 has three carets: the coordinate 250; a contour point, which this
  // face has no outline to read and so leaves out; and 500 with a hinting device
  // table for sizes 8 and 9 (deltas 1 and -1).
  std::vector<uint8_t> font_bytes = small_font({{GFNT_TAG('G', 'D', 'E', 'F'),
      {0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x00,
       0x00, 0x06, 0x00, 0x01, 0x00, 0x0C, 0x00, 0x01, 0x00, 0x01, 0x00, 0x05,
       0x00, 0x03, 0x00, 0x08, 0x00, 0x0C, 0x00, 0x10, 0x00, 0x01, 0x00, 0xFA,
       0x00, 0x02, 0x00, 0x01, 0x00, 0x03, 0x01, 0xF4, 0x00, 0x06, 0x00, 0x08,
       0x00, 0x09, 0x00, 0x03, 0x01, 0xFF}}});
  Font font(font_bytes);
  ASSERT_EQ(font.result, GFNT_OK);
  int32_t carets[4] = {0, 0, 0, 0};

  EXPECT_EQ(gfnt_face_ligature_carets(font.face, 5, 0, nullptr, 0, nullptr, 0), 2u);
  EXPECT_EQ(gfnt_face_ligature_carets(font.face, 5, 0, nullptr, 0, carets, 4), 2u);
  EXPECT_EQ(carets[0], 250);
  EXPECT_EQ(carets[1], 500);
  EXPECT_EQ(gfnt_face_ligature_carets(font.face, 5, 0, nullptr, 8, carets, 4), 2u);
  EXPECT_EQ(carets[1], 625);
  EXPECT_EQ(gfnt_face_ligature_carets(font.face, 5, 0, nullptr, 9, carets, 4), 2u);
  EXPECT_EQ(carets[1], 389);
  EXPECT_EQ(gfnt_face_ligature_carets(font.face, 6, 0, nullptr, 0, carets, 4), 0u);
  // Counting does not stop at the capacity.
  EXPECT_EQ(gfnt_face_ligature_carets(font.face, 5, 0, nullptr, 0, carets, 1), 2u);
}

// --- BASE ---------------------------------------------------------------------------

TEST(ShapeBase, ABaselineIsReadByScriptAndTagAndScaledByItsDeviceTable) {
  // latn has ideo at -120 and romn at 0 with a hinting device table for sizes 8
  // and 9 (deltas 1 and -1). Nothing here is checked against HarfBuzz, whose
  // command line does not print baselines: the bytes follow the specification.
  std::vector<uint8_t> font_bytes = small_font({{GFNT_TAG('B', 'A', 'S', 'E'),
      {0x00, 0x01, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x04, 0x00, 0x0E,
       0x00, 0x02, 0x69, 0x64, 0x65, 0x6F, 0x72, 0x6F, 0x6D, 0x6E, 0x00, 0x01,
       0x6C, 0x61, 0x74, 0x6E, 0x00, 0x08, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x08, 0x00, 0x0C, 0x00, 0x01, 0xFF, 0x88,
       0x00, 0x03, 0x00, 0x00, 0x00, 0x06, 0x00, 0x08, 0x00, 0x09, 0x00, 0x03,
       0x01, 0xFF}}});
  Font font(font_bytes);
  ASSERT_EQ(font.result, GFNT_OK);
  int32_t value = 99;

  EXPECT_TRUE(gfnt_face_baseline(font.face, GFNT_TAG('i', 'd', 'e', 'o'), 0,
      GFNT_TAG('l', 'a', 't', 'n'), nullptr, 0, &value));
  EXPECT_EQ(value, -120);
  EXPECT_TRUE(gfnt_face_baseline(font.face, GFNT_TAG('r', 'o', 'm', 'n'), 0,
      GFNT_TAG('l', 'a', 't', 'n'), nullptr, 8, &value));
  EXPECT_EQ(value, 125);
  EXPECT_FALSE(gfnt_face_baseline(font.face, GFNT_TAG('h', 'a', 'n', 'g'), 0,
      GFNT_TAG('l', 'a', 't', 'n'), nullptr, 0, &value));
  EXPECT_FALSE(gfnt_face_baseline(font.face, GFNT_TAG('i', 'd', 'e', 'o'), 0,
      GFNT_TAG('g', 'r', 'e', 'k'), nullptr, 0, &value));
  EXPECT_FALSE(gfnt_face_baseline(font.face, GFNT_TAG('i', 'd', 'e', 'o'), 1,
      GFNT_TAG('l', 'a', 't', 'n'), nullptr, 0, &value));
}

// --- a mark and the glyphs of a multiple substitution ---------------------------------

namespace {

/** 'A' (glyph 1) becomes glyphs 2, 3, 4 under ccmp; 'E' (glyph 5) is a mark that a
 *  mark-to-base lookup attaches to the one glyph its base coverage holds. */
Glyphs shape_mark_after_multiple(const std::vector<uint8_t> & gpos) {
  static const std::vector<uint8_t> gsub = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x63, 0x63, 0x6D, 0x70,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x0E, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x03,
       0x00, 0x02, 0x00, 0x03, 0x00, 0x04};
  static const std::vector<uint8_t> gdef = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x05, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x03};
  Font font(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), gsub},
      {GFNT_TAG('G', 'P', 'O', 'S'), gpos}, {GFNT_TAG('G', 'D', 'E', 'F'), gdef}}));
  Glyphs g;
  Request request;
  EXPECT_EQ(shape(font, V{'A', 'E'}, request, &g), GFNT_OK);
  return g;
}

}  // namespace

TEST(ShapeMark, AMarkAttachesToTheNearestGlyphOfAMultipleSubstitutionTheCoverageHolds) {
  // Every expected offset is what HarfBuzz 10.2.0 gives for the same bytes: the
  // base anchor (100) less the advances of the glyphs between the base and the mark;
  // glyph 3 has no class in the GDEF, which does not make it skippable.
  static const std::vector<uint8_t> first = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x6D, 0x61, 0x72, 0x6B,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0C,
       0x00, 0x12, 0x00, 0x01, 0x00, 0x18, 0x00, 0x24, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x05, 0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x06, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x64, 0x00, 0x32};
  static const std::vector<uint8_t> middle = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x6D, 0x61, 0x72, 0x6B,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0C,
       0x00, 0x12, 0x00, 0x01, 0x00, 0x18, 0x00, 0x24, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x05, 0x00, 0x01, 0x00, 0x01, 0x00, 0x03, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x06, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x64, 0x00, 0x32};
  static const std::vector<uint8_t> last = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x6D, 0x61, 0x72, 0x6B,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0C,
       0x00, 0x12, 0x00, 0x01, 0x00, 0x18, 0x00, 0x24, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x05, 0x00, 0x01, 0x00, 0x01, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x06, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x64, 0x00, 0x32};
  Glyphs g = shape_mark_after_multiple(first);
  ASSERT_EQ(g.size(), 4u);
  EXPECT_EQ(g[3].x_offset, 100 - 1500);
  g = shape_mark_after_multiple(middle);
  ASSERT_EQ(g.size(), 4u);
  EXPECT_EQ(g[3].x_offset, 100 - 1000);
  g = shape_mark_after_multiple(last);
  ASSERT_EQ(g.size(), 4u);
  EXPECT_EQ(g[3].x_offset, 100 - 500);
}

// --- Indic, Khmer and Myanmar feature plans -----------------------------------------
//
// Each font here has one lookup under one feature in its script's tables, and every
// expected value is what HarfBuzz 10.2.0 gives for the same bytes.

namespace {

std::vector<uint32_t> run_in(const std::vector<uint8_t> & table_bytes,
    const std::vector<std::pair<uint32_t, uint16_t>> & cmap, const char * script,
    const std::vector<uint32_t> & text, const std::string & features = "") {
  Font font(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), table_bytes}}, 40, cmap));
  EXPECT_EQ(font.result, GFNT_OK);
  Request request;
  request.script = script;
  request.features = features;
  Glyphs g;
  EXPECT_EQ(shape(font, text, request, &g), GFNT_OK);
  return ids(g);
}

}  // namespace

static const std::vector<uint8_t> k_liga = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x64, 0x65, 0x76, 0x32, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x6C, 0x69, 0x67, 0x61,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x05, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01};

static const std::vector<uint8_t> k_ligakhmr = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x6B, 0x68, 0x6D, 0x72, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x6C, 0x69, 0x67, 0x61,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x05, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01};

static const std::vector<uint8_t> k_ccmpdev = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x64, 0x65, 0x76, 0x32, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x63, 0x63, 0x6D, 0x70,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x0E, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x04, 0x00, 0x05, 0x00, 0x02, 0x00, 0x02};

static const std::vector<uint8_t> k_ccmpkhmr = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x6B, 0x68, 0x6D, 0x72, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x63, 0x63, 0x6D, 0x70,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x0E, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x04, 0x00, 0x05, 0x00, 0x02, 0x00, 0x02};

static const std::vector<uint8_t> k_ccmpmym = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x6D, 0x79, 0x6D, 0x32, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x63, 0x63, 0x6D, 0x70,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x0E, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x04, 0x00, 0x05, 0x00, 0x02, 0x00, 0x02};

static const std::vector<uint8_t> k_ccmplatn = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x6C, 0x61, 0x74, 0x6E, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x63, 0x63, 0x6D, 0x70,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x0E, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x04, 0x00, 0x05, 0x00, 0x02, 0x00, 0x02};

static const std::vector<uint8_t> k_half = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x64, 0x65, 0x76, 0x32, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x68, 0x61, 0x6C, 0x66,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x18, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0E};

static const std::vector<uint8_t> k_abvf = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x64, 0x65, 0x76, 0x32, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x61, 0x62, 0x76, 0x66,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x18, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0E};

TEST(ShapeIndic, LigaIsOffForTheIndicAndKhmerShapersAndACallerCannotTurnItOn) {
  const std::vector<std::pair<uint32_t, uint16_t>> dev = {{0x915, 1}, {0x916, 2}};
  const std::vector<std::pair<uint32_t, uint16_t>> khmer = {{0x1780, 1}, {0x1781, 2}};

  EXPECT_EQ(run_in(k_liga, dev, "dev2", {0x915, 0x916}), (V{1, 2}));
  EXPECT_EQ(run_in(k_liga, dev, "dev2", {0x915, 0x916}, "+liga"), (V{1, 2}));
  EXPECT_EQ(run_in(k_ligakhmr, khmer, "khmr", {0x1780, 0x1781}), (V{1, 2}));
  EXPECT_EQ(run_in(k_ligakhmr, khmer, "khmr", {0x1780, 0x1781}, "+liga"), (V{1, 2}));
}

TEST(ShapeIndic, LoclAndCcmpDoNotLigateAcrossASyllable) {
  // Two consonants are two syllables in each of these scripts; the same lookup
  // ligates them in the default shaper.
  EXPECT_EQ(run_in(k_ccmpdev, {{0x915, 1}, {0x916, 2}}, "dev2", {0x915, 0x916}), (V{1, 2}));
  EXPECT_EQ(run_in(k_ccmpkhmr, {{0x1780, 1}, {0x1781, 2}}, "khmr", {0x1780, 0x1781}), (V{1, 2}));
  EXPECT_EQ(run_in(k_ccmpmym, {{0x1000, 1}, {0x1001, 2}}, "mym2", {0x1000, 0x1001}), (V{1, 2}));
  EXPECT_EQ(run_in(k_ccmplatn, {{'A', 1}, {'B', 2}}, "latn", {'A', 'B'}), (V{5}));
}

TEST(ShapeIndic, ALeftHandMatraGetsThePreBaseFeaturesNotThePostBaseOnes) {
  // KA then the I matra: the matra is after the base in the text and goes in front
  // of it, and takes `half` and not `abvf`.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {{0x915, 11}, {0x93F, 14}};

  EXPECT_EQ(run_in(k_half, cmap, "dev2", {0x915, 0x93F}), (V{24, 11}));
  EXPECT_EQ(run_in(k_abvf, cmap, "dev2", {0x915, 0x93F}), (V{14, 11}));
}

static const std::vector<uint8_t> k_blwf = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x64, 0x65, 0x76, 0x32, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x62, 0x6C, 0x77, 0x66,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x0E,
       0x00, 0x04, 0x00, 0x15, 0x00, 0x14, 0x00, 0x16, 0x00, 0x19, 0x00, 0x01,
       0x00, 0x04, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0E};

TEST(ShapeIndic, BlwfReachesEveryGlyphBeforeTheBaseAndALeftHandMatraToo) {
  // KA 11, RA 9, the halant 10 and the I matra 14, which the lookup sends to 22, 21,
  // 20 and 25. Every expected value is what HarfBuzz 10.2.0 gives for the same bytes.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x915, 11}, {0x930, 9}, {0x94D, 10}, {0x93F, 14}};

  EXPECT_EQ(run_in(k_blwf, cmap, "dev2", {0x930, 0x94D, 0x915}), (V{21, 20, 11}));
  EXPECT_EQ(run_in(k_blwf, cmap, "dev2", {0x915, 0x94D, 0x915}), (V{22, 20, 11}));
  EXPECT_EQ(run_in(k_blwf, cmap, "dev2", {0x915, 0x94D, 0x930, 0x94D, 0x915}),
      (V{22, 20, 21, 20, 11}));
  // The matra, with a consonant or without, and the halant before one.
  EXPECT_EQ(run_in(k_blwf, cmap, "dev2", {0x915, 0x93F}), (V{25, 11}));
  EXPECT_EQ(run_in(k_blwf, cmap, "dev2", {0x93F}), (V{25}));
  EXPECT_EQ(run_in(k_blwf, cmap, "dev2", {0x915, 0x94D, 0x93F}), (V{11, 20, 25}));
}

TEST(ShapeIndic, AnOldSpecFontGetsBlwfOnlyOnARaAndTheHalantsBesideOneBeforeTheBase) {
  // The same lookup under the script tag 'deva' alone, which makes the font old-spec.
  std::vector<uint8_t> old_font = k_blwf;
  const uint8_t dev2[] = {0x64, 0x65, 0x76, 0x32};
  auto at = std::search(old_font.begin(), old_font.end(), dev2, dev2 + 4);
  ASSERT_NE(at, old_font.end());
  *(at + 3) = 0x61;
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x915, 11}, {0x930, 9}, {0x94D, 10}, {0x93F, 14}};

  EXPECT_EQ(run_in(old_font, cmap, "deva", {0x930, 0x94D, 0x915}), (V{21, 20, 11}));
  EXPECT_EQ(run_in(old_font, cmap, "deva", {0x915, 0x94D, 0x915}), (V{11, 10, 11}));
  EXPECT_EQ(run_in(old_font, cmap, "deva", {0x915, 0x94D, 0x930, 0x94D, 0x915}),
      (V{11, 10, 21, 20, 11}));
  // A left-hand matra does not get it, with a consonant or without.
  EXPECT_EQ(run_in(old_font, cmap, "deva", {0x915, 0x93F}), (V{14, 11}));
  EXPECT_EQ(run_in(old_font, cmap, "deva", {0x93F}), (V{14}));
  EXPECT_EQ(run_in(old_font, cmap, "deva", {0x915, 0x94D, 0x93F}), (V{11, 20, 14}));
}

static const std::vector<uint8_t> k_wouldchain3 = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x64, 0x65, 0x76, 0x61, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x70, 0x72, 0x65, 0x66,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x06, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x03, 0x00, 0x00,
       0x00, 0x02, 0x00, 0x0E, 0x00, 0x1A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x04, 0x00, 0x01, 0x00, 0x04, 0x00, 0x08, 0x00, 0x0A, 0x00, 0x01,
       0x00, 0x04, 0x00, 0x05, 0x00, 0x0B, 0x00, 0x0D, 0x00, 0x0E};

static const std::vector<uint8_t> k_wouldctx2 = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x64, 0x65, 0x76, 0x61, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x70, 0x72, 0x65, 0x66,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x05, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x0E,
       0x00, 0x1A, 0x00, 0x03, 0x00, 0x3A, 0x00, 0x4C, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x04, 0x00, 0x04, 0x00, 0x05, 0x00, 0x07, 0x00, 0x08, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x0D, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x02, 0x00, 0x06, 0x00, 0x0C,
       0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x04, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02};

TEST(ShapeIndic, AWouldSubstituteTestOfAContextLookupNeedsTheFirstGlyphInItsCoverage) {
  // Old-spec Devanagari asks the font whether `pref` would act on a halant and a
  // consonant; with the answer wrong, a halant that should stay moves behind the Ra.
  // Both fonts have one lookup under `pref` that does nothing to these strings: a
  // chained format 3 whose input coverages do not hold the halant, and a plain
  // format 2 likewise. Every expected value is what HarfBuzz 10.2.0 gives.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x915, 11}, {0x930, 9}, {0x94D, 10}};

  EXPECT_EQ(run_in(k_wouldchain3, cmap, "deva", {0x915, 0x94D, 0x930, 0x915}),
      (V{11, 10, 9, 11}));
  EXPECT_EQ(run_in(k_wouldctx2, cmap, "deva", {0x915, 0x94D, 0x930, 0x915}),
      (V{11, 10, 9, 11}));
}

static const std::vector<uint8_t> k_blwfdigest = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0xEC, 0x01, 0xB8, 0x00, 0x04,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x1A, 0x64, 0x65, 0x76, 0x32, 0x00, 0x4C,
       0x64, 0x65, 0x76, 0x61, 0x00, 0x7E, 0x6C, 0x61, 0x74, 0x6E, 0x00, 0xB0,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x14, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05, 0x00, 0x06,
       0x00, 0x07, 0x00, 0x08, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0C,
       0x00, 0x0D, 0x00, 0x0E, 0x00, 0x0F, 0x00, 0x10, 0x00, 0x11, 0x00, 0x12,
       0x00, 0x13, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x14,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05,
       0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0B,
       0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E, 0x00, 0x0F, 0x00, 0x10, 0x00, 0x11,
       0x00, 0x12, 0x00, 0x13, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF,
       0x00, 0x14, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04,
       0x00, 0x05, 0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00, 0x09, 0x00, 0x0A,
       0x00, 0x0B, 0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E, 0x00, 0x0F, 0x00, 0x10,
       0x00, 0x11, 0x00, 0x12, 0x00, 0x13, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x14, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03,
       0x00, 0x04, 0x00, 0x05, 0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00, 0x09,
       0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E, 0x00, 0x0F,
       0x00, 0x10, 0x00, 0x11, 0x00, 0x12, 0x00, 0x13, 0x00, 0x14, 0x61, 0x62,
       0x76, 0x73, 0x00, 0x7A, 0x61, 0x6B, 0x68, 0x6E, 0x00, 0x7E, 0x62, 0x6C,
       0x77, 0x66, 0x00, 0x82, 0x62, 0x6C, 0x77, 0x73, 0x00, 0x88, 0x63, 0x61,
       0x6C, 0x74, 0x00, 0x8C, 0x63, 0x63, 0x6D, 0x70, 0x00, 0x90, 0x63, 0x6A,
       0x63, 0x74, 0x00, 0x94, 0x63, 0x6C, 0x69, 0x67, 0x00, 0x98, 0x68, 0x61,
       0x6C, 0x66, 0x00, 0x9C, 0x68, 0x61, 0x6C, 0x6E, 0x00, 0xA0, 0x6C, 0x69,
       0x67, 0x61, 0x00, 0xA4, 0x6C, 0x6F, 0x63, 0x6C, 0x00, 0xA8, 0x6E, 0x75,
       0x6B, 0x74, 0x00, 0xAC, 0x70, 0x72, 0x65, 0x66, 0x00, 0xB0, 0x70, 0x72,
       0x65, 0x73, 0x00, 0xB4, 0x70, 0x73, 0x74, 0x66, 0x00, 0xB8, 0x70, 0x73,
       0x74, 0x73, 0x00, 0xBC, 0x72, 0x6C, 0x69, 0x67, 0x00, 0xC0, 0x72, 0x70,
       0x68, 0x66, 0x00, 0xC4, 0x76, 0x61, 0x74, 0x75, 0x00, 0xC8, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x03,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x00, 0x0E,
       0x00, 0x2A, 0x00, 0x44, 0x00, 0x60, 0x00, 0xAA, 0x00, 0xD0, 0x00, 0x03,
       0x00, 0x04, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01,
       0x00, 0x0E, 0x00, 0x01, 0x00, 0x01, 0x00, 0x09, 0x00, 0x02, 0x00, 0x02,
       0x00, 0x08, 0x00, 0x02, 0x00, 0x08, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01,
       0x00, 0x08, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0D,
       0x00, 0x01, 0x00, 0x0E, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x04, 0x00, 0x02, 0x00, 0x03, 0x00, 0x09, 0x00, 0x05, 0x00, 0x00,
       0x00, 0x02, 0x00, 0x0A, 0x00, 0x2E, 0x00, 0x03, 0x00, 0x02, 0x00, 0x02,
       0x00, 0x12, 0x00, 0x1A, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x0C, 0x00, 0x0D, 0x00, 0x01, 0x00, 0x03,
       0x00, 0x03, 0x00, 0x0A, 0x00, 0x0B, 0x00, 0x03, 0x00, 0x02, 0x00, 0x01,
       0x00, 0x0E, 0x00, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x0A, 0x00, 0x01, 0x00, 0x02, 0x00, 0x04, 0x00, 0x08, 0x00, 0x08,
       0x00, 0x08, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x14, 0x00, 0x01, 0x00, 0x0B, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x01, 0x00, 0x03, 0x00, 0x01, 0x00, 0x05, 0x00, 0x0B,
       0x00, 0x06, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x12,
       0x00, 0x1C, 0x00, 0x3E, 0x00, 0x60, 0x00, 0x03, 0x00, 0x00, 0x00, 0x80,
       0x00, 0xA0, 0x00, 0x01, 0x00, 0x03, 0x00, 0x08, 0x00, 0x09, 0x00, 0x0C,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x02, 0x00, 0x02, 0x00, 0x02, 0x00, 0x02, 0x00, 0x02, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x0E, 0x00, 0x02, 0x00, 0x02, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x02, 0x00, 0x01, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x0D, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x02,
       0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x02, 0x00, 0x06, 0x00, 0x0E, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x03,
       0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x06, 0x00, 0x1A, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00};

TEST(ShapeIndic, AWouldSubstituteTestChecksTheFirstGlyphAgainstTheWholeLookupNotEachSubtable) {
  // `blwf` holds one lookup of two context subtables. The glyph pair halant, KA
  // passes the lookup's coverage through the second subtable's halant, and the first
  // subtable then matches it on its second glyph alone, so KA counts as taking a
  // below-base form and the matra goes in front of the Ra. With only the first
  // subtable the lookup would not cover the halant and nothing changes. The
  // expected values are what HarfBuzz 10.2.0 gives for these bytes.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x915, 11}, {0x930, 9}, {0x93F, 14}, {0x94D, 10}};

  EXPECT_EQ(run_in(k_blwfdigest, cmap, "dev2", {0x94D, 0x930, 0x94D, 0x915, 0x93F}),
      (V{10, 14, 9, 10, 11}));
}

static const std::vector<uint8_t> k_sharedcalt_psts = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0xEC, 0x01, 0xBA, 0x00, 0x04,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x1A, 0x64, 0x65, 0x76, 0x32, 0x00, 0x4C,
       0x64, 0x65, 0x76, 0x61, 0x00, 0x7E, 0x6C, 0x61, 0x74, 0x6E, 0x00, 0xB0,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x14, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05, 0x00, 0x06,
       0x00, 0x07, 0x00, 0x08, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0C,
       0x00, 0x0D, 0x00, 0x0E, 0x00, 0x0F, 0x00, 0x10, 0x00, 0x11, 0x00, 0x12,
       0x00, 0x13, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x14,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05,
       0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0B,
       0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E, 0x00, 0x0F, 0x00, 0x10, 0x00, 0x11,
       0x00, 0x12, 0x00, 0x13, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF,
       0x00, 0x14, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04,
       0x00, 0x05, 0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00, 0x09, 0x00, 0x0A,
       0x00, 0x0B, 0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E, 0x00, 0x0F, 0x00, 0x10,
       0x00, 0x11, 0x00, 0x12, 0x00, 0x13, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x14, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03,
       0x00, 0x04, 0x00, 0x05, 0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00, 0x09,
       0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E, 0x00, 0x0F,
       0x00, 0x10, 0x00, 0x11, 0x00, 0x12, 0x00, 0x13, 0x00, 0x14, 0x61, 0x62,
       0x76, 0x73, 0x00, 0x7A, 0x61, 0x6B, 0x68, 0x6E, 0x00, 0x7E, 0x62, 0x6C,
       0x77, 0x66, 0x00, 0x82, 0x62, 0x6C, 0x77, 0x73, 0x00, 0x86, 0x63, 0x61,
       0x6C, 0x74, 0x00, 0x8A, 0x63, 0x63, 0x6D, 0x70, 0x00, 0x90, 0x63, 0x6A,
       0x63, 0x74, 0x00, 0x94, 0x63, 0x6C, 0x69, 0x67, 0x00, 0x98, 0x68, 0x61,
       0x6C, 0x66, 0x00, 0x9C, 0x68, 0x61, 0x6C, 0x6E, 0x00, 0xA0, 0x6C, 0x69,
       0x67, 0x61, 0x00, 0xA4, 0x6C, 0x6F, 0x63, 0x6C, 0x00, 0xA8, 0x6E, 0x75,
       0x6B, 0x74, 0x00, 0xAC, 0x70, 0x72, 0x65, 0x66, 0x00, 0xB0, 0x70, 0x72,
       0x65, 0x73, 0x00, 0xB4, 0x70, 0x73, 0x74, 0x66, 0x00, 0xB8, 0x70, 0x73,
       0x74, 0x73, 0x00, 0xBC, 0x72, 0x6C, 0x69, 0x67, 0x00, 0xC2, 0x72, 0x70,
       0x68, 0x66, 0x00, 0xC6, 0x76, 0x61, 0x74, 0x75, 0x00, 0xCA, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07,
       0x00, 0x10, 0x00, 0x42, 0x00, 0x6E, 0x00, 0x82, 0x00, 0xEE, 0x01, 0xDE,
       0x02, 0x18, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x0A, 0x00, 0x18,
       0x00, 0x02, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0D, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x0D, 0x00, 0x02, 0x00, 0x0E, 0x00, 0x04, 0x00, 0x09, 0x00, 0x0A,
       0x00, 0x08, 0x00, 0x03, 0x00, 0x01, 0x00, 0x04, 0x00, 0x05, 0x00, 0x08,
       0x00, 0x0A, 0x00, 0x0D, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x0A, 0x00, 0x02, 0x00, 0x12, 0x00, 0x1A, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x04, 0x00, 0x0C, 0x00, 0x01, 0x00, 0x04, 0x00, 0x05,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x04, 0x00, 0x05, 0x00, 0x02, 0x00, 0x09,
       0x00, 0x01, 0x00, 0x04, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x06,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0D, 0x00, 0x04, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0C, 0x00, 0x03, 0x00, 0x16,
       0x00, 0x34, 0x00, 0x48, 0x00, 0x01, 0x00, 0x03, 0x00, 0x02, 0x00, 0x08,
       0x00, 0x0D, 0x00, 0x03, 0x00, 0x08, 0x00, 0x10, 0x00, 0x1A, 0x00, 0x09,
       0x00, 0x03, 0x00, 0x09, 0x00, 0x06, 0x00, 0x08, 0x00, 0x04, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x07, 0x00, 0x07, 0x00, 0x01, 0x00, 0x02, 0x00, 0x06,
       0x00, 0x0A, 0x00, 0x04, 0x00, 0x01, 0x00, 0x04, 0x00, 0x04, 0x00, 0x03,
       0x00, 0x0E, 0x00, 0x0C, 0x00, 0x03, 0x00, 0x08, 0x00, 0x0C, 0x00, 0x14,
       0x00, 0x05, 0x00, 0x01, 0x00, 0x05, 0x00, 0x03, 0x00, 0x02, 0x00, 0x0C,
       0x00, 0x0A, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05, 0x00, 0x06, 0x00, 0x04,
       0x00, 0x02, 0x00, 0x0A, 0x00, 0xAE, 0x00, 0x02, 0x00, 0x12, 0x00, 0x1C,
       0x00, 0x3C, 0x00, 0x5E, 0x00, 0x03, 0x00, 0x00, 0x00, 0x7E, 0x00, 0x90,
       0x00, 0x01, 0x00, 0x03, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0E, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x0D, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0E,
       0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00, 0x02, 0x00, 0x0D, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x01, 0x00, 0x04, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x1A, 0x00, 0x24,
       0x00, 0x02, 0x00, 0x30, 0x00, 0x3A, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x03, 0x00, 0x02, 0x00, 0x03,
       0x00, 0x0C, 0x00, 0x01, 0x00, 0x04, 0x00, 0x06, 0x00, 0x07, 0x00, 0x09,
       0x00, 0x0A, 0x00, 0x01, 0x00, 0x03, 0x00, 0x05, 0x00, 0x0C, 0x00, 0x0E,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00, 0x0A, 0x00, 0x06, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0E,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x09, 0x00, 0x02, 0x00, 0x06, 0x00, 0x12,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x0A, 0x00, 0x0D, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0B, 0x00, 0x02, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x04, 0x00, 0x01,
       0x00, 0x08, 0x00, 0x03, 0x00, 0x03, 0x00, 0x01, 0x00, 0x10, 0x00, 0x1C,
       0x00, 0x26, 0x00, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00, 0x04, 0x00, 0x04,
       0x00, 0x06, 0x00, 0x0B, 0x00, 0x0C, 0x00, 0x01, 0x00, 0x03, 0x00, 0x06,
       0x00, 0x08, 0x00, 0x0B, 0x00, 0x01, 0x00, 0x04, 0x00, 0x06, 0x00, 0x0B,
       0x00, 0x0C, 0x00, 0x0E};

static const std::vector<uint8_t> k_sharedcalt_blws = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0xEC, 0x01, 0xBA, 0x00, 0x04,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x1A, 0x64, 0x65, 0x76, 0x32, 0x00, 0x4C,
       0x64, 0x65, 0x76, 0x61, 0x00, 0x7E, 0x6C, 0x61, 0x74, 0x6E, 0x00, 0xB0,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x14, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05, 0x00, 0x06,
       0x00, 0x07, 0x00, 0x08, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0C,
       0x00, 0x0D, 0x00, 0x0E, 0x00, 0x0F, 0x00, 0x10, 0x00, 0x11, 0x00, 0x12,
       0x00, 0x13, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x14,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05,
       0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0B,
       0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E, 0x00, 0x0F, 0x00, 0x10, 0x00, 0x11,
       0x00, 0x12, 0x00, 0x13, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF,
       0x00, 0x14, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04,
       0x00, 0x05, 0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00, 0x09, 0x00, 0x0A,
       0x00, 0x0B, 0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E, 0x00, 0x0F, 0x00, 0x10,
       0x00, 0x11, 0x00, 0x12, 0x00, 0x13, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x14, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03,
       0x00, 0x04, 0x00, 0x05, 0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00, 0x09,
       0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E, 0x00, 0x0F,
       0x00, 0x10, 0x00, 0x11, 0x00, 0x12, 0x00, 0x13, 0x00, 0x14, 0x61, 0x62,
       0x76, 0x73, 0x00, 0x7A, 0x61, 0x6B, 0x68, 0x6E, 0x00, 0x7E, 0x62, 0x6C,
       0x77, 0x66, 0x00, 0x82, 0x62, 0x6C, 0x77, 0x73, 0x00, 0x86, 0x63, 0x61,
       0x6C, 0x74, 0x00, 0x8C, 0x63, 0x63, 0x6D, 0x70, 0x00, 0x92, 0x63, 0x6A,
       0x63, 0x74, 0x00, 0x96, 0x63, 0x6C, 0x69, 0x67, 0x00, 0x9A, 0x68, 0x61,
       0x6C, 0x66, 0x00, 0x9E, 0x68, 0x61, 0x6C, 0x6E, 0x00, 0xA2, 0x6C, 0x69,
       0x67, 0x61, 0x00, 0xA6, 0x6C, 0x6F, 0x63, 0x6C, 0x00, 0xAA, 0x6E, 0x75,
       0x6B, 0x74, 0x00, 0xAE, 0x70, 0x72, 0x65, 0x66, 0x00, 0xB2, 0x70, 0x72,
       0x65, 0x73, 0x00, 0xB6, 0x70, 0x73, 0x74, 0x66, 0x00, 0xBA, 0x70, 0x73,
       0x74, 0x73, 0x00, 0xBE, 0x72, 0x6C, 0x69, 0x67, 0x00, 0xC2, 0x72, 0x70,
       0x68, 0x66, 0x00, 0xC6, 0x76, 0x61, 0x74, 0x75, 0x00, 0xCA, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07,
       0x00, 0x10, 0x00, 0x42, 0x00, 0x6E, 0x00, 0x82, 0x00, 0xEE, 0x01, 0xDE,
       0x02, 0x18, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x0A, 0x00, 0x18,
       0x00, 0x02, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0D, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x0D, 0x00, 0x02, 0x00, 0x0E, 0x00, 0x04, 0x00, 0x09, 0x00, 0x0A,
       0x00, 0x08, 0x00, 0x03, 0x00, 0x01, 0x00, 0x04, 0x00, 0x05, 0x00, 0x08,
       0x00, 0x0A, 0x00, 0x0D, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x0A, 0x00, 0x02, 0x00, 0x12, 0x00, 0x1A, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x04, 0x00, 0x0C, 0x00, 0x01, 0x00, 0x04, 0x00, 0x05,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x04, 0x00, 0x05, 0x00, 0x02, 0x00, 0x09,
       0x00, 0x01, 0x00, 0x04, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x06,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0D, 0x00, 0x04, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0C, 0x00, 0x03, 0x00, 0x16,
       0x00, 0x34, 0x00, 0x48, 0x00, 0x01, 0x00, 0x03, 0x00, 0x02, 0x00, 0x08,
       0x00, 0x0D, 0x00, 0x03, 0x00, 0x08, 0x00, 0x10, 0x00, 0x1A, 0x00, 0x09,
       0x00, 0x03, 0x00, 0x09, 0x00, 0x06, 0x00, 0x08, 0x00, 0x04, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x07, 0x00, 0x07, 0x00, 0x01, 0x00, 0x02, 0x00, 0x06,
       0x00, 0x0A, 0x00, 0x04, 0x00, 0x01, 0x00, 0x04, 0x00, 0x04, 0x00, 0x03,
       0x00, 0x0E, 0x00, 0x0C, 0x00, 0x03, 0x00, 0x08, 0x00, 0x0C, 0x00, 0x14,
       0x00, 0x05, 0x00, 0x01, 0x00, 0x05, 0x00, 0x03, 0x00, 0x02, 0x00, 0x0C,
       0x00, 0x0A, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05, 0x00, 0x06, 0x00, 0x04,
       0x00, 0x02, 0x00, 0x0A, 0x00, 0xAE, 0x00, 0x02, 0x00, 0x12, 0x00, 0x1C,
       0x00, 0x3C, 0x00, 0x5E, 0x00, 0x03, 0x00, 0x00, 0x00, 0x7E, 0x00, 0x90,
       0x00, 0x01, 0x00, 0x03, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0E, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x0D, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0E,
       0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00, 0x02, 0x00, 0x0D, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x01, 0x00, 0x04, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x1A, 0x00, 0x24,
       0x00, 0x02, 0x00, 0x30, 0x00, 0x3A, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x03, 0x00, 0x02, 0x00, 0x03,
       0x00, 0x0C, 0x00, 0x01, 0x00, 0x04, 0x00, 0x06, 0x00, 0x07, 0x00, 0x09,
       0x00, 0x0A, 0x00, 0x01, 0x00, 0x03, 0x00, 0x05, 0x00, 0x0C, 0x00, 0x0E,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00, 0x0A, 0x00, 0x06, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0E,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x09, 0x00, 0x02, 0x00, 0x06, 0x00, 0x12,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x0A, 0x00, 0x0D, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0B, 0x00, 0x02, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x04, 0x00, 0x01,
       0x00, 0x08, 0x00, 0x03, 0x00, 0x03, 0x00, 0x01, 0x00, 0x10, 0x00, 0x1C,
       0x00, 0x26, 0x00, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00, 0x04, 0x00, 0x04,
       0x00, 0x06, 0x00, 0x0B, 0x00, 0x0C, 0x00, 0x01, 0x00, 0x03, 0x00, 0x06,
       0x00, 0x08, 0x00, 0x0B, 0x00, 0x01, 0x00, 0x04, 0x00, 0x06, 0x00, 0x0B,
       0x00, 0x0C, 0x00, 0x0E};

TEST(ShapeIndic, ASharedLookupTakesItsPerSyllableSettingFromTheFirstFeatureByTag) {
  // One ligature lookup under `calt` and under another feature of the last stage.
  // The features are taken in tag order and the merged lookup keeps the first one's
  // setting: `calt` runs it across the whole text, so KHA and RA join when `psts`
  // shares it; `blws` comes first and its setting wins, and the ligature does not
  // form. Every expected value is HarfBuzz 10.2.0's.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x916, 12}, {0x930, 9}, {0x93E, 13}};

  EXPECT_EQ(run_in(k_sharedcalt_psts, cmap, "dev2", {0x916, 0x930, 0x93E}),
      (V{5, 13}));
  EXPECT_EQ(run_in(k_sharedcalt_blws, cmap, "dev2", {0x916, 0x930, 0x93E}),
      (V{12, 9, 13}));
}

TEST(ShapeIndic, AnOldSpecSyllableMergesTheClustersAfterTheBaseWhereTheSortLeftIt) {
  // KA, halant, KHA, I matra under 'deva': the matra moves in front of KHA, and the
  // clusters merged are those of the base the sort left, not of where it began.
  // (HarfBuzz 10.2.0: KA 0, halant 0, I matra 2, KHA 2.)
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x915, 11}, {0x94D, 10}, {0x916, 12}, {0x93F, 14}};
  Font font(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_wouldctx2}}, 40, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.script = "deva";
  ASSERT_EQ(shape(font, V{0x915, 0x94D, 0x916, 0x93F}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 4u);
  EXPECT_EQ(ids(g), (V{11, 10, 14, 12}));
  EXPECT_EQ(g[0].cluster, 0u);
  EXPECT_EQ(g[1].cluster, 0u);
  EXPECT_EQ(g[2].cluster, 2u);
  EXPECT_EQ(g[3].cluster, 2u);
}

static const std::vector<uint8_t> k_vatulig = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x64, 0x65, 0x76, 0x61, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x76, 0x61, 0x74, 0x75,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x0E, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0A, 0x00, 0x01,
       0x00, 0x04, 0x00, 0x1B, 0x00, 0x02, 0x00, 0x0B};

TEST(ShapeIndic, AnOldSpecFontPlacesAConsonantBehindAHalantAVatuLigatureCouldFormWith) {
  // One ligature, halant + KA to glyph 27, under `vatu` in an old-spec font. It
  // makes the second KA a post-base consonant, so the halant moves behind it and
  // nothing ligates (HarfBuzz 10.2.0 gives KA, KA, halant); a new-spec font forms it.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {{0x915, 11}, {0x94D, 10}};

  EXPECT_EQ(run_in(k_vatulig, cmap, "deva", {0x915, 0x94D, 0x915}), (V{11, 11, 10}));
}

static const std::vector<uint8_t> k_rligpsts = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x20, 0x00, 0x3A, 0x00, 0x01,
       0x64, 0x65, 0x76, 0x32, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x70, 0x73,
       0x74, 0x73, 0x00, 0x0E, 0x72, 0x6C, 0x69, 0x67, 0x00, 0x14, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02,
       0x00, 0x06, 0x00, 0x1C, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08,
       0x00, 0x02, 0x00, 0x08, 0x00, 0x01, 0x00, 0x1C, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x0B, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02,
       0x00, 0x08, 0x00, 0x01, 0x00, 0x1D, 0x00, 0x01, 0x00, 0x01, 0x00, 0x1C};

TEST(ShapeIndic, TheCommonFeaturesAreInTheStageOfTheShapersLastFeatures) {
  // `rlig` (glyph 11 to 28, lookup 0) and `psts` (28 to 29, lookup 1): in one stage
  // they run in the order of the lookups, so a Ka comes out as 29. HarfBuzz 10.2.0
  // gives {29}; with the common features a stage behind, it was 28.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {{0x915, 11}};

  EXPECT_EQ(run_in(k_rligpsts, cmap, "dev2", {0x915}), (V{29}));
}

static const std::vector<uint8_t> k_presmym2 = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x6D, 0x79, 0x6D, 0x32, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x70, 0x72, 0x65, 0x73,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x1C, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0B};

static const std::vector<uint8_t> k_presmymr = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x1E, 0x00, 0x2C, 0x00, 0x01,
       0x6D, 0x79, 0x6D, 0x72, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x70, 0x72, 0x65, 0x73,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x1C, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0B};

TEST(ShapeMyanmar, OnlyAFontWithTheNewScriptTagIsShapedAsMyanmar) {
  // A lookup under `pres`, which the Myanmar shaper asks for and the default one
  // does not: a 'mym2' font applies it, a font with the old 'mymr' alone does not.
  // (HarfBuzz 10.2.0.)
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {{0x1000, 11}};
  Font fresh(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_presmym2}}, 40, cmap));
  Font old(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_presmymr}}, 40, cmap));
  Glyphs g;
  Request request;

  request.script = "mym2";
  ASSERT_EQ(shape(fresh, V{0x1000}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{28}));
  request.script = "mymr";
  ASSERT_EQ(shape(old, V{0x1000}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{11}));
}

static const std::vector<uint8_t> k_mymprefsyl = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x90, 0x01, 0x20, 0x00, 0x03,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x14, 0x6C, 0x61, 0x74, 0x6E, 0x00, 0x3A,
       0x6D, 0x79, 0x6D, 0x32, 0x00, 0x60, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x0E, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03,
       0x00, 0x04, 0x00, 0x05, 0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00, 0x09,
       0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0C, 0x00, 0x0D, 0x00, 0x04, 0x00, 0x00,
       0x00, 0x00, 0xFF, 0xFF, 0x00, 0x0E, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x03, 0x00, 0x04, 0x00, 0x05, 0x00, 0x06, 0x00, 0x07, 0x00, 0x08,
       0x00, 0x09, 0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0C, 0x00, 0x0D, 0x00, 0x04,
       0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x0E, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05, 0x00, 0x06, 0x00, 0x07,
       0x00, 0x08, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0C, 0x00, 0x0D,
       0x00, 0x0E, 0x61, 0x62, 0x76, 0x73, 0x00, 0x56, 0x62, 0x6C, 0x77, 0x66,
       0x00, 0x5A, 0x62, 0x6C, 0x77, 0x73, 0x00, 0x5E, 0x63, 0x61, 0x6C, 0x74,
       0x00, 0x62, 0x63, 0x63, 0x6D, 0x70, 0x00, 0x66, 0x63, 0x6C, 0x69, 0x67,
       0x00, 0x6A, 0x6C, 0x69, 0x67, 0x61, 0x00, 0x6E, 0x6C, 0x6F, 0x63, 0x6C,
       0x00, 0x72, 0x70, 0x72, 0x65, 0x66, 0x00, 0x76, 0x70, 0x72, 0x65, 0x73,
       0x00, 0x7C, 0x70, 0x73, 0x74, 0x66, 0x00, 0x80, 0x70, 0x73, 0x74, 0x73,
       0x00, 0x84, 0x72, 0x6C, 0x69, 0x67, 0x00, 0x88, 0x72, 0x70, 0x68, 0x66,
       0x00, 0x8C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x06, 0x00, 0x0E, 0x00, 0xC6, 0x01, 0x92, 0x01, 0xBC, 0x01, 0xD6,
       0x02, 0x46, 0x00, 0x04, 0x00, 0x00, 0x00, 0x02, 0x00, 0x0A, 0x00, 0x64,
       0x00, 0x01, 0x00, 0x0C, 0x00, 0x03, 0x00, 0x16, 0x00, 0x30, 0x00, 0x48,
       0x00, 0x01, 0x00, 0x03, 0x00, 0x07, 0x00, 0x09, 0x00, 0x0D, 0x00, 0x03,
       0x00, 0x08, 0x00, 0x0E, 0x00, 0x12, 0x00, 0x06, 0x00, 0x02, 0x00, 0x02,
       0x00, 0x06, 0x00, 0x01, 0x00, 0x01, 0x00, 0x03, 0x00, 0x0A, 0x00, 0x04,
       0x00, 0x03, 0x00, 0x08, 0x00, 0x0E, 0x00, 0x14, 0x00, 0x0A, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x0B, 0x00, 0x02, 0x00, 0x07, 0x00, 0x03, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x06, 0x00, 0x0C, 0x00, 0x02, 0x00, 0x02, 0x00, 0x03,
       0x00, 0x04, 0x00, 0x02, 0x00, 0x09, 0x00, 0x01, 0x00, 0x0C, 0x00, 0x03,
       0x00, 0x16, 0x00, 0x2E, 0x00, 0x3C, 0x00, 0x01, 0x00, 0x03, 0x00, 0x03,
       0x00, 0x07, 0x00, 0x0C, 0x00, 0x03, 0x00, 0x08, 0x00, 0x0C, 0x00, 0x12,
       0x00, 0x0D, 0x00, 0x01, 0x00, 0x0B, 0x00, 0x02, 0x00, 0x09, 0x00, 0x03,
       0x00, 0x02, 0x00, 0x04, 0x00, 0x01, 0x00, 0x04, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x0C, 0x00, 0x0B, 0x00, 0x06, 0x00, 0x03, 0x00, 0x08, 0x00, 0x0C,
       0x00, 0x14, 0x00, 0x0A, 0x00, 0x01, 0x00, 0x0A, 0x00, 0x03, 0x00, 0x01,
       0x00, 0x0E, 0x00, 0x09, 0x00, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0x02,
       0x00, 0x0A, 0x00, 0x64, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x04, 0x00, 0x1A,
       0x00, 0x30, 0x00, 0x3C, 0x00, 0x44, 0x00, 0x01, 0x00, 0x04, 0x00, 0x06,
       0x00, 0x08, 0x00, 0x0B, 0x00, 0x0D, 0x00, 0x02, 0x00, 0x06, 0x00, 0x0C,
       0x00, 0x08, 0x00, 0x02, 0x00, 0x09, 0x00, 0x04, 0x00, 0x04, 0x00, 0x0B,
       0x00, 0x01, 0x00, 0x0B, 0x00, 0x01, 0x00, 0x04, 0x00, 0x08, 0x00, 0x03,
       0x00, 0x0D, 0x00, 0x0C, 0x00, 0x01, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x06, 0x00, 0x0C, 0x00, 0x05, 0x00, 0x02, 0x00, 0x0A,
       0x00, 0x0A, 0x00, 0x04, 0x00, 0x01, 0x00, 0x03, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x0C, 0x00, 0x03, 0x00, 0x16, 0x00, 0x30, 0x00, 0x52, 0x00, 0x01,
       0x00, 0x03, 0x00, 0x03, 0x00, 0x09, 0x00, 0x0E, 0x00, 0x03, 0x00, 0x08,
       0x00, 0x0C, 0x00, 0x14, 0x00, 0x01, 0x00, 0x01, 0x00, 0x07, 0x00, 0x03,
       0x00, 0x0A, 0x00, 0x0D, 0x00, 0x01, 0x00, 0x02, 0x00, 0x0C, 0x00, 0x03,
       0x00, 0x08, 0x00, 0x12, 0x00, 0x18, 0x00, 0x05, 0x00, 0x04, 0x00, 0x0B,
       0x00, 0x0C, 0x00, 0x09, 0x00, 0x0B, 0x00, 0x02, 0x00, 0x01, 0x00, 0x0A,
       0x00, 0x04, 0x00, 0x03, 0x00, 0x03, 0x00, 0x0B, 0x00, 0x03, 0x00, 0x08,
       0x00, 0x0E, 0x00, 0x12, 0x00, 0x0B, 0x00, 0x02, 0x00, 0x09, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x0B, 0x00, 0x01, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x08, 0x00, 0x01, 0x00, 0x0A, 0x00, 0x02, 0x00, 0x12, 0x00, 0x1A,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00, 0x05, 0x00, 0x03, 0x00, 0x03,
       0x00, 0x0D, 0x00, 0x0A, 0x00, 0x03, 0x00, 0x0D, 0x00, 0x0C, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x0A,
       0x00, 0x02, 0x00, 0x06, 0x00, 0x03, 0x00, 0x01, 0x00, 0x02, 0x00, 0x04,
       0x00, 0x0A, 0x00, 0x06, 0x00, 0x08, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01,
       0x00, 0x0C, 0x00, 0x03, 0x00, 0x16, 0x00, 0x28, 0x00, 0x3A, 0x00, 0x01,
       0x00, 0x03, 0x00, 0x02, 0x00, 0x07, 0x00, 0x0C, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x02, 0x00, 0x0B, 0x00, 0x02,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0x03, 0x00, 0x07,
       0x00, 0x09, 0x00, 0x01, 0x00, 0x0A, 0x00, 0x00, 0x00, 0x02, 0x00, 0x06,
       0x00, 0x1C, 0x00, 0x01, 0x00, 0x0D, 0x00, 0x01, 0x00, 0x02, 0x00, 0x01,
       0x00, 0x0D, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x0D, 0x00, 0x02, 0x00, 0x0A, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x06, 0x00, 0x08, 0x00, 0x02,
       0x00, 0x0A, 0x00, 0xAE, 0x00, 0x02, 0x00, 0x12, 0x00, 0x1A, 0x00, 0x3A,
       0x00, 0x5C, 0x00, 0x03, 0x00, 0x00, 0x00, 0x7C, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x01, 0x00, 0x02, 0x00, 0x0D,
       0x00, 0x02, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x02, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x02, 0x00, 0x02, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x0D, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 0x00, 0x06,
       0x00, 0x1E, 0x00, 0x02, 0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x02, 0x00, 0x12, 0x00, 0x1A, 0x00, 0x3C, 0x00, 0x5A, 0x00, 0x03,
       0x00, 0x7C, 0x00, 0x94, 0x00, 0xA4, 0x00, 0x01, 0x00, 0x02, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x0C, 0x00, 0x02, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x02, 0x00, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0E,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x02, 0x00, 0x02, 0x00, 0x01, 0x00, 0x04, 0x00, 0x02, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x02, 0x00, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0x03,
       0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x01};

TEST(ShapeMyanmar, TheBasicFeaturesStayInOneSyllableAndAMarkTakesNoWidth) {
  // A ligature lookup under `pref` over a vowel sign E and a consonant, with a virama
  // in front and a sign after: the E belongs to the syllable of the virama, so it does
  // not join the consonant that starts the next one, and the single substitution of
  // the consonant still applies. The virama, a mark with no GDEF to say otherwise, has
  // no advance. Every expected value is what HarfBuzz 10.2.0 gives for these bytes.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x1000, 9}, {0x1001, 10}, {0x1039, 11}, {0x103B, 12}, {0x1031, 13},
      {0x1036, 14}};
  Font font(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_mymprefsyl}}, 40, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.script = "mym2";
  ASSERT_EQ(shape(font, V{0x1039, 0x1031, 0x1000, 0x1036}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 4u);
  EXPECT_EQ(ids(g), (V{11, 13, 3, 14}));
  EXPECT_EQ(g[0].cluster, 0u);
  EXPECT_EQ(g[1].cluster, 0u);
  EXPECT_EQ(g[2].cluster, 2u);
  EXPECT_EQ(g[3].cluster, 2u);
  EXPECT_EQ(g[0].x_advance, 0);
}

static const std::vector<uint8_t> k_altshared = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x48, 0x00, 0x62, 0x00, 0x03,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x14, 0x6C, 0x61, 0x74, 0x6E, 0x00, 0x22,
       0x6C, 0x61, 0x74, 0x6E, 0x00, 0x30, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04, 0x00, 0x00,
       0x00, 0x00, 0xFF, 0xFF, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x02, 0x63, 0x32, 0x73, 0x63, 0x00, 0x0E, 0x73, 0x6D, 0x63, 0x70,
       0x00, 0x14, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x04, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x08, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x04, 0x00, 0x1A, 0x00, 0x22,
       0x00, 0x2A, 0x00, 0x32, 0x00, 0x01, 0x00, 0x04, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x03, 0x00, 0x04, 0x00, 0x03, 0x00, 0x64, 0x00, 0x6E, 0x00, 0x78,
       0x00, 0x03, 0x00, 0x65, 0x00, 0x6F, 0x00, 0x79, 0x00, 0x03, 0x00, 0x66,
       0x00, 0x70, 0x00, 0x7A, 0x00, 0x03, 0x00, 0x67, 0x00, 0x71, 0x00, 0x7B};

TEST(Shape, TwoFeaturesSharingAnAlternateLookupAreCountedFromTheFirstMaskBit) {
  // One alternate lookup under `c2sc` and `smcp`, each over part of the text. The
  // lookup's mask holds both features' bits and the alternate is the glyph's bits
  // above the lowest, so a glyph in `smcp` alone takes the second alternate and one
  // in both the third. That counts from `c2sc` only if the features the font lacks
  // (`frac`, `numr`, `dnom` and the rest) were given no bit between the two.
  // Every expected value is what HarfBuzz 10.2.0 gives for these bytes.
  Font font(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_altshared}}, 300,
      {{'A', 1}, {'B', 2}, {'C', 3}, {'D', 4}}));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.features = "smcp[0:2],c2sc[1:3]";
  ASSERT_EQ(shape(font, V{'A', 'B', 'C', 'D'}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{110, 121, 102, 4}));
}

static const std::vector<uint8_t> k_khmerperlig = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x96, 0x01, 0x34, 0x00, 0x03,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x14, 0x6B, 0x68, 0x6D, 0x72, 0x00, 0x3C,
       0x6C, 0x61, 0x74, 0x6E, 0x00, 0x64, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x0F, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03,
       0x00, 0x04, 0x00, 0x05, 0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00, 0x09,
       0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E, 0x00, 0x04,
       0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x0F, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05, 0x00, 0x06, 0x00, 0x07,
       0x00, 0x08, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0C, 0x00, 0x0D,
       0x00, 0x0E, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x0F,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05,
       0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0B,
       0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E, 0x00, 0x0F, 0x61, 0x62, 0x76, 0x66,
       0x00, 0x5C, 0x61, 0x62, 0x76, 0x73, 0x00, 0x60, 0x62, 0x6C, 0x77, 0x66,
       0x00, 0x64, 0x62, 0x6C, 0x77, 0x73, 0x00, 0x68, 0x63, 0x61, 0x6C, 0x74,
       0x00, 0x6C, 0x63, 0x63, 0x6D, 0x70, 0x00, 0x70, 0x63, 0x66, 0x61, 0x72,
       0x00, 0x76, 0x63, 0x6C, 0x69, 0x67, 0x00, 0x7C, 0x6C, 0x69, 0x67, 0x61,
       0x00, 0x80, 0x6C, 0x6F, 0x63, 0x6C, 0x00, 0x84, 0x70, 0x72, 0x65, 0x66,
       0x00, 0x8A, 0x70, 0x72, 0x65, 0x73, 0x00, 0x8E, 0x70, 0x73, 0x74, 0x66,
       0x00, 0x92, 0x70, 0x73, 0x74, 0x73, 0x00, 0x96, 0x72, 0x6C, 0x69, 0x67,
       0x00, 0x9A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x00, 0x0E,
       0x00, 0x26, 0x00, 0x5C, 0x00, 0x70, 0x00, 0xB8, 0x01, 0x06, 0x00, 0x01,
       0x00, 0x08, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x06, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x03, 0x00, 0x08, 0x00, 0x0A, 0x00, 0x0B, 0x00, 0x01,
       0x00, 0x04, 0x00, 0x02, 0x00, 0x0A, 0x00, 0x1C, 0x00, 0x02, 0x00, 0x0A,
       0x00, 0x02, 0x00, 0x0E, 0x00, 0x09, 0x00, 0x01, 0x00, 0x02, 0x00, 0x04,
       0x00, 0x0C, 0x00, 0x02, 0x00, 0x0E, 0x00, 0x04, 0x00, 0x03, 0x00, 0x0E,
       0x00, 0x09, 0x00, 0x07, 0x00, 0x01, 0x00, 0x04, 0x00, 0x03, 0x00, 0x07,
       0x00, 0x0B, 0x00, 0x0E, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x06, 0x00, 0x03, 0x00, 0x01, 0x00, 0x01, 0x00, 0x05,
       0x00, 0x08, 0x00, 0x04, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x16,
       0x00, 0x02, 0x00, 0x20, 0x00, 0x2C, 0x00, 0x01, 0x00, 0x34, 0x00, 0x03,
       0x00, 0x07, 0x00, 0x09, 0x00, 0x0E, 0x00, 0x01, 0x00, 0x03, 0x00, 0x07,
       0x00, 0x0C, 0x00, 0x0D, 0x00, 0x01, 0x00, 0x04, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x03, 0x00, 0x06, 0x00, 0x01, 0x00, 0x02, 0x00, 0x04, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x04, 0x00, 0x05, 0x00, 0x0B, 0x00, 0x0D, 0x00, 0x0E,
       0x00, 0x04, 0x00, 0x08, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0C,
       0x00, 0x03, 0x00, 0x16, 0x00, 0x30, 0x00, 0x3C, 0x00, 0x01, 0x00, 0x03,
       0x00, 0x07, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x03, 0x00, 0x08, 0x00, 0x0E,
       0x00, 0x12, 0x00, 0x0B, 0x00, 0x02, 0x00, 0x06, 0x00, 0x0E, 0x00, 0x01,
       0x00, 0x0C, 0x00, 0x03, 0x00, 0x0A, 0x00, 0x0B, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x0A, 0x00, 0x03, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x0E, 0x00, 0x02, 0x00, 0x0B, 0x00, 0x06, 0x00, 0x00, 0x00, 0x02,
       0x00, 0x0A, 0x00, 0x38, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0E,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x06, 0x00, 0x14,
       0x00, 0x00, 0x00, 0x02, 0x00, 0x0D, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x07, 0x00, 0x02, 0x00, 0x0E, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x03, 0x00, 0x02, 0x00, 0x10, 0x00, 0x16, 0x00, 0x01,
       0x00, 0x1E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x07,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x05, 0x00, 0x09, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x05};

TEST(ShapeKhmer, TheBasicFeaturesNeverJoinGlyphsOfTwoSyllables) {
  // A ligature lookup under `locl` and `cfar` over a vowel sign AA, KA and KHA: the
  // sign is a syllable of its own, so the lookup cannot take it with the KA after
  // it. Every expected value is what HarfBuzz 10.2.0 gives for these bytes.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x1780, 9}, {0x1781, 10}, {0x17D2, 11}, {0x17B6, 12}, {0x17C1, 13},
      {0x17C9, 14}};
  Font font(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_khmerperlig}}, 40, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.script = "khmr";
  ASSERT_EQ(shape(font, V{0x17B6, 0x1780, 0x1781, 0x1781, 0x1781, 0x17C9}, request,
                &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{9, 9, 10, 10, 10, 7}));
}

static const std::vector<uint8_t> k_altglobal = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x48, 0x00, 0x62, 0x00, 0x03,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x14, 0x6C, 0x61, 0x74, 0x6E, 0x00, 0x22,
       0x6C, 0x61, 0x74, 0x6E, 0x00, 0x30, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04, 0x00, 0x00,
       0x00, 0x00, 0xFF, 0xFF, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x02, 0x6C, 0x69, 0x67, 0x61, 0x00, 0x0E, 0x73, 0x6D, 0x63, 0x70,
       0x00, 0x14, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x04, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x08, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x04, 0x00, 0x1A, 0x00, 0x22,
       0x00, 0x2A, 0x00, 0x32, 0x00, 0x01, 0x00, 0x04, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x03, 0x00, 0x04, 0x00, 0x03, 0x00, 0x64, 0x00, 0x6E, 0x00, 0x78,
       0x00, 0x03, 0x00, 0x65, 0x00, 0x6F, 0x00, 0x79, 0x00, 0x03, 0x00, 0x66,
       0x00, 0x70, 0x00, 0x7A, 0x00, 0x03, 0x00, 0x67, 0x00, 0x71, 0x00, 0x7B};

TEST(Shape, AnAlternateLookupAGlobalFeatureSharesWithAnotherTakesNoAlternate) {
  // One alternate lookup under `liga`, which is on for the whole text, and `smcp`.
  // With `smcp` on for the whole text the two read the one shared bit and the first
  // alternate is taken. With it on for part of the text, HarfBuzz reads the shared
  // bit above the others as an index no set reaches, so nothing is taken anywhere.
  // Every expected value is what HarfBuzz 10.2.0 gives for these bytes.
  Font font(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_altglobal}}, 300,
      {{'A', 1}, {'B', 2}, {'C', 3}, {'D', 4}}));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.features = "smcp";
  ASSERT_EQ(shape(font, V{'A', 'B', 'C', 'D'}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{100, 101, 102, 103}));
  request.features = "smcp[0:2]";
  ASSERT_EQ(shape(font, V{'A', 'B', 'C', 'D'}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{1, 2, 3, 4}));
}

TEST(ShapeKhmer, TwoRegisterShiftersStraightAfterTheBaseAreOneSyllable) {
  // KA, MUUSIKATOAN twice: HarfBuzz 10.2.0 puts no dotted circle between them. After
  // a subscript's consonant the second one still starts a syllable of its own.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x1780, 9}, {0x1781, 10}, {0x17D2, 11}, {0x17C9, 14}, {0x25CC, 20}};
  Font font(small_font({}, 40, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.script = "khmr";
  ASSERT_EQ(shape(font, V{0x1780, 0x17C9, 0x17C9}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{9, 14, 14}));
  ASSERT_EQ(shape(font, V{0x1780, 0x17C9, 0x17C9, 0x17C9}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{9, 14, 14, 20, 14}));
  ASSERT_EQ(shape(font, V{0x1780, 0x17D2, 0x1781, 0x17C9, 0x17C9}, request, &g),
      GFNT_OK);
  EXPECT_EQ(ids(g), (V{9, 11, 10, 14, 20, 14}));
}

static const std::vector<uint8_t> k_sinhrphf = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x42, 0x00, 0x50, 0x00, 0x03,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x14, 0x6C, 0x61, 0x74, 0x6E, 0x00, 0x20,
       0x73, 0x69, 0x6E, 0x68, 0x00, 0x2C, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x72, 0x70, 0x68, 0x66,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x12,
       0x00, 0x06, 0x00, 0x14, 0x00, 0x15, 0x00, 0x16, 0x00, 0x17, 0x00, 0x18,
       0x00, 0x19, 0x00, 0x01, 0x00, 0x06, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0B,
       0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E};

TEST(ShapeUse, ASinhalaAlLakunaIsAHalantToTheRephReorder) {
  // A single substitution under `rphf` marks the first glyph of a syllable as a
  // reph, which then moves to just before the first post-base glyph. The al-lakuna
  // counts as one, so a reph straight in front of it stays where it is.
  // Every expected value is what HarfBuzz 10.2.0 gives for these bytes.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0xD9A, 9}, {0xD9B, 10}, {0xDCA, 11}, {0xDCF, 12}, {0xDD9, 13}, {0xDD2, 14}};
  Font font(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_sinhrphf}}, 40, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.script = "sinh";
  ASSERT_EQ(shape(font, V{0xD9A, 0xDCA}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{20, 22}));
  ASSERT_EQ(shape(font, V{0xDD2, 0xDCA, 0xD9A}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{25, 22, 20}));
  ASSERT_EQ(shape(font, V{0xD9A, 0xDCF}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{20, 23}));
}

static const std::vector<uint8_t> k_sinhlig = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x42, 0x00, 0x50, 0x00, 0x03,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x14, 0x6C, 0x61, 0x74, 0x6E, 0x00, 0x20,
       0x73, 0x69, 0x6E, 0x68, 0x00, 0x2C, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x6C, 0x6F, 0x63, 0x6C,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x14,
       0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x04, 0x00, 0x1E, 0x00, 0x03,
       0x00, 0x0B, 0x00, 0x09, 0x00, 0x01, 0x00, 0x01, 0x00, 0x09};

TEST(ShapeUse, ASinhalaConsonantAlLakunaConsonantIsOneSyllable) {
  // A ligature of KA, al-lakuna, KA under `locl`, which does not cross a syllable:
  // the al-lakuna stacks the second KA, as any halant does, so the three are one
  // syllable. Every expected value is what HarfBuzz 10.2.0 gives for these bytes.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0xD9A, 9}, {0xDCA, 11}};
  Font font(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_sinhlig}}, 40, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.script = "sinh";
  ASSERT_EQ(shape(font, V{0xD9A, 0xDCA, 0xD9A}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{30}));
  ASSERT_EQ(shape(font, V{0xD9A, 0xDCA, 0xD9A, 0xD9A}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{30, 9}));
}

static const std::vector<uint8_t> k_arablig = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x42, 0x00, 0x50, 0x00, 0x03,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x14, 0x61, 0x72, 0x61, 0x62, 0x00, 0x20,
       0x6C, 0x61, 0x74, 0x6E, 0x00, 0x2C, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x72, 0x6C, 0x69, 0x67,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x12,
       0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x04, 0x00, 0x1E, 0x00, 0x02,
       0x00, 0x0B, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0D};

TEST(ShapeArabic, AMarkAndALetterLigatedAreNoMarkToThePlacementOfMarks) {
  // FATHA and LAM made into one glyph by `rlig`, after a BEH. With no GPOS the
  // marks are placed and their advances zeroed by the character's category; the
  // ligature, which is a mark only at its first component, keeps its advance as
  // HarfBuzz 10.2.0 gives it for these bytes (the glyph's own, 800 in its font).
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x628, 9}, {0x644, 11}, {0x64E, 13}};
  Font font(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_arablig}}, 40, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.script = "arab";
  request.rtl = true;
  ASSERT_EQ(shape(font, V{0x628}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{9}));
  ASSERT_EQ(shape(font, V{0x64E, 0x644}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{30}));
  ASSERT_EQ(shape(font, V{0x628, 0x64E, 0x644}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{30, 9}));
  ASSERT_EQ(g.size(), 2u);
  EXPECT_NE(g[0].x_advance, 0);
}

TEST(ShapeKhmer, ASubscriptMayFollowTheVowelsOfTheBaseButOnlyOne) {
  // KA, VOWEL SIGN AA, COENG, KHA is one syllable in HarfBuzz 10.2.0 and gets no
  // dotted circle; a second subscript after it, or a coeng with no consonant, does.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x1780, 9}, {0x1781, 10}, {0x1782, 14}, {0x17D2, 11}, {0x17B6, 12},
      {0x25CC, 20}};
  Font font(small_font({}, 40, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.script = "khmr";
  ASSERT_EQ(shape(font, V{0x1780, 0x17B6, 0x17D2, 0x1781}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{9, 12, 11, 10}));
  ASSERT_EQ(shape(font, V{0x1780, 0x17B6, 0x17D2, 0x1781, 0x17D2, 0x1782}, request,
                &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{9, 12, 11, 10, 20, 11, 14}));
  ASSERT_EQ(shape(font, V{0x1780, 0x17B6, 0x17D2}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{9, 12, 20, 11}));
}

TEST(ShapeKhmer, ASubscriptAfterTheVowelsTakesNoRegisterShifterOfItsOwn) {
  // In a broken syllable that starts at a vowel, the consonant under a coeng is just
  // that: the MUUSIKATOAN after it starts a syllable of its own and gets a dotted
  // circle. HarfBuzz 10.2.0 gives the glyphs below.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x1781, 10}, {0x17D2, 11}, {0x17C1, 13}, {0x17C9, 14}, {0x25CC, 20}};
  Font font(small_font({}, 40, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.script = "khmr";
  ASSERT_EQ(shape(font, V{0x17C1, 0x17D2, 0x1781, 0x17C9}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{13, 20, 11, 10, 20, 14}));
}

static const std::vector<uint8_t> k_prefpair = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x42, 0x00, 0x52, 0x00, 0x03,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x14, 0x64, 0x65, 0x76, 0x61, 0x00, 0x20,
       0x6C, 0x61, 0x74, 0x6E, 0x00, 0x2C, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x70, 0x72, 0x65, 0x66,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x06, 0x00, 0x30, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08,
       0x00, 0x02, 0x00, 0x12, 0x00, 0x06, 0x00, 0x14, 0x00, 0x15, 0x00, 0x16,
       0x00, 0x17, 0x00, 0x18, 0x00, 0x19, 0x00, 0x01, 0x00, 0x06, 0x00, 0x09,
       0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E, 0x00, 0x06,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x03, 0x00, 0x00, 0x00, 0x02,
       0x00, 0x0E, 0x00, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x0D, 0x00, 0x01, 0x00, 0x01, 0x00, 0x0B};

TEST(ShapeIndic, APrefPairIsFoundAfterTheSortHasMovedAPreBaseMatra) {
  // Under `pref`, a single substitution of every glyph and a chain that accepts a
  // pre-base matra followed by the virama. The pair is looked for after the base,
  // and the syllable is sorted before that: KA, vowel sign I, virama has the matra
  // in front of the KA by then, so there is no pair and nothing is substituted.
  // Every expected value is what HarfBuzz 10.2.0 gives for these bytes.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x915, 9}, {0x930, 10}, {0x94D, 11}, {0x93E, 12}, {0x93F, 13}};
  Font font(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_prefpair}}, 40, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.script = "deva";
  ASSERT_EQ(shape(font, V{0x915, 0x93F, 0x94D}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{13, 9, 11}));
  ASSERT_EQ(shape(font, V{0x915, 0x93E, 0x94D}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{9, 12, 11}));
}

static const std::vector<uint8_t> k_blwfbeng = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x42, 0x00, 0x50, 0x00, 0x03,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x14, 0x62, 0x65, 0x6E, 0x67, 0x00, 0x20,
       0x6C, 0x61, 0x74, 0x6E, 0x00, 0x2C, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x62, 0x6C, 0x77, 0x66,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x0A,
       0x00, 0x02, 0x00, 0x15, 0x00, 0x16, 0x00, 0x01, 0x00, 0x02, 0x00, 0x0A,
       0x00, 0x0B};

TEST(ShapeIndic, OnlyAnOldSpecDevanagariFontGivesTheRaBlwf) {
  // Under `blwf`, a single substitution of RA and of the virama, in a font with the
  // script tag 'beng' alone (old-spec). HarfBuzz 10.2.0 leaves a Bengali RA at the
  // start of a syllable alone, and the virama after it, where a Devanagari font of
  // the same shape has both substituted.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x995, 9}, {0x9B0, 10}, {0x9CD, 11}};
  Font font(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_blwfbeng}}, 40, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.script = "beng";
  ASSERT_EQ(shape(font, V{0x9B0, 0x9CD, 0x995}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{10, 11, 9}));
}

TEST(ShapeKhmer, ASubscriptAfterTheVowelsFollowsTheOnesBeforeThem) {
  // KHA, COENG, KA, VOWEL SIGN AA, COENG, KHA is one syllable in HarfBuzz 10.2.0, with
  // no dotted circle, and a left-hand vowel after it is a broken one of its own.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x1780, 9}, {0x1781, 10}, {0x17D2, 11}, {0x17B6, 12}, {0x17C1, 13},
      {0x25CC, 20}};
  Font font(small_font({}, 40, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.script = "khmr";
  ASSERT_EQ(shape(font, V{0x1781, 0x17D2, 0x1780, 0x17B6, 0x17D2, 0x1781}, request,
                &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{10, 11, 9, 12, 11, 10}));
  ASSERT_EQ(shape(font, V{0x1781, 0x17D2, 0x1780, 0x17B6, 0x17D2, 0x1781, 0x17C1},
                request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{10, 11, 9, 12, 11, 10, 13, 20}));
}

static const std::vector<uint8_t> k_cligkhmr = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x42, 0x00, 0x50, 0x00, 0x03,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x14, 0x6B, 0x68, 0x6D, 0x72, 0x00, 0x20,
       0x6C, 0x61, 0x74, 0x6E, 0x00, 0x2C, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x63, 0x6C, 0x69, 0x67,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x0A,
       0x00, 0x02, 0x00, 0x14, 0x00, 0x15, 0x00, 0x01, 0x00, 0x02, 0x00, 0x09,
       0x00, 0x0A};

TEST(ShapeKhmer, ARangeOfAFeatureEveryRequestSharesTurnsTheSharedBitOffThere) {
  // A substitution under `clig`, which the Khmer plan asks for again after the
  // caller's list, over `clig[1:3]=0`. The merged feature is still the one that
  // shares the global bit, and the range sets that bit to 0 in the two glyphs it
  // covers, so every global feature is off there, not only `clig`. Every expected
  // value is what HarfBuzz 10.2.0 gives for these bytes.
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {{0x1780, 9}, {0x1781, 10}};
  Font font(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_cligkhmr}}, 40, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.script = "khmr";
  ASSERT_EQ(shape(font, V{0x1780, 0x1781, 0x1780, 0x1781}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{20, 21, 20, 21}));
  request.features = "clig[1:3]=0";
  ASSERT_EQ(shape(font, V{0x1780, 0x1781, 0x1780, 0x1781}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{20, 10, 9, 21}));
}

TEST(Shape, ARangeCoveringTheWholeTextIsStillARange) {
  // One alternate lookup under `liga`, on for the whole text, and under `smcp` over
  // [0:4], which is the whole of this text but not the whole-text request: the two
  // do not share a bit then, and the alternate is read as in the test above.
  // (HarfBuzz 10.2.0: nothing is substituted.)
  Font font(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_altglobal}}, 300,
      {{'A', 1}, {'B', 2}, {'C', 3}, {'D', 4}}));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.features = "smcp[0:4]";
  ASSERT_EQ(shape(font, V{'A', 'B', 'C', 'D'}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{1, 2, 3, 4}));
}

static const std::vector<uint8_t> k_ltrm = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x42, 0x00, 0x50, 0x00, 0x03,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x14, 0x6C, 0x61, 0x74, 0x6E, 0x00, 0x20,
       0x6C, 0x61, 0x74, 0x6E, 0x00, 0x2C, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x6C, 0x74, 0x72, 0x6D,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x0B, 0x00, 0x01, 0x00, 0x01, 0x00, 0x02};

static const std::vector<uint8_t> k_rtlm = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x42, 0x00, 0x50, 0x00, 0x03,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x14, 0x6C, 0x61, 0x74, 0x6E, 0x00, 0x20,
       0x6C, 0x61, 0x74, 0x6E, 0x00, 0x2C, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x72, 0x74, 0x6C, 0x6D,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x0B, 0x00, 0x01, 0x00, 0x01, 0x00, 0x02};

TEST(Shape, TheDirectionPairsOfFeaturesAreAskedForOnlyInTheirOwnDirection) {
  // A substitution of B under `ltrm`, in a font of its own, and one under `rtlm`.
  // `ltrm` is on for left-to-right text only, not for top-to-bottom or right-to-left;
  // `rtlm` applies in right-to-left text to what a mirror image did not replace.
  // (HarfBuzz 10.2.0 for both.)
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {'A', 1}, {'B', 2}, {'C', 3}};
  Font ltrm(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_ltrm}}, 300, cmap));
  Font rtlm(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_rtlm}}, 300, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(ltrm.result, GFNT_OK);
  ASSERT_EQ(rtlm.result, GFNT_OK);
  ASSERT_EQ(shape(ltrm, V{'B'}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{11}));
  EXPECT_EQ(ids(shape_vertical(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_ltrm}},
                300, cmap), cps("B"), GFNT_DIRECTION_TTB)), (V{2}));
  request.rtl = true;
  ASSERT_EQ(shape(ltrm, V{'B'}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2}));
  ASSERT_EQ(shape(rtlm, V{'B'}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{11}));
  request.rtl = false;
  ASSERT_EQ(shape(rtlm, V{'B'}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2}));
}

TEST(ShapeVariation, AVariableFontWithNoMetricVariationKeepsItsDefaultAdvances) {
  // A font with an fvar and no HVAR and no gvar: nothing moves an advance, so the
  // run has the hmtx advance. (HarfBuzz 10.2.0.)
  std::vector<uint8_t> fvar = one_axis_fvar();
  Font font(small_font({{GFNT_TAG('f', 'v', 'a', 'r'), fvar}}, 40, {}));
  ASSERT_EQ(font.result, GFNT_OK);
  Request request;
  Glyphs g;

  request.location = "wght=900";
  ASSERT_EQ(shape(font, cps("A"), request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 1u);
  EXPECT_EQ(g[0].x_advance, 500);
}

TEST(Shape, AnRtlmSubstitutionStillAppliesToACharacterThatNormalisationComposed) {
  // `e` and a combining acute are put together as the font's U+00E9, which is
  // glyph 2, the glyph the `rtlm` substitution above replaces. The composite
  // is still a character the right-to-left run left as it was.
  // (HarfBuzz 10.2.0.)
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0xE9, 2}, {0x301, 4}};
  Font rtlm(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_rtlm}}, 40, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(rtlm.result, GFNT_OK);
  request.rtl = true;
  ASSERT_EQ(shape(rtlm, V{0xE9}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{11}));
  ASSERT_EQ(shape(rtlm, V{'e', 0x301}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{11}));
}

static const std::vector<uint8_t> k_fractions = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x4E, 0x00, 0x74, 0x00, 0x03,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x14, 0x6C, 0x61, 0x74, 0x6E, 0x00, 0x24,
       0x6C, 0x61, 0x74, 0x6E, 0x00, 0x34, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0xFF, 0xFF, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x04,
       0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x03,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x64, 0x6E, 0x6F, 0x6D,
       0x00, 0x14, 0x66, 0x72, 0x61, 0x63, 0x00, 0x1A, 0x6E, 0x75, 0x6D, 0x72,
       0x00, 0x20, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x08,
       0x00, 0x22, 0x00, 0x3C, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08,
       0x00, 0x02, 0x00, 0x0A, 0x00, 0x02, 0x00, 0x19, 0x00, 0x19, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x0F, 0x00, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x08, 0x00, 0x02, 0x00, 0x0A, 0x00, 0x02, 0x00, 0x1A, 0x00, 0x1A,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x0F, 0x00, 0x10, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x08, 0x00, 0x01, 0x00, 0x1B,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x0E};

TEST(Shape, AFractionSlashNeedsADigitOnEachSideToTakeTheFractionFeatures) {
  // `numr` on the first digit, `dnom` on the second, `frac` on the slash. With a digit
  // on both sides the three apply; with one on one side only, or none, the slash is
  // left alone. (HarfBuzz 10.2.0.)
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x20, 13}, {0x2044, 14}, {'1', 15}, {'2', 16}};
  Font font(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_fractions}}, 300, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  ASSERT_EQ(shape(font, V{'1', 0x2044, '2'}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{25, 27, 26}));
  ASSERT_EQ(shape(font, V{'1', 0x2044}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{15, 14}));
  ASSERT_EQ(shape(font, V{0x2044, '2'}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{14, 16}));
  ASSERT_EQ(shape(font, V{'1', ' ', 0x2044, '2'}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{15, 13, 14, 16}));
}

static const std::vector<uint8_t> k_zwjgpos = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x44, 0x00, 0x94, 0x00, 0x02,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x0E, 0x6C, 0x61, 0x74, 0x6E, 0x00, 0x24,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x06, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05, 0x00, 0x04,
       0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x06, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05, 0x00, 0x06, 0x61, 0x62,
       0x76, 0x6D, 0x00, 0x26, 0x63, 0x75, 0x72, 0x73, 0x00, 0x2E, 0x64, 0x69,
       0x73, 0x74, 0x00, 0x34, 0x6B, 0x65, 0x72, 0x6E, 0x00, 0x3C, 0x6D, 0x61,
       0x72, 0x6B, 0x00, 0x44, 0x6D, 0x6B, 0x6D, 0x6B, 0x00, 0x4A, 0x00, 0x00,
       0x00, 0x02, 0x00, 0x02, 0x00, 0x05, 0x00, 0x00, 0x00, 0x01, 0x00, 0x07,
       0x00, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x04, 0x00, 0x00, 0x00, 0x02,
       0x00, 0x04, 0x00, 0x05, 0x00, 0x00, 0x00, 0x01, 0x00, 0x06, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x04, 0x00, 0x08, 0x00, 0x12, 0x00, 0x2C, 0x00, 0x66,
       0x00, 0xA0, 0x01, 0x5E, 0x01, 0x94, 0x01, 0xDA, 0x02, 0x34, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01,
       0xFF, 0xFE, 0x00, 0x01, 0x00, 0x03, 0x00, 0x02, 0x00, 0x03, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 0x00, 0x0A, 0x00, 0x22, 0x00, 0x02,
       0x00, 0x0E, 0x00, 0x08, 0x00, 0x03, 0xFF, 0x77, 0xFF, 0xEF, 0xFF, 0xF5,
       0x00, 0x01, 0x00, 0x03, 0x00, 0x02, 0x00, 0x03, 0x00, 0x05, 0x00, 0x02,
       0x00, 0x10, 0x00, 0x05, 0x00, 0x02, 0x00, 0x28, 0xFF, 0x96, 0x00, 0x16,
       0x00, 0x30, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x05, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x16, 0x00, 0x1E, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x05, 0x00, 0x01, 0x00, 0x07, 0xFF, 0xFD, 0x00, 0x46,
       0x00, 0x03, 0x00, 0x03, 0xFF, 0x80, 0xFF, 0x93, 0x00, 0x04, 0xFF, 0x81,
       0x00, 0x56, 0x00, 0x05, 0xFF, 0xF9, 0x00, 0x73, 0x00, 0x07, 0x00, 0x00,
       0x00, 0x02, 0x00, 0x0A, 0x00, 0x7C, 0x00, 0x02, 0x00, 0x0E, 0x00, 0x16,
       0x00, 0x03, 0x00, 0x28, 0x00, 0x3A, 0x00, 0x60, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x03, 0x00, 0x04, 0x00, 0x01, 0x00, 0x02, 0x00, 0x06, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x04, 0x00, 0x02, 0x00, 0x02, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 0x00, 0x06, 0x00, 0x16, 0x00, 0x03,
       0x00, 0x02, 0x00, 0x02, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x03, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00, 0x01, 0x00, 0x04, 0x00, 0x02,
       0x00, 0x02, 0x00, 0x02, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x0A, 0x00, 0x02, 0x00, 0x12, 0x00, 0x34, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x05, 0x00, 0x06, 0x00, 0x02, 0x00, 0x06, 0x00, 0x14,
       0x00, 0x02, 0x00, 0x02, 0x00, 0x05, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x02, 0x00, 0x02, 0x00, 0x02, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04, 0x00, 0x02, 0x00, 0x01,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x02, 0x00, 0x06, 0x00, 0x04, 0x00, 0x01,
       0x00, 0x08, 0x00, 0x01, 0x00, 0x0C, 0x00, 0x12, 0x00, 0x01, 0x00, 0x18,
       0x00, 0x24, 0x00, 0x01, 0x00, 0x01, 0x00, 0x05, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x06, 0x00, 0x01, 0x00, 0x00, 0x00, 0x06, 0x00, 0x01, 0x00, 0x7D,
       0x00, 0x29, 0x00, 0x01, 0x00, 0x04, 0x00, 0x01, 0x01, 0x1A, 0x00, 0xC9,
       0x00, 0x06, 0x00, 0x04, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0C,
       0x00, 0x14, 0x00, 0x03, 0x00, 0x1A, 0x00, 0x30, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x04, 0x00, 0x05, 0x00, 0x01, 0x00, 0x01, 0x00, 0x06, 0x00, 0x02,
       0x00, 0x02, 0x00, 0x0A, 0x00, 0x00, 0x00, 0x10, 0x00, 0x01, 0x00, 0x11,
       0x00, 0x2A, 0x00, 0x01, 0x01, 0x23, 0x00, 0xC6, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x30, 0x00, 0x87, 0x00, 0x07,
       0x00, 0x02, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x0E, 0x00, 0x14,
       0x00, 0x03, 0x00, 0x28, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x04, 0x00, 0x01, 0x00, 0x01, 0x00, 0x07, 0x00, 0x02, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x04, 0x00, 0x03, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x02, 0x00, 0x02, 0x00, 0x02, 0x00, 0x02, 0x00, 0x06, 0x00, 0x0E,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00,
       0x00, 0x02, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x02, 0x00, 0x0A,
       0x00, 0x2A, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x07, 0x00, 0x01, 0x00, 0x04, 0x00, 0x02, 0x00, 0x02,
       0x00, 0x06, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02,
       0x00, 0x0E, 0x00, 0x14, 0x00, 0x03, 0x00, 0x2A, 0x00, 0x00, 0x00, 0x3A,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x07, 0x00, 0x01, 0x00, 0x01, 0x00, 0x08,
       0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x04, 0x00, 0x03, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x06,
       0x00, 0x12, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01};

static const std::vector<uint8_t> k_zwjgdef = {
       0x00, 0x01, 0x00, 0x02, 0x00, 0x0E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x24,
       0x00, 0x30, 0x00, 0x01, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x03, 0x00, 0x03, 0x00, 0x03, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x04, 0x00, 0x03, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x10,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x04, 0x00, 0x06, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x05};

TEST(Shape, ADefaultIgnorableIsTheGlyphTheFontGaveItWhenGposRuns) {
  // A pair adjustment between the space and the e-acute, in a font where ZWJ has a
  // glyph of its own. The ZWJ is drawn as the space, but only afterwards: the pair
  // lookup sees the ZWJ's glyph, so the e-acute is not moved. (HarfBuzz 10.2.0.)
  const std::vector<std::pair<uint32_t, uint16_t>> cmap = {
      {0x65, 1}, {0x301, 2}, {0xE9, 3}, {0x200D, 4}, {0x20, 5}, {0x2044, 6}};
  Font font(small_font({{GFNT_TAG('G', 'P', 'O', 'S'), k_zwjgpos},
                        {GFNT_TAG('G', 'D', 'E', 'F'), k_zwjgdef}}, 30, cmap));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  ASSERT_EQ(shape(font, V{0x200D, 0xE9}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].glyph, 5u);
  EXPECT_EQ(g[1].glyph, 3u);
  EXPECT_EQ(g[1].x_offset, 0);
}

static const std::vector<uint8_t> k_morxnomark = {
       0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0xB0, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x14, 0x00, 0x00, 0x00, 0x38,
       0x00, 0x00, 0x00, 0x4C, 0x00, 0x00, 0x00, 0x54, 0x00, 0x08, 0x00, 0x01,
       0x00, 0x0E, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFF, 0xFF,
       0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x2C, 0x00, 0x08, 0x00, 0x01,
       0x00, 0x0E, 0x00, 0x09, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05,
       0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0B,
       0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E, 0x00, 0x00, 0x00, 0x08, 0x00, 0x01,
       0x00, 0x0E, 0x00, 0x0A, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05,
       0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0B,
       0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E, 0x00, 0x00};

static const std::vector<uint8_t> k_morxoob = {
       0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x03, 0x9C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03,
       0x00, 0x00, 0x01, 0x20, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x1C, 0x00, 0x00, 0x00, 0x40,
       0x00, 0x00, 0x00, 0x5C, 0x00, 0x00, 0x00, 0x88, 0x00, 0x00, 0x00, 0x94,
       0x00, 0x00, 0x00, 0xC4, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x06, 0x00, 0x05, 0x00, 0x06, 0x00, 0x06, 0x00, 0x06,
       0x00, 0x04, 0x00, 0x05, 0x00, 0x04, 0x00, 0x04, 0x00, 0x06, 0x00, 0x05,
       0x00, 0x05, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x03, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x06, 0x00, 0x06, 0x00, 0x05, 0x00, 0x05, 0x00, 0x00,
       0x00, 0x06, 0x00, 0x03, 0x00, 0x00, 0x00, 0x03, 0x00, 0x01, 0xA0, 0x00,
       0x00, 0x00, 0x00, 0x01, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0xA0, 0x00,
       0x00, 0x02, 0x00, 0x01, 0xA0, 0x00, 0x00, 0x01, 0x00, 0x01, 0xA0, 0x00,
       0x00, 0x02, 0x00, 0x01, 0xA0, 0x00, 0x00, 0x02, 0x00, 0x01, 0xA0, 0x00,
       0x00, 0x01, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0x40, 0x00, 0x00, 0x02,
       0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x02,
       0x00, 0x00, 0x00, 0x02, 0x00, 0x0D, 0x00, 0x09, 0x00, 0x0E, 0x00, 0x05,
       0x00, 0x03, 0x00, 0x03, 0x00, 0x0A, 0x00, 0x06, 0x00, 0x08, 0x00, 0x03,
       0x00, 0x0D, 0x00, 0x0D, 0x00, 0x07, 0x00, 0x0D, 0x00, 0x0C, 0x00, 0x0E,
       0x00, 0x02, 0x00, 0x0D, 0x00, 0x09, 0x00, 0x0E, 0x00, 0x04, 0x00, 0x03,
       0x00, 0x02, 0x00, 0x03, 0x00, 0x0E, 0x00, 0x0D, 0x00, 0x01, 0x00, 0x0C,
       0x00, 0x02, 0x00, 0x0D, 0x00, 0x0E, 0x00, 0x0B, 0x00, 0x03, 0x00, 0x01,
       0x00, 0x0C, 0x00, 0x08, 0x00, 0x04, 0x00, 0x0B, 0x00, 0x08, 0x00, 0x0B,
       0x00, 0x00, 0x01, 0x38, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x1C, 0x00, 0x00, 0x00, 0x40,
       0x00, 0x00, 0x00, 0x88, 0x00, 0x00, 0x00, 0x94, 0x00, 0x00, 0x00, 0xAC,
       0x00, 0x00, 0x00, 0xDC, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x04,
       0x00, 0x06, 0x00, 0x05, 0x00, 0x06, 0x00, 0x05, 0x00, 0x06, 0x00, 0x06,
       0x00, 0x05, 0x00, 0x05, 0x00, 0x04, 0x00, 0x06, 0x00, 0x06, 0x00, 0x04,
       0x00, 0x06, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x03, 0xA0, 0x00, 0x00, 0x05, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x05, 0xC0, 0x00, 0x00, 0x06, 0xC0, 0x00, 0x00, 0x02,
       0x40, 0x00, 0x00, 0x06, 0xC0, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04,
       0x80, 0x00, 0x00, 0x07, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x07, 0x00, 0x02, 0x00, 0x06, 0x00, 0x0E,
       0x00, 0x06, 0x00, 0x0A, 0x00, 0x05, 0x00, 0x06, 0x00, 0x0B, 0x00, 0x09,
       0x00, 0x0A, 0x00, 0x0C, 0x00, 0x09, 0x00, 0x06, 0x00, 0x05, 0x00, 0x0E,
       0x00, 0x0C, 0x00, 0x0E, 0x00, 0x04, 0x00, 0x01, 0x00, 0x0B, 0x00, 0x0D,
       0x00, 0x02, 0x00, 0x04, 0x00, 0x0D, 0x00, 0x02, 0x00, 0x07, 0x00, 0x07,
       0x00, 0x01, 0x00, 0x06, 0x00, 0x0D, 0x00, 0x05, 0x00, 0x07, 0x00, 0x06,
       0x00, 0x08, 0x00, 0x03, 0x00, 0x08, 0x00, 0x02, 0x00, 0x03, 0x00, 0x08,
       0x00, 0x00, 0x01, 0x34, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x1C, 0x00, 0x00, 0x00, 0x40,
       0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x90, 0x00, 0x00, 0x00, 0xA8,
       0x00, 0x00, 0x00, 0xD8, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x04,
       0x00, 0x06, 0x00, 0x06, 0x00, 0x04, 0x00, 0x05, 0x00, 0x05, 0x00, 0x06,
       0x00, 0x06, 0x00, 0x06, 0x00, 0x05, 0x00, 0x04, 0x00, 0x04, 0x00, 0x05,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x03, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x03, 0x00, 0x01, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x03, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x03,
       0x00, 0x01, 0x20, 0x00, 0x00, 0x03, 0x00, 0x00, 0xA0, 0x00, 0x00, 0x03,
       0x00, 0x02, 0xA0, 0x00, 0x00, 0x04, 0x00, 0x00, 0x20, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x02, 0x40, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00,
       0x40, 0x00, 0x00, 0x06, 0xC0, 0x00, 0x00, 0x03, 0xC0, 0x00, 0x00, 0x05,
       0x00, 0x02, 0x00, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x0D, 0x00, 0x01, 0x00, 0x09, 0x00, 0x08, 0x00, 0x0B, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x0A, 0x00, 0x09, 0x00, 0x0D, 0x00, 0x0B, 0x00, 0x0A,
       0x00, 0x09, 0x00, 0x0E, 0x00, 0x03, 0x00, 0x02, 0x00, 0x09, 0x00, 0x0A,
       0x00, 0x05, 0x00, 0x0D, 0x00, 0x02, 0x00, 0x07, 0x00, 0x05, 0x00, 0x06,
       0x00, 0x07, 0x00, 0x0D, 0x00, 0x05, 0x00, 0x08, 0x00, 0x0B, 0x00, 0x03,
       0x00, 0x01, 0x00, 0x04, 0x00, 0x01, 0x00, 0x0A, 0x00, 0x05, 0x00, 0x05,
       0x00, 0x05, 0x00, 0x06, 0x00, 0x0C, 0x00, 0x08};

TEST(ShapeMorx, AContextualEntryMarksTheFirstGlyphWhenNoMarkWasSet) {
  // An entry that names a substitution for the marked glyph with no mark ever set:
  // the glyph it acts on is the first of the run. (HarfBuzz 10.2.0.)
  Font font(small_font({{GFNT_TAG('m', 'o', 'r', 'x'), k_morxnomark}}, 30));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  ASSERT_EQ(shape(font, cps("ABA"), request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{10, 2, 1}));
}

TEST(ShapeMorx, ALigatureActionPastTheTableEndsTheActionsNotTheChain) {
  // Three ligature subtables; in the second a component is looked up for a glyph
  // that an earlier ligature deleted (id 65535), far past its table. HarfBuzz leaves
  // that action list and goes on to the third subtable, which makes the result 13.
  Font font(small_font({{GFNT_TAG('m', 'o', 'r', 'x'), k_morxoob}}, 30));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  ASSERT_EQ(shape(font, cps("BC"), request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{13}));
}

static const std::vector<uint8_t> k_crosskerx = {
       0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x24,
       0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x24,
       0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x24,
       0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x00};

static const std::vector<uint8_t> k_crosskern = {
       0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x14, 0x00, 0x05, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x0A,
       0x00, 0x00, 0x00, 0x14, 0x00, 0x05, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x00, 0x00, 0x14,
       0x00, 0x05, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02,
       0x00, 0x03, 0x00, 0x04};

TEST(ShapeKerx, CrossStreamSubtablesSetEachGlyphsShiftAndTheLastOneToHaveAPairWins) {
  // Three cross-stream subtables over ABC: (A,B) is 10 in the first and 3 in the
  // second, (B,C) is 4 in the third. B keeps the 3; C hangs from B and is 4 above it.
  // The same bytes as a legacy `kern` table with the cross-stream flag give the same.
  // (HarfBuzz 10.2.0.)
  Font kerx(small_font({{GFNT_TAG('k', 'e', 'r', 'x'), k_crosskerx}}, 30));
  Font kern(small_font({{GFNT_TAG('k', 'e', 'r', 'n'), k_crosskern}}, 30));
  Glyphs g;
  Request request;

  ASSERT_EQ(kerx.result, GFNT_OK);
  ASSERT_EQ(kern.result, GFNT_OK);
  ASSERT_EQ(shape(kerx, cps("ABC"), request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(g[0].y_offset, 0);
  EXPECT_EQ(g[1].y_offset, 3);
  EXPECT_EQ(g[2].y_offset, 7);
  ASSERT_EQ(shape(kern, cps("ABC"), request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(g[0].y_offset, 0);
  EXPECT_EQ(g[1].y_offset, 3);
  EXPECT_EQ(g[2].y_offset, 7);
}

static const std::vector<uint8_t> k_crossstate = {
       0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x68,
       0x40, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05,
       0x00, 0x00, 0x00, 0x14, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x00, 0x4C,
       0x00, 0x00, 0x00, 0x54, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0B, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x68, 0x40, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x14,
       0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x00, 0x4C, 0x00, 0x00, 0x00, 0x54,
       0x00, 0x08, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

TEST(ShapeKerx, ShiftsOfCrossStreamStateSubtablesAddUpBeforeTheyAreHung) {
  // Two state-table cross-stream subtables, each giving every glyph a shift (10 and
  // 6). The glyphs hang from one another once, at the end: 16, 32, 48, and not the
  // sums of sums an add-up after each subtable would give. (HarfBuzz 10.2.0.)
  Font font(small_font({{GFNT_TAG('k', 'e', 'r', 'x'), k_crossstate}}, 30));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  ASSERT_EQ(shape(font, cps("ABC"), request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(g[0].y_offset, 16);
  EXPECT_EQ(g[1].y_offset, 32);
  EXPECT_EQ(g[2].y_offset, 48);
}

static const std::vector<uint8_t> k_morxrange1 = {
       0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0xB0, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0xFF, 0xFF, 0xFF, 0xFF,
       0x00, 0x01, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFD,
       0x00, 0x00, 0x00, 0x88, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02,
       0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x14, 0x00, 0x00, 0x00, 0x38,
       0x00, 0x00, 0x00, 0x4C, 0x00, 0x00, 0x00, 0x54, 0x00, 0x08, 0x00, 0x01,
       0x00, 0x0E, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x04, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x09,
       0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05, 0x00, 0x06, 0x00, 0x07,
       0x00, 0x08, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0C, 0x00, 0x0D,
       0x00, 0x0E, 0x00, 0x00};

static const std::vector<uint8_t> k_morxrange2 = {
       0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x00, 0x00, 0xAC, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0xFF, 0xFF, 0xFF, 0xFF,
       0x00, 0x00, 0x00, 0x90, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02,
       0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x14, 0x00, 0x00, 0x00, 0x38,
       0x00, 0x00, 0x00, 0x4C, 0x00, 0x00, 0x00, 0x5C, 0x00, 0x08, 0x00, 0x01,
       0x00, 0x0E, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04,
       0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
       0x00, 0x01, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04,
       0x00, 0x08, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x09, 0x00, 0x02, 0x00, 0x03,
       0x00, 0x04, 0x00, 0x05, 0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00, 0x09,
       0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E, 0x00, 0x00};

static const std::vector<uint8_t> k_morxfeat = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0x44, 0x80, 0x00, 0x00, 0x00,
       0x00, 0x0B, 0x00, 0x02, 0x00, 0x00, 0x00, 0x54, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x25, 0x00, 0x02, 0x00, 0x00, 0x00, 0x5C, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00,
       0x00, 0x03, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00,
       0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x00};

TEST(ShapeMorx, AMachineSkipsTheGlyphsOutsideTheRangeOfAFeatureAndStartsOverAfterThem) {
  // A contextual subtable that only the feature `liga` turns on, asked for over a
  // range of the run: the glyphs outside it are passed over, and the machine begins
  // again in the start state after each. In the first font every glyph is
  // substituted; in the second only a glyph that follows another one the machine
  // took, so a range that starts at the second glyph does not substitute it.
  // (HarfBuzz 10.2.0.)
  Font every(small_font({{GFNT_TAG('m', 'o', 'r', 'x'), k_morxrange1},
                         {GFNT_TAG('f', 'e', 'a', 't'), k_morxfeat}}, 30));
  Font after(small_font({{GFNT_TAG('m', 'o', 'r', 'x'), k_morxrange2},
                         {GFNT_TAG('f', 'e', 'a', 't'), k_morxfeat}}, 30));
  Glyphs g;
  Request request;

  ASSERT_EQ(every.result, GFNT_OK);
  ASSERT_EQ(after.result, GFNT_OK);
  request.features = "liga[1:3]";
  ASSERT_EQ(shape(every, cps("AAAAA"), request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{1, 9, 9, 1, 1}));
  ASSERT_EQ(shape(after, cps("AAAAA"), request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{1, 1, 9, 1, 1}));
}

TEST(Shape, ADefaultIgnorableWithNoGlyphGivesItsClusterToTheGlyphAfterItInDrawingOrder) {
  // ALEF, ZWNJ, BEH in a font with no glyph for the ZWNJ and none for the space: the
  // ZWNJ is taken out and the BEH, which is drawn before the ALEF, takes its cluster
  // (HarfBuzz 10.2.0: BEH 1, ALEF 0). In a left-to-right run it is the glyph before
  // that takes it: a ZWSP then A-DOT-BELOW, whose ZWSP goes to the A and its mark
  // together.
  Font arab(small_font({}, 30, {{0x627, 1}, {0x628, 2}}));
  Font latn(small_font({}, 30, {{0x61, 1}, {0x323, 2}, {0x1EA1, 0}}));
  Glyphs g;
  Request request;

  request.script = "arab";
  request.rtl = true;
  ASSERT_EQ(shape(arab, V{0x627, 0x200C, 0x628}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].glyph, 2u);
  EXPECT_EQ(g[0].cluster, 1u);
  EXPECT_EQ(g[1].glyph, 1u);
  EXPECT_EQ(g[1].cluster, 0u);
  request = Request();
  ASSERT_EQ(shape(latn, V{0x200B, 0x1EA1}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].cluster, 0u);
  EXPECT_EQ(g[1].cluster, 0u);
}

static const std::vector<uint8_t> k_reqfirst = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x34, 0x00, 0x4E, 0x00, 0x02,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x0E, 0x6C, 0x61, 0x74, 0x6E, 0x00, 0x1C,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x72, 0x76, 0x72, 0x6E, 0x00, 0x0E,
       0x7A, 0x7A, 0x7A, 0x7A, 0x00, 0x14, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x06, 0x00, 0x1C,
       0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x08,
       0x00, 0x01, 0x00, 0x03, 0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 0x00, 0x01,
       0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x08, 0x00, 0x01,
       0x00, 0x02, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01};

static const std::vector<uint8_t> k_reqsecond = {
       0x00, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x30, 0x00, 0x4A, 0x00, 0x02,
       0x44, 0x46, 0x4C, 0x54, 0x00, 0x0E, 0x6C, 0x61, 0x74, 0x6E, 0x00, 0x1A,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x02, 0x63, 0x63, 0x6D, 0x70, 0x00, 0x0E, 0x6C, 0x69, 0x67, 0x61,
       0x00, 0x14, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x02, 0x00, 0x06, 0x00, 0x1C, 0x00, 0x01, 0x00, 0x00,
       0x00, 0x01, 0x00, 0x08, 0x00, 0x02, 0x00, 0x08, 0x00, 0x01, 0x00, 0x02,
       0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
       0x00, 0x08, 0x00, 0x02, 0x00, 0x08, 0x00, 0x01, 0x00, 0x03, 0x00, 0x01,
       0x00, 0x01, 0x00, 0x02};

TEST(Shape, ARequiredFeatureRunsInTheStageOfTheRequestedFeatureOfItsTag) {
  // The language system requires a feature. If a feature of the same tag is asked
  // for by default, the required one's lookups go in that feature's stage, listed by
  // the language system or not; with none, they go in the first stage, with `rvrn`,
  // in lookup order. (HarfBuzz 10.2.0 for both fonts.)
  Font first(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_reqfirst}}, 30));
  Font second(small_font({{GFNT_TAG('G', 'S', 'U', 'B'), k_reqsecond}}, 30));
  Glyphs g;
  Request request;

  ASSERT_EQ(first.result, GFNT_OK);
  ASSERT_EQ(second.result, GFNT_OK);
  ASSERT_EQ(shape(first, cps("A"), request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2}));
  ASSERT_EQ(shape(second, cps("A"), request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3}));
}

TEST(ShapeHebrew, AMetegAfterAPatahAndAShevaTradesPlacesWithTheSheva) {
  // DALET, SHEVA, PATAH, METEG: sorted by class the marks come out patah, sheva,
  // meteg, and then the last two are swapped, so the logical order is patah, meteg,
  // sheva; drawn right to left that is sheva, meteg, patah, dalet.
  // (HarfBuzz 10.2.0.)
  Font font(small_font({}, 30, {{0x5D3, 1}, {0x5B0, 2}, {0x5B7, 3}, {0x5BD, 4}}));
  Glyphs g;
  Request request;

  request.script = "hebr";
  request.rtl = true;
  ASSERT_EQ(shape(font, V{0x5D3, 0x5B0, 0x5B7, 0x5BD}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 4, 3, 1}));
}

TEST(ShapeHebrew, MarksADecompositionMadeAreSortedOnlyWhenTheTextHasAMarkAfterItsFirstCharacter) {
  // U+FB2C is shin, dagesh, shin dot. HarfBuzz sorts typed marks (shin dot before
  // dagesh) but leaves the pair a decomposition made as it came, unless the text has
  // a mark after its first character. Drawn right to left the glyphs come out
  // reversed. (HarfBuzz 10.2.0.)
  Font font(small_font({}, 30, {{0x5E9, 1}, {0x5BC, 2}, {0x5C1, 3}, {0x5B7, 4}}));
  Glyphs g;
  Request request;

  request.script = "hebr";
  request.rtl = true;
  ASSERT_EQ(shape(font, V{0xFB2C}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 2, 1}));
  ASSERT_EQ(shape(font, V{0x5E9, 0x5BC, 0x5C1}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 3, 1}));
  ASSERT_EQ(shape(font, V{0xFB2C, 0x5B7}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{4, 2, 3, 1}));
  // A mark in front of the letter is the text's first character, not one after it.
  ASSERT_EQ(shape(font, V{0x5B7, 0xFB2C}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 2, 1, 4}));
}

TEST(ShapeArabic, TheUnicode14ModifierMarksGoAheadOfTheOtherMarks) {
  // U+08CB is a modifier mark like the hamza: it goes ahead of a fatha typed
  // before it; U+08CC is not one. (HarfBuzz 10.2.0.)
  Font font(small_font({}, 30, {{0x64B, 2}, {0x8CB, 3}, {0x8CC, 4}}));
  Glyphs g;
  Request request;

  request.script = "arab";
  request.rtl = true;
  ASSERT_EQ(shape(font, V{0x64B, 0x8CB}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 3}));
  ASSERT_EQ(shape(font, V{0x64B, 0x8CC}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{4, 2}));
}

TEST(ShapeArabic, TheFallbackJoinsAShaddaToEveryVowelButTheKasratan) {
  // A font with no layout gets the shadda-with-vowel forms from its cmap, except
  // U+FC5F (shadda with kasratan), which HarfBuzz 10.2.0 never uses.
  Font font(small_font({}, 30,
      {{0x651, 2}, {0x64D, 3}, {0x64E, 4}, {0xFC5F, 5}, {0xFC60, 6}}));
  Glyphs g;
  Request request;

  request.script = "arab";
  request.rtl = true;
  ASSERT_EQ(shape(font, V{0x651, 0x64E}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{6}));
  ASSERT_EQ(shape(font, V{0x651, 0x64D}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 2}));
}

TEST(ShapeIndic, AGurmukhiVowelSignIIAfterABinduAfterAViramaGetsACircle) {
  // KA, VIRAMA, BINDU, VOWEL SIGN II: the virama ended the syllable, so the bindu
  // stands alone and the vowel sign has no base. Without the virama the bindu
  // belongs to the syllable and the sign follows it with no circle. (HarfBuzz 10.2.0.)
  Font font(small_font({}, 30,
      {{0xA15, 1}, {0xA4D, 2}, {0xA02, 3}, {0xA40, 4}, {0x25CC, 5}}));
  Glyphs g;
  Request request;

  request.script = "guru";
  ASSERT_EQ(shape(font, V{0xA15, 0xA4D, 0xA02, 0xA40}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{1, 2, 3, 5, 4}));
  ASSERT_EQ(shape(font, V{0xA15, 0xA02, 0xA40}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{1, 3, 4}));
}

TEST(ShapeVertical, TheIndicShaperIsAsKindToVerticalTextAsToHorizontal) {
  // A Devanagari mark keeps its place in the line in vertical text: the shaper that
  // would leave it its advance horizontally leaves it its advance here too, where
  // the default shaper would take it away. (HarfBuzz 10.2.0.)
  Font font(small_font({}, 30, {{0x915, 1}, {0x952, 2}}));
  Glyphs g;
  Request request;

  ASSERT_EQ(font.result, GFNT_OK);
  request.script = "dev2";
  request.vertical = GFNT_DIRECTION_TTB;
  ASSERT_EQ(shape(font, V{0x915, 0x952}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].y_advance, -1000);
  EXPECT_EQ(g[1].y_advance, -1000);
}

// --- Apple's mort ------------------------------------------------------------------
//
// The older 16-bit form of morx. The tables are built byte for byte, and every
// expected value is what HarfBuzz 10.2.0 gives for the same bytes.

namespace {

Bytes mort_font(const Bytes & mort) {
  return small_font({{GFNT_TAG('m', 'o', 'r', 't'), mort}}, 40);
}

}  // namespace

TEST(ShapeMort, ANoncontextualSubtableMapsGlyphToGlyph) {
  Bytes font = mort_font(Bytes {
    0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x01, 0x00, 0x12, 0x00, 0x04,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x05, 0x00, 0x03, 0x00, 0x09,
    0x00, 0x09, 0x00, 0x09});
  EXPECT_EQ(morx_run(font, "ABCDE"), (P{{1, 0}, {2, 1}, {3, 2}, {4, 3}, {9, 4}}));
}

TEST(ShapeMort, AFontWithAGsubTooHasItsMortDoHorizontalTextAndItsGsubVerticalText) {
  // The same noncontextual mort as above, and a GSUB with `liga` that would add one
  // to glyph 5. Horizontally the mort does the substitution and E becomes glyph 9;
  // vertically the mort is left alone for the GSUB, whose `liga` is not a feature
  // of vertical text, so E stays. (HarfBuzz 10.2.0.)
  Bytes mort = Bytes {
    0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x01, 0x00, 0x12, 0x00, 0x04,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x05, 0x00, 0x03, 0x00, 0x09,
    0x00, 0x09, 0x00, 0x09};
  Font font(small_font({{GFNT_TAG('m', 'o', 'r', 't'), mort},
      {kGSUB, layout_table("latn", -1, {{"liga", {0}}},
          {{1, 0, single_delta({5}, 1)}})}}, 40));
  ASSERT_EQ(font.result, GFNT_OK);
  Request request;
  Glyphs g;

  ASSERT_EQ(shape(font, cps("ABCDE"), request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 5u);
  EXPECT_EQ(g[4].glyph, 9u);
  request.vertical = GFNT_DIRECTION_TTB;
  ASSERT_EQ(shape(font, cps("ABCDE"), request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 5u);
  EXPECT_EQ(g[4].glyph, 5u);
}

TEST(ShapeMort, AContextualSubtableSubstitutesAtAMarkThatWasNeverSet) {
  // Offsets count words from the start of the state table, and the glyph is added
  // to them. An A substitutes the glyph at the mark, the first one, though no
  // entry set it; a substitution made at the end of the text needs a mark.
  Bytes table = Bytes {
    0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0xD0, 0x00, 0x00, 0x00, 0x01, 0x00, 0xC2, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x06, 0x00, 0x0A, 0x00, 0x10, 0x00, 0x1C,
    0x00, 0x3C, 0x00, 0x01, 0x00, 0x02, 0x04, 0x05, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x10, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x16, 0x00, 0x00, 0x00, 0x3B, 0xFF, 0xFF,
    0x00, 0x10, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x45, 0x00, 0x10, 0x00, 0x00,
    0xFF, 0xFF, 0x00, 0x45};
  for (uint32_t g = 0; g < 64; g++) {
    gfnttest::put_u16(table, g < 2 ? 0 : static_cast<uint16_t>(g));
  }
  Bytes font = mort_font(table);
  EXPECT_EQ(morx_run(font, "BA"), (P{{31, 0}, {1, 1}}));
  EXPECT_EQ(morx_run(font, "AB"), (P{{30, 0}, {41, 1}}));
  EXPECT_EQ(morx_run(font, "A"), (P{{30, 0}}));
  EXPECT_EQ(morx_run(font, "B"), (P{{2, 0}}));
}

TEST(ShapeMort, ALigatureSumIsNotClearedBetweenStores) {
  // Two B's wait on the stack and an A runs a storing action then the last one:
  // the second store adds to the first one's sum.
  Bytes font = mort_font(Bytes {
    0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x6C, 0x00, 0x00, 0x00, 0x01, 0x00, 0x5E, 0x00, 0x02,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x06, 0x00, 0x0E, 0x00, 0x14, 0x00, 0x26,
    0x00, 0x36, 0x00, 0x3E, 0x00, 0x4E, 0x00, 0x01, 0x00, 0x02, 0x04, 0x05,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x02, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x14, 0x00, 0x00, 0x00, 0x1A,
    0x80, 0x00, 0x00, 0x14, 0x00, 0x36, 0x00, 0x14, 0x00, 0x00, 0x40, 0x00,
    0x00, 0x1F, 0x80, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x52,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x14,
    0x00, 0x15, 0x00, 0x16, 0x00, 0x17, 0x00, 0x18});
  EXPECT_EQ(morx_run(font, "BBA"), (P{{23, 0}, {1, 2}}));
  EXPECT_EQ(morx_run(font, "BA"), (P{{22, 0}, {1, 1}}));
}

TEST(ShapeMort, AnInsertionListIsAtTwiceItsOffsetPlusOne) {
  Bytes font = mort_font(Bytes {
    0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x3E, 0x00, 0x00, 0x00, 0x01, 0x00, 0x30, 0x00, 0x05,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x05, 0x00, 0x08, 0x00, 0x0E, 0x00, 0x14,
    0x00, 0x01, 0x00, 0x01, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00,
    0x00, 0x0E, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x0E, 0x00, 0x40,
    0x00, 0x12, 0xFF, 0xFF, 0x00, 0x00, 0x1E, 0x00, 0x1F, 0x00});
  EXPECT_EQ(morx_run(font, "AB"), (P{{1, 0}, {30, 0}, {31, 0}, {2, 1}}));
}

TEST(ShapeMort, ASubstitutionAtADeletedMarkedGlyphDoesNotEndTheChain) {
  // A noncontextual subtable deletes the A. The contextual one marks the deleted
  // glyph and, at the B, substitutes at the mark, which lies outside its table
  // (a deleted glyph is index 0xFFFF), and at the B itself, which it does make.
  // HarfBuzz 10.2.0 goes on and gives glyph 23.
  Bytes font = mort_font(Bytes {
    0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0xB4, 0x00, 0x00, 0x00, 0x02, 0x00, 0x2A, 0x00, 0x04,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x00, 0x0E, 0xFF, 0xFF,
    0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05, 0x00, 0x06, 0x00, 0x07,
    0x00, 0x08, 0x00, 0x09, 0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0C, 0x00, 0x0D,
    0x00, 0x0E, 0x00, 0x7E, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x05,
    0x00, 0x0A, 0x00, 0x1C, 0x00, 0x22, 0x00, 0x3A, 0x00, 0x01, 0x00, 0x0E,
    0x01, 0x04, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x1C, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x1C, 0x80, 0x00, 0x00, 0x1D, 0xFF, 0xFF,
    0x00, 0x1C, 0x00, 0x00, 0x00, 0x1D, 0x00, 0x2C, 0x00, 0x00, 0x00, 0x14,
    0x00, 0x15, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x16, 0x00, 0x17, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00});
  EXPECT_EQ(morx_run(font, "AB"), (P{{23, 0}}));
}

TEST(ShapeMort, ALigatureActionBeforeTheTableDoesNotEndTheChain) {
  // The only entry of a ligature subtable points at an action before its action
  // table; HarfBuzz does nothing for it and the next subtable still runs.
  Bytes font = mort_font(Bytes {
    0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00, 0x02, 0x00, 0x42, 0x00, 0x02,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x05, 0x00, 0x0E, 0x00, 0x20, 0x00, 0x26,
    0x00, 0x2E, 0x00, 0x32, 0x00, 0x36, 0x00, 0x01, 0x00, 0x0E, 0x04, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x20, 0x80, 0x04, 0x00, 0x20,
    0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x2A, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x08,
    0x00, 0x01, 0x00, 0x0E, 0x00, 0x14, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04,
    0x00, 0x05, 0x00, 0x06, 0x00, 0x07, 0x00, 0x08, 0x00, 0x09, 0x00, 0x0A,
    0x00, 0x0B, 0x00, 0x0C, 0x00, 0x0D, 0x00, 0x0E});
  EXPECT_EQ(morx_run(font, "A"), (P{{20, 0}}));
}

// ---- Bidirectional text ----

namespace {

/** What one letter of a bidi test font is drawn as: A-D are glyphs 1-4, Hebrew
 * alef, bet and gimel are glyphs 20, 21 and 22, and a space is 30. */
Bytes bidi_font() {
  return small_font({}, 40,
      {{0x05D0, 20}, {0x05D1, 21}, {0x05D2, 22}, {0x0020, 30}, {'(', 31},
          {')', 32}});
}

std::vector<Placed> bidi_run(const Bytes & font_bytes,
    const std::u32string & text, GFNT_BidiDirection paragraph) {
  Font font(font_bytes);
  EXPECT_EQ(font.result, GFNT_OK);
  std::vector<uint32_t> text_cps(text.begin(), text.end());
  const GFNT_Face * faces[1] = {font.face};
  GFNT_FaceRuns runs;
  memset(&runs, 0, sizeof runs);
  EXPECT_EQ(gfnt_faces_shape_bidi(faces, 1, text_cps.data(), text_cps.size(),
                paragraph, nullptr, nullptr, &runs, nullptr),
      GFNT_OK);
  std::vector<Placed> out;
  for (size_t r = 0; r < runs.count; r++) {
    for (size_t g = 0; g < runs.runs[r].run.count; g++) {
      out.push_back({runs.runs[r].run.glyphs[g].glyph,
          runs.runs[r].run.glyphs[g].cluster});
    }
  }
  gfnt_face_runs_free(&runs);
  return out;
}

}  // namespace

TEST(ShapeBidi, ARightToLeftRunInsideLeftToRightTextIsReversedInPlace) {
  // "AB " then alef bet gimel then " CD": the Hebrew reads from the right.
  Bytes font = bidi_font();
  EXPECT_EQ(bidi_run(font, U"AB \u05D0\u05D1\u05D2 CD", GFNT_BIDI_LTR),
      (P{{1, 0}, {2, 1}, {30, 2}, {22, 5}, {21, 4}, {20, 3}, {30, 6}, {3, 7},
          {4, 8}}));
}

TEST(ShapeBidi, ARightToLeftParagraphPutsItsFirstRunOnTheRight) {
  // Alef bet, a space, then AB: in a right-to-left paragraph the Latin sits to the
  // left of the Hebrew, and the space between the two follows the paragraph.
  Bytes font = bidi_font();
  EXPECT_EQ(bidi_run(font, U"\u05D0\u05D1 AB", GFNT_BIDI_RTL),
      (P{{1, 3}, {2, 4}, {30, 2}, {21, 1}, {20, 0}}));
  // With no direction given the first strong character decides: here, the same.
  EXPECT_EQ(bidi_run(font, U"\u05D0\u05D1 AB", GFNT_BIDI_AUTO),
      (P{{1, 3}, {2, 4}, {30, 2}, {21, 1}, {20, 0}}));
  // And plain Latin in an automatic paragraph stays left to right.
  EXPECT_EQ(bidi_run(font, U"AB", GFNT_BIDI_AUTO), (P{{1, 0}, {2, 1}}));
}

TEST(ShapeBidi, ABracketPairIsMirroredWithTheRunItIsIn) {
  // In a right-to-left paragraph the parentheses around AB are on its level and
  // drawn as each other's mirror image: the glyph of ")" stands left of AB and
  // that of "(" right of it, and AB itself, one level deeper, reads left to right.
  Bytes font = bidi_font();
  EXPECT_EQ(bidi_run(font, U"\u05D0 (AB) \u05D1", GFNT_BIDI_RTL),
      (P{{21, 7}, {30, 6}, {31, 5}, {1, 3}, {2, 4}, {32, 2}, {30, 1}, {20, 0}}));
}

// ---- Font fallback ----

namespace {

struct Faces {
  std::vector<std::unique_ptr<Font>> fonts;
  std::vector<const GFNT_Face *> faces;
  void add(std::vector<uint8_t> bytes) {
    fonts.push_back(std::make_unique<Font>(std::move(bytes)));
    EXPECT_EQ(fonts.back()->result, GFNT_OK);
    faces.push_back(fonts.back()->face);
  }
};

}  // namespace

// A space the first face does not map, which the shaper sets with its U+0020, and the no-break hyphen with its U+2010.
TEST(ShapeFallback, AFaceKeepsWhatTheShaperSetsInPlaceOfACharacterItLacks) {
  Faces f;
  f.add(small_font({}, 8, {{'A', 1}, {0x20, 2}, {0x2010, 3}}));
  f.add(small_font({}, 8, {{'A', 4}, {0xA0, 5}, {0x2003, 6}, {0x2011, 7}}));
  for (const uint32_t c : {0xA0u, 0x2003u, 0x2011u}) {
    SCOPED_TRACE(c);
    const std::vector<uint32_t> text = {'A', c, 'A'};
    GFNT_FaceRuns out{};
    ASSERT_EQ(gfnt_faces_shape(f.faces.data(), 2, text.data(), text.size(), nullptr, nullptr, &out, nullptr), GFNT_OK);
    ASSERT_EQ(out.count, 1u);
    EXPECT_EQ(out.runs[0].face, 0u);
    ASSERT_EQ(out.runs[0].run.count, 3u);
    EXPECT_EQ(out.runs[0].run.glyphs[1].glyph, c == 0x2011 ? 3u : 2u);
    gfnt_face_runs_free(&out);
  }
}

TEST(ShapeFallback, EachCharacterGoesToTheFirstFaceThatHasIt) {
  Faces f;
  f.add(small_font({}, 4));  // A B C
  f.add(small_font({}, 8));  // A to G
  std::vector<uint32_t> text = cps("ABEC");
  GFNT_FaceRuns out{};
  ASSERT_EQ(gfnt_faces_shape(f.faces.data(), f.faces.size(), text.data(),
                text.size(), nullptr, nullptr, &out, nullptr), GFNT_OK);
  ASSERT_EQ(out.count, 3u);
  EXPECT_EQ(out.runs[0].face, 0u);
  EXPECT_EQ(out.runs[0].length, 2u);
  EXPECT_EQ(out.runs[1].face, 1u);
  EXPECT_EQ(out.runs[1].start, 2u);
  EXPECT_EQ(out.runs[1].run.glyphs[0].cluster, 2u);  // a cluster of the whole text
  EXPECT_EQ(out.runs[2].face, 0u);
  EXPECT_EQ(out.runs[2].run.glyphs[0].cluster, 3u);
  gfnt_face_runs_free(&out);
}

TEST(ShapeFallback, AClusterStaysInOneFaceWhenOneHasAllOfIt) {
  Faces f;
  f.add(small_font({}, 3));                 // A B
  f.add(small_font({}, 2, {{0x301, 1}}));   // A and the acute
  std::vector<uint32_t> text = {'A', 0x301};
  GFNT_FaceRuns out{};
  ASSERT_EQ(gfnt_faces_shape(f.faces.data(), 2, text.data(), 2, nullptr, nullptr,
                &out, nullptr), GFNT_OK);
  ASSERT_EQ(out.count, 1u);
  EXPECT_EQ(out.runs[0].face, 1u);
  gfnt_face_runs_free(&out);
}

TEST(ShapeFallback, AFaceHasAClusterWhenItHasTheCharacterItComposesTo) {
  Faces f;
  f.add(small_font({}, 6, {{0xC0, 4}, {0x1EA6, 5}}));          // A to E, and A with a grave and with a circumflex and a grave
  f.add(small_font({}, 6, {{0x300, 3}, {0x302, 4}, {0x316, 5}}));   // A to E and the three marks
  const struct {
    std::vector<uint32_t> text;
    size_t face, glyphs;
  } cases[] = {
      {{'A', 0x300}, 0, 1},
      {{'A', 0x302, 0x300}, 0, 1},
      {{'A', 0x302}, 1, 2},          // the first face has not this one
      {{'B', 0x300}, 1, 2},          // no such character
      {{'A', 0x300, 0x316}, 1, 3},   // and the first has not the mark that is left
  };
  for (const auto & c : cases) {
    GFNT_FaceRuns out{};
    ASSERT_EQ(gfnt_faces_shape(f.faces.data(), 2, c.text.data(), c.text.size(), nullptr, nullptr, &out, nullptr), GFNT_OK);
    ASSERT_EQ(out.count, 1u);
    EXPECT_EQ(out.runs[0].face, c.face);
    EXPECT_EQ(out.runs[0].length, c.text.size());
    EXPECT_EQ(out.runs[0].run.count, c.glyphs);
    gfnt_face_runs_free(&out);
  }
}

TEST(ShapeFallback, ABreakStaysInTheFaceOfTheTextBeforeIt) {
  // It draws nothing, so the face that happens to map it must not be in the line for it.
  Faces f;
  f.add(small_font({}, 3));                                 // A B
  f.add(small_font({}, 8, {{0x85, 1}, {0x2028, 1}}));       // A to G and two breaks
  std::vector<uint32_t> text = {'A', 0x85, 'B', 0x2028};
  GFNT_FaceRuns out{};
  ASSERT_EQ(gfnt_faces_shape(f.faces.data(), 2, text.data(), text.size(), nullptr, nullptr, &out, nullptr), GFNT_OK);
  ASSERT_EQ(out.count, 1u);
  EXPECT_EQ(out.runs[0].face, 0u);
  gfnt_face_runs_free(&out);
  text = {'E', 0x2028, 'A'};
  ASSERT_EQ(gfnt_faces_shape(f.faces.data(), 2, text.data(), text.size(), nullptr, nullptr, &out, nullptr), GFNT_OK);
  ASSERT_EQ(out.count, 2u);
  EXPECT_EQ(out.runs[0].face, 1u);
  EXPECT_EQ(out.runs[0].length, 2u);
  gfnt_face_runs_free(&out);
}

TEST(ShapeFallback, AMarkTheBaseFaceLacksIsBorrowedAndCentredOverTheBase) {
  Faces f;
  f.add(small_font({}, 3));                 // A B
  f.add(small_font({}, 2, {{0x301, 1}}));   // A and the acute; no B
  std::vector<uint32_t> text = {'B', 0x301};
  GFNT_FaceRuns out{};
  ASSERT_EQ(gfnt_faces_shape(f.faces.data(), 2, text.data(), 2, nullptr, nullptr,
                &out, nullptr), GFNT_OK);
  ASSERT_EQ(out.count, 2u);
  EXPECT_EQ(out.runs[0].face, 0u);
  EXPECT_EQ(out.runs[1].face, 1u);
  const GFNT_ShapedGlyph & mark = out.runs[1].run.glyphs[0];
  EXPECT_EQ(mark.cluster, 1u);
  EXPECT_EQ(mark.x_advance, 0);
  // Half the base's advance back; the font has no outlines, so the mark's ink is
  // taken to be centred on its origin.
  EXPECT_EQ(mark.x_offset, -250);
  gfnt_face_runs_free(&out);
}

TEST(ShapeFallback, ARightToLeftTextComesBackLastStretchFirst) {
  Faces f;
  f.add(small_font({}, 4));
  f.add(small_font({}, 8));
  std::vector<uint32_t> text = cps("ABE");
  GFNT_ShapeOptions o{};
  o.direction = GFNT_DIRECTION_RTL;
  GFNT_FaceRuns out{};
  ASSERT_EQ(gfnt_faces_shape(f.faces.data(), 2, text.data(), 3, &o, nullptr,
                &out, nullptr), GFNT_OK);
  ASSERT_EQ(out.count, 2u);
  EXPECT_EQ(out.runs[0].start, 2u);
  EXPECT_EQ(out.runs[1].start, 0u);
  gfnt_face_runs_free(&out);
}

TEST(ShapeFallback, EachFaceTakesItsOwnFeaturesWhenTheListGivesThem) {
  // Face 0 has only "A"; the lowercase letters go to layout-gsub, whose `salt` has alternates of "a".
  Faces f;
  f.add(small_font({}, 2));
  f.fonts.push_back(std::make_unique<Font>("layout-gsub.ttf"));
  ASSERT_EQ(f.fonts.back()->result, GFNT_OK);
  f.faces.push_back(f.fonts.back()->face);
  const uint32_t salt = GFNT_TAG('s', 'a', 'l', 't');
  auto glyphs = [&](const std::vector<uint32_t> & text, const GFNT_ShapeOptions & o, bool bidi) {
    GFNT_FaceRuns out{};
    EXPECT_EQ(bidi ? gfnt_faces_shape_bidi(f.faces.data(), 2, text.data(), text.size(), GFNT_BIDI_LTR, &o,
                       nullptr, &out, nullptr)
                   : gfnt_faces_shape(f.faces.data(), 2, text.data(), text.size(), &o, nullptr, &out, nullptr),
        GFNT_OK);
    V got;
    for (size_t r = 0; r < out.count; r++) {
      for (size_t g = 0; g < out.runs[r].run.count; g++) {
        if (out.runs[r].face == 1) got.push_back(out.runs[r].run.glyphs[g].glyph);
      }
    }
    gfnt_face_runs_free(&out);
    return got;
  };
  const GFNT_ShapeFeature third[1] = {{salt, 3, 0, GFNT_SHAPE_END}};
  const GFNT_ShapeFeature second[1] = {{salt, 2, 0, GFNT_SHAPE_END}};
  const GFNT_ShapeFeature * lists[2] = {third, second};
  const size_t counts[2] = {1, 1};
  GFNT_ShapeOptions o{};
  o.features = third;     // given per face, the list's features are not used
  o.feature_count = 1;
  o.face_features = lists;
  o.face_feature_counts = counts;
  EXPECT_EQ(glyphs(cps("Aa"), o, false), (V{kAAlt2})) << "the second face's own list, not the first's";

  const GFNT_ShapeFeature * none[2] = {third, nullptr};
  const size_t none_counts[2] = {1, 0};
  o.face_features = none;
  o.face_feature_counts = none_counts;
  EXPECT_EQ(glyphs(cps("Aa"), o, false), (V{kA})) << "a face with an empty list has no features";

  // A range is into the whole text, a level run's text beginning where it does: only the last "a" of
  // "a", alef, "a" is in it.
  const GFNT_ShapeFeature last[1] = {{salt, 2, 2, 3}};
  const GFNT_ShapeFeature * ranged[2] = {nullptr, last};
  const size_t ranged_counts[2] = {0, 1};
  o.face_features = ranged;
  o.face_feature_counts = ranged_counts;
  const std::vector<uint32_t> mixed = {'a', 0x5D0, 'a'};
  EXPECT_EQ(glyphs(mixed, o, false), (V{kA, kAAlt2}));
  EXPECT_EQ(glyphs(mixed, o, true), (V{kA, kAAlt2}));

  GFNT_FaceRuns out{};
  const std::vector<uint32_t> text = cps("Aa");
  o.face_feature_counts = nullptr;
  EXPECT_EQ(gfnt_faces_shape(f.faces.data(), 2, text.data(), 2, &o, nullptr, &out, nullptr), GFNT_ERR_INVALID);
  o.face_features = none;
  const size_t wrong[2] = {1, 1};
  o.face_feature_counts = wrong;
  EXPECT_EQ(gfnt_faces_shape(f.faces.data(), 2, text.data(), 2, &o, nullptr, &out, nullptr), GFNT_ERR_INVALID);
}

TEST(ShapeFallback, EachFaceIsShapedAtItsOwnLocationWhenTheListGivesOne) {
  // The first face has only "A", so "B" goes to the second, a variable face whose feature variations turn
  // B into glyph 5 at wght=900 and leave it glyph 3 at its default. A location for the whole list moves it;
  // one per face moves it only when the location is the second face's.
  Faces f;
  f.add(small_font({}, 2));  // A
  f.fonts.push_back(std::make_unique<Font>("variable-featurevars.ttf"));
  ASSERT_EQ(f.fonts.back()->result, GFNT_OK);
  f.faces.push_back(f.fonts.back()->face);
  std::vector<GFNT_F2Dot14> heavy = normalised_location(f.faces[1], "wght=900");
  GFNT_Variation at900{heavy.data(), heavy.size(), GFNT_DELTA_ROUND_HALF_UP};
  std::vector<uint32_t> text = cps("AB");
  auto b_glyph = [&](const GFNT_ShapeOptions & o) {
    GFNT_FaceRuns out{};
    EXPECT_EQ(gfnt_faces_shape(f.faces.data(), 2, text.data(), 2, &o, nullptr, &out, nullptr), GFNT_OK);
    EXPECT_EQ(out.count, 2u);
    uint32_t g = out.count == 2 ? out.runs[1].run.glyphs[0].glyph : 0;
    EXPECT_EQ(out.count == 2 ? out.runs[1].face : 0, 1u);
    gfnt_face_runs_free(&out);
    return g;
  };
  GFNT_ShapeOptions all{};
  all.variation = &at900;
  EXPECT_EQ(b_glyph(all), 5u) << "one location for the list";
  const GFNT_Variation * second[2] = {nullptr, &at900};
  GFNT_ShapeOptions own{};
  own.face_variations = second;
  EXPECT_EQ(b_glyph(own), 5u) << "the second face's own location";
  const GFNT_Variation * first[2] = {&at900, nullptr};
  GFNT_ShapeOptions other{};
  other.variation = &at900;    // given per face, the list's location is not used
  other.face_variations = first;
  EXPECT_EQ(b_glyph(other), 3u) << "the location belongs to the first face, not the one that shaped B";
}

TEST(ShapeFallback, ABorrowedMarkIsStackedOnTheInkOfItsBaseAtTheBasesOwnLocation) {
  // B is in the variable face only (its top is 300 units at wght=100 and 330 at 900) and the acute in a
  // second face only, which draws it as a square from 700 to 800. The acute is borrowed and stacked over B's
  // ink, so its offset follows B's top; with the location given for the variable face alone, B's ink must be
  // read there, as it is when one location is given for the whole list.
  Faces f;
  f.fonts.push_back(std::make_unique<Font>("variable-gvar.ttf"));
  ASSERT_EQ(f.fonts.back()->result, GFNT_OK);
  f.faces.push_back(f.fonts.back()->face);
  {
    std::vector<std::vector<uint8_t>> shapes = {{},
        gfnttest::build_glyf_glyph({{{0, 700, true}, {0, 800, true}, {200, 800, true}, {200, 700, true}}})};
    std::vector<uint8_t> glyf, loca;
    bool long_form = false;
    gfnttest::build_glyf_and_loca(shapes, &glyf, &loca, &long_form);
    f.add(gfnttest::build_sfnt(GFNT_FLAVOUR_TRUETYPE, {
        {GFNT_TAG('h', 'e', 'a', 'd'), gfnttest::build_head(1000, long_form ? 1 : 0)},
        {GFNT_TAG('h', 'h', 'e', 'a'), gfnttest::build_hhea(800, -200, 0, 2)},
        {GFNT_TAG('h', 'm', 't', 'x'), gfnttest::build_hmtx({{500, 0}, {0, 0}})},
        {GFNT_TAG('m', 'a', 'x', 'p'), gfnttest::build_maxp(2)},
        {GFNT_TAG('c', 'm', 'a', 'p'), gfnttest::build_cmap({{3, 1, gfnttest::build_cmap_format4(
            {{0x301, 0x301, static_cast<int16_t>(1 - 0x301), {}}, {0xFFFF, 0xFFFF, 1, {}}})}})},
        {GFNT_TAG('g', 'l', 'y', 'f'), glyf},
        {GFNT_TAG('l', 'o', 'c', 'a'), loca},
    }));
  }
  std::vector<uint32_t> text = {'B', 0x301};
  auto mark_offset = [&](const GFNT_ShapeOptions & o) {
    GFNT_FaceRuns out{};
    EXPECT_EQ(gfnt_faces_shape(f.faces.data(), 2, text.data(), 2, &o, nullptr, &out, nullptr), GFNT_OK);
    EXPECT_EQ(out.count, 2u);
    const int32_t y = out.count == 2 ? out.runs[1].run.glyphs[0].y_offset : 0;
    gfnt_face_runs_free(&out);
    return y;
  };
  std::vector<int32_t> seen;
  for (const char * weight : {"wght=100", "wght=900"}) {
    std::vector<GFNT_F2Dot14> where = normalised_location(f.faces[0], weight);
    GFNT_Variation located{where.data(), where.size(), GFNT_DELTA_ROUND_HALF_UP};
    GFNT_ShapeOptions all{};
    all.variation = &located;
    const GFNT_Variation * own[2] = {&located, nullptr};
    GFNT_ShapeOptions each{};
    each.face_variations = own;
    EXPECT_EQ(mark_offset(each), mark_offset(all)) << weight;
    seen.push_back(mark_offset(each));
  }
  EXPECT_NE(seen[0], seen[1]) << "the weight must move B's ink for this to say anything";
}

TEST(ShapeFallback, RefusesNoFacesAndEmptyTextIsEmpty) {
  Faces f;
  f.add(small_font({}, 4));
  GFNT_FaceRuns out{};
  uint32_t a = 'A';
  EXPECT_EQ(gfnt_faces_shape(f.faces.data(), 0, &a, 1, nullptr, nullptr, &out,
                nullptr), GFNT_ERR_INVALID);
  EXPECT_EQ(gfnt_faces_shape(f.faces.data(), 1, nullptr, 0, nullptr, nullptr,
                &out, nullptr), GFNT_OK);
  EXPECT_EQ(out.count, 0u);
  gfnt_face_runs_free(&out);
}

namespace {

/** A font of boxes: glyph n is box n, mapped from the given code points. */
std::vector<uint8_t> box_font(
    const std::vector<std::tuple<uint16_t, int16_t, int16_t, int16_t, int16_t,
        uint16_t>> & boxes) {  // code point, x0, y0, x1, y1, advance
  std::vector<std::vector<uint8_t>> glyphs = {{}};
  std::vector<std::pair<uint16_t, int16_t>> metrics = {{500, 0}};
  std::vector<gfnttest::Segment4> segments;
  uint16_t n = 1;
  for (const auto & b : boxes) {
    auto [cp, x0, y0, x1, y1, adv] = b;
    glyphs.push_back(gfnttest::build_glyf_glyph(
        {{{x0, y0, true}, {x1, y0, true}, {x1, y1, true}, {x0, y1, true}}}));
    metrics.push_back({adv, x0});
    segments.push_back({cp, cp, static_cast<int16_t>(n - cp), {}});
    n++;
  }
  std::sort(segments.begin(), segments.end(),
      [](const gfnttest::Segment4 & a, const gfnttest::Segment4 & c) {
        return a.start < c.start;
      });
  segments.push_back({0xFFFF, 0xFFFF, 1, {}});
  std::vector<uint8_t> glyf, loca;
  bool long_loca = false;
  gfnttest::build_glyf_and_loca(glyphs, &glyf, &loca, &long_loca);
  return gfnttest::build_sfnt(GFNT_FLAVOUR_TRUETYPE, {
      {GFNT_TAG('h', 'e', 'a', 'd'),
          gfnttest::build_head(1000, long_loca ? 1 : 0)},
      {GFNT_TAG('h', 'h', 'e', 'a'),
          gfnttest::build_hhea(800, -200, 0, static_cast<uint16_t>(glyphs.size()))},
      {GFNT_TAG('h', 'm', 't', 'x'), gfnttest::build_hmtx(metrics, {})},
      {GFNT_TAG('m', 'a', 'x', 'p'),
          gfnttest::build_maxp(static_cast<uint16_t>(glyphs.size()))},
      {GFNT_TAG('c', 'm', 'a', 'p'),
          gfnttest::build_cmap({{3, 1, gfnttest::build_cmap_format4(segments)}})},
      {GFNT_TAG('g', 'l', 'y', 'f'), glyf},
      {GFNT_TAG('l', 'o', 'c', 'a'), loca},
  });
}

}  // namespace

TEST(ShapeFallback, BorrowedMarksStackAboveAndBelowTheBaseInChains) {
  Faces f;
  f.add(box_font({{'B', 0, 0, 500, 600, 600}}));
  // Two marks above (ink 700 to 800) and one below (-250 to -150), no advance.
  f.add(box_font({{0x301, -400, 700, -100, 800, 0},
      {0x316, -400, -250, -100, -150, 0}}));
  std::vector<uint32_t> text = {'B', 0x301, 0x301, 0x316};
  GFNT_FaceRuns out{};
  ASSERT_EQ(gfnt_faces_shape(f.faces.data(), 2, text.data(), 4, nullptr, nullptr,
                &out, nullptr), GFNT_OK);
  ASSERT_EQ(out.count, 2u);
  ASSERT_EQ(out.runs[1].run.count, 3u);
  const GFNT_ShapedGlyph * m = out.runs[1].run.glyphs;
  // Canonical order puts the mark below first; it hangs from the base's bottom.
  EXPECT_EQ(m[0].y_offset, 130);
  // The first above rests just over the base (top 600), the next over that.
  EXPECT_EQ(m[1].y_offset, -80);
  EXPECT_EQ(m[2].y_offset, 40);
  for (int k = 0; k < 3; k++) {
    EXPECT_EQ(m[k].x_advance, 0);
    EXPECT_EQ(m[k].x_offset, -50);  // centred over a 600-wide base
  }
  gfnt_face_runs_free(&out);
}

// ---- Apple's kerx ----

namespace {

/** A kerx table of the given version over finished subtables. */
Bytes kerx_table(const std::vector<Bytes> & subtables, uint16_t version = 2) {
  Bytes out;
  gfnttest::put_u16(out, version);
  gfnttest::put_u16(out, 0);
  gfnttest::put_u32(out, static_cast<uint32_t>(subtables.size()));
  for (const Bytes & s : subtables) {
    out.insert(out.end(), s.begin(), s.end());
  }
  return out;
}

Bytes kerx_subtable(uint32_t flags, uint8_t format, const Bytes & body) {
  Bytes out;
  gfnttest::put_u32(out, static_cast<uint32_t>(12 + body.size()));
  gfnttest::put_u32(out, flags | format);
  gfnttest::put_u32(out, 0);
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

Bytes kerx_pairs(std::vector<std::tuple<uint16_t, uint16_t, int16_t>> pairs,
    uint32_t flags = 0) {
  std::sort(pairs.begin(), pairs.end());
  Bytes body;
  gfnttest::put_u32(body, static_cast<uint32_t>(pairs.size()));
  gfnttest::put_u32(body, 0);
  gfnttest::put_u32(body, 0);
  gfnttest::put_u32(body, 0);
  for (const auto & p : pairs) {
    gfnttest::put_u16(body, std::get<0>(p));
    gfnttest::put_u16(body, std::get<1>(p));
    gfnttest::put_u16(body, static_cast<uint16_t>(std::get<2>(p)));
  }
  return kerx_subtable(flags, 0, body);
}

Glyphs kerx_shape(const Bytes & kerx, const std::string & text,
    const std::string & features = "", const Bytes & kern = {}) {
  std::vector<gfnttest::Table> tables = {{GFNT_TAG('k', 'e', 'r', 'x'), kerx}};
  if (!kern.empty()) {
    tables.push_back({GFNT_TAG('k', 'e', 'r', 'n'), kern});
  }
  return shape_bytes(small_font(tables), cps(text), features);
}

}  // namespace

TEST(ShapeKerx, APairIsSharedBetweenTheTwoGlyphsAndSubtablesAddUp) {
  Glyphs g = kerx_shape(kerx_table({kerx_pairs({{1, 2, -100}}),
      kerx_pairs({{1, 2, -30}, {2, 3, -40}})}), "ABC");
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(g[0].x_advance, 435);            // 500 - 65
  EXPECT_EQ(g[1].x_advance, 415);            // 500 - 65 - 20
  EXPECT_EQ(g[1].x_offset, -65);
  EXPECT_EQ(g[2].x_offset, -20);
  EXPECT_EQ(shape_bytes(small_font({{GFNT_TAG('k', 'e', 'r', 'x'),
                kerx_table({kerx_pairs({{1, 2, -100}})})}}), cps("AB"), "-kern")[0]
                .x_advance, 500);
}

TEST(ShapeKerx, ItReplacesTheKernTableAndOnlyAVersionTwoTableIsRead) {
  Bytes kern = kern_format0({{1, 2, -20}});
  EXPECT_EQ(kerx_shape(kerx_table({kerx_pairs({{1, 2, -100}})}), "AB", "", kern)[0]
                .x_advance, 450);
  // Any other version is as good as none, and `kern` is used as it would be.
  EXPECT_EQ(kerx_shape(kerx_table({kerx_pairs({{1, 2, -100}})}, 3), "AB", "",
                kern)[0].x_advance, 490);
}

TEST(ShapeKerx, VerticalAndDescendingSubtablesKernNothingInHorizontalText) {
  EXPECT_EQ(kerx_shape(kerx_table({kerx_pairs({{1, 2, -100}}, 0x80000000u)}),
                "AB")[0].x_advance, 500);
  EXPECT_EQ(kerx_shape(kerx_table({kerx_pairs({{1, 2, -100}}, 0x10000000u)}),
                "AB")[0].x_advance, 500);
}

TEST(ShapeKerx, ACrossStreamShiftCarriesOnToEveryGlyphAfterIt) {
  Glyphs g = kerx_shape(kerx_table({kerx_pairs({{1, 2, -100}}, 0x40000000u)}),
      "ABAB");
  ASSERT_EQ(g.size(), 4u);
  EXPECT_EQ(g[0].y_offset, 0);
  EXPECT_EQ(g[1].y_offset, -100);
  EXPECT_EQ(g[2].y_offset, -100);
  EXPECT_EQ(g[3].y_offset, -200);
  EXPECT_EQ(g[1].x_advance, 500);
}

TEST(ShapeKerx, AMarkTheKerxSkippedStillHangsOnTheGlyphBeforeAndKeepsItsAdvance) {
  // GDEF classes glyph 3 a mark. The pair (A, B) is cross-stream, B drops by 100,
  // the mark after it is skipped by the kerning but carries on with the glyph it
  // follows, and keeps its width: the kerx table, which replaced the GPOS, zeroes
  // no marks. (HarfBuzz 10.2.0.)
  Bytes gdef;
  gfnttest::put_u16(gdef, 1);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 12);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 1);          // class definition, format 1
  gfnttest::put_u16(gdef, 3);          // from glyph 3
  gfnttest::put_u16(gdef, 1);
  gfnttest::put_u16(gdef, 3);          // a mark
  Glyphs g = shape_bytes(small_font({{GFNT_TAG('k', 'e', 'r', 'x'),
      kerx_table({kerx_pairs({{1, 2, -100}}, 0x40000000u)})},
      {GFNT_TAG('G', 'D', 'E', 'F'), gdef}}), cps("ABCA"));
  ASSERT_EQ(g.size(), 4u);
  EXPECT_EQ(g[0].y_offset, 0);
  EXPECT_EQ(g[1].y_offset, -100);
  EXPECT_EQ(g[2].y_offset, -100);
  EXPECT_EQ(g[2].x_advance, 500);
  EXPECT_EQ(g[3].y_offset, -100);
}

TEST(ShapeKern, ACrossStreamKernTableHangsAMarkOnTheGlyphBeforeAndZeroesItWithoutMovingIt) {
  // A kern table with a cross-stream subtable: the mark (glyph 3, by GDEF) is
  // skipped by the kerning and goes on with B's drop of 100, its width is zeroed,
  // and, because the table has cross-stream kerning, it is not pulled back over its
  // base by the advance it had. (HarfBuzz 10.2.0.)
  Bytes gdef;
  gfnttest::put_u16(gdef, 1);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 12);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 1);
  gfnttest::put_u16(gdef, 3);
  gfnttest::put_u16(gdef, 1);
  gfnttest::put_u16(gdef, 3);
  Glyphs g = shape_bytes(small_font({{GFNT_TAG('k', 'e', 'r', 'n'),
      kern_format0({{1, 2, -100}}, 0x0005)},
      {GFNT_TAG('G', 'D', 'E', 'F'), gdef}}), cps("ABCA"));
  ASSERT_EQ(g.size(), 4u);
  EXPECT_EQ(g[1].y_offset, -100);
  EXPECT_EQ(g[2].y_offset, -100);
  EXPECT_EQ(g[2].x_advance, 0);
  EXPECT_EQ(g[2].x_offset, 0);
  EXPECT_EQ(g[3].y_offset, -100);
}

TEST(ShapeKerx, AFontWithBothGsubAndGposIsPositionedByTheGposAndNotByTheKerx) {
  // A GPOS that widens glyph 1 by 40, a kerx pair that takes 100 from A B, and
  // (second font) a GSUB beside the GPOS. With the GPOS alone the kerx replaces it;
  // with both tables the font is an OpenType font to HarfBuzz and the GPOS does the
  // positioning. (HarfBuzz 10.2.0.)
  std::vector<uint8_t> single;
  gfnttest::put_u16(single, 1);
  gfnttest::put_u16(single, 8);
  gfnttest::put_u16(single, 0x0004);
  gfnttest::put_u16(single, 40);
  gfnttest::put_u16(single, 1);        // coverage: glyph 1
  gfnttest::put_u16(single, 1);
  gfnttest::put_u16(single, 1);
  Bytes gpos = layout_table("latn", -1, {{"kern", {0}}}, {{1, 0, single}});
  Bytes gsub = layout_table("latn", -1, {{"liga", {0}}},
      {{1, 0, single_delta({8}, 1)}});
  Bytes kerx = kerx_table({kerx_pairs({{1, 2, -100}})});
  Glyphs only = shape_bytes(small_font({{kGPOS, gpos},
      {GFNT_TAG('k', 'e', 'r', 'x'), kerx}}), cps("AB"));
  Glyphs both = shape_bytes(small_font({{kGPOS, gpos}, {kGSUB, gsub},
      {GFNT_TAG('k', 'e', 'r', 'x'), kerx}}), cps("AB"));

  ASSERT_EQ(only.size(), 2u);
  EXPECT_EQ(only[0].x_advance, 450);
  EXPECT_EQ(only[1].x_advance, 450);
  ASSERT_EQ(both.size(), 2u);
  EXPECT_EQ(both[0].x_advance, 540);
  EXPECT_EQ(both[1].x_advance, 500);
}

TEST(ShapeKerx, ClassSubtablesAddTheTwoClassesToAnIndexIntoTheValues) {
  // Format 2: left A = 0, B = 2; right B = 0, C = 1: the value at index l + r.
  Bytes left = lookup6({{1, 0}, {2, 2}});
  Bytes right = lookup6({{2, 0}, {3, 1}});
  Bytes values;
  for (int16_t v : {-100, -60, -20, 40}) {
    gfnttest::put_u16(values, static_cast<uint16_t>(v));
  }
  Bytes body;
  gfnttest::put_u32(body, 4);
  gfnttest::put_u32(body, 28);
  gfnttest::put_u32(body, static_cast<uint32_t>(28 + left.size()));
  gfnttest::put_u32(body, static_cast<uint32_t>(28 + left.size() + right.size()));
  body.insert(body.end(), left.begin(), left.end());
  body.insert(body.end(), right.begin(), right.end());
  body.insert(body.end(), values.begin(), values.end());
  Bytes kerx = kerx_table({kerx_subtable(0, 2, body)});
  EXPECT_EQ(kerx_shape(kerx, "AB")[1].x_offset, -50);   // index 0: -100
  EXPECT_EQ(kerx_shape(kerx, "BB")[1].x_offset, -10);   // index 2: -20
  EXPECT_EQ(kerx_shape(kerx, "BC")[1].x_offset, 20);    // index 3: 40
  // A glyph with no class on either side has no kerning.
  EXPECT_EQ(kerx_shape(kerx, "CB")[1].x_offset, 0);
  EXPECT_EQ(kerx_shape(kerx, "AA")[1].x_offset, 0);
}

namespace {

/**
 * A contextual kerning subtable: classes A = 4 and B = 5; A pushes itself and
 * stays in state 1, B in state 1 applies the values at @p action (a byte offset
 * into @p values) and returns to state 0.
 */
Bytes kerx_contextual(const std::vector<int16_t> & values, uint16_t action,
    uint32_t flags = 0, uint16_t b_flags = 0) {
  Bytes classes;
  for (uint16_t v : std::initializer_list<uint16_t>{8, 1, 2, 4, 5}) {  // format 8, first glyph 1, two glyphs
    gfnttest::put_u16(classes, v);
  }
  Bytes states;
  for (uint16_t e : std::initializer_list<uint16_t>{0, 0, 0, 0, 1, 0,  // state 0: A pushes
                      0, 0, 0, 0, 1, 2}) {  // state 1: A pushes, B applies
    gfnttest::put_u16(states, e);
  }
  Bytes entries;
  for (uint16_t e : std::initializer_list<uint16_t>{0, 0, 0xFFFF,  // nothing
                      1, 0x8000, 0xFFFF,     // push
                      0, b_flags, action}) { // apply
    gfnttest::put_u16(entries, e);
  }
  Bytes vals;
  for (int16_t v : values) {
    gfnttest::put_u16(vals, static_cast<uint16_t>(v));
  }
  while (classes.size() % 4) {
    classes.push_back(0);
  }
  while (states.size() % 4) {
    states.push_back(0);
  }
  while (entries.size() % 4) {
    entries.push_back(0);
  }
  const uint32_t at_classes = 20;
  const uint32_t at_states = at_classes + static_cast<uint32_t>(classes.size());
  const uint32_t at_entries = at_states + static_cast<uint32_t>(states.size());
  const uint32_t at_values = at_entries + static_cast<uint32_t>(entries.size());
  Bytes body;
  for (uint32_t v : {6u, at_classes, at_states, at_entries, at_values}) {
    gfnttest::put_u32(body, v);
  }
  for (const Bytes * part : {&classes, &states, &entries, &vals}) {
    body.insert(body.end(), part->begin(), part->end());
  }
  return kerx_subtable(flags, 1, body);
}

}  // namespace

namespace {

/**
 * An attachment subtable: classes A = 4 and B = 5; A is marked and B hangs from
 * it by the action at index 0. A coordinate action (kind 2) puts point
 * (@p mark_x, @p mark_y) of the mark on point (@p curr_x, @p curr_y) of B; an
 * anchor action (kind 1) names anchor @p mark_x of the mark and @p mark_y of B.
 */
Bytes kerx_attachment(int16_t mark_x, int16_t mark_y, int16_t curr_x,
    int16_t curr_y, uint32_t flags = 0, uint32_t kind = 2) {
  Bytes classes;
  for (uint16_t v : std::initializer_list<uint16_t>{8, 1, 2, 4, 5}) {
    gfnttest::put_u16(classes, v);
  }
  Bytes states;
  for (uint16_t e : std::initializer_list<uint16_t>{0, 0, 0, 0, 1, 0,
                      0, 0, 0, 0, 1, 2}) {
    gfnttest::put_u16(states, e);
  }
  Bytes entries;
  for (uint16_t e : std::initializer_list<uint16_t>{0, 0, 0xFFFF,
                      1, 0x8000, 0xFFFF, 0, 0, 0}) {
    gfnttest::put_u16(entries, e);
  }
  // Coordinates are four numbers; anchor points are two point numbers.
  Bytes actions;
  const std::vector<int16_t> numbers = kind == 2
      ? std::vector<int16_t>{mark_x, mark_y, curr_x, curr_y}
      : std::vector<int16_t>{mark_x, mark_y};
  for (int16_t v : numbers) {
    gfnttest::put_u16(actions, static_cast<uint16_t>(v));
  }
  for (Bytes * part : {&classes, &states, &entries}) {
    while (part->size() % 4) {
      part->push_back(0);
    }
  }
  const uint32_t at_classes = 20;
  const uint32_t at_states = at_classes + static_cast<uint32_t>(classes.size());
  const uint32_t at_entries = at_states + static_cast<uint32_t>(states.size());
  const uint32_t at_actions = at_entries + static_cast<uint32_t>(entries.size());
  Bytes body;
  for (uint32_t v : {6u, at_classes, at_states, at_entries,
                     (kind << 30) | at_actions}) {
    gfnttest::put_u32(body, v);
  }
  for (const Bytes * part : {&classes, &states, &entries, &actions}) {
    body.insert(body.end(), part->begin(), part->end());
  }
  return kerx_subtable(flags, 4, body);
}

}  // namespace

TEST(ShapeKerx, AnAttachmentSubtableHangsAGlyphFromTheMarkedOne) {
  Bytes kerx = kerx_table({kerx_attachment(100, 50, 10, 20)});
  Glyphs g = kerx_shape(kerx, "AB");
  ASSERT_EQ(g.size(), 2u);
  // Point (100, 50) of A on point (10, 20) of B: B moves by the difference, less
  // the advance of A, which the pen has passed.
  EXPECT_EQ(g[1].x_offset, 90 - g[0].x_advance);
  EXPECT_EQ(g[1].y_offset, 30);
  // With nothing marked first, nothing hangs.
  EXPECT_EQ(kerx_shape(kerx, "BA")[1].y_offset, 0);
  // Cross-stream makes no difference to an attachment (HarfBuzz agrees on random
  // tables): B hangs from the A before it and nothing sums.
  Glyphs c = kerx_shape(kerx_table({kerx_attachment(100, 50, 10, 20,
      0x40000000u)}), "ABAB");
  EXPECT_EQ(c[1].y_offset, 30);
  EXPECT_EQ(c[2].y_offset, 0);
  EXPECT_EQ(c[3].y_offset, 30);
}

TEST(ShapeKerx, TheFirstCrossStreamSubtableHangsEveryGlyphOverAnEarlierAttachment) {
  // Values from HarfBuzz. An attachment hangs B from A and takes A's advance off
  // B's offset. A cross-stream subtable after it hangs every glyph from the one
  // before in a chain instead, so B keeps the plain difference; one that is
  // itself cross-stream, after a cross-stream attachment, leaves the attachment.
  Glyphs plain = kerx_shape(kerx_table({kerx_attachment(100, 50, 10, 20),
      kerx_pairs({{1, 2, 7}}, 0x40000000u)}), "AB");
  ASSERT_EQ(plain.size(), 2u);
  EXPECT_EQ(plain[1].x_offset, 90);
  EXPECT_EQ(plain[1].y_offset, 7);
  Glyphs kept = kerx_shape(kerx_table({kerx_attachment(100, 50, 10, 20,
      0x40000000u), kerx_pairs({{1, 2, 7}}, 0x40000000u)}), "AB");
  ASSERT_EQ(kept.size(), 2u);
  EXPECT_EQ(kept[1].x_offset, 90 - kept[0].x_advance);
}

TEST(ShapeKerx, AnAttachmentCanNameAnchorsOfTheAnkrTable) {
  // Glyph 1 has anchors (10, 20) and (30, 40); glyph 2 has (5, 6) and (7, 8). The
  // lookup is a format 8 array from glyph 1, each value an offset into the data.
  Bytes lookup;
  for (uint16_t v : std::initializer_list<uint16_t>{8, 1, 2, 0, 12}) {
    gfnttest::put_u16(lookup, v);
  }
  Bytes data;
  for (uint32_t v : {2u, 0x000A0014u, 0x001E0028u, 2u, 0x00050006u, 0x00070008u}) {
    gfnttest::put_u32(data, v);
  }
  Bytes ankr;
  gfnttest::put_u16(ankr, 0);
  gfnttest::put_u16(ankr, 0);
  gfnttest::put_u32(ankr, 12);
  gfnttest::put_u32(ankr, static_cast<uint32_t>(12 + lookup.size()));
  ankr.insert(ankr.end(), lookup.begin(), lookup.end());
  ankr.insert(ankr.end(), data.begin(), data.end());
  // Anchor 1 of the mark on anchor 0 of B: (30, 40) less (5, 6).
  std::vector<gfnttest::Table> tables = {
      {GFNT_TAG('k', 'e', 'r', 'x'), kerx_table({kerx_attachment(1, 0, 0, 0, 0, 1)})},
      {GFNT_TAG('a', 'n', 'k', 'r'), ankr}};
  Glyphs g = shape_bytes(small_font(tables), cps("AB"), "");
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[1].x_offset, 25 - g[0].x_advance);
  EXPECT_EQ(g[1].y_offset, 34);
}

/**
 * A `trak` table, version 1.0, with a horizontal table at 12 and one track,
 * zero, for sizes 10, 20 and 40 whose values are 0, 100 and 300.
 */
static Bytes trak_table_10_20_40() {
  Bytes trak;
  gfnttest::put_u32(trak, 0x00010000);
  gfnttest::put_u16(trak, 0);
  gfnttest::put_u16(trak, 12);
  gfnttest::put_u16(trak, 0);
  gfnttest::put_u16(trak, 0);
  gfnttest::put_u16(trak, 1);
  gfnttest::put_u16(trak, 3);
  gfnttest::put_u32(trak, 12 + 8 + 8);   // the size table
  gfnttest::put_u32(trak, 0);            // track 0.0
  gfnttest::put_u16(trak, 256);
  gfnttest::put_u16(trak, 12 + 8 + 8 + 12);   // its values
  for (uint32_t size : {10u, 20u, 40u}) {
    gfnttest::put_u32(trak, size << 16);
  }
  for (int16_t v : {0, 100, 300}) {
    gfnttest::put_u16(trak, static_cast<uint16_t>(v));
  }
  return trak;
}

TEST(ShapeTrak, AdvancesGrowByTheTrackingForThePointSizeAndMoveHalfAsFar) {
  const Bytes trak = trak_table_10_20_40();
  Font font(small_font({{GFNT_TAG('t', 'r', 'a', 'k'), trak}}));
  Glyphs g;
  Request request;
  EXPECT_EQ(shape(font, cps("A"), request, &g), GFNT_OK);
  const int32_t plain = g[0].x_advance;
  // With no point size nothing is added.
  request.point_size = 15;
  ASSERT_EQ(shape(font, cps("A"), request, &g), GFNT_OK);
  EXPECT_EQ(g[0].x_advance, plain + 50);
  EXPECT_EQ(g[0].x_offset, 25);
  // A size below the first goes on along the first two.
  request.point_size = 5;
  ASSERT_EQ(shape(font, cps("A"), request, &g), GFNT_OK);
  EXPECT_EQ(g[0].x_advance, plain - 50);
  request.features = "-trak";
  ASSERT_EQ(shape(font, cps("A"), request, &g), GFNT_OK);
  EXPECT_EQ(g[0].x_advance, plain);
}

/**
 * The advance is the floor of the tracking plus a half, in single precision,
 * and the offset is half of it toward zero. The answers are worked out outside
 * the library: the interpolation done in 32-bit floats operation by operation
 * (Python, each result rounded to a float), then the mathematical floor, so
 * they are what floorf() gave before the library stopped calling it (AD-22).
 * A tie (4.95 gives -50.5) and a value a hair either side of one (10.05 and
 * 10.049999 give 0.50000191 and 0.49999234) are where a floor that rounds or
 * truncates would differ.
 */
TEST(ShapeTrak, TheAdvanceIsTheFloorOfTheTrackingPlusAHalf) {
  struct Known {
    float point_size;
    int32_t advance;
    int32_t offset;
  };
  const Known known[] = {
      {10.05f, 1, 0}, {10.049999f, 0, 0}, {11.234f, 12, 6}, {17.77f, 78, 39},
      {19.995f, 100, 50}, {100.0f, 900, 450}, {4.93f, -51, -25}, {4.95f, -50, -25},
      {0.1f, -99, -49}, {3.3f, -67, -33},
  };
  Font font(small_font({{GFNT_TAG('t', 'r', 'a', 'k'), trak_table_10_20_40()}}));
  Glyphs g;
  Request request;

  EXPECT_EQ(shape(font, cps("A"), request, &g), GFNT_OK);
  const int32_t plain = g[0].x_advance;
  for (const Known & k : known) {
    request.point_size = k.point_size;
    ASSERT_EQ(shape(font, cps("A"), request, &g), GFNT_OK);
    EXPECT_EQ(g[0].x_advance, plain + k.advance) << "point size " << k.point_size;
    EXPECT_EQ(g[0].x_offset, k.offset) << "point size " << k.point_size;
  }
}

TEST(ShapeTrak, AnAbsurdPointSizeSaturatesTheAdvanceInsteadOfOverflowing) {
  Font font(small_font({{GFNT_TAG('t', 'r', 'a', 'k'), trak_table_10_20_40()}}));
  Glyphs g;
  Request request;

  EXPECT_EQ(shape(font, cps("A"), request, &g), GFNT_OK);
  const int32_t plain = g[0].x_advance;
  for (const float size : {1.0e30f, 3.0e38f}) {
    request.point_size = size;
    ASSERT_EQ(shape(font, cps("A"), request, &g), GFNT_OK) << size;
    EXPECT_EQ(g[0].x_advance, INT32_MAX) << size;
    EXPECT_EQ(g[0].x_offset, INT32_MAX / 2) << size;
  }
  request.point_size = -1.0e30f;
  if (shape(font, cps("A"), request, &g) == GFNT_OK) {
    EXPECT_LE(g[0].x_advance, plain);
  }
}

TEST(ShapeKerx, WithTuplesAValueIsTheOffsetOfTheFirstOfAListOfThem) {
  // One pair, A B, whose value is the offset of two tuples, -100 and -10.
  Bytes body;
  gfnttest::put_u32(body, 1);
  gfnttest::put_u32(body, 0);
  gfnttest::put_u32(body, 0);
  gfnttest::put_u32(body, 0);
  gfnttest::put_u16(body, 1);
  gfnttest::put_u16(body, 2);
  gfnttest::put_u16(body, 12 + 16 + 6);  // from the start of the subtable
  gfnttest::put_u16(body, static_cast<uint16_t>(-100));
  gfnttest::put_u16(body, static_cast<uint16_t>(-10));
  Bytes sub;
  gfnttest::put_u32(sub, static_cast<uint32_t>(12 + body.size()));
  gfnttest::put_u32(sub, 0);
  gfnttest::put_u32(sub, 2);  // two tuples
  sub.insert(sub.end(), body.begin(), body.end());
  Glyphs g = kerx_shape(kerx_table({sub}), "AB");
  EXPECT_EQ(g[1].x_offset, -50);
  Glyphs plain = kerx_shape(kerx_table({kerx_pairs({{1, 2, -100}})}), "AB");
  EXPECT_EQ(g[0].x_advance, plain[0].x_advance);
}

TEST(ShapeKerx, AStateMachineAppliesItsValuesFromTheTopOfTheStack) {
  // The first value is for the glyph on top; one with its low bit set is the last.
  Bytes kerx = kerx_table({kerx_contextual({-10, -21, -30}, 0)});
  Glyphs g = shape_bytes(small_font({{GFNT_TAG('k', 'e', 'r', 'x'), kerx}}),
      cps("AAB"));
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(g[0].x_advance, 500 - 22);
  EXPECT_EQ(g[0].x_offset, -22);
  EXPECT_EQ(g[1].x_advance, 500 - 10);
  EXPECT_EQ(g[2].x_advance, 500);
  // The glyph the values did not reach stays on the stack for the next B.
  g = shape_bytes(small_font({{GFNT_TAG('k', 'e', 'r', 'x'),
      kerx_table({kerx_contextual({-10, -21, -30}, 0)})}}), cps("AAAB"));
  EXPECT_EQ(g[0].x_advance, 500);
  EXPECT_EQ(g[1].x_advance, 500 - 22);
  EXPECT_EQ(g[2].x_advance, 500 - 10);
  // A value offset is in bytes.
  g = shape_bytes(small_font({{GFNT_TAG('k', 'e', 'r', 'x'),
      kerx_table({kerx_contextual({-10, -21, -30}, 2)})}}), cps("AB"));
  EXPECT_EQ(g[0].x_advance, 500 - 22);
}

TEST(ShapeKerx, AStateMachinesStackHoldsEightAndAnotherPushEmptiesIt) {
  Bytes kerx = kerx_table({kerx_contextual({-10, -20, -30, -40, -50, -60, -70, -80,
      -90}, 0)});
  Bytes font = small_font({{GFNT_TAG('k', 'e', 'r', 'x'), kerx}});
  EXPECT_EQ(shape_bytes(font, cps("AAAAAAAAB"))[7].x_advance, 500 - 10);
  // The ninth A empties the stack: nothing is left for B.
  EXPECT_EQ(shape_bytes(font, cps("AAAAAAAAAB"))[0].x_advance, 500);
  EXPECT_EQ(shape_bytes(font, cps("AAAAAAAAAB"))[8].x_advance, 500);
}

TEST(ShapeKerx, AStateMachinesCrossStreamShiftsCarryOnAndAMarkedValueSetsApart) {
  Bytes font = small_font({{GFNT_TAG('k', 'e', 'r', 'x'), kerx_table({
      kerx_contextual({-10, -20, -31}, 0, 0x40000000u)})}});
  Glyphs g = shape_bytes(font, cps("AAAB"));
  ASSERT_EQ(g.size(), 4u);
  EXPECT_EQ(g[0].y_offset, -32);
  EXPECT_EQ(g[1].y_offset, -52);
  EXPECT_EQ(g[2].y_offset, -62);
  EXPECT_EQ(g[3].y_offset, -62);
  // -0x8000 puts a glyph back to nothing, and the glyphs after it start from there.
  font = small_font({{GFNT_TAG('k', 'e', 'r', 'x'), kerx_table({
      kerx_contextual({-10, -32768, -30}, 0, 0x40000000u)})}});
  g = shape_bytes(font, cps("AAAB"));
  EXPECT_EQ(g[0].y_offset, -30);
  EXPECT_EQ(g[1].y_offset, 0);
  EXPECT_EQ(g[2].y_offset, -10);
}

// ---- Indic vowel constraints and the characters HarfBuzz sorts differently ----

TEST(ShapeIndic, AVowelAndTheSignThatMakesAnotherVowelAreSetOffByADottedCircle) {
  // Gujarati A and the sign for AA add up to the letter AA: HarfBuzz puts a dotted
  // circle between them, and the circle shares the sign's cluster.
  Font font(small_font({}, 8, {{0x0A85, 2}, {0x0ABE, 3}, {0x0A86, 5},
      {0x25CC, 4}}));
  Glyphs g;
  Request request;
  request.script = "gjr2";
  ASSERT_EQ(shape(font, V{0x0A85, 0x0ABE}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 4, 3}));
  EXPECT_EQ(g[1].cluster, 0u);
  // Two letters that no one letter stands for are left alone.
  ASSERT_EQ(shape(font, V{0x0A86, 0x0ABE}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{5, 3}));
}

TEST(ShapeIndic, TheDevanagariAccentsAreMarksThatWantABase) {
  // U+0953 stands where a syllable modifier does, so alone it gets a circle.
  Font font(small_font({}, 8, {{0x0953, 2}, {0x25CC, 4}}));
  Glyphs g;
  Request request;
  request.script = "dev2";
  ASSERT_EQ(shape(font, V{0x0953}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{4, 2}));
}

TEST(ShapeIndic, GurmukhiIIFollowsABinduWithNoCircleOfItsOwn) {
  // BINDU 2, VOWEL SIGN II 3, VOWEL SIGN AA 5, the dotted circle 4.
  Font font(small_font({}, 8, {{0x0A02, 2}, {0x0A40, 3}, {0x0A3E, 5},
      {0x25CC, 4}}));
  Glyphs g;
  Request request;
  request.script = "gur2";
  ASSERT_EQ(shape(font, V{0x0A02, 0x0A40}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{4, 2, 3}));
  // Another vowel sign after the bindu is a syllable of its own.
  ASSERT_EQ(shape(font, V{0x0A02, 0x0A3E}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{4, 2, 4, 5}));
}

TEST(ShapeIndic, TheTeluguLengthMarksSortBeforeTheNuktaAndTheFirstBeforeTheSecond) {
  Font font(small_font({}, 8, {{0x0C55, 2}, {0x0C56, 3}, {0x25CC, 4}}));
  Glyphs g;
  Request request;
  request.script = "tel2";
  ASSERT_EQ(shape(font, V{0x0C56, 0x0C55}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{4, 2, 3}));
}

// ---- Variation sequences ----

namespace {

/** A font whose cmap has a format 4 subtable and a format 14 one. */
std::vector<uint8_t> uvs_font() {
  std::vector<gfnttest::Segment4> segments;
  segments.push_back({'A', 'C', static_cast<int16_t>(1 - 'A'), {}});  // A B C = 1 2 3
  segments.push_back({0xFFFF, 0xFFFF, 1, {}});
  // Format 14: selector U+FE00 with a default range 'B', and non-default A -> 5.
  auto u24 = [](std::vector<uint8_t> & out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v >> 16));
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
  };
  std::vector<uint8_t> f14;
  gfnttest::put_u16(f14, 14);
  gfnttest::put_u32(f14, 10 + 11 + 8 + 9);   // length
  gfnttest::put_u32(f14, 1);                 // one selector
  u24(f14, 0xFE00);
  gfnttest::put_u32(f14, 21);                // default UVS
  gfnttest::put_u32(f14, 29);                // non-default UVS
  gfnttest::put_u32(f14, 1);                 // one default range
  u24(f14, 'B');
  f14.push_back(0);
  gfnttest::put_u32(f14, 1);                 // one non-default mapping
  u24(f14, 'A');
  gfnttest::put_u16(f14, 5);
  std::vector<std::pair<uint16_t, int16_t>> metrics(8, {500, 0});
  return gfnttest::build_sfnt(GFNT_FLAVOUR_TRUETYPE, {
      {GFNT_TAG('h', 'e', 'a', 'd'), gfnttest::build_head(1000, 0)},
      {GFNT_TAG('h', 'h', 'e', 'a'), gfnttest::build_hhea(800, -200, 0, 8)},
      {GFNT_TAG('h', 'm', 't', 'x'), gfnttest::build_hmtx(metrics)},
      {GFNT_TAG('m', 'a', 'x', 'p'), gfnttest::build_maxp(8)},
      {GFNT_TAG('c', 'm', 'a', 'p'), gfnttest::build_cmap({
          {3, 1, gfnttest::build_cmap_format4(segments)}, {0, 5, f14}})},
  });
}

}  // namespace

TEST(ShapeVariation, ACharacterAndASelectorTheFontHasASequenceForShapeAsTheGlyphItNames) {
  Font font(uvs_font());
  ASSERT_EQ(font.result, GFNT_OK);
  Glyphs g;
  Request request;
  ASSERT_EQ(shape(font, V{'A', 0xFE00}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{5}));
  // A default sequence uses the character's own glyph, and the selector is spent.
  ASSERT_EQ(shape(font, V{'B', 0xFE00}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2}));
  // No entry: the character, and the selector after it hidden as before.
  ASSERT_EQ(shape(font, V{'C', 0xFE00}, request, &g), GFNT_OK);
  EXPECT_EQ(g[0].glyph, 3u);
  // The selector has to follow the character directly.
  ASSERT_EQ(shape(font, V{'A', 0x0301, 0xFE00}, request, &g), GFNT_OK);
  EXPECT_EQ(g[0].glyph, 1u);
}

TEST(ShapeKhmer, ACoengWithNoConsonantAfterItIsABrokenClusterUnlessItFollowsOne) {
  // KA 2, COENG 3, AA 4, the dotted circle 5.
  Font font(small_font({}, 8, {{0x1780, 2}, {0x17D2, 3}, {0x17B6, 4},
      {0x25CC, 5}}));
  Glyphs g;
  Request request;
  request.script = "khmr";
  // Straight after a consonant it is left alone.
  ASSERT_EQ(shape(font, V{0x1780, 0x17D2}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 3}));
  // After a vowel sign, or alone, it stands where a base would, and the circle
  // is put in front of it.
  ASSERT_EQ(shape(font, V{0x17D2}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{5, 3}));
  ASSERT_EQ(shape(font, V{0x1780, 0x17B6, 0x17D2}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 4, 5, 3}));
  // The trailing coeng ends the syllable, so a vowel after it starts a broken
  // one and is given its own circle.
  ASSERT_EQ(shape(font, V{0x1780, 0x17D2, 0x17B6}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{2, 3, 5, 4}));
}

namespace {

// A GDEF whose only class is `cls` for the single glyph `glyph`.
Bytes gdef_one_class(uint16_t glyph, uint16_t cls) {
  Bytes gdef;
  gfnttest::put_u16(gdef, 1);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 12);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 0);
  gfnttest::put_u16(gdef, 1);
  gfnttest::put_u16(gdef, glyph);
  gfnttest::put_u16(gdef, 1);
  gfnttest::put_u16(gdef, cls);
  return gdef;
}

}  // namespace

TEST(ShapeMorx, AGlyphTheMachineSwapsInIsClassedByGdefAndAMarkKeepsItsPlace) {
  // A (glyph 1) becomes glyph 30, which GDEF calls a mark: the mark loses its
  // advance, and, the font being Apple's, is not pulled back by the advance it
  // had. (HarfBuzz 10.2.0.)
  Bytes sub = morx_subtable(4, 0, 1, lookup6({{1, 30}}));
  Glyphs g = shape_bytes(small_font({{GFNT_TAG('m', 'o', 'r', 'x'),
      morx_table(1, {}, {sub})}, {GFNT_TAG('G', 'D', 'E', 'F'),
      gdef_one_class(30, 3)}}, 40), cps("AB"));
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].glyph, 30u);
  EXPECT_EQ(g[0].x_advance, 0);
  EXPECT_EQ(g[0].x_offset, 0);
  EXPECT_EQ(g[1].x_advance, 500);
}

TEST(ShapeKern, ACrossStreamKernTableKeepsAMarkWhereItIsInVerticalTextToo) {
  // The mark (glyph 3) of a font whose kern table is cross-stream is not pulled
  // back by its advance in vertical text, as in horizontal. (HarfBuzz 10.2.0.)
  Font font(small_font({{GFNT_TAG('k', 'e', 'r', 'n'),
      kern_format0({{1, 2, -100}}, 0x0005)},
      {GFNT_TAG('G', 'D', 'E', 'F'), gdef_one_class(3, 3)}}));
  ASSERT_EQ(font.result, GFNT_OK);
  Request request;
  request.vertical = GFNT_DIRECTION_TTB;
  Glyphs g;
  ASSERT_EQ(shape(font, cps("AC"), request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[1].y_advance, 0);
  EXPECT_EQ(g[1].y_offset, g[0].y_offset);
}

TEST(ShapeKerx, AMorxThatRunsLeavesTheKerxToPositionEvenBesideAGsubAndGpos) {
  // The font of the test above, with a morx that applies: horizontally the morx
  // stands for the GSUB and the kerx for the GPOS. In vertical text the GSUB runs
  // instead of the morx, and the GPOS wins as before. (HarfBuzz 10.2.0.)
  std::vector<uint8_t> single;
  gfnttest::put_u16(single, 1);
  gfnttest::put_u16(single, 8);
  gfnttest::put_u16(single, 0x0004);
  gfnttest::put_u16(single, 40);
  gfnttest::put_u16(single, 1);
  gfnttest::put_u16(single, 1);
  gfnttest::put_u16(single, 1);
  Bytes gpos = layout_table("latn", -1, {{"kern", {0}}}, {{1, 0, single}});
  Bytes gsub = layout_table("latn", -1, {{"liga", {0}}},
      {{1, 0, single_delta({8}, 1)}});
  Bytes kerx = kerx_table({kerx_pairs({{1, 2, -100}})});
  Bytes morx = morx_table(1, {}, {morx_subtable(4, 0, 1, lookup6({{9, 31}}))});
  Glyphs g = shape_bytes(small_font({{kGPOS, gpos}, {kGSUB, gsub},
      {GFNT_TAG('k', 'e', 'r', 'x'), kerx}, {GFNT_TAG('m', 'o', 'r', 'x'), morx}}),
      cps("AB"));
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(g[0].x_advance, 450);
  EXPECT_EQ(g[1].x_advance, 450);
}

TEST(ShapeKerx, AKerxTheGposStandsInForStillKeepsMarksWideUnlessTheGposKerns) {
  // GSUB, GPOS and a kerx: the GPOS positions and the kerx does nothing, yet the
  // font has a kerx, so the mark (glyph 3, by GDEF) is not zeroed - unless the GPOS
  // has a kern feature of its own. A kern table beside it is left out either way.
  // (HarfBuzz 10.2.0, from precedence_probe.py.)
  Bytes gdef = gdef_one_class(3, 3);
  Bytes kerx = kerx_table({kerx_pairs({{1, 2, -100}})});
  Bytes kern = kern_format0({{1, 2, -50}});
  Bytes gsub = layout_table("latn", -1, {{"liga", {}}}, {});
  auto run = [&](const char * gpos_feature) {
    return shape_bytes(small_font({{kGSUB, gsub},
        {kGPOS, layout_table("latn", -1, {{gpos_feature, {}}}, {})},
        {GFNT_TAG('G', 'D', 'E', 'F'), gdef}, {GFNT_TAG('k', 'e', 'r', 'x'), kerx},
        {GFNT_TAG('k', 'e', 'r', 'n'), kern}}), cps("ABC"));
  };
  Glyphs plain = run("ccmp");
  Glyphs kerning = run("kern");

  ASSERT_EQ(plain.size(), 3u);
  EXPECT_EQ(plain[0].x_advance, 500);   // neither the kerx nor the kern table
  EXPECT_EQ(plain[2].x_advance, 500);   // the mark keeps its width
  ASSERT_EQ(kerning.size(), 3u);
  EXPECT_EQ(kerning[0].x_advance, 500);
  EXPECT_EQ(kerning[2].x_advance, 0);
}

TEST(ShapeKhmer, TheKhmerShaperIsUsedForAFontWithOnlyLatnLayoutToo) {
  // Its liga is switched off, whichever script the font's GSUB is for.
  // (HarfBuzz 10.2.0.)
  Font font(small_font({{kGSUB, layout_table("latn", -1, {{"liga", {0}}},
      {{1, 0, single_delta({1}, 1)}})}}, 8, {{0x1780, 1}}));
  Glyphs g;
  Request request;
  request.script = "khmr";
  ASSERT_EQ(shape(font, V{0x1780}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 1u);
  EXPECT_EQ(g[0].glyph, 1u);
}

TEST(ShapeMorx, AThaiMarkKeepsItsWidthAndAKernSkipsItBecauseItIsClassed) {
  // The Thai shaper is replaced by the default one, but its refusal to zero or
  // place marks stays, while the mark is still a mark to the kerning, which pairs
  // the base with the glyph after it. (HarfBuzz 10.2.0.)
  Bytes sub = morx_subtable(4, 0, 1, lookup6({{9, 9}}));
  Font font(small_font({{GFNT_TAG('m', 'o', 'r', 'x'), morx_table(1, {}, {sub})},
      {GFNT_TAG('k', 'e', 'r', 'n'), kern_format0({{1, 2, -50}})}}, 40,
      {{0xE01, 1}, {0xE31, 3}, {0xE02, 2}}));
  ASSERT_EQ(font.result, GFNT_OK);
  Glyphs g;
  Request request;
  request.script = "thai";
  ASSERT_EQ(shape(font, V{0xE01, 0xE31, 0xE02}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 3u);
  EXPECT_EQ(g[1].x_advance, 500);
  EXPECT_EQ(g[1].x_offset, 0);
  EXPECT_EQ(g[0].x_advance, 475);
}

namespace {

// A ligature subtable: first glyph, the rest of its components, the glyph made.
struct HandLig {
  uint16_t first;
  std::vector<uint16_t> rest;
  uint16_t out;
};

Bytes lig_subtable(std::vector<HandLig> ligs) {
  std::vector<uint16_t> firsts;
  for (const HandLig & l : ligs) {
    if (std::find(firsts.begin(), firsts.end(), l.first) == firsts.end()) {
      firsts.push_back(l.first);
    }
  }
  std::sort(firsts.begin(), firsts.end());
  std::vector<Bytes> sets;
  for (uint16_t f : firsts) {
    std::vector<Bytes> items;
    for (const HandLig & l : ligs) {
      if (l.first == f) {
        Bytes item;
        gfnttest::put_u16(item, l.out);
        gfnttest::put_u16(item, static_cast<uint16_t>(l.rest.size() + 1));
        for (uint16_t c : l.rest) {
          gfnttest::put_u16(item, c);
        }
        items.push_back(item);
      }
    }
    Bytes set;
    gfnttest::put_u16(set, static_cast<uint16_t>(items.size()));
    size_t at = 2 + 2 * items.size();
    for (const Bytes & i : items) {
      gfnttest::put_u16(set, static_cast<uint16_t>(at));
      at += i.size();
    }
    for (const Bytes & i : items) {
      set.insert(set.end(), i.begin(), i.end());
    }
    sets.push_back(set);
  }
  Bytes coverage;
  gfnttest::put_u16(coverage, 1);
  gfnttest::put_u16(coverage, static_cast<uint16_t>(firsts.size()));
  for (uint16_t f : firsts) {
    gfnttest::put_u16(coverage, f);
  }
  Bytes out;
  gfnttest::put_u16(out, 1);
  size_t header = 6 + 2 * firsts.size();
  gfnttest::put_u16(out, static_cast<uint16_t>(header));
  gfnttest::put_u16(out, static_cast<uint16_t>(firsts.size()));
  size_t at = header + coverage.size();
  for (const Bytes & s : sets) {
    gfnttest::put_u16(out, static_cast<uint16_t>(at));
    at += s.size();
  }
  out.insert(out.end(), coverage.begin(), coverage.end());
  for (const Bytes & s : sets) {
    out.insert(out.end(), s.begin(), s.end());
  }
  return out;
}

// KA 1, the halant 2, RA 3, ZWJ 4, the U matra 5; the script block begins at `base`.
V shape_indic_run(const char * layout_script, const char * feature,
    const Bytes & lookup_sub, uint32_t base, const char * script,
    const std::vector<uint32_t> & text, uint16_t lookup_type = 4) {
  Font font(small_font({{kGSUB, layout_table(layout_script, -1,
      {{feature, {0}}}, {{lookup_type, 0, lookup_sub}})}}, 40,
      {{base + 0x15, 1}, {base + 0x4D, 2}, {base + 0x30, 3}, {0x200D, 4},
          {base + 0x41, 5}}));
  EXPECT_EQ(font.result, GFNT_OK);
  Glyphs g;
  Request request;
  request.script = script;
  EXPECT_EQ(shape(font, text, request, &g), GFNT_OK);
  return ids(g);
}

}  // namespace

TEST(ShapeIndic, CjctReachesAJoinerStandingAlone) {
  // The feature is global, so even a lone ZWJ is substituted (and so not hidden).
  Bytes single;
  gfnttest::put_u16(single, 2);
  gfnttest::put_u16(single, 8);
  gfnttest::put_u16(single, 1);
  gfnttest::put_u16(single, 30);
  gfnttest::put_u16(single, 1);
  gfnttest::put_u16(single, 1);
  gfnttest::put_u16(single, 4);
  EXPECT_EQ(shape_indic_run("dev2", "cjct", single, 0x900, "deva", {0x200D}, 1),
      (V{30}));
}

TEST(ShapeIndic, AnOldSpecHalantMovesAfterTheLastConsonantEvenBeforeAFinalHalantButNotInKannada) {
  // KA H KA H with a pstf ligature of KA H (30) and one of H KA (31): the first
  // halant goes after the second consonant in every old-spec script but Kannada,
  // where a halant at the end keeps it where it is. (HarfBuzz 10.2.0.)
  Bytes sub = lig_subtable({{1, {2}, 30}, {2, {1}, 31}});
  EXPECT_EQ(shape_indic_run("deva", "pstf", sub, 0x900, "deva",
                {0x915, 0x94D, 0x915, 0x94D}), (V{1, 30, 2}));
  EXPECT_EQ(shape_indic_run("knda", "pstf", sub, 0xC80, "knda",
                {0xC95, 0xCCD, 0xC95, 0xCCD}), (V{1, 31, 2}));
}

TEST(ShapeIndic, AnOldSpecNuktaBeforeAHalantTakesTheNextConsonantsPositionBeforeTheHalantMoves) {
  // Odia KA NUKTA H KA I with blwf ligatures of H KA (31, which makes the second
  // KA a below-base form) and I NUKTA (30): the nukta and halant take the KA's
  // position before the halant moves behind it, so the above-base I sorts ahead
  // of the nukta. (HarfBuzz 10.2.0.)
  Bytes sub = lig_subtable({{2, {1}, 31}, {7, {6}, 30}});
  Font font(small_font({{kGSUB, layout_table("orya", -1, {{"blwf", {0}}},
      {{4, 0, sub}})}}, 40,
      {{0xB15, 1}, {0xB4D, 2}, {0xB30, 3}, {0x200D, 4}, {0xB41, 5},
          {0xB3C, 6}, {0xB3F, 7}}));
  EXPECT_EQ(font.result, GFNT_OK);
  Glyphs g;
  Request request;
  request.script = "orya";
  EXPECT_EQ(shape(font, {0xB15, 0xB3C, 0xB4D, 0xB15, 0xB3F}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{1, 30, 1, 2}));
}

TEST(ShapeIndic, ASignUGoesBeforeAVatuFormInTeluguAndAfterItInDevanagari) {
  // KA H KA U with a vatu ligature of H KA (30): the second KA is below the base in
  // both. A Telugu sign U belongs before the below-base forms and a Devanagari one
  // after them. (HarfBuzz 10.2.0.)
  Bytes sub = lig_subtable({{2, {1}, 30}});
  EXPECT_EQ(shape_indic_run("tel2", "vatu", sub, 0xC00, "tel2",
                {0xC15, 0xC4D, 0xC15, 0xC41}), (V{1, 5, 30}));
  EXPECT_EQ(shape_indic_run("dev2", "vatu", sub, 0x900, "deva",
                {0x915, 0x94D, 0x915, 0x941}), (V{1, 30, 5}));
}

TEST(ShapeIndic, AKannadaSyllableStartingRaHalantZwjIsShapedAsRaZwjHalant) {
  // A cjct ligature of RA ZWJ H (30) matches RA H ZWJ in Kannada. (HarfBuzz 10.2.0.)
  Bytes sub = lig_subtable({{3, {4, 2}, 30}});
  EXPECT_EQ(shape_indic_run("knda", "cjct", sub, 0xC80, "knda",
                {0xCB0, 0xCCD, 0x200D}), (V{30}));
}

TEST(ShapeIndic, AnOldSpecFontGivesBlwfToNoConsonantButRa) {
  // KA H KA H ZWJ KA with blwf ligatures of KA H (30) and H KA (31), which make
  // KA a below-base form: nothing is substituted, as HarfBuzz 10.2.0 has it.
  Bytes sub = lig_subtable({{1, {2}, 30}, {2, {1}, 31}});
  V out = shape_indic_run("deva", "blwf", sub, 0x900, "deva",
      {0x915, 0x94D, 0x915, 0x94D, 0x200D, 0x915});
  for (uint16_t id : out) {
    EXPECT_NE(id, 30u);
    EXPECT_NE(id, 31u);
  }
}

TEST(ShapeIndic, ARephIsProbedWithTwoGlyphsAndAConsonantWithoutRaCanFormOne) {
  // Telugu KA H ZWJ with an rphf ligature of KA H (30): the font is asked about
  // the first two glyphs only, so the KA is taken for a reph. (HarfBuzz 10.2.0.)
  Bytes sub = lig_subtable({{1, {2}, 30}});
  EXPECT_EQ(shape_indic_run("tel2", "rphf", sub, 0xC00, "tel2",
                {0xC15, 0xC4D, 0x200D}), (V{30}));
}

TEST(ShapeIndic, AHalantThatStartsASyllableWithABaseIsNotFormedIntoAReph) {
  // Devanagari H KA H KA with an rphf ligature of H KA (30): no reph is formed.
  // (HarfBuzz 10.2.0.)
  Bytes sub = lig_subtable({{2, {1}, 30}});
  V out = shape_indic_run("dev2", "rphf", sub, 0x900, "deva",
      {0x94D, 0x915, 0x94D, 0x915});
  for (uint16_t id : out) {
    EXPECT_NE(id, 30u);
  }
}

namespace {

/** Format 1 of a multiple substitution: one glyph and what it becomes. */
Bytes multiple_subst(uint16_t from, const std::vector<uint16_t> & to) {
  Bytes out;
  for (uint16_t v : {uint16_t(1), uint16_t(8), uint16_t(1), uint16_t(14), uint16_t(1),
           uint16_t(1), from, static_cast<uint16_t>(to.size())}) {
    gfnttest::put_u16(out, v);
  }
  for (uint16_t v : to) {
    gfnttest::put_u16(out, v);
  }
  return out;
}

struct IndicFont {
  std::vector<std::vector<HandLig>> lookups;   // ligature lookups, in lookup order
  std::vector<HandFeature> features;           // sorted by tag
  uint16_t first_flags = 0;                    // the first lookup's flags
};

// The glyphs: KA 1, TA 2, RA 3, the halant 6, the nukta 8, a left-hand matra 9 (`matra` is
// its offset in the block: 0x3F or 0x47), the ZWNJ 7.
Glyphs shape_indic_font(const IndicFont & made, const char * layout_script, uint32_t base,
    const char * script, uint32_t matra, const std::vector<uint32_t> & text) {
  std::vector<HandLookup> lookups;
  for (const std::vector<HandLig> & ligs : made.lookups) {
    lookups.push_back({4, lookups.empty() ? made.first_flags : uint16_t(0), lig_subtable(ligs)});
  }
  Font font(small_font({{kGSUB, layout_table(layout_script, -1, made.features, lookups)}}, 40,
      {{base + 0x15, 1}, {base + 0x24, 2}, {base + 0x30, 3}, {base + 0x4D, 6},
          {base + 0x3C, 8}, {base + matra, 9}, {0x200C, 7}}));
  EXPECT_EQ(font.result, GFNT_OK);
  Glyphs g;
  Request request;
  request.script = script;
  EXPECT_EQ(shape(font, text, request, &g), GFNT_OK);
  return g;
}

}  // namespace

// The expected glyphs of the tests below are HarfBuzz 10.2.0's.

TEST(ShapeIndic, AVatuFormIsBelowTheBaseEvenWhenThereIsAPostBaseFormToo) {
  // KA H RA E, where RA H has a form. Under `pstf` alone the RA is written after the KA, so
  // the matra goes in front of the halant; under `vatu` as well, the RA is below.
  const std::vector<uint32_t> text = {0x915, 0x94D, 0x930, 0x947};
  const std::vector<std::vector<HandLig>> lookups = {{{3, {6}, 30}}, {{1, {6}, 28}}};

  EXPECT_EQ(ids(shape_indic_font({lookups, {{"half", {1}}, {"pstf", {0}}}}, "dev2", 0x900,
                "deva", 0x47, text)), (V{1, 9, 6, 3}));
  EXPECT_EQ(ids(shape_indic_font({lookups, {{"half", {1}}, {"pstf", {0}}, {"vatu", {0}}}},
                "dev2", 0x900, "deva", 0x47, text)), (V{1, 6, 3, 9}));
  EXPECT_EQ(ids(shape_indic_font({lookups, {{"half", {1}}, {"pref", {0}}, {"vatu", {0}}}},
                "dev2", 0x900, "deva", 0x47, text)), (V{1, 6, 3, 9}));
  EXPECT_EQ(ids(shape_indic_font({lookups, {{"half", {1}}, {"pstf", {0}}, {"vatu", {0}}}},
                "deva", 0x900, "deva", 0x47, text)), (V{1, 30, 9}));
}

TEST(ShapeIndic, AConsonantLoclMadeOneWithItsHalantGoesWithTheConsonantAfterIt) {
  // Oriya TA H KA H RA H TA: `locl` makes RA H one glyph (31), which stands between two
  // consonants and keeps its place there, with either script tag.
  const IndicFont made = {{{{3, {6}, 31}}, {{1, {6}, 30}, {2, {6}, 22}}},
      {{"blwf", {1}}, {"locl", {0}}}};
  const std::vector<uint32_t> text = {0xB24, 0xB4D, 0xB15, 0xB4D, 0xB30, 0xB4D, 0xB24};

  EXPECT_EQ(ids(shape_indic_font(made, "ory2", 0xB00, "orya", 0x47, text)),
      (V{2, 6, 30, 31, 2}));
  EXPECT_EQ(ids(shape_indic_font(made, "orya", 0xB00, "orya", 0x47, text)),
      (V{2, 30, 31, 22}));
}

TEST(ShapeIndic, AHalantThatStartsASyllableCanBeTheFirstOfARephPair) {
  // Bengali H KA H with an `rphf` (and `blwf`) ligature of H KA, and H TA H RA with one of
  // H TA: the font says what it forms a reph from, and it is the halant and the letter.
  EXPECT_EQ(ids(shape_indic_font({{{{6, {1}, 28}}}, {{"blwf", {0}}, {"rphf", {0}}}}, "bng2",
                0x980, "beng", 0x47, {0x9CD, 0x995, 0x9CD})), (V{28, 6}));
  const Glyphs g = shape_indic_font({{{{3, {6}, 22}, {6, {2}, 33}}},
      {{"rphf", {0}}, {"vatu", {0}}}}, "beng", 0x980, "beng", 0x47,
      {0x9CD, 0x9A4, 0x9CD, 0x9B0});
  ASSERT_EQ(ids(g), (V{33, 6, 3}));
  EXPECT_EQ(g[0].cluster, 0u);
  EXPECT_EQ(g[1].cluster, 0u);
  EXPECT_EQ(g[2].cluster, 3u);
}

TEST(ShapeIndic, AZwnjStopsHalfFormsWhereItStandsAfterTheMatrasAreReordered) {
  // Left-hand matras with a ZWNJ between them, and `half` ligatures of a matra and a nukta
  // (30) and of the ZWNJ and a matra (31). The order the matras end in decides which of
  // them the ZWNJ is after.
  const IndicFont made = {{{{7, {9}, 31}, {9, {8}, 30}}}, {{"half", {0}}}};

  EXPECT_EQ(ids(shape_indic_font(made, "dev2", 0x900, "deva", 0x3F,
                {0x93F, 0x200C, 0x93F, 0x93C})), (V{9, 8, 9}));
  EXPECT_EQ(ids(shape_indic_font(made, "dev2", 0x900, "deva", 0x3F,
                {0x93F, 0x93F, 0x200C, 0x93F})), (V{9, 9, 31}));
}

TEST(ShapeIndic, TheClustersMergeByTheOrderTheMatrasAreWrittenIn) {
  // Tamil TA H KA E, where `locl` makes three glyphs of the matra and KA is post-base: the
  // three are written in the opposite order, and the KA is in the cluster of the rest.
  Font font(small_font({{kGSUB, layout_table("tml2", -1, {{"locl", {0}}, {"pstf", {1}}},
      {{2, 0, multiple_subst(9, {23, 29, 25})}, {4, 0, lig_subtable({{1, {6}, 30}})}})}}, 40,
      {{0xBA4, 2}, {0xBCD, 6}, {0xB95, 1}, {0xBC7, 9}}));
  ASSERT_EQ(font.result, GFNT_OK);
  Glyphs g;
  Request request;
  request.script = "taml";
  ASSERT_EQ(shape(font, {0xBA4, 0xBCD, 0xB95, 0xBC7}, request, &g), GFNT_OK);
  ASSERT_EQ(ids(g), (V{25, 29, 23, 2, 6, 1}));
  for (const auto & one : g) {
    EXPECT_EQ(one.cluster, 0u);
  }
}

TEST(ShapeIndic, ASplitLeftMatraMergesTheClustersOfAllItCrossed) {
  // Oriya RA H YA H RA E, where `ccmp` makes three glyphs of the matra and one (30) of the
  // first RA H, and the last RA is post-base. The matra's glyphs are in the opposite order,
  // and the RA they were typed with is in their cluster still.
  Font font(small_font({{kGSUB, layout_table("ory2", -1, {{"ccmp", {0, 2}}, {"pstf", {1}}},
      {{2, 0, multiple_subst(9, {31, 23, 25})}, {4, 0, lig_subtable({{3, {6}, 34}})},
          {4, 0, lig_subtable({{3, {6}, 30}})}})}}, 40,
      {{0xB30, 3}, {0xB4D, 6}, {0xB2F, 4}, {0xB47, 9}}));
  ASSERT_EQ(font.result, GFNT_OK);
  Glyphs g;
  Request request;
  request.script = "orya";
  ASSERT_EQ(shape(font, {0xB30, 0xB4D, 0xB2F, 0xB4D, 0xB30, 0xB47}, request, &g), GFNT_OK);
  ASSERT_EQ(ids(g), (V{25, 23, 31, 30, 4, 6, 3}));
  for (const auto & one : g) {
    EXPECT_EQ(one.cluster, 0u);
  }
}

TEST(ShapeIndic, AMarkBehindAZwnjStaysInTheClusterOfItsLeftMatra) {
  // Devanagari KA ZWNJ I U, KA ZWNJ I nukta U and KA I ZWNJ I U: the ZWNJ begins a cluster.
  // What was typed in one with the matra goes with it; what follows a second matra does not.
  Font font(small_font({{kGSUB, layout_table("dev2", -1, {{"abvs", {0}}},
      {{4, 0, lig_subtable({{30, {31}, 32}})}})}}, 40,
      {{0x915, 1}, {0x93F, 9}, {0x941, 5}, {0x93C, 8}, {0x200C, 7}}));
  ASSERT_EQ(font.result, GFNT_OK);
  const struct {
    std::vector<uint32_t> text;
    V glyphs;
    uint32_t last;
  } cases[] = {
      {{0x915, 0x200C, 0x93F, 0x941}, {9, 1, 5}, 0},
      {{0x915, 0x200C, 0x93F, 0x93C, 0x941}, {9, 8, 1, 5}, 0},
      {{0x915, 0x93F, 0x200C, 0x93F, 0x941}, {9, 9, 1, 5}, 2},
  };
  for (const auto & c : cases) {
    Glyphs g;
    Request request;
    request.script = "deva";
    ASSERT_EQ(shape(font, c.text, request, &g), GFNT_OK);
    ASSERT_EQ(ids(g), c.glyphs);
    EXPECT_EQ(g.back().cluster, c.last) << c.text.size();
    EXPECT_EQ(g.front().cluster, 0u);
  }
}

TEST(ShapeIndic, AKannadaHalantLoclHasLigatedDoesNotChangePlacesWithAZwj) {
  // RA H ZWJ KA I, old-spec, with a `ccmp` ligature of H KA (23, over the joiner) and a
  // `pref` one of 23 and I (26): the pair is not next to each other, so 26 is not formed.
  Font font(small_font({{kGSUB, layout_table("knda", -1, {{"ccmp", {0}}, {"pref", {1}}},
      {{4, 0, lig_subtable({{6, {1}, 23}})}, {4, 0, lig_subtable({{23, {9}, 26}})}})}}, 40,
      {{0xCB0, 3}, {0xCCD, 6}, {0x200D, 7}, {0xC95, 1}, {0xCBF, 9}}));
  ASSERT_EQ(font.result, GFNT_OK);
  Glyphs g;
  Request request;
  request.script = "knda";
  ASSERT_EQ(shape(font, {0xCB0, 0xCCD, 0x200D, 0xC95, 0xCBF}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{3, 23, 9}));
}

TEST(ShapeIndic, APrefCandidateIsJudgedByItsFirstGlyphOnly) {
  // Telugu TA H RA H KA, old-spec. `rkrf` ligates the RA and KA the reordering has put side
  // by side (30, over the halant, a mark its flags ignore), and that is the glyph the `pref`
  // pair begins with: it goes before the base.
  EXPECT_EQ(ids(shape_indic_font({{{{3, {1}, 30}}, {{1, {6}, 29}, {3, {6}, 26}}},
                {{"pref", {1}}, {"rkrf", {0}}}, 8}, "telu", 0xC00, "telu", 0x47,
                {0xC24, 0xC4D, 0xC30, 0xC4D, 0xC15})), (V{30, 2, 6, 6}));
}

TEST(ShapeIndic, AnyNumberOfJoinersCanPrecedeAMatra) {
  // Five ZWJ and a sign U with a cjct ligature of ZWJ ZWJ (30): all of them are
  // one syllable, so the ligature forms twice and then once more for the sixth
  // glyph... here two pairs and the sign. (HarfBuzz 10.2.0.)
  Bytes sub = lig_subtable({{4, {4}, 30}});
  EXPECT_EQ(shape_indic_run("dev2", "cjct", sub, 0x900, "deva",
                {0x200D, 0x200D, 0x200D, 0x200D, 0x941}), (V{30, 30, 5}));
}

TEST(ShapeIndic, ALeftMatraMergesTheClustersItMovedAcrossIncludingTheBase) {
  // Bengali KA ZWNJ E H with abvs ligatures of E KA (30) and ZWNJ H (31): the
  // matra moved over the KA and the ZWNJ, so everything is in cluster 0.
  // (HarfBuzz 10.2.0.)
  Bytes sub = lig_subtable({{6, {1}, 30}, {7, {2}, 31}});
  Font font(small_font({{kGSUB, layout_table("bng2", -1, {{"abvs", {0}}},
      {{4, 0, sub}})}}, 40,
      {{0x995, 1}, {0x9CD, 2}, {0x9C7, 6}, {0x200C, 7}}));
  EXPECT_EQ(font.result, GFNT_OK);
  Glyphs g;
  Request request;
  request.script = "beng";
  EXPECT_EQ(shape(font, {0x995, 0x200C, 0x9C7, 0x9CD}, request, &g), GFNT_OK);
  ASSERT_EQ(g.size(), 2u);
  EXPECT_EQ(ids(g), (V{30, 31}));
  EXPECT_EQ(g[0].cluster, 0u);
  EXPECT_EQ(g[1].cluster, 0u);
}

TEST(ShapeIndic, ALeftMatraGoesBeforeAZnjAfterTheHalantButAfterAZwj) {
  // Devanagari U H ZWNJ I with abvs ligatures of U H (30) and I ZWNJ (31): the
  // matra I is put after the halant and ahead of the ZWNJ. (HarfBuzz 10.2.0.)
  Bytes sub = lig_subtable({{5, {2}, 30}, {6, {7}, 31}});
  Font font(small_font({{kGSUB, layout_table("dev2", -1, {{"abvs", {0}}},
      {{4, 0, sub}})}}, 40,
      {{0x915, 1}, {0x94D, 2}, {0x941, 5}, {0x93F, 6}, {0x200C, 7}}));
  EXPECT_EQ(font.result, GFNT_OK);
  Glyphs g;
  Request request;
  request.script = "deva";
  EXPECT_EQ(shape(font, {0x941, 0x94D, 0x200C, 0x93F}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{30, 31}));
}

TEST(ShapeIndic, AnOldSpecRaIsGivenBlwfOnlyWhenItsHalantIsNotFollowedByAZwj) {
  // RA H ZWJ KA with a blwf substitution of RA (to 30): the ZWJ asks for an
  // explicit half form and the Ra is left alone. (HarfBuzz 10.2.0.)
  Bytes single;
  gfnttest::put_u16(single, 2);
  gfnttest::put_u16(single, 8);
  gfnttest::put_u16(single, 1);
  gfnttest::put_u16(single, 30);
  gfnttest::put_u16(single, 1);
  gfnttest::put_u16(single, 1);
  gfnttest::put_u16(single, 3);
  V with_zwj = shape_indic_run("deva", "blwf", single, 0x900, "deva",
      {0x930, 0x94D, 0x200D, 0x915}, 1);
  V without = shape_indic_run("deva", "blwf", single, 0x900, "deva",
      {0x930, 0x94D, 0x915}, 1);
  ASSERT_FALSE(with_zwj.empty());
  ASSERT_FALSE(without.empty());
  EXPECT_EQ(with_zwj[0], 3u);
  EXPECT_EQ(without[0], 30u);
}

namespace {

struct Lang {
  GFNT_Result result;
  GFNT_Tag script;
  GFNT_Tag language;
  bool found;
};

Lang bcp47(const char * tag) {
  Lang l{GFNT_OK, 99, 99, true};

  l.result = gfnt_language_from_bcp47(tag, strlen(tag), &l.script, &l.language, &l.found);
  return l;
}

}  // namespace

TEST(Bcp47Language, ALanguageGivesItsOpenTypeTagAndUsualScript) {
  Lang l = bcp47("tr");
  EXPECT_EQ(l.result, GFNT_OK);
  EXPECT_TRUE(l.found);
  EXPECT_EQ(l.language, GFNT_TAG('T', 'R', 'K', ' '));
  EXPECT_EQ(l.script, GFNT_TAG('l', 'a', 't', 'n'));
  l = bcp47("ja-JP");
  EXPECT_EQ(l.language, GFNT_TAG('J', 'A', 'N', ' '));
  EXPECT_EQ(l.script, GFNT_TAG('k', 'a', 'n', 'a'));
  l = bcp47("ko");
  EXPECT_EQ(l.language, GFNT_TAG('K', 'O', 'R', ' '));
  EXPECT_EQ(l.script, GFNT_TAG('h', 'a', 'n', 'g'));
  l = bcp47("ar");
  EXPECT_EQ(l.language, GFNT_TAG('A', 'R', 'A', ' '));
  EXPECT_EQ(l.script, GFNT_TAG('a', 'r', 'a', 'b'));
  l = bcp47("lo");
  EXPECT_EQ(l.script, GFNT_TAG('l', 'a', 'o', ' '));
}

TEST(Bcp47Language, TheTagIsReadWithoutRegardToCaseAndPrivateUseIsIgnored) {
  Lang a = bcp47("EN-us-X-foo");
  EXPECT_EQ(a.result, GFNT_OK);
  EXPECT_TRUE(a.found);
  EXPECT_EQ(a.language, GFNT_TAG('E', 'N', 'G', ' '));
  Lang b = bcp47("en");
  EXPECT_EQ(a.language, b.language);
  EXPECT_EQ(a.script, b.script);
  Lang c = bcp47("sr-latn");
  EXPECT_EQ(c.language, GFNT_TAG('S', 'R', 'B', ' '));
  EXPECT_EQ(c.script, GFNT_TAG('l', 'a', 't', 'n'));
  EXPECT_EQ(bcp47("sr-Cyrl").script, GFNT_TAG('c', 'y', 'r', 'l'));
  EXPECT_EQ(bcp47("sr").script, GFNT_TAG('c', 'y', 'r', 'l'));
}

TEST(Bcp47Language, ChineseIsSplitByScriptThenRegion) {
  const GFNT_Tag zhs = GFNT_TAG('Z', 'H', 'S', ' ');
  const GFNT_Tag zht = GFNT_TAG('Z', 'H', 'T', ' ');
  const GFNT_Tag zhh = GFNT_TAG('Z', 'H', 'H', ' ');

  EXPECT_EQ(bcp47("zh").language, zhs);
  EXPECT_EQ(bcp47("zh-Hans").language, zhs);
  EXPECT_EQ(bcp47("zh-CN").language, zhs);
  EXPECT_EQ(bcp47("zh-SG").language, zhs);
  EXPECT_EQ(bcp47("zh-Hant").language, zht);
  EXPECT_EQ(bcp47("zh-TW").language, zht);
  EXPECT_EQ(bcp47("zh-Hant-TW").language, zht);
  EXPECT_EQ(bcp47("zh-HK").language, zhh);
  EXPECT_EQ(bcp47("zh-MO").language, zhh);
  EXPECT_EQ(bcp47("zh-Hant-HK").language, zhh);
  EXPECT_EQ(bcp47("zh-Hans-HK").language, zhs);   // the script outranks the region
  EXPECT_EQ(bcp47("zh-Hant-CN").language, zht);
  EXPECT_EQ(bcp47("yue").language, zhh);
  EXPECT_EQ(bcp47("zh-yue").language, zhh);
  EXPECT_EQ(bcp47("zh-Hant").script, GFNT_TAG('h', 'a', 'n', 'i'));
  EXPECT_EQ(bcp47("zh").script, GFNT_TAG('h', 'a', 'n', 'i'));
}

TEST(Bcp47Language, AnUnknownButWellFormedLanguageIsNotFoundAndAScriptSubtagStillCounts) {
  Lang l = bcp47("qaa");
  EXPECT_EQ(l.result, GFNT_OK);
  EXPECT_FALSE(l.found);
  EXPECT_EQ(l.language, 0u);
  EXPECT_EQ(l.script, 0u);
  l = bcp47("qaa-Arab");
  EXPECT_FALSE(l.found);
  EXPECT_EQ(l.script, GFNT_TAG('a', 'r', 'a', 'b'));
  l = bcp47("x-private");
  EXPECT_EQ(l.result, GFNT_OK);
  EXPECT_FALSE(l.found);
  EXPECT_EQ(bcp47("ro-MD").language, GFNT_TAG('M', 'O', 'L', ' '));
  EXPECT_EQ(bcp47("ro").language, GFNT_TAG('R', 'O', 'M', ' '));
}

TEST(Bcp47Language, AMalformedTagIsRefused) {
  for (const char * bad : {"", "e", "en-", "-en", "en--US", "en_US", "en-US-toolongsubtag", "e n", "12", "en-\xc3\xa9"}) {
    Lang l = bcp47(bad);
    EXPECT_EQ(l.result, GFNT_ERR_INVALID) << bad;
    EXPECT_FALSE(l.found) << bad;
  }
  GFNT_Tag s = 0;
  GFNT_Tag g = 0;
  bool f = false;
  EXPECT_EQ(gfnt_language_from_bcp47(nullptr, 2, &s, &g, &f), GFNT_ERR_INVALID);
  EXPECT_EQ(gfnt_language_from_bcp47("en", 2, nullptr, &g, &f), GFNT_ERR_INVALID);
  // The length bounds the read: an unterminated buffer is fine.
  const char buf[] = {'t', 'r', 'X'};
  EXPECT_EQ(gfnt_language_from_bcp47(buf, 2, &s, &g, &f), GFNT_OK);
  EXPECT_EQ(g, GFNT_TAG('T', 'R', 'K', ' '));
}

// --- capitals and positions, and their synthetic forms (CSS Fonts 4, 6.4 and 6.5) --------

namespace {

struct Synth {
  uint32_t glyph, cluster;
  int32_t x_advance, x_offset, y_offset;
  uint8_t synthetic;
};

struct SynthRun {
  std::vector<Synth> glyphs;
  GFNT_F2Dot14 small_caps_scale = 0, position_scale = 0;
};

struct SynthRequest {
  GFNT_ShapeCaps caps = GFNT_CAPS_NORMAL;
  GFNT_ShapePosition position = GFNT_POSITION_NORMAL;
  unsigned forbid = 0;
  GFNT_F26Dot6 px = 0;
  const char * language = nullptr;
  std::vector<GFNT_ShapeFeature> features;
  GFNT_Direction direction = GFNT_DIRECTION_LTR;
};

SynthRun shape_synth(const std::vector<uint8_t> & bytes, const std::vector<uint32_t> & text, const SynthRequest & r) {
  Font font(bytes);
  EXPECT_EQ(font.result, GFNT_OK);
  GFNT_ShapeOptions o{};
  o.script = GFNT_TAG('l', 'a', 't', 'n');
  o.language = r.language ? tag4(r.language) : 0;
  o.direction = r.direction;
  o.features = r.features.empty() ? nullptr : r.features.data();
  o.feature_count = r.features.size();
  o.caps = r.caps;
  o.position = r.position;
  o.forbid_synthesis = r.forbid;
  o.font_size_px = r.px;
  GFNT_ShapedRun run{};
  SynthRun out;
  EXPECT_EQ(gfnt_face_shape(font.face, text.data(), text.size(), &o, nullptr, &run, nullptr), GFNT_OK);
  for (size_t i = 0; i < run.count; ++i) {
    const GFNT_ShapedGlyph & g = run.glyphs[i];
    out.glyphs.push_back({g.glyph, g.cluster, g.x_advance, g.x_offset, g.y_offset, g.synthetic});
  }
  out.small_caps_scale = run.small_caps_scale;
  out.position_scale = run.position_scale;
  gfnt_shaped_run_free(&run);
  return out;
}

// Glyphs 1 to 19 are A to S, each 500 wide; `a` is glyph 20, `b` 21, U+0130 (capital I with dot) 22, U+00DF (sharp s) 23, `1` 24, U+0301
// (combining acute) 25, space 26.
std::vector<uint8_t> caps_font(const std::vector<HandFeature> & features = {}, const std::vector<HandLookup> & lookups = {},
    bool os2 = false) {
  std::vector<gfnttest::Table> extra;
  if (!features.empty()) {
    extra.push_back({kGSUB, layout_table("latn", -1, features, lookups)});
  }
  if (os2) {
    extra.push_back({GFNT_TAG('O', 'S', '/', '2'), gfnttest::build_os2()});  // x-height 500, cap height 700
  }
  return small_font(extra, 30, {{'a', 20}, {'b', 21}, {0x130, 22}, {0xDF, 23}, {'1', 24}, {0x301, 25}, {' ', 26}});
}

SynthRequest R(GFNT_ShapeCaps caps, GFNT_ShapePosition position = GFNT_POSITION_NORMAL, unsigned forbid = 0) {
  SynthRequest r;
  r.caps = caps;
  r.position = position;
  r.forbid = forbid;
  return r;
}

std::vector<uint32_t> u32(std::initializer_list<uint32_t> l) {
  return std::vector<uint32_t>(l);
}

}  // namespace

TEST(ShapeSynthesis, AFaceWithNoSmallCapitalsHasItsLowercaseLettersMappedToUppercaseAndDrawnSmaller) {
  // No OS/2: the scale is 0.7 (11469 in 2.14), and a 500 advance is 350.
  SynthRun r = shape_synth(caps_font(), cps("Aab1"), R(GFNT_CAPS_SMALL));
  ASSERT_EQ(r.glyphs.size(), 4u);
  EXPECT_EQ(r.glyphs[0].glyph, 1u);   // A, as it was
  EXPECT_EQ(r.glyphs[0].synthetic, 0u);
  EXPECT_EQ(r.glyphs[0].x_advance, 500);
  EXPECT_EQ(r.glyphs[1].glyph, 1u);   // a: A, smaller
  EXPECT_EQ(r.glyphs[1].cluster, 1u);
  EXPECT_EQ(r.glyphs[1].synthetic, GFNT_SYNTHETIC_SMALL_CAP);
  EXPECT_EQ(r.glyphs[1].x_advance, 350);
  EXPECT_EQ(r.glyphs[2].glyph, 2u);   // b: B
  EXPECT_EQ(r.glyphs[2].cluster, 2u);
  EXPECT_EQ(r.glyphs[3].glyph, 24u);  // 1 is caseless: never synthesized
  EXPECT_EQ(r.glyphs[3].synthetic, 0u);
  EXPECT_EQ(r.small_caps_scale, 11469);
}

TEST(ShapeSynthesis, TheScaleOfASyntheticSmallCapitalIsTheFacesXHeightOverItsCapHeight) {
  SynthRun r = shape_synth(caps_font({}, {}, true), cps("a"), R(GFNT_CAPS_SMALL));
  ASSERT_EQ(r.glyphs.size(), 1u);
  EXPECT_EQ(r.small_caps_scale, 11703);  // 500 / 700 in 2.14
  EXPECT_EQ(r.glyphs[0].x_advance, 357);
}

TEST(ShapeSynthesis, AFaceWithSmallCapitalsUsesThem) {
  // smcp: a (20) -> 27. all-small-caps on a face with smcp and no c2sc: the lowercase letters take the face's, the uppercase ones are synthetic.
  std::vector<uint8_t> font = caps_font({{"smcp", {0}}}, {{1, 0, single_delta({20}, 7)}});
  SynthRun small = shape_synth(font, cps("Aa"), R(GFNT_CAPS_SMALL));
  ASSERT_EQ(small.glyphs.size(), 2u);
  EXPECT_EQ(small.glyphs[1].glyph, 27u);
  EXPECT_EQ(small.glyphs[1].synthetic, 0u);
  EXPECT_EQ(small.small_caps_scale, 0);
  SynthRun all = shape_synth(font, cps("Aa"), R(GFNT_CAPS_ALL_SMALL));
  ASSERT_EQ(all.glyphs.size(), 2u);
  EXPECT_EQ(all.glyphs[0].synthetic, GFNT_SYNTHETIC_SMALL_CAP);
  EXPECT_EQ(all.glyphs[0].x_advance, 350);
  EXPECT_EQ(all.glyphs[1].glyph, 27u);
  EXPECT_EQ(all.glyphs[1].synthetic, 0u);
  // petite-caps on a face without pcap is small-caps
  SynthRun petite = shape_synth(font, cps("a"), R(GFNT_CAPS_PETITE));
  ASSERT_EQ(petite.glyphs.size(), 1u);
  EXPECT_EQ(petite.glyphs[0].glyph, 27u);
}

TEST(ShapeSynthesis, TurningTheFeatureOffLeavesAFaceThatHasItWithoutSmallCapitalsAndOneThatLacksItSynthetic) {
  // CSS Fonts 4, 6.5's example: `small-caps` with `'smcp' 0`.
  SynthRequest off = R(GFNT_CAPS_SMALL);
  off.features.push_back({GFNT_TAG('s', 'm', 'c', 'p'), 0, 0, GFNT_SHAPE_END});
  SynthRun has = shape_synth(caps_font({{"smcp", {0}}}, {{1, 0, single_delta({20}, 7)}}), cps("a"), off);
  ASSERT_EQ(has.glyphs.size(), 1u);
  EXPECT_EQ(has.glyphs[0].glyph, 20u);
  EXPECT_EQ(has.glyphs[0].synthetic, 0u);
  SynthRun lacks = shape_synth(caps_font(), cps("a"), off);
  ASSERT_EQ(lacks.glyphs.size(), 1u);
  EXPECT_EQ(lacks.glyphs[0].synthetic, GFNT_SYNTHETIC_SMALL_CAP);
}

TEST(ShapeSynthesis, ForbiddenSynthesisLeavesTheLowercaseLettersAsTheyAre) {
  SynthRun r = shape_synth(caps_font(), cps("a"), R(GFNT_CAPS_SMALL, GFNT_POSITION_NORMAL, GFNT_SYNTHESIS_NO_SMALL_CAPS));
  ASSERT_EQ(r.glyphs.size(), 1u);
  EXPECT_EQ(r.glyphs[0].glyph, 20u);
  EXPECT_EQ(r.glyphs[0].synthetic, 0u);
}

TEST(ShapeSynthesis, TheCaseMappingIsTheFullOneOfTheLanguage) {
  // Sharp s is two capital S, both of its cluster; a Turkish i is the capital I with a dot; a mark stays with its letter.
  SynthRun sharp = shape_synth(caps_font(), u32({0xDF}), R(GFNT_CAPS_SMALL));
  ASSERT_EQ(sharp.glyphs.size(), 2u);
  EXPECT_EQ(sharp.glyphs[0].glyph, 19u);
  EXPECT_EQ(sharp.glyphs[1].glyph, 19u);
  EXPECT_EQ(sharp.glyphs[1].cluster, 0u);
  EXPECT_EQ(sharp.glyphs[1].synthetic, GFNT_SYNTHETIC_SMALL_CAP);
  SynthRequest turkish = R(GFNT_CAPS_SMALL);
  turkish.language = "TRK";
  SynthRun i_tr = shape_synth(caps_font(), cps("i"), turkish);
  SynthRun i = shape_synth(caps_font(), cps("i"), R(GFNT_CAPS_SMALL));
  ASSERT_EQ(i_tr.glyphs.size(), 1u);
  ASSERT_EQ(i.glyphs.size(), 1u);
  EXPECT_EQ(i_tr.glyphs[0].glyph, 22u);
  EXPECT_EQ(i.glyphs[0].glyph, 9u);
  SynthRun mark = shape_synth(caps_font(), u32({'a', 0x301, 'A'}), R(GFNT_CAPS_SMALL));
  ASSERT_EQ(mark.glyphs.size(), 3u);
  EXPECT_EQ(mark.glyphs[1].glyph, 25u);
  EXPECT_EQ(mark.glyphs[1].synthetic, GFNT_SYNTHETIC_SMALL_CAP);
  EXPECT_EQ(mark.glyphs[2].synthetic, 0u);
}

TEST(ShapeSynthesis, RightToLeftTheStretchesAreInTheOrderTheyAreDrawn) {
  SynthRequest rtl = R(GFNT_CAPS_SMALL);
  rtl.direction = GFNT_DIRECTION_RTL;
  SynthRun r = shape_synth(caps_font(), cps("aB"), rtl);
  ASSERT_EQ(r.glyphs.size(), 2u);
  EXPECT_EQ(r.glyphs[0].cluster, 1u);
  EXPECT_EQ(r.glyphs[0].synthetic, 0u);
  EXPECT_EQ(r.glyphs[1].cluster, 0u);
  EXPECT_EQ(r.glyphs[1].synthetic, GFNT_SYNTHETIC_SMALL_CAP);
}

TEST(ShapeSynthesis, ARunWithAnyVisibleCharacterTheFaceHasNoSuperscriptForIsSyntheticThroughout) {
  // sups covers A and B (-> +10); a run of A, space and B has them all; A and C does not, and the A is synthetic too.
  std::vector<uint8_t> font = caps_font({{"sups", {0}}}, {{1, 0, single_delta({1, 2}, 10)}});
  SynthRun all = shape_synth(font, cps("A B"), R(GFNT_CAPS_NORMAL, GFNT_POSITION_SUPER));
  ASSERT_EQ(all.glyphs.size(), 3u);
  EXPECT_EQ(all.glyphs[0].glyph, 11u);
  EXPECT_EQ(all.glyphs[2].glyph, 12u);
  EXPECT_EQ(all.glyphs[0].synthetic, 0u);
  EXPECT_EQ(all.position_scale, 0);
  SynthRun some = shape_synth(font, cps("AC"), R(GFNT_CAPS_NORMAL, GFNT_POSITION_SUPER));
  ASSERT_EQ(some.glyphs.size(), 2u);
  EXPECT_EQ(some.glyphs[0].glyph, 1u);
  EXPECT_EQ(some.glyphs[0].synthetic, GFNT_SYNTHETIC_POSITION);
  EXPECT_EQ(some.glyphs[1].glyph, 3u);
  // Large text (no size given): two thirds, and up by 0.34 em; a subscript down by 0.20 em.
  EXPECT_EQ(some.position_scale, 10923);
  EXPECT_EQ(some.glyphs[0].x_advance, 333);
  EXPECT_EQ(some.glyphs[0].y_offset, 340);
  SynthRun sub = shape_synth(caps_font(), cps("A"), R(GFNT_CAPS_NORMAL, GFNT_POSITION_SUB));
  ASSERT_EQ(sub.glyphs.size(), 1u);
  EXPECT_EQ(sub.glyphs[0].y_offset, -200);
  // Forbidden: the face's variants where it has them, nothing where it does not.
  SynthRun forbidden = shape_synth(font, cps("AC"), R(GFNT_CAPS_NORMAL, GFNT_POSITION_SUPER, GFNT_SYNTHESIS_NO_POSITION));
  ASSERT_EQ(forbidden.glyphs.size(), 2u);
  EXPECT_EQ(forbidden.glyphs[0].glyph, 11u);
  EXPECT_EQ(forbidden.glyphs[1].glyph, 3u);
  EXPECT_EQ(forbidden.glyphs[0].synthetic, 0u);
}

TEST(ShapeSynthesis, ALongRunIsSyntheticOnlyForTheOneCharacterWithoutAVariant) {
  // Twenty thousand characters (each cluster compared once, not the whole run per character): A and B have
  // superscripts, so a run of them takes the face's; one C at the end makes the whole run synthetic.
  std::vector<uint8_t> font = caps_font({{"sups", {0}}}, {{1, 0, single_delta({1, 2}, 10)}});
  std::vector<uint32_t> text(20000);
  for (size_t i = 0; i < text.size(); ++i) {
    text[i] = i % 2 ? 'B' : 'A';
  }
  SynthRun all = shape_synth(font, text, R(GFNT_CAPS_NORMAL, GFNT_POSITION_SUPER));
  ASSERT_EQ(all.glyphs.size(), text.size());
  EXPECT_EQ(all.position_scale, 0);
  EXPECT_EQ(all.glyphs.back().glyph, 12u);
  text.back() = 'C';
  SynthRun some = shape_synth(font, text, R(GFNT_CAPS_NORMAL, GFNT_POSITION_SUPER));
  ASSERT_EQ(some.glyphs.size(), text.size());
  EXPECT_EQ(some.position_scale, 10923);
  EXPECT_EQ(some.glyphs.front().synthetic, GFNT_SYNTHETIC_POSITION);
}

TEST(ShapeSynthesis, SmallTextIsReducedLessForASyntheticPosition) {
  // 0.82 up to 20 CSS pixels, two thirds from 45, on the line between.
  auto scale = [](GFNT_F26Dot6 px) {
    SynthRequest r = R(GFNT_CAPS_NORMAL, GFNT_POSITION_SUPER);
    r.px = px;
    return shape_synth(caps_font(), cps("A"), r).position_scale;
  };
  EXPECT_EQ(scale(12 * 64), 13435);
  EXPECT_EQ(scale(20 * 64), 13435);
  EXPECT_EQ(scale(45 * 64), 10923);
  EXPECT_EQ(scale(100 * 64), 10923);
  EXPECT_EQ(scale(30 * 64), 12430);  // 13435 - 2512 * 10 / 25
}

TEST(ShapeSynthesis, SmallCapitalsInASyntheticSuperscriptAreBothSmaller) {
  SynthRun r = shape_synth(caps_font(), cps("a"), R(GFNT_CAPS_SMALL, GFNT_POSITION_SUPER));
  ASSERT_EQ(r.glyphs.size(), 1u);
  EXPECT_EQ(r.glyphs[0].synthetic, GFNT_SYNTHETIC_SMALL_CAP | GFNT_SYNTHETIC_POSITION);
  EXPECT_EQ(r.glyphs[0].x_advance, 233);  // 500 * 0.7 = 350, then two thirds
}

// Every capitals and position request, over a face with none of the features, one with all of
// them and one with OS/2 metrics: a refused allocation is reported as that, never answered with
// a run that lacks what was asked.
TEST(ShapeSynthesis, ARefusedAllocationFailsTheRunOrLeavesItWhole) {
  const std::vector<HandFeature> features = {{"c2pc", {0}}, {"c2sc", {0}}, {"pcap", {0}},
      {"smcp", {0}}, {"subs", {0}}, {"sups", {0}}, {"titl", {0}}, {"unic", {0}}};
  const std::vector<HandLookup> lookups = {{1, 0, single_delta({1, 2, 20, 21}, 3)}};
  const std::vector<std::vector<uint8_t>> fonts = {caps_font(), caps_font(features, lookups),
      caps_font({{"smcp", {0}}}, lookups), caps_font({}, {}, true)};
  const std::vector<uint32_t> text = {'A', 'a', 'b', 'B', 0x301, 0x130, 0xDF, '1', ' ', 'i', 0xCC};
  size_t refused = 0;
  for (const std::vector<uint8_t> & bytes : fonts) {
    Font font(bytes);
    ASSERT_EQ(font.result, GFNT_OK);
    for (int caps = GFNT_CAPS_NORMAL; caps <= GFNT_CAPS_TITLING; ++caps) {
      for (int position = GFNT_POSITION_NORMAL; position <= GFNT_POSITION_SUPER; ++position) {
        for (const char * language : {"", "LTH "}) {
          GFNT_ShapeOptions o{};
          o.caps = static_cast<GFNT_ShapeCaps>(caps);
          o.position = static_cast<GFNT_ShapePosition>(position);
          o.language = *language ? tag4(language) : 0;
          o.font_size_px = 12 * 64;
          const auto shape = [&](const GFNT_Allocator * a, std::vector<int64_t> * out) {
            GFNT_ShapedRun run{};
            const GFNT_Result r = gfnt_face_shape(font.face, text.data(), text.size(), &o, a, &run,
                nullptr);
            if (r == GFNT_OK) {
              for (size_t i = 0; i < run.count; ++i) {
                const GFNT_ShapedGlyph & g = run.glyphs[i];
                out->insert(out->end(), {g.glyph, g.cluster, g.x_advance, g.x_offset, g.y_offset,
                                            g.synthetic});
              }
              gfnt_shaped_run_free(&run);
            }
            return r;
          };
          std::vector<int64_t> whole;
          gfnttest::FailingAllocator count(static_cast<size_t>(-1));
          ASSERT_EQ(shape(count.get(), &whole), GFNT_OK);
          const size_t step = count.requests() > 40 ? count.requests() / 40 : 1;
          for (size_t at = 0; at < count.requests(); at += step) {
            for (size_t run : {size_t{0}, size_t{1}}) {
              gfnttest::FailingAllocator allocator(at, run);
              std::vector<int64_t> got;
              const GFNT_Result r = shape(allocator.get(), &got);
              if (r == GFNT_OK) {
                EXPECT_EQ(got, whole) << caps << " " << position << " request " << at;
              }
              else {
                EXPECT_EQ(r, GFNT_ERR_OOM) << caps << " " << position << " request " << at;
                ++refused;
              }
              EXPECT_EQ(allocator.live(), 0u) << caps << " " << position << " request " << at;
              ASSERT_FALSE(::testing::Test::HasFailure());
            }
          }
        }
      }
    }
  }
  EXPECT_GT(refused, 500u);
}

TEST(ShapeSynthesis, ShapingWithAListOfFacesCarriesTheCapitalsToEachStretch) {
  Font font(caps_font());
  ASSERT_EQ(font.result, GFNT_OK);
  const GFNT_Face * faces[] = {font.face};
  GFNT_ShapeOptions o{};
  o.caps = GFNT_CAPS_SMALL;
  std::vector<uint32_t> text = cps("Aa");
  GFNT_FaceRuns runs{};
  ASSERT_EQ(gfnt_faces_shape(faces, 1, text.data(), text.size(), &o, nullptr, &runs, nullptr), GFNT_OK);
  ASSERT_EQ(runs.count, 1u);
  ASSERT_EQ(runs.runs[0].run.count, 2u);
  EXPECT_EQ(runs.runs[0].run.glyphs[1].synthetic, GFNT_SYNTHETIC_SMALL_CAP);
  gfnt_face_runs_free(&runs);
}

TEST(ShapeSynthesis, AHorizontalCompositionFitsOneEmWithTheFacesWidthVariantsOrCompressed) {
  // CSS Writing Modes 4, `text-combine-upright`. Every glyph is 500 of a 1000 em.
  auto combine = [](const std::vector<uint8_t> & font, const std::string & text, GFNT_ShapedRun * out) {
    Font f(font);
    EXPECT_EQ(f.result, GFNT_OK);
    GFNT_ShapeOptions o{};
    o.script = GFNT_TAG('l', 'a', 't', 'n');
    o.direction = GFNT_DIRECTION_TTB;  // a vertical run: the composition is still left to right
    o.combine_upright = true;
    std::vector<uint32_t> cp = cps(text);
    EXPECT_EQ(gfnt_face_shape(f.face, cp.data(), cp.size(), &o, nullptr, out, nullptr), GFNT_OK);
  };
  GFNT_ShapedRun two{}, three{}, variants{};
  combine(caps_font(), "AB", &two);  // 1000: fits as it is
  ASSERT_EQ(two.count, 2u);
  EXPECT_EQ(two.glyphs[0].x_advance, 500);
  EXPECT_EQ(two.glyphs[1].x_advance, 500);
  EXPECT_EQ(two.glyphs[0].y_advance, 0);
  EXPECT_EQ(two.combine_scale, 0);
  gfnt_shaped_run_free(&two);
  combine(caps_font(), "ABC", &three);  // 1500, no twid: compressed to the em
  ASSERT_EQ(three.count, 3u);
  EXPECT_EQ(three.combine_scale, 10922);
  const int32_t width = three.glyphs[0].x_advance + three.glyphs[1].x_advance + three.glyphs[2].x_advance;
  EXPECT_LE(width, 1000);  // within the em, a unit or two short of it from rounding
  EXPECT_GE(width, 998);
  gfnt_shaped_run_free(&three);
  // twid gives A, B and C each another glyph (+10): the face's variants are taken, and since they are no narrower here, compressed too.
  combine(caps_font({{"twid", {0}}}, {{1, 0, single_delta({1, 2, 3}, 10)}}), "ABC", &variants);
  ASSERT_EQ(variants.count, 3u);
  EXPECT_EQ(variants.glyphs[0].glyph, 11u);
  EXPECT_EQ(variants.glyphs[2].glyph, 13u);
  EXPECT_EQ(variants.combine_scale, 10922);
  gfnt_shaped_run_free(&variants);
  // A mark after the last base keeps its zero advance: the rounding excess comes off a glyph with room for it.
  GFNT_ShapedRun marked{};
  {
    Font f(caps_font());
    ASSERT_EQ(f.result, GFNT_OK);
    GFNT_ShapeOptions o{};
    o.script = GFNT_TAG('l', 'a', 't', 'n');
    o.combine_upright = true;
    std::vector<uint32_t> text = {'A', 'B', 'C', 'D', 'E', 'F', 'G', 0x301};  // 3500 compressed: seven of 143 is 1001, one over
    ASSERT_EQ(gfnt_face_shape(f.face, text.data(), text.size(), &o, nullptr, &marked, nullptr), GFNT_OK);
  }
  ASSERT_EQ(marked.count, 8u);
  EXPECT_EQ(marked.glyphs[7].x_advance, 0) << "the mark";
  int32_t marked_width = 0;
  for (size_t i = 0; i < marked.count; ++i) {
    EXPECT_GE(marked.glyphs[i].x_advance, 0) << i;
    marked_width += marked.glyphs[i].x_advance;
  }
  EXPECT_LE(marked_width, 1000);
  gfnt_shaped_run_free(&marked);
  // A face whose twid covers only A and B: not every character has the variant, so none is used.
  GFNT_ShapedRun partial{};
  combine(caps_font({{"twid", {0}}}, {{1, 0, single_delta({1, 2}, 10)}}), "ABC", &partial);
  ASSERT_EQ(partial.count, 3u);
  EXPECT_EQ(partial.glyphs[0].glyph, 1u);
  gfnt_shaped_run_free(&partial);
}

TEST(ShapeSynthesis, AHorizontalCompositionIsInTheDirectionAsked) {
  // Of the four directions, only right to left turns the composition's characters round, compressed (three) or not (two).
  Font f(caps_font());
  ASSERT_EQ(f.result, GFNT_OK);
  for (const auto direction : {GFNT_DIRECTION_LTR, GFNT_DIRECTION_RTL, GFNT_DIRECTION_TTB, GFNT_DIRECTION_BTT}) {
    for (const size_t count : {2u, 3u}) {
      GFNT_ShapeOptions o{};
      o.script = GFNT_TAG('l', 'a', 't', 'n');
      o.direction = direction;
      o.combine_upright = true;
      const std::vector<uint32_t> text = {'A', 'B', 'C'};
      GFNT_ShapedRun run{};
      ASSERT_EQ(gfnt_face_shape(f.face, text.data(), count, &o, nullptr, &run, nullptr), GFNT_OK);
      ASSERT_EQ(run.count, count);
      const bool turned = direction == GFNT_DIRECTION_RTL;
      EXPECT_EQ(run.glyphs[0].cluster, turned ? count - 1 : 0) << direction;
      EXPECT_EQ(run.glyphs[0].glyph, turned ? count : 1) << direction;
      EXPECT_EQ(run.combine_scale, count == 3 ? 10922 : 0) << direction;
      gfnt_shaped_run_free(&run);
    }
  }
}

// --- one glyph's `rtlm` form ---------------------------------------------------------

namespace {

/** What gfnt_face_rtlm_variant() says: the variant, or -1 for none. */
int64_t rtlm_of(const Font & font, uint32_t glyph, const char * script = "", const char * language = "",
    const char * location = "") {
  const std::vector<GFNT_F2Dot14> at = normalised_location(font.face, location);
  GFNT_Variation variation{};
  variation.coords = at.data();
  variation.count = at.size();
  bool present = false;
  uint32_t variant = 0xDEAD;
  GFNT_Error error;
  EXPECT_EQ(gfnt_face_rtlm_variant(font.face, glyph, *script ? tag4(script) : 0,
      *language ? tag4(language) : 0, at.empty() ? nullptr : &variation, &present, &variant, &error),
      GFNT_OK) << glyph;
  if (!present) {
    EXPECT_EQ(variant, glyph) << "with no variant the glyph is given back";
  }
  return present ? static_cast<int64_t>(variant) : -1;
}

/** @p gsub (version 1.0) as version 1.1, with a record that gives feature 0 @p lookup above `wght` 0.5. */
std::vector<uint8_t> with_feature_variation(std::vector<uint8_t> gsub, uint16_t lookup) {
  gsub[3] = 1;
  for (size_t at : {4, 6, 8}) {
    gsub[at + 1] = static_cast<uint8_t>(gsub[at + 1] + 4);
    gsub[at] = static_cast<uint8_t>(gsub[at] + (gsub[at + 1] < 4 ? 1 : 0));
  }
  const uint32_t offset = static_cast<uint32_t>(gsub.size() + 4);
  std::vector<uint8_t> out(gsub.begin(), gsub.begin() + 10);
  gfnttest::put_u32(out, offset);
  out.insert(out.end(), gsub.begin() + 10, gsub.end());
  const std::vector<uint8_t> variations = words({1, 0, 0, 1, 0, 16, 0, 30,
      1, 0, 6, 1, 0, 0x2000, 0x4000,        // one condition: axis 0, 0.5 to 1
      1, 0, 1, 0, 0, 12, 0, 1, lookup});    // feature 0 becomes the one lookup
  out.insert(out.end(), variations.begin(), variations.end());
  return out;
}

/**
 * A font whose `rtlm` has a lookup of every kind that can answer for one glyph, and some that cannot:
 * 1 becomes 4; 2 becomes 5 and then, by a later lookup, 8; 3 becomes 3; 6 becomes two glyphs that a
 * ligature makes one (9) again; 7 becomes two; 10 is deleted; 11 has an alternate, 12; 13 changes only
 * after an A. The feature lists its lookups backwards, which says nothing of the order they run in.
 * Lookup 8 (1 becomes 21) is for a feature variation to name.
 */
std::vector<uint8_t> rtlm_gsub() {
  const std::vector<HandLookup> lookups = {
      {1, 0, words({2, 12, 3, 4, 5, 3, /* coverage */ 1, 3, 1, 2, 3})},
      {1, 0, single_delta({5}, 3)},
      {2, 0, words({1, 12, 3, 24, 30, 36, /* coverage */ 1, 3, 6, 7, 10, 0, 2, 14, 15, 2, 14, 16, 0})},
      {4, 0, words({1, 8, 1, 14, /* coverage */ 1, 1, 14, 1, 4, 9, 2, 15})},
      {3, 0, words({1, 8, 1, 14, /* coverage */ 1, 1, 11, 2, 12, 17})},
      {5, 0, words({3, 2, 1, 14, 20, 1, 6, /* coverages */ 1, 1, 1, 1, 1, 13})},
      {1, 0, single_delta({13}, 1)},
      {1, 0, single_delta({1}, 9)},
      {1, 0, single_delta({1}, 20)}};
  return layout_table("DFLT", -1, {{"rtlm", {5, 4, 3, 2, 1, 0}}, {"ss01", {7}}}, lookups);
}

}  // namespace

TEST(ShapeRtlm, TheVariantIsWhatTheLookupsMakeOfTheGlyphAlone) {
  Font font(small_font({{kGSUB, rtlm_gsub()}}, 40));
  ASSERT_EQ(font.result, GFNT_OK);
  EXPECT_EQ(rtlm_of(font, 1), 4);
  EXPECT_EQ(rtlm_of(font, 2), 8) << "a later lookup acts on what an earlier one made";
  EXPECT_EQ(rtlm_of(font, 3), 3) << "a glyph that is its own mirrored form has one";
  EXPECT_EQ(rtlm_of(font, 6), 9);
  EXPECT_EQ(rtlm_of(font, 7), -1) << "two glyphs";
  EXPECT_EQ(rtlm_of(font, 10), -1) << "no glyph";
  EXPECT_EQ(rtlm_of(font, 11), 12) << "the first alternate";
  EXPECT_EQ(rtlm_of(font, 4), -1);
  EXPECT_EQ(rtlm_of(font, 0), -1);
  EXPECT_EQ(rtlm_of(font, 39), -1);
  EXPECT_EQ(rtlm_of(font, 70000), -1) << "no such glyph";
  // Shaping right to left gives the same glyph to a character with no mirror image.
  Request request;
  request.rtl = true;
  for (uint32_t glyph : {1u, 2u, 3u, 4u, 6u, 11u}) {
    Glyphs g;
    ASSERT_EQ(shape(font, V{'A' + glyph - 1}, request, &g), GFNT_OK);
    const int64_t variant = rtlm_of(font, glyph);
    EXPECT_EQ(ids(g), (V{variant < 0 ? glyph : static_cast<uint32_t>(variant)})) << glyph;
  }
}

TEST(ShapeRtlm, ALookupThatNeedsANeighbourDoesNotAct) {
  // Glyph 2 becomes 5 after an A, and only there: 1 then 2, the second to lookup 1.
  const std::vector<uint8_t> after_a = words({3, 2, 1, 14, 20, 1, 1, 1, 1, 1, 1, 1, 2});
  Font font(small_font({{kGSUB, layout_table("latn", -1, {{"rtlm", {0}}},
      {{5, 0, after_a}, {1, 0, single_delta({2}, 3)}})}}, 40));
  ASSERT_EQ(font.result, GFNT_OK);
  EXPECT_EQ(rtlm_of(font, 2), -1);
  EXPECT_EQ(rtlm_of(font, 1), -1);
}

TEST(ShapeRtlm, AFaceWithoutTheFeatureHasNoVariants) {
  Font none(small_font({}, 40));
  Font other(small_font({{kGSUB, layout_table("latn", -1, {{"ltrm", {0}}, {"rtla", {0}}},
      {{1, 0, single_delta({1}, 1)}})}}, 40));
  ASSERT_EQ(none.result, GFNT_OK);
  ASSERT_EQ(other.result, GFNT_OK);
  EXPECT_EQ(rtlm_of(none, 1), -1);
  EXPECT_EQ(rtlm_of(other, 1, "latn"), -1);
}

TEST(ShapeRtlm, TheScriptAndLanguageSystemSayWhichFeature) {
  // Features 0, 1 and 2 are all `rtlm`, of lookups 0, 1 and 2, which add 10, 20 and 30 to glyph 1.
  // DFLT has the first; math has the second, and the third for TRK.
  std::vector<uint8_t> scripts = words({2});
  for (char c : std::string("DFLT")) { scripts.push_back(static_cast<uint8_t>(c)); }
  gfnttest::put_u16(scripts, 14);
  for (char c : std::string("math")) { scripts.push_back(static_cast<uint8_t>(c)); }
  gfnttest::put_u16(scripts, 26);
  const std::vector<uint8_t> dflt = words({4, 0, 0, 0xFFFF, 1, 0});
  const std::vector<uint8_t> math_head = words({10, 1});
  scripts.insert(scripts.end(), dflt.begin(), dflt.end());
  scripts.insert(scripts.end(), math_head.begin(), math_head.end());
  for (char c : std::string("TRK ")) { scripts.push_back(static_cast<uint8_t>(c)); }
  const std::vector<uint8_t> math_tail = words({18, 0, 0xFFFF, 1, 1, 0, 0xFFFF, 1, 2});
  scripts.insert(scripts.end(), math_tail.begin(), math_tail.end());
  std::vector<uint8_t> gsub = layout_table("latn", -1, {{"rtlm", {0}}, {"rtlm", {1}}, {"rtlm", {2}}},
      {{1, 0, single_delta({1}, 10)}, {1, 0, single_delta({1}, 20)}, {1, 0, single_delta({1}, 30)}});
  gsub[4] = static_cast<uint8_t>(gsub.size() >> 8);
  gsub[5] = static_cast<uint8_t>(gsub.size() & 0xFF);
  gsub.insert(gsub.end(), scripts.begin(), scripts.end());
  Font font(small_font({{kGSUB, gsub}}, 40));
  ASSERT_EQ(font.result, GFNT_OK);
  EXPECT_EQ(rtlm_of(font, 1), 11);
  EXPECT_EQ(rtlm_of(font, 1, "math"), 21);
  EXPECT_EQ(rtlm_of(font, 1, "math", "TRK "), 31);
  EXPECT_EQ(rtlm_of(font, 1, "math", "DEU "), 21) << "a language it does not have: the script's default";
  EXPECT_EQ(rtlm_of(font, 1, "arab", "TRK "), 11) << "a script it does not have: DFLT";
}

TEST(ShapeRtlm, ARequiredFeatureCountsWhenItIsAnRtlm) {
  const std::vector<HandLookup> lookups = {{1, 0, single_delta({1}, 1)}};
  Font rtlm(small_font({{kGSUB, layout_table("latn", 0, {{"rtlm", {0}}}, lookups)}}));
  Font other(small_font({{kGSUB, layout_table("latn", 0, {{"xxxx", {0}}}, lookups)}}));
  // Named as required and not among the listed ones: the count of listed features is made zero.
  std::vector<uint8_t> only = layout_table("latn", 0, {{"rtlm", {0}}}, lookups);
  ASSERT_EQ(only[27], 1);
  only[27] = 0;
  Font required(small_font({{kGSUB, only}}));
  EXPECT_EQ(rtlm_of(rtlm, 1), 2);
  EXPECT_EQ(rtlm_of(other, 1), -1);
  EXPECT_EQ(rtlm_of(required, 1), 2);
}

TEST(ShapeRtlm, AnAlternateListedByTheRequiredFeatureToo) {
  // Glyph 1 has the alternates 5 and 6. The feature's value, 1, chooses the first. A lookup that is under
  // the required feature as well has two features' bits to read and takes neither, here as in a run
  // (HarfBuzz 10.2.0 for all three).
  const std::vector<HandLookup> lookups = {{3, 0, words({1, 8, 1, 14, 1, 1, 1, 2, 5, 6})}};
  std::vector<uint8_t> only = layout_table("latn", 0, {{"rtlm", {0}}}, lookups);
  only[27] = 0;
  Font listed(small_font({{kGSUB, layout_table("latn", -1, {{"rtlm", {0}}}, lookups)}}));
  Font required(small_font({{kGSUB, only}}));
  Font both(small_font({{kGSUB, layout_table("latn", 0, {{"rtlm", {0}}}, lookups)}}));
  EXPECT_EQ(rtlm_of(listed, 1), 5);
  EXPECT_EQ(rtlm_of(required, 1), 5);
  EXPECT_EQ(rtlm_of(both, 1), -1);
  Request request;
  request.rtl = true;
  Glyphs g;
  ASSERT_EQ(shape(both, V{'A'}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{1}));
  ASSERT_EQ(shape(required, V{'A'}, request, &g), GFNT_OK);
  EXPECT_EQ(ids(g), (V{5}));
}

TEST(ShapeRtlm, ALookupThatSkipsTheGlyphsClassDoesNotAct) {
  const std::vector<HandLookup> lookups = {{1, 0x0008, single_delta({1, 2}, 3)}};  // IgnoreMarks
  const std::vector<uint8_t> gsub = layout_table("latn", -1, {{"rtlm", {0}}}, lookups);
  Font marked(small_font({{kGSUB, gsub}, {GFNT_TAG('G', 'D', 'E', 'F'), gdef_one_class(1, 3)}}));
  EXPECT_EQ(rtlm_of(marked, 1), -1);
  EXPECT_EQ(rtlm_of(marked, 2), 5);
  // With no classes a glyph is a base, as in a run.
  Font bases(small_font({{kGSUB, layout_table("latn", -1, {{"rtlm", {0}}},
      {{1, 0x0002, single_delta({1}, 3)}})}}));
  EXPECT_EQ(rtlm_of(bases, 1), -1);
}

TEST(ShapeRtlm, AFeatureVariationReplacesTheLookupsAtItsLocation) {
  Font font(small_font({{GFNT_TAG('f', 'v', 'a', 'r'), one_axis_fvar()},
      {kGSUB, with_feature_variation(rtlm_gsub(), 8)}}, 40));
  ASSERT_EQ(font.result, GFNT_OK);
  EXPECT_EQ(rtlm_of(font, 1), 4);
  EXPECT_EQ(rtlm_of(font, 1, "", "", "wght=600"), 4);
  EXPECT_EQ(rtlm_of(font, 1, "", "", "wght=900"), 21);
  EXPECT_EQ(rtlm_of(font, 2, "", "", "wght=900"), -1);
}

TEST(ShapeRtlm, EveryAllocationRefusedInTurnIsReported) {
  const std::vector<uint8_t> bytes = small_font({{kGSUB, rtlm_gsub()}}, 40);
  // The query takes its memory from the face, so the face is loaded with the failing allocator, and
  // the requests to refuse are counted from where loading ended. Glyph 6 needs the run to grow.
  const auto ask = [&](size_t refuse, size_t * loading, size_t * all, bool * present, uint32_t * variant) {
    gfnttest::FailingAllocator allocator(refuse);
    GFNT_Blob * blob = nullptr;
    GFNT_Face * face = nullptr;
    EXPECT_EQ(gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_COPY, nullptr, nullptr,
        &blob, nullptr), GFNT_OK);
    EXPECT_EQ(gfnt_face_load(blob, 0, nullptr, allocator.get(), &face, nullptr), GFNT_OK);
    *loading = allocator.requests();
    const size_t live = allocator.live();
    GFNT_Error error;
    const GFNT_Result result = gfnt_face_rtlm_variant(face, 6, 0, 0, nullptr, present, variant, &error);
    EXPECT_EQ(error.result, result);
    EXPECT_EQ(allocator.live(), live) << "nothing is kept";
    *all = allocator.requests();
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
    return result;
  };
  size_t loading = 0, all = 0;
  bool present = false;
  uint32_t variant = 0;
  ASSERT_EQ(ask(static_cast<size_t>(-1), &loading, &all, &present, &variant), GFNT_OK);
  EXPECT_TRUE(present);
  EXPECT_EQ(variant, 9u);
  ASSERT_GE(all, loading + 4) << "the lookups, the run's two arrays, and the one it grows into";
  for (size_t refuse = loading; refuse < all; ++refuse) {
    size_t before = 0, after = 0;
    present = false;
    variant = 77;
    EXPECT_EQ(ask(refuse, &before, &after, &present, &variant), GFNT_ERR_OOM) << refuse - loading;
    EXPECT_EQ(before, loading);
    EXPECT_FALSE(present);
    EXPECT_EQ(variant, 77u) << "written only on success";
  }
}

TEST(ShapeRtlm, AReadPastTheTableIsCorruptAndSaysWhere) {
  const std::vector<uint8_t> whole = layout_table("latn", -1, {{"rtlm", {0}}}, {{1, 0, single_delta({1}, 1)}});
  std::vector<uint8_t> cut(whole.begin(), whole.end() - 1);  // the last glyph of the coverage
  std::vector<uint8_t> long_feature = whole;                 // the feature's count of lookups
  ASSERT_EQ(long_feature[41], 1);
  long_feature[40] = 0x7F;
  for (const std::vector<uint8_t> & gsub : {cut, long_feature}) {
    Font font(small_font({{kGSUB, gsub}}));
    ASSERT_EQ(font.result, GFNT_OK);
    bool present = true;
    uint32_t variant = 77;
    GFNT_Error error;
    EXPECT_EQ(gfnt_face_rtlm_variant(font.face, 1, 0, 0, nullptr, &present, &variant, &error), GFNT_ERR_CORRUPT);
    EXPECT_EQ(error.result, GFNT_ERR_CORRUPT);
    EXPECT_EQ(error.table, kGSUB);
    EXPECT_TRUE(present);
    EXPECT_EQ(variant, 77u);
  }
}

TEST(ShapeRtlm, ADamagedTableIsRefusedOrAnswered) {
  // Every byte of the GSUB in turn, and the table cut short at every length.
  const std::vector<uint8_t> gsub = with_feature_variation(rtlm_gsub(), 8);
  const std::vector<uint8_t> fvar = one_axis_fvar();
  const GFNT_F2Dot14 bold = 0x4000;
  GFNT_Variation variation{};
  variation.coords = &bold;
  variation.count = 1;
  size_t answered = 0, refused = 0;
  const auto ask = [&](const std::vector<uint8_t> & table) {
    Font font(small_font({{GFNT_TAG('f', 'v', 'a', 'r'), fvar}, {kGSUB, table}}, 40));
    if (font.result != GFNT_OK) {
      return;
    }
    for (const GFNT_Variation * at : {static_cast<const GFNT_Variation *>(nullptr),
             static_cast<const GFNT_Variation *>(&variation)}) {
      for (uint32_t glyph = 1; glyph < 14; ++glyph) {
        bool present = true;
        uint32_t variant = 0xDEAD;
        const GFNT_Result result = gfnt_face_rtlm_variant(font.face, glyph, tag4("math"), 0, at,
            &present, &variant, nullptr);
        if (result == GFNT_OK) {
          ++answered;
          EXPECT_TRUE(present || variant == glyph);
          EXPECT_LE(variant, 0xFFFFu);
        }
        else {
          ++refused;
          EXPECT_TRUE(result == GFNT_ERR_CORRUPT || result == GFNT_ERR_UNSUPPORTED
              || result == GFNT_ERR_LIMIT) << gfnt_result_string(result);
          EXPECT_TRUE(present && variant == 0xDEAD) << "written only on success";
        }
      }
    }
  };
  for (size_t at = 0; at < gsub.size(); ++at) {
    for (int value : {0x00, 0x01, 0x03, 0x7F, 0x80, 0xFF, gsub[at] + 1}) {
      std::vector<uint8_t> damaged = gsub;
      damaged[at] = static_cast<uint8_t>(value);
      ask(damaged);
    }
  }
  for (size_t length = 0; length < gsub.size(); ++length) {
    ask(std::vector<uint8_t>(gsub.begin(), gsub.begin() + static_cast<std::ptrdiff_t>(length)));
  }
  EXPECT_GT(answered, 10000u);
  EXPECT_GT(refused, 1000u);
}
