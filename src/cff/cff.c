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
 * The CFF container: the header, the INDEX structures, the DICTs, the charset,
 * the encoding, and `FDSelect`.
 *
 * documentation/design.md section 7.4. What this file does *not* do is draw
 * anything: it finds bytes. `charstring.c` interprets them and `cff_glyph.c`
 * joins the two.
 *
 * Two things about a CFF are unlike every table this library read before phase
 * 2, and both are places a reader goes wrong quietly:
 *
 *   * **An INDEX's offsets are one-based from the byte before its data.** Not
 *     from the table, not from the INDEX, and not zero-based. An off-by-one here
 *     shifts every element by one byte, which for a charstring means reading its
 *     last operand as its first operator.
 *   * **A Private DICT's `Subrs` offset is relative to the Private DICT**, while
 *     every other offset in the font is relative to the table. A reader that
 *     treats them alike finds a plausible INDEX somewhere else in the font and
 *     draws nonsense from it.
 *
 * Reference: Adobe *The Compact Font Format Specification* (technical note
 * #5176), sections 5 (INDEX), 4 (DICT), 13 (charsets), 12 (encodings) and 19
 * (FDSelect).
 */

#include <ghoti.io/font/macros.h>
#include <ghoti.io/font/metrics.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "../core/fixed.h"
#include "../reader/reader.h"
#include "../sfnt/sfnt.h"
#include "../tables/tables.h"
#include "cff.h"
#include "cff_strings.h"

/** Top DICT operators this library reads. One-byte. */
#define GFNT_CFF_OP_VERSION 0
#define GFNT_CFF_OP_NOTICE 1
#define GFNT_CFF_OP_FULL_NAME 2
#define GFNT_CFF_OP_FAMILY_NAME 3
#define GFNT_CFF_OP_WEIGHT 4
#define GFNT_CFF_OP_CHARSET 15
#define GFNT_CFF_OP_ENCODING 16
#define GFNT_CFF_OP_CHARSTRINGS 17
#define GFNT_CFF_OP_PRIVATE 18
/** Private DICT operators this library reads. One-byte. */
#define GFNT_CFF_OP_SUBRS 19
#define GFNT_CFF_OP_DEFAULT_WIDTH_X 20
#define GFNT_CFF_OP_NOMINAL_WIDTH_X 21
#define GFNT_CFF_OP_BLUE_VALUES 6
#define GFNT_CFF_OP_OTHER_BLUES 7
#define GFNT_CFF_OP_FAMILY_BLUES 8
#define GFNT_CFF_OP_FAMILY_OTHER_BLUES 9
#define GFNT_CFF_OP_STD_HW 10
#define GFNT_CFF_OP_STD_VW 11
#define GFNT_CFF_OP_BLUE_SCALE 0x0c09
#define GFNT_CFF_OP_BLUE_SHIFT 0x0c0a
#define GFNT_CFF_OP_BLUE_FUZZ 0x0c0b
#define GFNT_CFF_OP_STEM_SNAP_H 0x0c0c
#define GFNT_CFF_OP_STEM_SNAP_V 0x0c0d
#define GFNT_CFF_OP_FORCE_BOLD 0x0c0e
#define GFNT_CFF_OP_LANGUAGE_GROUP 0x0c11

/** Two-byte operators, spelled as 0x0c00 | the second byte. */
#define GFNT_CFF_OP_COPYRIGHT 0x0c00
#define GFNT_CFF_OP_CHARSTRING_TYPE 0x0c06
#define GFNT_CFF_OP_FONT_MATRIX 0x0c07
#define GFNT_CFF_OP_ROS 0x0c1e
#define GFNT_CFF_OP_FDARRAY 0x0c24
#define GFNT_CFF_OP_FDSELECT 0x0c25

/**
 * 2^16, as a multiplier rather than a shift.
 *
 * **A left shift of a negative value is undefined behaviour in C**, and every
 * one of these values can be negative: a charstring operand, a DICT operand, a
 * quotient. `fuzz_charstring` reported nine of them on its first run - the
 * number decoders here and their twin in the dump - and multiplying is both
 * defined and exactly the same arithmetic on every machine this library runs on.
 */
#define GFNT_FIXED_ONE 65536

/** The escape byte that introduces a two-byte DICT operator. */
#define GFNT_CFF_DICT_ESCAPE 12

GFNT_Result gfnt_cff_index_parse(GFNT_Reader * reader,
    GFNT_CffIndex * out_index, GFNT_Error * error) {
  return gfnt_cff_index_parse_ex(reader, false, GFNT_TAG_CFF, out_index, error);
}

GFNT_Result gfnt_cff_index_parse_ex(GFNT_Reader * reader, bool wide_count,
    GFNT_Tag table, GFNT_CffIndex * out_index, GFNT_Error * error) {
  uint32_t count = 0;
  uint8_t off_size = 0;
  size_t offsets;
  size_t data_base;
  size_t last = 0;
  size_t index;
  GFNT_Result result;

  if (!reader || !out_index) {
    return GFNT_ERR_INVALID;
  }
  memset(out_index, 0, sizeof *out_index);
  if (wide_count) {
    // CFF2 counts its INDEXes in four bytes, because a glyph count past 65,535 is
    // a thing an OpenType font may have.
    result = gfnt_read_u32(reader, &count);
  }
  else {
    uint16_t narrow = 0;

    result = gfnt_read_u16(reader, &narrow);
    count = narrow;
  }
  if (result != GFNT_OK) {
    return result;
  }
  if (count == 0) {
    // An empty INDEX is its count and nothing else - no offset size, no
    // sentinel offset. A reader that always read three bytes would take the
    // next structure's first byte for an offset size.
    out_index->end = gfnt_reader_tell(reader);
    return GFNT_OK;
  }
  result = gfnt_read_u8(reader, &off_size);
  if (result != GFNT_OK) {
    return result;
  }
  if (off_size < 1 || off_size > 4) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, table,
        gfnt_reader_tell(reader) - 1, GFNT_GLYPH_NONE,
        "an INDEX whose offsets are neither one, two, three nor four bytes");
  }
  offsets = gfnt_reader_tell(reader);
  // count + 1 offsets: the extra one is where the data ends.
  if (!gfnt_reader_has(reader, ((size_t)count + 1) * off_size)) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, table, offsets,
        GFNT_GLYPH_NONE,
        "an INDEX whose offset array does not fit in the table");
  }
  data_base = offsets + ((size_t)count + 1) * off_size - 1;

  // The last offset says where the data ends, which is what makes the whole
  // INDEX's extent knowable without walking every element.
  for (index = 0; index < off_size; index++) {
    uint8_t byte = 0;

    result = gfnt_reader_u8_at(reader,
        offsets + (size_t)count * off_size + index, &byte);
    if (result != GFNT_OK) {
      return result;
    }
    last = (last << 8) | byte;
  }
  if (last < 1) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, table, offsets,
        GFNT_GLYPH_NONE,
        "an INDEX whose final offset is below one, which the one-based "
        "numbering makes impossible");
  }
  out_index->count = count;
  out_index->off_size = off_size;
  out_index->offsets = offsets;
  out_index->data_base = data_base;
  out_index->end = data_base + last;
  if (out_index->end > reader->length || out_index->end < data_base) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, table, offsets,
        GFNT_GLYPH_NONE, "an INDEX whose data runs past the end of the table");
  }
  return gfnt_reader_seek(reader, out_index->end);
}

/** One offset out of an INDEX's offset array. */
static GFNT_Result gfnt_cff_offset_at(const GFNT_Reader * table,
    const GFNT_CffIndex * index, uint32_t which, size_t * out_offset) {
  size_t value = 0;
  size_t byte_index;

  for (byte_index = 0; byte_index < index->off_size; byte_index++) {
    uint8_t byte = 0;
    GFNT_Result result = gfnt_reader_u8_at(table,
        index->offsets + (size_t)which * index->off_size + byte_index, &byte);

    if (result != GFNT_OK) {
      return result;
    }
    value = (value << 8) | byte;
  }
  *out_offset = value;
  return GFNT_OK;
}

GFNT_Result gfnt_cff_index_at(const GFNT_Reader * table,
    const GFNT_CffIndex * index, uint32_t element, GFNT_Reader * out_reader,
    GFNT_Error * error) {
  size_t start = 0;
  size_t end = 0;
  GFNT_Result result;

  if (!table || !index || !out_reader) {
    return GFNT_ERR_INVALID;
  }
  if (element >= index->count) {
    return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_CFF, 0,
        GFNT_GLYPH_NONE, "an INDEX element this INDEX does not have");
  }
  result = gfnt_cff_offset_at(table, index, element, &start);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_cff_offset_at(table, index, element + 1, &end);
  if (result != GFNT_OK) {
    return result;
  }
  if (start < 1 || end < start) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF,
        index->offsets, GFNT_GLYPH_NONE,
        "an INDEX element whose offsets run backwards");
  }
  return gfnt_reader_sub(table, index->data_base + start, end - start,
      out_reader);
}

/**
 * A DICT real number, as a 16.16, computed on integers.
 *
 * Nibble-encoded decimal: digits, a point, an exponent and a terminator. The
 * arithmetic is deliberately integer - a `strtod` here would put a `float` in
 * the path between a font's bytes and a pixel, which design.md section 1
 * forbids, and would read a comma locale's decimal point wrongly besides.
 */
