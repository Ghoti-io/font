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
 * @ref GFNT_Face "GFNT_Face": loading one font out of a blob, and what a loaded face will
 * answer before any table has been parsed.
 *
 * documentation/design.md sections 5.3, 7.1 and 7.8. A face load reads the
 * offset table and the directory and stops; the tables are parsed on first
 * use, so opening a collection to ask one question costs one question.
 *
 * Reference: OpenType Specification 1.9, "Organization of an OpenType Font";
 * the Apple TrueType Reference Manual, "TrueType Collections".
 */

#include <string.h>

#include <ghoti.io/cutil/safemath.h>
#include <ghoti.io/font/macros.h>
#include "../bitmap/bitmap.h"
#include "../blob/gzip.h"
#include "../blob/woff.h"
#include "../blob/woff2.h"
#include "../type1/type1.h"
#include "sfnt.h"
#include "../tables/tables.h"

/** Bytes in a TTC header before the offset array: tag, version, numFonts. */
#define GFNT_TTC_HEADER_BYTES 12

/**
 * The limits to use: the caller's, or the defaults.
 */
static void gfnt_face_limits(const GFNT_Limits * limits, GFNT_Limits * out) {
  if (limits) {
    *out = *limits;
    return;
  }
  gfnt_limits_default(out);
}

/**
 * Read a `ttcf` header and report how many faces it lists and where they are.
 *
 * @param reader A reader over the whole blob, positioned anywhere.
 * @param out_count Receives numFonts.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GFNT_OK, ::GFNT_ERR_UNSUPPORTED for a TTC version this library
 *   does not read, or ::GFNT_ERR_CORRUPT.
 */
static GFNT_Result gfnt_ttc_header(GFNT_Reader * reader, size_t * out_count,
    GFNT_Error * error) {
  uint16_t major = 0;
  uint16_t minor = 0;
  uint32_t count = 0;
  size_t bytes_needed;

  if (gfnt_reader_seek(reader, 4) != GFNT_OK
      || gfnt_read_u16(reader, &major) != GFNT_OK
      || gfnt_read_u16(reader, &minor) != GFNT_OK
      || gfnt_read_u32(reader, &count) != GFNT_OK) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_FLAVOUR_COLLECTION, 4,
        GFNT_GLYPH_NONE, "the collection header ends early");
  }
  // Versions 1.0 and 2.0 differ only in the DSIG fields after the offset
  // array, which this library skips, so both read identically here.
  if (major != 1 && major != 2) {
    return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_FLAVOUR_COLLECTION,
        4, GFNT_GLYPH_NONE, "a collection version this library does not read");
  }
  (void)minor;

  // numFonts is a count from the file, so the offset array it claims has to be
  // there before the number means anything. Without this a 16-byte file can
  // claim four billion faces.
  if (!gcu_safe_mul_size(count, 4, &bytes_needed)
      || !gfnt_reader_has(reader, bytes_needed)) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_FLAVOUR_COLLECTION, 8,
        GFNT_GLYPH_NONE,
        "the collection claims more faces than its header can hold");
  }

  *out_count = count;
  return GFNT_OK;
}

/**
 * Whether a blob that is not an sfnt is one of the containers that has no
 * directory, and which.
 *
 * Ordered by how strongly each format identifies itself, strongest first, so
 * that a weak magic never gets to claim a file some other reader would have
 * recognised outright. A bare CFF is last and will stay last: its header is
 * four bytes, two of which are a version number.
 *
 * @param blob A reader over the whole blob.
 * @param out_flavour Receives the flavour, on a match.
 * @param out_tag Receives the tag its one synthetic entry should carry.
 * @return Whether anything matched.
 */
