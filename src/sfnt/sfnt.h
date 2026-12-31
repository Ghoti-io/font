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
 * Internal shape of a face: the directory it parsed, and how the rest of the
 * library gets a reader over one of its tables.
 *
 * documentation/design.md sections 5.3, 7.1 and 7.8. Internal because the
 * struct is this library's to change; a consumer reads a face through
 * face.h's accessors.
 *
 * Reference: OpenType Specification 1.9, "Organization of an OpenType Font"
 * (the offset table, the table directory, and TTC headers); the Apple
 * TrueType Reference Manual, "The Font File".
 */

#ifndef GHOTI_IO_GFNT_SFNT_H
#define GHOTI_IO_GFNT_SFNT_H

#include <ghoti.io/cutil/mutex.h>
#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/macros.h>
#include <ghoti.io/font/metrics.h>
#include "../bitmap/bitmap.h"
#include "../bitmap/eblc.h"
#include "../bitmap/ebsc.h"
#include "../cff/cff.h"
#include "../cff/cff2.h"
#include "../cmap/namecmap.h"
#include "../type1/type1.h"
#include "../reader/reader.h"
#include "../var/gvar.h"
#include "../var/var.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * One entry of the table directory, as the file gives it.
 *
 * The offset and length are from the start of the **blob**, validated against
 * it at load; a reader derived from them therefore spans exactly this table.
 */
typedef struct GFNT_SfntTable {
  GFNT_Tag tag;     ///< Four characters, in file order.
  uint32_t checksum; ///< What the directory claims. Never enforced.
  size_t offset;    ///< From the start of the blob.
  size_t length;    ///< As the directory gives it.
} GFNT_SfntTable;

/**
 * One table's memoised parse: whether it has been attempted, what came of it,
 * and the diagnostic if that was a failure.
 *
 * A failure is memoised as firmly as a success - a corrupt table is corrupt
 * every time it is asked for, and reparsing it to rediscover that is work a
 * hostile font would be delighted to charge for. The diagnostic is kept so
 * that the second caller gets the same explanation as the first.
 */
typedef struct GFNT_Cached {
  bool done;          ///< Whether the parse has been attempted.
  GFNT_Result result; ///< What it returned.
  GFNT_Error error;   ///< The diagnostic, when it failed.
} GFNT_Cached;

/**
 * How many glyphs a face has, and whether its tables agreed about it.
 *
 * M12: `maxp` says one number and `hmtx`, `loca` and CFF's `CharStrings` each
 * imply another. The minimum governs, and the disagreement is kept so that a
 * caller can report it.
 */
typedef struct GFNT_GlyphCount {
  size_t count;      ///< The minimum across every table that indexes glyphs.
  size_t maxp;       ///< What `maxp` claimed on its own.
  bool disagreement; ///< Whether some table implied fewer than `maxp`.
} GFNT_GlyphCount;

/** Where each of `post` 2.0's own names begins, memoised in the face. */
typedef struct GFNT_PostNames {
  uint32_t * offsets; ///< Of each Pascal string's length byte, in the table.
  size_t count;       ///< How many begin inside it.
} GFNT_PostNames;

/**
 * One font from a blob.
 *
 * `blob` is borrowed - the caller keeps it alive, and every face of a
 * collection shares one. `limits` is a copy, so that a caller cannot change
 * the caps a face was loaded under by mutating the struct it passed.
 */