static GFNT_Result gfnt_cff_real(GFNT_Reader * reader, int64_t * out_value,
    int64_t * out_fine, GFNT_Error * error) {
  int64_t mantissa = 0;
  int digits = 0;
  int fraction_digits = 0;
  int exponent = 0;
  int exponent_sign = 1;
  int dropped = 0;
  bool in_exponent = false;
  bool negative = false;
  bool saw_point = false;
  bool done = false;
  int64_t value;
  int scale;

  while (!done) {
    uint8_t byte = 0;
    int half;
    GFNT_Result result = gfnt_read_u8(reader, &byte);

    if (result != GFNT_OK) {
      return result;
    }
    for (half = 0; half < 2 && !done; half++) {
      uint8_t nibble = half == 0 ? (byte >> 4) : (byte & 0x0F);

      if (nibble <= 9) {
        if (in_exponent) {
          if (exponent < 1000) {
            exponent = exponent * 10 + nibble;
          }
        }
        else if (digits < 18) {
          mantissa = mantissa * 10 + nibble;
          // A zero before the first digit is a place and not precision.
          digits += mantissa != 0;
          if (saw_point && fraction_digits < 100000) {
            fraction_digits += 1;
          }
        }
        else if (!saw_point && dropped < 1000) {
          // Past the precision a 16.16 can carry: keep the magnitude by
          // counting the digit as a power of ten rather than dropping it.
          dropped += 1;
        }
        continue;
      }
      switch (nibble) {
        case 0x0A: saw_point = true; break;
        case 0x0B: in_exponent = true; break;
        case 0x0C: in_exponent = true; exponent_sign = -1; break;
        case 0x0E: negative = true; break;
        case 0x0F: done = true; break;
        default:
          return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF,
              gfnt_reader_tell(reader) - 1, GFNT_GLYPH_NONE,
              "a real number using the nibble the format reserves");
      }
    }
  }

  scale = exponent_sign * exponent + dropped - fraction_digits;
  value = gfnt_decimal_fixed(mantissa, scale);
  *out_value = negative ? -value : value;
  value = gfnt_saturate32(gfnt_decimal_fixed(mantissa, scale + 3));
  *out_fine = negative ? -value : value;
  return GFNT_OK;
}

/**
 * Walk a DICT, calling @p visit once per operator.
 *
 * Operands come first and the operator last, which is the opposite of every
 * other structure in an sfnt and is why this is a walk with a callback rather
 * than a struct-filling parse: the parser does not know what it is reading
 * until after it has read it.
 */
/** The `blend` operator of a CFF2 DICT, and `vsindex`, which chooses the data it blends by. */
#define GFNT_CFF2_DICT_OP_VSINDEX 22
#define GFNT_CFF2_DICT_OP_BLEND 23
/** The scalars of one ItemVariationData: at most this many regions, each with 24 fractional bits. */
#define GFNT_CFF_DICT_MAX_REGIONS 64
#define GFNT_CFF_DICT_SCALAR_BITS 24

/**
 * `blend` in a DICT: @p n values and then one delta per region for each collapse to the
 * @p n values with their deltas added in.
 *
 * The arithmetic is the charstring `blend`'s - a delta times a scalar has 40 fractional
 * bits, a value's terms are summed and rounded once to 16.16 - so that a stem and a blue
 * zone are the same number at a location whichever of them carried the blend.
 */
static GFNT_Result gfnt_cff_dict_blend(GFNT_CffDictOp * entry, GFNT_Tag table, size_t at,
    const GFNT_CharstringBlend * blend, uint32_t vsindex, GFNT_Error * error) {
  int64_t scalars[GFNT_CFF_DICT_MAX_REGIONS];
  size_t k = 0;
  size_t n;
  size_t base;
  GFNT_Result result;

  if (entry->count < 1) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, table, at, GFNT_GLYPH_NONE,
        "a DICT blend with no operand count");
  }
  result = blend->scalars(blend->user, vsindex, scalars, GFNT_CFF_DICT_MAX_REGIONS, &k);
  if (result != GFNT_OK) {
    return gfnt_error_set(error, result == GFNT_ERR_OOM ? result : GFNT_ERR_CORRUPT, table, at,
        GFNT_GLYPH_NONE, "a DICT whose vsindex names data the variation store does not have");
  }
  {
    int64_t count = entry->values[--entry->count] >> 16;

    if (count < 0 || (uint64_t)count * (k + 1u) > entry->count) {
      return gfnt_error_set(error, GFNT_ERR_CORRUPT, table, at, GFNT_GLYPH_NONE,
          "a DICT blend whose operands are fewer than its count says");
    }
    n = (size_t)count;
  }
  base = entry->count - n * (k + 1u);
  for (size_t i = 0; i < n; ++i) {
    int64_t sum = 0;

    for (size_t j = 0; j < k; ++j) {
      sum += (int64_t)gfnt_saturate32(entry->values[base + n + i * k + j]) * scalars[j];
    }
    entry->values[base + i] = gfnt_add_clamp64(entry->values[base + i],
        gfnt_round_shift(sum, GFNT_CFF_DICT_SCALAR_BITS));
  }
  entry->count = base + n;
  return GFNT_OK;
}

GFNT_Result gfnt_cff_dict_walk(GFNT_Reader * dict, GFNT_Tag table,
    size_t max_operands, GFNT_CffDictVisit visit, void * user,
    GFNT_Error * error) {
  return gfnt_cff_dict_walk_blended(dict, table, max_operands, visit, user, NULL, error);
}

/** ::gfnt_cff_dict_walk_blended(), reading a reserved byte as an unknown operator if told to. */
static GFNT_Result gfnt_cff_dict_walk_as(GFNT_Reader * dict, GFNT_Tag table,
    size_t max_operands, GFNT_CffDictVisit visit, void * user,
    const GFNT_CharstringBlend * blend, bool skip_reserved, GFNT_Error * error);

GFNT_Result gfnt_cff_dict_walk_blended(GFNT_Reader * dict, GFNT_Tag table,
    size_t max_operands, GFNT_CffDictVisit visit, void * user,
    const GFNT_CharstringBlend * blend, GFNT_Error * error) {
  return gfnt_cff_dict_walk_as(dict, table, max_operands, visit, user, blend,
      false, error);
}

static GFNT_Result gfnt_cff_dict_walk_as(GFNT_Reader * dict, GFNT_Tag table,
    size_t max_operands, GFNT_CffDictVisit visit, void * user,
    const GFNT_CharstringBlend * blend, bool skip_reserved, GFNT_Error * error) {
  GFNT_CffDictOp entry;
  uint32_t vsindex = 0;
  GFNT_Result result;

  entry.count = 0;
  while (gfnt_reader_remaining(dict) > 0) {
    uint8_t b0 = 0;
    int64_t value = 0;
    int64_t fine = 0;
    bool real = false;

    result = gfnt_read_u8(dict, &b0);
    if (result != GFNT_OK) {
      return result;
    }
    if (b0 == 30) {
      real = true;
      result = gfnt_cff_real(dict, &value, &fine, error);
      if (result != GFNT_OK) {
        return result;
      }
    }
    else if (b0 == 28) {
      int16_t narrow = 0;

      result = gfnt_read_s16(dict, &narrow);
      if (result != GFNT_OK) {
        return result;
      }
      value = (int64_t)narrow * GFNT_FIXED_ONE;
    }
    else if (b0 == 29) {
      int32_t wide = 0;

      result = gfnt_read_s32(dict, &wide);
      if (result != GFNT_OK) {
        return result;
      }
      value = (int64_t)wide * GFNT_FIXED_ONE;
    }
    else if (b0 >= 32 && b0 <= 246) {
      value = ((int64_t)b0 - 139) * GFNT_FIXED_ONE;
    }
    else if (b0 >= 247 && b0 <= 250) {
      uint8_t b1 = 0;

      result = gfnt_read_u8(dict, &b1);
      if (result != GFNT_OK) {
        return result;
      }
      value = (((int64_t)b0 - 247) * 256 + b1 + 108) * GFNT_FIXED_ONE;
    }
    else if (b0 >= 251 && b0 <= 254) {
      uint8_t b1 = 0;

      result = gfnt_read_u8(dict, &b1);
      if (result != GFNT_OK) {
        return result;
      }
      value = (-((int64_t)b0 - 251) * 256 - b1 - 108) * GFNT_FIXED_ONE;
    }
    else if ((b0 == 31 || b0 == 255) && !skip_reserved) {
      return gfnt_error_set(error, GFNT_ERR_CORRUPT, table,
          gfnt_reader_tell(dict) - 1, GFNT_GLYPH_NONE,
          "a DICT byte the format reserves");
    }
    else {
      // An operator. Everything pushed since the last one belongs to it.
      entry.op = b0;
      if (b0 == GFNT_CFF_DICT_ESCAPE) {
        uint8_t b1 = 0;

        result = gfnt_read_u8(dict, &b1);
        if (result != GFNT_OK) {
          return result;
        }
        entry.op = (uint16_t)0x0c00 | b1;
      }
      if (blend && entry.op == GFNT_CFF2_DICT_OP_BLEND) {
        // Folded into the operands the next operator takes; nothing sees it.
        result = gfnt_cff_dict_blend(&entry, table, gfnt_reader_tell(dict), blend, vsindex, error);
        if (result != GFNT_OK) {
          return result;
        }
        continue;
      }
      if (blend && entry.op == GFNT_CFF2_DICT_OP_VSINDEX && entry.count >= 1) {
        // Later blends in this DICT use the data it names.
        int64_t chosen = entry.values[0] >> 16;

        vsindex = chosen < 0 ? 0 : (uint32_t)(chosen > 0xFFFF ? 0xFFFF : chosen);
      }
      result = visit(user, &entry, error);
      if (result != GFNT_OK) {
        return result;
      }
      entry.count = 0;
      continue;
    }
    if (entry.count >= max_operands) {
      return gfnt_error_set(error, GFNT_ERR_CORRUPT, table,
          gfnt_reader_tell(dict), GFNT_GLYPH_NONE,
          "a DICT operator with more operands than the format allows");
    }
    if (entry.count < 6) {
      entry.fine[entry.count] = real ? fine : gfnt_saturate32(value) * INT64_C(1000);
    }
    entry.values[entry.count++] = value;
  }
  if (entry.count > 0) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, table,
        gfnt_reader_tell(dict), GFNT_GLYPH_NONE,
        "a DICT ending in operands with no operator to take them");
  }
  return GFNT_OK;
}