static bool gfnt_face_bare_container(const GFNT_Reader * blob,
    GFNT_Tag * out_flavour, GFNT_Tag * out_tag) {
  // Type 1 first: `0x80 0x01` and `%!` are two bytes that identify a file,
  // where a CFF header is four bytes of which two are a version number.
  if (gfnt_type1_looks_like(blob)) {
    *out_flavour = GFNT_FLAVOUR_TYPE1;
    *out_tag = GFNT_TAG_TYPE1;
    return true;
  }
  // The four bitmap containers, strongest magic first among themselves. Three of
  // them identify themselves in their first bytes, and `.hex` - which has no
  // magic at all - is tried last there. It is asked before a bare CFF and that is
  // safe rather than lucky: a CFF header's first byte is its major version, 1,
  // and a `.hex` line begins with a hexadecimal digit, so no file can satisfy
  // both probes.
  if (gfnt_bitmap_looks_like(blob, out_flavour, out_tag)) {
    return true;
  }
  if (gfnt_cff_header_plausible(blob)) {
    *out_flavour = GFNT_FLAVOUR_BARE_CFF;
    *out_tag = GFNT_TAG_CFF;
    return true;
  }
  return false;
}

/**
 * How many faces these bytes hold, the file's compression already undone.
 *
 * Split from ::gfnt_face_count() so that the gzip case can call it on the inflated
 * bytes rather than duplicating the whole decision tree.
 */
static GFNT_Result gfnt_face_count_bytes(const GFNT_Blob * blob,
    const GFNT_Limits * effective, size_t * out_count, GFNT_Error * error) {
  GFNT_Reader reader;
  GFNT_Tag tag = 0;
  GFNT_Result result;
  size_t count = 0;

  result = gfnt_reader_init_blob(&reader, blob, 0, error);
  if (result != GFNT_OK) {
    return result;
  }
  if (gfnt_read_tag(&reader, &tag) != GFNT_OK) {
    return gfnt_error_set(error, GFNT_ERR_FORMAT, 0, 0, GFNT_GLYPH_NONE,
        "too short to be a font");
  }

  if (tag == GFNT_FLAVOUR_COLLECTION) {
    result = gfnt_ttc_header(&reader, &count, error);
    if (result != GFNT_OK) {
      return result;
    }
    *out_count = count;
    return GFNT_OK;
  }
  // A WOFF 1 file holds one font, like an ordinary sfnt; whether its tables
  // inflate is for the load to say.
  if (tag == GFNT_WOFF_SIGNATURE) {
    *out_count = 1;
    return GFNT_OK;
  }
  // WOFF 2 can hold a collection, and its directory says how many faces
  // without decompressing anything.
  if (tag == GFNT_WOFF2_SIGNATURE) {
    return gfnt_woff2_face_count(blob, effective, out_count, error);
  }

  // An ordinary sfnt is one face. Whether this library can read its outlines
  // is a question for the flavour, which the directory parse answers; whether
  // it is a font at all is this one.
  if (tag != GFNT_FLAVOUR_TRUETYPE && tag != GFNT_FLAVOUR_CFF
      && tag != GFNT_FLAVOUR_APPLE_TRUE && tag != GFNT_FLAVOUR_APPLE_TYPE1) {
    GFNT_Tag flavour = 0;
    GFNT_Tag entry = 0;

    // A container with no directory is one face too. This counts without
    // parsing the font program, which is the same bargain an sfnt gets: the
    // count says a face is there and the load says whether it can be read.
    if (gfnt_face_bare_container(&reader, &flavour, &entry)) {
      *out_count = 1;
      return GFNT_OK;
    }
    return gfnt_error_set(error, GFNT_ERR_FORMAT, 0, 0, GFNT_GLYPH_NONE,
        "not an sfnt version this library recognises, a collection, a bare CFF, "
        "a Type 1 program, or a standalone bitmap font");
  }
  (void)effective;
  *out_count = 1;
  return GFNT_OK;
}

GFNT_Result gfnt_face_count(const GFNT_Blob * blob, const GFNT_Limits * limits,
    size_t * out_count, GFNT_Error * error) {
  GFNT_Reader reader;
  GFNT_Limits effective;
  GFNT_Blob * inflated = NULL;
  GFNT_Result result;

  gfnt_error_clear(error);
  if (!out_count) {
    return gfnt_error_set(error, GFNT_ERR_INVALID, 0, 0, GFNT_GLYPH_NONE,
        "nowhere to put the count");
  }
  gfnt_face_limits(limits, &effective);

  result = gfnt_reader_init_blob(&reader, blob, 0, error);
  if (result != GFNT_OK) {
    return result;
  }
  // A compressed file has to be inflated before the question can even be asked,
  // and the answer is thrown away with the bytes: counting a `.pcf.gz` costs an
  // inflate that ::gfnt_face_load() will pay again. That is the same bargain
  // counting a collection gets - the cheap question is "is a face there" and it is
  // cheap relative to reading the font, not to reading nothing.
  if (gfnt_gzip_looks_like(&reader)) {
    result = gfnt_gzip_inflate(blob, &effective, NULL, &inflated, error);
    if (result != GFNT_OK) {
      return result;
    }
    result = gfnt_face_count_bytes(inflated, &effective, out_count, error);
    gfnt_blob_destroy(inflated);
    return result;
  }
  return gfnt_face_count_bytes(blob, &effective, out_count, error);
}

