# Design

The library reads supported font containers and tables, produces outlines and
coverage, shapes text, lays out paragraphs, discovers and matches fonts, and
writes and subsets fonts. The current inventory and remaining gaps are
summarized in §18; the phase-by-phase notes below record how the implementation
developed. Layout and script shaping use the `unicode` library. Reading a file,
drawing an outline and applying a font's lookups do not.

`font` is the suite's font library: font files in - every family of them, not
one - and positioned glyphs, coverage bitmaps and laid-out paragraphs out, with
the mapping from characters to glyphs surviving the trip. It reads and writes.
It exists because `cjelly` has to draw text and has written down that it
intends to own its text stack (`libs/cjelly/docs/Overview.md` §8: *"we will
build our own text shaper and font manager over time"*); because `image` has
no way to put text into a raster; and because a PDF library, should one come,
needs to read four font formats and write two of them.

The prefix is `GFNT_` / `gfnt_`. The package is `ghoti.io-font-0`, the include
path `<ghoti.io/font/...>`.

---

## 1. What the library is for

The brief is a correct, cross-platform, dependency-light C library for fonts
and text layout that an enterprise can build on, that produces the same pixels
on every machine, and that can be handed a hostile file without consequence.
Each word is a mechanism:

| Property | Mechanism |
| --- | --- |
| **Correct** | Every format is parsed byte by byte from its specification with explicit shifts, and every parse is checked against an outside reader - fontTools, FreeType, HarfBuzz - never against this library's own opinion (§14). Every quantity that is a policy (which ascent, which strike, which line-break strictness) is a named enum with a documented default (§2 M4, M9). Measurement and painting are one code path (§10.2). |
| **Secure** | The file is the attacker (§1.2). Every read of file data passes through one bounds-checked reader (§6); every recursion has a limit the Standard sets and the library enforces regardless of what the file claims; every unbounded quantity is capped by `GFNT_Limits`; and there is no bytecode interpreter (§2 M3). Fuzzers cover each format that is implemented, because the reads are offset arithmetic over hostile input. |
| **Deterministic** | Outlines, shaping and rasterisation are integer arithmetic in fixed point (§5.2, §8). The same font, size and text produce **byte-identical coverage on every platform and architecture**, and a golden-bitmap gate proves it on x86-64 and on the big-endian 32-bit cross container (§14.4). No platform rasteriser, no platform shaper, no `float` in a core type. |
| **Cross-platform** | Reading, outlines, shaping and layout touch no operating-system API and behave identically everywhere by construction. Font discovery is the only code that does, one file per platform, with the Windows and macOS branches marked `TODO(windows)` and `TODO(macos)` until they are run there. |
| **Dependency-light** | `cutil`, `unicode`, and `compress` (gzip for `.pcf.gz`/`.psf.gz`, zlib for WOFF 1). `image` is optional, for PNG-bearing colour strikes and as a raster surface. `shape-geometry` and `shape-cpu` are the family's path type and scan converter, the one place a front end calls a sink (AD-1). Nothing else: not FreeType, not HarfBuzz, not fontconfig, not ICU. Each is an oracle in the tests and none is linked (§14). |
| **Enterprise-ready** | No global state: no process-wide font cache, no default face, no environment read outside font discovery (§15.3). A face is immutable after load and shareable across threads; caches are objects the caller owns. Embedding permissions are reported and never enforced (§17.9). "Which face answered this glyph" and "which strike answered this size" are queryable, because fallback that cannot be audited is a bug report waiting to happen (§2 M8). |
| **Useful** | Three consumers are enumerated in §13 with their exact needs, and the library is designed against all three, not the first one. It draws *something* for any glyph it cannot find - glyph 0 is synthesised (§5.4) - and bundles no font of its own (§14.6): the application's fonts and the system's, once discovery exists, are the only fonts there are. |

### 1.1 The shape is borrowed, deliberately

FreeType's face/glyph/outline model, HarfBuzz's buffer-and-cluster model, and
fontTools' table-object model are the references for what a font library
exposes, and each has decades of consumers. Where this library departs, §2
names the reason; where it does not, the reader can assume the reference's
semantics and conformance behaviour are the target. Layout borrows
its vocabulary - min-content, max-content, line-break strictness, the
typographic and ink boxes - from CSS Text and CSS Inline Layout, because those
are the specifications a GUI toolkit's authors already know.

### 1.2 The threat model

A font file is an attacker-controlled program of offsets. Every table is a
directory of pointers into itself and into other tables, every count is a
loop bound, every glyph can reference another glyph, every charstring can call
a subroutine, and every one of those values arrives from the file. The
historical record is unambiguous: font parsers were, for two decades, the most
productive memory-safety bug class in every operating system, to the point
that Windows moved its parser out of the kernel into a sandboxed process.

Therefore: no struct overlays, no host-endian reads, no pointer arithmetic on
file data outside the reader (§6). Every offset is validated against the
*table's* length, not the file's, so a table cannot reach into its neighbour.
Every recursion - composite glyphs, charstring subroutines, extension lookups,
`COLR` v1 paint graphs - carries a depth counter with a limit that does not
come from the file. Every count is capped by `GFNT_Limits`. And the one
component that is a bytecode interpreter over file-supplied programs - the
TrueType hinting VM (§8.5) - runs under a step budget, a bounded stack and zones, and fails closed. A malformed font
produces a named result and a diagnostic naming the table and offset (§5.6);
it never produces a crash, a hang, or a read past a buffer, and the fuzzers
exist to keep that true.

---

## 2. Mistakes this library exists not to repeat

The first four are this suite's own lessons applied here; the rest are the
field's, and font engineering has a long list.

| # | The mistake | Where it happened | What `font` does instead |
| --- | --- | --- | --- |
| M1 | Reading file data through a struct cast, or trusting an offset because the table directory said so | The font-parser CVE class, every major parser, for two decades | One bounds-checked reader (§6); offsets validated against the table's own extent |
| M2 | Unbounded recursion through file-supplied references | Composite glyphs referencing themselves; charstring subroutines; nested lookups | A depth limit on every recursion, set by the Standard or by `GFNT_Limits`, never by the file (§6.2) |
| M3 | A bytecode interpreter over programs the file supplies, run in a trusted context | TrueType instructions; Type 1 `OtherSubrs`; the kernel-mode parsers that led to Windows' `fontdrvhost` sandbox | The TrueType interpreter (§8.5) honors those rules; `CFF` and Type 1 are hinted from their declared stems and run no program |
| M4 | Line height from whichever metrics table the first platform used | Windows using `usWinAscent`/`usWinDescent`, macOS `hhea`, browsers a compromise; the same font a different height on each | `GFNT_LineMetrics` policy (§10.3), with the documented default following `OS/2` `fsSelection` bit 7 (`USE_TYPO_METRICS`) as the font's own request |
| M5 | Measuring with fractional advances and painting with rounded ones | Every text box whose last glyph is clipped | Measure and paint are one code path in 26.6 fixed point (§10.2). Rounding, if any, is a named policy applied in both |
| M6 | Shaping output that discards which characters made which glyphs | Every renderer that could draw text but not select it; `cjelly`'s `semantics.md` names this as the rewrite to avoid | The cluster map is a field of `GFNT_ShapedRun`, not an option (§9.3) |
| M7 | A process-wide font cache and a default face | fontconfig's `FcConfig` global; every toolkit with a singleton font manager | No globals (§15.3). Caches are objects; discovery returns a set the caller owns |
| M8 | Silent substitution: a glyph drawn from a font the caller did not name, with no way to find out | Every fallback chain that "just works" until the wrong glyph ships | Fallback is a provider the caller supplies, and every glyph in a shaped run records the face that answered it (§10.5) |
| M9 | A bitmap strike scaled as though it were an outline, or an outline ignored because a strike existed | Blurry 13px text; crisp 12px next to smeared 14px | Strikes are a first-class list; "which strike answers this size" is `GFNT_StrikePolicy` (§5.3) |
| M10 | `cmap` format 4 `idRangeOffset` arithmetic done in 16 bits, or relative to the wrong base | The single most-implemented and most-misimplemented subtable | Checked arithmetic through `safemath`; the subtable validated against fontTools over every codepoint (§14) |
| M11 | Refusing a whole face because one glyph is corrupt, or accepting the whole face and crashing on that glyph | Fonts in the wild routinely have one bad `loca` entry | Face load validates only what indexing needs; each glyph fails on its own with `ERR_CORRUPT` and renders as `.notdef` under a named policy (§7.8) |
| M12 | `numGlyphs` taken from `maxp` and trusted against `loca`, `hmtx`, `post` and `CFF` | Fonts where the tables disagree, and the parser that read past the shorter one | The minimum governs; the disagreement is a diagnostic (§7.2) |
| M13 | Assuming every font has a `cmap`, a `name`, an `OS/2` | Fonts embedded in PDFs are subsets with none of them | Required tables are per *operation*, not per file (§7.8). Glyph-id access is first-class; `cmap` is optional |
| M14 | `.notdef` treated as an error | Callers that crash on glyph 0 | Glyph 0 always exists; the library synthesises a box if the font has none (§5.4) |
| M15 | `name` records decoded without regard to platform and encoding IDs | Family names in Mac Roman read as Latin-1; UTF-16BE read as bytes | Decoded by `(platform, encoding, language)` to UTF-8 with a documented preference order (§7.2) |
| M16 | Kerning applied twice - from `kern` and from GPOS | Fonts carrying both for compatibility | GPOS `kern` disables the `kern` table, as HarfBuzz does (§9.4) |
| M17 | Advance widths from `hmtx` on a variable font at a non-default instance | Text that reflows when the weight changes | Every metric accessor takes a `GFNT_Variation *`; `HVAR`/`MVAR` are consulted, and the phantom points `gvar` carries when a font has no `HVAR` (§7.7); there is no `VVAR` because no vertical metric is read |
| M18 | Sign conventions mixed between tables | `hhea` descender negative, `usWinDescent` positive, CFF `FontBBox` y-up | One convention in the API: y-up, ascent positive, descent negative, in every function (§5.5) |
| M19 | The same Han codepoint rendered with the wrong regional form | `locl` ignored; no language tag | Shaping takes a language; the OpenType language-system registry is vendored (§9.5) |
| M20 | A writer whose checksums, padding or table order are wrong | Passes every reader that ignores them (most) and fails the ones that do not, which is how it ships | Every written font is read back by this library and by fontTools and FreeType before the writer is trusted (§12.5) |
| M21 | Subsetting that drops glyphs only reachable through `GSUB` | Ligatures missing from PDFs for a decade | Glyph closure walks composites and, by option, the layout tables (§12.3) |
| M22 | Rasterising at a size the caller passed straight from untrusted input | A 65,535-ppem glyph is a gigabyte | `GFNT_Limits::max_ppem` and `max_raster_bytes` (§15.2) |
| M23 | Memory-mapping a font file that is then truncated | `SIGBUS` on the next read; no C-level recovery | `GFNT_Blob` copies by default; mapping is an explicit choice with the hazard in its documentation (§5.1) |
| M24 | A font library that bundles a font, so every consumer ships a third-party licence obligation it never chose | Toolkits that embed a fallback face; its notice then travels with every binary every downstream distributor produces | No font is bundled (§14.6). Glyph 0 is synthesised in code, so a face with no usable glyphs still draws boxes; an application ships its own fallback as its own asset, or finds the system's through font discovery |

---

## 3. The format universe

"Font" is four unrelated families that share a purpose. What follows is
which of them this library takes, and which of those it reads today.

| Family | Formats | Verdict |
| --- | --- | --- |
| **sfnt-wrapped** | `.ttf`, `.otf`, `.ttc`/`.otc` | **required.** The container, the metric tables, `cmap`, `name`, `glyf` and `CFF ` are implemented |
| | WOFF 1 | **implemented** (§7.1): the tables are inflated and the sfnt put back before the directory is read; the metadata and private blocks are not read |
| | `EBDT`/`EBLC`/`EBSC` strikes | **implemented** (grey depths are listed and their data declined) |
| | `COLR` v0 + `CPAL` | **implemented** (§7.6): palettes, usability flags and labels, and the layer list of a base glyph; returned as a description, never composited |
| | `COLR` v1 | **implemented** (§7.6) as a paint graph read in place and walked, with the variable forms and the clip list |
| | `CBDT`/`CBLC` | **implemented** (§7.5): the strike list, a glyph's PNG or BGRA bytes and metrics, and a decode to RGBA (8 or 16 bits) by `image`; shaped extents as HarfBuzz measures them |
| | `sbix` | **implemented** (§7.5): PNG, JPEG and TIFF pictures, `dupe` followed; shaped extents as HarfBuzz measures them (PNG only) |
| | variations: `fvar`/`avar` (versions 1 and 2)/`gvar`, `HVAR`/`MVAR`, `cvar`, `STAT`, `FeatureVariations` | **implemented** for `glyf` outlines, for advances, side bearings and line metrics, for control values, for axis value names and for which layout-feature substitution applies at a location (§7.7). `VVAR` is not (no vertical metrics are read): a metric the font does not say how to vary is refused, not guessed |
| | OpenType layout: `GDEF`/`GSUB`/`GPOS` | **required**, implemented: every lookup type, `FeatureVariations`, variation-indexed device tables. `BASE` is read for baseline alignment; `JSTF` is parsed for the justifier (§10.6) |
| | WOFF 2 | **implemented** (§7.1): one Brotli stream through `compress`, `glyf`/`loca` and `hmtx` transforms undone, collections rebuilt as `ttcf`; the metadata and private blocks are range-checked and not read. **Written** too (§12.4), one font at a time |
| | `CFF2` outlines, including their variation (`blend`, `vsindex`) | **implemented** (§7.7) |
| | AAT: `morx`/`mort`, `kerx` (formats 0, 1, 2, 4, 6), `trak` | **implemented** in shaping (§9.6); `feat` (the feature and setting names) is read by `feat.h`; the rest of AAT is not read |
| | `.dfont`, `.eot` | absent, §16 |
| | TrueType hinting | **implemented** (§8.5): the bytecode interpreter in versions 35 and 40, composites and hinted advances, variable faces; on by default. The automatic hinter is built for the light target and, as a first stage, for both axes (§8.5.2); it is a mode the caller asks for |
| | `CFF`, `CFF2` and Type 1 hinting | **implemented** (§8.5.1): the stems and blue zones the font declares, fitted in y, by rules recovered from FreeType's answers; on by default |
| **standalone bitmap** | PCF, BDF, PSF 1/2 | **implemented**, including the `.gz` they usually arrive in. 1,885 of them on a stock Linux box |
| | GNU Unifont `.hex` | implemented |
| | Windows FNT/FON, raw ROM fonts | absent |
| **standalone outline** | Type 1 (`.pfb`/`.pfa`), bare `CFF` | **implemented**; `.afm` files are read as standalone metrics objects (`afm.h`, §7.1); `.pfm` is not |
| | Type 3, Type 42, Multiple Master, standalone SVG fonts, Metafont | absent; Type 3 is a PDF library's (§13.3) |
| | Hershey strokes | optional; needs no rasteriser |
| **sidecars** | AFM/PFM, `fonts.dir`/`fonts.alias`, the AGL, the OpenType language registry | with the formats that need them |

---

## 4. Modules

The library implements reading, outlines and rasterisation, shaping, paragraph
layout, discovery and matching, and writing/subsetting. The table below gives
the current module boundaries; detailed coverage and explicit gaps follow in
their respective sections. A header does not include one it does not need, and
`make check-layering` enforces that, as `chron` does.

| What | Holds | Needs | Who uses it | Implemented |
| --- | --- | --- | --- | --- |
| Reading | blob, checked readers, supported table parsers, metrics, `cmap`, strikes, glyph access | `cutil`, `compress` | everyone | sfnt and supported standalone containers; unsupported formats/tables are named |
| Outlines and raster | outlines as paths; rasterisation to coverage | the reader | `image`, `cjelly`, PDF | `glyf`, CFF/CFF2 charstrings and scan conversion |
| Shaping | `GDEF`/`GSUB`/`GPOS`, script shapers, cluster map | the reader, `unicode` | `cjelly`, PDF (for text extraction) | implemented, with documented AAT/JSTF and differential gaps (§9) |
| Layout | itemisation, bidi, breaking, paragraphs, boxes, hit testing | shaping, `unicode` | `cjelly`, `image` | paragraph layout implemented; inline objects/flow and ruby remain out (§10) |
| Discovery | directories, matching, platform APIs | the reader, the OS | `cjelly` | scanning, matching and fallback provider; native Windows/macOS enumeration remains TODO (§11) |
| Writing | writing and subsetting | the reader | PDF, tools | implemented; PDF-specific helpers are not (§12–13) |

`image` wants the reader, rasterisation and layout ("draw this wrapped
label") and never pays for discovery; a PDF reader wants the reader, shaping
and writing; `cjelly` wants all of it. Keeping layout in its own headers
leaves "should layout be its own library" an open option that costs nothing
to keep open.

### 4.1 The modules

| Header | Holds |
| --- | --- |
| `core.h` | `GFNT_Result`, `GFNT_Limits`, `GFNT_Error`, the fixed-point types, version |
| `blob.h` | `GFNT_Blob`: bytes with ownership and length; file, memory, mmap |
| `face.h` | `GFNT_Face`: one font from a blob; the table directory; `numGlyphs`; the strike list; `GFNT_Variation` |
| `metrics.h` | `head`, `hhea`/`hmtx`, `vhea`/`vmtx`, `OS/2`, `post`, `maxp`; ascent/descent policies; per-glyph advances and bounds |
| `cmap.h` | codepoint → glyph, all subtable formats; variation selectors; reverse lookup |
| `name.h` | `name` records decoded to UTF-8 |
| `glyph.h` | `GFNT_Glyph`, the tagged union; the strike-selection policy |
| `bitmap.h` | `EBDT`/`EBLC`, PCF, BDF, PSF, `.hex` strikes, and the color strikes' pictures (`gfnt_face_glyph_image()` for the font's bytes, `gfnt_face_glyph_color_bitmap()` for RGBA pixels). All implemented |
| `color.h` | `CPAL`, `COLR` v0 and v1 implemented (v1 as a graph, not composited) |
| `outline.h` | `GFNT_Outline`: the path; `glyf` and charstring producers; transforms; bounds. Both producers are implemented |
| `raster.h` | the scan converter; `GFNT_Coverage`; the `GIMG_Raster` bridge. The scan converter and `GFNT_Coverage` are implemented; the bridge waits on `image` |
| `charstring.h` | the Type 1 and Type 2 interpreters, container-independent (§7.4). Implemented; of the four containers that feed them, `CFF ` inside an sfnt is read |
| `shape.h` | `GFNT_ShapedRun`, features, `gfnt_face_shape()` and script shapers; see §9 for unsupported tables and known differential gaps |
| `layout.h` | `GFNT_Paragraph`, `GFNT_Line`, boxes, hit testing, fallback providers; paragraph layout with inline objects, per-line flow constraints, columns, ruby and emphasis annotation tracks and decoration geometry (§10); list markers, the box model and painting are the caller's |
| `discover.h` | `GFNT_FontSet`, directory scanning, serialization, matching and fallback; native Windows/macOS enumeration remains TODO (§11) |
| `write.h` | sfnt/WOFF/bitmap/standalone writers and subsetting; PDF-specific helpers are not implemented (§12–13) |
| `font.h` | umbrella for what is implemented |

---

## 5. The object model

### 5.1 `GFNT_Blob`

Bytes plus length plus ownership. Created from a memory buffer (borrowed or
copied), from a file read whole through `cutil`'s file module, or - as an
explicit, separately named call - from an `mmap`. **The default for a file is
to read it**: a mapped file that is truncated after mapping raises `SIGBUS` on
the next access and C has no way to recover (M23). `gfnt_blob_create_mmap()`
exists for trusted, large fonts (a 30 MB CJK collection) and its documentation
says the word `SIGBUS`.

There is no `GFNT_Stream`. The suite's convention is that a library that reads
input reads it through its own stream, and `regex` records the departure for a
related reason; here the reason is that a font is random-access by
construction - the table directory is a list of offsets - so a sequential
stream would be seeked past immediately. The blob and the reader (§6) are the
stream's replacement, and the departure is recorded in §13 of the conventions.
The two line-oriented text formats, BDF and `.hex`, read through a line reader
with `max_line_length`.

### 5.2 Fixed point, and no `float` in a core type

Three fixed-point types, named for their layout as the OpenType specification
names its own:

| Type | Layout | Used for |
| --- | --- | --- |
| `GFNT_F26Dot6` | `int32_t`, 1/64 | pixel-space coordinates and advances; font-unit outlines scaled by 64 so CFF and variation fractions survive |
| `GFNT_F16Dot16` | `int32_t`, 1/65536 | scale factors, transforms |
| `GFNT_F2Dot14` | `int16_t`, 1/16384 | variation coordinates and composite transforms, the format's own |

Every geometric quantity is one of these, every multiplication goes through
a 64-bit intermediate, and every one is checked by `cutil`'s `safemath` or a
signed helper beside it. This is what makes §1's determinism claim true rather
than aspirational: there is no `float` whose rounding differs between an x87
build and an SSE one, and no fused-multiply-add the compiler may or may not
contract. FreeType made the same choice for the same reason.

### 5.3 `GFNT_Face`, strikes and `GFNT_Variation`

A face is one font: a blob plus an index into a collection. Loading a face
parses the table directory and **nothing else** (§7.8); each table is parsed
and validated on first use and the result memoised, so that opening a 30 MB
collection to ask for one glyph costs one glyph.

A face exposes its **strike list**: the pixel sizes at which it carries
bitmaps, from `EBLC`/`CBLC`/`sbix`, or the single strike of a PCF/BDF/PSF
font, or none for a pure outline font. Every size-dependent call returns which
strike answered, or that the answer was scaled from outlines, and takes a
`GFNT_StrikePolicy`:

```c
typedef enum {
  GFNT_STRIKE_OUTLINES_ONLY = 0, /* ignore strikes; ERR_UNSUPPORTED if no outlines */
  GFNT_STRIKE_EXACT,             /* a strike at exactly this ppem, else outlines */
  GFNT_STRIKE_NEAREST,           /* the nearest strike, unscaled, else outlines */
  GFNT_STRIKE_PREFER_STRIKE      /* nearest strike, scaled if needed; last resort */
} GFNT_StrikePolicy;
```

Zero is the policy that cannot surprise a caller who never heard of strikes.

`GFNT_Variation` is a caller-owned array of normalised axis coordinates
(`F2Dot14`, `-1..1` after `avar`). **Every accessor that a variation can
change takes a `const GFNT_Variation *`**, `NULL` meaning the default instance -
before any variation table is parsed - because adding the
parameter later is a break across the whole API and adding it now is an
unused argument (§7.7).

### 5.4 `GFNT_Glyph` is a tagged union

Five different things can come back for one glyph id, and a caller that cannot
ask which cannot composite it:

```c
typedef enum {
  GFNT_GLYPH_OUTLINE,      /* a GFNT_Outline, quadratic or cubic          */
  GFNT_GLYPH_BITMAP_MONO,  /* 1-bit strike, with its own metrics          */
  GFNT_GLYPH_BITMAP_GRAY,  /* 2/4/8-bit strike                            */
  GFNT_GLYPH_BITMAP_PNG,   /* CBDT / sbix: bytes needing a decoder        */
  GFNT_GLYPH_COLR_LAYERS,  /* a COLR v0 layer list or a v1 paint graph    */
  GFNT_GLYPH_SVG           /* absent (§16); the arm exists so the enum is complete */
} GFNT_GlyphKind;
```

Each arm carries the strike that answered and the metrics *for that arm* - a
bitmap's advance is its own, not `hmtx`'s. **Glyph 0 always exists**: if the
font's `.notdef` is empty or missing, the library synthesises a hollow box in
the face's em (M14), and says so in the glyph's source field.

### 5.5 Units and conventions

Font units are the face's `unitsPerEm`, y-up, origin at the baseline and the
left side bearing origin, as every format's specification has them. Pixel
space is y-up too, in 26.6, with the caller applying whatever flip their
raster wants - `GFNT_Coverage` reports its origin and the raster bridge does
the flip. Ascent is positive, descent is **negative**, line gap is positive, in
every function and from every table, converted from each table's own
convention on the way out (M18).

### 5.6 Results and diagnostics

`GFNT_Result` is the suite's fixed result vocabulary, unchanged:

| Result | Here means |
| --- | --- |
| `ERR_FORMAT` | not a font this library recognises: no sfnt magic, no PCF magic, no `%!PS-AdobeFont` |
| `ERR_UNSUPPORTED` | a font, with a feature outside §16's line: a `morx` table, a hinting-only request |
| `ERR_CORRUPT` | a font, with bytes that violate its own specification: an offset past its table, a `loca` running backwards |
| `ERR_LIMIT` | a `GFNT_Limits` field exceeded, never by silently truncating |
| `ERR_INVALID` | a caller error: `NULL`, a glyph id past `numGlyphs`, a ppem of zero |

The distinctions must survive per table, or "this font is broken" and "we do
not do `morx`" become one answer. A missing *optional* table is not an error at
all. A `GFNT_Error` carries the table tag, the byte offset within it, the
glyph id if one was involved, and a static message, as `chron`'s `GCHRON_Error`
carries a position - because "corrupt" is not a diagnostic.

---

## 6. The checked reader

`GFNT_Reader` is a `(const uint8_t * base, size_t length, size_t cursor)`
over one table's extent, and **every read of file data in the library goes
through it**. It offers `u8`, `u16`, `u32`, `s16`, `s32`, `F2Dot14`,
`Fixed`, `LONGDATETIME`, `Tag`, `Offset16`, `Offset32` and `bytes(n)`, each of
which checks that the read fits before performing it and returns
`ERR_CORRUPT` with the offset if it does not. A sub-reader is derived from a
parent by `(offset, length)` and cannot exceed the parent. Table readers are
derived from the directory entry's `(offset, length)` against the blob, so a
table cannot read into its neighbour by construction.

This is not a style choice. It is the mechanism behind §1.2, and it is also
what makes the fuzzers meaningful: with one reader, a fuzzer that finds a
crash has found a defect in the reader or a read that bypassed it, and
`check-reader` - a grep for `base[`, `*(uint16_t *)` and their kin under
`src/` outside `reader.c` - fails the build on the second kind. **Built**, with
two fields beyond the three above: the reader carries the table's tag and the
caller's `GFNT_Error *`, which is what lets a failed read record which table
and which offset at the point of failure rather than at a call site that has
forgotten. `check-reader` also confines `gfnt_blob_data()` to the blob and the
reader, and runs each of its patterns against a planted violation in the same
invocation, so a pattern that has rotted into matching nothing fails the build
instead of reporting a clean tree.

### 6.1 Endianness and alignment

Every multi-byte read assembles bytes with shifts. There is no `ntohs`, no
`memcpy` into a `uint16_t`, no `#ifdef __BIG_ENDIAN__`. The cross container
(big-endian, 32-bit, strict-alignment) runs the full test suite and the
golden-bitmap gate (§14.4), which is how a read that accidentally depended on
the host would be caught.

### 6.2 Recursion budgets

| Recursion | Limit | Source |
| --- | ---: | --- |
| composite glyph nesting | 16 | `GFNT_Limits::max_composite_depth`; `maxp` is not consulted |
| charstring subroutine depth | 10 | Type 2 specification, appendix B; `GFNT_Limits` cannot raise it |
| charstring operand stack | 48 (Type 2), 513 (`CFF2`) | the specifications |
| `GSUB`/`GPOS` nested lookups | 6 | `GFNT_Limits::max_lookup_depth`; matches HarfBuzz |
| substitutions per glyph position | 64 | `GFNT_Limits::max_ops_per_glyph`, the loop guard for a recursive font |
| `COLR` v1 paint graph depth | 64 | `GFNT_Limits::max_paint_depth` |
| `EBDT` composite bitmap components | 16 | as composites |

Every limit is a counter on a stack frame, and exceeding one is `ERR_LIMIT`
for that glyph, not for the face.

---

## 7. Reading

### 7.1 Containers

**sfnt.** The offset table (`0x00010000`, `OTTO`, `true`, `typ1`) and the
table directory. `searchRange`, `entrySelector` and `rangeShift` are derived,
never read. Table offsets and lengths are validated against the blob; overlap
between tables is permitted (fonts in the wild do it) and noted. Checksums are
verified on request and reported, never enforced - a font with a bad checksum
renders in every other implementation and must here.

**Collections.** `ttcf` versions 1.0 and 2.0; faces share a blob and a parsed
directory cache; the `DSIG` in a 2.0 header is skipped. A face is
`(blob, index)`.

**WOFF 1.** The header, the table directory with `compLength`/`origLength`,
per-table zlib inflation through `compress`, into a reconstructed sfnt blob
that the ordinary path then reads. **Implemented** (`src/blob/woff.c`), as a
wrapper undone beside gzip's in `gfnt_face_load()`: the reserved field, the length,
the tag order, every table's extent and each inflated length are checked, the
rebuilt sfnt is held to the file-size limit, and the directory's checksums are
carried over and not enforced. The metadata and private blocks are not read.
**WOFF 2.** The header, the table directory (63 known tags by index, a transform
version in the flags byte, `UIntBase128` lengths), an optional collection
directory, and one Brotli stream holding every table, decompressed through
`compress` under the directory's own total as the ceiling. Three tables are stored
transformed and rebuilt: `glyf` is split into streams (contour counts, point
counts, flags, coordinate *triplets*, composite data, boxes, instructions) that
are put back as ordinary `glyf` entries, padded to four bytes, with the `loca`
rebuilt from their lengths in the stated index format; `hmtx` has its side
bearings dropped when they equal the glyphs' `xMin`, and takes them from the
rebuilt `glyf`. **Implemented** (`src/blob/woff2.c`) as a wrapper undone beside
WOFF 1's in `gfnt_face_load()`. A collection comes out as a `ttcf` with each
shared table stored once, and `gfnt_face_count()` reads its face count from the
directory without decompressing. Every directory and stream rule the specification
makes a decoder reject is rejected (reserved fields, `UIntBase128` forms, the
transform versions, a stream that decompresses to other than the stated total, a
composite without its box, an empty glyph with one, a `loca` that does not fit its
format), and every table checksum and `checkSumAdjustment` is recomputed. Four
departures, each because real files need them: the `loca` is **not** required to
follow `glyf` in the directory (fontTools writes the directory in tag order, which
puts `head` between them, and browsers load those files); `glyf`'s `origLength`
and the header's `totalSfntSize` are reference values and are ignored, as the
specification says; a collection's `checkSumAdjustment` is left as stored (the
specification does not say which of its fonts it sums); and the glyph-table
header's first field, which a later revision may use as a version, is ignored.
fontTools is the only oracle, because no HarfBuzz tool reads WOFF 2:
`make check-oracle-woff2` has fontTools write each corpus font under 2 MB three
ways (default transforms, those plus `hmtx`, none), unwraps each here and
compares tables byte for byte and `glyf` glyph by glyph, against fontTools' own
decode and against the source font. 525 sfnts are in the corpus, 510 fit under
the cap and 1,436 files compare clean; the 15 left out are collections (fontTools
writes none) and fonts over the cap. For thirteen fonts fontTools' decode of a
transformed `hmtx` is shorter than the table it was given, and this library's is
the source's byte for byte; the report says so. `make check-oracle-woff2-real` reads files other encoders
wrote, fetched into the oracle image by pinned hash: the W3C suite's 460 generated
cases (valid and deliberately invalid, plus six round trips that come with their
source sfnt, three of them collections that fontTools cannot read), and 146 web
fonts from IBM Plex (static and variable) and Source Code Pro (TrueType, CFF and
variable). All 146 agree with fontTools, the three collections round-trip to the
suite's sfnt face by face, every file the suite calls valid is read, and the
six invalid files this library refuses but fontTools reads are ones the suite
refuses too; four more are invalid only in a metadata block, which is not read.
`make check-oracle-woff2-write` runs the other direction:
this library writes each of 521 corpus fonts (collections as their first face) with
`font-convert`, and fontTools and this library each read the file back and compare
it with the font, tables byte for byte and `glyf` glyph by glyph; the output is 40%
of the input's size, and the same fifteen fonts show fontTools' own `hmtx` decode
losing entries while this library's matches the source. The fixtures
(`tools/fixtures/woff2_fixtures.py`) cover what fontTools never writes: all 128
triplet classes, every `255UInt16` spelling, explicit boxes, the overlap bitmap, a
composite with instructions, a collection, and a metadata and private block.

**PCF, BDF, PSF, `.hex`** are their own containers and their own glyph sources,
read through the same reader (PCF, PSF) or the line reader (BDF, `.hex`). Each
produces a `GFNT_Face` with one strike and no outlines. PCF's table of contents
becomes a multi-entry synthetic directory, so each of its tables gets a reader
spanning itself; the other three take one entry over the file.

Two things are normalised on the way out and both are in `bitmap.h`'s
documentation, because they are API rather than implementation. **Rows run top to
bottom with bits most-significant-first**, one row starting on a byte: PCF alone
stores bits either way round, in scan units of one, two or four bytes, with rows
padded to one, two, four or eight, and the four choices are independent. And
**every measurement is pixels, with no em**: `gfnt_face_units_per_em()` refuses on
such a face rather than answering 1000, and so do the font-unit metric accessors,
because a strike's advance handed to a caller expecting font units is M9 with no
symptom until the text is the wrong size.

**Where the four formats differ they are made to say so.** BDF states a baseline
and PCF compiles one; PSF is a console cell and `.hex` is sixteen rows, and
neither says where the line is - so those two report the box where it is and a flag
records that this is the format's silence rather than a measurement. A PSF without
its Unicode table states no characters at all, and a codepoint lookup on one is
refused by name rather than pretending a cell index is a character.

**The gzip a PCF usually arrives in is read**, through `compress` (RFC 1952). It
is a **wrapper and not a container**: inflating a `.pcf.gz` produces a PCF, and
the probe that follows does not know the difference. So it happens once, in
`gfnt_face_load()`, before the flavour is looked at, and the inflated bytes are
*derived* in exactly the sense `GFNT_Face::bytes` already meant for a Type 1
program. The two stack - a `.pfb.gz` is inflated and then deciphered - and each
layer frees the one it consumed once it has read it.

The ceiling on the inflated size is `GFNT_Limits::max_blob_bytes`, the same cap
a file read from disk is held to, because what comes out of the inflater *is*
the font file from there on. `compress` checks it before every enlargement, so a
decompression bomb is refused by the documented number rather than by
exhausting memory.

**A PCF's encodings are positions in the font's own charset**, which its XLFD
`CHARSET_REGISTRY` and `CHARSET_ENCODING` properties name. For an `ISO10646-1`
font those are codepoints; for an `ISO8859-5` font they are not, and converting
them needs a charset table this library does not carry.

**Type 1.** PFB segment headers (`0x80 0x01/0x02/0x03`) and PFA cleartext;
`eexec` decryption (`r = 55665`), charstring decryption (`r = 4330`, `lenIV`);
the `/Encoding`, `/Subrs`, `/CharStrings` and `/Private` dictionaries parsed
with a small PostScript-token scanner that understands exactly what a Type 1
font program contains and nothing more - it is not a PostScript interpreter.
Metrics from an `.afm` sidecar when the caller reads one (`afm.h`: a standalone object, because an AFM has names, codes, widths, boxes and kerning pairs and no glyph ids, so it is held beside a face and not merged into one; `.pfm` is not read); without one, from the charstrings' `hsbw`.

### 7.2 Metrics, mapping, names

`head` (`unitsPerEm`, `indexToLocFormat`, the bounding box, `macStyle`),
`hhea`/`hmtx` and `vhea`/`vmtx` (`numberOfHMetrics` short of `numGlyphs` means
the last advance repeats), `maxp`, `OS/2` versions 0-5 (`fsType` reported,
`fsSelection`, the four vertical metrics, `xAvgCharWidth`, `capHeight` and
`xHeight` from version 2, the Unicode and code-page ranges, weight and width
class, PANOSE), `post` (format 2.0 glyph names; 1.0's standard 258; 3.0 none),
`gasp` (advisory), `kern` formats 0 to 3 (§9.4).

**`numGlyphs` is the minimum** across `maxp`, `loca`, `hmtx` and `CFF`'s
`CharStrings`, and a disagreement is a diagnostic on the face (M12).

**`cmap`**: formats 0, 2, 4, 6, 8, 10, 12, 13, 14, with the Unicode subtables
preferred in the order `(3,10)`, `(0,6)`, `(0,4)`, `(3,1)`, `(0,3)`, then the
symbol subtable `(3,0)` with its `0xF0xx` mapping, then Macintosh Roman.
Format 4's `idRangeOffset` is computed in `size_t` from the address of the
`idRangeOffset` entry itself, checked, and the whole subtable is compared with
fontTools over every codepoint (M10). Format 14's default and non-default
variation sequences are exposed as `gfnt_cmap_lookup_variation(face, cp, vs)`.
A reverse map (glyph → first codepoint) is built lazily for `post`-less fonts
and for PDF text extraction.

**Both of §7.2's deferrals are built, as of 2026-09-25.** `post` glyph names
and Macintosh `name` decoding were one deferral wearing two hats: each needed a
vector, and §14's rule is that a vector comes from an oracle and is never
written from memory. `tools/vectors/make_vectors.py` generates both from the
pinned image - the 258-entry standard Macintosh glyph order and the eight
single-byte Macintosh encodings - and three gates cover them
(§14.8). `gfnt_face_glyph_name`, `gfnt_face_glyph_for_name` and
`gfnt_face_glyph_names_dump` read format 1.0 and 2.0; 2.5 and 4.0 are refused by
name rather than guessed. `vhea`/`vmtx`, `gasp` and `kern` are not built.

**`name`**: every record decoded by `(platformID, encodingID, langID)` - Unicode
and Windows UTF-16BE, Windows symbol, and the single-byte Macintosh encodings by
generated table - to UTF-8, with the preference order Windows English, then
Unicode, then Macintosh, then anything, documented and overridable by a language
argument.

**The Macintosh encoding is not chosen by the encoding ID.** `platEncID` 0 is
keyed by `langID`: Mac Roman for most languages, and Icelandic, Turkish,
Croatian, Central European or Romanian for thirteen of them. Reading it as Mac
Roman throughout decodes those records to the wrong letters *without failing*,
which is the worst shape of wrong available here - so the relation is restricted
at both ends and the rule table is generated rather than written. The multi-byte
Macintosh encodings (Japanese, the two Chinese, Korean: platEncID 1, 2, 3 and 25) are decoded by tables of their own,
`src/name/mac_cjk.h`, generated by asking fontTools' codecs every byte and every two-byte sequence (about 36,000
pairs); a sequence the codec does not define, or one that ends inside a character, is `CORRUPT` and never guessed at,
because a byte-per-codepoint reading would produce plausible mojibake, which is worse than an error. Macintosh
encodings with no table (Arabic, Hebrew and the Indic scripts) are still refused.

**Every one of the 557 Macintosh `name` records in the oracle corpus is
`(platEncID 0, langID 0)`** - Mac Roman - so the language-keyed rules and the
seven non-Roman tables have **no coverage from real fonts at all**. Measured
2026-10-01 over all 329 fonts of the corpus, every face of a collection included,
by counting `platformID 1` records with fontTools; this library's own dump counts
530 of them over face 0 of each file, and the two numbers differ by exactly the
collections' further faces. Both are stated because an earlier edition of this
paragraph gave a figure that neither instrument reproduces at any face policy,
and a count whose instrument is not named beside it cannot be checked where it is
read. `name-mac-encodings.ttf`
exists for them, and carries every one of the 128 high bytes in each encoding. Name IDs 0-25 by constant; family, style,
full, PostScript and the typographic and WWS families by function.

### 7.3 `glyf` and `loca`

Simple glyphs: the flag stream with `REPEAT`, `X_SHORT`/`Y_SHORT` and the
same-or-positive bits, implicit on-curve midpoints between consecutive
off-curve points, contours that begin off-curve. Composites: every flag -
`ARGS_ARE_XY_VALUES` and point matching when it is clear, `WE_HAVE_A_SCALE`,
`X_AND_Y_SCALE`, `TWO_BY_TWO`, `SCALED_COMPONENT_OFFSET` versus
`UNSCALED_COMPONENT_OFFSET` (the Apple/Microsoft difference, defaulting to
unscaled), `USE_MY_METRICS`, `ROUND_XY_TO_GRID` (ignored, no hinting) - to the
depth of §6.2. The first phantom point places the glyph (below); the others are numbered for `gvar`'s sake (§7.7).
Instructions are skipped by length. A `loca` entry running backwards or past `glyf` makes
*that glyph* `ERR_CORRUPT` (M11).

**Where a glyph's outline sits.** The points a `glyf` glyph stores are in its own
design coordinates, and the origin of those coordinates is the glyph's first phantom
point, `xMin - lsb` (the header's `xMin`, less the `hmtx` left side bearing). A renderer
draws the glyph at the pen with that point on it, so `gfnt_face_glyph_outline()` returns
the outline moved by `lsb - xMin`: zero in every font whose bearings are its glyphs'
`xMin`, which is every font anyone ships and what `head.flags` bit 1 asks for, and
visible in a font that states a bearing its outline does not have (most of this
repository's synthetic fixtures state zero). The rules:

1. **A simple glyph** is moved by the negative of its first phantom point, `lsb - xMin`.
2. **A composite** is moved by *its own* first phantom point (its header's `xMin` less
   its own `hmtx` bearing), once, after its components are assembled. A component is
   not moved by its own: a component's point matters only for rule 3.
3. **USE_MY_METRICS.** If a component is flagged, the composite takes that component's
   final phantom point in place of its own (the last flagged component, in file order,
   and through nesting: a flagged component that is itself a composite lending its
   metrics lends the point it ended with). A flagged component with no description
   lends a point of `0 - lsb`.
4. **At a location, without an `HVAR`**, `gvar`'s delta to the first phantom point moves
   it, and the outline moves that much further to the left. A composite that lends its
   metrics has no delta of its own to add: the lent point is final.
5. **At a location, with an `HVAR`** (one whose advance mapping answers for the glyph),
   the stored point stands: `gvar`'s delta to the first phantom point is not applied, and
   neither is `HVAR`'s left-bearing mapping. The `HVAR` owns the glyph's horizontal
   metrics.
6. **A charstring outline** (`CFF `, `CFF2`, Type 1) is not moved. Its origin is where
   its charstring draws it, and the bearing in `hmtx` is metadata (`cff.otf` states a
   bearing of zero for glyphs that start at 40, 80 and 60 and every reference draws
   them there).
7. A face with no `hmtx` states no bearing and its outlines are not moved; an `hmtx`
   that is there and cannot be read refuses the glyph, as any damaged table does,
   so that a cut table can only take a glyph away and never hand one back in
   another place. The hinter takes the points unmoved (`gfnt_glyf_load_unplaced()`):
   it places the phantom points itself and moves its hinted outline by its own rounded
   one.

**What the specification says and what it leaves to the renderers.** OpenType defines
the first phantom point (`xMin - lsb`, in the instructing-glyphs text on phantom points,
and as a point `gvar` may move), and says of USE_MY_METRICS that the compound glyph
uses the metrics of the flagged component. Those are rules 1's *point* and 3's *source*.
It does not say that an outline is translated so that the point is at zero, so the
translation (rules 1 and 2), the composite's own translation, the effect of a `gvar`
delta to the point on the drawn outline (4) and the `HVAR` case (5) are the behaviour
of the renderers, and where the renderers differ the specification cannot settle it.
This library follows FreeType, the reference renderer, for all of them. Measured, with
`tests/data/fonts/outline-placement.ttf`, `variable-placement.ttf` (`wght` +1) and
`variable-placement-hvar.ttf` (the same with an `HVAR` carrying an advance and a
left-bearing mapping) - the left edge of each glyph's outline in font units, as
FreeType 2.14.3 (unhinted, one pixel per unit), HarfBuzz 10.2.0 (`hb-view`) and
fontTools 4.66.0 (the glyph set drawn through a decomposing pen) draw it; this library
equals the FreeType column everywhere:

| glyph (header `xMin`, `lsb`) | static: FreeType = HarfBuzz | fontTools | `wght` +1, no `HVAR`: FreeType = HarfBuzz | fontTools | `wght` +1, `HVAR`: FreeType | HarfBuzz | fontTools |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `box` (100, 100): the control | 100 | 100 | 80 | 80 | 100 | 80 | 80 |
| `moved` (100, 160) | 160 | 160 | 140 | 140 | 170 | 140 | 140 |
| `back` (200, 50) | 50 | 50 | 50 | 50 | 50 | 50 | 50 |
| `comp` (150, 20) | 20 | **150** | 35 | **150** | 20 | 35 | **150** |
| `comp-umm` (140, 7): flagged `moved` | 200 | **140** | 185 | **155** | 215 | 185 | **155** |
| `comp-umm-first` (100, 9): flagged, then unflagged | 160 | **100** | 140 | **110** | 170 | 140 | **110** |
| `comp-umm-last` (100, 11): both flagged | 100 | 100 | 90 | **110** | 110 | 90 | **110** |
| `comp-umm-nested` (150, 13) | 210 | **150** | 195 | **165** | 225 | 195 | **165** |
| `comp-eq` (150, 150): the composite control | 150 | 150 | 150 | 150 | 150 | 150 | 150 |
| `comp-umm-empty` (100, 17): flagged, empty | 125 | **100** | 113 | **100** | 125 | 113 | **100** |

Three findings, for a reader who wants to revisit them. **fontTools does not move a
composite at all** (its glyph set passes the offset to `Glyph.draw()`, which for a
composite only adds components, and a component is drawn at depth one, where the offset
is zero), and does not implement USE_MY_METRICS in that path; it is right for simple
glyphs, which is where this library's fontTools comparison holds it, and for composites
the explicit rule (`tools/oracle/fonttools_placement.py`, computed from fontTools' own
tables) stands in for it and FreeType is the witness. **HarfBuzz agrees with FreeType
at the default instance** in every case. **With an `HVAR`, FreeType and
HarfBuzz/fontTools part:** FreeType keeps the stored point (rule 5), HarfBuzz and
fontTools apply `gvar`'s delta to it whatever the `HVAR` says; neither applies `HVAR`'s
bearing mapping to the outline. Rule 5 is FreeType's, chosen as the reference renderer
(and because it is the one that agrees with a font whose `HVAR` is the authority for its
metrics), and is the case to revisit if the others converge. (The hinter's phantom points
apply `HVAR`'s bearing mapping, a branch no gate reaches: the corpus has no `HVAR` with
one, and FreeType's *outline* does not apply it, as the table shows.)

`tools/oracle/glyf_diff.py` and `var_diff.py` hold the library to FreeType's outline
point by point on these fixtures and on the corpus, and to fontTools' with the move
computed explicitly; `tools/placement_mutation_check.py` plants a defect in each part of
the rule above.

**A `loca` too short to name one glyph is a face with no outlines, and not a
face whose every glyph is corrupt.** One glyph needs a start and an end - four
bytes short, eight long - so a `loca` under four bytes names nothing in either
format, which is the same situation as a `loca` that is absent and is therefore a
fact about the *face*. `gfnt_sfnt_producer()` answers `NONE`,
`gfnt_face_has_outlines()` answers false, and asking for a glyph is
`ERR_UNSUPPORTED` with that sentence. FontForge writes exactly this shape for a
bitmap-only `.otb` - `glyf` of zero bytes, `loca` of two - and Debian ships five:
four Terminus faces and Creep2. Read as a producer they answered `ERR_CORRUPT`
for every one of 1,326 glyphs while `has_outlines()` said yes, which is the wrong
answer to the question that predicate documents itself as asking, namely whether
asking for an outline can succeed. FreeType's `FT_IS_SCALABLE` is 0 for exactly
these five of the 530 faces in this library's population.

Two lines were candidates and the other one is wrong. Keying on **`glyf`'s
length** being zero refuses a different real font: a `glyf` of zero bytes under a
*complete* `loca` of zero offsets is a face whose every glyph is empty, and an
empty glyph is an answer (M11's other half). Keying on `loca` covering
**`numGlyphs`** is wrong the other way: a `loca` that names some glyphs and stops
is `ERR_CORRUPT` for the glyph whose entry runs past the table, which is a fact
about that glyph (M11) and loses the glyphs the table does describe. Capacity for
one glyph is the only line that separates all three.

These five fonts were invisible until the sfnt corpus stopped selecting by file
extension (§14.5), which is the whole argument for that change: the defect was
not found by reading this code.

**A composite that reaches itself is named as a cycle, and the depth budget is
what is left.** Directly or through any number of other glyphs, it is
`ERR_CORRUPT` with that sentence, found by walking the chain of glyphs the load
currently has open rather than by recursing until `max_composite_depth` stops it.
What the budget then refuses is an *acyclic* chain nested deeper than the caller
allowed, which is `ERR_LIMIT` and a thing a caller can act on; for a circular
font no budget is ever enough, so reporting one is a true sentence that sends the
caller nowhere. The chain is the glyphs *open*, not the glyphs *drawn*: a
composite that uses one glyph twice - every doubled diacritic - is not a cycle.
This is the rule §7.5 states for `EBDT`, and `src/core/chain.h` is the one walk
both readers ask, because the two readers held two copies of it and drifted:
`glyf` named only the direct cycle and left `A -> B -> A` to the cap.

### 7.4 Charstrings, independent of their container

`charstring.h` is one module holding the **Type 2** interpreter (the operators,
`hintmask`/`cntrmask` with the stem count that decides the mask width, the
subroutine bias by count, `endchar` with four or five arguments as `seac`, the
width parsing against `nominalWidthX`/`defaultWidthX`, the transient array,
`hflex`/`flex`/`hflex1`/`flex1`) and the **Type 1** interpreter (`hsbw`, `sbw`,
`seac`, `closepath`, `callothersubr` for flex and hint replacement, `div`,
`dotsection`), each producing a `GFNT_Outline`. Neither knows what an sfnt is.

Four containers feed them: `CFF ` inside an sfnt (header, the INDEX
structures, Top and Private DICTs, charsets, encodings, `FDArray`/`FDSelect`
for CID-keyed fonts), **bare CFF** (the same without the sfnt, as PDF embeds it
as `FontFile3`/`Type1C` and `CIDFontType0C`), Type 1 (§7.1), and `CFF2` (§7.7).
This is decision §17.7 and it is what makes Type 1 cheap after CFF,
and what a PDF library would need (§13.3).

**Built: both interpreters, and the first of the four containers.** `CFF ` inside
an sfnt is read - every structure above, CID-keyed fonts included - and
`gfnt_face_glyph_outline()` answers for an OTTO face. `CharstringType 1`, which
puts Type 1 programs in a CFF, is honoured, so the Type 1 language has a container
and a differential even though the Type 1 *font format* does not.

**Bare CFF is built, as of 2026-09-28.** A ::GFNT_Face used to be an sfnt: it
holds a table directory, and every parser reaches its bytes through a reader
derived from a directory entry, so a container with no directory could not be a
face. What that needed turned out not to be a new abstraction but a **synthetic
directory**: one entry spanning the blob, carrying the format's real tag, after
which every table parse, memo, limit and producer dispatch above it works
unchanged and unaware. `gfnt_sfnt_single_table_directory()` is that, and it is
what the remaining directory-less containers will use - a container with several
regions (Type 1's cleartext and `eexec` portions, PCF's typed table of contents)
wants several entries and a variant of it.

Three things follow from there being no tables, and each is answered from the
font program rather than defaulted:

- **The em** comes from the `FontMatrix`, and a CFF that states none is a
  1000-unit font by the format's own default - exactly. A stated matrix is
  inverted only where 16.16 holds its reciprocal exactly, which it does for every
  power of two and does not for 1000: 0.001 is 65.536, a font writes 65 or 66,
  and those invert to 1008 and 993. Recognising 1000 *before* inverting is what
  makes both of those right. A matrix that skews, that scales the two axes
  differently, or whose reciprocal is not exact is refused by name, for the same
  reason a matrix disagreeing with `head.unitsPerEm` is: applying it would put
  these coordinates in a space no reference pen reports.
- **The glyph count** comes from `CharStrings`. With no `maxp` it is not a
  minimum to be reconciled (M12) - it is the count.
- **The name and the licence** come from the Top DICT's six strings and the Name
  INDEX, decoded as Latin-1 (which is what fontTools decodes them as, and
  fontTools is what every string here is compared against). A PDF identifies a
  `FontFile3` by that PostScript name, and a committed fixture has to state its
  own licence (§14.5) with no `name` table to state it in. A face carrying both
  sources reads its `name` table.

**Type 1 is built too, as of 2026-09-28**, and it needed one thing the bare CFF
did not: **its bytes do not exist in the file.** The private half of a font
program is `eexec`-encrypted and a PFA's is ASCII-hex on top of that, so there is
nothing for a reader to point at. A face therefore has two blob fields - `bytes`
is where the directory's offsets are and `owned` is what it must free - and the
loader decrypts the whole program into a blob of its own before the directory is
synthesised. WOFF 1 uses exactly that, for the same reason at one remove: its
tables are compressed.

- **Not a PostScript interpreter.** The scanner knows what a font program
  contains - names, numbers, arrays, procedures it skips, strings, and the
  `RD`/`ND`/`NP` idiom that introduces binary - in both spellings of each,
  because which one a font uses is its writer's habit and a reader that knew one
  would refuse half the fonts in the world.
- **Every charstring is deciphered once**, at parse time, into one arena. The
  interpreter's subroutine accessor promises a pointer that outlives the run, and
  a charstring deciphered into scratch has none to give.
- **Type 1 is name-keyed**, so the glyph *index* is this library's invention.
  `gfnt_type1_order()` is the only place that decides it: `.notdef` first because
  glyph 0 means "no glyph" everywhere else here, then the order `/CharStrings`
  gave them. A codepoint lookup is answered from the glyph *names*, never from `/Encoding`
  (which maps codes of the font's own choosing): a glyph whose name the Adobe Glyph List
  gives as one character is that character's glyph, the plain name winning over a variant
  (`a` over `a.sc`) and the lower glyph among equals. A name that is a sequence (`f_i`) or has no
  text (`g23`) answers for no character. The same holds for any face with no readable `cmap`
  that names its glyphs, a bare `CFF` and a TrueType font with its `cmap` stripped included; a
  face that names nothing is still `ERR_UNSUPPORTED`.
- **The advance is in the charstring.** There is no `hmtx` and never will be:
  each glyph states its own advance in `hsbw`, so reading a metric means running
  a program.

**The four bitmap containers of §7.1 are built too**, each producing a
`GFNT_Face` with one strike and no outlines, and neither the face nor the derived
bytes needed changing for them.

Three decisions the interpreters make, each of which could have gone the other
way and each of which is refused rather than guessed:

- **`random` is refused by name.** Section 1 promises one font at one size gives
  one bitmap on every platform for ever, and an operator whose value is by
  definition unpredictable cannot be part of that. Nothing in the corpus uses it.
- **A `FontMatrix` that is not `head.unitsPerEm`'s own scale is refused.** A
  charstring's coordinates are in the font's own charstring space, and for every
  font anybody ships that space is the em. One where they disagree would need the
  matrix applied - and applying it would put this library and every reference pen
  in different spaces, while ignoring it draws at the wrong size and reports
  success.
- **A CFF glyph states no bounding box**, so
  `gfnt_face_glyph_stated_box()` refuses and names `FontBBox`: that box is the
  whole font's, and answering with it would answer a question nobody asked with a
  number that looks like the one they did.

### 7.5 Bitmap strikes

`EBLC`/`EBDT` (and Apple's `bloc`/`bdat` spellings): the `bitmapSizeTable`s,
index subtable formats 1-5, glyph bitmap formats 1-9 including the composite
formats 8 and 9 and the metrics-in-data forms; `EBSC`'s scaled references, as
records rather than as pixels.

**`EBSC` is read as records and not as pixels**, and that is the design decision
rather than an omission. Eleven files in Debian carry one - Anonymous Pro's four
and seven of Wine's core bitmap faces - and what they state is a list of 28-byte
`BitmapScale` records, each naming a ppem to be drawn by *scaling* another ppem's
`EBLC` strike. Anonymous Pro asks for 7, 8 and 9 ppem from its 10 ppem strike;
Wine's `system.ttf` names 21 of them, 8 through 40, from its 16 and 18 ppem
strikes.

Three reasons not to scale, in the order they decide it:

- **The specification names the substitute strike and not how to use it.** No
  filter, no rounding rule, nothing about what becomes of a bearing. Any pixels
  this library produced would be its own invention wearing the font's name.
- **There is no second reader of a scaled pixel anywhere.** FreeType does not read
  `EBSC` at all and fontTools parses the records without scaling them - so this is
  not a gap in the gates but a gap in the world, and §14 does not allow a format to
  be implemented with nothing able to contradict it.
- **What a caller needs is decidable without scaling**: *this face offers 8 ppem,
  and says to make it from the 10 ppem strike*. That is in the table, it is
  checkable against fontTools, and a caller that wants the pixels has
  ::GFNT_Strike for the substitute and its own choice of filter - a rendering
  decision rather than a font-reading one.

So ::gfnt_face_scaled_strike_count() and ::gfnt_face_scaled_strike_at() report
::GFNT_ScaledStrike, and ::GFNT_Strike never comes from this table.

Two things this library does that the table does not state, both because a caller
should not have to:

- **The substitute is resolved to a strike index** at parse time. The record names
  a ppem *pair*, so every caller would otherwise search the strike list - and a
  record naming a pair no strike has is a record that contradicts itself, which is
  a refusal this library can make and a caller holding a bare pair cannot. Both
  axes must match; matching only one is a mutation the suite catches.
- **The direction of the baseline comes from the substitute strike.** A
  `BitmapScale` carries two `sbitLineMetrics` and, unlike a `bitmapSizeTable`,
  states **no `flags`** - so nothing in the record says which applies. The
  substitute strike's flags are the only statement of it anywhere near those bytes,
  and it is the strike whose pixels the record defers to. The first draft picked a
  direction by testing whether the horizontal metrics were non-zero, which is not a
  rule the format has and would have answered "vertical" for a horizontal strike
  whose ascent and descent are legitimately zero.

A record is refused for offering a pixel size of zero, for deferring to a size no
strike has, and for deferring to **its own** size - a loop with nothing at the end
of it, where a caller following the record arrives where it started. Nothing in the
population does any of those, so all three are unit tests, and each was planted and
seen to fire.

**What is still open**: ::gfnt_face_select_strike() does not consult this table.
Its contract is "a strike, or the outlines", and a third answer - "that strike,
scaled" - would change what every existing caller is told. A caller asking for 8
ppem of Anonymous Pro is told "outlines" today, where the font has an opinion. That
is a deliberate hold rather than an oversight, and it is the next decision here.

**A composite's components are placed by their offsets and by nothing else.**
Image formats 8 and 9 carry no rows: past the metrics - and, for format 8, past a
**pad byte** that format 9 does not have - they are a `uint16` count and four
bytes per component, which are a glyph id and two signed offsets. Those offsets
are **destination pixel coordinates in the composite's own box**, x from its left
edge and y *down* from its top row, and the component's own bearings play no part
in positioning it. Components are OR-ed in, one canvas for the whole tree: a
nested composite contributes its components at its offsets plus theirs and has no
intermediate image, which is both what FreeType's
`tt_sbit_decoder_load_compound()` does and the only arrangement that is correct,
since a composite's box is its own and not the union of what lands in it.

Two consequences this library takes deliberately:

- **A component that falls outside the composite's box is refused**, not clipped.
  The font states the box and then states what goes in it; the two disagreeing is
  the font contradicting itself, and FreeType refuses the same case.
- **A cycle is named, and the depth budget is what is left.** A glyph that
  reaches itself - directly or through another glyph - is `ERR_CORRUPT` with that
  sentence, found by walking the chain of glyphs currently being painted rather
  than by recursing until the cap stops it. What `max_composite_depth` then
  refuses is an *acyclic* chain nested deeper than the caller allowed, which is
  `ERR_LIMIT` - the answer `gfnt_glyf_load()` gives for the same question, and one
  a caller can act on by raising the budget. `glyf` answers both the same two
  ways, over `src/core/chain.h`, which is the walk rather than a second copy of
  it: the two readers did disagree, this was the half that was right, and §7.3
  records what the other half cost.

**The strike list is one memo and each strike's index is another.** `uming.ttc`
- four of the six faces in Debian that carry this table at all - has six strikes
of 27,123 glyphs with 2,305 index subtables each, so parsing the indexes to open
a face would cost 55,000 subtable headers before a caller asked for anything, and
§5.3 promises that opening a 30 MB collection to ask for one glyph costs one
glyph. `EBLC`'s header and its `bitmapSizeTable`s are therefore parsed together
and a strike's index when a glyph from that strike is first wanted.

**`indexTablesSize` is not to be trusted and the table's own extent is.** A
directory entry whose extent leaves the file fails the *load*, so every table a
parser is handed is inside the blob; a length stated *inside* `EBLC` has no such
guarantee, and `mona.ttf` - one of the 33 files in Debian with this table -
states three that overlap their neighbours by eight bytes each. fontTools refuses
the font for it and every renderer displays it, because no renderer reads the
field. So a subtable is bounded by the table and by what its own format needs.

**And the file itself is four bytes short of what that subtable needs**, which
is the defect underneath the overstated length rather than a second one.
`mona.ttf`'s last strike puts its format-1 `sbitOffsets` at 57,992 of an 86,900
byte `EBLC`; an array for glyphs 0..7,224 needs 28,912 bytes and 28,908 are
there, so the **sentinel entry that bounds the last glyph is missing**. The two
earlier strikes do have those four bytes, and what is in them is the next
strike's `indexSubTableArray` header - a number that reads as an offset of
7,224 where the previous entry is larger. So this library refuses glyph 7,224 of
each of the three strikes and no other glyph of any of them, for *two* different
stated reasons - "offsets run backwards" in strikes 0 and 1 and "past the end of
the table" in strike 2 - and answers for 7,224 of 7,225 glyphs three times over.
That is M11 earning its place: the alternative to a per-glyph refusal is
declining three strikes of a font that renders everywhere, which is what the
reference does.
**Color strikes** (`CBLC`/`CBDT`, and `sbix` below). `CBLC` is `EBLC`'s layout
with version 3 (2 is accepted), a strike depth of 32, and image formats 17 (small
metrics, then a length and a PNG), 18 (big metrics) and 19 (the metrics are the
index's, which then has to be index format 2 or 5). The index, the five subtable
formats and the rule that two equal offsets mean "not here" are `EBLC`'s code,
parameterized by table; what differs is that a strike is **not parsed whole**. A mono
glyph is a few bytes and a color strike is hundreds of kilobytes of PNG, so
`gfnt_face_glyph_image()` reads the strike's index subtables, finds the one glyph and
borrows its bytes from the face, and `gfnt_face_glyph_color_bitmap()` decodes that one
picture through `image` (a dependency since this was written) to **four channels of
RGBA at the picture's own depth, owned by the caller**: a face that cached every decoded
glyph would hold a few hundred kilobytes for each glyph a program ever drew. Neither spec
limits a PNG's depth (`CBDT` allows the chunks IHDR, PLTE, tRNS, sRGB, IDAT and IEND, in
sRGB; Apple's `sbix` says nothing), so a 16-bit PNG comes back as `uint16_t` samples and
`gfnt_color_bitmap_to_8bit()` narrows by the high byte, which is what `image` and Pillow
both do. A grey picture is repeated into the three colors; a PNG's alpha is straight, as
stored. A strike of 32 bits may also hold the pixel formats of `EBDT` (1, 2, 5, 6, 7): at
four bytes a pixel the bit-aligned and byte-aligned forms are the same bytes, the pixels are
**premultiplied** sRGB in the order B, G, R, A (`GFNT_IMAGE_BGRA`), and a decode swaps them to
RGBA and sets `premultiplied`. A `CBDT` picture "must have the same size as expected by the
table in the bitmap metrics", and a decode that finds otherwise is `CORRUPT` for that glyph
(Noto's 4,082 all agree; HarfBuzz measures from the metrics and does not check). The
composites (8, 9) are declined by name: neither specification says how color pictures
combine. The
decoded pixels are held to Pillow's on every PNG color type the encoder writes
(`make check-oracle-strike-images`; the bytes, metrics and advances to fontTools'),
over Noto Color Emoji's 4,082 pictures and the three color-strike fixtures.

`sbix` is Apple's: a header, a pixel size and a resolution per strike (the resolution
is read by nothing, HarfBuzz's included), and per glyph an offset to a record of an
origin, a four-letter type and the picture. `png `, `jpg ` and `tiff` are returned (the
last two decode through `image`); `dupe` names another glyph whose picture to use and
is followed for **eight hops**, so a chain's ninth link and a cycle are refused; `mask`
and any other type are declined by name; a glyph of no bytes, or of the eight-byte
header alone, is one the strike does not carry. `sbix` states the picture's **bottom**
edge (`origin_y`), not the top, and not its size, which a PNG's header states and a
JPEG's or TIFF's does not until decoded; `bearing_y` is the sum when the height is
known, and a decoded `GFNT_ColorBitmap` always has it. It states no advance (`-1`) and no
line metrics (zero). There is no real `sbix` font in the oracle image or in any package
checked, and Apple's are not redistributable, so the reader rests on three fixtures:
fontTools reads the same pictures and origins, Pillow decodes the same pixels (PNG, JPEG
and TIFF alike, bit for bit), and `hb-shape` measures the same boxes.

*How a shaper measures such a glyph* was found by experiment against `hb-shape
--show-extents` (`src/shape/bitmap_extents.c`, held by `check-oracle-color-extents`).
The picture's box **wins over the outline's and over a `COLR` paint graph's**, so a
font with both is measured by the picture, and `sbix` wins over `CBDT`. `sbix` is
scaled by its strike's one ppem and read from the PNG's header (JPEG and TIFF have no
box). One strike answers for every glyph,
chosen by size alone: the larger of its two ppems, the smallest strike at least as
large as the size asked for, else the largest, the first of equals - and a shaper
asks for no size, which is the largest. A glyph that strike lacks is not looked up in
another; it falls through to the paint graph or the outline. The box is the metrics
scaled from the strike's pixels to the em, each axis by its own ppem, **rounded half
up after the sign is applied** (so a height of -687.5 is -687). And HarfBuzz reads
only index formats 1 and 3 under image formats 17 and 18: a glyph in any other cell
has no box there, and none here, though `gfnt_face_glyph_image()` returns its
picture. Neither Debian nor any package this was checked against has more than one
`CBLC` font, so every cell but 1/17 rests on fixtures (`color-cbdt*.ttf`).

### 7.6 Color

`CPAL`: palettes (versions 0 and 1: the usability flags, a label per palette
and per entry), color records as straight 8-bit RGBA. `COLR` v0: a base glyph
record per color glyph, found by binary search, whose layer records are each a
glyph ID and a palette index (`0xFFFF` is the text color), drawn bottom to top as
stacked outlines. Both are read in place at each call, with no allocation, and a
version 1 `COLR` serves its version 0 records the same way. A glyph with no base
record has no layers, which is an answer and not an error. **Built.**

`COLR` v1, **built** as a description: a base glyph's paint is the root of a
graph of solid, linear, radial and sweep gradients (each with a color line of
stops and an extend mode), `PaintGlyph` clip shapes, `PaintColrGlyph`
references, the transform paints (the general matrix and the translate, scale,
rotate and skew forms, each with and without a center), `PaintColrLayers` into
the shared layer list, and `PaintComposite` with its mode, plus the variable
form of every paint that has one and the clip list. `gfnt_face_color_paint()`
reads one node into a `GFNT_ColorPaint` of integers in the file's own units (an
F2Dot14 or Fixed stays the integer stored), by `GFNT_PaintRef` - the node's
offset - so nothing is copied or allocated; `gfnt_face_color_paint_walk()`
visits a glyph's graph depth first, entering a layers node's layers and a
color-glyph node's target, bounded by `max_paint_depth` and a node budget so a
graph that names itself or fans out is refused with `GFNT_ERR_LIMIT` (the scene lowering of §8.8 answers that
with a refusal of the glyph, `GFNT_COLOR_REFUSED_WALK_LIMIT`). At a
location the variable forms have the item variation store's deltas added (through
the delta-set index map when the table has one), rounded as the other variation
tables round, and not clamped. This library does not composite gradients: that
is a graphics library's job, and `GFNT_GLYPH_COLR_LAYERS` is the description, not
the pixels. `examples/font-color-render.c` is such a caller in about 700 lines: it walks
the graph with `gfnt_face_color_paint()`, clips to each PaintGlyph's rasterized outline,
evaluates the three gradients per pixel and composites by Porter-Duff and the separable
blend modes, and writes a PPM. It draws every glyph of the test fonts without complaint;
it is an illustration, not a renderer to ship.

**Real fonts to check against.** Debian has no font with `COLR` or `CPAL` (its
Noto Color Emoji is `CBDT`), so the image fetches fifteen from googlefonts/color-fonts
at a pinned commit, each file checked against its SHA-256
(`fonttools-fetch-color-fonts`): Google's COLR v1 test-glyph fonts (221 glyphs
covering every paint format, static and variable, with and without a clip list),
three producers' samples in glyf, CFF and CFF2 outlines, and a full Twemoji and Noto
Emoji. The repository is Apache-2.0; its Noto fonts derive from Noto Emoji (SIL OFL
1.1) and its Twemoji fonts from Twemoji (graphics CC-BY 4.0); the fonts carry no
license string of their own. They live in the image and nowhere in this repository.
Three Bungee Color fonts from djrrb/Bungee's releases (SIL OFL 1.1; `fonttools-fetch-bungee`,
the zip and each font checked by SHA-256) add the only `sbix` font, the only `COLR` version 0
font and a `COLR` version 1 font with an `SVG ` table. Beside them the fixtures `color-v0.ttf`,
`color-v0-edges.ttf`, `color-cpal0.ttf` and the four version 1
fixtures (every paint format; the variable forms over a store of weight and width
regions, with an index map, without one, and with a map of nothing but "no
variation") are written by fontTools' own builder. The unit tests take their expected
values from fontTools' dump, and `make check-oracle-color` reads every palette,
label, layer, paint node, color stop and clip box back through fontTools'
decompiler: 21 fonts, 218 comparisons, 331,336 paint nodes, 0 differences. A
variable font is read at locations made from its own axes; the test-glyph font has 43,
one per variable paint field, so each is moved alone (half way each side) and then
all together (half way and at the ends), 96 locations in all. The locations are
binary fractions so that every delta is exact in both fontTools' floats and the
library's 16.16 arithmetic: at a general point the library's rounding of a delta to
1/64 before the final rounding can cross a tie, as the other variation tables'
documented arithmetic can, and this gate is not the place that is held. A graph that
names itself (the test font has a pair on purpose) is refused by both readers, which
the gate counts as agreement. Seven breaks of the reader (the index map ignored, a
delta slot off by one, the backdrop read as the source, the clip range, the color
stop's size, a channel swap, a no-variation base wrapping to row 0) are each caught.

The real fonts found two defects the fixtures could not: a delta-set index map entry
of `0xFFFF:0xFFFF` is "no variation" and was read as a store row that does not exist,
and a paint whose `VarIndexBase` is `0xFFFFFFFF` had its slot number added to it, so
slot 1 wrapped to row 0 and moved a number the font fixed.

**The box of a color glyph.** HarfBuzz does not measure a glyph of a COLR version 1
font by its outline, and the box places a mark when no `GPOS` does
(`gfnt_glyph_extents()`). Found by experiment against `hb-shape --show-extents` and
held to it by `make check-oracle-color-extents`, which compares every mapped glyph of
every color font (8,484 boxes, 0 differences): glyph 0 has no box at all unless the font
gives it a paint or layers; a base glyph
with a clip box is measured by the clip box; one without by what its paint graph
draws, the union of the clip each leaf paint sits inside (every PaintGlyph clips to its
glyph's box carried through the transforms above it), a composite keeping both halves
except where the mode drops one; a glyph with version 0 layers, in a version 0 table or a version 1 table that carries
them, by the union of its layers' *drawn* boxes - the outline, composites carried
through their transforms and left uncorrected by the header, shifted so its left edge
sits at the `hmtx` side bearing, and an empty layer counting as a box from (-1, -1) to
(0, 0) (two empty layers measure 1 by 1 below and left of the origin) - which a
PaintGlyph's clip uses too; a graph that names itself by nothing. The *vertical origin*
is not placed from this box but from the glyph's outline box. The box is
truncated toward zero, so 868.8 high is 868 and -99.5 is -99, in `float` arithmetic
applied factor by factor in the order HarfBuzz pushes them. Six breaks (glyph 0,
the truncation, the atop modes, a skew's sign, the layers, the clip) are each caught.

### 7.7 Variations

`fvar` (axes with tag, range, flags, name; named instances), `avar` versions 1 and 2
(segment maps, then for version 2 an item variation store that moves each axis by a
function of the others), `gvar` (the
tuple variation store, shared point numbers, packed deltas, and IUP
interpolation of unreferenced points), `HVAR` (advance and left-side-bearing
deltas through the item variation store and delta-set index maps; `VVAR` is read for vertical advances and origins,
which shaping asks for), `MVAR` (the metric tags), `cvar` (the control
values of `cvt `, which is data for a hinting interpreter this library does not have),
`STAT` (axis value formats 1-4, and which of them name a location) and `GSUB`/`GPOS`
`FeatureVariations` (which record applies at a location and what it substitutes; the
feature list and the lookups themselves are not parsed).
Normalisation: user coordinate to `-1..1` by the axis's min/default/max, then
`avar`. Every accessor takes a `GFNT_Variation *`.

**`fvar` and `avar` version 1 are read (`variation.h`, `src/var/`).** The axes, the
named instances and the segment maps come out as the tables' own integers - 16.16
for user coordinates, 2.14 for a map - and `gfnt_face_normalize()` is the one way
from the first coordinate system to the second. It is public on purpose: a
caller who hands a `GFNT_Variation` *user* coordinates where normalised ones are
expected asks for weight 700 and is clamped to the heaviest the font has, with no
error anywhere.

- **The arithmetic is FreeType's**, in 16.16 with half-away rounding at each
  division and `(x + 2) >> 2` to 2.14. The specification leaves the rounding open
  and every other reader agrees, so the one to share is the one that makes two
  readers' last bits equal rather than merely close; that last bit moves every
  point it reaches.
- **An axis not given takes its default**, so a caller who sets only weight on a
  two-axis face leaves the other where the designer put it.
- **A map is clamped before it is applied, not after.** The final clamp to
  `-1..1` would hide an axis that forgot to clamp its input, because a value past
  the end of the range and the end itself both end at one; a map in between is
  where they differ, and a test with one is how that was found.
- **An `avar` that is not a function is refused** (source coordinates that do not
  strictly increase), as is one whose axis count is not `fvar`'s.
- **`avar` version 2 follows the segment maps with a store** (`src/var/var.c`): each
  axis is moved by the sum of the deltas its row names, scaled by the *segment maps'*
  output at every axis, rounded once half away from zero, and clamped to -1..1. The
  deltas are all read before any is applied - an axis moved by its own delta must not
  change where the next is read - and a delta's unit is the coordinate's own (2.14).
  An axis's row is its number, or what the delta-set index map says; fontTools
  returns "no variation" for an axis past the end of a map where the item variation
  store's own rule takes the last entry, and this library does the latter, which no
  font here distinguishes.
- **A face that cannot read its `avar` still has its axes.** The refusal is the
  mapping's, and normalising is what fails.

`ttx_diff` compares every axis, instance and segment map of every variable font
in the image against fontTools in the tables' own integers, and each field was
planted and seen to fire.

**`gvar` moves a `glyf` outline (`src/var/gvar.c`, `src/glyf/glyf.c`).** A glyph's
tuples each name a region of the design space and the deltas to apply inside it,
scaled by how far inside; every tuple that applies is summed. What the arithmetic
decides, and what a reader can get wrong without any error:

- **A delta is a whole number of font units times a fraction, so nothing is rounded
  to form the product.** The scalar is carried to **24 fractional bits**, where
  FreeType holds 16. At sixteen, a 3,000-unit delta is uncertain by a tenth of a
  unit - six 64ths, more than the precision an outline is held to - and the first
  version of this code, written to 16.16 on FreeType's example, differed from
  fontTools by 2/64 on real glyphs. At twenty-four the same error is a
  four-hundredth of that. The widest the arithmetic gets is 2^58, in an
  interpolation's product, which fits in 64 bits.
- **The fraction is kept.** An outline at a location is the stored glyph plus its
  deltas, rounded once to 26.6, where rounding to a font unit would draw a different
  shape at nearly every point. A composite's component offset is held the same way,
  and **FreeType rounds it to whole units while this library and fontTools do not**:
  the three agree on a simple glyph to a 64th and on a composite to half a unit per
  level of nesting at worst. The specification does not say to round.
- **A point a tuple does not name takes a delta inferred from its contour (IUP).**
  Per axis, from the two named points either side of it round the contour, wrapping;
  at or beyond either end of the span it takes that end's delta; where the two ends
  are at one coordinate it takes their delta if they agree and nothing if they do
  not. A contour with one named point moves with it, and a contour with none stays.
  A composite's "points" are its components and infer nothing.
- **A composite's component offsets move, and a point-matched component's delta is
  ignored.** There is no offset for it to move, and the matched points have already
  moved, being points of glyphs that were themselves varied. The delta is added to the
  offset *as stored*, before `SCALED_COMPONENT_OFFSET` scales it: `gvar` varies the
  numbers in the file and the flags decide what they mean.
- **A tuple region the format calls invalid is ignored for that axis, not refused:**
  a start past the peak, an end before it, or a range straddling zero around a peak
  that is not zero. Refusing would condemn a glyph for a header every other reader
  accepts.
- **A tuple that does not apply at the location is not read.** Damage in it is not
  seen from there, which is M11 applied to a location: a glyph is corrupt where its
  data is used, and the same glyph at another location is fine.
- **A request is decided once, in one function (`gfnt_variation_moves()`).** A
  variation that moves nothing - every coordinate zero - is the default instance and
  is answered as one, for any face. More coordinates than axes, or coordinates
  promised and not given, is `ERR_INVALID`. Anything else needs `glyf` and a `gvar`,
  and a face with charstring outlines or an `fvar` and no `gvar` is
  `ERR_UNSUPPORTED` **for every glyph, an empty one included**, so the answer does
  not depend on which glyph a caller tried first. The outline accessors and the
  metric accessors share the function, because "all zeros is the default" is a rule
  and a rule held in two places is two.
- **A metric at a location is `HVAR`, `MVAR`, or the phantom points, and is refused
  where none of them says.** An advance is the stored one plus `HVAR`'s delta for the
  glyph (through its advance mapping, or by glyph number when it has none); in a font
  with **no `HVAR`** it is the difference of `gvar`'s first two phantom points, which
  is FreeType's order and fontTools'; a `glyf` font with neither is `ERR_UNSUPPORTED`, and a
  CFF2 font without `HVAR` has no other way to vary an advance, so its advances do not
  move - which `variable-cff2.otf` is what showed, when fontTools and this library
  disagreed about it for the one font in the corpus that has no `HVAR`. A left
  side bearing is the stored one plus `HVAR`'s bearing mapping, and is refused when
  there is none - the bearing then follows the outline, and answering it would mean
  loading the varied outline's box for a call that does not otherwise load one. A
  line's extent is `MVAR`'s delta for the tag of the metric the policy chose (`hasc`,
  `hdsc`, `hlgp` for `hhea`; `tasc`, `tdsc`, `tlgp` for the typographic metrics;
  `hcla`, `hcld` for the window ones, the descent's delta *subtracted* because
  `usWinDescent` is stored positive); a font with no `MVAR`, or one that does not list
  a tag, **has no change in that metric**, which is the specification's statement and
  not a refusal. The default instance never reads any of these tables.
- **The delta is exact and is rounded once, and the tie is the caller's to choose.**
  It is carried to `GFNT_GVAR_FRACTION_BITS` fractional bits like a point's, summed
  over every region at that width, and rounded to a whole unit when it is added to
  the stored value. The specification does not say how: it fixes float to 16.16 and
  16.16 to 2.14 as half up, then states that it "has no other requirements for
  instance coordinates, scaled deltas or derived instance values to be rounded"
  (Font Variations overview, "Coordinate Scales and Normalization"). Readers
  differ only on a negative tie (a delta of -2.5): HarfBuzz and fontTools
  (`otRound`) give -2, FreeType (`FT_MulDiv`) gives -3. So `GFNT_Variation` carries
  `delta_rounding`: `GFNT_DELTA_ROUND_HALF_UP` (zero, the default, the majority and
  the specification's own convention for the roundings it does state) or
  `GFNT_DELTA_ROUND_HALF_AWAY`. It applies where a *final* delta becomes whole
  units - an advance or bearing (`HVAR`, `MVAR`), a `cvt ` value (`cvar`), a `GPOS`
  device adjustment (each anchor coordinate is rounded before the two anchors are
  subtracted, as HarfBuzz does). The arithmetic before that point, the 2.14
  conversion and glyph outlines keep §5.2's half-away rule. The differential
  against HarfBuzz holds the default exactly, with no allowance.
- **`USE_MY_METRICS` is not applied, and FreeType does.** A composite glyph with a
  component flagged for it takes its advance, in FreeType, from that component. `HVAR`
  (and fontTools, and HarfBuzz, and this library) take it from the composite's own
  row. Sahel has two such glyphs whose rows differ from their component's, by 2 and 8
  units at the extremes; the differential counts them under their own name.
- **The item variation store is read in place.** A lookup touches one row, so nothing
  is parsed ahead of it and nothing is cached on the face. Its regions follow
  `gvar`'s rules for an invalid one and are evaluated by the same function, because
  two copies of those rules would be two answers the first time one was corrected.

**What one glyph can cost.** The format bounds a glyph at 4,095 tuples and
`GFNT_Limits::max_outline_points` bounds its points, so the worst a hostile `gvar` can ask
of one call is 4,095 tuples each naming all 65,000 points: an 8.4 MB table (zero runs
compress the deltas) and **0.40 s** on this machine, measured by loading that glyph at
the peak. That was 0.84 s while a tuple that named every point still cleared and
re-summed three arrays of the glyph's size; it now adds its deltas straight into the sum
and costs one pass over the tuple's own bytes. A tuple that names *some* points keeps
the slower path on purpose, because a list may name a point twice and the last delta
stands, which only a cleared spread can say. The bound is the format's and the cap is
the caller's; a caller loading outlines from files it does not trust should lower
`max_outline_points`, which is also what bounds the points.

**Oracles (§14.5, `tools/oracle/var_diff.py`).** The image carries **sixteen
variable fonts from four producers** - Inter (two axes, `avar`, an italic), Cascadia
Code (twelve files, with `cvar`), Vazirmatn and Sahel (no `avar`) - because before
them it carried none, and a `gvar` reader with no population has no way to be wrong
out loud. Every glyph is compared at planned locations - the default; each axis alone
at its minimum, maximum and halfway to each from the default; every axis at once at
each extreme; alternating corners; and seeded interior points - against **both**
fontTools and FreeType. They are asked different things: fontTools holds this library
to 2/64 on every point, and FreeType, the only other implementation of the
normalisation, must match it **to the bit** (it is the same arithmetic on purpose),
and independently says where a composite's components are placed.
`tests/data/fonts/variable-gvar.ttf` is written by fontTools and holds the
constructions the real fonts share by accident - a single named point, an inferred
run between two corners, named points in two contours, an intermediate region, a
two-axis corner, shared and embedded peaks, a composite whose offsets move (one
point-matched), a composite of a composite, and a glyph with no contours that varies
only in its phantom points.

**Metrics at a location have a second differential (`tools/oracle/metrics_var_diff.py`,
`make check-oracle-metrics`),** over the same fonts at the same planned locations, with
both references handed this library's normalised coordinates. fontTools is asked every
advance, every left bearing and every line metric; FreeType every advance and the
`hhea` and window metrics. **What the real fonts can show is narrow and the report says
so:** all sixteen have `HVAR` with an advance mapping and none has a bearing mapping or
lacks `HVAR`, and the only `MVAR` (Inter's) carries no tag that moves a line, so they
show advances through `HVAR` agreeing to the unit and line metrics *not* moving. The
three cases they cannot reach - an advance from phantom points, a bearing mapping, and
`MVAR` records that do move a line - are in `tests/data/fonts/variable-hvar.ttf`
(and `variable-gvar.ttf`, whose glyph `ghost` varies only in its phantom points), written
by fontTools, with numbers chosen to be worked out by hand. Measured: 317,168
comparisons, 0 disagreements; FreeType differs from this library by one unit in 661 of
105,444 advances (it rounds each region on its own) and by 2 and 8 units for the two
`USE_MY_METRICS` glyphs; fontTools agrees exactly once its unrounded delta is rounded
half away from zero.

**`CFF2` moves its own outlines (`src/cff/cff2.c`, `src/charstring/charstring.c`,
`src/cff/cff_glyph.c`).** A CFF2 is a Compact Font Format with the width, the name and
string INDEXes, the charset and `endchar` removed and a variation store added, and
what differs from a CFF is what a reader that took it for one would get wrong without
an error:

- **The Top DICT is not an INDEX.** The header is five bytes and the next
  `topDictLength` bytes *are* the DICT; every INDEX counts in four bytes; `FDArray` is
  required, and `FDSelect` has a format 4 (32-bit ranges) a CFF lacks.
- **A charstring states no width**, so the advance is `hmtx`'s (and `HVAR`'s, which
  already moves it), and the interpreter takes no leading operand for one. **It has no
  `endchar`**: a charstring ends where its bytes do, and one that spells it is refused as
  corrupt rather than accepted as a CFF's.
- **The operand stack is 513**, not 48, because `blend` needs room for a value, its
  deltas for every region, and the next value.
- **`blend`** takes `n` values and then, for each, one delta per region of the current
  `vsindex` - in value-major order - and leaves the `n` values with the deltas added in.
  Each delta is scaled by that region's scalar, **the same function `gvar` and `HVAR` use**
  (an item variation store's regions follow one rule, and `gfnt_ivs_region_scalars()` is
  where a store gives a charstring them), summed at 24 fractional bits and rounded **once**
  half away from zero to the 16.16 the stack holds. `vsindex` takes one operand and leaves
  the rest of the stack alone; the Private DICT's `vsindex` is the default.
- A **blend with no variation store** is corrupt, an **index the store has no data for** is
  corrupt, and a data naming more than 64 regions is a limit - which no font here
  approaches (Cantarell has two).

The reference for it is fontTools' charstring interpreter and FreeType's, on a font
fontTools wrote (`variable-cff2.otf`, hand-checkable blends over two axes and three
regions: one value, several at once, a curve with a fractional delta, an `hvcurveto`,
and a hintmask whose stems are blended) and on the one real CFF2 font Debian ships,
Cantarell (`fonts-cantarell`, one axis, 1,322 glyphs, 1,227 local subroutines and 3,400
blends). Both ride `var_diff` with the TrueType fonts. **Measured: against fontTools, 92,582
blended coordinates exact and 10 at one 64th, no more** (one rounding of one exactly summed
value, as for a simple glyph). **FreeType differs evenly from 0 to a whole font unit and never
past it** - its CFF2 engine holds a blended coordinate to integer font units where this
library and fontTools keep the fraction, which the fixture shows by hand (a delta of 5 at a
scalar of a half is 2.5, which FreeType draws as 2) - so `BLEND_ALLOWANCE` gives it 64 64ths
and says why, and the precision claim is fontTools'. What FreeType's agreement adds at that
width is *which regions a blend uses and which way it moves*, which a shared misreading of the
format would survive in fontTools alone. `metrics_var_diff` takes the same two fonts and found
one thing: a CFF2 font with no `HVAR` has no other way to vary an advance (no phantom points,
no width in a charstring), so its advances do not move - fontTools and FreeType both say so,
and this library had refused it.

**`avar` version 2, `STAT`, `FeatureVariations` and `cvar` (§7.7).** Each is read in
place at the call, like the item variation stores, and each has a fontTools-written
fixture (`variable-avar2.ttf`, `variable-stat.ttf`, `variable-featurevars.ttf`,
`variable-cvar.ttf`) and a differential:

- `avar` version 2 rides `var_diff`: its fixture is one of the synthetic fonts, so
  normalised coordinates are compared with fontTools (`renormalizeLocation`) and
  FreeType (to the bit, as for every font) at every planned location. The deltas are
  in 2.14 units and FreeType agrees with this library's rounding.
- `STAT` and `FeatureVariations` ride `ttx_diff`: every axis, axis value of all four
  formats and condition set of all 546 faces is dumped and compared field by field with
  fontTools. The real fonts carry sixteen `STAT` tables (version 1.1, formats 1 and 3) and 24
  `FeatureVariations` records; the fixtures add version 1.2, formats 2 and 4 and a
  record that needs two conditions. The matching rule - the *first* record whose
  conditions all hold, with and, or and not on the newer condition formats - has no
  reference that evaluates it, so it is held to hand-worked unit tests and a fuzz
  property, and the gap is stated here rather than implied away. A condition of format 2
  (a value varied through `GDEF`) is refused by name.
- `cvar` rides `metrics_var_diff`: the control values are compared with fontTools'
  `cvar` tuples summed as floats and rounded once, **15,536 values at every planned
  location with no difference** - twelve of the sixteen real fonts carry a `cvar` (it
  was in the corpus all along: Cascadia Code's twelve files). FreeType is not
  asked: it scales control values to pixels as it applies them, which is a different
  question.

**FreeType as a reference for metrics needed care too.** It adds `MVAR` deltas to the
values it keeps and never undoes them, so a face moved to a location and back reports
the first location's values, and two settings of coordinates on one face add; and its
`OS/2` `sTypo*` fields come out carrying the `hasc`, `hdsc` and `hlgp` deltas rather than
the `tasc`, `tdsc` and `tlgp` ones. The driver therefore asks each location of a face
that has been nowhere else, sets the coordinates on it once, and compares only the
`hhea` and window metrics; fontTools reads all three sets and agrees on every one.

**The reference needed care, and three of the first run's disagreements were its.**
`getGlyphSet(location=)` takes **user** coordinates unless told `normalized=True`, so
the first comparison drew every glyph at the axis minimum and disagreed almost
everywhere. A glyph set **cannot draw a composite with a point-matched component at
all** - `getComponentInfo()` builds a transform from an `x` and `y` the component does
not have - so the adapter takes fontTools' own varied instance of each glyph and lets
`getCoordinates()` resolve the composite, as `glyf_diff` does. And the canonical
contour rotation `glyf_diff` uses, which picks each contour's lexicographically
smallest start, is stable only while the two sides hold *equal* numbers: here they
differ by a 64th and the two sides chose different segments, which looked like nine
Inter disagreements. Contours are matched by trying every rotation.

### 7.8 Required tables are per operation

A font embedded in a PDF is a subset with, typically, `glyf`, `loca`, `head`,
`hhea`, `hmtx` and `maxp` and nothing else - no `cmap`, no `name`, no `OS/2`,
no `post`. The specification's "required tables" list describes a font a
foundry ships, not one a reader meets. So **face load requires only the table
directory**, and each operation requires what *it* needs: glyph access needs
`glyf`+`loca` or `CFF `; codepoint lookup needs `cmap`; family name needs
`name`; each is `ERR_UNSUPPORTED` (the font has no such table) rather than a
load failure. Validation is lazy and memoised per table.

Per-glyph corruption is per-glyph (M11): a face with one bad `loca` entry
loads, and that glyph returns `ERR_CORRUPT` from `gfnt_glyph_load()`. A
`GFNT_CorruptGlyphPolicy` on the face - `REPORT` (zero: the error), or `NOTDEF`
(substitute glyph 0 and set a flag) - is the caller's choice, and the
diagnostic is recorded either way.

---

## 8. Rasterisation

### 8.1 The scan converter

**Where it lives.** The scan converter - the cells, the sweep, the fill rule, the
trim - is `shape-cpu`'s (`src/coverage/`; the shape family's AD-1 and AD-12),
moved out of this library without changing a pixel: the committed renderings in
`tests/data/golden/coverage.txt` are reproduced byte for byte, and
`gfnt_coverage_hash` is the same number for every rendering it was before. What
stays here is what only a font can say: `src/raster/raster.c` walks the outline,
flips y (an outline is y-up, a device path y-down; one function does the
flipping, `gfnt_raster_flip`, for a point and for the coverage's `top`) *before*
flattening (the flattener's half-up midpoint is not symmetric under negation, so
flattening first would move vertices), builds a `shape-geometry` device path of lines in
the bitmap's frame, asks `shape-cpu` to fill it into the bitmap's rectangle,
and derives a `GFNT_Coverage` from the result (`left` and `top` mapped back to
y-up; the pixels are taken, not copied). `GFNT_FillRule` is `shape-geometry`'s
fill rule under its old name (the same type; the values 0 and 1 are pinned).
The flattener is `shape-geometry`'s (AD-12): `raster.c` calls its curve functions,
`gshgeom_flatten_quadratic` and `gshgeom_flatten_cubic`, one curve at a time with
the tolerance `GFNT_RasterOptions` asks for, and the polyline is the one the
library's own flattener makes. This library kept a copy of it until the cleanup
after the shape family's story 9; the copy, its proof and its tests moved to
`shape-geometry`, which now has the tolerance as a parameter. The renderings did
not change by a pixel.

A cell-based exact-area coverage rasteriser in the lineage of libart and
FreeType's `smooth` module: each edge, after flattening, deposits signed
`cover` and `area` into the cells it crosses; a sweep per scanline accumulates
winding coverage across cells and applies the fill rule - non-zero by default,
even-odd by option - with saturation, producing 8-bit coverage per pixel. This
handles self-overlapping contours (CJK composites, badly drawn fonts) the way
every reference implementation does, computes exact area rather than
supersampling, and is O(edges + touched cells).

All of it in 26.6. Quadratics (from `glyf`) and cubics (from charstrings and
`COLR` v1) are flattened by adaptive subdivision to a tolerance in 26.6 units.
No `float` anywhere in the path from outline to pixel, which is §1's
determinism promise, and §14.4 is the gate that keeps it.

#### 8.1.1 The flattener, and its guarantee

`shape-geometry`'s `src/flatten/flatten.c`; its header comment carries the full
proof, and this is the same proof at the length a reader of the design wants.

**The guarantee.** For every quadratic or cubic whose control points are 26.6
values anywhere in the int32 range, and every tolerance `t` the rasteriser
accepts (`t` is zero, meaning the default 4 units = 1/16 px, or any value from
`GFNT_RASTER_MIN_TOLERANCE` = 2 up), every point of the curve is within `t - 0.12`
units of the emitted polyline, before the polyline becomes coverage, and the
polyline is the same on every target. A tolerance of 1 or less than zero is
`GFNT_ERR_INVALID`: the option is a promise, and the rounding of the vertices
alone costs 0.87 units, so a promise of one unit is not one the arithmetic can
keep.

**The rule (`GFNT_RASTER_FLATTEN_REVISION`, 1).** The curve is halved at
its midpoint until its control polygon is flat. All of the halving, and both
flatness tests, run on points widened by eight fractional bits (an `int64`
multiplication by 256 on entry; no shift of a negative value anywhere); a midpoint
is `floor((u + v + 1) / 2)`; a piece is flat when `|2 p1 - p0 - p2|_1` (a
quadratic) or both of `|3 p1 - 2 p0 - p3|_1` and `|3 p2 - p0 - 2 p3|_1` (a
cubic) are at most `4 * 256 * (t - 1)`; and a vertex is rounded to 26.6 **once**,
to nearest with ties upward, when it is emitted. The depth cap is 20 halvings.
Rounding the midpoints to 26.6 would round the control points of every later
level and the error would grow with the depth; carrying eight more fractional
bits and rounding only the vertex keeps it within the tolerance.

**The proof.** Widened units are 1/256 of a unit. (1) *Ranges*: every point the
recursion makes lies between the input points on each axis (a half-up midpoint of
two integers in `[lo, hi]` is in `[lo, hi]`), so is below 2^39 in magnitude, every
sum the tests form is below 2^43, and the narrowing of such a point is an int32.
(2) *Midpoint noise*: a point produced by `k` halvings is within `1.5 k` widened
of the exact de Casteljau point of the same piece, per axis (an average does not
magnify an error; each rounding adds at most 1/2; a cubic's `m` is three roundings
deep), so within 30 at the cap. (3) *Flat means near the chord*: a quadratic
differs from its chord by `s(1-s)(2 Q1 - Q0 - Q2)`, at most a quarter of the test's
sum; a cubic by `3s(1-s)((1-s) e1 + s e2)`, at most a quarter of the larger test
sum. With the threshold `4 * 256 * (t - 1)` that is `t - 1` units. (4) The piece
built on the noisy points is within `sqrt(2) * 30 / 256 = 0.166` units of the
exact curve over the same interval, at the same parameter. (5) Narrowing a vertex
moves it by at most `sqrt(2)/2 = 0.7072` units, and so moves a point of the chord
by no more. (6) Total: `0.166 + (t - 1) + 0.7072 = t - 0.127`. (7) *The cap never
binds*: after 20 halvings a quadratic piece's test sum is at most 4 widened
(exact) plus 160 (noise), a cubic's at most 12 plus 360, against a smallest
threshold of 1024 at `t = 2`. At cap 16 it would not hold for the whole int32
range, which is why the cap moved from 16 to 20.

**What checks it.** `shape-geometry`'s `tests/unit/test_tolerance.cpp` evaluates
the curve exactly (at dyadic parameters, in `long double`) at 33 points in every
piece the flattener made, over fifteen size classes up to the whole int32 range,
tolerances 2 to 1000 and the extreme corners of the int32 square, and asserts the
distance to the piece's segment is at most `t - 0.12` and that no piece was
forced by the cap; and it pins vertex lists produced by an independent
big-integer model, which is what notices a rounding rule that is wrong but still
inside the bound. Here, `tests/unit/test_flatten.cpp` checks the glue: that the
option reaches the flattener (the renderings at ten tolerances, pinned from before
the flattener moved), that the refusal is this library's, and that the revision
and the minimum named in `raster.h` are the flattener's. The revision is recorded
in the header of `tests/data/golden/coverage.txt` and `testGolden` requires it to
equal the library's; it is not part of any hash, and there is no way to ask for an
earlier revision.

### 8.2 `GFNT_Coverage`

Rows of 8-bit linear coverage with a stride, a width and height, the integer
origin of the top-left pixel relative to the glyph origin, and the 26.6
sub-pixel offset the glyph was rendered at. **Coverage is linear alpha**;
blending it in the right colour space is the compositor's business, and a
gamma lookup helper is provided for compositors that want one. When `image` is
present, `gfnt_raster_to_gimg()` writes into a `GIMG_CHANNEL_GRAY` 8-bit
`GIMG_Raster`; a 1-bit strike is expanded to 8-bit on the way, since `image`
has no 1-bit depth.

### 8.3 Sub-pixel positioning

The render call takes a 26.6 origin, so a glyph can be rasterised at any
fractional x (and y) offset. A GPU atlas typically bins to thirds or quarters
of a pixel and caches per bin; that policy is the atlas's, and this API makes
any binning expressible. Vertical sub-pixel offsets are supported and usually
unwanted.

### 8.4 What is not here

No LCD/ClearType filtering (a three-channel coverage output would be a later
option), no stem darkening, no dropout control (which only matters for
un-anti-aliased rendering of hinted outlines, which is absent), no embolden or
oblique synthesis in the first release - synthetic styles are a fallback
concern and belong with font discovery when it wants them.

### 8.5 TrueType hinting

The library runs a TrueType font's own instructions to fit outlines to the pixel
grid. Hinting is **on by default**: the zero value of `GFNT_RasterOptions::hint_mode`
is `GFNT_HINT_MODE_FONT`, the font's own request (the library's rule for a policy,
§10.3), so `gfnt_face_render_glyph()` returns the rendering the font was designed
to give. `GFNT_HINT_MODE_NONE` asks for the outline as drawn;
`GFNT_HINT_MODE_FONT_STRICT` is `FONT` where a program that fails fails the call;
`GFNT_HINT_MODE_AUTO` fits any outline face from its shapes (§8.5.2), the face's `gasp`
included, because the caller asked for it. A face with no TrueType outlines and no
stems to fit (bitmap), or whose `gasp` table sets no grid-fitting bit at the size, is
rendered unhinted unless that mode is asked for; a `CFF`, `CFF2` or Type 1 face is
fitted by its stems and blue zones (§8.5.1). `GFNT_HintVersion` picks the
interpreter behaviour: `AUTO` is version 40, which FreeType and Windows run, and
`35` is the original.

For one glyph the call prepares the face for the size every time (it runs `fpgm` and
`prep`). A caller rendering many glyphs at a size makes a `GFNT_HintContext` once
with `gfnt_hint_context_create()` (immutable afterwards, so any number of threads
may hint from it), then takes each glyph's pixel outline from
`gfnt_face_hinted_outline()` and rasterises that with `gfnt_raster_outline()`. That
call reports a status per glyph, `HINTED`, `UNHINTED_NO_PROGRAM` or
`UNHINTED_PROGRAM_FAILED`: a glyph that could not be hinted is returned unhinted
and says so, never silently (M8). Hinting changed what the default rendering is,
so it is a deliberate change of behaviour.

Font bytecode is untrusted input and keeps the bounds and resource limits of
§§1-2. The version 40 default means advances stay fractional in shaping and layout,
as the promise that measuring and painting are one path requires.

**How it works** (`src/hint/`; `hint.h` is the public part, and also reads, checks
and prints programs.) The opcode table (`tt_ops.c`) is the one source of mnemonic, flag
width, stack effect and operand length for the decoder and the interpreter. The
interpreter (`tt_exec.c`, `tt_move.c`) is written from the specification's
instruction-set chapter and runs a face's `fpgm` and `prep` once per size into a
context, then a glyph's own program over a copy of that context's control values,
storage and state, so one context serves every glyph on any number of threads.
Font programs are untrusted: every access is checked, every loop is bounded by an
instruction budget (counted across skipped regions and loop calls too), a jump
must land on an instruction, and a program that fails stops with a named fault
and leaves the glyph unhinted, never the face.

**It is held to FreeType 2.14.3, point for point.** `make check-oracle-hint` hints
corpus fonts at several sizes in both interpreter versions and compares every
point of every glyph, in 26.6, with FreeType's; `make check-oracle-hint-probe`
does the same for random valid programs over random points, so that each
instruction, flag and combination is exercised, not only the ones real fonts use;
and `make check-hint-point-mutations` shows the comparison refuses a defect planted
in each of several instructions. The chapter fixes what an instruction does and not
the rounding of every intermediate value, so those were settled by experiment
against FreeType (the unit tests say which). Three behaviours are FreeType's and
not the chapter's, and are noted here because a font can depend on them:

- Version 40 runs in a compatibility mode unless the font asks for native
  ClearType (`INSTCTRL`, selector 3, value 4): moves along x are ignored (the point
  is still marked touched), `SHPIX` and `DELTAP` move only points already moved
  vertically, and once `IUP` has run along both axes nothing moves again.
- Between the font's programs and each glyph's, the rounding state is reset to the
  grid; the minimum distance, cut-in, auto-flip, delta settings and single-width
  values are what the control value program left. The reference points, zones and
  vectors are reset too.
- Two reference points that coincide along the projection vector (which the
  chapter calls invalid) make `IP` use the unscaled original distance as it stands.

**What a program may do wrong.** Fonts ship programs that pop from an empty stack, name a
point or a control value that is not there, or call `IP` with a reference point that does
not exist, and FreeType carries on past most of it; a hinter that stopped at the first would
leave those fonts unhinted where every renderer hints them. A context made for
`GFNT_HINT_MODE_FONT` is **tolerant** and does what FreeType does: an instruction that finds
fewer operands than it pops runs on zeros that replace what was there; an index that is not
there reads as zero and writes nothing; a point that is not there is skipped; `MDRP`, `MIRP`
and `MIAP` still set the reference points; `IP` with a bad second reference point moves each
point by its original distance, and with a bad first one takes its points off the stack and
moves nothing; `DELTAP` and `DELTAC` do the pairs they have. A division by zero, a call of a
function that is not defined, a jump out of the program, a negative loop count and the
budget stop the program, and **what it had done by then is the outline**. The glyph says so,
with `GFNT_HINT_STATUS_HINTED_WITH_ERRORS`, and the context records the first thing that went
wrong. `GFNT_HINT_MODE_FONT_STRICT` fails at the first, and the glyph comes back as drawn. A
control value or font program that stops the way a fatal error does leaves every glyph of
the size unhinted, as it does in FreeType (which refuses to load them). Two FreeType
behaviours are deliberately **not** followed because they make a glyph depend on the ones
hinted before it: `WCVTF` in a glyph program changes the control value for every glyph after
it, and a `MIAP` of a phantom point leaks into the next. A glyph program here works on its own
copy.

**Known differences, stated.** (1) A unit vector made from a direction (`SPVTL`,
`SFVTL`, `SDPVTL`, `SPVFS`, `SFVFS`) is exact here and approximate in FreeType, to
within a 16384th; the hint it feeds can land a few 64ths of a pixel apart, and the
comparison reports those glyphs separately, bounded. (2) FreeType hints a font with
no control value program from a zeroed graphics state (no auto-flip, minimum
distance 0) and not from the specification's defaults, which this follows; such
fonts are left out of the comparison and counted. (3) The two things above that make FreeType's
result depend on the order glyphs are hinted in.

**Composites and advances.** A composite's components are hinted first, each by its
own program; then each is transformed (its 2x2, one rounded multiplication per
term) and placed by its offset, which is scaled from font units (so a scaled offset
is applied to the component's coordinates before it is scaled) or matched by points
(which compare the hinted positions). `ROUND_XY_TO_GRID` rounds the scaled offset
to whole pixels, ties upward; version 40 in its compatibility mode rounds only the
vertical offset. The last component marked `USE_MY_METRICS` supplies the composite's
phantom points and advance. A composite's own program, if it has one, then runs
over the assembled points, with their hinted places as their originals. The
advance reported for a hinted glyph is the distance between its first two phantom
points, rounded to a whole pixel; the outline is shifted so the first lies at zero.

**Variable fonts.** A `GFNT_HintContext` is made at a location (`gfnt_hint_context_create()`'s
`variation`, or `GFNT_RasterOptions::variation`). Its control values come with `cvar`
applied; `GETVARIATION` answers with the location and `GETINFO` reports a variable face
(bit 10 for selector 8); a glyph's points, a composite's component offsets and the first
two phantom points are moved by `gvar` before the program runs, and the advance comes
from `HVAR` when the face has one. A face asked for with no location is, to the
interpreter, not variable. The positions are held to FreeType's with a stated bound,
and not point for point: it adds a delta in 16.16 fixed point and scales the sum, which
this follows (inferred deltas are 16.16 interpolations, not exact ratios, and a moved
point is scaled with a small bias before it is rounded), but its last rounding is not
fully reproduced, so about one point in a thousand lands a 26.6 unit away from where it
puts it, always at a value within a hundredth of a rounding boundary. `make
check-oracle-hint-variable` accepts that one unit and nothing more, and reports how many
points used it; every other comparison is exact.

**Not done, and why.** The vertical phantom points (top and bottom) are placed at zero rather
than from vertical metrics, which only a program that measures vertically through them sees.
The `hdmx` and `VDMX` tables are not read: FreeType's advances for the corpus fonts that carry
`hdmx` equal the hinted ones, so there is no difference to reproduce, and `LTSH` only says at
which sizes a font's advances are linear. Hinted advances in layout are the caller's choice: a
glyph's hinted advance comes with its outline (`gfnt_face_hinted_outline()`), in 26.6 pixels,
and shaping keeps fractional advances so that measuring and painting stay one path.
The automatic hinter is §8.5.2. `CFF` and Type 1 outlines are hinted by their stems (§8.5.1).

**Speed.** A glyph takes about eleven microseconds from the program to its pixel outline on the
development machine (a 6,000-glyph font in seventy milliseconds at one size, output included),
because the programs are short and the interpreter has no decisions to make that a branch
predictor does not. A compiler for the bytecode would add a code generator to the
untrusted-input surface for a cost nobody pays: a context is made once per size and its glyphs
are hinted once, and a page of text hints each distinct glyph a single time.

### 8.5.1 CFF, CFF2 and Type 1 hinting

A `CFF`, `CFF2` or Type 1 face has no program. It declares **stems** (`hstem`, `hstemhm`, `hintmask` and, in
Type 1, `hstem`, `hstem3` and the hint-replacement `OtherSubr`) and **blue zones** (`BlueValues`, `OtherBlues`,
`BlueScale`, `BlueFuzz`) and leaves the fitting to the renderer. The same calls hint them as hint a TrueType face:
`gfnt_hint_context_create()` makes a context for the size and `gfnt_face_hinted_outline()` returns the outline in
26.6 pixels with an advance. A `CFF2` face is hinted at the location of the context: its stems and its Private
dictionary's blue values are blends, and both are taken there. `gfnt_face_glyph_hints()` is the underlying read: the stems,
the hint masks (as the point at which each takes effect) and the Private dictionary's parameters.

What is done is a specification of the behaviour of the engine every renderer people compare with uses for these
formats, recovered by experiment (the scripts under `tools/oracle` whose names begin `hint_cff`) and written in the 16.16
fixed-point arithmetic it reproduces. **Only y moves.** For a size, with `s` pixels a unit and a hint map built per hint mask
from the stems that mask turns on:

1. A stem edge in a blue zone **of its own side** (a bottom edge in a bottom zone, a top edge in a top zone) is *locked*
   to the zone's flat position: `round(flat * s + b)` for a top zone and `round(flat * s - b)` for a bottom one, with the
   outward bias `b = 0.6 * max(0, 1 - s / BlueScale)` never over half a pixel, so that overshoot is suppressed more at small
   sizes and not at all at `BlueScale` (39.6 ppem at the default). At and above that size an edge on the flat position is
   rounded and an overshoot edge keeps its overshoot, rounded outward with a bias of 0.2, except that an overshoot under
   `BlueShift` units is flattened and one of `BlueShift` or more is at least a pixel. `BlueScale` is itself limited to the
   reciprocal of the widest blue zone's width, so a font with a 114-unit descender zone stops suppressing overshoot at
   9 ppem and not at 45 (measured on TeX Gyre Schola Math). The stem's other edge follows at the stem's own width: stems
   are rigid.
2. A stem with no locked edge is placed from the locked edges alone, never from other free stems: a provisional shift
   (interpolated at its centre between the locked edges on either side; the nearest one's when one side only, with an
   implicit anchor at y = 0 when the locked edges are all above; none when there are none), then whichever of its two edges
   is strictly nearer a whole pixel is rounded to it, a tie going to the top. Free stems go bottom to top, and one that
   would end less than half a pixel from the edge below puts its bottom on the first whole pixel that clears it, or stays
   at its provisional position if that meets the edge above. **Stems whose scaled gap to the next is under three
   quarters of a pixel, before any fitting, are fitted together instead**: each puts its top or its bottom on a whole
   pixel (or stays where scaling puts it, at a cost of two pixels), and the positions chosen are those that move the
   stems least in total with no stem within half a pixel of the one below it (a dynamic programme over the run; a
   half pixel rounds up and a tie goes to the top, as for one stem). A ghost hint (-20, a top edge at `y`; -21, a bottom
   edge at `y + dy`) is one edge.
3. Every point is mapped through the map: linearly between edges, with the interval's scale a rounded division and the
   offset a rounded multiply, rigidly outside them; a point on an edge is on the edge's position exactly. The 26.6 result is
   the 16.16 value shifted right, not rounded. x is scaled and not moved.
4. The advance is the unhinted one rounded to a whole pixel. A contour's closing point is dropped if it equals the first
   *after* hinting, compared before the 26.6 truncation.
5. **An accented character** (`seac`, or `endchar` with four operands) is hinted *where its parts are drawn*: the base's
   stems and the accent's, the accent's moved by its offset, are one list, each part's hint masks name only its own stems,
   and the combined outline goes through rules 1-4 once. The accent's x is its own plus the scaled offset. A CFF emits the
   accent's contours before the base's and a Type 1 the base's first, as FreeType does; the unhinted outline keeps the
   base first in both. A charstring that draws or declares stems of its own before naming its parts, or whose parts
   together have more than 96 stems or 128 mask changes, is returned unfitted (`UNHINTED_NO_PROGRAM`).

**What it reproduces.** Compared point by point with FreeType (`make check-oracle-hint-cff`) on a sample of the corpus's
CFF fonts at 9, 12, 17, 32 and 48 ppem and its Type 1 programs at four sizes: 93.9% of 19,835 CFF glyphs and 94.7% of 13,656
Type 1 glyphs are identical to the 1/64 pixel, every advance is, and no x differs. The gate holds a floor just under those
figures and is seen to fail on an impossible one. Accented characters, which the corpus has none of, are checked on two generated fixtures (`cff-seac-hints.otf`, `type1-seac-hints.pfb`, six accented characters each with hinted parts) that the same gate requires to be identical to FreeType at five sizes. The constants (0.6, 0.2, the half-pixel gap) are fitted, not derived,
and say so here.

**What it does not match.** The TeX Gyre math fonts (whose Private dictionaries state a `BlueFuzz` of 0 and zones close together) differ from
FreeType on a larger share of their glyphs than any other fonts do, and so do glyphs whose hint masks change several times; a stem wholly below the baseline is placed by a fitted fade, the one rule here with no clean explanation.
`CFF2` hint data is read and blended at a location; on the one variable `CFF2` font in the corpus 92.6% of glyphs are identical at the default location and 92.1%, 84.5% and 84.0% at three others (`hint_cff_diff.py --coords`), so the blending is sound and the rules fit its heavier weights less well. These are the
exclusions: the comparison reports every glyph it does not match rather than skipping it.

### 8.5.2 The automatic hinter

`GFNT_HINT_MODE_AUTO` makes a context that fits an outline face (`glyf`, `CFF`, `CFF2`, Type 1) **from its shapes and
reads no program**, whatever the face declares. It is the light target of the reference engine: **y only**, x scaled and
not moved, the advance rounded to a whole pixel. It is a mode a caller asks for: a face with its own program or stems is
hinted by them by default, and a face with neither is returned unhinted unless this mode is asked for. The method was
recovered by experiment against FreeType's light automatic hinter (the scripts `tools/oracle/autohint_*.py`;
`autohint_edges_model.py` is the engine's prototype) and is done in FreeType's 26.6 and 16.16 integers so that the rounding
agrees:

1. **Blue zones**, once per face: for six zones (capital top and bottom, small f top, small top, small bottom, small
   descender) the extreme of each letter the zone is named for (`THEZOCQS`, `HEZLOCUS`, `fijkdbh`, `uvxzoesc`, `nrxzoesc`,
   `pqgjy`; in Greek the small top and small bottom are both `αεοσωιπτ`), flat or round. The extreme's **run** is the
   points at its height next to it along the contour, widened by each further point whose depth past the extreme is at
   most a twentieth of its horizontal distance from the run's first point, or 5/2048 em at any distance. The run is flat
   when its on-curve points span a fourteenth of an em (in whole units) or more, and otherwise round when it holds an
   off-curve point (a lone on-curve apex between lines is flat). The reference is the element at half the count of the
   flat extremes, the overshoot that of the round ones. The **standard width** is the thinnest horizontal stem of the
   script's standard letter, and the **widest standard stem** its widest. The standard letter is `o`, or `O` when the
   cmap has no `o` (a mapped `o` with no stems gives none); Greek's ο or Ο, Cyrillic's о or О, Georgian's ი or ე,
   Hebrew's ם, Arabic's ل, Armenian's ս. Each was read from FreeType (`autohint_standard_read.py`): a probe bar on feet
   in the script's range, which FreeType pairs with the bar only while the bar is within the widest standard stem, and
   the script's letters replaced in halving groups by thick rings until the one that moves that switch is found; the
   fallbacks by taking the first letter out of the cmap. The generated scripts' standard letters were read the same way
   (Sundanese's is its digit zero; Cypriot's 𐠅, Glagolitic's Ⱅ), except Syriac's, N'Ko's and Mandaic's, whose faces
   FreeType fits without snapping, so the switch cannot be seen.

   Those rules were read from FreeType's zones one letter at a time: every other letter of a zone redrawn as a box just
   inside the letter's extreme (keeping its other end, so that no other zone moves), FreeType's zone then says whether it
   read the letter flat or round, and a probe glyph at candidate heights, hinted at 8 to 48 px, pins the zone to one
   unit. Over the letters of ten faces in three scripts the rule gives FreeType's reading for 1134 of 1137; the
   thresholds come from probe letters varying one property at a time (an on-curve point after the run joins it at depths
   18, 20, 23, 28, 33 and 38 for distances 360 to 760 from the run's first point at 2048 per em, and before the run at 5,
   not 6, wherever the distance is under a hundred). Letters FreeType leaves out of a zone show the same way: `r` is in
   no x-height zone (DejaVu Sans's comes from `u` and `v` at 1120, not `r`'s arm at 1147). Georgian's four zones were read the same way
   (eight letters each: `აზმპსშძხ`, `ზმსქშჩწხ`, `გდევთიოღ`, `ევჟტუფქყ`), a letter replaced by a clean round box
   moving FreeType's overshoot only when it is a member. The three letters still read
   otherwise are Liberation Sans Bold's `j`, `y` and `у`, whose feet FreeType reads as round.
2. **Scale**, once per size: the x-height (the overshoot of the small-top zone) is rounded up from three eighths of a pixel
   and the y scale corrected to put it there, unless that moves the tallest zone by two pixels. A zone more than three
   quarters of a pixel tall is inactive; the overshoot of an active one is kept in steps of half a pixel. A zone that
   holds another zone of its side's reference (from its overshoot up to, not including, its reference) is never active:
   DejaVu Sans's Greek capital bottom, 0 down to -29, holds the small letters' bottom zone at -29, and FreeType fits the
   edges between them to the small zone from the size the overshoot reaches half a pixel (Greek at 28 to 48 px: 81.0 to
   94.8% of glyphs identical).
3. **Segments** are runs of points whose outgoing vectors are horizontal (within 14 to 1), round when they start or end
   off the curve unless their on-curve points span a fourteenth of an em (a serif stem's side running from its bracket's
   control point is flat). Each is linked across a stem to the opposite segment above or below that scores best: its
   overlap costs 6000/2048 em over the overlap, and its distance nothing up to the widest standard stem and, beyond it,
   the square of the excess in 1024ths of that stem over 3000; a pair scoring 32000 or more is no candidate (so a stem
   top 633 units above a bar, against a standard of 60, still lands on it as a serif, and 634 does not). With no
   standard stem, or while it is measured, the distance costs its font units. A bar on a long bottom with feet at its
   ends shows the rule: FreeType pairs the bottom with the bar, not the nearer feet, until the bar passes 75 units for
   feet 100 long, 83 for 50 and 67 for 200 (standard 60), the points where the excess's square equals the difference of
   the overlaps' costs; with the standard letter's strokes 60 and 90, or 60 and 120, at 114 and 152. A segment whose best
   is paired elsewhere is a **serif of that best's own partner** (feet under a bar on one bottom hang from the bar's top).
   **Edges** group the segments of one direction within a fifth of the standard
   width (at most a quarter pixel, that limit taken back to font units and the distance compared there, unrounded:
   C059's п has its bar's underside at 422 and its flags at 429, one edge, though at 11 px both 7 units and the limit
   round to 5/64), with the link or serif of their segments. An edge's position is its first segment's, and a contour's
   segments are counted from the one holding its first point when the contour starts inside a run (Liberation Sans a's
   bowl bottom at -20, across the first point, ahead of its tail's at -10).
4. **Fitting**: an edge near a zone (within a fortieth of an em) is aligned to its fitted position and its stem partner
   follows at its scaled width; the first remaining stem is the anchor and stems under a pixel and a half are centred on a
   pixel's middle (or a little off it; halfway between two, the upper, except that the anchor in x takes the lower: a stem 60
   units wide at 83/1000 em at 17 px, and Nimbus Sans l at 9), the rest placed from the anchor; a serif follows its base within 80/64 of it (46
   units at 28 px, 1.756 per unit, follows; 48 does not); what is left is interpolated between placed edges or snapped
   to half pixels.
5. **Points**: those on an edge take its position; the others between edges by their distance in font units; off-curve
   points, those in a straight run and those near the point before them, along their contour between the touched
   points, by their scaled positions. So is a corner between two diagonals whose vectors lie in one quadrant (neither
   coordinate changes sign there), however sharp: a serif bracket's corner turning 70 degrees. One where the contour
   turns back in x or y is placed between edges, however short a leg makes it (the arm junction of Liberation Sans К).
   Found by making one such point at a time weak or strong over ten faces and keeping what FreeType's y agreed with;
   the test it replaces, of how far the legs exceed their chord, matched 45 to 97 fewer glyphs in each script and target.
   It is not the whole rule: some nearly flat corners that turn back are weak in FreeType (the crotch of DejaVu Serif y,
   a join in DejaVu Sans Georgian ფ, corners in Nimbus Roman m and n) while others of the same shape are
   strong (the crotch of DejaVu Sans y); what separates them, which no local measure of the corner does, is open. Two points are near when their coordinates differ by less than 20/2048 em in all
   (|dx| + |dy|; FreeType skips the control point before Liberation Sans y's crotch at 19 units and not at 20), a run of
   near points counted from the point it starts at, and the same test decides which point a direction is taken to. A
   point near the one its run starts at has no vector of its own and takes that point's: a slab end whose corner is
   followed 4 to 8 units along the slab top by another point (at 1000 per em) is no segment, since the vector from that
   point, (4, -36) and up, is no vertical, while at 2 units it is and from 9 the point is not near (generated slabs at
   32 and 48 px, each end tried alone); a round tip reached through a chain of near points is no segment while the same
   tip run the other way is one (Nimbus Roman v).
6. **Marks**: for the letters FreeType lists (measured over the Latin, Greek and Cyrillic blocks: 459 code points with a
   mark above, a dot, an accent, a ring or a breathing, and 132 with one below), the contours wholly above (or below) the
   rest are moved, after the fitting, until a pixel lies between them: the dot of DejaVu Sans i at 9, 11 and 12 px. The
   same outline at an unlisted code point keeps its mark where the fitting put it. For 104 letters with something
   below the baseline that is no descender (a cedilla, an ogonek, a hook, the tail of Ц or Џ: measured the same way)
   the descender zone is not used at all, and an edge it would capture keeps its stem's place.

**What it reproduces.** Against FreeType (`make check-oracle-autohint`): the zones and scale in 578 of 578 heights (ten
faces, fifteen sizes to 64 ppem); a generated face of boxes and ellipses (`latin-boxes.ttf`) at eleven sizes point for
point; the Latin letters of ten faces at six sizes **97% of 2,946 glyphs exactly and 99% of points** (98% of Noto Sans's and Noto Sans Bold's Latin letters), every advance and
every x. **What it does not match:** the remaining letters (the letters with a tilde, whose mark FreeType adjusts another way;
Liberation Serif's round i dot; serif tips; points one 64th off where FreeType's interpolation rounds otherwise); the normal target's remaining glyphs (below); scripts with no zones of their own (the twenty in `src/hint/autofit_scripts.h` have zones generated from FreeType's answers for one Noto face each, which put a third to nine tenths of their points where FreeType's are - Lisu 96%, Ethiopic 72%, Sinhala 70%, Tamil 65%, Khmer 44%, Cherokee 35% - and almost no glyph exactly, because the interior of a complex letter is the part of the placement rules not reproduced; the rest, and every script not listed, are fitted with the Latin zones)
and are fitted with the Latin ones (Greek matches FreeType exactly on 88% of the default set's glyphs and Cyrillic on
95%; Hebrew, which has a top zone, the baseline and a descender zone and no x-height, on 99% of the three sans faces
that have it, and on none of a serif face whose letters end in hooks, whose top FreeType does not align the way it
does a sans face's; Arabic, which has a top zone for its tall letters, the baseline and a descender zone, on 64% of the two DejaVu faces' glyphs (its standard letter is lam, read from FreeType as the others were; the alef taken before is one vertical stroke, a 1556-unit "stem" in DejaVu Sans); Georgian, which has an x-height of its own, a tall zone, the baseline and a descender zone, on 88% of the two DejaVu faces' glyphs; a generated Greek, Hebrew, Arabic, Georgian and Armenian face point for point). Armenian, which has capitals, tall letters, small letters and descenders of its own, matches on 99% of the glyphs of two Noto and two DejaVu faces (71% before the pairing and width rules of the normal target below; its ս has a 492-unit link across the letter, and FreeType's widest standard stem there is 483 to 507) (a face with no Latin letters is where Latin zones fail it altogether: 0% before). The scene provider serves the mode
(`GSHSCENE_HINT_AUTO`, which does not read `gasp`, as the direct render does not).

**Both axes** (`GFNT_HINT_MODE_AUTO_XY`, FreeType's normal target, compared with `autohint_diff.py --target normal`): x is
fitted by the same steps on the outline turned a quarter, with no zones, the uncorrected scale and the thinnest vertical
stem of the standard letter as the standard width. In both axes a stem's width is snapped rather than kept: at least
56/64 px; the standard width when within 40/64 of it (and then at least 48/64); under three pixels the fraction kept below
10/64, made 10/64 below a half, 54/64 below 54/64 and kept above; from three pixels a whole number of pixels. A face whose
scaled standard width is under 40/64 is not snapped at all. From three pixels, when a top zone or the baseline moves a
stem's edge toward its other edge, the width is rounded as if the stem were shorter by (30 - ppem) / 20 of that move (all
of it at 10 px, none from 30); other bottom zones, such as the descender, pull less by no rule found yet and are left out.
A stem whose round edge is under 80/64 from its other is 64/64 instead of at least 56. In y a stem under three pixels
keeps its scaled width when a serif lands on one of its edges from above: the edge aligned from a zone's partner when a
zone places it (the bar of an L, whose stem top lands on the bar's top; feet taller than a bar on the baseline; feet
under a bar hanging from a top zone), and its lower edge when it is placed free. A free first stem is centred by the
width that keeps when its upper edge has such a serif (or is snapped), and is then given the width that keeps for its
lower edge, round by its upper; the stems after it are fitted as the centring. Each was isolated on probe bars on feet
and on bars whose ends are raised from below, on the baseline, under the capital zone and off the zones, at 20, 28 and
36 px; checking the zone's edge instead, or a serif from either side, or the lower edge of later stems, each costs the
normal target 1 to 16 points of glyphs in each script. A face with no standard stem keeps every width it has from
56/64 up and snaps none to the default 50/2048 em, by which it still decides whether to snap at all. In x a segment is an edge only from a pixel long, round or flat, whatever it pairs with. Its length is taken on the
scaled outline with the corrected y scale, and reaches halfway along the leg into its first point and halfway along the
leg out of its last: a serif's round end 26 units tall between legs of 12 and 13 (1000 per em) is an edge from 26 px,
and a flat side 40 tall above a diagonal 100 tall from 12 px. This was found on generated shapes that each vary one
thing. The segment's height, at every size from 8 to 40 px, switches where this length passes 64/64, and only with the
corrected scale. A leg on either side, 0 to 160 units tall, on-curve or not, moves the switch by half its height, and a
square corner by nothing. Moving the segment within the glyph has no effect, so the y fitting plays no part, and flat
and round segments switch alike. The same measure explains shapes that earlier rules could not: a D's counter side
whose legs grow with the bowl (an edge once the bowl is about two pixels tall, at any length of the side itself) and
the bevelled end of an arm. A serif segment under a pixel and a half by that measure is no edge either, unless it lies exactly on an edge another segment
starts (E's and r's arm ends of that size move with what is around them; a serif И's stem side joins the stem's edge),
and every point of an edge takes its position; every stem after the first is placed from the anchor, and then an m's stems are evened: with six x edges, or twelve (stems with feet), when the third stem's left side lies as far from the second's as that from the first's to under 8/64 px scaled, the third stem (and its feet) is moved so that the two gaps are equal (at 25 px, a gap 8/64 longer is not evened and 7/64 is; a seventh or eighth edge, and y, turn it off; with feet the stems' sides are measured, not the feet's). Before, a stem was placed from the last one when the two faced each other as one run, which caught most m's and also moved uneven ones: evening instead raised the normal target from 94.2 to 94.6% of Latin glyphs, 90.3 to 92.2 Greek and 91.5 to 94.9 Cyrillic (9 to 24 px); a serif edge
with a placed neighbour on one side only moves with it while it is at most a pixel and a half long by the same
measure, and otherwise, like a lone edge that is no serif, goes from the anchor in half pixels. With one x edge or none the outline is not moved and the advance is the scaled one, rounded (Liberation Sans Э,
whose round right side is its only x edge). Otherwise the outline is not moved, except
right by whole pixels when its leftmost edge moved left by half a pixel or more, and one pixel more when that edge began
right of the origin and ended left of it (or on it, when no point lies left of the edge: a y's arm keeps its tail's end
on the origin); the advance ends at the rightmost edge's
fitted position plus its scaled bearing, rounded, and a pixel further when that lands on or left of the edge and the
bearing was positive (open: a round right side such as Э's, where FreeType keeps no bearing). Each rule was found on probe shapes (`autohint_probe.py`) and kept only
where it costs no glyph of either target. It reproduces the generated faces at every size point for point, and of the
default set 92% of the Latin glyphs exactly (99% of advances), 82% of the Greek and 85% of the Cyrillic (95% and 97%
of advances); the serif faces are the lowest (Nimbus Roman about 80%). The pairing, serif and width rules above (step
3, the serif reach and the kept and round widths) brought that to 94% of the Latin glyphs, 90% of the Greek and 92% of
the Cyrillic at 9 to 24 px, and 92%, 90% and 90% at 28 to 48 px (from 89%, 84% and 77%). Open: the arch joins of r and n, where a stem side made of two pieces takes its edge from the other piece;
Z's short bar ends; the bowls FreeType keeps unsnapped in some faces (the u of DejaVu Sans Bold, not of DejaVu Sans);
serifs in x generally. The scene provider does not offer it yet: shape-scene's hinting seam has no value for it.

### 8.6 The one unhinted rounding

An unhinted glyph - mode `NONE`, a face with no TrueType outlines, a size `gasp` does not
grid-fit, and every glyph the hinter returns unhinted (`UNHINTED_NO_PROGRAM`,
`UNHINTED_PROGRAM_FAILED`) - is **decomposed in design units and each emitted point rounded
once** (story 14b of the shape family, D1; `src/scene/unhinted.c`): a point `(x, y)` in 26.6
of units becomes `(gshgeom_scale_26_6(x, S, 0), gshgeom_scale_26_6(y, S, 1))` in y-down
26.6 pixels for the 16.16 scale `S = gfnt_scale_for_ppem(upem, ppem)`, which is
`floor((s p S + 2^15) / 2^16)`: AD-6's `floor(x * 64 + 0.5)` in integers, half up in y down.
So `glyf`'s implied midpoints are taken exactly in design units and rounded once, and a tie
above the baseline or left of the origin goes towards the origin.

Until then the outline was scaled first (`gfnt_outline_scale`, ties away from zero in y up)
and decomposed after, its midpoints floored in pixels: the opposite order to a scene's general
route, which decomposes in design units, maps and rounds once. The two disagreed at every tie
and every implied midpoint, so a scene's fast tier could not equal its general route (AD-5),
and `gfnt_face_render_glyph` could not equal a one-glyph scene (AD-1). The committed
renderings moved where they met one (234 of 6,431, all at `glyf` implied midpoints: the
fixtures are 1,000-unit faces, which have no ties at the committed sizes), and
`tests/unit/test_unhinted.cpp` pins the rule at a 2,048-unit face's ties. The hinter's own
scaling (`gfnt_hint_mul_fix`, FreeType's) and `gfnt_outline_scale`'s meaning are unchanged:
a hinted glyph is the hinter's points. An unhinted outline now differs from FreeType's
`FT_LOAD_NO_HINTING` at ties and midpoints by one 26.6 unit; no oracle compares unhinted
outlines exactly (`hint_diff.py` skips them).

### 8.7 Glyphs through a scene

This library is the glyph path provider of `shape-scene` (story 14b of the shape family; AD-5,
CAP-10): `scene.h` binds a `GFNT_Face` to a scene's face resource, and a sink reaches the glyphs
through the float-free seam (`<ghoti.io/shape-scene/glyph_provider.h>`), never through a header of
this library (AD-2: `shape-scene` and `shape-cpu` do not depend on `font`).

- **Two objects.** A `GFNT_SceneFont` per face: the key (FNV-1a 64 of the bytes the face was
  loaded from, never zero), the names, the facts every instance shares and the provider's
  counters. A **binding** per face resource, that is per instance in a store: its coordinates
  and its hint contexts. The store retains the binding when it builds a face with it and releases
  it at the face's last release, which frees the cache; an intern of a face the store already
  holds keeps the first binding. Each binding holds a reference on its scene font, so the font
  may be destroyed before the scene; the `GFNT_Face` must outlive both.
- **The ops.** `face_info` is the upem, the axis count, the flags (`HINTING` for TrueType outlines
  with an `fpgm`, a `prep` or glyph programs per `maxp`; `COLOR` for `COLR` layers), the face's
  `max_ppem` (at most the seam's 4096), the glyph count and R1's identity: the family (name 16,
  else 1) and PostScript (name 6) names. `glyph_outline` is the outline at the instance walked in
  design units into `shape-geometry`'s fixed-point builder (6 fraction bits, y up): what a writer
  and a GPU sink keeping signed-distance or MSDF atlases take (R2). `glyph_device_path` is the
  fast tier: the hinter's points, moved by the origin's fraction and turned down, where the run
  asks for hinting, `gasp` grid-fits and the glyph's program runs; section 8.6's one rounding
  otherwise, which is the general route under the snapped map bit for bit (AD-5). Under
  `FONT_STRICT` a failing program is `REFUSED`. `glyph_box` is the control box in 26.6 units;
  `face_data` the loaded bytes. A request whose scale is not the seam's snapped scale for its
  ppem and the face's upem, or whose fraction, mode or version is out of range, is refused.
- **Hint contexts (D8).** A context runs `fpgm` and `prep` once per size; a binding keeps
  `GFNT_SCENE_HINT_CONTEXTS` (8) of them in a least-recently-used cache keyed by `(ppem, mode,
  version)`, under a cutil mutex. A context in use is never dropped; when all are in use a call
  makes its own and frees it. Contexts are made outside the lock.
- **AD-1.** `gfnt_face_render_glyph` uses the same rounding for every unhinted case and the
  hinter's points for a hinted one, so its coverage is a one-glyph scene's alpha: `testScene`
  checks it pixel for pixel in every mode, beside AD-5's gate over every committed outline
  fixture at 8 to 72 ppem and the origin fractions {0, 1, 16, 33, 63}.
- **Stroked text.** A stroke of a run needs nothing of this library but `glyph_outline`: the scene strokes the path it
  defines for the run (the glyphs' unhinted outlines, placed in the run's space, `gshscene_glyph_run_centerline`), so a
  stroke never calls `glyph_device_path`, never makes a hint context and is never refused for hinting, whatever the run's
  `hint_mode` says (`FONT_STRICT` included). The one visible consequence is that a hinted fill of the same run on a
  grid-aligned map at an integer ppem is grid-fitted and its stroke is centered on the unhinted outline, so the pair can be
  off by up to about half a pixel; hint mode `NONE` on the run asks for a registered pair. `COLR`, `CPAL` and the bitmap tables
  are not read by a stroke, and the face's `COLOR` flag has no effect: a color glyph the lowering of section 8.8 records is
  fills of one-glyph runs, and a stroke of one of those runs is a stroke of that layer's outline. `testScene` holds a
  strict-hinted run to the general route alone over every outline fixture (`GFNT_SceneStats` shows `general_calls` rising by
  the glyph count and `fast_calls` and `contexts_made` unchanged) and to the stroke of its path; `tools/scene-hash.c` folds
  the same stroke, at three sizes in three styles, into a hash of its own; `fuzz_scene` strokes the fuzzed glyph and requires
  the same pixels (option bit 5); `examples/font-stroke-text.c` outlines a line of text. Text is a dense stroke: the inner sides
  of its curves and counters overlap, so a pixel can hold more pieces of the outline than `shape-cpu`'s default
  `max_exact_fragments` (512), which refuses such a stroke whole (the TrueType fixtures at 16 ppem and width 1.5 do); these tests, the
  probe, the fuzzer and the example give the sink room (`GSHCPU_Limits`), and a stroke that stays blank would prove nothing, so each
  says how much it drew.
- **Float-free (AD-5).** `make check-float-free` preprocesses every installed header and the code
  from an outline to coverage or to a device path, and fails on a floating type; it is seen to
  fail on a planted `double`. One exemption is stated there: `shape.h`'s `float point_size`
  (tier 2, `trak`), which predates this and is recorded for a decision.

### 8.8 Color glyphs through a scene

Story 14c and color-paint story P4 of the shape family: `scene_color.h`, `src/scene/colr.c`. `shape-scene` has a
palette resource (a table of straight colors), a palette parameter on each list and version, a palette paint
naming an entry (its N14), gradients (G1 to G14), the blend modes (B1 to B14), a plane to fill where no outline
bounds a paint (PL1 to PL10), a clip of a rectangle in a run's design space and a group in a stated blend space;
this library supplies the palette and lowers all of `COLR` version 1 onto them, through the float-free calls of
`shape-scene`'s `fixed.h`, so the lowering names no floating type. The rules are numbered L1 to L13 and
`scene_color.h` and the tests cite them (L12 and L13, color-paint story P5, say what a refused glyph is given).

- **The palette.** `gfnt_scene_intern_palette()` interns a `CPAL` palette by its 8-bit entries; the scene
  turns each into `c / 255` in sRGB. A theme is another palette set on the list or the version, never another
  lowering. An entry the palette in force lacks is refused by every sink when it draws.
- **L1 The instance.** Every `Var*` number, `VarColorStop` offset and alpha and `VarClipBox` is read through the
  reader at the instance the face resource was interned at (`gfnt_scene_intern_face`'s coordinates; a face with
  none is the default instance), so the outline and the paint cannot disagree about where the font is. The
  lowering has no location argument of its own. The reader's numbers (font units, F2.14, `Fixed`) are passed on
  exactly; a `Var*` delta can be any size, so every product the lowering forms is checked and a number past the
  scene's fixed range is `ERR_LIMIT`, never a wrapped value.
- **The lowering.** `gfnt_scene_record_color_glyph()` records a glyph's version 1 graph where it has one, else
  its version 0 layers, into a list the caller supplies, every shape a one-glyph run of the face resource at the
  caller's size and origin (so the provider draws it, hinted where the run asks and the route allows). Version 0
  layers are fills of their entries (`0xFFFF` the foreground), as before, in the list's space (CPAL and COLRv0
  state no space). A version 1 glyph is, in order:
  - **L8 the glyph's group:** one isolated source-over group of opacity 1 whose blend space is sRGB primaries
    with a linear transfer (the sentence under L3 below), so the layers, composites and blends are done in linear
    light and the pop converts to the list's space; with the run's `space` field `GFNT_COLOR_SPACE_ENCODED`
    the group's transfer is sRGB, which is what Skia, and the browsers on it, draw;
  - **L5 the clip box:** where the base glyph has a `ClipList` box (read at L1's instance, font units), one clip of
    that rectangle in the glyph's design space, built exactly by `shape-geometry`'s fixed builder; it is a bound
    (L6). A `PaintColrGlyph` whose target has a box of its own pushes it too, under the transforms in force at
    that node (the box moves with them), around the target's graph. OpenType's text is silent on whether a
    referenced glyph's box applies (it says the referenced graph is "a continuation of the graph of which the
    PaintColrGlyph table is a part", and "any content drawn outside the clip box must not render" of the
    box); Skia, drawing Google's `clip_box_*` test glyphs (which reference `inset_clipped_radial_reflect`, a
    glyph with a box of its own, under a shade that marks the outer box), applies the referenced glyph's box, as
    the approved rule does, and the Skia comparison holds the lowering to it;
  - **the graph** (L2 to L7 below).

  Layers (`PaintColrLayers`) lower their paints in order; the transforms (`PaintTransform`, `PaintTranslate`, the
  four scales, the two rotations, the two skews, each in its `Var` form too) are design-map ops: F2.14 scales at
  14 fraction bits, angles in half turns at 15, `Fixed` at 16, centers carried to the op's bits.
- **L4 What fills a glyph.** A `PaintGlyph` whose child reaches a solid or a gradient through transforms only is
  one fill of the glyph's run. The fill's design map is the transforms above and including the `PaintGlyph`; a
  gradient's own map is the transforms between the `PaintGlyph` and the gradient (they move the paint, not the
  outline: "both visible elements ... are affected by the rotation, but only the gradient is affected by the
  mirroring"). Any other child puts a clip of the glyph around it (a bound).
- **L2 Gradients.** `PaintLinearGradient`, `PaintRadialGradient` and `PaintSweepGradient` each become one gradient
  resource of `shape-scene` (equal gradients one handle): kind and extend one to one with `COLR` (an unrecognised
  extend is pad: "applications should use EXTEND_PAD by default"), linear `x0 y0 x1 y1 x2 y2` with the rotation
  point `p2`, radial `x0 y0 r0 x1 y1 r1`, sweep `cx cy` and the angles. A sweep's stored angles are biased: "add
  1.0 and multiply by 180° to retrieve counter-clockwise degrees", so the half turns passed on are the stored
  F2.14 plus 16384. Each color stop is its offset (F2.14, not clamped, any order; the store sorts stably) and a
  palette paint of its entry (`0xFFFF` the foreground) with the stop's alpha clamped to `[0, 1]`.
- **L3 The space.** OpenType, `CPAL`, "Interpolation of colors": "For gradient color values in the COLR table,
  interpolation must be computed using linear-light values (i.e., after applying the inverse sRGB transfer
  function)." and "For both the COLR and SVG tables, interpolation must be done with alpha pre-multiplied into
  each linearized R, G and B component." `COLR`, `PaintComposite`: "While color values obtained from the CPAL
  table are represented in sRGB using the non-linear transfer function defined in the sRGB specification, the
  compositing and blending calculations are done after applying the inverse transfer function to derive
  linear-light RGB values." So a gradient is interpolated in sRGB primaries, linear transfer, premultiplied, and
  the glyph composites in the same space (L8); `GFNT_COLOR_SPACE_ENCODED` selects the encoded values and
  straight interpolation instead, which every shipping renderer draws and the Skia gate runs in.
- **L6 A paint no glyph bounds.** A solid or gradient that is not directly under a `PaintGlyph` through transforms
  is unbounded ("PaintSolid ... PaintSweepGradient ... are inherently unbounded"): it fills what the clips in
  force allow, a fill of shape-scene's plane under them, with the transforms above the innermost bound (a
  glyph's clip, or the box) as the fill's map and the ones below it as a gradient's own. With no bound in force
  the glyph is refused `GFNT_COLOR_REFUSED_UNBOUNDED` ("If no clip box is defined for a color glyph, however,
  applications must confirm that the color glyph definition is bounded, and must not render the color glyph if
  the defining graph is not bounded"); the lowering never guesses an extent the font did not state.
- **L7 Composites.** `PaintComposite` is a group of the backdrop with a group of the mode around the source,
  as before; modes 0 to 12 map through the scene's operator numbering (source-over is the scene's 0), modes 13 to
  27 are the scene's blend modes by identity, and anything else is clear: "If an unrecognized value is
  encountered, COMPOSITE_CLEAR must be used."
- **L10 Refused per glyph, with a reason:** `GFNT_COLOR_REFUSED_UNBOUNDED`, `GFNT_COLOR_REFUSED_NO_RECORD` (a
  `PaintColrGlyph` naming a glyph with no record) and `GFNT_COLOR_REFUSED_WALK_LIMIT` (a graph past the walk's depth
  or node bound: a glyph that names itself, which OpenType forbids; the bound itself, `max_paint_depth` and the node
  budget, is unchanged, so a hostile font still cannot make the call allocate without bound). The three are the
  codes `COLR` has in shape-scene's placeholder registry (source 1; `report.h`). **L11:** the list is truncated
  back to its count on any refusal or failure, so it holds the whole glyph or none of it, and the resources the
  glyph interned are released with it.
- **L12 What a refusal is given (`GFNT_ColorRun::refusal_policy`).** A glyph the lowering cannot express was, until
  now, reported in this library's result struct and nowhere else, so an application that rendered the list and read
  only the render report never learned the glyph was missing. A refusal is therefore recorded, as shape-scene's
  placeholder item (a unit that draws nothing, that the planning pass reports for every sink, and that fails a strict
  render when it is `REFUSED`), under the run's policy. **`PLACEHOLDER` (0, the default):** one placeholder, source
  `COLR`, code the refusal's, not approximated; the call returns `GFNT_OK`, `GFNT_ColorLowering::outcome` is
  `GFNT_COLOR_OUTCOME_PLACEHOLDER` and `refusal` says why. **`FALLBACK` (1, opt in):** the placeholder marked
  approximated and, right after it with the same layer and depth, one fill of the base glyph's own outline in the
  foreground paint at alpha 1 and no design map, so the glyph draws as a monochrome one and the report says
  `APPROXIMATED` (which never fails a render); the outcome is `GFNT_COLOR_OUTCOME_FALLBACK`. A base glyph with no
  outline (an empty `glyf` entry, a charstring with no points, one the library cannot read) is given the `REFUSED`
  placeholder alone: the report never says a glyph is drawn when nothing is. **`NONE` (2):** the refusal is the
  call's answer as before, `GFNT_ERR_UNSUPPORTED` with the reason and nothing recorded, for an application that
  supplies its own substitute, such as a bitmap strike. What stays an error, with the list as it was, is every
  failure of the call and not of the glyph: `ERR_OOM`, a list or store limit, `ERR_CORRUPT` (a table that is
  damaged is not turned into a quiet gap) and `ERR_INVALID`. **L13 The placeholder's box**, for an application that
  draws its own stand-in, is in the font's design units under no design map, placed at the run's origin and size as the
  design-space clip is, and is the first of: the glyph's `ClipList` box at the face resource's instance; the glyph's
  color extents (`gfnt_glyph_extents`, the box layout places marks by, which is a version 1 glyph's clip box or what
  its graph draws, and the outline's box for the rest); the base glyph's outline control box; none (a placeholder with
  no box is reported all the same). A source that cannot say is passed over; only a failure to allocate fails the call.
- **Checked against fontTools.** `make check-oracle-colr-scene` lowers every color glyph of the color fixtures
  and the image's color fonts (17 real fonts: Google's COLR version 1 test glyphs, three producers' samples,
  Twemoji, Noto Color Emoji, Bungee) and compares, glyph by glyph and item by item, against a second statement
  of L1 to L11 over fontTools' decompilation with fontTools' own transforms (`getTransform()`) and its own
  item variation store, in the standard's space and the encoded one at the default instance and at three
  instances of every variable font (two binary fractions of the axis range and a corner, exact in integers) and
  a fourth that is not a binary fraction, where a value may differ by one unit at a rounding tie (counted, not
  failed). Every gradient is compared by kind, extend, space, premultiplied flag, geometry, map and every stop.
  `make check-colr-mutations` plants defects in the lowering, each refused by the unit tests or by that
  comparison.

---

## 9. Shaping

### 9.1 The engine

An OpenType Layout engine: `GDEF` (glyph classes, mark attachment classes,
mark glyph sets, ligature carets, and its item variation store), `GSUB`
lookup types 1-8 (single, multiple, alternate, ligature, contextual, chaining
contextual, extension, reverse chaining single), `GPOS` lookup types 1-9
(single and pair adjustment with `ValueRecord`s and device/variation tables,
cursive attachment, mark-to-base, mark-to-ligature, mark-to-mark, contextual,
chaining, extension), coverage formats 1-2, class definitions 1-2, the
script/language-system/feature/lookup hierarchy, `FeatureVariations` for
variable fonts, and `BASE` for baseline alignment across scripts. `JSTF` is
parsed and exposed for the justifier (§10.6) and otherwise unused.

The applier walks a `GFNT_Buffer` of glyph infos - glyph id, cluster, mask,
the shaper's per-glyph scratch - applying the selected lookups in the order the
font's `LookupList` gives, with §6.2's nesting and per-position budgets.

### 9.2 The pipeline and the script shapers

`unicode` supplies the itemisation (script runs with `Script_Extensions`,
bidi levels) and the properties; the shaping pipeline for one run is:

1. **Normalise** for the font: NFD, then recompose where the font has the
   composite and decompose where it has the parts, per `cmap` - the
   HarfBuzz approach, because a font's coverage is the only correct
   normalisation target.
2. **Map** codepoints to glyphs through `cmap`, variation selectors first.
3. **Script-specific preprocessing**: the shaper vtable's `preprocess` -
   Arabic joining classes to `init`/`medi`/`fina`/`isol` masks; Indic
   syllable analysis and reordering; Thai/Lao mark handling; Hangul jamo
   composition; the Universal Shaping Engine's cluster model for everything
   else complex.
4. **`GSUB`** with the default features for the script plus the caller's.
5. **Script-specific postprocessing** (Indic final reordering, Arabic
   fallback shaping when the font has no `GSUB`).
6. **`GPOS`**; then `kern` if there was no `GPOS` kerning (§9.4).
7. **Fallback mark positioning** when the font has no mark features, from
   `unicode`'s combining classes and the glyph bounds - because Latin text
   with a stray combining mark should not render the mark on top of the
   base.

The shapers are a vtable per script, `GFNT_Shaper { preprocess, features,
postprocess }`, with a default shaper for every script not listed. **Complex
shapers land one at a time and are declared** (§18): a script with no shaper
uses the default and reports so in the run; there is no half-implemented Indic
shaper that silently produces wrong output.

### 9.3 `GFNT_ShapedRun` and the cluster map

The output of shaping one run: parallel arrays of glyph id, `x_advance`,
`y_advance`, `x_offset`, `y_offset` in 26.6 at the requested scale, **the
cluster of every glyph** (the byte offset in the source text of the cluster
it belongs to), the face that answered each glyph (§10.5), flags (unsafe to
break before, unsafe to concatenate, per HarfBuzz's definitions), and the
script, direction and language the run was shaped with.

Cluster semantics follow HarfBuzz's *monotone graphemes* level by default:
clusters are non-decreasing in logical order, a grapheme cluster is never
split across clusters, and a ligature merges the clusters of its components.
This is the level a text editor and an accessibility tree need. The other
levels are options. M6 is why the cluster array is not optional.

Shaping takes a `GFNT_Scale` (x and y, `F16Dot16` units per font unit) so that
a caller wanting unscaled advances (PDF's 1000/em widths) passes the identity
at `unitsPerEm` and a caller wanting pixels passes `ppem * 64 / upem`.

### 9.4 Kerning

`GPOS` pair adjustment is kerning. The `kern` table is consulted only when the
font has no `GPOS` `kern` feature for the script, never in addition (M16), and
its format 2 (class-based) is read as well as format 0, and so is format 3 (a matrix of
byte classes, behind either header; a glyph past its class arrays is in class 0, which kerns like any other). An Apple
subtable with the variation bit (0x2000) is not applied, as in HarfBuzz.

**Format 1, the state machine**, is read too, behind either header: a byte class per glyph, a
state array of entry numbers, and transitions that name the next state by the byte offset of its
row. A transition may push the glyph (a stack of eight), may leave the glyph for the next
transition (`dont advance`, bounded by the shaper's operation budget) and may name a list of
values, which go to the glyphs on the stack from the top until one has its low bit set. The
details are HarfBuzz's, found by experiment and held to it by `kerx_random_diff.py --table kern
--apple` over random machines: the value goes to a glyph's advance and its offset alike; a list
that the subtable's end cuts short for the glyphs on the stack applies nothing; a machine run
over a text that is all out of bounds does not make its end-of-text transition; the budget is
shared by the machines of one table. A cross-stream machine writes across the line (`y` in a
horizontal run, `x` in a vertical one, where only machines marked vertical run at all) and then
hangs every glyph from the one before it, replacing the hanging a pair subtable gave. A table
with a state machine in it is Apple's as far as marks go: none has its advance taken away.
These two follow the table and not the `kern` feature, which turns off only the horizontal
machine and the pair formats. **A known difference:** a machine that loops on a glyph without
advancing until the operation budget is spent, in a table with several such machines, spends it a
step differently from HarfBuzz in about 1 string in 5,000 of the random machines built to do
that (`--dont 0.4` and higher); no real font does it.

### 9.5 Language

Shaping takes a BCP 47 tag. The vendored **OpenType language-system registry**
(the specification's table of ~500 tags, with the ISO 639 mappings) resolves
it to an OpenType script and language system, which selects `locl` and the
language-specific feature set - the mechanism behind M19. An unresolved tag
falls back to the script's default language system and the run says so.
`likelySubtags`, which would resolve `zh` to `zh-Hans`, is CLDR and is not
here; the caller supplies a full tag or accepts the default.

### 9.5.1 Capitals and positions, and their synthetic forms

`GFNT_ShapeOptions::caps` and `::position` are CSS Fonts 4's `font-variant-caps`
(6.5) and `font-variant-position` (6.4), and the shaper, not its caller, decides
what stands in for a feature the face lacks, so that every caller (the paragraph
layout here, a vector library that sets its own text) falls back the same way.
For each kind of letter a value turns into small capitals, the face's feature is
used when the feature list of the run's script has it; petite capitals fall back
to small ones and unicase to small capitals of the uppercase letters, as 6.5
says; and what is left becomes a *synthetic* small capital, unless
`forbid_synthesis` says no (`font-synthesis-small-caps: none`, which leaves the
letter as it is). A synthetic small capital is the letter's full uppercase
mapping in the language's tailoring (the mapping `text-transform` uses, from
`unicode`; the OpenType language `TRK `/`AZE ` is Turkic, `LTH ` Lithuanian),
shaped as a stretch of its own and drawn at the face's x-height over its cap
height (0.7 when `OS/2` gives neither). Caseless characters are never
synthesized, and a mark goes with the letter before it. A run that asks for a
position takes the face's `sups` or `subs` when the feature changes the glyph of
every visible character; otherwise every glyph of the run is synthetic: drawn at
0.82 of the size up to 20 CSS pixels and two thirds from 45 (in between on the
line joining them; 6.4 asks that small text be reduced less), and moved up 0.34
em or down 0.20 em. The section fixes none of these numbers. Firefox was measured
to draw small capitals at 0.8 and Chromium at 0.7 whatever the face, and Firefox's
sub- and superscripts are the curve above (Chromium synthesizes none).

A synthetic glyph carries `GFNT_SYNTHETIC_SMALL_CAP` or
`GFNT_SYNTHETIC_POSITION` in `GFNT_ShapedGlyph::synthetic`, its advance and
offsets already scaled (and a position's shift in its offset), and the run gives
the scales (`small_caps_scale`, `position_scale`, 2.14): the caller draws the
glyph's outline at that fraction of the size.

`GFNT_ShapeOptions::combine_upright` shapes a run as CSS Writing Modes 4's
`text-combine-upright` composition: left to right whatever the direction, with
capitals and positions as asked, and no wider than one em. A composition that is
wider takes the face's width variants (`hwid` for two characters, `twid` for
three, `qwid` for four or more) when the feature changes every visible
character's glyph, as the module requires of OpenType implementations, and what
is still wider is compressed: `GFNT_ShapedRun::combine_scale` is the horizontal
scale, already applied to the advances and offsets. Placing the em square in the
line is the caller's.

### 9.6 What is built

The engine of 9.1 and the default shaper of 9.2, in `src/layout_tables/` and
`src/shape/`, behind `shape.h`'s `gfnt_face_shape()`; and the `kern` table of 9.4,
used only where `GPOS` has no `kern` feature for the script and language system.
Everything is read in place, like `STAT`: a lookup is an offset into the table,
and a read past the table sets a flag that turns the run into
`GFNT_ERR_CORRUPT` with the table and the offset.

What the plan does with a feature, and in what order lookups run, is HarfBuzz's:
the default features of its default shaper (`rvrn` first, then `ccmp`, `locl`,
`mark`, `mkmk`, `rlig`, `calt`, `clig`, `curs`, `dist`, `kern`, `liga`, `rclt`, and
`ltra`/`ltrm` or `rtla`/`rtlm`), the caller's features merged over them (a later
global request overrides, a ranged one keeps the default for the rest), every
lookup run once over the whole run in index order. A glyph carries a mask with one
bit per boolean feature and enough bits for an alternate's number. A nested
lookup's positions follow the run as it grows or shrinks, the rule 9.1 names, and
a run may not outgrow sixty-four times its text (never under 16,384 glyphs).

**Normalisation** is HarfBuzz's, not UAX #15's: a precomposed character the font
maps is kept, one it lacks is taken apart, a base and a mark the font has a
composite for are joined, marks sort by a *modified* combining class that puts
Hebrew, Arabic, Thai and Tibetan marks where their scripts want them, a space the
font lacks becomes its space glyph sized as a fraction of the em, and a run read
against its script's direction is turned round a grapheme at a time so each mark
stays behind its base. The data is `unicode`'s (the font's third dependency). A
font with no `GPOS` has its marks **positioned by the shaper**, from the base's
box and the mark's combining class (`fallback.c`).

A run is shaped by **a shaper chosen from its script** (`shaper.c`): the default,
the Arabic one for the scripts that join (joining forms from a state machine over
each letter's joining type, run one feature at a time in the specification's
order, with Unicode's presentation forms standing in for a font that has none),
and Hebrew's (letters and points composed into the presentation forms an old font
expects, and a `GPOS` believed only if it names the Hebrew script). A shaper
supplies features and *pauses* between stages, a normalisation mode and hooks, the
masks that say which glyphs a feature reaches, and what to do with marks
(`plan.h`).

The shapers of 9.2 are all built: Arabic and the scripts that join like it, Hebrew,
Thai and Lao, Hangul, the Indic scripts, Khmer, Myanmar and the Universal Shaping
Engine's scripts, and vertical text (including its `VVAR` origin and advance at a
location). Apple's `morx`/`mort`, `kerx` and `trak` are applied as HarfBuzz applies
them. Departures from 9.2, each stated rather than approximated: no `GFNT_Scale`
(positions are in font units), anchors by contour point read their stated
coordinates, and a device table for a pixel size is read only when the caller gives
`ppem`. The oracle (§14) is `hb-shape`, and `tools/oracle/hb_diff.py` names a few
characters in nine scripts that are sorted differently as a known gap and holds the
rest to the glyph, the cluster, the advance and the offset.

### 9.7 Behaviour followed from HarfBuzz with no reason found

Some rules are here only because HarfBuzz 10.2.0 does them, found by shaping the same
text in both and comparing; no specification or published discussion gives a reason, and
a later HarfBuzz may change any of them. Each has a test that names the case.

- **Marks are sorted only if the text has a mark after its first character.** A precomposed
  character that decomposes to several marks (Hebrew U+FB2C is shin, dagesh, shin dot) is
  left in the decomposition's order when no mark follows the first character, and sorted
  with the rest when one does, so U+FB2C alone and typed shin, dagesh, shin dot come out in
  different orders, and a mark written *before* the letter does not count.
- **The Arabic fallback never joins a shadda to a kasratan.** A font with no layout
  tables is given the shadda-with-vowel forms from its `cmap`, for the fatha, damma,
  kasra and dammatan but not U+FC5F. The Unicode mailing list (February 2022, "Wrong
  sequence for Arabic ligature marks") discusses only that these characters'
  decompositions put the vowel before the shadda, which holds for all five and does not
  single out U+FC5F. Nothing found says it is deliberate; it may be an oversight.
- **Arabic U+08CA, 08CB and 08CD to 08CF are modifier marks** and go ahead of the other
  marks; U+08CC is not and sorts as an ordinary mark.
- **A Gurmukhi vowel sign II after a bindu after a virama** gets a dotted circle, though
  the same sign after a bindu with no virama does not.

---

## 10. Layout

Text layout is in this library: the paragraph, and the mechanisms that let a
line be shared with something that is not text. A constraint-based layout
system needs **min-content and max-content** widths from every piece of text,
both of which require break analysis over shaped runs, so either this library
exposes them or the GUI toolkit grows a second shaper. And the cluster map does
not survive a line boundary someone else drew; that is why inline objects,
per-line constraints and ruby are here as well (decided 2026-10-13, §17). The
rule is that this library owns what can be computed from text, styles, faces and
geometry the caller passes in, so that a program with no GUI can use it; what
needs a widget tree, a window, markup or the CSS cascade is the caller's.

### 10.1 What is here and what is `cjelly`'s

| # | Thing | Where |
| --- | --- | --- |
| 1 | Shaping | `font` shaping - implemented, including the script shapers (§9.6) |
| 2 | Run measurement: advance sum, ink extents | `font` shaping and layout |
| 3 | Itemisation: by script, direction, style span, and by which face has the glyph | `font` layout, implemented with a caller-supplied fallback provider (§10.8) |
| 4 | Break opportunities: UAX #14 lines, UAX #29 graphemes and words | `unicode`, applied here |
| 5 | Paragraph layout: wrap, stack, justify, align, truncate, tabs | `font` layout; see §10.8 |
| 6 | Inline layout: inline objects, per-line constraints (flow around boxes), ruby and emphasis tracks | `font` returns text and geometry; application-specific painting remains with the caller. Resolved text-decoration geometry is available through the paragraph decoration API. |
| 6a | List markers, and what an inline object contains and how it is painted | `cjelly` |
| 7 | Box model: margins, padding, where a float sits, flex, grid, constraints | `cjelly` (its Task 3.1); a float's band reaches `font` as a per-line constraint |

### 10.2 The promises

- **Two boxes, always.** The *typographic* box (line count × line height,
  width from advances) answers "how much room do I reserve"; the *ink* box
  (the union of positioned glyph bounds) answers "which pixels get touched".
  They differ for nearly every string. Both are returned, both are named.
- **Measurement without rasterisation.** Layout never touches the scan
  converter. Ink bounds come from outline bounds and strike metrics.
- **Measure and paint are one code path** (M5): the positions layout hands
  the painter are the positions it measured with, in 26.6, and any rounding
  is a `GFNT_AdvanceRounding` policy applied in layout so the painter sees
  rounded positions.
- **Shape once, break many.** A `GFNT_ShapedRun` outlives the line breaker; a
  paragraph re-broken at a new width re-uses its runs and re-shapes only
  where a break fell inside a cluster that the `unsafe_to_break` flag says
  cannot be split - the HarfBuzz protocol, which is what makes window resizing
  smooth.

### 10.3 Line metrics

`GFNT_LineMetrics`:

```c
typedef enum {
  GFNT_LINE_METRICS_DEFAULT = 0, /* OS/2 typo metrics if fsSelection bit 7,
                                    else hhea; the font's own request      */
  GFNT_LINE_METRICS_HHEA,
  GFNT_LINE_METRICS_TYPO,        /* OS/2 sTypoAscender/Descender/LineGap    */
  GFNT_LINE_METRICS_WIN          /* OS/2 usWinAscent/usWinDescent, gap 0    */
} GFNT_LineMetrics;
```

M4. The zero value is the one the font asked for, which is the only default
that is not "whichever platform was written first". A paragraph with runs from
several faces takes the maximum ascent and descent across them per line,
which is CSS's rule and the one users expect.

### 10.4 The paragraph

`GFNT_Paragraph` is built from UTF-8 text plus a list of style spans (face,
size, variation, features, language, letter-spacing) and paragraph properties
(base direction or `AUTO`, alignment, justification, tab stops, line-break
tailoring per `unicode`'s `GUNI_LineBreakTailoring`, the `GUNI_BreakProvider`
for `SA` scripts, a hyphenation provider). It is itemised and shaped once.
`gfnt_paragraph_layout(width)` produces `GFNT_Line`s - each a list of
positioned run slices with its own metrics, both boxes, and its logical range.
`gfnt_paragraph_min_content()` and `_max_content()` answer the constraint
system without producing lines.

Justification widens spaces and ideograph gaps, or lengthens Arabic words by
kashida (§10.8), with `JSTF` as a later option; alignment is
start/end/left/right/center with bidi-aware start/end; truncation is an
ellipsis string shaped in the paragraph's own style; tabs are stops or a default
interval.

**The surface at a glance.** Where each capability is described, and what holds it.
Every option is zero-valid, and a zeroed value is the behaviour the library had before
the option was added (`make check-layout-unit-snapshot` compares the unit layouts
field by field with their recorded baseline).

| Capability | API (`layout.h`) | Held to |
| --- | --- | --- |
| Lines, bidi, fallback, ink box, hit testing | `gfnt_paragraph_create()`, `_layout()`, `_min_content()`, `_max_content()`, `gfnt_layout_hit_test()`, `_caret()`, `_range_rects()` | ICU, HarfBuzz, fontTools (`check-oracle-layout`) |
| Vertical writing modes | `writing_mode`, `text_orientation` | Chromium, Pango (`check-oracle-css`, `-pango`, `-orientation`) |
| Line height, baseline shift, strut | `GFNT_TextStyle.line_height`, `vertical_align`, `GFNT_ParagraphOptions.strut` | Chromium (`check-layout-l1`) |
| Inline objects | a one-character U+FFFC span with `GFNT_InlineObject` | Chromium, Pango, Firefox (`check-layout-l2`) |
| Flow around boxes | `gfnt_paragraph_layout_flow()`, `GFNT_LineConstraint`, `GFNT_Exclusions` | Chromium (`check-layout-l3`, `check-oracle-flow`) |
| Columns | `gfnt_paragraph_layout_columns()` | Chromium (`check-layout-l3b`) |
| Ruby and emphasis marks | `GFNT_ParagraphOptions.annotations`, `GFNT_Annotation` | Chromium, Firefox (`check-layout-l4`) |
| Decoration geometry | `gfnt_paragraph_decoration_layout()` | Chromium (`check-oracle-css`) |
| Text properties | `white_space`, `word_break`, `overflow_wrap`, `line_break`, `text_align_last`, `text_wrap_style`, `text_autospace`, `text_spacing_trim`, `GFNT_TextStyle.word_spacing`, `text_transform` | Chromium and Firefox (`check-oracle-css`) |
| Justification, kashida | `justify`, `space_share`, `justify_last` | Chromium; the Chromium patch's screenshots (`check-oracle-kashida`) |
| Japanese phrase breaking | `GFNT_WORD_BREAK_AUTO_PHRASE`, `content_language` | Chromium, with a first-party model (`check-phrase-model`) |

### 10.5 Itemisation and fallback

A paragraph is split by style span, then by script (`unicode`'s script runs,
with `Common` and `Inherited` merged into their neighbours), then by bidi level
(`unicode`'s UAX #9), then by **face**: for each glyph the span's face cannot
map, the `GFNT_FontProvider` (`shape.h`) is asked for one that can, given the
codepoint, script, language and the span's first face (whose style a fallback
matches), and the run is split at face boundaries. The
provider is a vtable the caller supplies; discovery, when it exists, ships one over a `GFNT_FontSet`
(§11), and a caller with its own policy supplies its own. **Every glyph records
its face**, and a run whose face is not the span's is flagged - M8 - so that
"why did that glyph look wrong" has an answer.

### 10.6 Hit testing

Both directions, which is what the cluster map is for: a logical byte range to
a **list** of rectangles (several, once bidi puts one logical range in two
visual places); and a point to a byte offset plus a caret affinity (which side
of a direction boundary the caret belongs on). Caret positions inside a
ligature use `GDEF`'s ligature caret list when the font has one and even
division when it does not.

### 10.8 What is built

`layout.h`, tier 3 over the shaper. `gfnt_paragraph_create()` decodes the UTF-8
(an ill-formed sequence is one U+FFFD), runs UAX #9 over it once, and cuts it
into items at span edges, script edges (`guni_script_items`) and level
changes; each item is shaped with its span's face list by
`gfnt_faces_shape()`. The result is kept as *units* - the glyphs of one cluster
with the code points they stand for, in logical order, already scaled to 26.6 -
so `gfnt_paragraph_layout(width)` is a pass over units and never calls the
shaper again. It breaks greedily at the UAX #14 opportunities (`unicode`'s
`guni_break_all_codepoints`) and at newline characters; a stretch with no
opportunity overflows. Trailing spaces hang: they are placed, and not counted in
the line's width. Each line's units are cut into slices of one face and one
level, ordered by rule L2, and placed; the trailing spaces take the paragraph's
level (rule L1). Alignment is start/end/left/right/centre; a line wider than its
box overflows toward the end side. A line's ascent and descent are the greatest
of its faces' (per-span metrics policy), its height adds the greatest line gap,
split half above and half below the glyphs. Every placed glyph carries its byte
offset in the text, the pen position and the draw position. Each run records
which face of the span's list shaped it, and flags a fallback face (M8).

**Line-height and baseline alignment (L1).** `GFNT_TextStyle.line_height` is
zero-default `normal` (the legacy metrics path), a nonnegative 16.16 multiple
of the style's font size, or a nonnegative 26.6 pixel length. Explicit
values form a per-run inline box centered around its baseline; half-leading is
split above and below, including negative half-leading when the requested
height is below the face metrics. The half is rounded toward zero to whole
pixels to match Chromium; any remaining leading stays below the box. `vertical_align` selects baseline, sub, super,
signed length, signed percentage of that style's computed line-height,
text-top, text-bottom, middle, top or bottom. Positive lengths and percentages
raise horizontal text. The line box is the union of shifted inline boxes;
top/bottom runs align to the final line-box edges. `GFNT_ParagraphOptions.strut`
is off by default. When enabled, the first span's style (the root style)
contributes its inline box to every line, including empty lines. In vertical
writing the same shifts affect the cross axis and line thickness. This API takes
resolved values and does not parse CSS or perform cascade. Sub/super and
font-relative alignment follow Chromium measurements for the bundled oracle
font; other fonts may differ because those offsets are not fully specified by
CSS 2.1.

`gfnt_paragraph_min_content()` is the widest unbreakable stretch and
`_max_content()` the widest line when only newlines break; no line of any layout
is wider than the larger of the width and the min-content, or than the max. Hit
testing is built from the *boxes* of a line, one per grapheme in visual order:
`gfnt_layout_hit_test()` gives the nearer edge of the character under a point as
a byte offset with an affinity, `gfnt_layout_caret()` returns the point for an
offset and affinity (a soft break and a direction boundary each have two places
for one offset), and `gfnt_layout_range_rects()` gives the selection rectangles,
merging those that touch, so right-to-left text inside left-to-right gives
several. A cluster of several graphemes (a ligature) is divided at the font's
`GDEF` carets when it lists one fewer than the graphemes, and evenly otherwise.
A newline is not a box, so nothing lands after one.

**Inline objects (L2).** A span may carry `GFNT_TextStyle.inline_object` only
when it covers exactly one U+FFFC. The descriptor is caller-owned for the life
of the paragraph and supplies an along-line advance, ascent, descent, alignment,
optional break opportunities, and a caller identity. Layout treats the marker
as one unbreakable unit and emits one `GFNT_GLYPH_NONE` placed glyph in a run
with a NULL face; `GFNT_LineRun.object` returns the identity. The object's
pixels are caller-painted and do not contribute to `GFNT_Layout.ink`. Its
advance participates in wrapping, content sizing and selection geometry. A
marker without a descriptor keeps the ordinary character path. Negative
dimensions, an invalid alignment, or a descriptor on any other span range is
rejected when the paragraph is created. Descriptor storage and identity remain
owned by the caller and must outlive the paragraph and layouts.

**Per-line flow constraints (L3).** `gfnt_paragraph_layout_flow()` asks a caller
for one along-line band at each line's block position. It first asks with a
zero height, breaks and measures the line, then asks again with that height;
when the band changes it rebreaks until the band is stable or the bounded
callback budget returns `GFNT_ERR_LIMIT`. A later `next_top` lets a caller move
an unbreakable stretch below an exclusion; with no later band the stretch
overflows to guarantee progress. Each line retains its own start and width for
alignment, justification, boxes and hit testing. A whole-width callback keeps
the legacy geometry. `text_indent` and `hanging_indent` adjust the first line or
the later lines, and `tabs_from_container` chooses the tab-stop origin. Negative
band starts are allowed, widths are nonnegative, and the band end must fit the
26.6 coordinate range. The callback owns its geometry and remains independent
of any GUI or markup system.

`GFNT_Exclusions` supplies a ready callback context for one-sided rectangular,
circular and polygonal exclusions. Its caller-owned array describes paragraph
coordinates, nonnegative margins and whether text stays to the left or right;
polygon points and the array must remain alive during layout. The band is the
intersection across the complete line height, and `next_top` moves an
unbreakable line past the active exclusions. Polygon margins conservatively
expand the clipped horizontal extent. The arithmetic is exact integer arithmetic,
the same on every target and with nothing from libm (the shape family's AD-22): a
circle's edge at a line is the ceiling of an integer square root (computed with
no division and no float), and a polygon edge's crossing of a scan line is the
floor and the ceiling of a rational whose numerator is under 2^64, taken by an
unsigned division. Until the change that made it so, the code used `long double`
(a 64-bit mantissa on x87, 113 bits on aarch64 Linux, 53 on MSVC) and `sqrtl`,
`floorl` and `ceill`; every answer on x86-64 was unchanged by the move (the 59
boundary cases of `tests/exclusion_cases.h` and 400,000 random ones were
compared), and a boundary that a `long double` of 53 bits could round the other
way is now exact.

When several active exclusions narrow a band, `next_top` is the nearest block
edge at which the returned band can change; layout asks again there and can
continue clearing until the line fits.

`gfnt_paragraph_layout_columns()` lays out one multicol row. It uses complete
line boxes as break points, applies the CSS initial `orphans` and `widows`
values of two, and defaults to balanced filling (`column-fill: balance`);
`GFNT_COLUMN_FILL_AUTO` fills the supplied columns in order. A line taller
than an empty column overflows by default to guarantee progress, as CSS
Fragmentation requires when no lower break point can make progress. Callers
may select `GFNT_COLUMN_OVERFLOW_ERROR` to reject an over-tall line only when
that line would be placed. If a break cannot satisfy both configured orphan
and widow counts, the layout preserves the orphan count and lets the widow
count yield, matching Chromium's 3/1 split for four lines with `orphans: 3` and
`widows: 2`. The result identifies each column's line range and
the byte offset where any remaining text can resume. A `max_lines` paragraph
is accepted unless layout actually truncates it; a truncated paragraph cannot
provide an unambiguous continuation offset.
In vertical writing, fragment columns progress down the inline axis. Each
fragment restarts its block-axis line positions at the right edge for
`vertical-rl` or at the left edge for `vertical-lr`. Horizontal RTL changes
the direction in which columns advance across x; vertical writing keeps column
advancement down y and uses the writing mode to place each fragment's lines.
The L3b Chromium oracle checks forced line positions in both vertical modes,
including the block-axis reset at each fragment boundary. Its balance cases
include unequal 10px and 30px lines and a discriminating 40/10/10/10px case.
The latter requires a 1/3 partition (40px and 30px column extents), distinguishing
minimax balancing from a 2/2 split by line count.

Justification (`GFNT_ALIGN_JUSTIFY`) widens the spaces of a line, sharing the
slack out in whole 1/64 pixels; a line that ends a paragraph or a newline, a
truncated one, one with no space but a hanging one, and every line of an
unbounded layout are start-aligned instead. Truncation is `max_lines` plus an
`ellipsis` string (at most 8 characters, copied): when text is left over past the
last line, or that line overflows a bounded width, units are dropped from its
end until the mark, shaped in the style of the text it follows with that span's
first face, fits; with no string the lines are only counted. The mark is a
`GFNT_LineRun` with `ellipsis` set, stands for no bytes and is not a box for hit
testing.

**Annotation tracks (L4, implemented subset).** `GFNT_ParagraphOptions.annotations` accepts
UTF-8 byte ranges for ruby text and emphasis marks. Ruby text is shaped once in
its own style, can keep its base range indivisible with `group_break`, and is
placed against the rendered line. Over/under tracks contribute to line metrics and
emit `GFNT_LineAnnotation` runs and boxes in the paragraph coordinate frame.
Nested descriptors are copied and emitted recursively, including on breakable
ruby. When a breakable ruby range crosses lines, annotation text is split at
UTF-8 codepoint boundaries in proportion to each line fragment's base codepoint
count; a fragment assigned zero reading codepoints has no ruby track. Nested
ranges are clipped to the fragment and a nested ruby whose reading text maps to
no codepoints on that fragment is also omitted. A point hit on a
top-level track maps to an edge of its base range; range rectangles cover selected
base text and exclude annotation text, matching DOM Range selection geometry.
Preset emphasis marks
are emitted per eligible cluster, with defaults selected from each cluster's
script and writing mode. A cluster is eligible as CSS Text Decoration 4's
`text-emphasis-style` says (`gfnt_emphasis_marks_unit`, public so that a caller
that draws its own marks decides the same way): not a separator on its own,
not punctuation that does not NFKD-normalize to one of the symbols the section
lists, not a control, format or unassigned character.
`merge=true` concatenates consecutive adjacent ruby siblings when both records
request merging, have no children, and have identical style, position, alignment,
overhang, and group-breaking descriptors. Inter-character positioning is supported only for
vertical writing, on the right side of the base. AUTO overhang placement uses
only adjacent plain units that remain on the rendered line. It is clamped to
the line box when the track fits; an over-wide track stays attached to its
visual neighbor and may overflow the line box, matching Chromium. When a plain
following unit fits on that same line, its presence allows the corresponding
reserved ruby advance to be reclaimed during breaking; otherwise the full
annotation advance remains reserved. Tabs include ruby reservation in their
position-dependent stop advance.
In vertical writing, `over` ruby is on the right and `under` ruby is on the left
in both `vertical-rl` and `vertical-lr`, following CSS Ruby. A base can carry
several tracks on either side; tracks on each side stack outward in descriptor
order.

Letter-spacing (`GFNT_TextStyle.letter_spacing`) is added to the advance of the
last glyph of every cluster, in reading order, before any line is broken, so it
counts in the widths; ligatures are not switched off, as CSS does.
Word-spacing (`GFNT_TextStyle.word_spacing`) adds a signed amount after each
U+0020 space before line breaking; it affects wrapping and content-size
measurements. Chromium's oracle shows U+3000 ideographic spaces are not affected.
The CSS oracle covers positive and negative values, wrapping and vertical writing.
A tab advances to the next multiple of `tab_width`
from the start of its line (0 means
eight spaces of the first span's first face); stops restart on each line, a tab
is a break opportunity, and `min_content` measures from the start of the
unbreakable stretch, which is an approximation. A `GFNT_FontProvider` is asked
once per character of an item that none of the span's faces maps (spaces and
controls excepted) and a face it returns is appended to that item's list, so the
run is flagged as a fallback and the item is split at face boundaries by the
fallback shaping already there. The **ink box** (`GFNT_Line.ink`,
`GFNT_Layout.ink`) is the union of the main-text and annotation glyphs' exact outline bounds
(`gfnt_outline_bounds`) at their placed positions, read once per glyph when the
paragraph is made and never by rasterising; a glyph with no outline (a space, a
bitmap strike) has none.

**Hyphenation.** `GFNT_ParagraphOptions::hyphens` is CSS's `hyphens`: by default (`MANUAL`) a soft
hyphen (U+00AD) is a place a line may break and a line that does break there ends in a hyphen; `NONE`
makes it no place at all; `AUTO` adds the points a caller's `GFNT_Hyphenator` names in each word of
two or more letters (a stretch of letters and marks inside one span, with that span's language),
asked once when the paragraph is made. The hyphen is U+2010 if the span's first face maps it and
U+002D if not, set in that face and level; it is a run of its own (`GFNT_LineRun::hyphen`) that
stands for no text, as the ellipsis does, and it counts in the line's width: of the places a line
could end, the last whose text and hyphen fit is taken, and when none does the first (the
overflow is the least). `min_content` ends a stretch at a point with its hyphen on it. A last line
cut by `max_lines` shows the ellipsis and no hyphen. The library carries no hyphenation data
(§10.7); the tests use a callback that names offsets.

**Vertical text** (`GFNT_ParagraphOptions::writing_mode` and `text_orientation`, CSS Writing
Modes). The coordinates stay
physical: lines are columns that stack from the right (`VERTICAL_RL`, `SIDEWAYS_RL`) or the left
(`VERTICAL_LR`), the room given to `gfnt_paragraph_layout()` is a height, and a line reports its
`box`, where its text begins (`offset`) and how long it is (`extent`). Each run says how its
glyphs sit (`GFNT_Orientation`): upright runs are shaped top to bottom, on the font's vertical
advances and vertical forms (`vert`), and a glyph is centred on the column's axis by the shaper's
own vertical origin; turned runs are shaped as a row, take horizontal advances, and have their
glyphs drawn turned a quarter clockwise about the placed origin, the alphabetic baseline lying
half of (ascent - descent) before the axis so the em box is centred on it. `MIXED` orients each
character by UAX #50 (`Tr` upright only when the face has a vertical form for it; `MIXED_PANGO` instead
turns every `Tr` character and the few others Pango sets differently, 0 disagreements with Pango 1.56 over the
54,174 non-mark BMP characters alone and between ideographs, `make check-oracle-orientation`) and lets marks,
joiners and variation selectors follow their base; a run is a stretch of one script, one bidi level
and one orientation. A column is as thick as its thickest box, every box being centred on the same
axis. `SIDEWAYS_LR` (text reads upward, columns stack from the left, glyphs turned the other way)
is `SIDEWAYS_RL` turned half a turn about the paragraph box, and hit testing turns the point back.
Breaking, hanging, tabs, truncation and the bidirectional algorithm are the horizontal rules along
the other axis. Soft hyphens follow Chromium (measured, `make check-oracle-css`): the hyphen a line
ends in is upright on its vertical advance in a `vertical-rl` or `vertical-lr` column with orientation
mixed or upright, and turned otherwise; and after an ideograph a soft hyphen is invisible and no place
to break (`GFNT_HYPHENS_MANUAL_PANGO`: a place to break, as Pango has it, and the hyphen turned with
the text). A caret is a horizontal bar, and a range's rectangles are
as thick as the text they cover (its ascent and descent, as a DOM Range's are), not the column. `make check-oracle-css` holds the layout to Chromium (the `chrome` image,
CSS Writing Modes): the rectangle of every character in 218 cases (5,957 characters), and the ink
of 124 glyphs in 14 cases read from screenshots, agree to 0.05 and 1.6 pixels; a wrong orientation
or direction fails both.

**Held to Pango too** (`make check-oracle-pango`, the pinned `pango` image): with
`GFNT_ORIENT_MIXED_PANGO` and `GFNT_HYPHENS_MANUAL_PANGO` the line each character lies on and where
along it, in rows and in columns, for wrapping, mixed orientation, digits, punctuation, soft hyphens
(Latin and ideographic) and newlines: 127 characters in 13 cases, 0 differences; Chromium's rules
against Pango's differ in 2 of them.

**Justification** (`GFNT_ParagraphOptions::justify`, CSS `text-justify`): `AUTO` (the default) widens
the spaces of a line and the gaps next to ideographs, `INTER_WORD` the spaces only, `INTER_CHARACTER`
every gap, `NONE` nothing. `AUTO` is Chromium's rule, measured on a font made for the purpose: a space
is one opportunity, whatever stands beside it; the gap after an ideograph, kana, bopomofo, CJK
symbol or punctuation, or full- or half-width form is one, and so is the gap before one that follows
something other than a space; there is none after the last character of the line; the slack is shared
equally. Hangul, the em dash and the ellipsis are not ideographs here (as in Chromium), and the
katakana phonetic extensions and Yi are not either. The space a gap adds goes *before* the glyph
of the character it is attributed to when that is the character after the gap, so the placed glyph
and the character's rectangle both include it (`PlacedGlyph::advance` is then the gap, the advance
and the gap after). The same rule holds along a column. In a right-to-left paragraph holding
left-to-right runs of mixed Latin, spaces and ideographs Chromium fills some lines short and counts
one more opportunity on others, so it is no reference there; this library fills the line.

**Kashida** (`GFNT_JUSTIFY_KASHIDA`) lengthens the stroke inside Arabic-script words instead of
widening the gaps between them. No released engine does it (Chromium 154 has no
`text-justify: kashida`; Pango 1.56 widens only the spaces), so the model is the unmerged Chromium
patch (CL 7957320) as its published page describes it, and the IE6 connection-priority scheme that
patch follows. One place per word, chosen from Unicode's joining data (`kashida.c`): an author's
own tatweel; after a seen or sad; before a final letter, by class (heh and dal, then alef, tah,
lam, kaf and gaf, then waw, ain, qaf and feh, then any other); before a medial beh followed by a
reh or yeh; and last, before any medial letter. "Final" is last in a joined group, not in the
word. Ties go to the place nearest the word's end; a lam-alef and the lam-lam-heh of Allah are
never cut.

The word is reshaped, locally, as the patch does. A place is a candidate if shaping the units
of the word around it (the whole word, or eight units either side) with a tatweel in it and
without gives, without, the paragraph's own glyphs and, with, a tatweel the face has and some
growth. When a line is justified each place on it is shaped with as many tatweels as fit
(Amiri draws a run of up to seven as one longer glyph and longer ones as a flat glyph of its
own, so one probed glyph repeated would be wrong, and the letters beside the stroke take the
forms the font gives them there: a jeem before an alef is not the jeem before a tatweel), and
those glyphs replace the paragraph's for the units they cover. A face with no tatweel, a place
inside a ligature the font makes of two letters, and a place whose units the probe cannot
reproduce fall to the next best place; a word with none is left to its spaces. A line's slack is
divided by `space_share`: that part to the spaces, the rest equally to the words that have a
place, each stroke as many whole tatweels as fit (at most 128, never shortened: a flat stroke
would hide the overlap, Amiri's does not) with what a word cannot use carried to the next, and
whatever the strokes cannot take left to the spaces; if the line has none it falls short by less
than a tatweel, as the patch's own screenshots do. A stroke's glyphs carry the cluster of the
letter before them, so hit testing and carets land on it. Not done: vertical text (set as
inter-word), a face the shaper proves cannot take a tatweel (Nastaliq; the probe skips what it
can see), line breaks chosen with the stretch in mind, and the font's own `JSTF` preferences,
which the patch does not read either. `make check-oracle-kashida` holds all this to the
screenshots of the patch's published page (23 words and phrases in Amiri, and the three
`text-kashida-space` settings), which agree to within one tatweel at every stroke.

Nested ruby survives fragmentation with its containing ruby text. Ruby text is
currently divided among line fragments by code-point proportions; CSS Ruby
recommends proportional balancing but permits user-agent choice. The Chromium
oracle compares nested track cross-axis placement and size; for the outer nested
track it also compares inline center. The nested child inline geometry is not
compared: Chromium lays it out inside an outer `rt` box expanded to the base width,
while this API reports paragraph-frame coordinates for the shaped child track.
For wrapped ruby it compares base-fragment inline start and advance, and reading
fragment inline center plus cross-axis placement and size. Reading-fragment width
is not compared because Chromium distributes the reading over the allocated base
track while this API reports its shaped glyph advance. These comparisons use a
1.5px tolerance. For AUTO overhang, the oracle compares the annotation box to
1.5px and checks that both the library and Chromium pull the following text
toward the ruby; CSS leaves the amount of overhang to the user agent, so the
amount is not compared. A constrained-width case also compares the line-break
decision: AUTO reclaims reserved ruby advance so the first following ideograph
stays on the base line, while `none` wraps it. Chromium checks count and inline
placement for fixtures using filled circle, shape-omitted default, dot, open
circle, double circle, triangle, open sesame and literal-string emphasis marks
in horizontal, vertical-rl and vertical-lr writing; that geometry comparison
does not infer the emitted mark shape from ink. The unit test checks the API's
default glyph choice for Latin and vertical CJK text. The filled-circle control compares both
axes within 8px horizontally and 12px vertically; the style matrix compares
inline placement because browser ink bounds and font-glyph boxes have different
cross-axis metrics. Firefox checks the same emphasis-style matrix and reports a
style as unsupported when its CSS support probe fails. Double-sided ruby and
vertical annotation sides are checked in Chromium and Firefox; Chromium supplies
comparable track geometry, while the Firefox screenshot oracle checks that the
tracks remain separate on the correct sides. Both pinned browser oracles report `ruby-merge` and
`ruby-position:inter-character` unsupported, so those behaviors are covered by
library unit tests rather than browser comparison.

**CSS oracle gaps are explicit.** The pinned oracle set is Chromium 154 and
Firefox 153.4; it does not include Safari/WebKit. The browser oracles cannot
currently verify `ruby-merge` or `ruby-position: inter-character`, because both
pinned engines report those values unsupported. Safari supports the latter, but
we have no pinned Safari runner, so this implementation's inter-character
geometry is unit-tested only. No browser comparison currently covers CSS ruby
annotation selection geometry inside nested `rt` boxes, the browser-dependent
width of wrapped ruby readings, or the exact amount of `ruby-overhang: auto`;
those are either compared only through the narrower measurements above or
explicitly excluded. These limits identify missing oracle evidence.

`text-align-last` now has an explicit paragraph option and six Chromium 154
cases for start, end, left, right, center and justify; all six agree in the
218-case CSS matrix. Chromium also checks `line-break: anywhere` breaking
before closing punctuation and its precedence over `word-break: keep-all`, and compares
`line-break: strict` and `loose` for small-kana wrapping. `overflow-wrap:
anywhere` and `break-word` now have
emergency grapheme-boundary wrapping at shaped-unit boundaries. Chromium
checks their line geometry and intrinsic min-content width; only `anywhere`
reduces that width. The cases cover Latin text whose emergency boundaries
coincide with shaped-unit boundaries. Breaks inside an indivisible shaping
cluster or ligature are not currently compared and remain a known gap.
`word-break: break-all`, `break-word`, and `keep-all` are also covered: Chromium checks
break-all geometry and min-content width, Korean and CJK keep-all line boundaries,
and CJK `break-word` geometry and intrinsic width. The legacy `word-break: break-word` value is implemented as
`normal` plus `overflow-wrap: anywhere`, including min-content sizing; Chromium
checks its geometry and intrinsic width even with `overflow-wrap: break-word`
specified. Japanese `auto-phrase` uses a first-party, oracle-trained boundary
model. Its authored corpus and the observed Chromium break choices are in
`tools/layout/phrase_corpus_ja.json` and
`tools/layout/phrase_observations_ja.json`; the generated weights are in
`src/layout/phrase_model_ja.h`. The feature extractor uses local character
context, line-start context, available line width, and broad Unicode character
classes. The training corpus contains no copied phrase lists, source, or model
weights. Regenerate observations with
`python3 tools/oracle/oracle_run.py chrome -- python3 tools/layout/collect_phrase_oracle.py`,
then regenerate the checked-in weights with
`python3 tools/layout/train_phrase_model.py`. `make check-phrase-model` checks
that the generated header is reproducible.

The model matches all 22 existing Japanese CSS geometry cases in pinned
Chromium 154. On a separate authored set of 20 sentences at 10 widths, exact
line-break layouts match in 107 of 200 comparisons. The model therefore has
measured coverage; across all held-out break endpoints its precision is 0.892,
recall is 0.908, and F1 is 0.900. It is not claimed to match arbitrary
Japanese text.
These held-out results remain a known quality gap; expand the corpus and
improve generalization before treating Japanese `auto-phrase` as complete.
The content language is an explicit
`GFNT_ContentLanguage` on each text style; when it is unspecified, normal
breaking is used. Chromium 154 compares 23 Japanese cases across narrow and
wide widths, including punctuation, halfwidth kana, voiced kana, fullwidth
Latin and mixed Latin/digit text. The mixed-script cases compare line membership
only: in this fixture Chromium reports a 31.8px advance for the digit `3`, while
the library's character range reports 30px, so comparing inline geometry would
conflate line breaking with the separate range-advance discrepancy. The
Japanese patterns are maintained as first-party source and introduce no
third-party phrase model data. Other languages do not yet have phrase rules and
therefore use normal line breaking; the pinned Firefox rejects `auto-phrase`.
`white-space: pre` prohibits soft wraps while preserving explicit breaks and spaces.
The added `break-spaces` value preserves each space, includes line-end spaces in line and intrinsic
widths, and allows a break after each preserved space; Chromium compares line geometry and
min-content width for both. `normal` and `nowrap` collapse whitespace sequences and segment breaks;
`normal` also removes a segment break between ideographs. `pre-line` collapses spaces while
preserving segment breaks. Chromium compares repeated spaces across a span boundary, tabs, LF/CRLF
segment breaks, Latin and ideographic segment breaks, `nowrap` overflow, `pre-line` empty lines,
min-content widths and vertical layout. The CRLF `pre-line` case compares which line each visible
character occupies; it does not compare the carriage return's zero-width range rectangle. A CSS
Text spec case for `text-align-last: justify` on a
forced-break `pre` line is unit-tested, because Chromium 154 leaves those
preserved-space lines start-aligned instead of justifying them. `pre-wrap`
remains the default. Source-preserving `text-transform` implements
`capitalize`, `uppercase`, and `lowercase` with full Unicode mappings and an
explicit case-tailoring option. The browser differential covers those three
values; expansion and contextual mappings are covered by unit cases because
the oracle font lacks the required glyphs. `full-width` and `full-size-kana`
now use Unicode compatibility mappings and the CSS Text full-size Kana mapping
table, and can combine with the case modes. Unit cases verify representative
Latin and Kana mappings. Firefox compares full-width, combined case/full-width,
and full-size-kana inline positions and range sizes using the shared fixture
font, which has the needed glyphs. Firefox's Range boxes have a 5px line-box
offset for this fixture, so the comparison excludes that vertical coordinate;
inline positions, advances and range-box sizes agree. Chromium does not support
these values, so its unchanged text is not used as an oracle for them.
`GFNT_TEXT_WRAP_BALANCE` implements CSS `text-wrap-style: balance` for
static-width paragraphs. It preserves the greedy line count for groups of up to
ten resulting lines, balances each forced-break group independently, and uses
the ordinary greedy breaker for longer groups.
The Ghoti `pretty` policy uses the same bounded optimizer;
`avoid-short-last-line` is a separate final-line adjustment: if the last line
uses less than one third of its available measure, the breaker moves the
smallest trailing word sequence from the previous line that reaches the
threshold while both lines still fit. Moves are considered only after
whitespace break opportunities; if there is no whitespace boundary or no move
that fits, the greedy breaks remain. That one-third threshold is Ghoti's
deterministic user-agent policy. These two
styles therefore have documented Ghoti behavior even though CSS leaves their
optimization details to the user agent. The adjustment preserves the greedy
line count and never moves text across a forced break. Static-width balancing
and last-line adjustment include position-dependent tab stops, ruby-reserved
advance and AUTO ruby overhang, autospace, and text-spacing trims when scoring
candidate lines. Callback-constrained flow supports the same balance and
pretty policies. Its callback contract requires repeat-safe output for identical
arguments and allows hypothetical ranges and heights to be queried in any
order. The flow planner retains the greedy line count within each forced-break
group and commits a candidate only when it preserves the next group's block
position. It searches groups of at most ten lines under a bounded candidate
budget; longer groups, exhausted searches, and groups without a better valid
candidate retain their greedy breaks. `avoid-short-last-line` also considers
whitespace moves in callback-constrained flow and commits only when the moved
lines fit and the following group keeps its original block position. Candidate
callback errors or invalid bands make that candidate unavailable; errors from
the initial committed greedy layout still fail the layout. Unit cases cover
short text, unbounded width, each added value, line counts, forced-break groups,
tabs, annotations, callback-provided bands, clear-position retries, and bounded
speculative callback work for `avoid-short-last-line`.
The Chromium oracle compares balance geometry at multiple measures and for
different paragraph lengths, and checks CSS parse support for all values. It
does not claim a geometry match for `pretty`, whose optimization
is user-agent-defined. Chromium 154 accepts `pretty`; its geometry is reported
as non-comparable. Chromium 154 rejects `avoid-short-last-line`; the oracle
reports that fact and checks local validity without presenting it as a browser
match. The forced-break group case is also unit-tested because Chromium 154
does not balance a later group after a forced break in the corresponding
probe.
`GFNT_TEXT_WRAP_STABLE` uses the ordinary greedy breaker, which already makes
each break without considering later lines; Chromium compares that equivalence
in the CSS matrix.
`text-autospace` implements the spec-default `normal` (ideograph-alpha plus
ideograph-numeric) and `no-autospace`, with spacing at direct same-line
boundaries and in intrinsic sizing. Chromium 154 compares normal, disabled,
both boundary directions, numeric boundaries, and suppression by a space or
fullwidth Latin. `ideograph-alpha` and `ideograph-numeric` are available as
options too, but Chromium 154 rejects those keywords, so those individual
modes currently have no browser differential. The CSS `punctuation`, `insert`,
and `replace` keywords are not implemented; the pinned browser does not expose
them as accepted values. `math-auto` remains unimplemented because its CSS
behavior depends on MathML operator context not represented in this text layout
API. `text-spacing-trim` exposes Chromium's accepted values `normal`, `space-all`,
`space-first`, and `trim-start`. The implementation applies the CSS Text 4
adjacent-punctuation rules, half-ideographic trimming, line-start policies,
line-end fit behavior, and intrinsic sizing. Unit cases cover adjacent opening
and closing marks, `space-all`, paragraph and forced-break starts, soft-wrap
starts under `space-first`, a closing mark that is reduced only when it
otherwise cannot fit, and Japanese fullwidth colon classification. Japanese
fullwidth colons and semicolons use the spec's middle-dot convention; its
fullwidth comma and full stop use the closing-punctuation convention. The
Chromium CSS probe confirms the accepted and computed property values. Its
`vertical-text.ttf` fixture includes same-shape `halt` and
`vhal` alternates, but Chromium currently produces the same geometry for
`normal`/`trim-start` as for `space-all` in the trim-sensitive cases. The probe
checks that no-op against explicit baselines and labels those measurements
inconclusive; it does not count them as browser matches. Firefox 153.4 rejects
all tested `text-spacing-trim` values.
`trim-both` and `trim-all` are not exposed by either pinned browser and are not
implemented. Full CSS comparison remains an explicit gap until a pinned browser
and a fixture font can expose the spacing behavior.

Adding `text_spacing_trim` changes the public `GFNT_ParagraphOptions` layout.
The package, SONAME and symbol namespace therefore move to ABI major 7; callers
must rebuild against the matching `ghoti.io-font-0` headers and library.

Resolved decoration geometry is implemented for underline, overline and
line-through, including byte-range selection and glyph-ink gaps. The caller
supplies the resolved offset and thickness and paints the returned rectangles;
CSS cascade, decoration style/color, font-derived offset/thickness and text
decoration propagation are outside this API. A pinned Chromium comparison
covers horizontal underlines with `text-decoration-skip-ink: none`, `auto` and
`all` for the bundled fixture font. The `auto` result is browser-specific and
the library currently follows this pinned Chromium behavior. Unit tests cover
overline, line-through and selected ranges, but browser comparisons do not yet
cover those lines, vertical writing, multiple decorated inline boxes, or
line-edge behavior. Those remain explicit oracle coverage gaps.

Chromium and Firefox 153.4 reject the tested `hanging-punctuation` values, so
those behaviors currently lack a pinned browser oracle. Shaping-facing CSS such as
`font-optical-sizing`, `font-variant-caps`, `font-size-adjust` and
`text-combine-upright`, plus `initial-letter`, also remains outside the current
oracle matrix. Each should be added only with named CSS cases and an explicit
comparison boundary. Optimal (Knuth–Plass) line breaking has no CSS browser
behavior to match, so it is documented separately from this list.

### 10.7 Deliberately not here

Hyphenation data (the `GFNT_Hyphenator` seam is built), dictionary word breaking
for the `SA` scripts (a caller-supplied `unicode` break provider is supported),
Knuth-Plass optimal breaking, and the behaviours below are not built. Inline
objects, flow, columns, ruby, emphasis marks, decoration geometry and vertical
writing modes are built and described in §10.8; this is what is left.

- **Flow.** Lines split into several segments by a box in the middle (there is
  no browser that does it, so no oracle); the built-in `GFNT_Exclusions` helper
  in vertical writing modes (a vertical paragraph takes a custom
  `GFNT_LineBandFn`); exclusions that leave text on both sides.
- **Ruby.** The subset `GFNT_Annotation` documents. Not built: `ruby-position:
  alternate`; `ruby-merge: auto` beyond the boolean `merge`; and no browser
  oracle for `ruby-merge`, for `inter-character`, or for the exact amount of
  `ruby-overhang: auto` (§10.8). The library takes ruby as data and parses no
  `<ruby>` markup.
- **Decorations.** The caller supplies the offset and thickness; deriving them from
  the face (`post` underline position, `OS/2` strikeout) is not done, nor are
  decoration style, colour or propagation across inline boxes.
- **Line breaking and spacing.** An optimal (Knuth–Plass) `text-wrap-style`;
  `text-autospace` `punctuation`, `insert`, `replace` and `math-auto`; `text-spacing-trim` `trim-both` and `trim-all`;
  `hanging-punctuation` (neither pinned browser accepts it).
- **Properties that touch shaping or the style:** `font-optical-sizing`,
  `font-variant-caps` synthesis, `font-size-adjust`, `text-combine-upright`,
  `unicode-bidi` at span level (the Unicode bidi control characters in the text go to UAX #9 with it, but no test pins their effect on layout),
  `initial-letter`, and synthetic bold and oblique.
- **Kashida** in vertical text, and the `JSTF` table.

---

## 11. Discovery and fallback

The list is built, and so are matching and the fallback provider. The only part that touches the operating system, kept to one file per
platform. `GFNT_FontSet` is built by scanning directories - the caller's list,
or the platform's conventional ones: `$XDG_DATA_HOME/fonts`,
`$XDG_DATA_DIRS/fonts`,
`~/.local/share/fonts`, `~/.fonts`, `/usr/share/fonts` and its `X11` bitmap
trees with their `fonts.dir`/`fonts.alias` on Linux; `%WINDIR%\Fonts` and the
per-user fonts directory on Windows; the three `Library/Fonts` on macOS - and
reading each file's `name` and `OS/2` (or its BDF/PCF properties) into a
record: family, style, weight, width, slant, the Unicode ranges it claims, the
format, the path and index. The set is an object the caller owns and can
serialise, so that a scan of 2,000 files happens once: `gfnt_fontset_serialize()` writes every
field of every record and alias (the skips say what one walk could not read, and are not kept)
in a versioned, little-endian form that ends in a checksum, and `gfnt_fontset_deserialize()` reads
it back trusting nothing - lengths against the bytes left, strings with a NUL in them, flags and
enumerations out of range, trailing bytes, another version and a checksum that does not match are
each refused. A record carries its file's size and modification time, and
`gfnt_fontset_record_current()` says whether the file is still as it was, so a caller can rescan
just what changed. The form is not for sharing between machines: its paths are the scanner's.
`make fuzz-run-fontset` fuzzes the reader (the harness writes the magic and the checksum itself, which
a fuzzer cannot) and checks that what is read is a fixed point of writing.

**fontconfig is not linked and its configuration is not read**: its
configuration is XML, the suite has no XML parser, and `cjelly`'s stated intent
is to avoid external libraries. The directories fontconfig would scan are
scanned; its aliases and substitution rules are not applied. On Windows, the
registry's font list and DirectWrite's system collection are the sources, and
on macOS CoreText's; each is `TODO(windows)` / `TODO(macos)` until run there.

**Matching** (`match.h`, `src/discover/match.c`) follows CSS Fonts level 4 section 5.2 as written: a
family list is walked in order; within the first family that has a face, width, then style, then
weight narrow the set by the specification's search orders (width at or under 100% looks narrower
first, weight has the 400-to-500 rule, style has separate italic, oblique-at-or-over-11-degrees,
oblique-under-11 and normal orders with negative angles mirrored); a face is selected, not
synthesised. Family names are compared by Unicode full case folding with no normalization (the
specification's "Default Caseless Matching"), against the typographic family and the legacy one
(name ID 1), and a name no family has is followed once through the set's alias table, which is
where a caller maps a generic family. A variable face takes part as the range its axes cover, so a
face whose `wght` spans 100 to 900 is every weight in between, and the match reports the value to
set each axis to; `gfnt_fontmatch_location()` turns it into coordinates. Two readings of the
specification are noted in the source: its fourth style step says "italic values less than 1"
for a small oblique request, read here as "up to 1" because an italic face is 1; and a tie is the
first face in the set. A CSS `local()` source is `gfnt_fontset_match_local()`: the record keeps each
face's full name (ID 4, never a bitmap font's XLFD) and PostScript name (ID 6), a full name beats a
PostScript name, and the comparison is the same full case folding. The tests are the specification's rules worked by hand, with a planted-
defect check on each rule (`tests/unit/test_match.cpp`). 

**Fallback** (`GFNT_FontFallback`, `src/discover/fallback.c`; `provider.h` joins it to
`GFNT_FontProvider`, which `shape.h` defines) finds a face that maps a character. The set is grouped by family once (a face
is in its typographic family's group and its legacy family's). A request tries the families in a
fixed order - the preference list for the run's script and language (the language's own first), then
the family of the face the span asked for, then every other family as the set lists them - and in
each lets the matching algorithm above pick the face nearest the wanted weight, width and slant
among those that can map the character. A face whose `OS/2` Unicode range bits claim the character
(or that sets none, which claims everything) is tried first, in every family; the rest are tried only
if no claimant maps it, and a face is accepted only if its `cmap` really maps the character, so a
claim is a hint and never a proof. Faces are opened from their files on first need and stay open
until the fallback is freed, because a paragraph keeps the pointers it was given. Script
preferences are the caller's (the faces on a machine do not say which Han face is Japanese).
Synthetic bold and oblique are §16.

---

## 12. Writing and subsetting

The library writes fonts because two consumers need it: a PDF writer must
embed a *subset* of each font it uses (§13.3), and every fixture in §14.5 is
produced by subsetting. It needs the reader and nothing else. **Built**
(`write.h`, `src/write/`): the sfnt serialiser (§12.1: table ordering, padding,
directory search fields, checksums and `head.checkSumAdjustment`; the table set
is supplied as bytes), the WOFF 1 writer (§12.4), and a subsetter for static
TrueType-outline fonts, variable ones included, and for `CFF ` and `CFF2` ones (§12.3), which carries or rewrites the layout tables. Subsetting of
the Apple shaping tables,
the BDF writer and the PDF helpers are **not** built.

### 12.1 The sfnt serialiser

From a face's parsed tables - or from a `GFNT_FaceBuilder` holding new ones -
to bytes: tables sorted by tag, each padded to four bytes, the directory with
correct `searchRange`/`entrySelector`/`rangeShift`, per-table checksums, and
`head.checkSumAdjustment` computed last over the whole file (M20). `loca` is
regenerated from `glyf` in the short or long format the offsets require;
`maxp`, `hhea.numberOfHMetrics`, `post` format 2 or 3, `cmap` formats 4 and
12, `name`, `OS/2` and `hmtx` are all writable. Collections are written with
shared tables de-duplicated by content.

### 12.2 The `CFF` writer

INDEX structures, DICTs with the offset-size fixups their self-references
require, charsets, `FDArray`/`FDSelect` for CID output, and charstrings copied
verbatim or with subroutines **flattened** and the repeats re-subroutinised (§12.3).

### 12.3 The subsetter

`gfnt_subset()`: a face, characters and glyph ids to keep, and options; a new
sfnt out. **Built** for a static font with `glyf` outlines. The glyph set is
glyph 0, the glyphs the requested characters map to through the preferred
`cmap` subtable, the requested ids, closed over composite components always and
over `GSUB` unless `no_gsub_closure` (default on: a subset that drops the `fi`
ligature glyph is M21). The `GSUB` closure is a fixed point over the glyph set
and the set of active lookups (those a chosen feature names, and those a
contextual rule that can match calls): single, multiple, alternate, ligature,
reverse chaining and extension lookups are exact; context and chaining rules are
tested against the set, except class-based ones, which are taken to match when
their first glyph is covered. It over-approximates, never under (§12.5 measures
how far).

Glyph ids are **renumbered** compactly (glyph 0 stays 0) or **retained**
(`retain_gids`: every kept glyph keeps its id and the rest are empty outlines,
which is what a PDF `CIDFontType2` with an identity `CIDToGIDMap` needs).
`head`, `hhea`, `maxp`, `hmtx` (with the trailing-advance run folded into
`numberOfHMetrics`), `loca` (short or long as the size needs), `glyf` (component
ids renumbered; instructions removed on `drop_hinting`), `cmap` (formats 4 and
12 in the Unicode and Windows records, for the requested characters only),
`post` (format 3), `OS/2` (character range updated), `name`, `gasp` and the
hinting tables are written. `COLR` and `CPAL` are carried (`src/write/subset_colr.c`). A kept base glyph brings the
glyphs it paints with, to a fixed point: a version 0 glyph's layers, a version 1 glyph's
PaintGlyph outlines, and the base glyphs its PaintColrGlyph nodes name, which are kept as
base glyphs in turn. The table is then rebuilt, not patched, so what no kept glyph reaches
is gone: version 0's records for the kept bases, and version 1's graph copied paint by
paint from each kept root, the glyph ids renumbered, the layers a new and shorter layer
list, and the clip list rebuilt (consecutive new ids that share a box become one clip). A
shared paint is copied once per use, because a child's offset counts forward from its
parent. `CPAL` is copied as it is (unreferenced entries are not pruned). Twemoji at three
characters goes from 1.3 MB to 7.6 KB and draws the same. A variable `COLR` keeps its
delta-set index map and item variation store whole behind the paints: a variation index in a
paint, a color line stop or a clip box addresses a row (through the map) and names no glyph,
so nothing in either is renumbered; the store's unused rows stay. `make check-oracle-subset-color` reads original and subset back
through fontTools: for every kept base glyph the subset's graph, layers and clip must be
the original's with each glyph id sent through the subsetter's own numbering, no other
base glyph may have a record, the palettes must be equal, and a variable table's index map
and store must be the original's row for row (68 subsets of 24 color fonts, `glyf`, CFF and CFF2,
static and variable, 9,880 glyphs, 25,902 paint nodes, 0 differences; seven breaks of the
code are each caught). **Bitmap strikes are carried** (`src/write/subset_strikes.c`):
`EBLC`/`EBDT`, `CBLC`/`CBDT` and `sbix`. A kept glyph's bytes are copied out of the data table as
the font stores them and indexed again, one index subtable (format 1) for each run of
consecutive new ids that share an image format; image formats 5 and 19, whose metrics lived in
the index being replaced, become 7 and 18 and gain big metrics (their vertical half is not
kept). In `sbix` a `dupe` still points at its target when that is kept, in the new numbering,
and otherwise carries the picture the chain reached; every other record is copied untouched.
**Every strike stays**, an empty one with no glyph, because a reader chooses its strike by size
alone and removing the larger of two would hand every glyph to the smaller (found by the gate:
HarfBuzz measured a glyph from a different strike in the subset); only a font with no kept
picture in any strike loses the tables. A composite bitmap glyph (`EBDT` formats 8 and 9) is
refused by name, and `EBSC` is copied as it is (it names strikes by position, and none moves). A font with **no outlines at all** - Noto Color
Emoji is one, a `CBLC`/`CBDT` and a `cmap` - is subset by its pictures: no `glyf` or `loca` is
written. `make check-oracle-subset-strikes` reads original and subset back through fontTools
(bytes, metrics and origins of every picture, the stated glyph range of every strike, the table
versions) and shapes the same text in both with HarfBuzz: 43 fonts, 205 subsets, 92,854
pictures, 0 differences (Noto Color Emoji at 11 MB subset to a few kilobytes; seven breaks of
the code are each caught). The layout tables - `GSUB`, `GPOS`, `GDEF`, the legacy
`kern` table and the vertical metrics (`vhea`, `vmtx`, `VORG`) - are carried unless
`drop_layout` is set. With `retain_gids` the ids have not moved, so they are copied
verbatim. Without it they are **rewritten** for the new numbering
(`src/write/subset_layout.c`, `subset_lookups.c`, `subset_gdef.c`,
`subset_tables.c`):

- Only the lookups the closure found active are written, each subtable rebuilt
  with the entries and rules that name reachable glyphs. A rule survives exactly
  when the closure counted it, so a lookup it calls is there; a class-based rule
  stays whenever its coverage is reached, as in the closure. A restricted
  `features` list leaves the other features listed with no lookups, so which
  features exist (which some shapers consult) does not change.
- Pair-adjustment classes and mark classes that no kept glyph uses are removed,
  which is where a CJK or Latin kerning table shrinks. Shared children (anchors,
  coverages, class definitions, device tables) are written once per subtable.
- 16-bit offsets: a lookup list that does not fit is written with extension
  subtables, and a subtable that does not fit is split into several, each for part
  of the first-glyph range, in order. Every glyph is led by exactly one part, so
  the first subtable that matches is the one that would have. Only a structure the
  split cannot shrink (a context of format 3, whose size does not depend on its
  glyphs) is `GFNT_ERR_LIMIT`.
- `GDEF` keeps its classes, attachment points, ligature carets, mark attachment
  classes and mark glyph sets for reachable glyphs. `FeatureVariations` (every condition
  format: an axis range, a varied value, and, or and not, nested to sixteen deep) is carried, its
  lookup indices renumbered; a condition of a format the specification does not define is
  `GFNT_ERR_UNSUPPORTED`. `kern` is carried in format 0 and the
  class-based format 2, Microsoft or Apple header, and in format 3 (its two class
  arrays rewritten for the new ids), and in format 1 (the state machine is copied byte for byte and
  its glyph-to-class array is rewritten in place for the new ids); another format is
  `GFNT_ERR_UNSUPPORTED`. `GFNT_SubsetOptions::map` reports which source glyph each
  subset glyph is.

**`CFF ` outlines are subset too** (`src/write/subset_cff.c`), by writing the table afresh:
the kept glyphs' charstrings with their subroutine calls **flattened** by an operand-holding
evaluator (a `callsubr` takes back out the number it consumed; one whose number arithmetic
computed is `GFNT_ERR_UNSUPPORTED`), so no local subroutines remain and none of the source's global ones; the sequences the flattened charstrings repeat then become new global subroutines (below); a charset
for the kept glyphs (ISOAdobe when it fits, else the smaller of formats 0, 1 and 2); a String
INDEX of the strings still named, with SIDs renumbered; for a CID-keyed font only the Font
DICTs a kept glyph uses, renumbered, with a new `FDSelect`; and Private DICTs without `Subrs`
(and, with `drop_hinting`, without hint zones, with stem hints and masks removed from the
charstrings and the advance carried on the first operator kept). An accented character
(`endchar` with four operands) keeps the two glyphs it names. The output is an `OTTO` sfnt. With
retained ids a dropped glyph is a lone `endchar` and keeps its name. `make check-oracle-subset`
covers it: 36 URW CFF fonts, 281 subsets in each mode, drawing and charstring width read back
through fontTools and shaping through HarfBuzz, 0 differences, no subroutine left, names kept.

**Re-subroutinising** (`src/write/subroutinize.c`, off with `GFNT_SubsetOptions::no_subroutines`).
Flattening alone leaves charstrings 18 to 39% larger than packed ones (18% and 39% in the two fonts below), so what the kept
glyphs repeat is put back in global subroutines, by an algorithm of our own and not by keeping
the source's. A charstring is cut into *operations*, the operands and the operator that takes them;
a run of whole operations leaves the stack as it found it, so it can be lifted anywhere. An
operator that leaves results on the stack (arithmetic, `blend`) does not end one. Hint and
counter masks (their length is the stem count where they stand, which the flattener records),
`endchar` and `vsindex` end one and are never put in a subroutine. The repeats are found by
Re-Pair weighted by bytes: the pair of neighbouring symbols that saves the most becomes a
subroutine everywhere at once, and so on among the results; each round takes every pair that saves at
least a quarter as much as the best and shares no symbol with another taken, so the counts stay
exact. A subroutine that does not pay for its call, INDEX offset and `return` once its real use
count is known is put back (a subroutine used once never pays, which is what turns the pairs into
the long subroutines a repeat deserves). Subroutines call each other at most eight deep (less if the
caller's `max_charstring_depth` is small), the most used get the one-byte numbers, at most 30,000
are made, and a subset with more than four million operations is left whole. If the result is not
smaller than the flat charstrings it is dropped. The outlines and widths are the flat ones, which
the unit tests check on every CFF and CFF2 fixture and `make check-oracle-subset` checks against
fontTools on the corpus's 283 CFF subsets (31,501 subroutines). A 95-character ASCII subset of TeX
Gyre Bonum Bold has a 16,753-byte `CFF ` (19,730 flat; fontTools' own subsetter writes 17,183,
since it only keeps the source's subroutines that a kept glyph calls); 2,500 glyphs of Latin
Modern Math go from 412 KB flat to 296 KB in 40 ms.

**`CFF2` is subset by the same code**, variable fonts included. The flattener also follows
`vsindex` and `blend` (a blend's result count needs the region count of the current
ItemVariationData, read from the store), and the writer produces the CFF2 layout: a header
with the Top DICT inline, four-byte INDEX counts, no Name, String or charset, an `FDSelect`
only when more than one Font DICT is left (format 0, 3 or 4, the smallest that can say it; format 4 is the only one past 256 Font DICTs, and `cff2-fds.otf`
holds 300 of them), and
the variation store copied whole behind its length. The tables around it: `fvar`, `avar`, `STAT`
and `MVAR` name no glyph and are copied; `HVAR` and `VVAR` keep their store and have their
delta-set index maps rebuilt (`src/write/subset_var.c`), one entry for each kept glyph, with an
advance map the font left to the glyph id stated, since the ids move, and their own store pruned to the rows those maps reach (a set left empty is dropped, the rest renumbered, the region list kept whole); `GDEF` 1.3 carries its
item variation store pruned to the rows `GPOS` and its carets name, the variation indices renumbered to match.
Retained ids copy all of them untouched. The pair-adjustment rewrite had a bug this showed: a
`PairPos` format 1 value record's device offset is counted from its PairSet, and the rewrite counted
it from the subtable, which turned a variation index into a different device table (fixed). The
`GDEF`'s store is pruned the same way as its users are written (each variation index in a `GPOS` device table or a `GDEF` caret gets its row's new place, first seen first); `CFF2`'s is not: regions and rows no kept glyph uses stay. `make check-oracle-subset` shapes
each variable subset with HarfBuzz at eight places in the design space (every extreme, the
middle, each axis alone) and compares advances, offsets and the box each glyph's outline fills,
and fontTools draws every kept glyph at the same places; Cantarell (the corpus's one variable CFF2
font; three more CFF2 color fonts are static) and the `variable-cff2*.otf` fixtures (HVAR, VVAR, MVAR, variable GPOS, a second ItemVariationData
chosen by `vsindex`) are in it.

**Variable `glyf` fonts** are subset with the same shared tables, and `gvar` is rewritten
(`src/write/subset_gvar.c`): each kept glyph's variation data is copied as it is, since it names
points of that glyph and shared tuples by index and no other glyph, the shared tuples are kept whole, and
the offset array is rebuilt for the new numbering (a dropped or retained-gap glyph has none, and the
short form is widened to the long one if the data outgrows it). A composite's component deltas move
with the composite, so nothing in them is renumbered. `cvar` is copied when `cvt ` is, and goes
with it under `drop_hinting`. `HVAR` and `VVAR` are rebuilt as for CFF2. `fontTools` draws every kept
glyph at the oracle's places (decomposed, so a composite's component names do not matter) and HarfBuzz
shapes the subsets; the variable `glyf` corpus fonts and the `variable-*.ttf` fixtures are in it.
`HVAR`/`VVAR` and `GDEF` stores are pruned as above; a `gvar` is not re-packed (shared point
numbers and tuples a dropped glyph used stay).

**`MATH` reading** (`src/math/math.c`, `math.h`): each call reads the header and the one record asked for, from the table, with no parsed copy. Values are in font units; a `Device` table whose format is `0x8000` (a variation index) is resolved through `GDEF`'s item variation store at the given location, and a hinting device table (a pixel size) is ignored. Whatever the table leaves to the typesetter is not decided here: a glyph with no italics correction reports `present` false, and a kern is handed over as its heights and values (the boundary rule for a height equal to a correction height is the caller's, since no oracle here demonstrates it). `check-oracle-math` compares 18,086 facts over nine fonts with fontTools.

**`MATH` subsetting** (`src/write/subset_math.c`) is carried. A kept glyph that has a construction brings every
size it grows to and every piece of its assembly, over both directions and until no glyph is added; those
glyphs are then closed over `GSUB` again, and over composites and color, in the same loop, so a component
of a kept glyph brings its own sizes too (fontTools' closure does not: this keeps ten more glyphs than it
over the corpus's subsets, all of them pieces of a bracket or an integral that is also a component).
The table is written afresh: the constants as they are, and the italics corrections, top accent
attachments, extended shapes, kern tables (four corners, each with its heights) and variant
constructions of the kept glyphs under the new ids, each structure's device tables put behind it and
linked again (a variation index is renumbered through `GDEF`'s map, so the store is pruned to the rows
named). An assembly that names a glyph that was not kept is left out whole rather than shortened. An
empty structure is left out (fontTools writes it empty; the two say the same). A table that cannot be
read is left out, and `drop_layout` leaves it out and brings none of its glyphs. `make
check-oracle-subset-math` subsets the corpus's math fonts (DejaVu Sans and Serif, TeX Gyre's five, and
the `math.ttf` fixture: 8 fonts, 78 subsets of a formula's characters and seeded draws from every kind
of entry the table has, retained and renumbered) and asks fontTools, **given the glyph set this library
kept and with its closure off**, for the table it would write; the two trees, every glyph an id in the
source's numbering, must be the same, and fontTools' own closure for the same characters must not keep a
glyph this one missed (bidi mirroring, which it adds and this leaves to the caller, is turned off). Each of
these was planted and seen to fail, in the unit tests and in the differential: the device tables of the
constants dropped, the kern corners swapped, a construction's pieces left out of the closure, and a
part's glyph not renumbered. The fixture's `MATH` has every part, with device tables on two constants, an italics correction,
a kern value and an assembly.

**Renaming** (`GFNT_SubsetOptions::family_name`, `src/write/subset_name.c`) is what a font whose
licence reserves its name needs, since a subset is a modified font. Every `name` record that states
the family is removed in every language and platform - IDs 1, 3, 4, 6, 16, 18, 20, 21 and 25 -
and the family, unique, full and PostScript names (and the typographic and WWS families where the
source had them) are written for the new family in Windows English, with Macintosh Roman copies
for an ASCII family when the source had Macintosh names. The style comes from the source; the
copyright, licence and every other record are carried, language tags of a format 1 table
included. A `CFF ` is named for the new PostScript name, and its Top DICT's FullName and FamilyName
and each Font DICT's FontName are dropped along with the strings only they used. The rename is
checked through fontTools over the corpus (`make check-oracle-subset-rename`: 525 fonts, no
original family left in a family record, every other record unchanged).

Refused with `GFNT_ERR_UNSUPPORTED`: Type 1 outlines and a CFF with Type 1 charstrings. Silently
not written, and stated in `write.h`: the Apple tables (`morx`, `mort`, `kerx`, `trak`, `ankr`;
HarfBuzz's subsetter drops them too), and `cmap` format 14.

**What a caller must request.** The closure sees tables, not text. The shaper
sets the glyph of one character where it hides or sizes another: U+0020 for an
invisible joiner or a fixed-width space, `0` and `.` for the figure and
punctuation spaces, U+2010 for a non-breaking hyphen, U+25CC for the dotted
circle of a broken Indic cluster. And it composes a base with any later mark, so
the precomposed characters of the text's pairs are looked up too. A caller
subsetting by text asks for the NFC and NFD forms of the text and of each pair of
its characters, and for those few; `tools/oracle/subset_diff.py` does, and without
it 229 of 1,598 subsets shaped differently. fontTools asks the same of its
callers.

### 12.4 Other writers

WOFF 1 (per-table zlib through `compress`, with the metadata block).

WOFF 2 (`gfnt_write_woff2()`): the same transforms run forward - the smallest triplet
for each point, an explicit box only where the stated one is not the points', the
overlap bitmap when a glyph has the flag, `hmtx` without its bearings when they are
the glyphs' `xMin`, `loca` after `glyf` - under `compress`'s Brotli encoder (LZ77 and
Huffman; no context model or static dictionary, so about a fifth larger than the
reference encoder's). A font whose `glyf` does not parse is stored untransformed
(version 3), not refused.

Collections (`gfnt_write_collection()` for a TrueType Collection,
`gfnt_write_woff2_collection()` for WOFF 2): faces are given as table lists and a
table with the same tag and bytes in several is stored once. A TTC changes no table,
so fontTools reads back every table of every face byte for byte; a WOFF 2 collection
transforms each `glyf`/`loca` pair that every face sharing it agrees on, and stores a
pair shared with different partners untransformed rather than guess (nor does it
switch a short `loca` to the long form, since the `head` may be shared).
`make check-oracle-collection-write` writes the corpus's two `.ttc` files and the W3C
suite's three collections both ways; fontTools reads the TTCs, and this library
reads the WOFF 2 collections (fontTools reads none) against the sfnt each came from.

The bitmap containers (`gfnt_write_bitmap_font()`): BDF, PCF, PSF 1 and 2 and
GNU Unifont's `.hex`, from one strike of any face that has a one-bit strike - so it
also converts, an `EBDT` font to a BDF, a PCF to a console font. Every format is
written from one neutral model (each glyph's box, advance and rows, the baseline, the
(codepoint, glyph) pairs the container states or the `cmap` gives, glyph names), and
what a format cannot say is refused with `GFNT_ERR_UNSUPPORTED` and a message
instead of dropped: PSF and `.hex` are one cell size with no bearings, so a strike
whose advances differ, or whose glyphs stick out of the cell, is refused; PSF 1 is 8
wide and holds 256 or 512 glyphs; `.hex` is 16 rows and needs an encoding; PCF and
PSF 1 hold two-byte codepoints. `make check-oracle-bitmap-write` writes the 234
terminus PCFs, the fixtures and the 33 `EBDT` sfnts as PCF and BDF: for the PCFs and
fixtures the dump of the written font is identical to the dump of the original
(only the container's name differs), and Pillow, which shares no code with either
side, reads all 542 written files the way this library does (2,995,434 fields, no
disagreement). Two sources are refused and say why: `mona.ttf` has a glyph its strike
gets wrong, and `wqy-zenhei.ttc` keeps its strikes in another face. PSF and `.hex`
have no outside reader and are covered by `tests/unit/test_bitmap_write.cpp`, which
writes every bitmap fixture as every container and reads each back.

Three writers re-wrap and do not re-encode. `gfnt_write_cff()` is the `CFF ` table
of an OpenType font as a file of its own (byte for byte the table; a TrueType, CFF2
or bitmap face is refused, because outlines of one kind are not converted to
charstrings of another). `gfnt_write_type1()` writes a Type 1 face as PFA or PFB:
the cleartext as it was, the private portion encrypted afresh with four arbitrary
leading bytes chosen so the ciphertext cannot be mistaken for hex, the charstrings
carried exactly, and the ASCII trailer regenerated. A `.t1` whose private portion is
raw binary has no end of cipher, so the face holds its trailer deciphered into
noise; the writer ends the private portion at `closefile`. `gfnt_write_gzip()` wraps
any blob. `make check-oracle-type1-write` writes the 70 Type 1 programs of the oracle
image (the URW base 35, as PFB and as raw-binary `.t1`) both ways and has fontTools'
`t1Lib`, which shares no code with this library, read all 140 files: the font and
private dictionaries and every decrypted charstring and subroutine match the
original's.

### 12.5 The gate

Every writer is proven by reading its output back. **Built:** `tests/unit/test_write.cpp`
(each table found where the directory says, with its bytes, its checksum and the
whole-file constant; the refusals; the limits; an allocation sweep) and
`tests/unit/test_subset.cpp` (each kept glyph is the original's by outline and
advance; composites renumbered; side bearings; hinting removal in simple and
composite glyphs; the closure seen to matter, with and without; retained ids
shaping every `GSUB` and `GPOS` fixture case as the original does). Five
mutations of the code, each breaking one thing, are each caught by a named test.
`make check-oracle-layout` (`tools/oracle/layout_diff.py`) holds paragraph layout
(§10) to three references, none of which is a layout engine: ICU (the image
`libs/unicode` builds, driven by `icu_layout.cpp`) gives every character's
embedding level and script, the line-break opportunities and the visual order of
each line's runs; HarfBuzz shapes each item; fontTools gives the line metrics the
font asks for and each glyph's exact outline bounds. The greedy breaking rule and
the placement arithmetic are written a second time in the script, structured as
chunks between opportunities where `layout.c` scans with a candidate, from the
same reading of §10 and CSS Text: **that part is a second reading and not an
independent oracle**, and the gate says so. For every font that maps the glyphs
(505 of the corpus; fontTools cannot read `mona.ttf` or `NotoColorEmoji.ttf`) it
lays seven Latin, two Hebrew, one Arabic and three mixed-direction paragraphs out
at their min-content, max-content and fractions of it, in the directions and
alignments that apply, and compares every line's byte range, width and offset, and
every glyph in visual order with its cluster, pen position and advance, then the
two content widths. The hit-testing functions are held to each other and to the
glyphs (a hit test at a caret returns it, a caret is on its cluster's edge, a
line's selection rectangles add up to its glyphs), the line height to the font's
own request, and each line's ink box to fontTools' bounds of the placed glyphs
within a 64th of a pixel. Result: 22,887 layouts, 91,990 lines (16,953 wrapped, 9,656
with more than one embedding level), 1.39 million glyphs, 0 differences. Nine
mutations of `layout.c` and `hit.c`, each breaking one thing (the fit test, centring,
the line height, the ink corner, the hang offset, min-content, the visual reorder, the
hit test's half, the caret side, a selection rectangle), are each caught. It does not
see: more than one face or size in a paragraph, justification, truncation, tabs and
letter-spacing (the rule would be written twice from one reading); those are held by
`test_layout.cpp` alone.

`make check-oracle-subset` (`tools/oracle/subset_diff.py`) subsets the sfnt fonts
of the image that it can (450 of 522: 66 are declined as CFF or variable, 6 are
skipped for AAT shaping tables) for 17 script groups, 1,560 of which the font has
glyphs for, and holds the result to two references: HarfBuzz
shapes the text with the original and with the subset, and the two runs must
agree in every glyph, cluster, advance and offset; fontTools must open the subset,
read every shaped glyph as the original's, and its own `Subsetter` (retained ids,
every feature) must not keep a glyph with an outline that this one lacks. It runs
twice: with the ids retained (HarfBuzz reads the layout tables that were copied),
and renumbered (`--renumber`: HarfBuzz reads the tables this library rewrote, and
each glyph of the subset's run must be the original's under the glyph map the
library reports). Result, both ways: 0 of 1,560 differ, 0 closure misses, and this
library keeps 50 glyphs fontTools does not, of 227,614 (0.02%). The corpus holds no
class-based or Apple-header `kern`; `tests/unit/test_subset_layout.cpp` builds those
(and an oversize pair table, and `FeatureVariations`), and the same fonts, written
out and shaped by HarfBuzz as source and as subset, agree through the glyph map. Doing
that showed the shaper read class-based `kern` differently from HarfBuzz (a left class
value counts from the subtable's start, not the array's; a glyph outside the right
table is never kerned), and `kern.c` was corrected to match. `fuzz_subset`
checks that every subset that is made loads again.

**Not built:** the FreeType read-back and the `ttx` round trip of §12.5's first
draft, and the parse-write-parse gate over the corpus (there is no face-to-builder
path to score).

---

## 13. The consumers, and what each one needs

### 13.1 `cjelly`

The reader, outlines, shaping, layout and discovery, and, for its GPU path, an atlas. `cjelly` owns the atlas and the
draw batching; this library gives it `GFNT_Coverage` at any sub-pixel offset,
the shaped runs with cluster maps its accessibility tree needs
(`semantics.md`), the paragraph layout with both boxes and hit testing its
widgets need, min-content and max-content for its constraint solver (Task
3.1), and `GFNT_FontSet` for its font manager. The atlas *format* - glyph key
(face, glyph, ppem, sub-pixel bin, variation) to rectangle plus metrics - is
defined here as `GFNT_AtlasEntry` so that a build step can bake one and
`cjelly` can load it, and so that the same key serves as the glyph cache key.
`cjelly`'s v0.1 "text (Latin fallback)" milestone needs the reader and
rasterisation, and nothing else.

### 13.2 `image`

The reader, rasterisation and layout: `gimg_draw_text()` is a paragraph laid out here and
rasterised into a `GIMG_Raster` through the bridge in §8.2, with the
compositing (colour, blending, effects) on `image`'s side. `image` never links
font discovery; the caller hands it a face.

### 13.3 A PDF library, should one come

Designed for now because its needs are concrete and cheap to keep open:

| PDF needs | Here |
| --- | --- |
| `FontFile` (Type 1), `FontFile2` (TrueType), `FontFile3` (`Type1C`, `CIDFontType0C`, `OpenType`) | §7.1, §7.4: Type 1, sfnt, bare CFF including CID-keyed |
| Fonts with no `cmap`, `name` or `OS/2` | §7.8: per-operation requirements |
| Glyph names → Unicode for text extraction | **implemented** (`gfnt_glyph_name_to_unicode()`): the **Adobe Glyph List** and the Zapf Dingbats names, generated from Adobe's pinned files (BSD-3, notice in `documentation/agl-license.txt`), by the specification's procedure (suffix, underscore components, `uniXXXX`, `uXXXX`); `gXX` and `cidXX` have no text and say so |
| The standard 14 fonts' metrics without their files | **implemented**: `gfnt_afm_parse()` reads a metrics file (header keys, every character's code, advance, box and ligatures, the pair kerning) and offers it by name and by code; the Core 14 AFMs are a fixture the PDF library carries |
| `StandardEncoding`, `WinAnsiEncoding`, `MacRomanEncoding`, `MacExpertEncoding`, the Symbol and ZapfDingbats built-in encodings | **implemented** (`pdf.h`): `gfnt_pdf_encoding_glyph_name()` and `gfnt_pdf_encoding_code_for_name()`, with the Reference's footnotes (WinAnsi's bullets and hyphen). The tables are generated by `tools/gen/pdf-encodings.sh`: five are Ghostscript's own listings, taken by running it, and Zapf Dingbats' is the URW++ clone's metrics; Standard, WinAnsi and MacRoman are checked against a second source (the Reference's appendix D table as `pdfminer.six` carries it) and must differ in exactly the footnoted codes, and Symbol against the URW++ Symbol, which adds one code. MacExpert has one source |
| Embedding a subset with `CIDToGIDMap` identity, or renumbered with a `Differences` array | §12.3's `retain_gids` and its inverse |
| A `ToUnicode` CMap and a `W` array for the subset | **implemented** (`pdf.h`): `gfnt_pdf_tounicode()` writes the CMap from the (code, codepoints) pairs the caller has, as `bfchar` and `bfrange` within the specification's limits; `gfnt_pdf_widths()` writes the `W` elements for glyph ids, scaled to 1000 units to the thousandth in integer arithmetic. `gfnt_pdf_simple_widths()` writes a simple font's `Widths` for the glyph names a caller chooses (from the encodings below and its own `Differences`), finding each glyph by name and failing that through the Adobe Glyph List and the character map |
| Predefined CJK CMaps (`Adobe-Japan1-6`, ...) | **not here**: they are a large separate data set (`poppler-data` on Debian) and a provider seam; `Identity-H`/`V` are built in |
| Type 3 fonts | **not here**: their glyphs are PDF content streams, which is the PDF library's interpreter |
| `fsType` embedding permissions | reported, never enforced (§17.9); the PDF library decides |

---

## 14. Correctness: oracles and tests

The principle from `regex`'s `testing.md` and `chron` §12: **the oracle is the
authority, and every vector is generated from one, never written from
memory.** Fonts have three excellent oracles and one of them can also
*manufacture* test inputs.

| Claim | Oracle | Driver | Image |
| --- | --- | --- | --- |
| every table parses to the same fields | **fontTools** `ttx`: every table of every synthetic fixture and every real font in the image dumped to XML and compared field by field with this library's `_dump` | `tools/oracle/ttx_diff.py`, `make check-oracle-ttx` | `fonttools`, built here: `python` by digest + `fonttools==` and `brotli==` exact, plus Debian's font packages by full apt version; the **same image builds the synthetic fixtures** (§14.5) |
| `cmap` maps every codepoint identically | fontTools `getBestCmap()` and every subtable, over all 1,114,112 codepoints per font | `tools/oracle/cmap_diff.py` | `fonttools` |
| outlines are identical | **FreeType** `FT_Load_Glyph` with `FT_LOAD_NO_HINTING \| FT_LOAD_NO_SCALE`, every glyph of every corpus font, point by point | `tools/oracle/ft_outline.c` | `freetype`, built here: the driver links only FreeType and is compiled inside its image; apt version pinned in full |
| **variable** outlines are identical at a location, and normalisation is bit-exact | **fontTools** (`getGlyphSet` instances, held to 2/64) **and FreeType** (`FT_Set_Var_Design_Coordinates`, whose normalisation this library's must equal exactly), every glyph of every variable font at planned locations | `tools/oracle/var_diff.py`, `make check-oracle-var` | `fonttools` and `freetype` |
| **variable** advances, side bearings and line metrics are identical at a location | **fontTools** (`getGlyphSet` widths, `VarStoreInstancer` for `MVAR` and the bearing mapping, held to the unit) **and FreeType** (unscaled advances, `hhea` and window metrics, a fresh face per location, held to a unit for its per-region rounding) | `tools/oracle/metrics_var_diff.py`, `make check-oracle-metrics` | `fonttools` and `freetype` |
| coverage is close | FreeType `FT_Render_Glyph` at several ppem, compared with a per-pixel tolerance (the two rasterisers are the same algorithm family and differ by rounding) | `tools/oracle/ft_raster.c` | `freetype` |
| coverage is **byte-identical across platforms** | this library on x86-64 versus this library in the cross container (big-endian, 32-bit) | golden hashes in `tests/data/golden/`, `make check-golden` | the `ghoti-xarch` cross image |
| shaping is identical | **HarfBuzz** `hb-shape --output-format=json`: glyph ids, advances, offsets and clusters for every string in a per-script corpus, per font | `tools/oracle/hb_diff.py`, `make check-oracle-hb` | `harfbuzz`, built here: `hb-shape` from the pinned apt package, driven by `--text-file` and `--output-format=json` (a batch protocol already) |
| subsetting keeps what it should | fontTools `pyftsubset` with matching options; the closure sets compared | `tools/oracle/subset_diff.py` | `fonttools` |
| written fonts are valid | read back by this library, fontTools and FreeType (§12.5) | `make check-writer` | `fonttools`, `freetype` |
| line breaking and bidi | `unicode`'s conformance gates, already passed there | - | none: `unicode`'s committed conformance files |
| paragraph layout | **Pango** `pango-view --output` positions for a paragraph corpus, with the line-breaking differences that come from Pango's ICU tailorings recorded as known | `tools/oracle/pango_diff.py` | `pango`, built here: `pango-view` from the pinned apt package, `C.UTF-8` pinned in the image |
| bitmap formats | **Pillow**'s `PcfFontFile` and `BdfFontFile`, every pixel of every glyph; a *second* reading of PCF and the only reading of PSF and `.hex` would need `bdftopcf` and `psftools` | `tools/oracle/bitmap_diff.py`, `make check-oracle-bitmap` | `fonttools` (Pillow is pinned in it); the `xfonts` image is not built |
| **embedded** bitmap strikes are read identically | **fontTools**' `EBLC`/`EBDT`: every strike's ppem both ways, depth and baseline, each strike's present/absent/corrupt glyph counts over *every* glyph, and every sampled glyph's box, bearings, advance and pixels | `tools/oracle/eblc_diff.py`, `make check-oracle-eblc` | `fonttools`; the image carries the **whole** Debian population of the table - 33 fonts, from a scan of all 589 font packages |
| an **`EBSC`** record says the same thing | **fontTools**' `bitmapScaleTables`: each record's ppem, its substitute's ppem, which strike that resolves to, and its baseline. The **only** reference for this table - FreeType does not read it - so this row is one reader deep, which is why nothing here scales a pixel | `tools/oracle/eblc_diff.py`, `make check-oracle-eblc` | `fonttools`; 11 of the 33 corpus fonts carry one |
| a **composite** strike glyph is composed the same way, and `mona.ttf` is read at all | **FreeType**'s `ttsbit.c` through a driver compiled in its own image: the same line protocol, so the same comparison. The only second reader of a composite's pixels - fontTools parses a component list and does not compose one - and the only reader of `mona.ttf` besides this library | `tools/oracle/eblc_diff.py`, `make check-oracle-eblc` | `freetype`; carries no fonts of its own, reading the corpus `corpus.py` materialised for both |
| Type 1 | FreeType again, over fixtures converted from OFL fonts | `ft_outline.c` | `freetype` |

**None of the three principal oracles is installed on the development
machine today, and none needs to be** (§14.8). Every differential names its
image, prints the reference's version before its numbers, and counts its
skips, per `chron` §12.2; a CI with the images regenerates the vectors and
fails on a diff.

### 14.1 Properties

1. **Chunk and truncation invariance** (§14.3): a font truncated at any byte
   either loads with the same answers for every glyph whose data survived, or
   refuses with `ERR_CORRUPT` naming the table - never a third thing.
2. Parse → write → parse is the identity on every parsed field (§12.5).
3. Shaping is deterministic and independent of buffer boundaries: shaping a
   run is identical to shaping it as two runs split at a
   `safe_to_break` position and concatenating.
4. For every glyph, `outline_bounds ⊆ face_bbox` or a diagnostic; and
   `coverage.origin + coverage.size` lies within the outline bounds rounded
   out.
5. Layout: `min_content ≤ any laid-out width ≤ max_content`; every byte of the
   source text appears in exactly one line's logical range; hit-testing a
   returned rectangle's centre returns an offset inside its range.

### 14.2 Fuzzing

One harness per container and per table family, each with the options byte
driving `GFNT_Limits` and the policies: `fuzz_sfnt.cpp` (the directory and
every table parser through the face's `_dump`), `fuzz_glyf.cpp`,
`fuzz_cff.cpp` (charstrings and DICTs), `fuzz_type1.cpp`, `fuzz_cmap.cpp`,
`fuzz_bitmap.cpp` (PCF, BDF, PSF, `EBDT`), `fuzz_woff.cpp`, `fuzz_color.cpp`,
`fuzz_var.cpp`, `fuzz_layout_tables.cpp` (`GSUB`/`GPOS` applied to random glyph
strings), `fuzz_shape.cpp` (random text through the full pipeline against the
corpus fonts), `fuzz_raster.cpp` (random outlines), and `fuzz_writer.cpp`
(random subsets round-tripped). Seeded from the corpus; run under ASan and
UBSan; the writer fuzzer because a corpus carries only what the parser accepts
and the writer is how the parser meets what it does not.

### 14.3 Truncate each table, not the file

Cutting a font at its end shortens only its last table. The truncation sweep
therefore truncates *each table* to every length from 0 to its own, with the
directory intact, and asserts §14.1's first property for each - the lesson
this suite learned on a segmented image format applies to a font directly.

### 14.4 The golden-bitmap gate

Every glyph of every **fixture** that carries outlines of its own, at 8, 12, 16,
24, 48 and 96 ppem and at sub-pixel offsets 0, 1/4, 1/2 and 3/4 plus one
vertical, rasterised and hashed; the hashes committed to
`tests/data/golden/coverage.txt`. Two gates read that one file:

- `testGolden` re-renders on the build host. It needs no container, so it runs in
  `make test` on a fresh clone, and it catches an unintended change to the
  rasteriser.
- `make check-golden` cross-builds the library for s390x, powerpc64 and sparc64
  in the suite's `ghoti-xarch` container and requires the same renderings
  byte for byte. A rendering that differs by platform is a host-dependent read,
  and this is the only gate that sees one.

Three things this says that an earlier draft of it did not.

**Fixtures rather than corpus fonts.** The corpus lives in the oracle image
(§14.5) and hashing it would tie the committed file to that pin and need a
container to regenerate - which makes a golden file nobody regenerates. The
fixtures are in the repository, so `make golden` needs nothing. Only the seven
with outlines of their own are committed; the rest draw `basic.ttf`'s five
shapes, and that exclusion is **probed** - each excluded fixture is rendered and
must introduce no rendering `basic.ttf` does not already have.

**What a platform difference implies, precisely.** Byte order, alignment and word
size are what this catches. It does *not* catch every `float`: two IEEE-754
targets rounding one expression agree. That no `float` is in the path at all is
kept by there being no floating-point type in these headers and by
`-Wfloat-conversion` on every translation unit.

**It cross-builds `font` alone**, with cutil's six entry points supplied by
`tools/golden/cross_shim.c`. Cross-building cutil would need cutil's generated
headers produced for the target, and a generated header produced for the wrong
target is exactly the class of defect this gate is looking for - it would make
the gate's answer depend on the thing under test. The shim's list is checked
against the library's undefined symbols, so a seventh dependency fails the gate
rather than quietly linking the host's cutil.

### 14.5 Fixtures are ours; real fonts stay in the oracle image

Every other library here commits fixtures freely, and a font library's first
instinct is to commit fonts. It is the wrong instinct: fonts are licensed,
large, and not needed in the repository at all, because the two jobs a corpus
does want different fonts.

- **Unit tests want fixtures that exercise a code path** - a format-2 `cmap`,
  a composite three deep, a `loca` running backwards, a `numGlyphs` that
  disagrees across tables, a `COLR` v1 graph with every paint format, an
  `sbix` strike, a variable font with three axes. No shipping font has most
  of these, and the ones that exist are megabytes. `tools/fixtures/
  make_fixtures.py` builds them with `fontTools.fontBuilder` from a handful of
  outlines drawn here, in the `fonttools` image so that the bytes are
  reproducible, and they are committed under `tests/data/fonts/`: a few
  kilobytes each, this library's copyright, LGPL like everything around them,
  **no third-party licence anywhere in the tree**. `make check-fixtures`
  regenerates and fails on a byte difference.
- **Conformance wants the population that is not ours** - Noto Sans
  Devanagari through this shaper against HarfBuzz, DejaVu through this
  rasteriser against FreeType, every font a stock system has through
  `ttx_diff`. Those fonts live **in the oracle image only**, installed from
  Debian's font packages (`fonts-dejavu-core`, `fonts-noto-core`,
  `fonts-noto-cjk`, `fonts-noto-color-emoji`, `xfonts-terminus`, and whatever
  else a differential names) pinned by full apt version as the container
  prototype pins pcre2. They are never copied into the repository, so no
  licence question arises in it, and `make test` never needs them: only the
  `check-oracle-*` targets do.

The lesson this suite learned on its own corpora - one grown from your fixes
measures the fixes - is what the second half is for, and it makes the
differentials mandatory rather than nice to have. Synthetic fixtures alone
would flatter; the real-font differentials are the outside population, and a
shaper that passes every fixture and fails `hb_diff` on Noto is exactly the
case this arrangement exists to catch. A CI without the oracle image is
running half the gates and must say so (§14.7).

Two cases fall between:

- **A real font's quirk that needs a regression test.** Reproduce it
  synthetically: the quirk is a byte pattern, and `fontBuilder` can emit any
  byte pattern. If it genuinely cannot be reduced, a subset of the real font
  may be committed - renamed per its licence's reserved-name clause, with the
  licence text beside it - as a decision recorded in the commit, never as the
  habit.
- **The golden-bitmap gate (§14.4)** measures this rasteriser's determinism,
  not any font; the synthetic fixtures serve it.

Hand-built byte arrays remain for the refusal arms that even `fontBuilder`
will not emit - a bad checksum, a directory entry past the blob.

**All of this exists today.** `tests/sfnt_builder.h` is the organised form of
those hand-built arrays: it assembles an sfnt, a `ttcf`, and each table this
library reads, so that a test can break exactly one field and name what it broke.
`tools/fixtures/make_fixtures.py` writes the generated half - eighteen fonts and
a `MANIFEST`, in the same pinned image as the differentials - and `check-fixtures`
regenerates and compares bytes, so a fixture is a thing that can be rebuilt
rather than a byte array with extra steps. The `fonttools` image and both
differentials are built (§18), so the real-font population is reachable too.

The generator's own contract is determinism, and two of its pins are not
obvious. `FontBuilder` writes the current time into `head` whatever its defaults
table says, and a `TTFont` re-opened from a file has `recalcTimestamp` on - so
the collection, the one fixture re-read before it is written, differed on every
run while every other fixture was stable. And `head.created` cannot be 0:
fontTools reads any timestamp below 0x7C259DC0 as a misencoded unix timestamp
and adds that constant, so a fixture dated 1904 comes back as 1970 and every
fixture disagrees on `created` for neither side's fault.

### 14.6 No font is bundled

The first draft compiled a subset face into the reader so that the library could
always draw a diagnostic string. It does not, and the reason is M24: a font
embedded in a library ships inside every consumer's binary, and its licence
notice - Vera's, OFL's - then has to travel with every binary every downstream
distributor of every consumer produces. A font library has no business making
that decision for its consumers.

What the library promises instead is narrower and needs no licence. **Glyph 0
is synthesised in code** (§5.4), so a face with no usable glyphs still draws a
hollow box per character and a run that no face could map still has geometry.
**Discovery enumerates the system's fonts** (§11), so an application that wants a
fallback finds one where the operating system keeps them. An application that
must draw text with no fonts on the system - a container, a fresh Windows
image - ships a font as its own asset under its own licence, which is where
that decision belongs; `cjelly` may well do so, and that is `cjelly`'s call.

### 14.7 The oracles run in containers

The pattern was prototyped on `regex`, measured, and shown to find defects
the host had hidden, and this library adopts it unchanged:
`tools/oracle/containers/IMAGES` pins every
reference; `oracle_env.py` is the one place a reference is spelled;
`oracle_run.py` resolves it, prints `oracle(container): <version>`, and fails
closed on a pin mismatch; `ORACLE_MODE` is `container` or `host` with no
silent fallback; the repository is mounted read-only at its own host path with
`--network none`; every driver speaks a batch protocol. `make test` needs no
container: it reads committed vectors and golden hashes, and the container
gates are the separate `check-oracle-*` and `vectors` targets, which is the
seam that note leaves open and this library takes.

**Built, 2026-09-24**, and one thing was learned by building it. A four-font
sample of the corpus reported a clean run against a planted defect that only
affects `OS/2` version 1, because the four fonts sampled were all version 4 -
the corpus holds 271 version 4, 48 version 3 and 8 version 1, and no version 0,
2 or 5 at all. So `ttx_diff` prints which table versions it met and says which
the corpus lacks. A differential that does not report its coverage is one whose
clean result cannot be read, and thinning a corpus for speed is how a gate stops
covering the arm the defect is in.

Four things are specific to font oracles:

- **The fixture generator runs in the `fonttools` image, and that is what
  makes `check-fixtures` mean anything.** A built fixture's bytes depend on
  the fontTools version that produced them; a host upgrade would fail the
  byte-identity check for no reason, and a pinned image cannot drift. The
  same image answers `ttx_diff`, `cmap_diff` and `subset_diff`, so the
  fixture and the oracle agree on what a table *is*.
- **The FreeType drivers build inside their image** against FreeType alone, as
  `regex`'s `pcre2_match` builds against pcre2 alone, so the reference cannot
  reach the implementation it answers for. FreeType has no CLI that emits
  outlines; the driver is forty lines of `FT_Outline` walking that reads glyph
  ids from stdin and writes points to stdout.
- **`hb-shape` is already a batch tool** (`--text-file`, `--output-format=json`)
  and needs no driver; the image pins `harfbuzz-utils` by full apt version, as
  the prototype pins pcre2, so that the archive moving past it fails the build
  rather than silently reporting a newer HarfBuzz's answers as a regression.
- **Every built-here image pins `C.UTF-8`.** An unset `LANG` produced fifty
  false disagreements in the vim oracle; `pango-view` and
  the Python tools are exposed the same way, and the image is where the
  locale is written down.

The real fonts live only in the oracle image, installed from Debian's
packages; the synthetic fixtures live only in the repository, mounted
read-only at the same path on both sides. Neither crosses, and no licence
question arises in the repository (§14.5).

**Which fonts a differential covers is a list in the image, not a glob in the
driver**, so that "what did that run read" has one answer and adding a package is
one edit. There are three: `fonttools-corpus` is every sfnt,
`fonttools-corpus-bitmap` is the PCF strikes (234), and `fonttools-corpus-ebdt`
is the fonts with embedded bitmap strikes (33 - the whole Debian population).
Two programs, not three: `fonttools-corpus` holds the walk, the sfnt magic test
and the dedupe, and `fonttools-corpus-ebdt` is a one-line wrapper that passes
`--require EBLC,EBDT`. It was three, and they disagreed - see the third point
below. `fonttools-corpus-bitmap` stays a glob because PCF is not an sfnt and has
no magic these share.

Three things the selector does that a glob does not, and each was paid for:

- **It reads a table directory with `struct` and opens nothing.** A population
  chosen by the reader under test lets a reader that lost a table compare nothing
  and pass; a population chosen by the *reference* drops `mona.ttf`, the one font
  where the two disagree about whether the font is readable at all. Neither
  reader gets to pick.
- **It resolves symlinks and deduplicates.** Debian's alternatives put
  `fonts-japanese-gothic.ttf` beside `mona.ttf` as a link to it, so a list keyed
  on paths reports two fonts where there is one. `find -type f` already drops a
  link; the dedupe is what says so rather than assuming it.
- **It does not select by file extension, which cost it five fonts.** It matched
  `*.ttf`, `*.otf`, `*.ttc` and `*.otc`, and Debian's bitmap-only sfnts are named
  **`.otb`** - so the one shape in this population that is *nothing but* embedded
  strikes was the one shape the list could not see - and those five turn out to be
  the only faces from which FreeType reports a strike's own baseline. The same
  mistake in the same spelling is what made an earlier survey report two fonts
  where there are 33. An sfnt says what it is in its first four bytes; the
  extension decides nothing, and every regular file under the roots is now offered
  to a magic check instead.

  **The sfnt list kept its glob for a while, and that is the part worth
  remembering**: one corpus selected by content, the other by name, so for several
  commits this image answered "what is an sfnt" differently depending on which
  differential asked, and five fonts were in one corpus and invisible to the
  other. Giving the sfnt list the same selector took it from 485 fonts to 490 and
  moved four differentials' denominators - and the five fonts it admitted turned
  up a defect in this library the moment they arrived (§7.3, the `loca` that
  indexes nothing).

The same program is what selects the *fixtures* for that differential, so a new
strike fixture joins it by existing rather than by somebody remembering a second
list.

### 14.8 Generated vectors, and which gate covers what

Three vectors are generated from the pinned image and committed:
`src/tables/post_names.h` (the 258-entry standard Macintosh glyph order),
`src/name/mac_encodings.h` (the eight single-byte Macintosh encodings and the
`(platEncID, langID)` rules that choose between them), and
`src/cff/cff_strings.h` (the 391 CFF standard strings, the Standard Encoding, and
the two predefined charsets - §7.4). The generator is
`tools/vectors/make_vectors.py`; `make gen-vectors` installs, `make check-vectors`
verifies.

The CFF tables are cross-checked the way Mac Roman is, and across a boundary
that makes it mean something: fontTools keeps the strings in `cffLib` and the
Standard Encoding in `fontTools.encodings`, and the specification says codes 32 to
126 are SIDs 1 to 95. The generator requires that relation, requires every encoded
name to be one of the 391, and requires `cffISOAdobeStrings` - a second
transcription of the first 229 - to be a prefix of them. A transcription error on
either side breaks one of the three.

**Three gates, and the split is the design** - the same split `unicode` uses for
its UCD tables, and for the same reason:

| gate | finds | needs |
| --- | --- | --- |
| `check-vectors` | a table edited by hand, or a generator changed without regenerating | the image |
| `testVectors` | the same, on a fresh clone | nothing; runs in `make test` |
| `check-oracle-ttx` | a table **wrong about reality**, over 362 faces | the image |
| `check-oracle-cff` | the CFF tables wrong about reality: every glyph's name comes from the charset through the standard strings, and every accented character through the Standard Encoding | the image |

Only the third can find the generator wrong; only the first two can find a
table edited. `testVectors` is what makes the container gates' honesty free: they
can fail rather than skip when the image is absent, because something still
covers the tables without it. It reaches every entry through the public API
rather than by including the generated header - `post-v1.ttf` *is* the standard
order, so naming its 258 glyphs walks the whole vector, and
`name-mac-encodings.ttf` carries all 128 high bytes of each encoding.

The CFF tables are the exception, and the reason is worth stating rather than
working around: there is no public call that walks 391 strings or 256 encoding
codes, and a fixture naming every one of them would be a font built for one test.
So `testVectors` checks those two against the header directly and `test_cff.cpp`
covers their *use* through the public API - a font whose glyph names come out of
the standard strings and whose accented character is resolved through the Standard
Encoding.

**One source is not enough for a transcription, so Mac Roman is cross-checked.**
The table is generated from CPython's codecs, because that is what fontTools'
`name` decoding uses and therefore what a clean differential *means*; on its own
that is circular. So the generator also reads glibc's `MACINTOSH` charmap through
`iconv` - an independent transcription that happens to be in the same image - and
requires the disagreements to be exactly two, each with its reason recorded:

- **0xC6**: glibc U+0394 GREEK CAPITAL DELTA, CPython U+2206 INCREMENT. glibc is
  internally inconsistent here, giving 0xB7 as U+2211 N-ARY SUMMATION rather than
  Greek Sigma, so it splits a pair Apple's mapping keeps together.
- **0xF0**: the Apple logo, private use either way - U+F8FF (Apple's registered
  corporate-use codepoint) against glibc's U+E01E.

A third byte disagreeing fails the generator, and so does one of these two
*ceasing* to disagree: a category that excuses nothing is a category that stops
being read. The first attempt at this cross-check used fontTools' own
`encodings.MacRoman` through the Adobe Glyph List and reported 39 disagreements -
because that table is a glyph *order*, not the encoding, and fills the control
range with letters. Two tables under one name answering different questions is
not a second source.

### 14.9 The gates are themselves tested

Every gate above has been observed to fail before it is trusted: a byte
flipped in a corpus font fails `ttx_diff`; a point moved in the outline
producer fails `ft_outline`; an edge deposited with the wrong sign fails the
golden hashes; a lookup skipped fails `hb_diff` on the string that needed it;
a glyph dropped from the closure fails `subset_diff`. §12.3 of `chron`'s design
and this suite's history say why.

`make coverage` is one of them now: it fails below a line-coverage floor, and
fails again if it measured fewer executable lines than the library has. The
second is the control, because every other number it prints is a ratio and a
ratio is fine about a report that collapsed - a sweep that measured one file
would print 100% and clear any floor. Both were watched failing before being
committed green, which is the rule here and was worth applying to the instrument
as well as to the gates: this one was found reporting an unreachable line as
executed (documentation/development.md).

---

## 15. Code layout

```
include/ghoti.io/font/
  macros.h  libver.h  libver_gen.h  namespace.h  allocator.h     (CONVENTIONS §4)
  core.h  blob.h  face.h  metrics.h  cmap.h  name.h  glyph.h
  bitmap.h  color.h  charstring.h
  outline.h  raster.h
  shape.h
  layout.h
  discover.h
  write.h
  font.h                                                         umbrella for what is implemented
src/
  core/ reader/ blob/ sfnt/ woff/ tables/ cmap/ name/ glyf/ cff/ type1/
  charstring/ bitmap/ color/ var/ outline/ raster/ layout_tables/ shape/
  shapers/ layout/ discover/ write/ data/   (the language registry, the AGL,
                                             the encodings, the fallback face)
tools/
  fixtures/make_fixtures.py   oracle/{ttx_diff,cmap_diff,hb_diff,subset_diff,
  pango_diff}.py  oracle/{ft_outline,ft_raster}.c  bench/
tests/
  unit/  conformance/  fuzz/  data/fonts/<family>/  data/golden/  data/built/
```

**`src/layout/`** is one file per concern, all sharing `layout_internal.h` (the shaped paragraph, the
layout state, and the functions the files call across each other, named `gfnt_lay_*`). Public entry
points are in `paragraph.c` (`gfnt_paragraph_create`), `layout.c` (the layout calls and the line loop),
`content.c`, `decoration.c`, `columns.c`, `exclusions.c` and `hit.c`.

| File | Concern |
| --- | --- |
| `paragraph.c` | Making a paragraph: decode, itemise, shape, keep the units |
| `textrules.c`, `transform.c`, `orientation.c`, `hyphenate.c` | Character rules (white-space, word-break, autospace, spacing trim), `text-transform`, vertical orientation, hyphenation points |
| `annotation.c`, `annotation_line.c` | Ruby and emphasis marks: validation and shaping at creation, tracks on each line |
| `kashida.c`, `kashida_layout.c` | The kashida chooser, and reshaping a word with tatweels |
| `break.c`, `flow_wrap.c` | Line breaking: greedy, balanced, last-line adjustment; the same for flow layouts |
| `line_measure.c`, `line_place.c`, `justify.c` | Measuring a line, placing its glyphs and aligning it, spreading its slack |
| `layout.c`, `columns.c`, `exclusions.c` | The line loop and layout state, columns, the exclusion callback |
| `content.c`, `decoration.c`, `hit.c`, `phrase.c` | Min and max content, decoration geometry, hit testing, the Japanese phrase model |

### 15.1 Allocation

Everything the library allocates goes through `GFNT_Allocator`, a typedef of
`GCU_Allocator`. Faces, outlines, coverage, shaped runs and paragraphs are
`_create`/`_destroy` or `_load`/`_free`, the suite's naming for an object that is made and released. Property-like
queries - a glyph's advance, a name record - allocate nothing.

### 15.2 Limits

`GFNT_Limits` caps: `max_blob_bytes` (default 256 MiB), `max_tables` (512),
`max_glyphs` (65,535, the format's own), `max_composite_depth` (16),
`max_charstring_depth` (10, the Type 2 format's own), `max_charstring_ops`
(65,536 per glyph), `max_outline_points` (65,536 per glyph), `max_contours`
(4,096), `max_ppem` (4,096), `max_raster_bytes` (64 MiB per glyph),
`max_strikes` (256), `max_name_records` (4,096), `max_axes` (64),
`max_lookup_depth` (6), `max_ops_per_glyph` (64), `max_paint_depth` (64),
`max_run_bytes` (16 MiB), `max_line_length` for BDF and `.hex` (4,096). Every
parser takes one; `NULL` means default.

The two charstring caps are separate from `max_composite_depth` because they are
different recursions in different formats, and the second is separate from the
first because **depth alone does not bound the work**: Type 2 has no jump and no
loop, so a program's length bounds its own straight-line work - but a subroutine
may call two subroutines, each of which may call two more, and ten levels of that
is a thousandfold expansion from a few hundred bytes. This is what makes the fuzzers meaningful: a limit is a stated
promise and the options byte drives every one of them.

### 15.3 Threads and state

A face is immutable after load and its lazily validated tables are memoised
under a `cutil` mutex, so one face may be shared read-only across threads.
**The lock is never held across a parse**: one table's parse legitimately needs
another's - the `numGlyphs` minimum has to read `hhea` and `hmtx` to know what
they imply - and a non-recursive mutex held across that deadlocks against
itself on the first font that has both tables, on one thread and not only under
contention. So a parse runs into caller-supplied scratch storage and only the
publication takes the lock; two threads may therefore parse the same table at
once, reach the same answer from the same immutable bytes, and the first to
finish publishes.

**The loser has to free what it built.** A memo whose type owns memory - `EBLC`'s
strike list, and every one that follows it - leaves that memory in the scratch of
whichever thread did not publish, and dropping it leaks for the life of the face.
So `gfnt_table_cached()` takes a release hook, required of any such memo and NULL
only for the ones that are plain data or offsets into the blob. It went unnoticed
until `EBLC` because every allocating memo before it is parsed during the *load*,
where there is one thread and no race to lose.
Every other object - outline, coverage, buffer, shaped run, paragraph, font
set, cache - is used from one thread at a time. There is no process-wide
state: no default face, no global cache, no environment read outside
`discover.h`. Caches (glyph coverage, shaped runs) are objects the caller
creates, keyed by `GFNT_AtlasEntry`'s key, with a stated capacity and an LRU.

---

## 16. Non-goals for the first stable release

Absent, not stubbed; each returns `ERR_UNSUPPORTED` at the point where the
file or the request names it, and nowhere is there a function that pretends.

- **Drawing or rewriting the `SVG ` table's documents.** The table is read (`svg.h`: the index, the
  document for a glyph, gzip inflated) and carried by a subset that retains glyph ids; the documents
  name glyph ids inside themselves, so a renumbering subset leaves the table out rather than rewrite
  them, and an SVG renderer is the caller's.
- **The rest of AAT** (`feat` is read, as names, by `feat.h`: it lists features and settings and applies none; `kerx` format 3 is read by nothing the oracle runs - HarfBuzz 10.2.0 applies no kerning from a format 3 subtable, random ones included (`kerx_random_diff.py --kinds 3`, 300 fonts, none differ), and this library applies none either; `morx`, `kerx` 0/1/2/4/6 and `trak` are built, §9.6), **`.dfont`**,
  **Windows FNT/FON**, **`.eot`**, **Type 3**, **Type 42**, **Multiple Master**.
- **Synthetic bold and oblique**, LCD filtering, stem darkening.
- **Hyphenation data**, **`SA` dictionaries**, **Knuth-Plass**, and the layout items listed in §10.7.
- **Predefined CJK CMaps** for PDF.
- **Font *rendering* of colour**: `COLR` v1 is returned as a paint graph, not
  composited.

---

## 17. Decisions

Listed so that they were decided on purpose. 1-3 were put to the author and
answered on 2026-09-23/24; the rest stand as recommended.

1. **Layout is in this library.** Decided (§10): paragraph layout, as first
   decided 2026-09-23/24, and from 2026-10-13 also inline objects, per-line
   constraints (flow), annotation tracks and decoration geometry, because a
   program that sets text on an image or a video must not have to link a GUI
   toolkit to get ruby. The rule is that the library owns what can be computed
   from text, styles, faces and geometry the caller passes in; the box model,
   markup and CSS parsing, list markers and painting stay the caller's.
2. **Hinting is implemented.** The earlier decision to exclude a TrueType
   interpreter from the first release is superseded; see §8.5 for current
   status and security constraints.
3. **Bitmap fonts are first-class in the API.** Decided (§5.3, §5.4); standalone and embedded strike formats are implemented.
4. **Outlines and rasterisation both live here**, writing into `GIMG_Raster`
   when `image` is present and a byte buffer when not; `image` stays optional
   (§8.2).
5. **Shaping is ours**, script by script, declared. `cjelly`'s Overview says
   so and the cluster map is the reason (§9.2).
6. **`GFNT_Variation` on every accessor** (§5.3).
7. **The charstring interpreters are container-independent** (§7.4).
8. **No `GFNT_Stream`; a blob and a checked reader** (§5.1, §6).
9. **`fsType` is reported, never enforced.** A library that refuses to render a
   font because of an embedding bit breaks every legitimate viewer; a library
   that embeds one into a document without telling the caller breaks the law
   for them. Reporting is the only defensible position, and the consumer that
   embeds (§13.3) decides.
10. **Fixed point everywhere; no `float` in a core type** (§5.2).
11. **Discovery does not link fontconfig** (§11).
12. **No font is bundled, and no third-party font is committed** (§14.5,
    §14.6). The first draft compiled DejaVu Sans in and committed subset OFL
    fonts as fixtures; the licence obligation the first would have propagated
    to every consumer, and the fact that the second is not needed once the
    fixtures are built here and the real fonts live in the oracle image, are
    the reasons both were dropped. Decided 2026-09-24.
13. **Cluster level is monotone graphemes by default** (§9.3).
14. **The zero line-metrics policy is the font's own request** (§10.3), not a
    platform's.
15. **A table's parse runs outside the face's lock** (§15.3). Decided by a
    deadlock: the first implementation held the lock across the parse, and the
    `numGlyphs` minimum - which reads `hhea` and `hmtx` - hung the test suite on
    the first font that had both. Decided 2026-09-24.
16. **An unreadable strike list is `ERR_UNSUPPORTED`, never a count of zero**
    (§5.3). A library that answers "no strikes" for a font carrying `EBLC`
    tells its caller a bitmap font has no bitmaps, and nothing downstream can
    tell that from the truth. The same rule governs every accessor whose table
    is not parsed yet, which is what keeps "absent, not stubbed" (§16) from
    quietly becoming "absent, and reported as empty".
17. **`cmap` subtable selection passes over a format this library cannot read**
    (§7.2), and reports which subtable answered. Selecting the highest-preference
    subtable and then refusing every lookup would leave a caller with a font
    every other implementation maps; the audit trail is what keeps that from
    being a silent substitution (M8).
18. **A glyph name is what the file says, even when the file repeats it.** Four
    Liberation faces name two different glyphs `uni00AD`; fontTools renames the
    second to `uni00AD.1` because its glyph order must be a set of unique keys.
    This library reports the file's name, because a caller asking what a glyph is
    called wants the font's answer and not a disambiguator nobody wrote, and
    `gfnt_face_glyph_for_name` documents that it returns the first match.
    `ttx_diff` carries the difference as a **checked** category: the reference's
    name must be ours plus a `.<digits>` suffix *and* an earlier glyph must
    actually carry the bare name, so a font genuinely containing `foo.1` that
    this library misread as `foo` stays a disagreement. Decided 2026-09-25.
19. **The multi-byte Macintosh `name` encodings are decoded from generated tables** (§7.2), as the single-byte ones
    are; a byte-per-codepoint guess at Shift-JIS produces text that looks like text, which is worse than an error, so
    the tables come from an oracle (fontTools' codecs, asked every byte and pair) and a sequence they do not define is
    `CORRUPT`. Decided 2026-09-25 as a refusal; done 2026-11-23. A Macintosh encoding with no table (Arabic, Hebrew,
    the Indic scripts) is still refused.
20. **A glyph name is allocated and freed, not borrowed.** Format 1.0 and the
    standard-order indices could hand back a pointer into a static table while
    format 2.0's stored strings cannot, and an ownership rule that depends on
    which branch answered is a rule callers get wrong. It follows
    `gfnt_face_name`/`gfnt_name_free`, already the library's precedent.
    The reverse lookup is a linear scan over a stack buffer of the format's own
    maximum, so *it* allocates nothing: an index would have to be built,
    memoised and invalidated for a question most callers never ask.
    Decided 2026-09-25.

---

## 18. What is implemented

**Built, with tests:** the scaffold; `core.h` with the three fixed-point types,
their arithmetic, `GFNT_Tag`, `GFNT_Error` and `GFNT_Limits`; `blob.h` over
memory, a file read whole, and an explicit `mmap`; the checked reader and
`check-reader`; the sfnt offset table and directory, `ttcf` versions 1.0 and
2.0, and table checksums reported rather than enforced; `head`, `maxp`,
`hhea`, `hmtx`, `OS/2` versions 0-5 and `post`'s header, each parsed once per
face and memoised; the `numGlyphs` minimum across `maxp` and `hmtx` (M12); the
line-metrics policies with the font's own request as their zero (M4); `cmap`
formats 0, 4, 6 and 12 with the preference order and the symbol subtable's
`0xF0xx` mapping; `name` decoded to UTF-8 by platform and encoding;
`GFNT_GlyphKind`, `GFNT_Strike`, `GFNT_StrikePolicy` and `GFNT_Variation` in
the API; a `_dump` for the blob, the face, `head`, `hhea`, `OS/2`, `post`,
`cmap` and `name`; `fuzz_sfnt` and `fuzz_cmap` with generated seeds; and the
truncation sweep of §14.3 over every length of every table.

**Phase 1 is built, as of 2026-09-26**: `outline.h` with `GFNT_Outline`, the
`glyf`/`loca` reader behind it, and `raster.h` with the scan converter.

- **`glyf` and `loca`** (§7.3): simple glyphs - the flag stream with `REPEAT`
  and the same-or-positive bits - and composites with every flag, including
  point matching, all three transform encodings, and the Apple/Microsoft
  scaled-offset difference defaulting to unscaled. Instructions are skipped by
  length and never run. A `loca` entry running backwards or past `glyf`
  condemns *that glyph* (M11). `head.glyphDataFormat` other than 0, and flag bit
  0x80, are the cubic `glyf` extension and are refused by name rather than drawn
  as quadratics - the two are checked separately, because a font can state one
  and contain the other.
- **An outline holds the font's own points**, not a path derived from them.
  `gfnt_outline_decompose()` is the one place `glyf`'s implicit on-curve
  midpoint and its contour-beginning-off-curve rule are applied. That leaves two
  different things to be right about instead of one: the points compare against
  the table byte for byte, and the path compares against a reference pen.
- **Bounds, twice.** `gfnt_outline_control_box()` is the box of the points and
  `gfnt_outline_bounds()` solves each quadratic's extremum exactly (a cubic's by
  subdivision). `glyf`'s stated `xMin`/`yMax` are the *coordinate* box by
  definition - the specification says "minimum x for coordinate data" - so it is
  the control box a reference can be compared against, and the curve's own box
  has no counterpart in the file at all.
- **The scan converter** (§8.1): cell-based exact area, `ftgrays`' arithmetic
  with six sub-pixel bits rather than eight, non-zero and even-odd fill,
  saturation, and adaptive subdivision of quadratics and cubics to a 26.6
  tolerance. `GFNT_Coverage` is 8-bit linear alpha with a stride, an origin and
  the sub-pixel offset it was rendered at, trimmed to the pixels that have any.
- **`fuzz_glyf` and `fuzz_raster`**, each through the door its bugs come in:
  `fuzz_glyf` takes a `loca` and a `glyf` together, because the interesting
  inputs are in the relationship between them; `fuzz_raster` takes no font at
  all, because the shapes that break a scan converter are degenerate rather than
  malformed.
- **The truncation sweep covers both tables**, and asking for an outline was not
  enough: it asks for the pixels too, because a truncation that produced a
  plausible outline rather than a refusal is caught only there.

**What phase 1 cost, in findings.** Each of these is why something above is
shaped the way it is:

- **The composite 2x2 was applied transposed.** The file stores `xscale`,
  `scale01`, `scale10`, `yscale` and applies them column-major; the struct is
  row-major. `WE_HAVE_A_SCALE` and `WE_HAVE_AN_X_AND_Y_SCALE` are diagonal and
  cannot tell the two readings apart, so only a sheared component can - and real
  fonts almost never shear, so the corpus would not have found it either. One
  fixture glyph does.
- **A rasteriser cannot be tested against itself**, and fontTools does not
  rasterise. `tests/unit/test_raster.cpp` carries a second implementation of the
  *definition* of coverage - sample a 16x16 grid per pixel and count winding
  numbers - and requires the two to agree within the sampler's own resolution.
  It found the sub-pixel origin being applied to the bitmap's extent and not to
  the geometry, which the trim then hid.
- **`make test-quiet` returned 0 with a failing suite.** The failure count came
  from parsing gtest's summary, and a suite that crashes before printing one
  parses as zero tests. Found by a planted rasteriser defect that crashed a
  suite: eight tests failed and the build was green. The verdict is the exit
  status now.
- **Paired defences shadow each other, three times.** The cubic refusal was
  reachable through `head` *or* the flag bit and the first hid the second; the
  point and contour caps were checked in `glyf.c` *and* in
  `gfnt_outline_reserve()`; cells are merged as they are made *and* per row. In
  each case removing one changed nothing, so each needed either a fixture that
  reaches only the second or the removal of the duplicate.
- **A glyph stride samples away the whole reason a fixture exists.** Three
  planted defects were each caught by exactly one fixture glyph, and at
  `glyf_diff`'s default stride of seven all three fell between samples. The
  fixtures are compared at every glyph now, whatever `--stride` says.
- **No fixture carried a repeated flag**, and the gates could not have told
  anyone. `glyf` may write one flag byte and a count in place of a run of
  identical flags, and every fixture glyph alternated - a zigzag changes its y
  delta at every point, a leaf turns at every corner - so fontTools compressed
  none of them. The arm that expands a run was reached only through the oracle's
  real fonts, where every font has one, which left the construction invisible to
  `make test` on a machine with no container engine. Found by measuring line
  coverage rather than by a plant, which is the case for measuring it: ten lines
  of `glyf.c` were unexecuted and nothing else said so. `outline-simple.ttf` now
  carries a bar whose two edges are runs of 259 identical flags - more than a
  one-byte count can express, so one run is two records - and `testGlyf` asserts
  the *records* as well as the expanded points, because compressing is the
  writer's choice and a test that read only the points would pass again the day
  fontTools stopped. The over-long count that has to be refused is hand-built
  with its own control, for the same reason the broken `loca` is patched bytes:
  no writer will produce it.

**What a coverage sweep found afterwards, 2026-09-27.** Reading the report by
line rather than by percentage took `make test` from 92.0% to 97.6% of the
library's lines, and the tests written on the way found four things that were not
about coverage at all:

- **`gfnt_face_has_outlines()` contradicted its own contract**, and did it
  differently for the two charstring tables. The header says the predicate
  answers "can asking for an outline succeed", and `CFF2` reported false for
  exactly that reason - while `CFF ` reported *true* for a face this library
  cannot draw. Nothing caught it because no test asked a `CFF ` face, and
  `gfnt_face_strike_at()` was telling the caller of an OTTO font that it had
  outlines to scale. `CFF ` now reports false until the charstring interpreter
  lands, which is one answer here that is expected to change (§7.4).
- **A refusal's specific message was unreachable.** `gfnt_name_transcode()`
  names the Macintosh encodings it cannot decode; the decodability
  check in front of it asks the same question, so no caller ever saw that
  sentence and every one of them got "a name encoding this library does not
  decode yet". The specific message moved out to the check that fires, and the
  inner one stayed as a guard - what follows it indexes an array by the table
  number.
- **A composite's arguments have three encodings, not two**, and the third -
  byte-sized *point indices*, the only unsigned pair - had no cut test behind it,
  because the composite the sweep cut used the other two.
- **The instrument was wrong twice**, in both directions, and neither showed up
  in the aggregate. Threads plus GCC's default `-fprofile-update=single` made an
  unreachable line read as executed 12 times, then not at all, then 16; and
  `gcov`'s per-source output file meant a header compiled into many objects kept
  only the last object's report. The report is what a triage acts on, so an
  instrument that is right about the total and wrong about which lines is worse
  than a coarse one.

The 77 lines that remain are unreachable through the public API, in five named
kinds, and development.md lists them with their counts: an arm nothing can reach
is a different thing from an arm nothing has tried to reach, and only the second
is work.

**Phase 2's first container is built, as of 2026-09-28**: `charstring.h` with the
Type 2 and Type 1 interpreters, the `CFF ` container behind them, and an OTTO face
whose glyphs draw. §7.4 has what that includes and what it leaves - bare CFF and
Type 1 as *containers*, which both need a face whose tables do not come from an
sfnt directory, and that is one piece of work shared with the bitmap formats of
§7.1.

- **The interpreters know nothing about any container** (decision 17.7), which is
  what makes them testable at all: `gfnt_charstring_run()` takes bytes and two
  subroutine accessors, so the arms an interpreter mostly consists of - a stack
  that underflows, a subroutine that is not there, an operand that ends past the
  charstring - are reachable from a test and from no font. It is also what a PDF
  library needs, where a `FontFile3` is a bare CFF that never arrives wrapped in
  an sfnt.
- **Type 1 is not a dialect of Type 2**, and the code refuses each language the
  other's operators rather than drawing a plausible wrong shape. The advance and
  side bearing come from `hsbw`; `255` introduces a plain integer rather than a
  16.16 - the same five bytes differing by a factor of 65,536; subroutine numbers
  are unbiased; contours close with `closepath`; the accented character is `seac`
  with a side-bearing correction; and flex and hint replacement come through
  `callothersubr` and `pop`.
  - The split is a fact about the byte range, and it has to reach **every** place
    that reads one: the interpreter's dispatch, and the dump's operator-name
    table, which names only what the language it was handed actually has. A dump
    that named every byte in both would report that a font contains an operator
    its language does not have - and for `hintmask` it would read a mask, so one
    byte Type 1 reserves would make every operator printed after it fiction.
- **Glyph names have two sources now**, and the charset wins for a CFF face: the
  specification says such a font carries `post` version 3 and every reference
  takes its glyph order from the charset. The three public name calls moved out of
  `post.c` into `glyph/names.c` for it, and `gfnt_face_glyph_outline()` moved out
  of `glyf.c` into `outline/producer.c` for the same shape of reason - one
  question, two implementations, and the choice belongs in neither.
- **`CharStrings`'s count joins the numGlyphs minimum (M12)** and `loca`'s
  deliberately does not. A glyph past the end of `CharStrings` has no charstring
  at all, where a `loca` entry running backwards condemns *that glyph* and leaves
  the rest of the font answering (M11). The comment promising otherwise had been
  stale since phase 1.

**What phase 2 cost, in findings.** Each is why something above is shaped the way
it is:

- **A corpus survey before writing a fixture, for once in the right order.** The
  image's 35 CFF fonts use every curve operator, `hintmask`, `cntrmask` and both
  subroutine flavours - and between them not one flex, not one accented character,
  no CID font, no custom encoding, no charset in a format other than 0, and none
  of the arithmetic operators. A `T2CharStringPen` writes none of those either, so
  seven fixtures carry CFF tables assembled byte by byte inside the pinned image
  and wrapped in an sfnt fontTools builds: everything a pen can write comes from
  the reference and the rest is hand-built and named in the MANIFEST.
- **The thinned run was the hole again.** Applying `hhcurveto`'s leading operand
  to every group rather than to the first produced three disagreements in 24,957
  fields of real fonts and **none at all** at `--fonts 6`. With the fixtures in
  every run it is four at `--fonts 2`. That is the third time a defect has been
  invisible to a sample and visible to a fixture, after the `post` 2.0 boundary
  and `OS/2` version 2's fields.
- **Two defects the unit tests found that no font could have.** A charstring that
  draws before it moves opened its contour at the point the segment *ends*, which
  is a side bearing's worth of error in the one place Type 1 allows it. And the
  caps a caller states in a `GFNT_CharstringContext` were applied to the run and
  not to the outline it appends to, so a lowered `max_outline_points` was silently
  ignored - two places for one fact.
- **Three pieces of undefined behaviour the fuzzers found, none reachable from a
  font.** A left shift of a negative value, which C leaves undefined, in nine
  places - both number decoders, the dump's copy of one, `div` and `sqrt`, whose
  operands are negative by design. Signed overflow in `div` and `sqrt`, where an
  operand clamped to 2^61 was then multiplied by 65,536. And signed overflow
  building a DICT real's decimal scale, where nineteen multiplications by ten
  leave the type.
- **The fuzz object tree had no depfiles**, so a header change rebuilt only the
  objects whose own `.c` had changed. Adding two fields to `GFNT_Limits` and
  running a new harness reported "stack-buffer-overflow in gfnt_limits_default" on
  the fourth unit: one binary linked from two layouts of one struct, with a crash
  artifact to make it look reproducible. Worse than a stale result, because the
  report names a source line and accuses working code.
- **The golden gate's own property caught eleven thin fixtures.** A chain of
  curves that all run up-and-right encloses a sliver with its closing line, and a
  sliver's extreme row carries so little coverage that a quarter-pixel
  *horizontal* shift decides whether it rounds to nothing - so the vertical extent
  moved. The property is about the rasteriser and is right; a fixture too thin to
  state it weakens the gate, so each one now ends with a leg that gives its
  contour area.
- **`cff.otf` left the golden generator's "renders nothing" list**, and what
  replaced it is worth more than the refusals it used to contribute: its
  charstrings are the same five outlines `basic.ttf` holds as `glyf`, so the
  subset check now asserts that two containers and one rasteriser produce
  identical pixels.
- **The reference has two gaps of its own here**, both marked in its own source.
  `cffLib` ignores `CharstringType`, so a font carrying Type 1 programs
  decompiles as Type 2 and comes out as two leftover operands; and its Type 1
  `sbw` drops the operands, setting neither advance nor side bearing. The first is
  worked around by re-wrapping the bytes, which is what makes the Type 1 language
  comparable at all; the second is reported as a glyph the reference refused,
  because a zero this library disagrees with reads as a disagreement.

**The oracles are built, as of 2026-09-24.** `tools/oracle/` carries the
`fonttools` image - pinned base digest, `fonttools==4.66.0`, `brotli==1.2.0`,
and six Debian font packages by full apt version - with `oracle_env.py`,
`oracle_run.py`, the corpus extractor, and two differentials:

| gate | what it compares | result |
| --- | --- | ---: |
| `check-oracle-cmap` | every codepoint fontTools maps, both its neighbours, and a stride sample, per font | 327 fonts, 587,186 codepoints, **0** |
| `check-oracle-glyf` | every glyph's points, flags, contours, both boxes and its decomposed path | 312 fonts, 37,218 glyphs, 2,001,169 fields, **0** |
| `check-oracle-cff` | every charstring's program operator by operator, the path it draws, the advance it states, its charset name and its control box | 43 fonts, 4,172 glyphs, 24,957 fields, **0** |
| `check-golden` | the committed renderings, rebuilt for s390x, powerpc64 and sparc64 | 2,425 renderings x 3 targets, **0** |
| `check-oracle-cmap-exhaustive` | all 1,114,112 codepoints per font | 364,314,624 comparisons, **0** |
| `check-oracle-ttx` | every field of `head`, `hhea`, `OS/2`, `post`, `maxp`, the directory, the `cmap` inventory, every `name` record and every `post` glyph name | 352 faces, 292,609 fields, **0** |
| `check-fixtures` | every committed fixture against a fresh generation | 25 files, 56,968 bytes, **0** |
| `check-vectors` | the generated vectors against a fresh generation | 5 files, 54,939 bytes, **0** |

`ttx_diff`'s Mac Roman category is **gone**, which is the clearest measure of
what the vectors bought: it counted fourteen records it could not score, and now
scores them. What remains is one checked category of four glyph names (decision
18) and zero declined records.

**The fixtures are built, as of 2026-09-25**, and they changed what `ttx_diff`
can see. `tools/fixtures/make_fixtures.py` writes twenty-four fonts and a `MANIFEST`
from outlines in that file, in the same pinned image; `check-fixtures`
regenerates them and compares bytes; `testFixtures` loads every one of them
without a container, so the unit suite has an input it did not write itself.
Three findings came out of building them, and each is the reason a number above
moved:

- **`ttx_diff` had never compared twenty-two `OS/2` fields.** Subscript,
  superscript, strikeout, family class, PANOSE, both Unicode range pairs, both
  code page ranges, the default and break characters, max context, and both
  optical point sizes were parsed by this library, printed by its dump, and read
  by nothing. `os2-v5.ttf` was built to exercise the optical sizes and the
  differential reported it clean, which is how the gap surfaced: a field the
  reference does not emit reads exactly like a field that agrees. The comparison
  is 8,541 fields wider for it.
- **The corpus's missing `OS/2` versions now exist.** It holds versions 1, 3 and
  4 only. A planted defect that read version 2's fields from a version 1 table
  once survived a four-font sample (§14.7); with the fixtures in the population
  by default, that plant and an optical-size transposition are both caught by a
  `--fonts 4` run, because the fixtures are never what thinning drops.
- **A default in the reference produced 262 confident disagreements.** The
  PANOSE emitter spelled one member `bLetterform` where fontTools spells it
  `bLetterForm`, and read it with `getattr(..., 0)`; the default turned a typo
  into a zero and the gate blamed this library for a field it had right. The
  order now comes from fontTools' own struct description and the lookup has no
  default. An instrument with a fallback reports on the fallback.

**The vectors are built.**
`tools/vectors/make_vectors.py` generates the standard Macintosh glyph order and
the eight single-byte Macintosh encodings from the pinned image;
`gfnt_face_glyph_name`, `gfnt_face_glyph_for_name` and the Macintosh `name`
decode read them; `check-vectors`, `testVectors` and `ttx_diff` cover them from
three directions (§14.8). Four findings, each of which is why a figure above
moved:

- **The encoding ID does not choose the Macintosh table.** `platEncID` 0 is keyed
  by `langID` - Icelandic, Turkish, Croatian, Central European and Romanian all
  live under it - so "encoding 0 means Mac Roman" would have decoded thirteen
  languages' records to the wrong letters without ever failing. The rule table is
  generated for that reason, and all 658 Macintosh records in the real corpus are
  `(0, Roman)`, so nothing but a fixture could have caught it.
- **A `post` format 2.0 boundary nothing crossed.** A planted off-by-one at the
  standard/stored index boundary passed a two-font oracle run with zero
  disagreements: `post-v2.ttf` used indices 0-3 and 258 and never 257. 38 of the
  corpus's 291 format 2.0 fonts do use 257, so the full run catches it - but the
  fixtures are what travel with a thinned one, so the fixture now holds the
  boundary and the plant is caught at `--fonts 2`.
- **A second source has to answer the same question.** Cross-checking Mac Roman
  against fontTools' own `encodings.MacRoman` through the AGL reported 39
  disagreements, because that table is a glyph order rather than the encoding
  (§14.8). glibc's `MACINTOSH` charmap is a real second source and agrees on 126
  of 128.
- **fontTools renames duplicate glyph names.** Four Liberation faces genuinely
  name two glyphs `uni00AD`; the reference appends `.1` to keep its glyph order
  unique. Verified in the raw bytes before the category was written, which is the
  only way to tell that apart from being wrong (decision 18).

**Bare CFF is built too, as of 2026-09-28**: a face whose one table is
synthetic, whose em comes from the `FontMatrix`, whose glyph count comes from
`CharStrings`, and which names itself out of the Top DICT because it has no
`name` table to name itself in (§7.4).

**The Type 1 font format is built, as of 2026-09-28**: PFB and PFA framing,
`eexec`, the per-charstring cipher, and a scanner for the PostScript a font
program is written in - with its em, its glyph count, its names and each glyph's
advance all answered out of the program because there is no table to read any of
them from (§7.1).

**The four bitmap containers are built, as of 2026-09-28**: PCF, BDF, PSF 1 and
2, and GNU Unifont's `.hex`, each a face with one strike and no outlines, with
`bitmap.h` as the `GFNT_GLYPH_BITMAP_MONO` arm's data and `GFNT_Strike` finally
answering from something (§7.1, §7.5). **`ghoti.io-compress` is this library's
second dependency**, taken the same day for the gzip those fonts arrive in.

- **One internal representation, four parsers.** The formats share no bytes and
  every font underneath them is the same thing: a pixel size, glyphs with boxes
  and advances, a mapping from characters to glyphs. So the accessors above them -
  the strike list, the glyph name, the codepoint lookup, the font's own names - are
  written once.
- **The bit and byte orders are undone in one function**, because PCF's four
  layout choices are independent and a caller handed the raw rows would have to
  implement the cross-product to draw anything. `bitmap-lsb.pcf` and
  `bitmap-swap.pcf` are the same design in the other layouts, and that the three
  read identically is the only check on that arithmetic a little-endian machine can
  make.
- **`gfnt_sfnt_table_directory()`**, the multi-entry synthetic directory the bare
  CFF work left a note about, and a line reader on `GFNT_Reader` bounded by
  `max_line_length` for the two text formats - which §5.1 promised and nothing had
  needed.
- **`gfnt_coverage_from_bitmap()`** makes a strike's glyph the same
  `GFNT_Coverage` a rasterised outline produces, so a caller compositing a run has
  one code path. Nothing in it scales: whether to use a strike at a size it was not
  drawn for is `gfnt_face_select_strike()`'s decision and its policy's.
- **`fuzz_bitmap`** takes whole unaltered files and covers all four containers in
  one harness, because which one claims an input is itself a decision a malformed
  file steers.
- **The golden gate covers the strikes**, through the second driver: 9 fixtures,
  every glyph, reproduced on s390x, powerpc64 and sparc64. Every step from a file's
  bytes to a strike's pixels is an explicit shift, so they *should* be identical
  there - and that sentence was a claim until this measured it.
- **A gzipped font is inflated before its format is looked at**, so nothing below
  `gfnt_face_load()` knows the file was compressed. The wrapper reuses the derived-
  bytes field Type 1 introduced, and the two **stack**: a `.pfb.gz` is inflated and
  then deciphered, each layer freeing the one it consumed. The cross build for the
  golden gate shims the inflater out rather than cross-building `compress`, for the
  reason it shims `cutil`: a generated header built for the wrong target is the
  class of defect that gate exists to find.

**What the bitmap containers cost, in findings.** Each is why something above is
shaped the way it is:

- **`compress`'s gzip reported a full output buffer as a corrupt stream.** Its
  `finish()` ignored the output buffer, so "the input ended early" and "there is
  nowhere to put the rest" were one answer - and `gcomp_decode_alloc()`'s growth
  loop reads `GCOMP_ERR_LIMIT` as "grow and ask again", so a `.pcf.gz` over a
  caller's ceiling came back as a corrupt font. Fixed there rather than mapped
  around here, because §5.6's vocabulary only means anything if the two answers stay
  apart. Its own ceiling test used zstd, whose frame states its size and which
  therefore takes a different path; the test now sweeps all seven methods and six of
  them were already right.

- **`bdftopcf` overstates one table's size in every file it writes.** The last
  entry's size is that of an accelerator table *with* ink bounds whether it wrote
  those or not, so the final table of every Terminus font overruns the file by
  twenty-eight bytes. libXfont and FreeType both read such a file because neither
  compares a stated size against the file's length. This library refused all 234 of
  them until the differential met one; a PCF entry is clamped to the file now, and
  an offset past the end is still refused.
- **`gfnt_table_cached()` copies its scratch into the memo whatever the parse
  returned**, so a parser that refuses without writing publishes stack garbage -
  and for a memo holding arrays the face frees, closing the face then freed a wild
  pointer. Found by the first test to ask an outline face for a bitmap. The
  requirement is now written in `tables.h`, because Type 1 and CFF meet it only by
  convention.
- **A mutation harness scored a stale binary.** Two of four planted defects were
  reported as caught by the *previous* mutation's build: an `if (false)` edit left a
  parameter unused, `-Werror` failed the build, and the test binary from the run
  before was what ran. The harness checks the build's exit status now, and the
  mutations invert conditions rather than deleting them.
- **A fixture covered everything about the scan unit except the swap.** A scan
  unit's bytes are reversed only when the bit order and the byte order *differ*, and
  `bitmap-lsb.pcf` has them agreeing - so a reader that never implemented the
  reversal read it correctly. `bitmap-swap.pcf` exists because measuring the bytes
  is what found that.
- **A test asserted an outcome that was already true.** Clearing a row's bits past
  the glyph's width can be deleted with every test passing, because every row of
  every fixture already had zeros there. `bitmap-ink.bdf` now has a row that sets
  them.
- **A branch no input could distinguish.** A PCF encoding's code was computed as
  `low` for a single-byte font and `(high << 8) | low` otherwise - and for a
  single-byte font `high` is zero, so the two arms are the same expression. A
  mutation swapping them changed nothing. Removed, and a two-byte encoding is a
  test now, because no fixture has one.
- **`make golden` had been failing for two fixtures and nobody ran it.**
  `check-golden` reads the committed file and `testGolden` re-renders in C++, so
  the generator could rot unnoticed - and had, on a fixture that refuses every
  glyph and on one whose renderings duplicate another's. `check-golden`
  regenerates first now, the way `check-fixtures` and `check-vectors` do.
- **Pillow is a reference for half of each format.** Its BDF reader is sound. Its
  PCF `_load_encoding` indexes the offsets array by character code rather than by
  `code - firstCol`, so for a font whose codes start at 0x20 - most of them - every
  glyph is reported 32 positions from where it is; and `_load_bitmaps` leaves the
  byte-order bit commented out in its own source. So the differential compares PCF
  glyphs by *index*, counts a layout Pillow cannot lay out as declined, and prints
  what it could not check rather than a clean number that hides it.
- **Two formats cannot state their own licence.** §14.5 requires every committed
  fixture to name itself and its licence, and a `.hex` file is a codepoint, a colon
  and a row of bits while a PSF is a header and cells - neither has anywhere to put
  a string. For those four fixtures the statement is `MANIFEST` and this
  repository's licence, and `testFixtures` asserts the refusal rather than skipping
  them.

**`EBLC`'s strike list is built, as of 2026-10-01**: the `bitmapSizeTable`s
behind `gfnt_face_strike_count()` and `gfnt_face_strike_at()`, and
`gfnt_face_select_strike()`'s policies **choosing** rather than confirming. Until
this, every face that had a strike had exactly one - the file *was* the strike -
so `GFNT_STRIKE_NEAREST` had been documented and tested for three phases without
any input able to tell it from "the first strike", and the selection read
`gfnt_face_strike_at(face, 0)`. `strikes.ttf` has three, one pair of which is
equidistant from 11 ppem, so the tie rule is a rule. What that cost in findings:

- **A fixture set can make a policy untestable, and nothing says so.** The hole
  was not a defect in the selection - it was that no font this library could load
  had two strikes, so the search over a list was a search over one element. It is
  the `single-record-never-grows-array` shape at the level of a format: the
  population a gate samples has to contain the input that discriminates, and
  "every strike container is one strike" made that impossible rather than merely
  absent.
- **Nothing on this machine has the table, and the oracle corpus had nothing
  with it either.** The one font that looked like it was `NotoColorEmoji.ttf`,
  which is `CBLC` - the same layout with PNG payloads - so the corpus could not
  check a single `EBDT` glyph.
- **The population was then surveyed wrongly, and the wrong answer stood in this
  document.** It said two Debian packages carry the table, "found by installing
  candidates in a throwaway container rather than by reasoning about which fonts
  ought to have bitmaps". The container was real and the reasoning was still doing
  the work: the *candidates* were chosen from the guess that embedded strikes are
  a CJK thing. Scanning **every** one of Debian's 589 font packages - 5,927
  distinct sfnt files, table directories read with `struct` - gives **33 files
  with `EBLC`/`EBDT` and 11 of those with `EBSC`**, across fourteen packages.
  Three independent defects produced the earlier number, and each is worth keeping
  because each is a shape rather than a slip:
  - it globbed `*.tt[fc]`, so every **`.otb`** was invisible - and an `.otb` is a
    *bitmap-only* sfnt, the single most on-point shape for this table;
  - it swallowed a font fontTools cannot open in a bare `except: continue`, so a
    file vanished with no line of output;
  - and it walked `/usr/share/fonts` **inside an image whose packages that same
    guess had chosen**, so the question it answered was "which of the fonts I
    thought would have this do", which is not the question.

  `fonts-wqy-zenhei` was named in this document as the obvious guess, checked, and
  not carrying the table - "which is the only reason that is not now a wrong
  sentence in a design document". It carries it on **face 2** of three. The
  sentence was wrong, and the self-congratulation was the tell.
- **`(index 2, image 5)` is 54,268 of 57,000-odd index subtables - still the
  overwhelming majority.** A reader that implemented only that pair would read
  almost every real glyph. What the widened population changed is which cells rest
  on fixtures: index format **3** and image formats **1 and 2** are now covered by
  real fonts (Anonymous Pro, Computer Modern, Terminus, misaki, UKIJ), where this
  document said all of them occur nowhere. Index formats **4 and 5** and image
  formats **8 and 9** are what no Debian font uses, and image format 6 appears
  only in the one file fontTools cannot read.
- **The widened population immediately found a defect that two fixtures and
  2 real fonts had not.** `Konatu.ttf` has 13,249 zero-length glyphs in each of
  its fourteen strikes, and this library read a zero-length entry in an
  offset-array index format as a glyph that is *present with no pixels*: it
  reported 15,570 of 15,572 glyphs carried where fontTools and FreeType both say
  2,323 - one reference disagreeing is a question, and two agreeing is an answer.
  A unit test asserted the wrong reading **in a comment explaining why it was
  right**, which is why no gate had ever disagreed - `AGlyphOfZeroLengthIsASpaceAndKeepsItsAdvance`
  is now `AnOffsetFormatsZeroLengthGlyphIsOneTheStrikeDoesNotCarry`. What settles
  it besides the reference is the specification - the difference between
  consecutive offsets is the data size - and FreeType's source, whose format 1 and
  format 3 arms do the same comparison under the comment "missing glyph". The rule
  is per index format, not per length: formats 1, 3 and 4 state sizes as
  differences between offsets and a zero difference means no bitmap, while 2 and 5
  state one constant size whose zero is a statement about every glyph they cover.
  A mutation exempting format 4 escaped the whole suite until a case was written
  for it.
- **Two guards answering one question left the second unreachable.** The parse
  checked that `numSizes * 48` bytes were present *and* checked each field read,
  and the first refused exactly the inputs the second would have - so the
  per-strike arm could never be seen to work. The bulk check is gone; what bounds
  the allocation is `max_strikes`, which is the cap that matters, and the sweep
  now cuts a `bitmapSizeTable` to all 48 of its lengths.
- **`GFNT_Limits::max_strikes` had never been read.** It was declared in phase 0
  with a value of 256 and nothing consulted it, which is the
  `unread-table-constants` shape in a field rather than a table.
- **The memo helper leaked a losing parse, and this is the first memo that could
  tell.** `gfnt_table_cached()` parses with no lock held - deliberately, because
  one table's parse legitimately needs another's and a non-recursive mutex held
  across that deadlocks - so two threads may parse one table and only one
  publishes. The loser's scratch was dropped. That was invisible for every memo
  before this one: `head`, `hhea`, `OS/2`, `post`, the numGlyphs minimum, the
  `cmap` choice and `CFF ` own nothing but offsets into the blob, and the bitmap
  containers' and Type 1's arenas are built during the *load*, where there is one
  thread. `EBLC` is the first memo that is both lazy and owning. The helper takes
  a release hook now, required of any memo whose type owns memory, and §15.3 says
  so.
  - **The test for it could not see the leak until the race was forced.** Eight
    threads over `strikes.ttf` raced zero times in thirty-two passes - spawning a
    thread takes longer than parsing 152 bytes - so removing the hook changed
    nothing and the test passed either way. It needs a barrier releasing the
    threads together *and* a font with 256 strikes to make the parse long enough
    to overlap, and it counts how many passes actually raced so that a run which
    serialised reports a skip rather than a pass.
  - **And the instrument could not count.** `FailingAllocator` keeps plain
    `size_t` counters, which is right for every other sweep in the suite and wrong
    across eight threads: it reported a live count of -1 with the code correct and
    7 with it broken, from the same unsynchronised increments. The figure that
    matters came from an atomic counter written for this test.

**`EBDT`'s glyph data is built, as of 2026-10-01**: index subtable formats 1-5
and image formats 1, 2, 5, 6 and 7, so an `EBLC` face's glyphs come back as
::GFNT_BitmapGlyph through the same accessor a PCF's do. The index format says how
to find a glyph's bytes and the image format says what those bytes are, and the two
are **independent axes** - a reader that conflated them would work on the one
pairing that is 97.8% of the real population and fail on the rest.

- **Bit-aligned rows are widened and then go through the same path as every other
  container.** Image formats 2, 5, 7 and 9 pack the next row at the next *bit*;
  1, 6 and 8 start each row on a byte. `EBDT` is MSB-first with no scan unit, so
  the byte-aligned forms are `gfnt_bitmap_build_glyph()`'s identity case and the
  bit-aligned ones need one widening pass first.
- **A glyph is absent, present, or corrupt** - three states on a record, not two.
  A strike is sparse over the face's glyph count, so "this strike has no bitmap for
  that glyph" is a different fact from "that glyph's bitmap is empty", which a space
  legitimately is; and M11 means one unreadable glyph must not condemn the strike it
  is in. The first draft returned the failure from the strike parse, which made one
  wrong offset in a 27,000-glyph strike lose all 27,000 - caught because it also
  made a *correct* glyph of the same strike unreadable.
- **Grey strikes are listed and their glyphs are refused.** The strike list reports
  a bit depth of 2, 4 or 8 honestly, because that is what the table says; every row
  in this library is one bit per pixel, from `GFNT_BitmapRecord::stride` through the
  widening to `gfnt_coverage_from_bitmap()`, so the glyph data is declined by name
  rather than unpacked wrongly.

What that cost in findings, all of them about what a test could see:

- **A fixture 8 pixels wide cannot tell the two alignments apart.** At any width
  that is a multiple of eight, bit-aligned and byte-aligned rows are the *same
  bytes* - so a mutation routing image format 2 through the byte-aligned path passed
  the entire suite. `strike-formats.ttf` is 11 by 7 for that reason, and the comment
  that predicted the hole was in the test before the mutation found it.
- **The golden gate rendered one strike of three.** Its driver asked for strike 0,
  which was right while every strike container had exactly one, so two thirds of a
  three-strike fixture's pixels were never checked on a big-endian target. Both
  drivers iterate every strike now, and the ppem column already distinguished them.
- **Which driver produced a line was guessed from the file extension.** `.pcf`,
  `.bdf`, `.psf`, `.hex` meant "pixels" and anything else meant "paths" - and an
  sfnt with `EBLC` strikes is a `.ttf` whose pixels are committed. The cross-build
  rendered it as outlines and produced 422 lines the committed file does not have.
  Both checkers read the file's own section marker now, which cannot drift from the
  file the way a heuristic about names can.
- **`WITH_STRIKES` and `NO_OUTLINES` had been one list.** "Has a strike" and "has
  no outlines" named the same fixtures until an sfnt had both, and collapsing them
  again would have asserted that a font with both draws nothing.
- **A result code was overwritten with a constant.** `gfnt_face_glyph_bitmap()`
  returned `ERR_UNSUPPORTED` for every failure of the strike count, which was right
  while the only such failure was "this library cannot enumerate them". An `EBLC`
  parse can also run out of memory, and that arrived as UNSUPPORTED carrying an
  out-of-memory message - a code and a diagnostic disagreeing, which is worse than
  either being wrong alone.

**The strike differential is built, as of 2026-10-01**: `eblc_diff.py` against
fontTools **and FreeType**, over the whole Debian population of this table and
every strike fixture. Until it, every claim in the two blocks above rested on
fixtures this repository wrote and a reference reading them back.

**17,085,462 fields over 40 faces against fontTools and 17,539,615 over 41
against FreeType, 0 disagreements each**, exhaustively - every glyph of every
strike, not a stride - over 36 fonts.

**Two references, because each alone has a hole the other covers.** This is the
whole argument for the second oracle image, and it is not redundancy:

- fontTools parses every field and **composes no image**, so a composite's pixels
  were this repository's arithmetic on *both* sides of the comparison - the one
  thing a clean differential must not leave looking checked. FreeType composes,
  and `ttsbit.c` is where this library's placement rule came from, so the rule now
  has a reader that is not the document it was taken from. Every pixel of every
  composite in `strike-composite.ttf` agrees.
- fontTools **cannot parse `mona.ttf`** at all. FreeType reads all three strikes:
  346,780 protocol lines, 28 of which differ and none a pixel. "Read by this
  library and nobody else" is now true of nothing in the population.
- FreeType in exchange answers less, and **says so in its own output** rather than
  being exempted by a list here. It reports no per-strike bit depth; it reports a
  strike's baseline only for a face it judges bitmap-only, because
  `tt_size_select` prefers the scaled outline's for any other; it cannot separate
  an absent glyph from a corrupt one, or - on a bitmap-only face - from an empty
  one, because `ttgload.c` turns a missing glyph there into whitespace built from
  `hmtx`; and it **fills a stated advance of zero** from `hmtx` for a renderer's
  benefit. Each is a `census unanswered`, `census coarse` or `census fills` line
  from the driver, and the differential narrows exactly what the reference
  disclaims. A reference that stops disclaiming a key is compared on it from that
  run onward, which is the direction this has to fail in.

**Both arms of `FT_IS_SCALABLE` were a bug in the driver's first draft, and both
printed plausible numbers.** It read `size->metrics.ascender` for every face and
reported `ascent 11` for a mona.ttf strike whose byte says 10 - not a disagreement
about `EBLC`, but one reader answering a different question in the same units. And
it trusted a successful load to mean the strike carried the glyph, which on a
bitmap-only face it does not. `FT_IS_SCALABLE` is FreeType's judgement rather than
"has a `glyf` table": Wine's `system.ttf` has one and is bitmap-only by that test,
which is how 191 glyphs of its 18 ppem strike arrived as whitespace the table does
not contain.

**The version is pinned to the source that was read.** `src/bitmap/ebdt.c` cites
`ttsbit.c` for the composite placement, so the oracle is that code: 2.14.3, built
from a tarball pinned by a SHA-256 that Savannah and SourceForge independently
serve. The compound loader is unchanged from Debian's 2.13.3, which is worth
knowing on its own, so the citation names both. A source release also has no
expiry, unlike an apt pin into a distribution, and this is the one gate here whose
disagreement would mean a defect in this library.

- **It is a gate with no `-exhaustive` variant, deliberately.** Every other
  differential here samples because its corpus is 329 fonts; this one's is 36 and
  it runs in two minutes, so a strided default would leave the format's only real
  population sampled for no saving worth having.
- **The three glyph counts are over every glyph whatever the stride.** A stride
  samples pixels; a strike's glyph *set* is what the whole index subtable walk
  decides. Both mutations that moved a glyph's offset by one entry were caught by
  `present` and `corrupt` disagreeing before any pixel was compared - which is
  the check that survives a developer running `--stride 997`.
- **The population must not be chosen by either reader.** `fonttools-corpus-ebdt`
  reads a table directory with `struct` and opens nothing, because selecting with
  the reader under test lets a reader that lost `EBLC` support compare nothing and
  pass, and selecting with the reference drops `mona.ttf` - the one font the two
  disagree about being *readable*. The same program picks the fixtures, so a new
  strike fixture joins the differential by existing.
- **A font a reference declines is an assertion, not a skip**, and the table of
  them is now per reference. `mona.ttf` is named with the error fontTools must fail
  with; **FreeType's table is empty**, which is the assertion that every font in
  the population must reach it. If a future fontTools reads `mona.ttf`, the gate
  fails and says to move it to that reference's compared population; if it fails
  differently, the gate says that too; if FreeType declines anything at all, the
  gate names it. All of those arms were planted and seen to fire.
  - The "ours alone" line - what *this* library read of a face nothing compared -
    now prints only for a face **no** reference read. With one reference a decline
    and an unread face were the same thing; with two they are not, and `mona.ttf`
    is exactly the case that separates them, so printing "read by one reader and
    nobody else" beside it would now be false.
- **A strike-level key no face answered is a comparison that stopped happening**,
  and that is a guard of its own. FreeType answers the baseline only for a
  bitmap-only face, so that whole arm rests on which fonts the corpus holds - and
  the `.otb` files were invisible to the corpus list until it stopped selecting by
  file extension. Drop every bitmap-only face and the gate fails naming the
  packages; drop only the `.otb` files and it does not, because Wine's fonts are
  bitmap-only by FreeType's test too. Both of those were run.
- **The report names the cells of the grid the run visited**, from fontTools'
  census: `(2,5)` 54,268 subtables, `(1,7)` 1,739, `(1,2)` 850, `(3,1)` 50, and
  one each of `(1,1)`, `(3,6)`, `(4,2)`, `(5,5)`, `(1,8)` and `(1,9)`. Index
  formats **4 and 5** and image formats **8 and 9** are the fixture-only cells
  now; `(3,1)` and `(1,2)` came with the widened population. It also prints that
  191 strikes had `flags` of 1 and a depth of 1 and none had anything else, so the
  vertical `sbitLineMetrics` arm and every grey depth are fixture-only in a number
  rather than in a sentence.
- **40 faces over 36 distinct table extents.** `uming.ttc`'s four faces name the
  *same* `EBLC` and `EBDT` byte range, so three of those four re-check the
  collection path rather than the format, and the report prints both numbers so
  that 17 million fields cannot be read as more evidence than they are.
- **A run that compares nothing fails.** An image rebuilt without the two font
  packages still answers its version probe, so the corpus would come back empty
  and every number above would be zero - and a clean report of nothing reads
  exactly like a clean report of everything. The gate fails if no face was
  compared, and fails if every face compared was a fixture.

Adding two packages moved every differential's denominator, so all of them were
re-measured the same day and all are clean:

| gate | result, 2026-10-01 |
| --- | ---: |
| `check-oracle-eblc` | 6 faces, 650,980 glyphs, 7,246,262 fields, **0** |
| `check-oracle-ttx` | 362 faces, 349,372 fields, **0** (1 named skip: `mona.ttf`'s `OS/2` is short too) |
| `check-oracle-cmap` | 329 fonts, 634,109 codepoints, **0** |
| `check-oracle-glyf` | 316 fonts, 42,144 glyphs, 3,094,387 fields, **0** |
| `check-oracle-cff` | 47 fonts, 4,268 glyphs, 25,530 fields, **0** |
| `check-oracle-bitmap` | 239 fonts, 10,639 glyphs, 230,300 fields, **0** |
| `check-golden` | 6,421 renderings x 3 big-endian targets, **0** |

`mona.ttf` is compared by `glyf_diff` without complaint, which is worth noting
beside the three tables of it the reference cannot read: the font is short in
several places and sound everywhere else.

**And then the population turned out to be sixteen times larger**, so every
differential's denominator moved again the same day. Twelve more packages, the
sfnt corpus from 329 fonts to 485, and the embedded-strike corpus from 2 to 33:

| gate | result, 2026-10-01, over the full population |
| --- | ---: |
| `check-oracle-eblc` | vs fontTools 40 faces, 17,085,462 fields, **0**; vs FreeType 41 faces, 17,539,615 fields, **0** |
| `check-oracle-ttx` | 519 faces, 573,544 fields, **0** |
| `check-oracle-cmap` | 485 fonts, 1,128,934 codepoints, **0** |
| `check-oracle-glyf` | 473 fonts, 79,290 glyphs, 5,787,773 fields, **0** |
| `check-oracle-cff` | 47 fonts with charstrings of 534, 4,268 glyphs, 25,530 fields, **0** |
| `check-oracle-bitmap` | 239 fonts of 240, 10,639 glyphs, 230,300 fields, **0** |
| `check-golden` | 6,431 renderings x 3 big-endian targets, **0** |

Three of those were **not** clean on the first run, and all three were the
reference doing something other than reading the font:

- **`ttx_diff`, 9 fields:** three fonts store **empty** `post` glyph names - a
  Pascal string of length zero - and fontTools substitutes `glyph00800`, because
  its glyph order has to be a set of unique non-empty keys. Same class as the
  duplicate-name rename it already allowed, and narrowed the same way.
- **`ttx_diff`, 4 fields:** `Konatu.ttf` stores a `head.created` and `modified` of
  **zero**, and fontTools decides that is too low to be seconds since 1904 and
  reports it as though it were a Unix timestamp. It says so on its own stderr while
  doing it, so the adapter now captures that warning and emits
  `sanitised.head.created`, and the differential skips exactly the fields the
  reference admits it rewrote. An exemption list here would have gone on excusing
  the field after a fontTools release stopped needing it.
- **`glyf_diff`, 5 paths:** `UKIJTughra.ttf` has contours that **end in two
  coincident on-curve points** and begin off-curve, so the contour's start is one
  of an identical pair and the two readers pick different ones. One then walks from
  one duplicate to the other and emits a **zero-length line**; the other starts at
  the far one and emits none. Rotation could not reconcile that, because the
  segment *counts* differed. Both sides now drop a line to the point they already
  stand on, which is shape-preserving - no ink, no point moved - and the count
  (11,168 over the corpus) is printed rather than silent.

Each of those three allowances was planted and seen to fire. One clause did not:
the invented-name check also requires the reference's ordinal to be *this* glyph's
index, and making that unconditional changes no number in the gate, so it is a
precaution rather than a tested one. Said in the docstring rather than implied.

**And then the sfnt corpus stopped selecting by file extension too, as of
2026-10-01.** It was 485 fonts against the EBDT list's 490 - one corpus chosen by
content and one by name, in the same image - and closing that took the sfnt corpus
to 490 and moved four denominators:

| gate | before, by extension | after, by magic |
| --- | ---: | ---: |
| `check-oracle-ttx` | 519 faces, 573,544 fields | 524 faces, **579,860** fields, **0** |
| `check-oracle-cmap` | 485 fonts, 1,128,934 codepoints | 490 fonts, **1,141,468** codepoints, **0** |
| `check-oracle-glyf` | 473 fonts, 5,787,773 fields | 473 fonts, 5,787,773 fields, **0**, and 5 declared bitmap-only |
| `check-oracle-cff` | 47 of 534 fonts, 25,530 fields | 47 of **539**, 25,530 fields, **0** |

The five fonts are the `.otb` faces, and they paid for the change immediately:

- **They found a defect**, the `loca` that indexes nothing (§7.3). It had been
  there since `loca` was read, and no amount of reading the code had found it,
  because the five fonts that provoke it were the five the corpus could not see.
- **`glyf_diff` was skipping them on a reference crash.** fontTools raises
  `KeyError: '.notdef'` on a `glyf` whose `loca` indexed no glyphs, and the
  differential's blanket "the reference exited non-zero, skip the font" turned that
  into one line among thirty-five ordinary `no glyf table` skips. Before the
  corpus widened, every font that clause had ever excluded was a *fixture* that is
  not an sfnt at all, so the clause had never once been wrong; the first real font
  it swallowed arrived with the five. The adapter now reports fontTools' own state
  - it loaded no glyphs and warned about `loca` while doing it - and the
  differential **asserts the agreement before skipping the comparison**: this
  library must refuse the face as unsupported, and reading an outline, or refusing
  it as *corrupt*, is a disagreement it prints and counts.

  The refusal *kind* is the assertion and that is the whole point of it. The old
  behaviour refused every glyph too, so a check for "did this library refuse" would
  have passed and let the defect straight back in. Reverting the fix with the
  assertion in place reports five disagreements naming the wrong answer.
- **Nothing else moved.** `eblc_diff`, `bitmap_diff`, `check-golden`,
  `check-fixtures` and `check-vectors` are identical, which is what a corpus change
  that admitted exactly five files should do.

**The blanket skip is a gate now, as of 2026-10-02.** `tools/oracle/unskippable.py`:
**a file the corpus selector calls an sfnt may not leave a differential's
denominator because something failed.** It is one rule in one place, called by
`ttx_diff`, `cmap_diff`, `cff_diff` and `glyf_diff`, and it took a second finding
to write.

Each of those caught a `Skip` per font, printed it, and carried on. That is right
for a *stated* reason - no `CFF `, no `glyf` - and it is how a font disappears when
the reason is "the reference exited non-zero": the font leaves the denominator, one
line joins thirty-five others, and the total is exactly as clean as if the font had
agreed. The clause had never once been wrong, because every font it had excluded
was a fixture that is not an sfnt at all.

- **`ttx_diff` was dropping `mona.ttf` whole.** Its `OS/2` states version 2 in 86
  bytes, which is a version 1 length, and fontTools raises `struct.error` reading
  the version 2 addition. Because `lazy=True` decodes a table where it is first
  touched, that one short table ended the adapter - so **every** field of that
  font, 7,300 of them, had been out of this gate since the gate existed.
  `fonttools_tables.readable()` now reports `unreadable.<table>` and carries on,
  which puts the failure where it belongs: on one *table*, not on the font.
- **And the agreement about that table is asserted, not assumed.** This library
  refuses a short `OS/2` as corrupt and reads the rest; if it had read a table the
  reference cannot, that is a field with one reader, which is counted and named
  rather than left looking like agreement.
- **Comparing `mona.ttf` then found 7,225 disagreements, and they were the
  reference generating names.** Its `post` is format 1.0 - "the glyph set is the
  standard Macintosh ordering", 258 names - over 7,225 glyphs, so the table
  contradicts itself. fontTools discards it and derives a name per glyph from the
  `cmap`, announcing that on its own stderr; this library reports the standard
  order for the 258 the format names and nothing past them, which is also
  `tt_face_get_ps_name`'s reading. Captured from the warning, like the `head` date
  above, so the allowance expires when the warning does.

The gate's shape, and each part of it was paid for:

- **The corpus selector decides what an sfnt is**, not this file. A real font is one
  because `fonttools-corpus` put it in a corpus; a fixture is one because that same
  program, run over `tests/data/fonts`, says so. No second magic test to drift from
  the one in the image - which is the mistake that produced two disagreeing corpus
  lists to begin with (§14.5).
- **A declaration is an assertion in both directions.** `outline-broken-loca.ttf` is
  the one entry: `loca` names a glyph past the end of `glyf`, which is the whole
  point of the fixture. If it ever stops being skipped the gate fails too and says
  to remove the entry, because an exemption that cannot expire is how a gate goes
  quiet.
- **Planted in all four, and each was seen to fail.** Making the adapter re-raise
  puts `mona.ttf` back in the skip list and `ttx_diff` exits 1 naming it; removing
  the declaration fails `glyf_diff` in both directions at once; a planted reference
  failure on one real font fails `cmap_diff` and `cff_diff`, neither of which has
  anything to fire on in the population today. The negative control is that a
  non-sfnt skip - `bare.cff` and the PCF, BDF, PSF and `.hex` fixtures, which reach
  every differential because a fixture joins one by existing - does not fail any of
  them.

**`EBSC` is read, as of 2026-10-01**: ::gfnt_face_scaled_strike_count() and
::gfnt_face_scaled_strike_at(), over the eleven Debian faces that have one. §7.5
has the three reasons nothing here scales a pixel; what the gate adds is that the
records themselves are compared - 22 fields per face that fontTools reads
independently, including which strike each substitute ppem resolves to, so
agreement there says the two sides agree about the record *and* about every
strike's ppem.

- **It is one reader deep and the report says so.** FreeType reads no `EBSC`, so
  its driver prints `census unanswered` for all seven keys and the count, and that
  arm compares nothing here. A table with one reference is exactly the situation in
  which implementing the *unspecified* half would be unfalsifiable, which is what
  decided the shape.
- **Every refusal is a unit test, because the population has none of them.** A
  record offering zero pixels, one deferring to a size no strike has, one matching
  a substitute on one axis only, and one deferring to its own size. Eight mutations
  planted in `ebsc.c`, all eight caught by name.
- **The direction of the baseline was a bug in the first draft**, and a plausible
  one: a `BitmapScale` states no `flags`, so the draft chose between its two
  `sbitLineMetrics` by testing whether the horizontal pair was non-zero. That is
  not a rule the format has, and it answers "vertical" for a horizontal strike
  whose ascent and descent are legitimately zero. The substitute strike's flags are
  the only statement of the direction there is.

**A positive `descender` is resolved against `minAfterBL`, as of 2026-10-01.**
The specification does not state the sign of `sbitLineMetrics.descender`, and the
population writes it both ways: 30 faces negative, **Anonymous Pro's four
positive** with a `minAfterBL` of -2, and two zero. This library reported the byte,
so for those four it answered a `descent` of **+2** - against ::GFNT_Strike's own
documented convention, which says negative. A caller that trusted the
documentation put the descenders above the baseline.

`minAfterBL` is the same quantity measured a second way in the same record
("largest ink extent below the baseline"), so where the two disagree about
direction and it has committed to one, that is the statement to follow. FreeType
does the same comparison in `tt_face_load_strike_metrics` and comments it "fuzzy
wording in the EBLC documentation". The rule is deliberately narrow: a positive
descender whose `minAfterBL` is **not** negative is left alone, because there is no
second statement to prefer and flipping it would invent a direction.

Three things about how this is checked, because the obvious versions of each are
wrong:

- **The adapter must not apply the rule.** fontTools reports the byte, and an
  adapter that resolved it the way this library does would agree by construction
  and check nothing. It emits the two bytes instead, as a census line, and
  `eblc_diff` derives the expected descent from *those* - so the rule is checked
  against values the reference read on its own.
- **FreeType resolves it itself**, so for the faces where it reports a baseline at
  all - the bitmap-only ones - `descent` is compared directly and the agreement is
  real rather than arranged.
- **The narrow clause needed a unit test**, because dropping it changes no number
  in the whole population: nothing in Debian pairs a positive descender with a
  `minAfterBL` that is not negative. That mutation escaped the suite until a case
  was written, and the case cannot come from a real font. A third mutation -
  `>= 0` instead of `> 0` - escapes and should: negating zero is zero, so it is an
  equivalent mutant rather than a gap.

This was found while writing `EBSC`, whose records carry the same
`sbitLineMetrics` and inherited the same bug.

**`EBDT`'s composites are built, as of 2026-10-01**: image formats 8 and 9, so
every image format the specification defines except the two it calls obsolete is
read. A composite is a list of other glyphs of the same strike, each OR-ed into
the composite's own box at a signed pixel offset; nothing about that reaches the
public interface, because what comes back is composed pixels and a caller cannot
tell one from a glyph that stored its rows.

- **There is no second reader of these pixels anywhere.** Nothing in Debian has a
  composite - `uming.ttc` and `mona.ttf` between them carry none - and fontTools
  parses the component list without composing the image. So the gate is an
  identity: `strike-composite.ttf` pairs every composite with a plain glyph of the
  same strike that draws the same pixels, drawn from the generator's own
  arithmetic, and a transcription slip shows as two glyphs of one strike
  disagreeing. What fontTools *does* check is real and is the half that matters
  most: the component lists and their offsets come back identical, which is what
  pins **format 8's pad byte** - skip it and `numComponents` is read from the high
  half of the count.
- **The semantics came from FreeType's source, not from the specification's
  wording.** "Position of component left" does not say in what space or which way
  y runs. `tt_sbit_decoder_load_compound()` settles it: destination pixels, y
  down, OR-ed, the component's own bearings unused - so the three leaves of the
  fixture have bearings of (3,4), (-2,2) and (7,6) against the composites' (1,7),
  and a reader that positioned by them draws a different glyph.
- **A cycle is named rather than left to the depth cap**, by walking the chain of
  glyphs currently being painted. The cap alone would answer `ERR_LIMIT` after
  sixteen levels for `A -> B -> A`, which is true and useless: a caller can act on
  a limit by raising it and would raise it forever. `glyf` named only the direct
  cycle - the same defect in the other composite reader - and was recorded here
  rather than fixed in passing; it has since been given this same walk, which both
  readers now reach through `src/core/chain.h` (§7.3). The chain is the glyphs
  *open* and not the glyphs *drawn*, and neither reader had a test that said so:
  swapping either for a visited set would have refused a composite that draws one
  glyph twice while passing every cycle test there was.
- **The canvas is a second scratch buffer, and it had to be.** A composite OR-s
  into one destination while each component's rows are normalised through the
  builder's existing row buffer on the way in; one buffer for both would have each
  component overwrite the composite it is being drawn into, and would do it
  invisibly, because the *first* component would still look right.

What that cost in findings:

- **A mutation that loosened a bounds check by one byte passed the whole suite.**
  Setting format 8's consumed-byte count to five instead of six leaves the
  *reading* correct - the reader has advanced past the pad either way - and only
  slackens the length check. Every refusal case in the composite table was a
  format 9 composite, so nothing exercised format 8's bound at all. The table has
  a format 8 case now, one byte short of its component.
- **A census line's keyword collided with another's.** `eblc_diff`'s report
  parses the reference's census by first word, and a new `census strike …
  composites …` line was read as the `census strike … flags …` line - so the
  report said a strike had `flags 4` and a bit depth of 6, which were the
  composite counts wearing those names. The numbers were nonsense and the table
  they printed still looked like a table.
- **Three fuzz seeds from the two commits before this one were never in the
  repository.** `tests/fuzz/corpus/.gitignore` excludes everything and re-admits
  `*.seed`, so that libFuzzer's findings stay out while the seeds go in; the EBLC
  seeds were named `seed-<fixture>.ttf`, which that pattern hides silently. They
  worked for whoever wrote them and did not exist for anybody else, and a figure
  recording half a million clean runs over one of them was a figure about a file
  no clone had. `make check-seeds` is now in `TEST_GATES` and fails on a file under
  the corpus whose name begins with `seed`, which is the spelling that was wrong.
- **`hasattr` on a fontTools bitmap glyph damages it.** Probing for
  `componentArray` to decide whether a glyph is a composite made a *format 1*
  glyph's metrics unreadable afterwards, and the failure surfaced on a different
  line than the probe: `BitmapGlyph.__getattr__` decompiles on a miss and consumes
  `self.data` doing it. The adapter decides from the subtable's `imageFormat` now,
  which is a fact about the font rather than about the object model.

**Remaining implementation gaps (current):** the autohinter (§8.5), and the cases §8.5.1 lists as not matching FreeType;
`FeatureVariations` condition format 2; multibyte Macintosh and Microsoft
`name` encodings; native Windows and macOS font enumeration; `JSTF`
and the AAT features listed in §9;
PDF-specific writing helpers; and `COLR` v1 compositing and SVG drawing/rewriting.
Layout gaps are listed in §10.7 and the browser comparison limits in §10.8.
WOFF 2 collection
writing is implemented (§12.4). The formats and features in §16 remain
first-release non-goals. These statements supersede the earlier phase notes in
this section, which record implementation history rather than current status.

An outline and coverage differential against FreeType's `ftgrays` remains a
possible strengthening of the oracle suite; current coverage includes the
fontTools outline comparison, an independent coverage sampler, and golden
renderings on three big-endian targets.

---

## References

- OpenType Specification 1.9 (Microsoft), and the Apple TrueType Reference
  Manual, for every sfnt table named above; the OpenType Layout Common Table
  Formats; the OpenType Font Variations Overview.
- X11 *Bitmap Distribution Format 2.1* and Adobe Technical Note #5005 (the BDF
  specification); the PCF format as documented in `libXfont`'s `pcfread.c`,
  `pcf.h` and `bdfToPcf`; `psf(5)` from `kbd` and `psf2.h` in its sources; GNU
  Unifont's `unifont-hex(5)` and its manual's "The .hex Format".
- Adobe Technical Note #5176 (The Compact Font Format), #5177 (The Type 2
  Charstring Format), #5015 (Type 1 Font Format supplement), the *Adobe Type 1
  Font Format* book; #5004 (AFM); the Adobe Glyph List and its specification.
- WOFF File Format 1.0 and WOFF File Format 2.0 (W3C Recommendations).
- CSS Fonts Module Level 4 (matching); CSS Text Module Level 3 (`line-break`,
  min/max-content); CSS Inline Layout Module Level 3 (line metrics).
- UAX #9, #14, #24, #29 and the OpenType script development specifications
  (Arabic, Indic, USE), via `unicode`.
- HarfBuzz's documentation of clusters, `unsafe_to_break`, and its shaper
  pipeline; FreeType's `ftgrays.c` and the libart rasteriser it descends from;
  fontTools' `subset` and `fontBuilder` modules.
- PDF 32000-1:2008 §9.6-9.10 (simple, composite and Type 3 fonts, font
  descriptors, embedded font programs, `ToUnicode`).
- SIL Open Font License 1.1, in particular the Reserved Font Name clause; the
  Bitstream Vera licence; Apache-2.0.
- `libs/chron/documentation/design.md`
  §8.5, §8.6, §12; `libs/unicode/documentation/design.md`;
  `libs/cjelly/docs/Overview.md` §8 and §18, `docs/semantics.md`, and
  `docs/CurrentTask.md` Task 3.2.