/** What the Top DICT walk is filling in. */
typedef struct GFNT_CffTopState {
  GFNT_Cff * cff;        ///< The font being described.
  size_t private_size;   ///< The Private DICT's length, from operator 18.
  size_t private_offset; ///< Where it is.
  bool private_stated;   ///< Whether operator 18 appeared at all.
} GFNT_CffTopState;

/** An operand as an offset, refusing a negative or absurd one. */
GFNT_Result gfnt_cff_offset_operand(const GFNT_CffDictOp * entry,
    GFNT_Tag table, size_t which, size_t limit, size_t * out_offset,
    GFNT_Error * error) {
  int64_t value;

  if (which >= entry->count) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, table, 0,
        GFNT_GLYPH_NONE, "a DICT operator with fewer operands than it takes");
  }
  value = entry->values[which] >> 16;
  if (value < 0 || (uint64_t)value > (uint64_t)limit) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, table, 0,
        GFNT_GLYPH_NONE, "a DICT offset outside the table it points into");
  }
  *out_offset = (size_t)value;
  return GFNT_OK;
}

static GFNT_Result gfnt_cff_top_visit(void * user,
    const GFNT_CffDictOp * entry, GFNT_Error * error) {
  GFNT_CffTopState * state = (GFNT_CffTopState *)user;
  GFNT_Cff * cff = state->cff;
  size_t offset = 0;
  GFNT_Result result;

  switch (entry->op) {
    // The Top DICT's own strings, kept as the SIDs they are. They are what a
    // container with no `name` table has to answer for itself with, and
    // resolving them here would mean holding six copies of bytes the String
    // INDEX already holds.
    case GFNT_CFF_OP_VERSION:
    case GFNT_CFF_OP_NOTICE:
    case GFNT_CFF_OP_FULL_NAME:
    case GFNT_CFF_OP_FAMILY_NAME:
    case GFNT_CFF_OP_WEIGHT:
    case GFNT_CFF_OP_COPYRIGHT: {
      int64_t value;

      if (entry->count < 1) {
        return GFNT_OK;
      }
      value = entry->values[0] >> 16;
      // SID 0 is a real string (`.notdef`), so "absent" cannot be spelled as
      // zero and is spelled as GFNT_CFF_SID_NONE instead. An out-of-range SID
      // is left absent rather than refused: a font that names itself with a
      // string it does not have is readable in every other way, and the
      // resolution is where that is reported.
      if (value < 0 || value > 0xFFFF) {
        return GFNT_OK;
      }
      switch (entry->op) {
        case GFNT_CFF_OP_VERSION: cff->sid_version = (uint32_t)value; break;
        case GFNT_CFF_OP_NOTICE: cff->sid_notice = (uint32_t)value; break;
        case GFNT_CFF_OP_FULL_NAME: cff->sid_full_name = (uint32_t)value; break;
        case GFNT_CFF_OP_FAMILY_NAME:
          cff->sid_family_name = (uint32_t)value;
          break;
        case GFNT_CFF_OP_WEIGHT: cff->sid_weight = (uint32_t)value; break;
        default: cff->sid_copyright = (uint32_t)value; break;
      }
      return GFNT_OK;
    }
    case GFNT_CFF_OP_CHARSET:
      result = gfnt_cff_offset_operand(entry, GFNT_TAG_CFF, 0, cff->length, &offset, error);
      if (result != GFNT_OK) {
        return result;
      }
      // 0, 1 and 2 are not offsets: they name the three predefined charsets,
      // and a font using one carries no charset bytes at all.
      if (offset <= 2) {
        cff->charset_predefined = true;
        cff->charset_id = (uint32_t)offset;
      }
      else {
        cff->charset = offset;
      }
      return GFNT_OK;
    case GFNT_CFF_OP_ENCODING:
      result = gfnt_cff_offset_operand(entry, GFNT_TAG_CFF, 0, cff->length, &offset, error);
      if (result != GFNT_OK) {
        return result;
      }
      if (offset <= 1) {
        cff->encoding_predefined = true;
        cff->encoding_id = (uint32_t)offset;
      }
      else {
        cff->encoding = offset;
      }
      return GFNT_OK;
    case GFNT_CFF_OP_CHARSTRINGS:
      return gfnt_cff_offset_operand(entry, GFNT_TAG_CFF, 0, cff->length,
          &state->cff->charstrings.offsets, error);
    case GFNT_CFF_OP_PRIVATE:
      if (entry->count < 2) {
        return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF, 0,
            GFNT_GLYPH_NONE,
            "a Private DICT entry without both its size and its offset");
      }
      result = gfnt_cff_offset_operand(entry, GFNT_TAG_CFF, 0, cff->length,
          &state->private_size, error);
      if (result != GFNT_OK) {
        return result;
      }
      result = gfnt_cff_offset_operand(entry, GFNT_TAG_CFF, 1, cff->length,
          &state->private_offset, error);
      if (result != GFNT_OK) {
        return result;
      }
      state->private_stated = true;
      return GFNT_OK;
    case GFNT_CFF_OP_CHARSTRING_TYPE: {
      int64_t value;

      if (entry->count < 1) {
        return GFNT_OK;
      }
      value = entry->values[0] >> 16;
      if (value != 1 && value != 2) {
        return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_CFF, 0,
            GFNT_GLYPH_NONE,
            "a CharstringType that is neither 1 nor 2, so this font's glyph "
            "programs are in a language nobody has specified");
      }
      cff->charstring_type = (uint32_t)value;
      return GFNT_OK;
    }
    case GFNT_CFF_OP_FONT_MATRIX: {
      size_t index;

      if (entry->count < 6) {
        return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF, 0,
            GFNT_GLYPH_NONE, "a FontMatrix with fewer than six numbers");
      }
      for (index = 0; index < 6; index++) {
        cff->font_matrix[index] = gfnt_saturate32(entry->values[index]);
        cff->font_matrix_fine[index] = entry->fine[index];
      }
      cff->font_matrix_stated = true;
      return GFNT_OK;
    }
    case GFNT_CFF_OP_ROS:
      // The presence of a Registry-Ordering-Supplement is what makes a font
      // CID-keyed, which changes where its Private DICTs are and what its
      // charset means. It is not a string this library reads.
      cff->is_cid = true;
      return GFNT_OK;
    case GFNT_CFF_OP_FDARRAY:
      return gfnt_cff_offset_operand(entry, GFNT_TAG_CFF, 0, cff->length,
          &cff->fdarray.offsets, error);
    case GFNT_CFF_OP_FDSELECT:
      return gfnt_cff_offset_operand(entry, GFNT_TAG_CFF, 0, cff->length, &cff->fdselect,
          error);
    default:
      // Every other operator is metadata: names, the bounding box, the hinting
      // parameters, the CID counts. Recording them would be recording constants
      // nothing reads, which section 2 of design.md names as its own mistake.
      return GFNT_OK;
  }
}

/**
 * Read a delta-encoded number array of a Private DICT into absolute values.
 *
 * `BlueValues` and the others state each number as the difference from the one before it,
 * the first from zero; the sum is taken in 64 bits and saturated. An array longer than
 * the specification allows, or a blue array of odd length (a zone is a pair), is not
 * trusted: it is dropped to nothing, which the engine reads as "no zones", rather than
 * half-used. @p pairs says the length must be even.
 */
static void gfnt_cff_delta_array(const GFNT_CffDictOp * entry, GFNT_F16Dot16 * out, size_t capacity,
    size_t * out_count, bool pairs) {
  int64_t sum = 0;
  size_t i;

  *out_count = 0;
  if (entry->count > capacity || (pairs && (entry->count & 1u))) {
    return;
  }
  for (i = 0; i < entry->count; i++) {
    sum += entry->values[i];
    out[i] = gfnt_saturate32(sum);
  }
  *out_count = entry->count;
}

/** An empty Private DICT: nothing stated, with the specification's defaults for the hint parameters. */
static void gfnt_cff_private_defaults(GFNT_CffPrivate * priv) {
  memset(priv, 0, sizeof *priv);
  gfnt_cff_hint_defaults(&priv->hint);
}

/**
 * Take one Private DICT entry into @p hint if it is a hinting parameter.
 *
 * The one reading of the parameters, shared by the CFF and CFF2 Private DICTs, whose
 * operators and operand rules are the same once a CFF2's `blend` has been folded in.
 *
 * @return true when @p entry was a hinting parameter.
 */