struct GFNT_Face {
  bool unordered_loca; ///< gfnt_face_read_unordered_loca() was asked for.
  bool damaged;        ///< Loaded by gfnt_face_load_damaged().
  const GFNT_Blob * blob;           ///< Borrowed; must outlive the face.
  /**
   * The blob the directory's offsets are in, which is usually `blob` itself.
   *
   * A container whose font program has to be *derived* before it can be read -
   * Type 1, whose private portion is `eexec`-encrypted, and a WOFF, whose sfnt
   * has to be put back together - builds those bytes into a blob of its own, and then the directory
   * describes that one. Every parser reads through here, so nothing above this
   * struct has to know which kind of face it has.
   */
  const GFNT_Blob * bytes;
  /**
   * The derived blob, when this face made one, for freeing. NULL otherwise.
   *
   * Separate from `bytes` because `bytes` answers "where do I read" and this
   * answers "what do I own", and conflating them is how a borrowed blob gets
   * freed.
   */
  GFNT_Blob * owned;
  const GFNT_Allocator * allocator; ///< Where this face came from.
  GFNT_Limits limits;               ///< A copy of the caller's caps.
  size_t index;                     ///< Which face of the collection.
  GFNT_FaceDescriptors described;   ///< What the loader's caller said of it; its ranges are the face's own.
  GFNT_Tag flavour;                 ///< The sfnt version.
  size_t directory_offset;          ///< Where this face's offset table is.
  GFNT_SfntTable * tables;          ///< Directory entries, in file order.
  size_t table_count;               ///< How many.
  /**
   * Type 1 only: where the private portion's plaintext begins in the derived
   * program. Before it is the cleartext, and for a PFB the ASCII trailer that the
   * container keeps after the binary segment, joined on in file order; a writer
   * that re-wraps the program needs the boundary and cannot find it by looking.
   */
  size_t type1_private;

  /**
   * Guards every cache below, and nothing else.
   *
   * A face is immutable after load except for these memos, so one face can be
   * shared read-only across threads (design.md section 15.3). The memos are
   * written through a const GFNT_Face * - the cast is in gfnt_table_cached()
   * and is the only one in the library.
   */
  GCU_MUTEX_T lock;
  bool lock_ready;                  ///< Whether `lock` was created.

  GFNT_Cached head_state;           ///< `head`, parsed on first use.
  GFNT_Head head;
  GFNT_Cached hhea_state;           ///< `hhea`, parsed on first use.
  GFNT_Hhea hhea;
  GFNT_Cached os2_state;            ///< `OS/2`, parsed on first use.
  GFNT_Os2 os2;
  GFNT_Cached post_state;           ///< `post`, parsed on first use.
  GFNT_Post post;
  GFNT_Cached glyph_count_state;    ///< The numGlyphs minimum (M12).
  GFNT_GlyphCount glyph_count;
  GFNT_Cached cmap_best_state;      ///< Which `cmap` subtable answers lookups.
  GFNT_CmapSubtable cmap_best;
  GFNT_Cached cff_state;            ///< The `CFF ` container, parsed on first use.
  GFNT_Cff cff;
  GFNT_Cached cid_map_state;        ///< CID to glyph, built on first use.
  GFNT_CffCidMap cid_map;
  GFNT_Cached cff2_state;           ///< The `CFF2` container, parsed on first use.
  GFNT_Cff2 cff2;
  GFNT_Cached type1_state;          ///< The Type 1 program, parsed on first use.
  GFNT_Type1 type1;
  GFNT_Cached bitmap_state;         ///< The strike of a standalone bitmap font.
  GFNT_BitmapFont bitmap;
  GFNT_Cached eblc_state;           ///< `EBLC`'s strike list, parsed on first use.
  GFNT_Eblc eblc;
  GFNT_Cached cblc_state;           ///< `CBLC`'s strike list, parsed on first use.
  GFNT_Eblc cblc;                   ///< The same layout as `eblc`, for color strikes.
  GFNT_Cached ebsc_state;           ///< `EBSC`'s scale records, likewise.
  GFNT_Ebsc ebsc;
  GFNT_Cached fvar_state;           ///< `fvar`'s axes and named instances.
  GFNT_Fvar fvar;
  GFNT_Cached avar_state;           ///< `avar`'s segment maps.
  GFNT_Avar avar;
  GFNT_Cached gvar_state;           ///< `gvar`'s header; glyph data is read in place.
  GFNT_Gvar gvar;
  GFNT_Cached name_cmap_state;      ///< The characters the glyph names give, built on first use.
  GFNT_NameCmap name_cmap;
  GFNT_Cached post_names_state;     ///< Where `post` 2.0's names are, on first use.
  GFNT_PostNames post_names;
  GFNT_Cached cff_charset_state;    ///< `CFF `'s own charset, walked on first use.
  GFNT_CffCharset cff_charset;
};

