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
 * What a face does with damaged bytes and with an allocator that says no, over
 * every committed fixture and every operation a face offers.
 *
 * Two promises are held. A font that has been cut short or had a field
 * overwritten is answered with a result, never a fault, and nothing is left
 * allocated once the face is gone. An operation refused memory says so (or does
 * without and gives the same answer), and asking again once memory is back gives
 * the answer a face that was never refused gives.
 */

#include "failing_allocator.h"
#include "test_helpers.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include <ghoti.io/font/bitmap.h>
#include <ghoti.io/font/blob.h>
#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/color.h>
#include <ghoti.io/font/cvt.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/feat.h>
#include <ghoti.io/font/featurevar.h>
#include <ghoti.io/font/glyph.h>
#include <ghoti.io/font/hint.h>
#include <ghoti.io/font/math.h>
#include <ghoti.io/font/metrics.h>
#include <ghoti.io/font/name.h>
#include <ghoti.io/font/outline.h>
#include <ghoti.io/font/pdf.h>
#include <ghoti.io/font/raster.h>
#include <ghoti.io/font/shape.h>
#include <ghoti.io/font/stat.h>
#include <ghoti.io/font/svg.h>
#include <ghoti.io/font/variation.h>
#include <ghoti.io/font/write.h>

#include <gtest/gtest.h>

using gfnttest::FailingAllocator;