bool gfnt_cff_hint_param(const GFNT_CffDictOp * entry, GFNT_CharstringHintParams * hint) {
  switch (entry->op) {
    case GFNT_CFF_OP_BLUE_VALUES:
      gfnt_cff_delta_array(entry, hint->blue_values, GFNT_CS_MAX_BLUES,
          &hint->blue_value_count, true);
      return true;
    case GFNT_CFF_OP_OTHER_BLUES:
      gfnt_cff_delta_array(entry, hint->other_blues, GFNT_CS_MAX_BLUES,
          &hint->other_blue_count, true);
      return true;
    case GFNT_CFF_OP_FAMILY_BLUES:
      gfnt_cff_delta_array(entry, hint->family_blues, GFNT_CS_MAX_BLUES,
          &hint->family_blue_count, true);
      return true;
    case GFNT_CFF_OP_FAMILY_OTHER_BLUES:
      gfnt_cff_delta_array(entry, hint->family_other_blues, GFNT_CS_MAX_BLUES,
          &hint->family_other_blue_count, true);
      return true;
    case GFNT_CFF_OP_STEM_SNAP_H:
      gfnt_cff_delta_array(entry, hint->stem_snap_h, GFNT_CS_MAX_STEM_SNAPS,
          &hint->stem_snap_h_count, false);
      return true;
    case GFNT_CFF_OP_STEM_SNAP_V:
      gfnt_cff_delta_array(entry, hint->stem_snap_v, GFNT_CS_MAX_STEM_SNAPS,
          &hint->stem_snap_v_count, false);
      return true;
    case GFNT_CFF_OP_BLUE_SCALE:
      if (entry->count >= 1) {
        hint->blue_scale = gfnt_saturate32(entry->values[0]);
      }
      return true;
    case GFNT_CFF_OP_BLUE_SHIFT:
      if (entry->count >= 1) {
        hint->blue_shift = gfnt_saturate32(entry->values[0]);
      }
      return true;
    case GFNT_CFF_OP_BLUE_FUZZ:
      if (entry->count >= 1) {
        hint->blue_fuzz = gfnt_saturate32(entry->values[0]);
      }
      return true;
    case GFNT_CFF_OP_STD_HW:
      if (entry->count >= 1) {
        hint->std_hw = gfnt_saturate32(entry->values[0]);
      }
      return true;
    case GFNT_CFF_OP_STD_VW:
      if (entry->count >= 1) {
        hint->std_vw = gfnt_saturate32(entry->values[0]);
      }
      return true;
    case GFNT_CFF_OP_FORCE_BOLD:
      if (entry->count >= 1) {
        hint->force_bold = entry->values[0] != 0;
      }
      return true;
    case GFNT_CFF_OP_LANGUAGE_GROUP:
      if (entry->count >= 1) {
        hint->language_group = (int32_t)(entry->values[0] >> 16);
      }
      return true;
    default:
      return false;
  }
}

/** The specification's defaults for the hinting parameters of a Private DICT that states none. */
void gfnt_cff_hint_defaults(GFNT_CharstringHintParams * hint) {
  memset(hint, 0, sizeof *hint);
  hint->blue_scale = 2597;   /* 0.039625 in 16.16 */
  hint->blue_shift = 7 * GFNT_FIXED_ONE;
  hint->blue_fuzz = 1 * GFNT_FIXED_ONE;
}

/** What the Private DICT walk is filling in. */
typedef struct GFNT_CffPrivateState {
  GFNT_CffPrivate * priv; ///< The dictionary being filled in.
  size_t dict_at;         ///< Where the Private DICT starts, for `Subrs`.
  size_t limit;           ///< The table's length.
  size_t subrs_offset;    ///< `Subrs`, relative to `dict_at`. 0 when absent.
} GFNT_CffPrivateState;

static GFNT_Result gfnt_cff_private_visit(void * user,
    const GFNT_CffDictOp * entry, GFNT_Error * error) {
  GFNT_CffPrivateState * state = (GFNT_CffPrivateState *)user;

  switch (entry->op) {
    case GFNT_CFF_OP_SUBRS:
      // Relative to the Private DICT, uniquely in this format. See the file
      // comment: every other offset in a CFF is from the table's start.
      return gfnt_cff_offset_operand(entry, GFNT_TAG_CFF, 0, state->limit,
          &state->subrs_offset, error);
    case GFNT_CFF_OP_DEFAULT_WIDTH_X:
      if (entry->count >= 1) {
        state->priv->default_width = gfnt_saturate32(entry->values[0]);
      }
      return GFNT_OK;
    case GFNT_CFF_OP_NOMINAL_WIDTH_X:
      if (entry->count >= 1) {
        state->priv->nominal_width = gfnt_saturate32(entry->values[0]);
      }
      return GFNT_OK;
    default:
      // The hint parameters, and then the rest of the Private DICT (ExpansionFactor,
      // InitialRandomSeed), which nothing here uses.
      gfnt_cff_hint_param(entry, &state->priv->hint);
      return GFNT_OK;
  }
}

/** Parse one Private DICT, given where the Top DICT said it is. */
static GFNT_Result gfnt_cff_private_parse(const GFNT_Reader * table,
    size_t offset, size_t size, GFNT_CffPrivate * out_private,
    bool skip_reserved, GFNT_Error * error) {
  GFNT_CffPrivateState state;
  GFNT_Reader dict;
  GFNT_Result result;

  gfnt_cff_private_defaults(out_private);
  state.priv = out_private;
  state.dict_at = offset;
  state.limit = table->length;
  state.subrs_offset = 0;

  result = gfnt_reader_sub(table, offset, size, &dict);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_cff_dict_walk_as(&dict, GFNT_TAG_CFF, GFNT_CFF_DICT_MAX_OPERANDS,
      gfnt_cff_private_visit, &state, NULL, skip_reserved, error);
  if (result != GFNT_OK) {
    return result;
  }
  out_private->present = true;
  if (state.subrs_offset > 0) {
    GFNT_Reader subrs;

    result = gfnt_reader_sub(table, offset + state.subrs_offset,
        GFNT_READER_REST, &subrs);
    if (result != GFNT_OK) {
      return result;
    }
    result = gfnt_cff_index_parse(&subrs, &out_private->subrs, error);
    if (result != GFNT_OK) {
      return result;
    }
    // The sub-reader started at the Subrs INDEX, so its offsets are relative to
    // that; the rest of this file works in table coordinates.
    out_private->subrs.offsets += offset + state.subrs_offset;
    out_private->subrs.data_base += offset + state.subrs_offset;
    out_private->subrs.end += offset + state.subrs_offset;
  }
  return GFNT_OK;
}

bool gfnt_cff_header_plausible(const GFNT_Reader * blob) {
  uint8_t major = 0;
  uint8_t header_size = 0;
  GFNT_Reader reader;

  if (!blob) {
    return false;
  }
  reader = *blob;
  if (gfnt_reader_seek(&reader, 0) != GFNT_OK
      || gfnt_read_u8(&reader, &major) != GFNT_OK) {
    return false;
  }
  // minor and offSize are skipped rather than read: see below.
  if (gfnt_reader_seek(&reader, 2) != GFNT_OK
      || gfnt_read_u8(&reader, &header_size) != GFNT_OK) {
    return false;
  }
  // Exactly the two things ::gfnt_cff_parse() itself refuses a header for, and
  // nothing else. The temptation is to check more - absOffSize is 1 to 4, minor
  // is 0 in every font anybody ships - but a probe stricter than the parser
  // would give one library two doors to one format, and the bare door would
  // refuse bytes that the same bytes inside an `OTTO` are read from happily.
  // Two behaviours for one input, decided by a wrapper, is the shape of defect
  // this is written to avoid.
  //
  // So this says no more than "it could be a CFF", and ::gfnt_cff_parse() is
  // what decides. Four bytes, two of which are a version, cannot do better;
  // this is why a bare CFF is the last container tried and why the face is not
  // handed back until the whole font program has parsed.
  return major == 1 && header_size >= 4 && header_size <= blob->length;
}

/** One Font DICT's `FontMatrix`. */
typedef struct GFNT_CffMatrixState {
  GFNT_F16Dot16 matrix[6];
  int64_t fine[6];
  bool stated;
} GFNT_CffMatrixState;

static GFNT_Result gfnt_cff_matrix_visit(void * user,
    const GFNT_CffDictOp * entry, GFNT_Error * error) {
  GFNT_CffMatrixState * state = (GFNT_CffMatrixState *)user;
  size_t index;

  if (entry->op != GFNT_CFF_OP_FONT_MATRIX) {
    return GFNT_OK;
  }
  if (entry->count < 6) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF, 0,
        GFNT_GLYPH_NONE, "a FontMatrix with fewer than six numbers");
  }
  for (index = 0; index < 6; index++) {
    state->matrix[index] = gfnt_saturate32(entry->values[index]);
    state->fine[index] = entry->fine[index];
  }
  state->stated = true;
  return GFNT_OK;
}

/** `first` then `then`, as six-number matrices in 16.16. */
static void gfnt_cff_matrix_product(const GFNT_F16Dot16 * first,
    const GFNT_F16Dot16 * then, GFNT_F16Dot16 * out) {
  int row;
  int column;

  for (row = 0; row < 3; row++) {
    for (column = 0; column < 2; column++) {
      int64_t sum = (int64_t)first[2 * row] * then[column] +
          (int64_t)first[2 * row + 1] * then[2 + column];
      if (row == 2) {
        sum += (int64_t)then[4 + column] * 65536;
      }
      out[2 * row + column] = gfnt_saturate32((sum + 32768) / 65536);
    }
  }
}

/** The same product for the matrices held as a thousand times each number. */
static void gfnt_cff_fine_product(const int64_t * first, const int64_t * then,
    int64_t * out) {
  for (int row = 0; row < 3; row++) {
    for (int column = 0; column < 2; column++) {
      // A thousand times a 16.16 is up to 42 bits, so a product of two is more
      // than an int64. The second matrix is held to an int32, as the result is,
      // and the first is taken a whole part and a rest at a time.
      const int64_t unit = INT64_C(65536000);
      const int64_t across = gfnt_saturate32(then[column]);
      const int64_t down = gfnt_saturate32(then[2 + column]);
      const int64_t x = first[2 * row];
      const int64_t y = first[2 * row + 1];
      int64_t sum = x / unit * across + y / unit * down
          + (x % unit * across + y % unit * down) / unit;

      if (row == 2) {
        sum += then[4 + column];
      }
      out[2 * row + column] = gfnt_saturate32(sum);
    }
  }
}

/**
 * A CID-keyed font may state its matrix in its Font DICTs, on its own or
 * beside the Top DICT's, and a glyph is drawn by the two together.  Where
 * every Font DICT that states one states the same, that is the font's; where
 * they differ there is no one em, and the Top DICT's stands.
 */
