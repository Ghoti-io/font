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
 * The chain of glyphs a composite walk currently has open, in one place because
 * two tables nest glyphs inside glyphs.
 *
 * `glyf` composes outlines and `EBDT` composes pixels, over different graphs,
 * but the rule about a cycle is one rule: **a glyph that reaches itself is
 * ::GFNT_ERR_CORRUPT named as a cycle, and what `max_composite_depth` is left to
 * refuse is an acyclic chain nested deeper than the caller allowed**
 * (::GFNT_ERR_LIMIT, which a caller can act on by raising the budget).
 * design.md section 7.5 says the two readers should agree about that; two copies
 * of the walk is how they come not to, and for a while they did not - `glyf`
 * named only the direct cycle and left `A -> B -> A` to the depth cap, reporting
 * a limit for a font that is not deep but circular.
 *
 * A linked list of stack frames rather than an array, because the depth a caller
 * allows is ::GFNT_Limits::max_composite_depth and a fixed array would either
 * cap that a second time or need allocating. Each level's node lives in its own
 * frame, so the walk costs nothing and there is nothing to free. `static inline`
 * rather than exported: this is a small struct and a loop, not API.
 */

#ifndef GHOTI_IO_GFNT_CHAIN_H
#define GHOTI_IO_GFNT_CHAIN_H

#include <ghoti.io/font/macros.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** One level of a composite walk: the glyph being assembled, and its parent. */
typedef struct GFNT_GlyphChain {
  const struct GFNT_GlyphChain * parent;
  uint32_t glyph;
  size_t * placed; ///< Components placed so far in the whole walk; see gfnt_glyph_chain_open().
} GFNT_GlyphChain;

/**
 * Open @p glyph as the level under @p parent.
 *
 * Depth does not bound the work: ten components at each of ten levels are ten
 * thousand million, in a font of a few hundred bytes, and where they end in empty
 * glyphs no point is ever added for `max_outline_points` to count. So the walk
 * counts what it places, in one counter every level shares.
 *
 * @param here The level's own frame.
 * @param parent The level above, or NULL at the top of a walk.
 * @param glyph The composite being assembled.
 * @param counter The top level's counter, zeroed; other levels take their parent's.
 */
static inline void gfnt_glyph_chain_open(GFNT_GlyphChain * here,
    const GFNT_GlyphChain * parent, uint32_t glyph, size_t * counter) {
  here->parent = parent;
  here->glyph = glyph;
  here->placed = parent ? parent->placed : counter;
}

/**
 * Count one component, and whether the walk may place it.
 *
 * A component that draws has a contour, so a glyph within `max_contours` has no
 * more of those than that; four times it leaves room for the composites between.
 */
static inline bool gfnt_glyph_chain_place(const GFNT_GlyphChain * here,
    size_t max_contours) {
  return (*here->placed)++ / 4u < max_contours;
}

/**
 * Whether @p glyph is already open at any level of @p chain.
 *
 * Checked against the whole chain and not against its innermost frame, which is
 * the distinction the indirect cycle turns on: comparing a component only with
 * the composite it sits in catches `A -> A`, and walks `A -> B -> A` to the cap.
 *
 * @param chain The innermost frame, or NULL at the top of a walk.
 * @param glyph The glyph index a component names.
 * @return Whether some frame already holds it.
 */
static inline bool gfnt_glyph_chain_has(const GFNT_GlyphChain * chain,
    uint32_t glyph) {
  for (; chain; chain = chain->parent) {
    if (chain->glyph == glyph) {
      return true;
    }
  }
  return false;
}

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GFNT_CHAIN_H