/**
 * Give the face its table directory: the one the file carries, or a synthetic
 * one for a container that has no directory at all.
 *
 * @param face The face. Its blob, allocator, limits and directory_offset must
 *   already be set, and its lock must exist - a bare container's font program is
 *   parsed here, and that writes a memo.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return What the directory parse or the container's own parse returned.
 */
static GFNT_Result gfnt_face_build_directory(GFNT_Face * face,
    GFNT_Error * error) {
  GFNT_Reader blob_reader;
  GFNT_Tag flavour = 0;
  GFNT_Tag entry = 0;
  const GFNT_Cff * cff = NULL;
  const GFNT_Type1 * type1 = NULL;
  GFNT_Result result = gfnt_sfnt_parse_directory(face, error);

  // ERR_FORMAT is the directory parse saying "this is not an sfnt", which is
  // the only result that hands the blob on. A corrupt sfnt is not offered to
  // another reader: it identified itself.
  if (result != GFNT_ERR_FORMAT) {
    return result;
  }
  // Only a whole file can be another container, and that is enforced by where
  // the probe reads rather than by a test of directory_offset here: the reader
  // below starts at byte 0 of the blob, so a face inside a collection is
  // offered its container's first bytes, which say `ttcf` and match nothing. A
  // guard on directory_offset would be unreachable - there is no blob that both
  // opens with `ttcf` and opens with another container's magic.
  // `bytes` and not `blob`: a file that arrived gzipped has been inflated by now,
  // and what this probes is the container *inside* the wrapper.
  result = gfnt_reader_init_blob(&blob_reader, face->bytes, 0, error);
  if (result != GFNT_OK) {
    return result;
  }
  if (!gfnt_face_bare_container(&blob_reader, &flavour, &entry)) {
    return gfnt_error_set(error, GFNT_ERR_FORMAT, 0, 0, GFNT_GLYPH_NONE,
        "not an sfnt, a collection, or any container this library recognises");
  }
  if (flavour == GFNT_FLAVOUR_PCF || flavour == GFNT_FLAVOUR_BDF
      || flavour == GFNT_FLAVOUR_PSF || flavour == GFNT_FLAVOUR_HEX) {
    // A bitmap container builds its own directory - one entry for three of them,
    // one per table for PCF - and parses its strike at load, for the reason a
    // bare CFF's font program is parsed at load: for a container with no
    // directory the data is the identification.
    return gfnt_bitmap_derive(face, flavour, entry, error);
  }
  if (flavour == GFNT_FLAVOUR_TYPE1) {
    // Type 1 is the one container whose bytes do not exist until they are made:
    // its private half is encrypted, so there is nothing for a reader to point
    // at. gfnt_type1_derive() builds the whole program, gives the face a blob of
    // its own and the directory that describes it, and from there everything
    // above reads it like any other table.
    result = gfnt_type1_derive(face, error);
    if (result != GFNT_OK) {
      return result;
    }
    return gfnt_face_type1(face, &type1, error);
  }
  result = gfnt_sfnt_single_table_directory(face, flavour, entry, error);
  if (result != GFNT_OK) {
    return result;
  }

  // The font program is parsed now rather than on first use, which is the one
  // place this library departs from "loading a face parses the directory and
  // nothing else" (design.md section 7.8) - and it departs because for this
  // container the table *is* the identification. Four header bytes are not
  // evidence, so a blob is not a bare CFF until its whole font program has
  // parsed, and a face is not handed back for one that has not.
  //
  // The parse's own diagnostic is propagated rather than flattened to
  // ERR_FORMAT: "a DICT byte the format reserves" says far more about the file
  // than "not a font" does, and a caller who wanted the cheap question has
  // ::gfnt_face_count().
  return gfnt_face_cff(face, &cff, error);
}