static GFNT_Result gfnt_cff_font_dict_matrix(const GFNT_Reader * table,
    GFNT_Cff * cff, GFNT_Error * error) {
  GFNT_CffMatrixState shared = {{0}, {0}, false};
  uint32_t fd;

  for (fd = 0; fd < cff->fdarray.count; fd++) {
    GFNT_CffMatrixState one = {{0}, {0}, false};
    GFNT_Reader dict;
    GFNT_Result result =
        gfnt_cff_index_at(table, &cff->fdarray, fd, &dict, error);

    if (result == GFNT_OK) {
      result = gfnt_cff_dict_walk_as(&dict, GFNT_TAG_CFF,
          GFNT_CFF_DICT_MAX_OPERANDS, gfnt_cff_matrix_visit, &one, NULL,
          cff->damaged, error);
    }
    if (result != GFNT_OK) {
      return result;
    }
    if (!one.stated) {
      continue;
    }
    if (shared.stated &&
        memcmp(shared.matrix, one.matrix, sizeof one.matrix) != 0) {
      return GFNT_OK;
    }
    shared = one;
  }
  if (!shared.stated) {
    return GFNT_OK;
  }
  if (cff->font_matrix_stated) {
    GFNT_F16Dot16 both[6];
    gfnt_cff_matrix_product(shared.matrix, cff->font_matrix, both);
    memcpy(cff->font_matrix, both, sizeof both);
    int64_t fine[6];
    gfnt_cff_fine_product(shared.fine, cff->font_matrix_fine, fine);
    memcpy(cff->font_matrix_fine, fine, sizeof fine);
  }
  else {
    memcpy(cff->font_matrix, shared.matrix, sizeof shared.matrix);
    memcpy(cff->font_matrix_fine, shared.fine, sizeof shared.fine);
    cff->font_matrix_stated = true;
  }
  return GFNT_OK;
}

GFNT_Result gfnt_cff_parse(const GFNT_Face * face, void * out,
    void * context,
    GFNT_Error * error) {
  // There is one of this table per face, so there is nothing to select; the
  // parameter is here because every memo parser shares one signature.
  (void)context;
  GFNT_Cff * cff = (GFNT_Cff *)out;
  GFNT_CffTopState state;
  GFNT_Reader table;
  GFNT_Reader top;
  GFNT_Reader charstrings;
  GFNT_Result result;

  memset(cff, 0, sizeof *cff);
  cff->charstring_type = 2;
  cff->sid_version = GFNT_CFF_SID_NONE;
  cff->sid_notice = GFNT_CFF_SID_NONE;
  cff->sid_full_name = GFNT_CFF_SID_NONE;
  cff->sid_family_name = GFNT_CFF_SID_NONE;
  cff->sid_weight = GFNT_CFF_SID_NONE;
  cff->sid_copyright = GFNT_CFF_SID_NONE;
  cff->damaged = face->damaged;
  result = gfnt_face_table_reader(face, GFNT_TAG_CFF, &table, error);
  if (result != GFNT_OK) {
    return result;
  }
  cff->length = table.length;

  result = gfnt_read_u8(&table, &cff->major);
  if (result == GFNT_OK) {
    result = gfnt_read_u8(&table, &cff->minor);
  }
  if (result == GFNT_OK) {
    result = gfnt_read_u8(&table, &cff->header_size);
  }
  if (result == GFNT_OK) {
    result = gfnt_read_u8(&table, &cff->offset_size);
  }
  if (result != GFNT_OK) {
    return result;
  }
  if (cff->major != 1) {
    return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_CFF, 0,
        GFNT_GLYPH_NONE,
        "a CFF whose major version is not 1; a CFF2 is a different format in "
        "a different table (design.md section 7.7)");
  }
  if (cff->header_size < 4) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF, 2,
        GFNT_GLYPH_NONE,
        "a CFF header shorter than the four bytes it always has");
  }
  // The header's stated size is what the Name INDEX follows, not the four bytes
  // just read: the format allows a longer header and says to skip by this.
  result = gfnt_reader_seek(&table, cff->header_size);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_cff_index_parse(&table, &cff->names, error);
  if (result == GFNT_OK) {
    result = gfnt_cff_index_parse(&table, &cff->top_dicts, error);
  }
  if (result == GFNT_OK) {
    result = gfnt_cff_index_parse(&table, &cff->strings, error);
  }
  if (result == GFNT_OK) {
    result = gfnt_cff_index_parse(&table, &cff->gsubrs, error);
  }
  if (result != GFNT_OK) {
    return result;
  }
  if (cff->top_dicts.count < 1) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF, 0,
        GFNT_GLYPH_NONE, "a CFF with no Top DICT, so it describes no font");
  }

  // One font per table is what an sfnt-wrapped CFF holds. A FontSet with more
  // is legal CFF and is refused by name rather than silently read as its first
  // font, because which font a caller meant is a question this API cannot ask.
  if (cff->top_dicts.count > 1) {
    return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_CFF, 0,
        GFNT_GLYPH_NONE,
        "a CFF FontSet holding more than one font, which an sfnt-wrapped CFF "
        "never is and which this library has no way to let a caller choose "
        "between");
  }

  memset(&state, 0, sizeof state);
  state.cff = cff;
  result = gfnt_cff_index_at(&table, &cff->top_dicts, 0, &top, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_cff_dict_walk_as(&top, GFNT_TAG_CFF, GFNT_CFF_DICT_MAX_OPERANDS,
      gfnt_cff_top_visit, &state, NULL, face->damaged, error);
  if (result != GFNT_OK) {
    return result;
  }
  if (cff->charstrings.offsets == 0) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF, 0,
        GFNT_GLYPH_NONE,
        "a CFF Top DICT with no CharStrings offset, so the font has no glyphs "
        "to find");
  }
  // The Top DICT walk recorded the offset in `charstrings.offsets`; parse the
  // INDEX there and let it overwrite that field with the real one.
  result = gfnt_reader_sub(&table, cff->charstrings.offsets, GFNT_READER_REST,
      &charstrings);
  if (result != GFNT_OK) {
    return result;
  }
  {
    size_t base = cff->charstrings.offsets;

    result = gfnt_cff_index_parse(&charstrings, &cff->charstrings, error);
    if (result != GFNT_OK) {
      return result;
    }
    cff->charstrings.offsets += base;
    cff->charstrings.data_base += base;
    cff->charstrings.end += base;
  }
  if (cff->charstrings.count > face->limits.max_glyphs) {
    return gfnt_error_set(error, GFNT_ERR_LIMIT, GFNT_TAG_CFF, 0,
        GFNT_GLYPH_NONE,
        "more charstrings than GFNT_Limits::max_glyphs");
  }

  if (cff->fdarray.offsets != 0) {
    GFNT_Reader fdarray;
    size_t base = cff->fdarray.offsets;

    result = gfnt_reader_sub(&table, base, GFNT_READER_REST, &fdarray);
    if (result == GFNT_OK) {
      result = gfnt_cff_index_parse(&fdarray, &cff->fdarray, error);
    }
    if (result != GFNT_OK) {
      return result;
    }
    cff->fdarray.offsets += base;
    cff->fdarray.data_base += base;
    cff->fdarray.end += base;
  }
  if (cff->is_cid && cff->fdarray.count == 0) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF, 0,
        GFNT_GLYPH_NONE,
        "a CID-keyed CFF with no FDArray, so no glyph has a Private DICT");
  }
  if (cff->is_cid) {
    result = gfnt_cff_font_dict_matrix(&table, cff, error);
    if (result != GFNT_OK) {
      return result;
    }
  }
  if (state.private_stated) {
    result = gfnt_cff_private_parse(&table, state.private_offset,
        state.private_size, &cff->priv, face->damaged, error);
    if (result != GFNT_OK) {
      return result;
    }
  }
  else {
    gfnt_cff_private_defaults(&cff->priv);
  }
  return GFNT_OK;
}

GFNT_Result gfnt_face_cff(const GFNT_Face * face, const GFNT_Cff ** out_cff,
    GFNT_Error * error) {
  GFNT_Face * owner = (GFNT_Face *)face;
  GFNT_Cff scratch;
  GFNT_Result result;

  if (!face || !out_cff) {
    return GFNT_ERR_INVALID;
  }
  result = gfnt_table_cached(face, &owner->cff_state, &owner->cff, &scratch,
      sizeof scratch, gfnt_cff_parse, NULL, NULL, error);
  if (result == GFNT_OK) {
    *out_cff = &owner->cff;
  }
  return result;
}

bool gfnt_cff_glyph_bound(const GFNT_Face * face, size_t * out_bound) {
  const GFNT_Cff * cff = NULL;

  if (!gfnt_sfnt_find(face, GFNT_TAG_CFF)) {
    // A CFF2 states its glyph count the same way, in its own CharStrings INDEX,
    // and the callers want one answer to "what does the outline table imply".
    return gfnt_cff2_glyph_bound(face, out_bound);
  }
  if (gfnt_face_cff(face, &cff, NULL) != GFNT_OK) {
    return false;
  }
  *out_bound = cff->charstrings.count;
  return true;
}

void gfnt_cff_charset_release(const GFNT_Allocator * allocator, void * table) {
  GFNT_CffCharset * charset = table;

  if (charset) {
    allocator->free_fn(allocator->ctx, charset->sids);
    charset->sids = NULL;
    charset->count = 0;
  }
}

/**
 * The charset a font states for itself, as far as it can be read.
 *
 * Every glyph's name is asked for in turn by whoever builds a map of them, and
 * asking the charset's bytes each time is quadratic.
 */
