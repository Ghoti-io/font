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
 * A static instance of a variable font, written to a file.
 *
 * Usage: font-instance <out> <font> [tag=value]...
 *        font-instance <out> <font> --coords <n>...
 *
 * Each `tag=value` names an axis and a user-space value; an axis not named takes
 * its default. After `--coords` the numbers are the normalized 2.14 coordinates
 * themselves, in `fvar` order. `tools/oracle/instance_diff.py` compares the result with
 * fontTools' instancer.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ghoti.io/font/font.h>
#include <ghoti.io/font/write.h>

#define MAX_AXES 64

static int place(const GFNT_Face * face, int count, char ** settings,
    GFNT_F2Dot14 * coords, size_t * out_axes, GFNT_Error * error) {
  GFNT_F16Dot16 user[MAX_AXES];
  size_t axes = 0;

  if (gfnt_face_axis_count(face, &axes, error) != GFNT_OK || axes > MAX_AXES) {
    return 0;
  }
  if (count > 0 && !strcmp(settings[0], "--coords")) {
    for (size_t i = 0; i < axes; ++i) {
      coords[i] = i + 1 < (size_t)count ? (GFNT_F2Dot14)atoi(settings[i + 1]) : 0;
    }
    *out_axes = axes;
    return 1;
  }
  for (size_t i = 0; i < axes; ++i) {
    GFNT_Axis axis;
    char tag[5];

    if (gfnt_face_axis_at(face, i, &axis, error) != GFNT_OK) {
      return 0;
    }
    gfnt_tag_string(axis.tag, tag);
    user[i] = axis.def;
    for (int k = 0; k < count; ++k) {
      const char * eq = strchr(settings[k], '=');

      if (eq && (size_t)(eq - settings[k]) == strlen(tag)
          && !strncmp(settings[k], tag, strlen(tag))) {
        user[i] = (GFNT_F16Dot16)(atof(eq + 1) * 65536.0);
      }
    }
  }
  *out_axes = axes;
  return gfnt_face_normalize(face, user, axes, coords, MAX_AXES, error) == GFNT_OK;
}

int main(int argc, char ** argv) {
  GFNT_Blob * blob = NULL;
  GFNT_Blob * out = NULL;
  GFNT_Face * face = NULL;
  GFNT_F2Dot14 coords[MAX_AXES];
  GFNT_Variation variation = {0};
  GFNT_Error error;
  size_t axes = 0;
  int status = 1;

  if (argc < 3) {
    fprintf(stderr, "usage: %s <out> <font> [tag=value]...\n", argv[0]);
    return 2;
  }
  gfnt_error_clear(&error);
  if (gfnt_blob_create_file(argv[2], NULL, NULL, &blob, &error) != GFNT_OK
      || gfnt_face_load(blob, 0, NULL, NULL, &face, &error) != GFNT_OK
      || !place(face, argc - 3, argv + 3, coords, &axes, &error)) {
    fprintf(stderr, "%s: %s\n", argv[2], error.message);
    goto done;
  }
  variation.coords = coords;
  variation.count = axes;
  if (gfnt_write_instance(face, &variation, NULL, NULL, &out, &error) != GFNT_OK) {
    fprintf(stderr, "%s: %s\n", argv[2], error.message);
    goto done;
  }
  FILE * file = fopen(argv[1], "wb");

  if (!file) {
    perror(argv[1]);
    goto done;
  }
  status = fwrite(gfnt_blob_data(out), 1, gfnt_blob_size(out), file) != gfnt_blob_size(out);
  status |= fclose(file) != 0;
done:
  gfnt_blob_destroy(out);
  gfnt_face_free(face);
  gfnt_blob_destroy(blob);
  return status;
}
