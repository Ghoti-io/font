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
 * The match shaping makes against `FeatureVariations`.
 */

#ifndef GHOTI_IO_GFNT_FEATUREVAR_MATCH_H
#define GHOTI_IO_GFNT_FEATUREVAR_MATCH_H

#include <ghoti.io/font/macros.h>
#include <ghoti.io/font/featurevar.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * ::gfnt_face_feature_variations_match(), choosing what a condition of a format
 * this library does not evaluate means.
 *
 * @param skip_unknown Whether a record with such a condition does not match, so
 *   that the next is asked, which is what the specification has a shaper do.
 *   Otherwise it is ::GFNT_ERR_UNSUPPORTED, as the public call documents.
 */
GFNT_Result gfnt_featurevar_match(const GFNT_Face * face, GFNT_Tag table,
    const GFNT_F2Dot14 * coordinates, size_t coordinate_count, bool skip_unknown,
    size_t * out_record, GFNT_Error * error);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GFNT_FEATUREVAR_MATCH_H
