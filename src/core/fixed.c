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
 * Fixed-point arithmetic: 26.6, 16.16 and 2.14, with a stated rounding rule
 * and no floating point anywhere.
 *
 * documentation/design.md section 5.2. Every product is formed in `int64_t`
 * and rounded half away from zero, which is FreeType's `FT_MulFix` rule;
 * every result that will not fit an `int32_t` saturates rather than wrapping,
 * because the inputs come from a font file and signed overflow is undefined
 * behaviour.
 *
 * The rounding helpers themselves are in `fixed.h`, because the outline
 * transform and the rasteriser round too and one rule written twice is a rule
 * that drifts.
 */

#include <ghoti.io/font/macros.h>
#include <ghoti.io/font/core.h>
#include <stdbool.h>
#include "fixed.h"

GFNT_F16Dot16 gfnt_f16dot16_mul(GFNT_F16Dot16 a, GFNT_F16Dot16 b) {
  return gfnt_saturate32(gfnt_round_shift((int64_t)a * (int64_t)b, 16));
}

GFNT_F16Dot16 gfnt_f16dot16_div(GFNT_F16Dot16 a, GFNT_F16Dot16 b) {
  if (b == 0) {
    // A font whose metrics divide by zero gets a bounded number, not a trap.
    if (a > 0) {
      return INT32_MAX;
    }
    return a < 0 ? INT32_MIN : 0;
  }
  return gfnt_saturate32(gfnt_round_div((int64_t)a * GFNT_F16DOT16_ONE, b));
}

GFNT_F16Dot16 gfnt_f2dot14_to_f16dot16(GFNT_F2Dot14 value) {
  // 1/16384 to 1/65536 is exactly four times as many units; no rounding.
  return (GFNT_F16Dot16)((int32_t)value * 4);
}

GFNT_F16Dot16 gfnt_scale_for_ppem(uint16_t units_per_em, uint32_t ppem) {
  if (units_per_em == 0) {
    return 0;
  }
  return gfnt_saturate32(gfnt_round_div(
      (int64_t)ppem * GFNT_F16DOT16_ONE, (int64_t)units_per_em));
}

GFNT_F26Dot6 gfnt_units_to_pixels(int32_t units, GFNT_F16Dot16 scale) {
  // units * scale is pixels in 16.16; 26.6 pixels is that divided by 1024.
  return gfnt_saturate32(
      gfnt_round_shift((int64_t)units * (int64_t)scale, 10));
}

int32_t gfnt_f26dot6_round(GFNT_F26Dot6 value) {
  return (int32_t)gfnt_round_div((int64_t)value, GFNT_F26DOT6_ONE);
}

int32_t gfnt_f26dot6_floor(GFNT_F26Dot6 value) {
  int64_t quotient = (int64_t)value / GFNT_F26DOT6_ONE;

  if (value % GFNT_F26DOT6_ONE != 0 && value < 0) {
    quotient -= 1;
  }
  return (int32_t)quotient;
}

int32_t gfnt_f26dot6_ceil(GFNT_F26Dot6 value) {
  int64_t quotient = (int64_t)value / GFNT_F26DOT6_ONE;

  if (value % GFNT_F26DOT6_ONE != 0 && value > 0) {
    quotient += 1;
  }
  return (int32_t)quotient;
}

int64_t gfnt_decimal_fixed(int64_t mantissa, int scale) {
  int64_t divisor = 1;
  int64_t whole;
  int64_t rest;
  int64_t fraction = 0;

  for (; scale > 0 && mantissa != 0 && mantissa <= INT32_MAX; --scale) {
    mantissa *= 10;
  }
  if (scale >= 0) {
    return (int64_t)gfnt_saturate32(mantissa) * GFNT_F16DOT16_ONE;
  }
  // Ten to the eighteenth is the largest power an int64 can double, and a digit
  // below it is too small to be seen in the result.
  for (; scale < -18 && mantissa != 0; ++scale) {
    mantissa /= 10;
  }
  if (mantissa == 0) {
    return 0;
  }
  for (; scale < 0; ++scale) {
    divisor *= 10;
  }
  // The whole part is saturated and the digits are not: a number with more
  // digits than an int32 holds is still a small one when most follow the point.
  whole = gfnt_saturate32(mantissa / divisor);
  rest = mantissa % divisor;
  // Sixteen steps of long division, each of which fits where `rest * 65536`
  // does not.
  for (int bit = 0; bit < 16; ++bit) {
    rest *= 2;
    fraction *= 2;
    if (rest >= divisor) {
      rest -= divisor;
      fraction += 1;
    }
  }
  if (rest * 2 >= divisor) {
    fraction += 1;
  }
  return whole * GFNT_F16DOT16_ONE + fraction;
}
