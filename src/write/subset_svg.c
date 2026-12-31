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
 * `SVG ` for a subset that keeps its glyph ids.
 *
 * documentation/design.md section 12. A document of the table is an SVG file whose elements are
 * named for glyph ids (`glyph7`), and the ids are inside the document, so renumbering the glyphs
 * would mean rewriting every document: not done, and the table is then left out. When the ids are
 * retained every document is valid as it is, so the table is written again with only the
 * documents that serve a kept glyph, in their order, each with the range it had.
 */

#include <ghoti.io/font/svg.h>
#include "../sfnt/sfnt.h"
#include "write.h"

/** Where a document of the source went: open addressing over its place and length. */
typedef struct Slot {
  const uint8_t * data;
  size_t length;
  size_t offset;
} Slot;

static Slot * find_slot(Slot * slots, size_t slot_count, const GFNT_SvgDocument * doc) {
  size_t at = (((uintptr_t)doc->data * 31u + doc->length) * 2654435761u >> 7) & (slot_count - 1);

  while (slots[at].data && (slots[at].data != doc->data || slots[at].length != doc->length)) {
    at = (at + 1) & (slot_count - 1);
  }
  return &slots[at];
}

GFNT_Result gfnt_subset_svg(const GFNT_Face * face, const uint8_t * keep, size_t count,
    const GFNT_Allocator * allocator, GFNT_WBuf * out, GFNT_Error * error) {
  const GFNT_Tag tag = GFNT_TAG('S', 'V', 'G', ' ');
  GFNT_SvgDocument doc;
  size_t total = 0;
  size_t i;
  size_t kept = 0;
  size_t offset;
  uint8_t * chosen;
  Slot * slots;
  size_t slot_count = 16;
  size_t room;
  GFNT_Reader table;
  GFNT_Result r;

  if (!gfnt_face_has_svg(face)) {
    return GFNT_OK;
  }
  r = gfnt_face_svg_document_count(face, &total, error);
  if (r == GFNT_ERR_UNSUPPORTED) {
    return GFNT_OK;   // A version this library does not read is not carried.
  }
  if (r != GFNT_OK) {
    return r;
  }
  r = gfnt_face_table_reader(face, tag, &table, error);
  if (r != GFNT_OK) {
    return r;
  }
  room = 2 + 12 * total + table.length;
  chosen = allocator->calloc_fn(allocator->ctx, total ? total : 1, 1);
  if (!chosen) {
    return gfnt_error_set(error, GFNT_ERR_OOM, tag, 0, GFNT_GLYPH_NONE, "choosing SVG documents");
  }
  for (i = 0; i < total && r == GFNT_OK; i++) {
    uint32_t g;

    r = gfnt_face_svg_document_at(face, i, &doc, error);
    for (g = doc.first_glyph; r == GFNT_OK && g <= doc.last_glyph && g < count; g++) {
      if (keep[g]) {
        chosen[i] = 1;
        kept++;
        break;
      }
    }
  }
  if (r != GFNT_OK || !kept) {
    allocator->free_fn(allocator->ctx, chosen);
    return r;
  }
  while (slot_count < 2 * kept) {
    slot_count *= 2;
  }
  slots = allocator->calloc_fn(allocator->ctx, slot_count, sizeof *slots);
  if (!slots) {
    allocator->free_fn(allocator->ctx, chosen);
    return gfnt_error_set(error, GFNT_ERR_OOM, tag, 0, GFNT_GLYPH_NONE, "choosing SVG documents");
  }
  gfnt_wbuf_u16(out, 0);
  gfnt_wbuf_u32(out, 10);
  gfnt_wbuf_u32(out, 0);
  gfnt_wbuf_u16(out, (uint32_t)kept);
  offset = 2 + 12 * kept;
  // Records may share a document, and it is written once: the first pass gives each its place,
  // and the second writes those that are still where they were first found.
  for (i = 0; i < total; i++) {
    if (chosen[i]) {
      Slot * slot;

      gfnt_face_svg_document_at(face, i, &doc, error);
      slot = find_slot(slots, slot_count, &doc);
      if (!slot->data) {
        slot->data = doc.data;
        slot->length = doc.length;
        slot->offset = offset;
        offset += doc.length;
        // Documents that overlap without being the same are more than the table holds.
        if (offset > room) {
          allocator->free_fn(allocator->ctx, slots);
          allocator->free_fn(allocator->ctx, chosen);
          return gfnt_error_set(error, GFNT_ERR_CORRUPT, tag, 0, doc.first_glyph,
              "SVG documents that overlap");
        }
      }
      else {
        chosen[i] = 2;
      }
      gfnt_wbuf_u16(out, doc.first_glyph);
      gfnt_wbuf_u16(out, doc.last_glyph);
      gfnt_wbuf_u32(out, (uint32_t)slot->offset);
      gfnt_wbuf_u32(out, (uint32_t)doc.length);
    }
  }
  for (i = 0; i < total; i++) {
    if (chosen[i] == 1) {
      gfnt_face_svg_document_at(face, i, &doc, error);
      gfnt_wbuf_bytes(out, doc.data, doc.length);
    }
  }
  allocator->free_fn(allocator->ctx, slots);
  allocator->free_fn(allocator->ctx, chosen);
  return out->oom ? gfnt_error_set(error, GFNT_ERR_OOM, tag, 0, GFNT_GLYPH_NONE,
      "building SVG") : GFNT_OK;
}