/** Whether the face's `unicode-range` (GFNT_FaceDescriptors::ranges) has @p codepoint. */
bool gfnt_face_is_for(const GFNT_Face * face, uint32_t codepoint);

/**
 * ::gfnt_face_glyph_for_codepoint() whatever characters the face is described to be for: for what is measured on the font's own
 * letters.
 */
GFNT_Result gfnt_face_glyph_in_file(const GFNT_Face * face, uint32_t codepoint, uint32_t * out_glyph, GFNT_Error * error);

/**
 * Which outline format a face carries, if either.
 *
 * A fact about the table directory rather than about outlines, which is why it
 * lives here: `glyph.h`'s ::gfnt_face_has_outlines() is tier 0 and must not
 * include `outline.h` to answer it, and `outline/producer.c` must not answer it
 * a second way.
 */
typedef enum {
  GFNT_PRODUCER_NONE = 0, ///< Neither, or a format this library cannot read.
  GFNT_PRODUCER_GLYF,     ///< `glyf` with `loca`.
  GFNT_PRODUCER_CFF,      ///< `CFF ` charstrings.
  GFNT_PRODUCER_CFF2,     ///< `CFF2` charstrings, which blend through a variation store.
  GFNT_PRODUCER_TYPE1     ///< A Type 1 font program's charstrings.
} GFNT_Producer;

/**
 * Which producer this face's outlines come from.
 *
 * `glyf` without `loca` - or `loca` without `glyf` - is neither, because neither
 * table indexes a glyph without the other. **A `loca` of fewer than four bytes is
 * neither too**: one glyph needs a start and an end, so such a table names no
 * glyph in either format and is the same situation as one that is absent. That is
 * the bitmap-only `.otb` FontForge writes - `glyf` zero bytes, `loca` two - and
 * FreeType reports those faces as not scalable. `CFF2` is its own producer: a
 * different format in a different table, whose charstrings state no width and
 * move through a variation store (design.md section 7.7).
 * A face carrying both `glyf`/`loca` and `CFF ` is malformed and is read as
 * TrueType, which is what every shipping implementation does; `CFF ` outranks
 * `CFF2`, which is what FreeType's driver order does too.
 *
 * @param face The face, or NULL.
 * @return Which one, or ::GFNT_PRODUCER_NONE.
 */
GFNT_Producer gfnt_sfnt_producer(const GFNT_Face * face);

/**
 * Install bytes this face derived, and free the layer they were derived from.
 *
 * Two derivations can stack: a `.pfb.gz` is inflated by `blob/gzip.c` and then
 * deciphered by `type1.c`, and each layer has to free the one it consumed *after*
 * reading it. A parser that assigned `owned` directly - which the Type 1 path did,
 * because it was the only derivation there was - leaks the layer beneath it the
 * first time there are two.
 *
 * @param face The face. Its `bytes` becomes @p derived.
 * @param derived The new bytes, which the face now owns. Must have been built
 *   from `face->bytes` and not point into it.
 */
void gfnt_face_adopt_bytes(GFNT_Face * face, GFNT_Blob * derived);