static GFNT_Result gfnt_face_load_as(const GFNT_Blob * blob, size_t index,
    const GFNT_Limits * limits, const GFNT_Allocator * allocator, bool damaged,
    GFNT_Face ** out_face, GFNT_Error * error) {
  GFNT_Reader reader;
  GFNT_Tag tag = 0;
  GFNT_Limits effective;
  GFNT_Face * face;
  const GFNT_Blob * source;
  GFNT_Blob * inflated = NULL;
  size_t directory_offset = 0;
  GFNT_Result result;

  gfnt_error_clear(error);
  if (!out_face) {
    return gfnt_error_set(error, GFNT_ERR_INVALID, 0, 0, GFNT_GLYPH_NONE,
        "nowhere to put the face");
  }
  gfnt_face_limits(limits, &effective);

  result = gfnt_reader_init_blob(&reader, blob, 0, error);
  if (result != GFNT_OK) {
    return result;
  }
  // **Before the flavour is looked at**, because gzip is a wrapper and not a
  // container: inflating a `.pcf.gz` produces a PCF, and the probe that follows
  // should not know the difference. Everything below reads `source`, which is the
  // caller's blob or the inflated one, and the face takes ownership of the
  // inflated blob the moment it exists - until then, every early return frees it.
  source = blob;
  if (gfnt_gzip_looks_like(&reader)) {
    result = gfnt_gzip_inflate(blob, &effective, allocator, &inflated, error);
    if (result != GFNT_OK) {
      return result;
    }
    source = inflated;
    result = gfnt_reader_init_blob(&reader, source, 0, error);
    if (result != GFNT_OK) {
      gfnt_blob_destroy(inflated);
      return result;
    }
  }
  // WOFF 1 is the same kind of thing: a wrapper whose undoing produces an
  // ordinary sfnt, so it happens here, after any gzip layer and before the
  // flavour is read, and the face owns the rebuilt bytes in place of the file's.
  if (gfnt_woff_looks_like(&reader)) {
    GFNT_Blob * rebuilt = NULL;

    result = gfnt_woff_to_sfnt(source, &effective, allocator, &rebuilt, error);
    if (result != GFNT_OK) {
      gfnt_blob_destroy(inflated);
      return result;
    }
    gfnt_blob_destroy(inflated);
    inflated = rebuilt;
    source = inflated;
    result = gfnt_reader_init_blob(&reader, source, 0, error);
    if (result != GFNT_OK) {
      gfnt_blob_destroy(inflated);
      return result;
    }
  }
  // WOFF 2 likewise; a collection inside it comes out as a `ttcf` and is read as
  // one below.
  if (gfnt_woff2_looks_like(&reader)) {
    GFNT_Blob * rebuilt = NULL;

    result = gfnt_woff2_to_sfnt(source, &effective, allocator, &rebuilt, error);
    if (result != GFNT_OK) {
      gfnt_blob_destroy(inflated);
      return result;
    }
    gfnt_blob_destroy(inflated);
    inflated = rebuilt;
    source = inflated;
    result = gfnt_reader_init_blob(&reader, source, 0, error);
    if (result != GFNT_OK) {
      gfnt_blob_destroy(inflated);
      return result;
    }
  }
  if (gfnt_read_tag(&reader, &tag) != GFNT_OK) {
    gfnt_blob_destroy(inflated);
    return gfnt_error_set(error, GFNT_ERR_FORMAT, 0, 0, GFNT_GLYPH_NONE,
        "too short to be a font");
  }

  if (tag == GFNT_FLAVOUR_COLLECTION) {
    size_t count = 0;
    uint32_t offset = 0;

    result = gfnt_ttc_header(&reader, &count, error);
    if (result != GFNT_OK) {
      gfnt_blob_destroy(inflated);
      return result;
    }
    if (index >= count) {
      gfnt_blob_destroy(inflated);
      return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_FLAVOUR_COLLECTION,
          GFNT_TTC_HEADER_BYTES, GFNT_GLYPH_NONE,
          "the collection has no face at that index");
    }
    result = gfnt_reader_u32_at(&reader,
        GFNT_TTC_HEADER_BYTES + index * 4, &offset);
    if (result != GFNT_OK) {
      gfnt_blob_destroy(inflated);
      return result;
    }
    directory_offset = offset;
  }
  else if (index != 0) {
    // Asking for face 3 of a font that is not a collection is a caller error,
    // not a corrupt font.
    gfnt_blob_destroy(inflated);
    return gfnt_error_set(error, GFNT_ERR_INVALID, 0, 0, GFNT_GLYPH_NONE,
        "this font is not a collection and has only face 0");
  }

  if (!allocator) {
    allocator = gfnt_allocator_default();
  }
  face = allocator->calloc_fn(allocator->ctx, 1, sizeof *face);
  if (!face) {
    gfnt_blob_destroy(inflated);
    return gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, GFNT_GLYPH_NONE,
        "allocating the face");
  }
  face->blob = blob;
  face->damaged = damaged;
  // The bytes the directory describes: the caller's own, or the ones this library
  // inflated. `owned` is what gets freed, and it is NULL for an uncompressed file.
  face->bytes = source;
  face->owned = inflated;
  face->allocator = allocator;
  face->limits = effective;
  face->index = index;
  face->directory_offset = directory_offset;

  if (GCU_MUTEX_CREATE(face->lock) != 0) {
    gfnt_face_free(face);
    return gfnt_error_set(error, GFNT_ERR_INTERNAL, 0, 0, GFNT_GLYPH_NONE,
        "the platform refused a mutex for the face's table cache");
  }
  face->lock_ready = true;

  result = gfnt_face_build_directory(face, error);
  if (result != GFNT_OK) {
    gfnt_face_free(face);
    return result;
  }

  *out_face = face;
  return GFNT_OK;
}

