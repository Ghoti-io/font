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
 * PostScript's `ISOLatin1Encoding`, the second encoding a Type 1 font may name
 * rather than write out (PostScript Language Reference Manual, appendix E).
 *
 * It is not ISO 8859-1 by another name: 0x27 is `quoteright`, 0x2D is `minus`,
 * 0x60 is `quoteleft`, and 0x90 to 0x9F are accents.
 */

#ifndef GHOTI_IO_GFNT_LATIN1_ENCODING_H
#define GHOTI_IO_GFNT_LATIN1_ENCODING_H

#include <ghoti.io/font/macros.h>
#include <stddef.h>

/** The glyph name of each code, NULL for one that is `.notdef`. */
static const char * const gfnt_type1_latin1_encoding[256] = {
  NULL, NULL, NULL, NULL, // 0x00
  NULL, NULL, NULL, NULL, // 0x04
  NULL, NULL, NULL, NULL, // 0x08
  NULL, NULL, NULL, NULL, // 0x0C
  NULL, NULL, NULL, NULL, // 0x10
  NULL, NULL, NULL, NULL, // 0x14
  NULL, NULL, NULL, NULL, // 0x18
  NULL, NULL, NULL, NULL, // 0x1C
  "space", "exclam", "quotedbl", "numbersign", // 0x20
  "dollar", "percent", "ampersand", "quoteright", // 0x24
  "parenleft", "parenright", "asterisk", "plus", // 0x28
  "comma", "minus", "period", "slash", // 0x2C
  "zero", "one", "two", "three", // 0x30
  "four", "five", "six", "seven", // 0x34
  "eight", "nine", "colon", "semicolon", // 0x38
  "less", "equal", "greater", "question", // 0x3C
  "at", "A", "B", "C", // 0x40
  "D", "E", "F", "G", // 0x44
  "H", "I", "J", "K", // 0x48
  "L", "M", "N", "O", // 0x4C
  "P", "Q", "R", "S", // 0x50
  "T", "U", "V", "W", // 0x54
  "X", "Y", "Z", "bracketleft", // 0x58
  "backslash", "bracketright", "asciicircum", "underscore", // 0x5C
  "quoteleft", "a", "b", "c", // 0x60
  "d", "e", "f", "g", // 0x64
  "h", "i", "j", "k", // 0x68
  "l", "m", "n", "o", // 0x6C
  "p", "q", "r", "s", // 0x70
  "t", "u", "v", "w", // 0x74
  "x", "y", "z", "braceleft", // 0x78
  "bar", "braceright", "asciitilde", NULL, // 0x7C
  NULL, NULL, NULL, NULL, // 0x80
  NULL, NULL, NULL, NULL, // 0x84
  NULL, NULL, NULL, NULL, // 0x88
  NULL, NULL, NULL, NULL, // 0x8C
  "dotlessi", "grave", "acute", "circumflex", // 0x90
  "tilde", "macron", "breve", "dotaccent", // 0x94
  "dieresis", NULL, "ring", "cedilla", // 0x98
  NULL, "hungarumlaut", "ogonek", "caron", // 0x9C
  "space", "exclamdown", "cent", "sterling", // 0xA0
  "currency", "yen", "brokenbar", "section", // 0xA4
  "dieresis", "copyright", "ordfeminine", "guillemotleft", // 0xA8
  "logicalnot", "hyphen", "registered", "macron", // 0xAC
  "degree", "plusminus", "twosuperior", "threesuperior", // 0xB0
  "acute", "mu", "paragraph", "periodcentered", // 0xB4
  "cedilla", "onesuperior", "ordmasculine", "guillemotright", // 0xB8
  "onequarter", "onehalf", "threequarters", "questiondown", // 0xBC
  "Agrave", "Aacute", "Acircumflex", "Atilde", // 0xC0
  "Adieresis", "Aring", "AE", "Ccedilla", // 0xC4
  "Egrave", "Eacute", "Ecircumflex", "Edieresis", // 0xC8
  "Igrave", "Iacute", "Icircumflex", "Idieresis", // 0xCC
  "Eth", "Ntilde", "Ograve", "Oacute", // 0xD0
  "Ocircumflex", "Otilde", "Odieresis", "multiply", // 0xD4
  "Oslash", "Ugrave", "Uacute", "Ucircumflex", // 0xD8
  "Udieresis", "Yacute", "Thorn", "germandbls", // 0xDC
  "agrave", "aacute", "acircumflex", "atilde", // 0xE0
  "adieresis", "aring", "ae", "ccedilla", // 0xE4
  "egrave", "eacute", "ecircumflex", "edieresis", // 0xE8
  "igrave", "iacute", "icircumflex", "idieresis", // 0xEC
  "eth", "ntilde", "ograve", "oacute", // 0xF0
  "ocircumflex", "otilde", "odieresis", "divide", // 0xF4
  "oslash", "ugrave", "uacute", "ucircumflex", // 0xF8
  "udieresis", "yacute", "thorn", "ydieresis", // 0xFC
};

#endif
