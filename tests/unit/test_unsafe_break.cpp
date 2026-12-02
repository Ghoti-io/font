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
 * ::GFNT_GLYPH_UNSAFE_TO_BREAK is a guarantee, so it is held to the property it
 * promises, by brute force and with no reference to anyone else's answer: for every
 * short text over the characters a fixture maps and every place the text can be cut,
 * shape the whole, then shape the two halves apart and put them side by side. If
 * that is not the whole's glyphs (the same glyphs, advances, offsets and clusters),
 * the cut is unsafe, and the whole's glyph that begins the cluster at the cut must say so
 * (a cut where no glyph begins a cluster is not safe, and says nothing). A flag that
 * is set where the cut would have been safe is allowed; it only costs a reshaping.
 */

#include "test_helpers.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <ghoti.io/font/font.h>
#include <ghoti.io/font/shape.h>

namespace {

struct Face {
  std::vector<uint8_t> bytes;
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;

  explicit Face(const std::string & name, bool fixture = true) {
    std::ifstream in(fixture ? gfnttest::data("fonts/" + name) : name, std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    EXPECT_FALSE(bytes.empty()) << name;
    EXPECT_EQ(gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_BORROWED, nullptr, nullptr,
                  &blob, nullptr), GFNT_OK);
    EXPECT_EQ(gfnt_face_load(blob, 0, nullptr, nullptr, &face, nullptr), GFNT_OK);
  }
  Face(const Face &) = delete;
  Face & operator=(const Face &) = delete;
  ~Face() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
};

using Text = std::vector<uint32_t>;
using Features = std::vector<GFNT_ShapeFeature>;

/** Features switched on for the whole run: the fixtures keep their contexts under the stylistic sets. */
Features features_on(std::initializer_list<const char *> tags) {
  Features out;

  for (const char * t : tags) {
    GFNT_ShapeFeature f{};
    f.tag = GFNT_TAG(t[0], t[1], t[2], t[3]);
    f.value = 1;
    f.start = 0;
    f.end = GFNT_SHAPE_END;
    out.push_back(f);
  }
  return out;
}

struct Shaped {
  std::vector<GFNT_ShapedGlyph> glyphs;
};

/**
 * Shape a text as a run of the given script: a caller that cuts a run in two shapes the halves as the run it
 * cut, since a half of its own (a tatweel and a mark, say, which are Common) would be itemised differently.
 */
Shaped shape(const Face & f, const Text & text, GFNT_Direction direction, GFNT_Tag script,
    const Features & features) {
  GFNT_ShapeOptions options{};
  GFNT_ShapedRun run{};
  Shaped out;

  options.direction = direction;
  options.script = script;
  options.features = features.empty() ? nullptr : features.data();
  options.feature_count = features.size();
  EXPECT_EQ(gfnt_face_shape(f.face, text.data(), text.size(), &options, nullptr, &run, nullptr), GFNT_OK);
  out.glyphs.assign(run.glyphs, run.glyphs + run.count);
  gfnt_shaped_run_free(&run);
  return out;
}

bool same(const GFNT_ShapedGlyph & a, const GFNT_ShapedGlyph & b) {
  return a.glyph == b.glyph && a.cluster == b.cluster && a.x_advance == b.x_advance
      && a.y_advance == b.y_advance && a.x_offset == b.x_offset && a.y_offset == b.y_offset;
}

std::string describe(const std::vector<GFNT_ShapedGlyph> & glyphs) {
  std::string out;
  char buf[96];

  for (const auto & g : glyphs) {
    snprintf(buf, sizeof buf, "[g%u c%u adv%d off%d,%d%s] ", g.glyph, g.cluster, g.x_advance, g.x_offset, g.y_offset,
        (g.flags & GFNT_GLYPH_UNSAFE_TO_BREAK) ? " U" : "");
    out += buf;
  }
  return out;
}

/** Whether cutting @p text before code point @p cut leaves the shaping as it was. */
bool cut_is_safe(const Face & f, const Text & text, size_t cut, GFNT_Direction direction, const Features & features,
    std::string * why = nullptr) {
  const GFNT_Tag script = gfnt_shape_script_of(text.data(), text.size());
  const Shaped whole = shape(f, text, direction, script, features);
  const Shaped left = shape(f, Text(text.begin(), text.begin() + cut), direction, script, features);
  Shaped right = shape(f, Text(text.begin() + cut, text.end()), direction, script, features);
  std::vector<GFNT_ShapedGlyph> joined;

  for (auto & g : right.glyphs) {
    g.cluster += static_cast<uint32_t>(cut);
  }
  // A right-to-left run is in the order it is drawn, so the later text is first.
  if (direction == GFNT_DIRECTION_RTL) {
    joined = right.glyphs;
    joined.insert(joined.end(), left.glyphs.begin(), left.glyphs.end());
  }
  else {
    joined = left.glyphs;
    joined.insert(joined.end(), right.glyphs.begin(), right.glyphs.end());
  }
  bool equal = joined.size() == whole.glyphs.size();

  for (size_t i = 0; equal && i < joined.size(); i++) {
    equal = same(joined[i], whole.glyphs[i]);
  }
  if (!equal && why) {
    *why = "whole " + describe(whole.glyphs) + "| halves " + describe(joined);
  }
  return equal;
}

/** What the flags say about cutting before @p cut: true when the cut is declared unsafe or is no cluster's start. */
bool declared_unsafe(const Shaped & whole, size_t cut) {
  bool begins = false;

  for (const auto & g : whole.glyphs) {
    if (g.cluster == cut) {
      begins = true;
      if (g.flags & GFNT_GLYPH_UNSAFE_TO_BREAK) {
        return true;
      }
    }
  }
  return !begins;
}

/** The code points a face maps in the given ranges. */
Text mapped(const Face & f, std::initializer_list<std::pair<uint32_t, uint32_t>> ranges) {
  Text out;

  for (const auto & r : ranges) {
    for (uint32_t cp = r.first; cp <= r.second; cp++) {
      uint32_t glyph = 0;

      if (gfnt_face_glyph_for_codepoint(f.face, cp, &glyph, nullptr) == GFNT_OK && glyph != 0) {
        out.push_back(cp);
      }
    }
  }
  return out;
}

/** Every text of one to @p max letters over @p alphabet that @p visit is given, then @p random of longer ones. */
template <typename Visit>
void for_each_text(const Text & alphabet, size_t max, size_t random, size_t random_max, Visit visit) {
  std::vector<size_t> at;

  for (size_t length = 2; length <= max; length++) {
    at.assign(length, 0);
    for (;;) {
      Text t;

      for (size_t i : at) {
        t.push_back(alphabet[i]);
      }
      visit(t);
      size_t k = 0;

      while (k < length && ++at[k] == alphabet.size()) {
        at[k++] = 0;
      }
      if (k == length) {
        break;
      }
    }
  }
  uint64_t state = 0x9E3779B97F4A7C15ull;

  for (size_t n = 0; n < random; n++) {
    Text t;

    state = state * 6364136223846793005ull + 1442695040888963407ull;
    size_t length = 2 + (state >> 33) % (random_max - 1);
    for (size_t i = 0; i < length; i++) {
      state = state * 6364136223846793005ull + 1442695040888963407ull;
      t.push_back(alphabet[(state >> 33) % alphabet.size()]);
    }
    visit(t);
  }
}

struct Tally {
  size_t cuts = 0, unsafe = 0, flagged = 0, missed = 0;
};

Tally hold(const Face & f, const Text & alphabet, size_t max, size_t random, size_t random_max,
    GFNT_Direction direction, const Features & features = {}) {
  Tally tally;
  size_t reported = 0;

  for_each_text(alphabet, max, random, random_max, [&](const Text & text) {
    const Shaped whole = shape(f, text, direction, gfnt_shape_script_of(text.data(), text.size()), features);

    for (size_t cut = 1; cut < text.size(); cut++) {
      std::string why;
      const bool safe = cut_is_safe(f, text, cut, direction, features, &why);

      tally.cuts++;
      if (!safe) {
        tally.unsafe++;
      }
      if (declared_unsafe(whole, cut)) {
        tally.flagged++;
      }
      if (!safe && !declared_unsafe(whole, cut)) {
        tally.missed++;
        if (reported++ < 5) {
          std::string s;
          for (uint32_t cp : text) {
            char hex[16];
            snprintf(hex, sizeof hex, "U+%04X ", cp);
            s += hex;
          }
          ADD_FAILURE() << "cut before code point " << cut << " of " << s << "changes the shaping and is not flagged: " << why;
        }
      }
    }
  });
  return tally;
}

/** Hold one face to it, and say how much it flags beyond what it must (a flag is only a cost when it is not needed). */
void hold_face(const char * name, std::initializer_list<std::pair<uint32_t, uint32_t>> ranges, size_t max,
    size_t random, size_t random_max, GFNT_Direction direction, const Features & features = {}) {
  Face f(name);
  const Text alphabet = mapped(f, ranges);

  ASSERT_GT(alphabet.size(), 3u) << name;
  const Tally t = hold(f, alphabet, max, random, random_max, direction, features);

  EXPECT_EQ(t.missed, 0u) << name << ": " << t.unsafe << " of " << t.cuts << " cuts change the shaping";
  if (features.size() <= 1 && features.empty()) {
    EXPECT_GT(t.unsafe, 0u) << name << ": the fixture must have something that a cut changes";
  }
  if (std::getenv("GFNT_UNSAFE_VERBOSE")) {
    std::printf("  %-20s %s: %zu cuts, %zu change the shaping, %zu flagged or inside a cluster\n", name,
        direction == GFNT_DIRECTION_RTL ? "rtl" : "ltr", t.cuts, t.unsafe, t.flagged);
  }
}

TEST(UnsafeToBreak, NoCutThatChangesTheShapingGoesUnflaggedInTheLayoutFixtures) {
  // The fixtures keep their contexts, chains and reverse chains under the stylistic sets, which are off by default.
  const Features sets = features_on({"ss01", "ss02", "ss03", "ss04", "ss05", "ss06", "ss07", "ss08", "ss09", "ss10",
      "ss11", "ss12", "ss13", "ss14", "ss15", "ss16", "ss17", "ss18", "ss19", "ss20", "ss21", "ss22", "ss23", "ss24",
      "ss25", "salt", "cv01", "cswh", "hlig", "calt", "clig", "dlig", "rlig"});

  // One at a time as well: with them all on, an earlier set rewrites the glyphs a later one's context matches.
  const char * singles[] = {"ss01", "ss02", "ss03", "ss04", "ss05", "ss06", "ss07", "ss08", "ss09", "ss10", "ss11",
      "ss12", "ss13", "ss14", "ss15", "ss16", "ss17", "ss18", "ss19", "ss20", "ss21", "ss22", "ss23", "ss24", "ss25",
      "salt", "cv01", "cswh", "hlig", "dlig", "calt", "clig", "rlig"};

  for (const char * name : {"layout-gsub.ttf", "layout-gpos.ttf"}) {
    for (const char * tag : singles) {
      hold_face(name, {{'a', 'e'}, {0x300, 0x301}}, 4, 200, 8, GFNT_DIRECTION_LTR, features_on({tag}));
      hold_face(name, {{'a', 'e'}, {0x300, 0x301}}, 3, 100, 6, GFNT_DIRECTION_RTL, features_on({tag}));
    }
    hold_face(name, {{'a', 'z'}, {' ', ' '}, {0x300, 0x301}}, 3, 3000, 8, GFNT_DIRECTION_LTR);
    hold_face(name, {{'a', 'z'}, {' ', ' '}, {0x300, 0x301}}, 2, 1500, 7, GFNT_DIRECTION_RTL);
    hold_face(name, {{'a', 'z'}, {' ', ' '}, {0x300, 0x301}}, 3, 4000, 8, GFNT_DIRECTION_LTR, sets);
    hold_face(name, {{'a', 'z'}, {' ', ' '}, {0x300, 0x301}}, 2, 2000, 7, GFNT_DIRECTION_RTL, sets);
  }
}

TEST(UnsafeToBreak, NoCutThatChangesTheShapingGoesUnflaggedInTheJoiningFixture) {
  hold_face("arabic-join.ttf", {{0x600, 0x6FF}}, 3, 4000, 8, GFNT_DIRECTION_RTL);
}

/**
 * The same, over real fonts, for an ad-hoc run: GFNT_UNSAFE_FONTS is a colon-separated list of font files, and each is
 * held to it for Latin, and for Arabic and Hebrew where it maps them. Nothing here is skipped silently: with the
 * variable unset the test says so and is marked skipped.
 */
TEST(UnsafeToBreak, NoCutThatChangesTheShapingGoesUnflaggedInTheFontsNamedInTheEnvironment) {
  const char * list = std::getenv("GFNT_UNSAFE_FONTS");

  if (!list || !*list) {
    GTEST_SKIP() << "GFNT_UNSAFE_FONTS is not set (a colon-separated list of font files)";
  }
  std::string rest = list;

  while (!rest.empty()) {
    const size_t colon = rest.find(':');
    const std::string path = rest.substr(0, colon);

    rest = colon == std::string::npos ? "" : rest.substr(colon + 1);
    Face f(path, false);
    const struct { const char * what; Text alphabet; GFNT_Direction direction; } cases[] = {
        {"latin", mapped(f, {{'A', 'Z'}, {'a', 'z'}, {' ', ' '}, {'.', '.'}, {0xC0, 0xFF}, {0x300, 0x30A}}),
            GFNT_DIRECTION_LTR},
        {"arabic", mapped(f, {{0x621, 0x652}, {0x640, 0x640}}), GFNT_DIRECTION_RTL},
        {"hebrew", mapped(f, {{0x5D0, 0x5EA}, {0x5B0, 0x5BC}}), GFNT_DIRECTION_RTL},
    };

    for (const auto & c : cases) {
      if (c.alphabet.size() < 10) {
        continue;
      }
      const Tally t = hold(f, c.alphabet, 2, 3000, 7, c.direction);

      EXPECT_EQ(t.missed, 0u) << path << " " << c.what;
      std::printf("  %s %s: %zu cuts, %zu change the shaping, %zu flagged\n", path.c_str(), c.what, t.cuts,
          t.unsafe, t.flagged);
    }
  }
}

}  // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