GFNT_Result gfnt_face_load(const GFNT_Blob * blob, size_t index,
    const GFNT_Limits * limits, const GFNT_Allocator * allocator,
    GFNT_Face ** out_face, GFNT_Error * error) {
  return gfnt_face_load_as(blob, index, limits, allocator, false, out_face,
      error);
}

GFNT_Result gfnt_face_load_damaged(const GFNT_Blob * blob, size_t index,
    const GFNT_Limits * limits, const GFNT_Allocator * allocator,
    GFNT_Face ** out_face, GFNT_Error * error) {
  return gfnt_face_load_as(blob, index, limits, allocator, true, out_face,
      error);
}

/** Whether @p d is what gfnt_face_load_described() takes. */
static bool gfnt_descriptors_valid(const GFNT_FaceDescriptors * d) {
  if (!d->ranges != !d->range_count || d->ascent < 0 || d->descent < 0 || d->line_gap < 0 || d->size_adjust < 0
      || d->weight_min < 0 || d->weight_max < d->weight_min || d->width_min < 0 || d->width_max < d->width_min
      || d->oblique_max < d->oblique_min || d->slope < GFNT_FACE_SLOPE_AUTO || d->slope > GFNT_FACE_SLOPE_OBLIQUE) {
    return false;
  }
  for (size_t i = 0; i < d->range_count; i++) {
    if (d->ranges[i].first > d->ranges[i].last || d->ranges[i].last > 0x10FFFF
        || (i && d->ranges[i].first <= d->ranges[i - 1].last)) {
      return false;
    }
  }
  return true;
}

