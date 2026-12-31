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
 * libFuzzer harness for the sfnt container and every table parser behind it.
 *
 * documentation/design.md section 14.2. The whole input after the first byte is
 * a font file, so the fuzzer works on the directory, the collection header and
 * every table this library parses at once - which is the right shape for layer
 * 0, because those are all offset arithmetic over the same bytes.
 *
 * **The first byte is the options byte**, and it drives GFNT_Limits and the
 * face index. Without it the fuzzer would only ever exercise the default caps,
 * and a limit nothing reaches is a promise nobody has checked (section 15.2).
 *
 * The blob borrows the fuzzer's buffer rather than copying it, so a read one
 * byte past the end is an ASan report rather than a read of this harness's own
 * heap.
 *
 * Copyright 2026 by Corey Pennycuff
/**
 * @file
 *
 * Fuzz scanning a directory of fonts, and choosing from what it finds.
 *
 * An options byte, two bytes of length, that many bytes of an X11 index, and the font file. The
 * options say whether the index is `fonts.dir` or `fonts.alias`, and whether the font is there
 * twice. The files are written to a directory of the harness's own and scanned from it.
 *
 * What is checked beyond not crashing: the set is one that serialises and reads back, a match is a
 * face of the set, and what a fallback returns for a character is a face that maps it.
 */

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <ghoti.io/cutil/dir.h>
#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/discover.h>
#include <ghoti.io/font/match.h>

namespace {

void require(bool holds) {
  if (!holds) {
    __builtin_trap();
  }
}

std::string g_directory;

void remove_directory() {
  std::error_code ignored;
  std::filesystem::remove_all(g_directory, ignored);
}

const std::string & directory() {
  if (g_directory.empty()) {
    char * made = nullptr;
    require(gcu_dir_temp_create(nullptr, "gfnt-fuzz-scan", nullptr, &made) == GCU_FILE_OK);
    g_directory = made;
    gcu_dir_free_path(nullptr, made);
    std::atexit(remove_directory);
  }
  return g_directory;
}

void put(const std::string & name, const uint8_t * data, size_t size) {
  std::ofstream out(directory() + "/" + name, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char *>(data), static_cast<std::streamsize>(size));
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size) {
  if (size < 3) {
    return 0;
  }
  const uint8_t options = data[0];
  size_t index = static_cast<size_t>(data[1]) << 8 | data[2];
  data += 3;
  size -= 3;
  index = index < size ? index : size;
  put("fonts.dir", data, (options & 1u) ? index : 0);
  put("fonts.alias", data, (options & 1u) ? 0 : index);
  put("a.ttf", data + index, size - index);
  put("b.otf", data + index, (options & 2u) ? size - index : 0);

  const char * path = directory().c_str();
  GFNT_FontSet * set = nullptr;
  if (gfnt_fontset_scan(&path, 1, nullptr, 0, nullptr, &set, nullptr) != GFNT_OK) {
    return 0;
  }
  size_t need = 0;
  gfnt_fontset_serialize(set, nullptr, 0, &need, nullptr);
  std::vector<uint8_t> form(need);
  GFNT_FontSet * again = nullptr;
  require(gfnt_fontset_serialize(set, form.data(), need, &need, nullptr) == GFNT_OK);
  require(gfnt_fontset_deserialize(form.data(), need, nullptr, &again, nullptr) == GFNT_OK);
  require(gfnt_fontset_count(again) == gfnt_fontset_count(set));
  gfnt_fontset_free(again);

  for (size_t i = 0; i < gfnt_fontset_alias_count(set); ++i) {
    const char * target = nullptr;
    gfnt_fontset_resolve_alias(set, gfnt_fontset_alias_at(set, i)->name, &target, nullptr);
  }
  GFNT_FontQuery query;
  gfnt_fontquery_init(&query);
  query.weight = (options & 4u) ? 700 << 16 : 0;
  query.width = (options & 8u) ? 75 << 16 : 0;
  query.slant = static_cast<GFNT_Slant>((options >> 4) % 3u);
  for (size_t i = 0; i < gfnt_fontset_count(set) && i < 8; ++i) {
    GFNT_FontMatch match{};
    bool found = false;
    if (gfnt_fontset_match_family(set, gfnt_fontset_at(set, i)->family, &query, nullptr, &match,
            &found, nullptr) == GFNT_OK && found) {
      require(match.index < gfnt_fontset_count(set));
    }
  }
  GFNT_FontFallback * fallback = nullptr;
  if (gfnt_fontfallback_create(set, nullptr, nullptr, &fallback, nullptr) == GFNT_OK) {
    for (uint32_t c : {0x41u, 0x627u, 0x4E00u, 0x1F600u, 0xF041u}) {
      const GFNT_Face * face = nullptr;
      size_t at = 0;
      bool found = false;
      if (gfnt_fontfallback_face(fallback, c, 0, 0, &query, &face, &at, &found, nullptr) == GFNT_OK
          && found) {
        uint32_t glyph = 0;
        require(at < gfnt_fontset_count(set));
        require(gfnt_face_glyph_for_codepoint(face, c, &glyph, nullptr) == GFNT_OK && glyph != 0);
      }
    }
    gfnt_fontfallback_free(fallback);
  }
  gfnt_fontset_free(set);
  return 0;
}