namespace {

/** A running hash of what an operation answered. */
struct Digest {
  uint64_t value = 1469598103934665603ull;
  void add(const void * data, size_t length) {
    const uint8_t * bytes = static_cast<const uint8_t *>(data);
    for (size_t i = 0; i < length; ++i) {
      value = (value ^ bytes[i]) * 1099511628211ull;
    }
  }
  void add(uint64_t number) { add(&number, sizeof number); }
  void add(GFNT_Blob * blob) {
    if (blob) {
      add(gfnt_blob_data(blob), gfnt_blob_size(blob));
    }
  }
};

/** The characters the face maps, up to @p limit, from the blocks the fixtures use. */
std::vector<uint32_t> mapped(const GFNT_Face * face, size_t limit, bool * refused = nullptr) {
  static const uint32_t kRanges[][2] = {{0x20, 0x7E}, {0xC0, 0x36F}, {0x591, 0x6FF},
      {0x900, 0xD7F}, {0xE01, 0xE5B}, {0x1000, 0x10FF}, {0x1780, 0x17F9},
      {0x1B00, 0x1C4F}, {0xAC00, 0xAC20}, {0xF000, 0xF0FF}, {0xFB00, 0xFB4F},
      {0x1F300, 0x1F64F}};
  std::vector<uint32_t> out;
  for (const auto & range : kRanges) {
    for (uint32_t cp = range[0]; cp <= range[1] && out.size() < limit; ++cp) {
      uint32_t glyph = 0;
      const GFNT_Result result = gfnt_face_glyph_for_codepoint(face, cp, &glyph, nullptr);
      if (result == GFNT_OK && glyph) {
        out.push_back(cp);
      }
      if (refused && result == GFNT_ERR_OOM) {
        *refused = true;
      }
    }
  }
  return out;
}

size_t glyph_count(const GFNT_Face * face) {
  size_t count = 0;
  gfnt_face_num_glyphs(face, &count, nullptr);
  return count;
}

/** A place to print that keeps nothing. */
FILE * sink() {
  static FILE * out = fopen(
#ifdef _WIN32
      "NUL",
#else
      "/dev/null",
#endif
      "wb");
  return out;
}

/** Every answer a face gives without being handed an allocator. */
void read_everything(const GFNT_Face * face) {
  GFNT_Error error;
  size_t count = 0;
  const size_t glyphs = std::min<size_t>(glyph_count(face), 24);
  gfnt_face_dump(face, sink());
  gfnt_face_cmap_dump(face, sink());
  gfnt_face_name_dump(face, sink());
  gfnt_face_glyph_names_dump(face, sink());
  gfnt_face_variation_dump(face, sink());
  gfnt_face_stat_dump(face, sink());
  gfnt_face_feat_dump(face, sink());
  for (GFNT_Tag table : {GFNT_TAG('G', 'S', 'U', 'B'), GFNT_TAG('G', 'P', 'O', 'S')}) {
    gfnt_face_layout_dump(face, table, sink());
    gfnt_face_feature_variations_dump(face, table, sink());
    if (gfnt_face_feature_variations_count(face, table, &count, &error) != GFNT_OK) {
      continue;
    }
    for (size_t record = 0; record < std::min<size_t>(count, 4); ++record) {
      size_t subs = 0;
      gfnt_face_feature_substitution_count(face, table, record, &subs, &error);
      for (size_t s = 0; s < std::min<size_t>(subs, 4); ++s) {
        uint16_t feature = 0, lookup = 0;
        size_t lookups = 0;
        gfnt_face_feature_substitution_at(face, table, record, s, &feature, &lookups, &error);
        for (size_t i = 0; i < std::min<size_t>(lookups, 4); ++i) {
          gfnt_face_feature_substitution_lookup(face, table, record, s, i, &lookup, &error);
        }
      }
    }
  }
  const GFNT_Head * head = nullptr;
  const GFNT_Hhea * hhea = nullptr;
  const GFNT_Os2 * os2 = nullptr;
  const GFNT_Post * post = nullptr;
  if (gfnt_face_head(face, &head, &error) == GFNT_OK) {
    gfnt_head_dump(head, sink());
  }
  if (gfnt_face_hhea(face, &hhea, &error) == GFNT_OK) {
    gfnt_hhea_dump(hhea, sink());
  }
  if (gfnt_face_os2(face, &os2, &error) == GFNT_OK) {
    gfnt_os2_dump(os2, sink());
  }
  if (gfnt_face_post(face, &post, &error) == GFNT_OK) {
    gfnt_post_dump(post, sink());
  }
  GFNT_LineMetrics line;
  gfnt_face_line_metrics(face, static_cast<GFNT_LineMetricsPolicy>(0), nullptr, &line, &error);
  if (gfnt_face_axis_count(face, &count, &error) == GFNT_OK) {
    for (size_t i = 0; i < std::min<size_t>(count, 4); ++i) {
      GFNT_Axis axis;
      gfnt_face_axis_at(face, i, &axis, &error);
    }
  }
  if (gfnt_face_instance_count(face, &count, &error) == GFNT_OK) {
    for (size_t i = 0; i < std::min<size_t>(count, 4); ++i) {
      GFNT_NamedInstance instance;
      gfnt_face_instance_at(face, i, &instance, &error);
    }
  }
  if (gfnt_face_stat_value_count(face, &count, &error) == GFNT_OK) {
    for (size_t i = 0; i < std::min<size_t>(count, 8); ++i) {
      GFNT_StatValue value;
      uint16_t axis = 0;
      GFNT_F16Dot16 at = 0;
      gfnt_face_stat_value_at(face, i, &value, &error);
      gfnt_face_stat_value_pair(face, i, 0, &axis, &at, &error);
    }
  }
  for (uint32_t glyph = 0; glyph < glyphs; ++glyph) {
    bool flag = false, present = false;
    int32_t number = 0;
    GFNT_Box box;
    size_t n = 0;
    gfnt_face_glyph_is_composite(face, glyph, &flag, &error);
    gfnt_face_glyph_stated_box(face, glyph, &box, &error);
    gfnt_face_glyph_side_bearing(face, glyph, nullptr, &number, &error);
    const uint8_t * program = nullptr;
    size_t length = 0;
    if (gfnt_face_glyph_program(face, glyph, &program, &length, &error) == GFNT_OK && length) {
      GFNT_ProgramReport report;
      gfnt_program_validate(program, length, &report);
      gfnt_program_disassemble(program, length, sink());
    }
    if (gfnt_face_color_layer_count(face, glyph, &n, &error) == GFNT_OK) {
      for (size_t i = 0; i < std::min<size_t>(n, 4); ++i) {
        GFNT_ColorLayer layer;
        gfnt_face_color_layer(face, glyph, i, &layer, &error);
      }
    }
    GFNT_PaintVisitor visitor{};
    visitor.enter = [](void * seen, const GFNT_ColorPaint *, size_t) {
      return ++*static_cast<int *>(seen) < 200;
    };
    int seen = 0;
    gfnt_face_color_paint_walk(face, glyph, nullptr, &visitor, &seen, &error);
    GFNT_PaintRef ref;
    GFNT_ColorPaint paint;
    if (gfnt_face_color_base_paint(face, glyph, &ref, &error) == GFNT_OK
        && gfnt_face_color_paint(face, ref, nullptr, &paint, &error) == GFNT_OK) {
      GFNT_ColorLine colors;
      GFNT_ColorStop stop;
      gfnt_face_color_line(face, &paint, &colors, &error);
      gfnt_face_color_stop(face, &paint, 0, nullptr, &stop, &error);
    }
    GFNT_ColorBox clip;
    gfnt_face_color_clip(face, glyph, nullptr, &clip, &present, &error);
    GFNT_SvgDocument document;
    gfnt_face_glyph_svg(face, glyph, &document, &present, &error);
    for (int which = 0; which < 2; ++which) {
      gfnt_face_math_glyph_value(face, nullptr, glyph, static_cast<GFNT_MathGlyphValue>(which),
          &present, &number, &error);
    }
    gfnt_face_math_is_extended_shape(face, glyph, &flag, &error);
    for (int corner = 0; corner < 4; ++corner) {
      const auto at = static_cast<GFNT_MathKernCorner>(corner);
      if (gfnt_face_math_kern_count(face, glyph, at, &present, &n, &error) == GFNT_OK && present) {
        gfnt_face_math_kern_height_at(face, nullptr, glyph, at, 0, &number, &error);
        gfnt_face_math_kern_value_at(face, nullptr, glyph, at, 0, &number, &error);
      }
    }
    for (bool vertical : {false, true}) {
      if (gfnt_face_math_variant_count(face, glyph, vertical, &n, &error) == GFNT_OK && n) {
        GFNT_MathVariant variant;
        gfnt_face_math_variant_at(face, glyph, vertical, 0, &variant, &error);
      }
      if (gfnt_face_math_assembly_count(face, glyph, vertical, &n, &error) == GFNT_OK && n) {
        GFNT_MathPart part;
        gfnt_face_math_assembly_part_at(face, glyph, vertical, 0, &part, &error);
        gfnt_face_math_assembly_italics_correction(face, nullptr, glyph, vertical, &number, &error);
      }
    }
    int32_t carets[8];
    gfnt_face_ligature_carets(face, glyph, 0, nullptr, 12, carets, 8);
  }
  for (int constant = 0; constant < 8; ++constant) {
    int32_t value = 0;
    gfnt_face_math_constant(face, nullptr, static_cast<GFNT_MathConstant>(constant), &value, &error);
  }
  for (GFNT_Tag baseline : {GFNT_TAG('r', 'o', 'm', 'n'), GFNT_TAG('i', 'd', 'e', 'o')}) {
    int32_t at = 0;
    gfnt_face_baseline(face, baseline, 0, GFNT_TAG('l', 'a', 't', 'n'), nullptr, 12, &at);
  }
  int32_t values[64];
  gfnt_face_cvt_values(face, nullptr, values, 64, &error);
}

/** One thing done with a face, its allocations from @p a, its answer in @p digest. */
using Operation = std::function<GFNT_Result(const GFNT_Face *, const GFNT_Allocator * a, Digest &)>;

GFNT_Result blob_answer(GFNT_Result result, GFNT_Blob * blob, Digest & digest) {
  if (result == GFNT_OK) {
    digest.add(blob);
    gfnt_blob_destroy(blob);
  }
  return result;
}

/** The variation to work at: halfway along every axis, or the default. */
struct Location {
  GFNT_F2Dot14 coords[8] = {};
  GFNT_Variation variation{};
  bool refused = false;
  explicit Location(const GFNT_Face * face) {
    size_t count = 0;
    const GFNT_Result result = gfnt_face_axis_count(face, &count, nullptr);
    refused = result == GFNT_ERR_OOM;
    if (result != GFNT_OK) {
      count = 0;
    }
    count = std::min<size_t>(count, 8);
    for (size_t i = 0; i < count; ++i) {
      coords[i] = static_cast<GFNT_F2Dot14>(i % 2 ? -0x2000 : 0x2000);
    }
    variation.coords = coords;
    variation.count = count;
  }
};

std::vector<Operation> operations() {
  std::vector<Operation> out;
  out.push_back([](const GFNT_Face * face, const GFNT_Allocator * a, Digest & d) {
    bool refused = false;
    const std::vector<uint32_t> text = mapped(face, 12, &refused);
    if (refused) {
      return GFNT_ERR_OOM;
    }
    GFNT_ShapedRun run{};
    GFNT_ShapeOptions options{};
    GFNT_Error error;
    Location at(face);
    if (at.refused) {
      return GFNT_ERR_OOM;
    }
    options.variation = &at.variation;
    GFNT_Result result = gfnt_face_shape(face, text.data(), text.size(), &options, a, &run, &error);
    if (result == GFNT_OK) {
      for (size_t i = 0; i < run.count; ++i) {
        d.add(run.glyphs[i].glyph);
        d.add(static_cast<uint64_t>(run.glyphs[i].x_advance));
      }
      gfnt_shaped_run_free(&run);
    }
    return result;
  });
  for (bool hinted : {false, true}) {
    out.push_back([hinted](const GFNT_Face * face, const GFNT_Allocator * a, Digest & d) {
      GFNT_Result first = GFNT_OK;
      Location at(face);
      if (at.refused) {
        return GFNT_ERR_OOM;
      }
    if (at.refused) {
      return GFNT_ERR_OOM;
    }
      GFNT_RasterOptions options{};
      options.hint_mode = hinted ? GFNT_HINT_MODE_AUTO : GFNT_HINT_MODE_FONT;
      options.variation = &at.variation;
      const size_t glyphs = std::min<size_t>(glyph_count(face), 6);
      for (uint32_t glyph = 1; glyph < glyphs; ++glyph) {
        GFNT_Coverage coverage{};
        GFNT_Error error;
        GFNT_Result result = gfnt_face_render_glyph(face, glyph, 17, &options, a, &coverage, &error);
        if (result == GFNT_OK) {
          d.add(gfnt_coverage_hash(&coverage));
          gfnt_coverage_destroy(&coverage);
        }
        if (result == GFNT_ERR_OOM) {
          first = result;
        }
        d.add(static_cast<uint64_t>(result == GFNT_OK));
      }
      return first;
    });
  }
  out.push_back([](const GFNT_Face * face, const GFNT_Allocator * a, Digest & d) {
    GFNT_Result first = GFNT_OK;
    Location at(face);
    if (at.refused) {
      return GFNT_ERR_OOM;
    }
    const size_t glyphs = std::min<size_t>(glyph_count(face), 8);
    for (uint32_t glyph = 0; glyph < glyphs; ++glyph) {
      GFNT_Outline * outline = nullptr;
      GFNT_Error error;
      GFNT_Result result = gfnt_face_glyph_outline(face, glyph, &at.variation, a, &outline, &error);
      if (result == GFNT_OK) {
        d.add(gfnt_outline_point_count(outline));
        gfnt_outline_path_dump(outline, sink());
        gfnt_outline_destroy(outline);
      }
      if (result == GFNT_ERR_OOM) {
        first = result;
      }
      d.add(static_cast<uint64_t>(result == GFNT_OK));
    }
    return first;
  });
  for (GFNT_HintMode mode : {GFNT_HINT_MODE_FONT, GFNT_HINT_MODE_AUTO_XY}) {
    out.push_back([mode](const GFNT_Face * face, const GFNT_Allocator * a, Digest & d) {
      GFNT_HintContext * context = nullptr;
      GFNT_Error error;
      Location at(face);
      if (at.refused) {
        return GFNT_ERR_OOM;
      }
    if (at.refused) {
      return GFNT_ERR_OOM;
    }
      GFNT_Result first = gfnt_hint_context_create(face, 13, GFNT_HINT_VERSION_AUTO, mode,
          &at.variation, &context, &error);
      if (first != GFNT_OK) {
        return first;
      }
      const size_t glyphs = std::min<size_t>(glyph_count(face), 8);
      for (uint32_t glyph = 0; glyph < glyphs; ++glyph) {
        GFNT_Outline * outline = nullptr;
        GFNT_HintStatus status;
        GFNT_F26Dot6 advance = 0;
        GFNT_Result result = gfnt_face_hinted_outline(face, context, glyph, a, &outline, &status,
            &advance, &error);
        if (result == GFNT_OK) {
          d.add(gfnt_outline_point_count(outline));
          d.add(static_cast<uint64_t>(advance));
          gfnt_outline_destroy(outline);
        }
        if (result == GFNT_ERR_OOM) {
          first = result;
        }
      }
      gfnt_hint_context_destroy(context);
      return first;
    });
  }
  for (bool retain : {false, true}) {
    out.push_back([retain](const GFNT_Face * face, const GFNT_Allocator * a, Digest & d) {
      bool refused = false;
      const std::vector<uint32_t> text = mapped(face, 16, &refused);
      if (refused) {
        return GFNT_ERR_OOM;
      }
      GFNT_SubsetOptions options;
      gfnt_subset_options_init(&options);
      options.codepoints = text.data();
      options.codepoint_count = text.size();
      options.retain_gids = retain;
      GFNT_Blob * blob = nullptr;
      GFNT_Error error;
      GFNT_Result result = gfnt_subset(face, &options, nullptr, a, &blob, &error);
      return blob_answer(result, blob, d);
    });
  }
  out.push_back([](const GFNT_Face * face, const GFNT_Allocator * a, Digest & d) {
    GFNT_Blob * blob = nullptr;
    GFNT_Error error;
    const GFNT_Result result = gfnt_write_cff(face, nullptr, a, &blob, &error);
      return blob_answer(result, blob, d);
  });
  out.push_back([](const GFNT_Face * face, const GFNT_Allocator * a, Digest & d) {
    GFNT_Blob * blob = nullptr;
    GFNT_Error error;
    const GFNT_Result result = gfnt_write_type1(face, static_cast<GFNT_Type1Format>(1), nullptr, a, &blob, &error);
      return blob_answer(result, blob, d);
  });
  for (int format = 0; format < 4; ++format) {
    out.push_back([format](const GFNT_Face * face, const GFNT_Allocator * a, Digest & d) {
      GFNT_Blob * blob = nullptr;
      GFNT_Error error;
      const GFNT_Result result = gfnt_write_bitmap_font(face, 0, static_cast<GFNT_BitmapFormat>(format),
                             nullptr, a, &blob, &error);
      return blob_answer(result, blob, d);
    });
  }
  for (int kind = 0; kind < 3; ++kind) {
    out.push_back([kind](const GFNT_Face * face, const GFNT_Allocator * a, Digest & d) {
      std::vector<GFNT_WriteTable> tables;
      for (size_t i = 0; i < gfnt_face_table_count(face); ++i) {
        GFNT_WriteTable table{};
        if (gfnt_face_table_tag_at(face, i, &table.tag) == GFNT_OK
            && gfnt_face_table_data(face, table.tag, &table.data, &table.length) == GFNT_OK) {
          tables.push_back(table);
        }
      }
      GFNT_Blob * blob = nullptr;
      GFNT_Error error;
      const GFNT_Tag flavour = gfnt_face_flavour(face);
      GFNT_Result result = kind == 0
          ? gfnt_write_woff(flavour, tables.data(), tables.size(), nullptr, a, &blob, &error)
          : kind == 1
          ? gfnt_write_woff2(flavour, tables.data(), tables.size(), nullptr, a, &blob, &error)
          : gfnt_write_sfnt(flavour, tables.data(), tables.size(), nullptr, a, &blob, &error);
      return blob_answer(result, blob, d);
    });
  }
  out.push_back([](const GFNT_Face * face, const GFNT_Allocator * a, Digest & d) {
    std::vector<uint32_t> glyphs;
    for (uint32_t i = 0; i < std::min<size_t>(glyph_count(face), 16); ++i) {
      glyphs.push_back(i);
    }
    GFNT_Blob * blob = nullptr;
    GFNT_Error error;
    const GFNT_Result result = gfnt_pdf_widths(face, glyphs.data(), glyphs.size(), nullptr, nullptr, a,
                           &blob, &error);
      return blob_answer(result, blob, d);
  });
  out.push_back([](const GFNT_Face * face, const GFNT_Allocator * a, Digest & d) {
    GFNT_Result first = GFNT_OK;
    for (uint16_t id = 0; id < 4; ++id) {
      char * text = nullptr;
      size_t length = 0;
      GFNT_Error error;
      GFNT_Result result = gfnt_face_name(face, id, 0x409, a, &text, &length, &error);
      if (result == GFNT_OK) {
        d.add(text, length);
        gfnt_name_free(a, text);
      }
      char * name = nullptr;
      GFNT_Result named = gfnt_face_glyph_name(face, id, a, &name, &length, &error);
      if (named == GFNT_OK) {
        d.add(name, length);
        uint32_t glyph = 0;
        gfnt_face_glyph_for_name(face, name, &glyph, &error);
        gfnt_glyph_name_free(a, name);
      }
      if (result == GFNT_ERR_OOM || named == GFNT_ERR_OOM) {
        first = GFNT_ERR_OOM;
      }
    }
    return first;
  });
  out.push_back([](const GFNT_Face * face, const GFNT_Allocator *, Digest & d) {
    GFNT_Result first = GFNT_OK;
    size_t strikes = 0;
    GFNT_Error error;
    const GFNT_Result counted = gfnt_face_strike_count(face, &strikes, &error);
    if (counted != GFNT_OK) {
      return counted == GFNT_ERR_OOM ? counted : first;
    }
    for (size_t strike = 0; strike < std::min<size_t>(strikes, 3); ++strike) {
      GFNT_Strike about;
      gfnt_face_strike_at(face, strike, &about, &error);
      for (uint32_t glyph = 0; glyph < std::min<size_t>(glyph_count(face), 12); ++glyph) {
        GFNT_BitmapGlyph bitmap{};
        GFNT_Result result = gfnt_face_glyph_bitmap(face, glyph, strike, &bitmap, &error);
        if (result == GFNT_OK) {
          d.add(gfnt_bitmap_pixel(&bitmap, 0, 0));
          gfnt_bitmap_dump(&bitmap, sink());
        }
        GFNT_GlyphImage image{};
        GFNT_Result other = gfnt_face_glyph_image(face, glyph, strike, &image, &error);
        GFNT_ColorBitmap color{};
        GFNT_Result third = gfnt_face_glyph_color_bitmap(face, glyph, strike, &color, &error);
        if (third == GFNT_OK) {
          gfnt_color_bitmap_to_8bit(&color);
          gfnt_color_bitmap_free(&color);
        }
        if (result == GFNT_ERR_OOM || other == GFNT_ERR_OOM || third == GFNT_ERR_OOM) {
          first = GFNT_ERR_OOM;
        }
      }
    }
    return first;
  });
  return out;
}

std::vector<uint8_t> file_bytes(const std::string & path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/** Every font in MANIFEST: what the generator wrote, so a new fixture joins by itself. */
std::vector<std::string> fixtures() {
  std::vector<std::string> out;
  std::ifstream manifest(gfnttest::data("fonts/MANIFEST"));
  std::string line;
  while (std::getline(manifest, line)) {
    const std::string name = line.substr(0, line.find_first_of(" \t"));
    const size_t dot = name.rfind('.');
    if (name.empty() || name[0] == '#' || dot == std::string::npos
        || name.substr(dot) == ".shape") {
      continue;
    }
    out.push_back(name);
  }
  return out;
}

/** Load @p bytes and do everything, then check nothing is left. */
void survive(const std::vector<uint8_t> & bytes, const std::string & what) {
  FailingAllocator counting(static_cast<size_t>(-1));
  GFNT_Limits * limits = nullptr;
  GFNT_Error error;
  GFNT_Blob * blob = nullptr;
  if (gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_BORROWED, limits,
          counting.get(), &blob, &error) != GFNT_OK) {
    ASSERT_EQ(counting.live(), 0u) << what;
    return;
  }
  size_t faces = 0;
  gfnt_face_count(blob, limits, &faces, &error);
  for (size_t index = 0; index < std::min<size_t>(faces, 2); ++index) {
    GFNT_Face * face = nullptr;
    if (gfnt_face_load(blob, index, limits, counting.get(), &face, &error) != GFNT_OK) {
      continue;
    }
    read_everything(face);
    for (const Operation & operation : operations()) {
      Digest digest;
      const GFNT_Result result = operation(face, counting.get(), digest);
      EXPECT_NE(result, GFNT_ERR_INTERNAL) << what;
      EXPECT_NE(result, GFNT_ERR_OOM) << what;
    }
    gfnt_face_free(face);
  }
  gfnt_blob_destroy(blob);
  ASSERT_EQ(counting.live(), 0u) << what;
}

/** The fixtures in the @p part-th quarter, so each quarter is a test of its own. */
std::vector<std::string> quarter(size_t part) {
  const std::vector<std::string> all = fixtures();
  std::vector<std::string> out;
  for (size_t i = part; i < all.size(); i += 4) {
    out.push_back(all[i]);
  }
  return out;
}

void damage(size_t part) {
  ASSERT_GT(fixtures().size(), 100u);
  for (const std::string & name : quarter(part)) {
    const std::vector<uint8_t> whole = file_bytes(gfnttest::data("fonts/" + name));
    ASSERT_FALSE(whole.empty()) << name;
    survive(whole, name);
    // Cut short, at places spread over the file.
    for (size_t cut : {size_t(1), size_t(4), size_t(12), whole.size() / 8, whole.size() / 3,
             whole.size() / 2, whole.size() * 3 / 4, whole.size() - 1}) {
      survive({whole.begin(), whole.begin() + std::min(cut, whole.size())},
          name + " cut to " + std::to_string(cut));
    }
    // Two bytes overwritten, at places a fixed sequence picks, with the values
    // that are most likely to be taken for a count or an offset.
    uint64_t state = 0x9E3779B97F4A7C15ull;
    for (char c : name) {
      state = (state ^ static_cast<uint8_t>(c)) * 1099511628211ull;
    }
    for (int trial = 0; trial < 24 && whole.size() >= 4; ++trial) {
      state = state * 6364136223846793005ull + 1442695040888963407ull;
      // Half of them in the headers and directories at the front.
      const size_t span = trial % 2 ? std::min<size_t>(whole.size(), 512) : whole.size();
      const size_t at = (state >> 33) % (span - 1);
      static const uint16_t kValues[] = {0xFFFF, 0x0000, 0x7FFF, 0x0001, 0x8000, 0x0100};
      const uint16_t value = kValues[trial / 2 % 6];
      std::vector<uint8_t> broken = whole;
      broken[at] = static_cast<uint8_t>(value >> 8);
      broken[at + 1] = static_cast<uint8_t>(value);
      survive(broken, name + " with " + std::to_string(value) + " at " + std::to_string(at));
    }
    if (::testing::Test::HasFatalFailure()) {
      return;
    }
  }
}

/** Refuse every allocation of every operation in turn. */
void starve(size_t part) {
  const std::vector<Operation> all = operations();
  for (const std::string & name : quarter(part)) {
    const std::vector<uint8_t> bytes = file_bytes(gfnttest::data("fonts/" + name));
    GFNT_Error error;
    GFNT_Blob * blob = nullptr;
    ASSERT_EQ(gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_BORROWED, nullptr,
                  nullptr, &blob, &error),
        GFNT_OK);
    for (size_t which = 0; which < all.size(); ++which) {
      // What a face that is never refused answers, and what the call costs.
      FailingAllocator counting(static_cast<size_t>(-1));
      GFNT_Face * face = nullptr;
      if (gfnt_face_load(blob, 0, nullptr, counting.get(), &face, &error) != GFNT_OK) {
        break;
      }
      const size_t before = counting.requests();
      Digest want;
      const GFNT_Result expected = all[which](face, counting.get(), want);
      const size_t cost = counting.requests() - before;
      gfnt_face_free(face);
      ASSERT_EQ(counting.live(), 0u) << name << " operation " << which;
      // Every request while they are few; spread over them when they are many.
      const size_t step = cost > 24 ? cost / 24 : 1;
      for (size_t run : {size_t(1), size_t(0)}) {
        for (size_t n = 0; n < cost; n += step) {
          FailingAllocator failing(before + n, run);
          face = nullptr;
          if (gfnt_face_load(blob, 0, nullptr, failing.get(), &face, &error) != GFNT_OK) {
            continue;
          }
          Digest got;
          const GFNT_Result result = all[which](face, failing.get(), got);
          if (result == GFNT_OK && expected == GFNT_OK) {
            EXPECT_EQ(got.value, want.value)
                << name << " operation " << which << " refused " << n << " and succeeded";
          }
          failing.stop_failing();
          Digest again;
          EXPECT_EQ(all[which](face, failing.get(), again), expected)
              << name << " operation " << which << " after refusing " << n;
          EXPECT_EQ(again.value, want.value)
              << name << " operation " << which << " after refusing " << n;
          gfnt_face_free(face);
          EXPECT_EQ(failing.live(), 0u) << name << " operation " << which << " refused " << n;
          if (::testing::Test::HasFailure()) {
            gfnt_blob_destroy(blob);
            return;
          }
        }
      }
    }
    gfnt_blob_destroy(blob);
  }
}

}  // namespace

TEST(Hostile, DamagedFontsAreAnsweredAndFreed1) { damage(0); }
TEST(Hostile, DamagedFontsAreAnsweredAndFreed2) { damage(1); }
TEST(Hostile, DamagedFontsAreAnsweredAndFreed3) { damage(2); }
TEST(Hostile, DamagedFontsAreAnsweredAndFreed4) { damage(3); }
TEST(Hostile, RefusedMemoryIsReportedAndForgotten1) { starve(0); }
TEST(Hostile, RefusedMemoryIsReportedAndForgotten2) { starve(1); }
TEST(Hostile, RefusedMemoryIsReportedAndForgotten3) { starve(2); }
TEST(Hostile, RefusedMemoryIsReportedAndForgotten4) { starve(3); }

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
