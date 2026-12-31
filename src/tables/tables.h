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
 * How a table gets parsed exactly once: the memo, the lock, and the one cast
 * that writes through a `const GFNT_Face *`.
 *
 * documentation/design.md sections 5.3, 7.8 and 15.3. Validation is lazy and
 * memoised per table, so a face load costs the directory and a caller that
 * never asks for `OS/2` never pays for it.
 */

#ifndef GHOTI_IO_GFNT_TABLES_H
#define GHOTI_IO_GFNT_TABLES_H

#include <ghoti.io/font/macros.h>
#include "../sfnt/sfnt.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Parse one table into caller-supplied storage.
 *
 * @param face The face, whose limits and blob the parser reads.
 * @param out Where the parsed table goes; each parser knows its own type.
 * @param context Whatever the caller passed, or NULL. One table per face needs
 *   nothing here and every parser but one ignores it; an `EBLC` strike's glyphs
 *   are **one memo per strike**, and the parser has to be told which. Passing it
 *   through is what keeps that from being a second copy of the lock dance below,
 *   or a value smuggled in through @p out that the memo contract does not
 *   describe.
 * @param error Receives a diagnostic on failure, or NULL.
 */
typedef GFNT_Result (*GFNT_TableParse)(const GFNT_Face * face, void * out,
    void * context, GFNT_Error * error);

/**
 * Release what a parse allocated into @p table.
 *
 * Required of any memo whose type owns memory, and NULL for the ones that are
 * plain data. ::gfnt_table_cached() calls it on the **losing** scratch of a race:
 * two threads may parse one table at once, and the one that does not publish has
 * to free what it built or the allocation is lost for the life of the face.
 */
typedef void (*GFNT_TableRelease)(const GFNT_Allocator * allocator,
    void * table);

/*
 * A parser must leave @p out in a state the face can destroy **on every path**,
 * failures included, and the cheap way to guarantee that is to zero it before
 * anything can return.
 *
 * ::gfnt_table_cached() copies its scratch into the memo whatever the result was,
 * and the memo is then what ::gfnt_face_free() releases. So a parser that returns
 * a refusal without writing publishes whatever was on the stack - which for a
 * memo holding allocated arrays is a free() of a wild address, found exactly that
 * way by the first test to ask an outline face for a bitmap.
 */

/**
 * Parse a table once and answer from the memo thereafter.
 *
 * **The parse runs with no lock held**, into @p scratch, and only the
 * publication into @p storage takes the face's lock. That is not an
 * optimisation: one table's parse legitimately needs another's - the numGlyphs
 * minimum (M12) has to read `hhea` and `hmtx` to know what they imply - and a
 * parser that called back into this function while it held a non-recursive
 * mutex would deadlock against itself on the first font that had both tables.
 *
 * The cost is that two threads asking for the same table at the same moment
 * may both parse it. They parse the same immutable bytes with the same code
 * and reach the same answer, the first to finish publishes, and the second
 * takes the published memo - so the duplicate work is invisible and there is
 * no second write to @p storage to race with the first.
 *
 * @param face The face.
 * @param state The memo for this table, a field of @p face.
 * @param storage Where the parsed table lives, a field of @p face.
 * @param scratch Caller-owned storage of the same type, for the parse itself;
 *   the caller declares it locally, which is what keeps this function free of
 *   any knowledge of the types it copies.
 * @param size `sizeof` that type.
 * @param parse The parser to run on the first call.
 * @param context Handed to @p parse unchanged; NULL for a table there is one of.
 * @param release How to free what a parse allocated, or NULL for a memo that
 *   owns nothing. **Not optional for a memo that does**: see
 *   ::GFNT_TableRelease. The duplicate parse two threads can perform is
 *   invisible for plain data and is a leak without this.
 * @param error Receives the diagnostic - the first attempt's, replayed - when
 *   the result is a failure. May be NULL.
 * @return whatever the parse returned, the first time and every time after -
 *   except ::GFNT_ERR_OOM, which is returned and not remembered.
 */
GFNT_Result gfnt_table_cached(const GFNT_Face * face, GFNT_Cached * state,
    void * storage, void * scratch, size_t size, GFNT_TableParse parse,
    void * context, GFNT_TableRelease release, GFNT_Error * error);

/** The Macintosh Roman byte of a character; false when that encoding has none. */
bool gfnt_name_mac_roman_byte(uint32_t codepoint, uint8_t * out_byte);

/** The character of a byte of a single-byte Macintosh name, or 0 for an encoding with no table here. */
uint32_t gfnt_name_mac_char(uint16_t encoding, uint16_t language, uint8_t byte);

/** Release a ::GFNT_PostNames. */
void gfnt_post_names_release(const GFNT_Allocator * allocator, void * table);

/** The `head` parser, for ::gfnt_table_cached(). */
GFNT_Result gfnt_head_parse(const GFNT_Face * face, void * out,
    void * context,
    GFNT_Error * error);
/** The `hhea` parser, for ::gfnt_table_cached(). */
GFNT_Result gfnt_hhea_parse(const GFNT_Face * face, void * out,
    void * context,
    GFNT_Error * error);
/** The `OS/2` parser, for ::gfnt_table_cached(). */
GFNT_Result gfnt_os2_parse(const GFNT_Face * face, void * out,
    void * context,
    GFNT_Error * error);
/** The `post` parser, for ::gfnt_table_cached(). */
GFNT_Result gfnt_post_parse(const GFNT_Face * face, void * out,
    void * context,
    GFNT_Error * error);

/**
 * The longest name any of these formats stores.
 *
 * `post`'s Pascal strings cannot exceed 255 bytes, and a CFF `String` INDEX
 * element can be longer - so this is the buffer a scan uses and the length at
 * which a name is refused rather than truncated. A truncated name is a name,
 * and a lookup would find the wrong glyph by it.
 */
#define GFNT_GLYPH_NAME_MAX 511u

/**
 * One glyph's name from `post`, counted when @p out is NULL and written
 * otherwise.
 *
 * Shared with `glyph/names.c`, which decides whether `post` or a CFF charset
 * answers for a given face.
 *
 * @param face The face.
 * @param glyph The glyph index.
 * @param out Where the NUL-terminated name goes, or NULL to only count.
 * @param capacity How big @p out is; ignored when it is NULL.
 * @param out_length Receives the length, excluding the NUL.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GFNT_OK; ::GFNT_ERR_UNSUPPORTED when the font states it has no
 *   names or uses a `post` version this library does not read;
 *   ::GFNT_ERR_INVALID; or ::GFNT_ERR_CORRUPT.
 */
GFNT_Result gfnt_post_name_at(const GFNT_Face * face, uint32_t glyph,
    char * out, size_t capacity, size_t * out_length, GFNT_Error * error);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GFNT_TABLES_H