static GFNT_Result gfnt_cff_charset_parse(const GFNT_Face * face, void * out,
    void * context, GFNT_Error * error) {
  GFNT_CffCharset * known = out;
  const GFNT_Cff * cff = NULL;
  GFNT_Reader table;
  GFNT_Reader charset;
  uint8_t format = 0;
  uint32_t count;
  GFNT_Result result;

  (void)context;
  *known = (GFNT_CffCharset) {0};
  result = gfnt_face_cff(face, &cff, error);
  if (result == GFNT_OK) {
    result = gfnt_face_table_reader(face, GFNT_TAG_CFF, &table, error);
  }
  if (result == GFNT_OK) {
    result = gfnt_reader_sub(&table, cff->charset, GFNT_READER_REST, &charset);
  }
  if (result == GFNT_OK) {
    result = gfnt_read_u8(&charset, &format);
  }
  if (result != GFNT_OK) {
    return result;
  }
  if (format > 2) {
    return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_CFF,
        cff->charset, GFNT_GLYPH_NONE,
        "a charset format the Compact Font Format does not define");
  }
  count = (uint32_t)cff->charstrings.count;
  known->sids = face->allocator->calloc_fn(face->allocator->ctx,
      (size_t)count + 1u, sizeof *known->sids);
  if (!known->sids) {
    return gfnt_error_set(error, GFNT_ERR_OOM, GFNT_TAG_CFF, 0,
        GFNT_GLYPH_NONE, "allocating the charset");
  }
  known->count = 1;
  while (known->count < count) {
    uint16_t first = 0;
    uint16_t left = 0;

    result = gfnt_read_u16(&charset, &first);
    if (result == GFNT_OK && format == 1) {
      uint8_t narrow = 0;

      result = gfnt_read_u8(&charset, &narrow);
      left = narrow;
    }
    else if (result == GFNT_OK && format == 2) {
      result = gfnt_read_u16(&charset, &left);
    }
    if (result != GFNT_OK) {
      // What it names before it ends it still names.
      known->stopped = result;
      break;
    }
    for (uint32_t step = 0; step <= left && known->count < count; step++) {
      known->sids[known->count++] = (uint32_t)first + step;
    }
  }
  return GFNT_OK;
}

/**
 * Walk the charset, answering one of the two questions it can be asked.
 *
 * One walk for both because they are one traversal read in two directions - a
 * glyph's SID, and the glyph a SID belongs to - and two copies of the format's
 * three arms would be two places for the range arithmetic to be wrong.
 *
 * @param by_glyph true to find @p key's SID, false to find the glyph whose SID
 *   is @p key.
 */
static GFNT_Result gfnt_cff_charset_lookup(const GFNT_Face * face,
    const GFNT_Cff * cff, bool by_glyph, uint32_t key, uint32_t * out_value,
    GFNT_Error * error) {
  GFNT_Face * owner = (GFNT_Face *)face;
  GFNT_CffCharset scratch;
  uint32_t glyph;
  GFNT_Result result;

  // Glyph 0 is `.notdef` and SID 0 is its name, in every charset and in none of
  // their bytes: the format simply does not store the first entry.
  if (by_glyph && key == 0) {
    *out_value = 0;
    return GFNT_OK;
  }
  if (!by_glyph && key == 0) {
    *out_value = 0;
    return GFNT_OK;
  }
  if (key >= cff->charstrings.count && by_glyph) {
    return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_CFF, 0, key,
        "a glyph index past the CharStrings INDEX");
  }

  if (cff->charset_predefined || cff->charset == 0) {
    uint32_t id = cff->charset_predefined ? cff->charset_id : 0;
    const uint16_t * table_of_sids = NULL;
    size_t count = 0;

    // A font with no charset at all is ISOAdobe by default, which is why the
    // absent case and the explicit 0 case are one branch.
    if (id == 1) {
      table_of_sids = gfnt_cff_expert_charset;
      count = GFNT_CFF_EXPERT_CHARSET_COUNT;
    }
    else if (id == 2) {
      table_of_sids = gfnt_cff_expert_subset_charset;
      count = GFNT_CFF_EXPERT_SUBSET_CHARSET_COUNT;
    }
    if (!table_of_sids) {
      // ISOAdobe: the first 229 SIDs in order, so a glyph's name is its index.
      if (by_glyph) {
        if (key >= GFNT_CFF_ISO_ADOBE_COUNT) {
          return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_CFF, 0, key,
              "a glyph past the ISOAdobe charset, which names only its first "
              "229 and is what a font with no charset of its own uses");
        }
        *out_value = key;
        return GFNT_OK;
      }
      if (key >= GFNT_CFF_ISO_ADOBE_COUNT
          || key >= cff->charstrings.count) {
        return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_CFF, 0,
            GFNT_GLYPH_NONE, "no glyph of this font has that name");
      }
      *out_value = key;
      return GFNT_OK;
    }
    if (by_glyph) {
      if (key >= count) {
        return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_CFF, 0, key,
            "a glyph past the predefined charset this font uses");
      }
      *out_value = table_of_sids[key];
      return GFNT_OK;
    }
    for (glyph = 0; glyph < count; glyph++) {
      if (table_of_sids[glyph] == key) {
        *out_value = glyph;
        return GFNT_OK;
      }
    }
    return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_CFF, 0,
        GFNT_GLYPH_NONE, "no glyph of this font has that name");
  }

  result = gfnt_table_cached(face, &owner->cff_charset_state,
      &owner->cff_charset, &scratch, sizeof scratch, gfnt_cff_charset_parse,
      NULL, gfnt_cff_charset_release, error);
  if (result != GFNT_OK) {
    return result;
  }
  if (by_glyph && key < owner->cff_charset.count) {
    *out_value = owner->cff_charset.sids[key];
    return GFNT_OK;
  }
  for (glyph = 1; !by_glyph && glyph < owner->cff_charset.count; glyph++) {
    if (owner->cff_charset.sids[glyph] == key) {
      *out_value = glyph;
      return GFNT_OK;
    }
  }
  if (owner->cff_charset.stopped != GFNT_OK) {
    return gfnt_error_set(error, owner->cff_charset.stopped, GFNT_TAG_CFF,
        cff->charset, by_glyph ? key : GFNT_GLYPH_NONE,
        "a charset that ends before the glyphs it names do");
  }
  if (by_glyph) {
    return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_CFF, cff->charset,
        key, "a glyph the charset stops short of naming");
  }
  return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_CFF, cff->charset,
      GFNT_GLYPH_NONE, "no glyph of this font has that name");
}

/**
 * Every glyph's SID (its CID, in a CID-keyed font), in one walk. Glyphs the
 * charset stops short of are left 0.
 */
static GFNT_Result gfnt_cff_charset_all(const GFNT_Face * face,
    const GFNT_Cff * cff, uint16_t * out, uint32_t count, GFNT_Error * error) {
  GFNT_Reader table;
  GFNT_Reader charset;
  uint8_t format = 0;
  uint32_t glyph = 1;
  GFNT_Result result;

  memset(out, 0, (size_t)count * sizeof *out);
  // A predefined charset names SIDs, and a CID-keyed font cannot mean them.
  if (cff->charset_predefined || cff->charset == 0) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF, 0,
        GFNT_GLYPH_NONE, "a CID-keyed font with a predefined charset");
  }
  result = gfnt_face_table_reader(face, GFNT_TAG_CFF, &table, error);
  if (result == GFNT_OK) {
    result = gfnt_reader_sub(&table, cff->charset, GFNT_READER_REST, &charset);
  }
  if (result == GFNT_OK) {
    result = gfnt_read_u8(&charset, &format);
  }
  if (result != GFNT_OK) {
    return result;
  }
  if (format > 2) {
    return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_CFF,
        cff->charset, GFNT_GLYPH_NONE,
        "a charset format the Compact Font Format does not define");
  }
  while (glyph < count) {
    uint16_t first = 0;
    uint32_t left = 0;
    uint32_t step;

    result = gfnt_read_u16(&charset, &first);
    if (result == GFNT_OK && format == 1) {
      uint8_t narrow = 0;

      result = gfnt_read_u8(&charset, &narrow);
      left = narrow;
    }
    else if (result == GFNT_OK && format == 2) {
      uint16_t wide = 0;

      result = gfnt_read_u16(&charset, &wide);
      left = wide;
    }
    if (result != GFNT_OK) {
      return result;
    }
    for (step = 0; step <= left && glyph < count; step++, glyph++) {
      uint32_t value = (uint32_t)first + step;

      out[glyph] = value <= 0xFFFFu ? (uint16_t)value : 0;
    }
  }
  return GFNT_OK;
}

GFNT_Result gfnt_cff_glyph_sid(const GFNT_Face * face, const GFNT_Cff * cff,
    uint32_t glyph, uint32_t * out_sid, GFNT_Error * error) {
  if (!face || !cff || !out_sid) {
    return GFNT_ERR_INVALID;
  }
  return gfnt_cff_charset_lookup(face, cff, true, glyph, out_sid, error);
}

GFNT_Result gfnt_cff_glyph_for_sid(const GFNT_Face * face, const GFNT_Cff * cff,
    uint32_t sid, uint32_t * out_glyph, GFNT_Error * error) {
  if (!face || !cff || !out_glyph) {
    return GFNT_ERR_INVALID;
  }
  return gfnt_cff_charset_lookup(face, cff, false, sid, out_glyph, error);
}

/**
 * The charset of a CID-keyed font, turned round: the glyph of each CID.
 *
 * One pass over the charset, where asking the charset for a CID at a time would
 * walk it once per character drawn.
 */