/**
 * Give a face a synthetic directory: one table, spanning the whole blob.
 *
 * How a container with no table directory becomes a face. Every parser in the
 * library reaches bytes through ::gfnt_face_table_reader(), which reads a
 * directory entry - so a container whose font program *is* the file needs one
 * entry describing it, and then every table parse, memo, limit and producer
 * dispatch above it works unchanged and unaware.
 *
 * The tag is the real tag of the format the bytes are in, not an invented one:
 * a bare CFF's entry is `CFF `, so ::gfnt_face_has_table() answers truthfully
 * and ::gfnt_sfnt_producer() needs no special case. A container with several
 * regions (Type 1's cleartext and eexec portions, PCF's typed table of
 * contents) wants several entries and a variant of this.
 *
 * @param face The face to fill in. Its blob and allocator must already be set.
 * @param flavour What ::gfnt_face_flavour() should report.
 * @param tag The tag for the one entry.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GFNT_OK, ::GFNT_ERR_INVALID or ::GFNT_ERR_OOM.
 */
GFNT_Result gfnt_sfnt_single_table_directory(GFNT_Face * face,
    GFNT_Tag flavour, GFNT_Tag tag, GFNT_Error * error);

/**
 * Give a face a synthetic directory of several entries.
 *
 * What ::gfnt_sfnt_single_table_directory() is one case of, and what a container
 * whose file is a list of typed extents wants: PCF's table of contents is exactly
 * that, so each of its tables becomes an entry and therefore gets a reader
 * bounded by itself rather than by the file.
 *
 * Each entry's extent is validated against the blob here. The tags are the
 * container's business - PCF's types are integers and its tags are this library's
 * invention, which `src/bitmap/bitmap.h` says out loud.
 *
 * @param face The face. Its `bytes` and allocator must already be set.
 * @param flavour What ::gfnt_face_flavour() should report.
 * @param entries The entries, copied.
 * @param count How many; at least one, and at most
 *   ::GFNT_Limits::max_tables.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GFNT_OK, ::GFNT_ERR_INVALID, ::GFNT_ERR_LIMIT, ::GFNT_ERR_CORRUPT
 *   or ::GFNT_ERR_OOM.
 */
GFNT_Result gfnt_sfnt_table_directory(GFNT_Face * face, GFNT_Tag flavour,
    const GFNT_SfntTable * entries, size_t count, GFNT_Error * error);

/**
 * Read the offset table and directory of the face at @p directory_offset.
 *
 * Fills in `flavour`, `tables` and `table_count`; allocates the table array
 * with the face's allocator.
 *
 * @param face The face to fill in. Its blob, allocator, limits and
 *   directory_offset must already be set.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GFNT_OK, ::GFNT_ERR_FORMAT, ::GFNT_ERR_CORRUPT, ::GFNT_ERR_LIMIT
 *   or ::GFNT_ERR_OOM.
 */
GFNT_Result gfnt_sfnt_parse_directory(GFNT_Face * face, GFNT_Error * error);

/**
 * Find a directory entry by tag.
 *
 * @param face The face.
 * @param tag The tag.
 * @return The entry, or NULL if the face has no such table.
 */
const GFNT_SfntTable * gfnt_sfnt_find(const GFNT_Face * face, GFNT_Tag tag);

/**
 * Set up a reader over one of the face's tables.
 *
 * The only way the parsers reach a table's bytes, so that every table read is
 * bounded by that table's own extent.
 *
 * @param face The face.
 * @param tag The table.
 * @param out_reader Receives the reader. Written only on success.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GFNT_OK, ::GFNT_ERR_INVALID, or ::GFNT_ERR_UNSUPPORTED if the
 *   face has no such table - which is not a corrupt font, because required
 *   tables are per operation (design.md section 7.8).
 */
GFNT_Result gfnt_face_table_reader(const GFNT_Face * face, GFNT_Tag tag,
    GFNT_Reader * out_reader, GFNT_Error * error);

/**
 * The checksum of a table's bytes, as the specification computes one.
 *
 * @param face The face.
 * @param entry The directory entry.
 * @param out_checksum Receives the checksum.
 * @return ::GFNT_OK, or ::GFNT_ERR_CORRUPT if the bytes are not there.
 */
GFNT_Result gfnt_sfnt_checksum(const GFNT_Face * face,
    const GFNT_SfntTable * entry, uint32_t * out_checksum);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GFNT_SFNT_H