GFNT_Result gfnt_face_load_described(const GFNT_Blob * blob, size_t index,
    const GFNT_FaceDescriptors * descriptors, const GFNT_Limits * limits,
    const GFNT_Allocator * allocator, GFNT_Face ** out_face, GFNT_Error * error) {
  GFNT_Face * face = NULL;
  GFNT_CodeRange * ranges = NULL;
  GFNT_Result result;

  gfnt_error_clear(error);
  if (!out_face || (descriptors && !gfnt_descriptors_valid(descriptors))) {
    return gfnt_error_set(error, GFNT_ERR_INVALID, 0, 0, GFNT_GLYPH_NONE,
        "nowhere to put the face, or descriptors that are out of range");
  }
  result = gfnt_face_load(blob, index, limits, allocator, &face, error);
  if (result != GFNT_OK) {
    return result;
  }
  if (descriptors) {
    if (descriptors->range_count) {
      if (descriptors->range_count <= SIZE_MAX / sizeof *ranges) {
        ranges = face->allocator->malloc_fn(face->allocator->ctx, descriptors->range_count * sizeof *ranges);
      }
      if (!ranges) {
        gfnt_face_free(face);
        return gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, GFNT_GLYPH_NONE,
            "copying the ranges of a described face");
      }
      memcpy(ranges, descriptors->ranges, descriptors->range_count * sizeof *ranges);
    }
    face->described = *descriptors;
    face->described.ranges = ranges;
  }
  *out_face = face;
  return GFNT_OK;
}

GFNT_F16Dot16 gfnt_face_size_adjust(const GFNT_Face * face) {
  return face && face->described.has_size_adjust ? face->described.size_adjust : 0x10000;
}

bool gfnt_face_is_for(const GFNT_Face * face, uint32_t codepoint) {
  const GFNT_FaceDescriptors * d = &face->described;
  size_t lo = 0, hi = d->range_count;

  if (!d->ranges) {
    return true;
  }
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;

    if (codepoint > d->ranges[mid].last) {
      lo = mid + 1;
    }
    else {
      hi = mid;
    }
  }
  return lo < d->range_count && codepoint >= d->ranges[lo].first;
}

size_t gfnt_first_available_face(const GFNT_Face * const * faces, size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (faces[i] && gfnt_face_is_for(faces[i], 0x20)) {
      return i;
    }
  }
  return 0;
}

void gfnt_face_read_unordered_loca(GFNT_Face * face) {
  if (face) {
    face->unordered_loca = true;
  }
}

void gfnt_face_free(GFNT_Face * face) {
  const GFNT_Allocator * allocator;

  if (!face) {
    return;
  }
  allocator = face->allocator;
  if (face->lock_ready) {
    GCU_MUTEX_DESTROY(face->lock);
  }
  // The Type 1 parse is the one that allocates: its glyph and subroutine arrays
  // are sized from the font rather than being offsets into it.
  gfnt_type1_release(allocator, &face->type1);
  gfnt_cff_cid_map_release(allocator, &face->cid_map);
  // The characters a face's glyph names give, for a face with no cmap of its own.
  gfnt_namecmap_release(allocator, &face->name_cmap);
  gfnt_post_names_release(allocator, &face->post_names);
  gfnt_cff_charset_release(allocator, &face->cff_charset);
  // A bitmap container's arenas are the same kind of thing: sized from the file
  // rather than pointing into it, because the rows are normalised on the way in.
  gfnt_bitmap_release(allocator, &face->bitmap);
  // EBLC's strike list, for the same reason: one record per bitmapSizeTable,
  // copied out so that a strike survives being handed to a caller.
  gfnt_eblc_release(allocator, &face->eblc);
  gfnt_eblc_release(allocator, &face->cblc);
  // After the EBLC, because an EBSC record's substitute index refers into that
  // strike list - nothing here points at it, but the order keeps the
  // dependency readable in one direction.
  gfnt_ebsc_release(allocator, &face->ebsc);
  // fvar's lists are copied out of a big-endian table, and avar's refer to
  // nothing else here.
  gfnt_fvar_release(allocator, &face->fvar);
  gfnt_avar_release(allocator, &face->avar);
  allocator->free_fn(allocator->ctx, face->tables);
  allocator->free_fn(allocator->ctx, (void *)face->described.ranges);
  // The caller's blob is left alone - every other face of a collection is still
  // using it - and a blob this face derived for itself is destroyed, because
  // nobody else has ever seen it.
  gfnt_blob_destroy(face->owned);
  allocator->free_fn(allocator->ctx, face);
}

size_t gfnt_face_index(const GFNT_Face * face) {
  return face ? face->index : 0;
}

GFNT_Tag gfnt_face_flavour(const GFNT_Face * face) {
  return face ? face->flavour : 0;
}

size_t gfnt_face_table_count(const GFNT_Face * face) {
  return face ? face->table_count : 0;
}

