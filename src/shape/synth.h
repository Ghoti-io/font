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
 * Capitals and positions (CSS Fonts 4, 6.4 and 6.5): the features a run's
 * ::GFNT_ShapeCaps and ::GFNT_ShapePosition ask for, and the synthetic forms
 * that stand in for them where the face has none.
 */

#ifndef GHOTI_IO_GFNT_SHAPE_SYNTH_H
#define GHOTI_IO_GFNT_SHAPE_SYNTH_H

#include <ghoti.io/font/macros.h>
#include <ghoti.io/font/shape.h>

/** The shaper itself, with no capitals or positions worked out: what ::gfnt_face_shape() was before them. */
GFNT_Result gfnt_face_shape_core(const GFNT_Face * face,
    const uint32_t * codepoints, size_t count,
    const GFNT_ShapeOptions * options, const GFNT_Allocator * allocator,
    GFNT_ShapedRun * out_run, GFNT_Error * error);

/** ::gfnt_face_shape() for a run whose options ask for capitals or a position. */
GFNT_Result gfnt_shape_synthesize(const GFNT_Face * face,
    const uint32_t * codepoints, size_t count,
    const GFNT_ShapeOptions * options, const GFNT_Allocator * allocator,
    GFNT_ShapedRun * out_run, GFNT_Error * error);

/** ::gfnt_face_shape() for a run whose options ask for a horizontal composition in one em. */
GFNT_Result gfnt_shape_combine(const GFNT_Face * face,
    const uint32_t * codepoints, size_t count,
    const GFNT_ShapeOptions * options, const GFNT_Allocator * allocator,
    GFNT_ShapedRun * out_run, GFNT_Error * error);

/** The scale of a synthetic small capital in @p face: its x-height over its cap height, or 0.7 when its `OS/2` gives neither. */
GFNT_F2Dot14 gfnt_synthetic_small_caps_scale(const GFNT_Face * face);

/** The scale of a synthetic sub- or superscript at @p px CSS pixels in 26.6 (0 for unknown). */
GFNT_F2Dot14 gfnt_synthetic_position_scale(GFNT_F26Dot6 px);

#endif // GHOTI_IO_GFNT_SHAPE_SYNTH_H
