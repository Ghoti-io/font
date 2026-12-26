/**
 * @file
 *
 * Fuzz the static instance writer: a variable font, and a location.
 *
 * The first four bytes are two 2.14 coordinates. One property is checked and not
 * only that nothing crashes: **an instance that was written loads again**, has
 * no `fvar`, and keeps the glyph count.
 */

#include <cstdint>

#include <ghoti.io/font/font.h>
#include <ghoti.io/font/write.h>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size) {
  if (size < 4) {
    return 0;
  }
  const GFNT_F2Dot14 coords[2] = {
      static_cast<GFNT_F2Dot14>((data[0] << 8) | data[1]),
      static_cast<GFNT_F2Dot14>((data[2] << 8) | data[3])};
  GFNT_Limits limits;
  gfnt_limits_default(&limits);
  limits.max_glyphs = 512;
  limits.max_blob_bytes = 1u << 20;

  GFNT_Blob * blob = nullptr;
  if (gfnt_blob_create_memory(data + 4, size - 4, GFNT_BLOB_BORROWED, &limits,
          nullptr, &blob, nullptr) != GFNT_OK) {
    return 0;
  }
  GFNT_Face * face = nullptr;
  if (gfnt_face_load(blob, 0, &limits, nullptr, &face, nullptr) == GFNT_OK) {
    size_t axes = 0;
    GFNT_Variation variation = {};
    GFNT_Blob * out = nullptr;

    if (gfnt_face_axis_count(face, &axes, nullptr) == GFNT_OK) {
      variation.coords = coords;
      variation.count = axes < 2 ? axes : 2;
    }
    if (gfnt_write_instance(face, &variation, &limits, nullptr, &out, nullptr) == GFNT_OK) {
      GFNT_Face * again = nullptr;
      size_t before = 0;
      size_t after = 0;

      if (gfnt_face_load(out, 0, nullptr, nullptr, &again, nullptr) != GFNT_OK
          || gfnt_face_has_table(again, GFNT_TAG('f', 'v', 'a', 'r'))
          || gfnt_face_num_glyphs(face, &before, nullptr) != GFNT_OK
          || gfnt_face_num_glyphs(again, &after, nullptr) != GFNT_OK || before != after) {
        __builtin_trap();
      }
      gfnt_face_free(again);
      gfnt_blob_destroy(out);
    }
    gfnt_face_free(face);
  }
  gfnt_blob_destroy(blob);
  return 0;
}