GFNT_Result gfnt_face_table_tag_at(const GFNT_Face * face, size_t index,
    GFNT_Tag * out_tag) {
  if (!face || !out_tag || index >= face->table_count) {
    return GFNT_ERR_INVALID;
  }
  *out_tag = face->tables[index].tag;
  return GFNT_OK;
}

bool gfnt_face_has_table(const GFNT_Face * face, GFNT_Tag tag) {
  return gfnt_sfnt_find(face, tag) != NULL;
}

GFNT_Result gfnt_face_table_range(const GFNT_Face * face, GFNT_Tag tag,
    size_t * out_offset, size_t * out_length) {
  const GFNT_SfntTable * entry;

  if (!face) {
    return GFNT_ERR_INVALID;
  }
  entry = gfnt_sfnt_find(face, tag);
  if (!entry) {
    return GFNT_ERR_UNSUPPORTED;
  }
  if (out_offset) {
    *out_offset = entry->offset;
  }
  if (out_length) {
    *out_length = entry->length;
  }
  return GFNT_OK;
}

GFNT_Result gfnt_face_table_data(const GFNT_Face * face, GFNT_Tag tag,
    const uint8_t ** out_data, size_t * out_length) {
  const GFNT_SfntTable * entry;
  GFNT_Reader whole;
  GFNT_Reader table;
  const uint8_t * bytes = NULL;

  if (!face || !out_data) {
    return GFNT_ERR_INVALID;
  }
  entry = gfnt_sfnt_find(face, tag);
  if (!entry) {
    return GFNT_ERR_UNSUPPORTED;
  }
  if (gfnt_reader_init_blob(&whole, face->bytes, tag, NULL) != GFNT_OK
      || gfnt_reader_sub(&whole, entry->offset, entry->length, &table) != GFNT_OK
      || gfnt_read_bytes(&table, entry->length, &bytes) != GFNT_OK) {
    return GFNT_ERR_CORRUPT;
  }
  *out_data = bytes;
  if (out_length) {
    *out_length = entry->length;
  }
  return GFNT_OK;
}

GFNT_Result gfnt_face_table_checksum(const GFNT_Face * face, GFNT_Tag tag,
    uint32_t * out_stored, uint32_t * out_computed) {
  const GFNT_SfntTable * entry;
  uint32_t computed = 0;
  GFNT_Result result;

  if (!face) {
    return GFNT_ERR_INVALID;
  }
  entry = gfnt_sfnt_find(face, tag);
  if (!entry) {
    return GFNT_ERR_UNSUPPORTED;
  }

  if (out_computed) {
    result = gfnt_sfnt_checksum(face, entry, &computed);
    if (result != GFNT_OK) {
      return result;
    }
    *out_computed = computed;
  }
  if (out_stored) {
    *out_stored = entry->checksum;
  }
  return GFNT_OK;
}

GFNT_Result gfnt_face_dump(const GFNT_Face * face, FILE * out) {
  char tag[5];

  if (!face || !out) {
    return GFNT_ERR_INVALID;
  }

  if (fprintf(out, "face: index %zu, flavour '%s' (0x%08X), %zu tables\n",
          face->index, gfnt_tag_string(face->flavour, tag),
          (unsigned)face->flavour, face->table_count)
      < 0) {
    return GFNT_ERR_IO;
  }
  // Where the offsets below point, when it is not the caller's blob. Without this
  // a dump of a gzipped PCF or a Type 1 program reads as a font whose tables run
  // past the end of the file - every offset is into bytes this library made, and
  // nothing in the dump said so.
  if (face->owned
      && fprintf(out, "bytes: %zu derived, from a %zu-byte file\n",
             gfnt_blob_size(face->bytes), gfnt_blob_size(face->blob))
          < 0) {
    return GFNT_ERR_IO;
  }
  for (size_t i = 0; i < face->table_count; ++i) {
    const GFNT_SfntTable * entry = &face->tables[i];

    if (fprintf(out,
            "table '%s': offset %zu, length %zu, checksum 0x%08X\n",
            gfnt_tag_string(entry->tag, tag), entry->offset, entry->length,
            (unsigned)entry->checksum)
        < 0) {
      return GFNT_ERR_IO;
    }
  }
  return GFNT_OK;
}
