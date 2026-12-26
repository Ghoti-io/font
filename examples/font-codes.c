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
 * What a PDF reader draws by: the glyph of every one-byte code under the font's
 * own encoding, and of every CID in a CID-keyed font.
 *
 * Usage: font-codes <font>...
 *
 * For each font: `font <path>`, `keyed <0|1>`, then `code <n> <glyph name>` for
 * the 256 codes (or `code unsupported`), or `cid <cid> <glyph>` for every CID
 * that has a glyph. `tools/oracle/code_diff.py` compares this with fontTools.
 */

#include <inttypes.h>
#include <stdio.h>

#include <ghoti.io/font/font.h>

static void dump(const GFNT_Face * face) {
  GFNT_Error error;
  bool keyed = false;
  uint32_t glyph = 0;

  if (gfnt_face_is_cid_keyed(face, &keyed, &error) != GFNT_OK) {
    printf("refused %s\n", error.message);
    return;
  }
  printf("keyed %d\n", keyed ? 1 : 0);
  if (keyed) {
    for (uint32_t cid = 0; cid <= 0xFFFF; ++cid) {
      if (gfnt_face_glyph_for_cid(face, cid, &glyph, &error) != GFNT_OK) {
        printf("refused %s\n", error.message);
        return;
      }
      if (glyph != 0) {
        printf("cid %" PRIu32 " %" PRIu32 "\n", cid, glyph);
      }
    }
    return;
  }
  for (unsigned code = 0; code < 256; ++code) {
    GFNT_Result result = gfnt_face_glyph_for_code(face, (uint8_t)code, &glyph, &error);
    char * name = NULL;

    if (result == GFNT_ERR_UNSUPPORTED) {
      printf("code unsupported\n");
      return;
    }
    if (result != GFNT_OK) {
      printf("refused %s\n", error.message);
      return;
    }
    if (gfnt_face_glyph_name(face, glyph, NULL, &name, NULL, &error) != GFNT_OK) {
      printf("refused %s\n", error.message);
      return;
    }
    printf("code %u %s\n", code, name);
    gfnt_glyph_name_free(NULL, name);
  }
}

int main(int argc, char ** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <font>...\n", argv[0]);
    return 2;
  }
  for (int i = 1; i < argc; ++i) {
    GFNT_Blob * blob = NULL;
    GFNT_Face * face = NULL;
    GFNT_Error error;

    gfnt_error_clear(&error);
    printf("font %s\n", argv[i]);
    if (gfnt_blob_create_file(argv[i], NULL, NULL, &blob, &error) != GFNT_OK
        || gfnt_face_load(blob, 0, NULL, NULL, &face, &error) != GFNT_OK) {
      printf("refused %s\n", error.message);
    }
    else {
      dump(face);
    }
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
  return 0;
}