static GFNT_Result gfnt_cff_cid_map_parse(const GFNT_Face * face, void * out,
    void * context, GFNT_Error * error) {
  GFNT_CffCidMap * map = out;
  const GFNT_Cff * cff = NULL;
  uint16_t * sids;
  uint32_t glyph;
  uint32_t count;
  uint32_t top = 0;
  GFNT_Result result;

  (void)context;
  map->glyphs = NULL;
  map->count = 0;
  result = gfnt_face_cff(face, &cff, error);
  if (result != GFNT_OK) {
    return result;
  }
  count = (uint32_t)cff->charstrings.count;
  sids = face->allocator->malloc_fn(face->allocator->ctx,
      (size_t)count * sizeof *sids + 1);
  if (!sids) {
    return gfnt_error_set(error, GFNT_ERR_OOM, GFNT_TAG_CFF, 0,
        GFNT_GLYPH_NONE, "allocating a CID map");
  }
  result = gfnt_cff_charset_all(face, cff, sids, count, error);
  if (result == GFNT_OK) {
    for (glyph = 0; glyph < count; glyph++) {
      if (sids[glyph] > top) {
        top = sids[glyph];
      }
    }
    map->glyphs = face->allocator->malloc_fn(face->allocator->ctx,
        ((size_t)top + 1) * sizeof *map->glyphs);
    if (!map->glyphs) {
      result = gfnt_error_set(error, GFNT_ERR_OOM, GFNT_TAG_CFF, 0,
          GFNT_GLYPH_NONE, "allocating a CID map");
    }
    else {
      memset(map->glyphs, 0, ((size_t)top + 1) * sizeof *map->glyphs);
      map->count = top + 1;
      // Backwards, so that a CID two glyphs claim goes to the first of them.
      for (glyph = count; glyph-- > 1;) {
        map->glyphs[sids[glyph]] = (uint16_t)glyph;
      }
    }
  }
  face->allocator->free_fn(face->allocator->ctx, sids);
  return result;
}

void gfnt_cff_cid_map_release(const GFNT_Allocator * allocator, void * table) {
  GFNT_CffCidMap * map = table;

  if (allocator && map && map->glyphs) {
    allocator->free_fn(allocator->ctx, map->glyphs);
    map->glyphs = NULL;
    map->count = 0;
  }
}

GFNT_Result gfnt_cff_glyph_for_cid(const GFNT_Face * face, uint32_t cid,
    uint32_t * out_glyph, GFNT_Error * error) {
  GFNT_Face * owner = (GFNT_Face *)face;
  GFNT_CffCidMap scratch;
  GFNT_Result result;

  result = gfnt_table_cached(face, &owner->cid_map_state, &owner->cid_map,
      &scratch, sizeof scratch, gfnt_cff_cid_map_parse, NULL,
      gfnt_cff_cid_map_release, error);
  if (result == GFNT_OK) {
    *out_glyph = cid < owner->cid_map.count ? owner->cid_map.glyphs[cid] : 0;
  }
  return result;
}

GFNT_Result gfnt_cff_font_name(const GFNT_Face * face, const GFNT_Cff * cff,
    char * buffer, size_t size, size_t * out_length, GFNT_Error * error) {
  GFNT_Reader table;
  GFNT_Reader element;
  const uint8_t * bytes = NULL;
  size_t length = 0;
  GFNT_Result result;

  if (!face || !cff || !out_length || (buffer && size == 0)
      || (!buffer && size != 0)) {
    return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_CFF, 0,
        GFNT_GLYPH_NONE, "no face, no CFF, or nowhere to put the length");
  }
  if (cff->names.count == 0) {
    return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_CFF, 0,
        GFNT_GLYPH_NONE, "a CFF whose Name INDEX is empty, so the font program "
        "does not say what it is called");
  }
  result = gfnt_face_table_reader(face, GFNT_TAG_CFF, &table, error);
  if (result != GFNT_OK) {
    return result;
  }
  // Element 0 and not "the element for this face": a CFF INDEX of font names can
  // hold several, and a CFF inside an sfnt or a PDF is one font by definition -
  // the multiple-font form is a FontSet, which nothing in the wild ships.
  result = gfnt_cff_index_at(&table, &cff->names, 0, &element, error);
  if (result != GFNT_OK) {
    return result;
  }
  length = gfnt_reader_remaining(&element);
  result = gfnt_read_bytes(&element, length, &bytes);
  if (result != GFNT_OK) {
    return result;
  }
  if (buffer) {
    if (length + 1 > size) {
      return gfnt_error_set(error, GFNT_ERR_LIMIT, GFNT_TAG_CFF, 0,
          GFNT_GLYPH_NONE, "a font name longer than the caller's buffer");
    }
    if (length > 0) {
      memcpy(buffer, bytes, length);
    }
    buffer[length] = '\0';
  }
  *out_length = length;
  return GFNT_OK;
}

const char * gfnt_cff_standard_encoding_name(uint8_t code) {
  const uint16_t sid = gfnt_cff_standard_encoding[code];

  // Not CFF's table, despite living in this module: the Standard Encoding is
  // PostScript's, and a CFF carries the same one a Type 1 font does. The
  // accessor is here because the generated table is, and it is an accessor
  // rather than a shared header so that one copy of 256 entries exists.
  if (sid == 0) {
    return NULL;
  }
  if (sid >= GFNT_CFF_STANDARD_STRING_COUNT) {
    return NULL;
  }
  return gfnt_cff_standard_strings[sid];
}

GFNT_Result gfnt_cff_string(const GFNT_Face * face, const GFNT_Cff * cff,
    uint32_t sid, char * buffer, size_t size, size_t * out_length,
    GFNT_Error * error) {
  GFNT_Reader table;
  GFNT_Reader element;
  const uint8_t * bytes = NULL;
  size_t length;
  GFNT_Result result;

  // A NULL buffer with a zero size is a sizing call; a real buffer with a zero
  // size is a caller error, because there is not even room for the terminator.
  if (!face || !cff || (buffer && size == 0) || (!buffer && size != 0)) {
    return GFNT_ERR_INVALID;
  }
  if (sid < GFNT_CFF_STANDARD_STRING_COUNT) {
    const char * name = gfnt_cff_standard_strings[sid];

    length = strlen(name);
    if (!buffer) {
      if (out_length) {
        *out_length = length;
      }
      return GFNT_OK;
    }
    if (length + 1 > size) {
      return gfnt_error_set(error, GFNT_ERR_LIMIT, GFNT_TAG_CFF, 0,
          GFNT_GLYPH_NONE, "a glyph name longer than the caller's buffer");
    }
    memcpy(buffer, name, length + 1);
    if (out_length) {
      *out_length = length;
    }
    return GFNT_OK;
  }
  result = gfnt_face_table_reader(face, GFNT_TAG_CFF, &table, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_cff_index_at(&table, &cff->strings,
      sid - GFNT_CFF_STANDARD_STRING_COUNT, &element, error);
  if (result != GFNT_OK) {
    return result;
  }
  length = gfnt_reader_remaining(&element);
  if (!buffer) {
    // A sizing call: what a caller that means to allocate needs, and what the
    // face-name fallback uses. A string can be a copyright notice, so a fixed
    // buffer of the size a *glyph* name needs would refuse most of them.
    if (out_length) {
      *out_length = length;
    }
    return GFNT_OK;
  }
  if (length + 1 > size) {
    return gfnt_error_set(error, GFNT_ERR_LIMIT, GFNT_TAG_CFF, 0,
        GFNT_GLYPH_NONE, "a glyph name longer than the caller's buffer");
  }
  result = gfnt_read_bytes(&element, length, &bytes);
  if (result != GFNT_OK) {
    return result;
  }
  // A CFF string is not NUL-terminated and may hold any byte; it is copied and
  // terminated rather than pointed at, so that a caller can treat it as a C
  // string without the font deciding where it ends.
  if (length > 0) {
    memcpy(buffer, bytes, length);
  }
  buffer[length] = '\0';
  if (out_length) {
    *out_length = length;
  }
  return GFNT_OK;
}

GFNT_Result gfnt_cff_glyph_for_code(const GFNT_Face * face,
    const GFNT_Cff * cff, uint8_t code, uint32_t * out_glyph,
    GFNT_Error * error) {
  GFNT_Reader table;
  GFNT_Reader encoding;
  uint8_t format = 0;
  uint32_t glyph = 1;
  GFNT_Result result;

  if (!face || !cff || !out_glyph) {
    return GFNT_ERR_INVALID;
  }
  if (cff->encoding_predefined || cff->encoding == 0) {
    uint32_t id = cff->encoding_predefined ? cff->encoding_id : 0;

    // A font with no encoding is Standard-encoded by default, so the absent
    // case and the explicit 0 case are one branch.
    uint16_t sid = id == 1 ? gfnt_cff_expert_encoding[code]
                           : gfnt_cff_standard_encoding[code];
    if (sid == 0) {
      return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_CFF, 0,
          GFNT_GLYPH_NONE, "the predefined encoding leaves this code unassigned");
    }
    return gfnt_cff_glyph_for_sid(face, cff, sid, out_glyph, error);
  }

  result = gfnt_face_table_reader(face, GFNT_TAG_CFF, &table, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_reader_sub(&table, cff->encoding, GFNT_READER_REST, &encoding);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_read_u8(&encoding, &format);
  if (result != GFNT_OK) {
    return result;
  }
  if ((format & 0x7F) == 0) {
    uint8_t count = 0;
    uint8_t index;

    result = gfnt_read_u8(&encoding, &count);
    if (result != GFNT_OK) {
      return result;
    }
    for (index = 0; index < count; index++) {
      uint8_t stored = 0;

      result = gfnt_read_u8(&encoding, &stored);
      if (result != GFNT_OK) {
        return result;
      }
      if (stored == code) {
        *out_glyph = (uint32_t)index + 1;
        return GFNT_OK;
      }
    }
  }
  else if ((format & 0x7F) == 1) {
    uint8_t ranges = 0;
    uint8_t index;

    result = gfnt_read_u8(&encoding, &ranges);
    if (result != GFNT_OK) {
      return result;
    }
    for (index = 0; index < ranges; index++) {
      uint8_t first = 0;
      uint8_t left = 0;
      uint32_t step;

      result = gfnt_read_u8(&encoding, &first);
      if (result == GFNT_OK) {
        result = gfnt_read_u8(&encoding, &left);
      }
      if (result != GFNT_OK) {
        return result;
      }
      for (step = 0; step <= left; step++, glyph++) {
        if ((uint32_t)first + step == code) {
          *out_glyph = glyph;
          return GFNT_OK;
        }
      }
    }
  }
  else {
    return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_CFF,
        cff->encoding, GFNT_GLYPH_NONE,
        "an encoding format the Compact Font Format does not define");
  }

  // The high bit says a supplement list follows, which maps further codes to
  // glyphs **by name** rather than by position - so it has to be read after the
  // base format's own array has been walked past.
  if ((format & 0x80) != 0) {
    uint8_t supplements = 0;
    uint8_t index;

    result = gfnt_read_u8(&encoding, &supplements);
    if (result != GFNT_OK) {
      return result;
    }
    for (index = 0; index < supplements; index++) {
      uint8_t stored = 0;
      uint16_t sid = 0;

      result = gfnt_read_u8(&encoding, &stored);
      if (result == GFNT_OK) {
        result = gfnt_read_u16(&encoding, &sid);
      }
      if (result != GFNT_OK) {
        return result;
      }
      if (stored == code) {
        return gfnt_cff_glyph_for_sid(face, cff, sid, out_glyph, error);
      }
    }
  }
  return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_CFF, cff->encoding,
      GFNT_GLYPH_NONE, "this font's encoding leaves this code unassigned");
}

