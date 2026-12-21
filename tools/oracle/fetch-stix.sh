#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Font.
#
# Fetch STIX Two Math at a pinned commit and check it against a pinned hash.
#
#     tools/oracle/fetch-stix.sh
#
# check-oracle-math reads it beside the reference image's math fonts: a CFF math font
# by another maker, version 2.13b171, with kerning at the corners of its glyphs. The
# STIX Fonts Project publishes it at https://github.com/stipub/stixfonts under the SIL
# Open Font License 1.1, whose text is fetched and checked with it. Neither is tracked:
# both land under build/oracle/stix, and a file already there is only checked.
set -eu
COMMIT=744a22a4dd626cd14d75728aef34fc8ad7c85db0
BASE=https://raw.githubusercontent.com/stipub/stixfonts/$COMMIT
SHA_FONT=3a5f3f26f40d5698b3c62dd085d48d6663696a3f80825aab8b553d5097518e8c
SHA_LICENSE=0c8825913b60d858aacdb33c4ca6660a7d64b0d6464702efbb19313f5765861a
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$ROOT/build/oracle/stix
mkdir -p "$OUT"
# Under a name of its own until it is known to be the pinned file.
fetch() {
  if [ ! -f "$OUT/$1" ]; then
    curl -sfL -o "$OUT/$1.part" "$BASE/$2"
    mv "$OUT/$1.part" "$OUT/$1"
  fi
  echo "$3  $OUT/$1" | sha256sum -c - >/dev/null || {
    echo "$OUT/$1 is not the pinned file; remove it and fetch again" >&2
    exit 1
  }
}
fetch OFL.txt OFL.txt "$SHA_LICENSE"
fetch STIXTwoMath-Regular.otf fonts/static_otf/STIXTwoMath-Regular.otf "$SHA_FONT"
