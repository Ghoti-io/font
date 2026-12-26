# Ghoti.io Font

Open a font file and use what is in it. Font tells you which glyph draws a
character, turns text into positioned glyphs in the scripts of the world, and
gives you each glyph as an outline or as pixels. It can also find the fonts
installed on a computer, and write new font files.

It is written in C17, works from C++, and is part of the
[Ghoti.io suite](https://github.com/Ghoti-io/suite). It works on one line of text
at a time. To break text into lines and paragraphs, use
[Ghoti.io Layout Inline](https://github.com/Ghoti-io/layout-inline), which is
built on this library.

**Contents:** [A first look](#a-first-look) · [Get it](#get-it) · [What's in the box](#whats-in-the-box) · [More examples](#more-examples) · [Good to know](#good-to-know) · [Learn more](#learn-more) · [Platforms](#platforms-and-status) · [Working on Font](#working-on-font)

## A first look

This program, `letter.c`, draws one letter in the terminal:

```c
#include <ghoti.io/font/font.h>
#include <ghoti.io/font/raster.h>
#include <stdio.h>

int main(int argc, char ** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: letter FONT-FILE\n");
    return 2;
  }

  GFNT_Error err = {0};
  GFNT_Blob * blob = NULL;  // The bytes of the file.
  GFNT_Face * face = NULL;  // One font in it.
  GFNT_Coverage pixels = {0};
  uint32_t glyph = 0;

  // Draw 'g' at 16 pixels.
  if (gfnt_blob_create_file(argv[1], NULL, NULL, &blob, &err) != GFNT_OK
      || gfnt_face_load(blob, 0, NULL, NULL, &face, &err) != GFNT_OK
      || gfnt_face_glyph_for_codepoint(face, 'g', &glyph, &err) != GFNT_OK
      || gfnt_face_render_glyph(face, glyph, 16, NULL, NULL, &pixels, &err)
          != GFNT_OK) {
    gfnt_error_dump(&err, stderr);
  }

  for (uint32_t y = 0; y < pixels.height; y++) {
    for (uint32_t x = 0; x < pixels.width; x++) {
      // Each pixel is 0 (empty) to 255 (full).
      putchar(" .:-=+*#%@"[pixels.data[y * pixels.stride + x] * 9 / 255]);
    }
    putchar('\n');
  }

  int status = pixels.data ? 0 : 1;
  gfnt_coverage_destroy(&pixels);
  gfnt_face_free(face);
  gfnt_blob_destroy(blob);
  return status;
}
```

With DejaVu Sans it prints:

```
  -#%#.**
 :%= .*#*
 #*    %*
 %=    #*
 @-    **
 %=    #*
 #*    %*
 :%= .+#*
  -#%#.**
       %=
  +. .+%.
  -#%%*.
```

## Get it

Font comes with the Ghoti.io suite. Follow the
[suite's instructions](https://github.com/Ghoti-io/suite) to build and install
the libraries, then compile your program with:

```bash
cc -o letter letter.c $(pkg-config --cflags --libs ghoti.io-font-0)
```

The suite's "Use a library in your program" section covers the setup this
command needs.

## What's in the box

### Font files

| Kind | Read | Write |
| --- | --- | --- |
| TrueType and OpenType (`.ttf`, `.otf`), including variable fonts | yes | yes |
| Collections (`.ttc`) | yes | yes |
| Web fonts (WOFF, WOFF 2) | yes | yes |
| Type 1 (`.pfa`, `.pfb`) and bare CFF | yes | rewrap only |
| Bitmap fonts (BDF, PCF, PSF, `.hex`) | yes | yes |

A font compressed with gzip opens like any other.

### Common tasks

| I want to... | Header |
| --- | --- |
| Open a font file | [`blob.h`](include/ghoti.io/font/blob.h), then [`face.h`](include/ghoti.io/font/face.h) |
| Find the glyph for a character | [`cmap.h`](include/ghoti.io/font/cmap.h) |
| Turn text into positioned glyphs | [`shape.h`](include/ghoti.io/font/shape.h) |
| Freeze a variable font at one setting | [`write.h`](include/ghoti.io/font/write.h): `gfnt_write_instance()` |
| Draw a glyph as pixels | [`raster.h`](include/ghoti.io/font/raster.h) |
| Get a glyph's outline | [`outline.h`](include/ghoti.io/font/outline.h) |
| Get widths, line heights and other measurements | [`metrics.h`](include/ghoti.io/font/metrics.h) |
| Read the font's name | [`name.h`](include/ghoti.io/font/name.h) |
| Set the weight or width of a variable font | [`variation.h`](include/ghoti.io/font/variation.h) |
| List the installed fonts | [`discover.h`](include/ghoti.io/font/discover.h) |
| Pick a font by family, weight and style, as CSS does | [`match.h`](include/ghoti.io/font/match.h) |
| Read color glyphs, such as emoji | [`color.h`](include/ghoti.io/font/color.h), [`bitmap.h`](include/ghoti.io/font/bitmap.h) |
| Draw text through the suite's scene graph | [`scene.h`](include/ghoti.io/font/scene.h), [`scene_color.h`](include/ghoti.io/font/scene_color.h) |
| Make a smaller font holding only some glyphs, or convert formats | [`write.h`](include/ghoti.io/font/write.h) |
| Lay out mathematics | [`math.h`](include/ghoti.io/font/math.h) |

[`font.h`](include/ghoti.io/font/font.h) includes the headers for reading a font.
Include `shape.h`, `raster.h`, `outline.h`, `discover.h`, `match.h`, `write.h`
and the scene headers yourself when you need them.

## More examples

### Turn text into positioned glyphs

This is called shaping. It applies kerning and ligatures, joins Arabic letters,
and does what each script needs.

```c
#include <ghoti.io/font/font.h>
#include <ghoti.io/font/shape.h>
#include <stdio.h>

int main(int argc, char ** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: shape FONT-FILE\n");
    return 2;
  }

  GFNT_Error err = {0};
  GFNT_Blob * blob = NULL;
  GFNT_Face * face = NULL;
  GFNT_ShapedRun run = {0};
  const uint32_t text[] = {'A', 'V', 'A'};  // Unicode code points.

  int status = 0;
  if (gfnt_blob_create_file(argv[1], NULL, NULL, &blob, &err) != GFNT_OK
      || gfnt_face_load(blob, 0, NULL, NULL, &face, &err) != GFNT_OK
      || gfnt_face_shape(face, text, 3, NULL, NULL, &run, &err) != GFNT_OK) {
    gfnt_error_dump(&err, stderr);
    status = 1;
  }

  for (size_t i = 0; i < run.count; i++) {
    printf("glyph %u, then move %d\n", (unsigned)run.glyphs[i].glyph,
        (int)run.glyphs[i].x_advance);
  }

  gfnt_shaped_run_free(&run);
  gfnt_face_free(face);
  gfnt_blob_destroy(blob);
  return status;
}
```

With DejaVu Sans, the first two letters move the pen less than the last,
because each is pulled toward the letter after it:

```
glyph 36, then move 1270
glyph 57, then move 1270
glyph 36, then move 1401
```

With `NULL` options the text is shaped as Latin, left to right. For other scripts,
fill in a `GFNT_ShapeOptions`; `gfnt_shape_script_of()` finds the script of a text.
For text that mixes directions, or needs more than one font, use
`gfnt_faces_shape_bidi()`.

The distances are in font units. Multiply by the size you want and divide by
`gfnt_face_units_per_em()`.

### Find an installed font

```c
#include <ghoti.io/font/discover.h>
#include <ghoti.io/font/match.h>
#include <stdio.h>

int main(void) {
  GFNT_Error err = {0};
  GFNT_FontSet * fonts = NULL;
  if (gfnt_fontset_scan_system(NULL, 0, NULL, &fonts, &err) != GFNT_OK) {
    gfnt_error_dump(&err, stderr);
    return 1;
  }

  const char * families[] = {"Helvetica", "DejaVu Sans"};
  GFNT_FontQuery query;
  gfnt_fontquery_init(&query);
  query.families = families;
  query.family_count = 2;
  query.weight = 700 * 65536;  // Bold. The number is in 16.16 fixed point.

  GFNT_FontMatch match;
  bool found = false;
  if (gfnt_fontset_match(fonts, &query, NULL, &match, &found, &err)
      != GFNT_OK) {
    gfnt_error_dump(&err, stderr);
  }
  else if (found) {
    printf("%s\n", gfnt_fontset_at(fonts, match.index)->path);
  }
  else {
    printf("neither font is installed\n");
  }

  gfnt_fontset_free(fonts);
  return 0;
}
```

Open the path it prints with `gfnt_blob_create_file()`. The record's `index`
says which font to load when the file holds several.

There are many more programs in [`examples/`](examples), including
[`font-subset.c`](examples/font-subset.c),
[`font-instance.c`](examples/font-instance.c) and
[`font-instances.c`](examples/font-instances.c).

## Good to know

- **Free the face before the blob.** A face reads from the blob it was loaded
  from, so the blob has to live longer. One blob can serve several faces.
- **Outlines are in font units.** Call `gfnt_outline_scale()` before
  `gfnt_raster_outline()`, which refuses an outline that has not been scaled.
  `gfnt_face_render_glyph()` does both for you.
- **Bitmap fonts are measured in pixels.** They have no font units, so calls such
  as `gfnt_face_units_per_em()` report an error for them.
- **The pixels are coverage, not color.** Each is how much of the pixel the glyph
  fills. Row 0 is the top. `left` and `top` say where the picture sits from the
  glyph's origin, with y pointing up.
- **Hinting is on by default.** Glyphs are fitted to the pixel grid the way the
  font asks. Set `hint_mode` in `GFNT_RasterOptions` to change that.
- **A character the font lacks is glyph 0,** not an error. Glyph 0 is usually drawn
  as an empty box.
- **A missing table is an error, not an empty answer.** You get
  `GFNT_ERR_UNSUPPORTED`, and `GFNT_Error` says which table, where in it, and
  which glyph.
- **Copying the file is the safe default.** With `gfnt_blob_create_mmap()`, a file that
  is shortened while you use it can crash your program.
- **Threads can share a face** for reading.

## Learn more

- [Design](documentation/design.md): how each part works, what each format
  supports, and what is left out.
- [Development](documentation/development.md): how the source and the tests are
  arranged.

For the full reference, run `make docs` and open `docs/html/index.html`.

## Platforms and status

Font has not had its first release, so its API can still change.

Some things are not supported:

- Glyphs stored as SVG are read and handed to you, but not drawn.
- `COLR` color glyphs are described, or turned into a scene for another library to
  draw. `gfnt_face_render_glyph()` does not draw their colors.
- Matching reports when a font needs a made-up bold or italic, and how much, but
  drawing it is up to you.
- `JSTF` justification and parts of Apple's own layout tables are not applied.
- On Windows and macOS, font discovery looks in the usual directories. It does
  not ask the system's font service.

| Platform | State |
| --- | --- |
| Linux | The main platform, tested with every change |
| Windows | Built with MinGW, and tested less often than Linux |
| macOS | Has build support, but no confirmed test results |

## Working on Font

Font needs these libraries, which the suite installs for you:

- [CUtil](https://github.com/Ghoti-io/cutil): memory, files and arrays
- [Compress](https://github.com/Ghoti-io/compress): gzip, and the compression inside web fonts
- [Unicode](https://github.com/Ghoti-io/unicode): the properties of characters
- [Image](https://github.com/Ghoti-io/image): the PNG pictures inside color fonts
- [Shape Geometry](https://github.com/Ghoti-io/shape-geometry) and
  [Shape CPU](https://github.com/Ghoti-io/shape-cpu): turning outlines into pixels
- [Shape Scene](https://github.com/Ghoti-io/shape-scene): the scene graph that
  `scene.h` connects to

The tests also need [GoogleTest](https://github.com/google/googletest), and the
fuzzers need Clang.

From the directory that holds `suite/` and `libs/`, after a local install:

```bash
export PKG_CONFIG_PATH="$PWD/.local/share/pkgconfig"
make -C libs/font test PREFIX="$PWD/.local"
```

| Command | What it does |
| --- | --- |
| `make test` | Runs the tests |
| `make test-asan` | Runs them with memory and undefined-behavior checks |
| `make examples` | Builds the programs in `examples/` |
| `make check-oracle` | Compares the results with fontTools, FreeType and HarfBuzz (needs containers; run `make oracle-build` first) |
| `make check-golden` | Checks that other processor types draw the same pixels |
| `make fuzz` | Builds and runs the fuzzers |
| `make help` | Lists everything else |

**Installing two versions side by side.** `make BRANCH=-dev` builds a separate
copy whose package is `ghoti.io-font-dev`.

## License

LGPL-3.0-only. See [COPYING.LESSER](COPYING.LESSER) for the license, and
[COPYING](COPYING) for the GPL text it is written as additional permissions
on top of. The table of glyph names is generated from the Adobe Glyph List, whose
notice is in [agl-license.txt](documentation/agl-license.txt).

Contributions are not being accepted at this time; see
[CONTRIBUTING.md](CONTRIBUTING.md) for what is useful instead.