/** Which FD a glyph belongs to, per `FDSelect`. */
static GFNT_Result gfnt_cff_fd_for_glyph(const GFNT_Face * face,
    const GFNT_Cff * cff, uint32_t glyph, uint32_t * out_fd,
    GFNT_Error * error) {
  GFNT_Reader table;
  GFNT_Reader select;
  uint8_t format = 0;
  GFNT_Result result;

  if (cff->fdselect == 0) {
    // Legal when there is exactly one Font DICT: with nothing to choose
    // between, the format lets the selector be left out.
    *out_fd = 0;
    return GFNT_OK;
  }
  result = gfnt_face_table_reader(face, GFNT_TAG_CFF, &table, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_reader_sub(&table, cff->fdselect, GFNT_READER_REST, &select);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_read_u8(&select, &format);
  if (result != GFNT_OK) {
    return result;
  }
  if (format == 0) {
    uint8_t fd = 0;

    result = gfnt_reader_u8_at(&select, 1 + glyph, &fd);
    if (result != GFNT_OK) {
      return result;
    }
    *out_fd = fd;
    return GFNT_OK;
  }
  if (format == 3) {
    uint16_t ranges = 0;
    uint16_t index;
    uint16_t first = 0;

    result = gfnt_read_u16(&select, &ranges);
    if (result == GFNT_OK) {
      result = gfnt_read_u16(&select, &first);
    }
    if (result != GFNT_OK) {
      return result;
    }
    for (index = 0; index < ranges; index++) {
      uint8_t fd = 0;
      uint16_t next = 0;

      result = gfnt_read_u8(&select, &fd);
      if (result == GFNT_OK) {
        // Each range gives its own first glyph and the *next* range's first
        // glyph is where it ends; the last one is followed by a sentinel.
        result = gfnt_read_u16(&select, &next);
      }
      if (result != GFNT_OK) {
        return result;
      }
      if (glyph >= first && glyph < next) {
        *out_fd = fd;
        return GFNT_OK;
      }
      first = next;
    }
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF, cff->fdselect,
        glyph, "an FDSelect whose ranges do not cover this glyph");
  }
  return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_CFF,
      cff->fdselect, GFNT_GLYPH_NONE,
      "an FDSelect format the Compact Font Format does not define");
}

/** The Private entry of one Font DICT out of the `FDArray`. */
typedef struct GFNT_CffFdState {
  size_t size;   ///< The Private DICT's length.
  size_t offset; ///< Where it is.
  bool stated;   ///< Whether the Font DICT had one.
  size_t limit;  ///< The table's length.
} GFNT_CffFdState;

static GFNT_Result gfnt_cff_fd_visit(void * user, const GFNT_CffDictOp * entry,
    GFNT_Error * error) {
  GFNT_CffFdState * state = (GFNT_CffFdState *)user;
  GFNT_Result result;

  if (entry->op != GFNT_CFF_OP_PRIVATE) {
    return GFNT_OK;
  }
  if (entry->count < 2) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF, 0,
        GFNT_GLYPH_NONE,
        "a Font DICT whose Private entry lacks its size or its offset");
  }
  result = gfnt_cff_offset_operand(entry, GFNT_TAG_CFF, 0, state->limit, &state->size, error);
  if (result == GFNT_OK) {
    result = gfnt_cff_offset_operand(entry, GFNT_TAG_CFF, 1, state->limit, &state->offset,
        error);
  }
  state->stated = result == GFNT_OK;
  return result;
}

GFNT_Result gfnt_cff_private_for_glyph(const GFNT_Face * face,
    const GFNT_Cff * cff, uint32_t glyph, GFNT_CffPrivate * out_private,
    GFNT_Error * error) {
  GFNT_Reader table;
  GFNT_Reader font_dict;
  GFNT_CffFdState state;
  uint32_t fd = 0;
  GFNT_Result result;

  if (!face || !cff || !out_private) {
    return GFNT_ERR_INVALID;
  }
  if (!cff->is_cid || cff->fdarray.count == 0) {
    // The ordinary case: one Private DICT for the whole font, already parsed. FDArray and
    // FDSelect are the specification's CIDFont operators, so without ROS they say nothing.
    *out_private = cff->priv;
    return GFNT_OK;
  }
  result = gfnt_cff_fd_for_glyph(face, cff, glyph, &fd, error);
  if (result != GFNT_OK) {
    return result;
  }
  if (fd >= cff->fdarray.count) {
    return gfnt_error_set(error, GFNT_ERR_CORRUPT, GFNT_TAG_CFF, cff->fdselect,
        glyph, "an FDSelect naming a Font DICT the FDArray does not have");
  }
  result = gfnt_face_table_reader(face, GFNT_TAG_CFF, &table, error);
  if (result != GFNT_OK) {
    return result;
  }
  result = gfnt_cff_index_at(&table, &cff->fdarray, fd, &font_dict, error);
  if (result != GFNT_OK) {
    return result;
  }
  memset(&state, 0, sizeof state);
  state.limit = table.length;
  result = gfnt_cff_dict_walk_as(&font_dict, GFNT_TAG_CFF,
      GFNT_CFF_DICT_MAX_OPERANDS, gfnt_cff_fd_visit, &state, NULL,
      face->damaged, error);
  if (result != GFNT_OK) {
    return result;
  }
  if (!state.stated) {
    // A Font DICT with no Private DICT: no local subroutines and no width
    // defaults, which is a font that draws but states nothing.
    gfnt_cff_private_defaults(out_private);
    return GFNT_OK;
  }
  return gfnt_cff_private_parse(&table, state.offset, state.size, out_private,
      face->damaged, error);
}

GFNT_Result gfnt_cff_name_at(const GFNT_Face * face, uint32_t glyph,
    char * out, size_t capacity, size_t * out_length, GFNT_Error * error) {
  const GFNT_Cff * cff = NULL;
  char buffer[GFNT_GLYPH_NAME_MAX + 1u];
  uint32_t sid = 0;
  size_t length = 0;
  GFNT_Result result;

  if (!face || !out_length) {
    return GFNT_ERR_INVALID;
  }
  if (!gfnt_sfnt_find(face, GFNT_TAG_CFF)) {
    return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, 0, 0, glyph,
        "this face has no CFF, so it has no charset to name glyphs by");
  }
  result = gfnt_face_cff(face, &cff, error);
  if (result != GFNT_OK) {
    return result;
  }
  // Glyph 0 is the exception, and not by convention: the format says glyph 0 is
  // `.notdef` in every CFF, so that name is a fact about the format rather than
  // a string this font's charset supplied, and every reference agrees about it.
  if (cff->is_cid && glyph != 0) {
    // A CID-keyed font's charset holds **CIDs**, not SIDs. They index nothing:
    // a CID is a number in a character collection the `ROS` names, and reading
    // one as a SID prints whichever standard string happens to sit at that
    // number - CID 11 came out as `asterisk`. fontTools invents `cid00011` for
    // such a glyph, which is a name for a thing that has none; this library says
    // it has none.
    return gfnt_error_set(error, GFNT_ERR_UNSUPPORTED, GFNT_TAG_CFF, 0, glyph,
        "a CID-keyed font names its glyphs by CID rather than by string, so "
        "this glyph has no name to read");
  }
  result = gfnt_cff_glyph_sid(face, cff, glyph, &sid, error);
  if (result != GFNT_OK) {
    return result;
  }
  // Read into a local buffer even for the counting pass, so that the two passes
  // cannot walk different predicates - the failure `post`'s two passes were
  // written as one function to avoid.
  result = gfnt_cff_string(face, cff, sid, buffer, sizeof buffer, &length,
      error);
  if (result != GFNT_OK) {
    return result;
  }
  if (out) {
    if (length + 1 > capacity) {
      return gfnt_error_set(error, GFNT_ERR_INVALID, GFNT_TAG_CFF, 0, glyph,
          "the buffer is too small for this glyph's name");
    }
    memcpy(out, buffer, length + 1);
  }
  *out_length = length;
  return GFNT_OK;
}
