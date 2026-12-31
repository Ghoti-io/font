#!/usr/bin/env python3
"""Write the seed corpus for the fuzz harnesses.

The seeds are generated rather than hand-written, and generated here rather
than committed as opaque blobs, because a seed nobody can read is a seed
nobody can tell has rotted.  Each is a valid input - libFuzzer's job is to
break them, and it starts from something that parses.

The first byte of every seed is the harness's options byte
(documentation/design.md section 14.2), so a seed is not just a font: it is a
font plus the caps to read it under.

This duplicates a little of tests/sfnt_builder.h on purpose.  A seed is an
input, not an expectation: if this file and the builder ever disagree about
the format, the seeds are still valid inputs and the tests are still the
authority.

Usage: fuzz-seeds.py [corpus-directory]
"""

import struct
import sys
from pathlib import Path

root = Path(__file__).resolve().parent.parent
corpus = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "tests/fuzz/corpus"

TRUETYPE = 0x00010000


def tag(text):
    return struct.unpack(">I", text.encode("ascii"))[0]


def checksum(data, is_head):
    total = 0
    padded = data + b"\0" * (-len(data) % 4)
    if is_head:
        padded = padded[:8] + b"\0\0\0\0" + padded[12:]
    for i in range(0, len(padded), 4):
        total = (total + struct.unpack(">I", padded[i:i + 4])[0]) & 0xFFFFFFFF
    return total


def font(tables, flavour=TRUETYPE):
    """An sfnt with the given {tag: bytes}, in sorted tag order."""
    items = sorted(tables.items())
    count = len(items)
    entry_selector = 0
    while (1 << (entry_selector + 1)) <= count:
        entry_selector += 1
    search_range = 16 << entry_selector
    out = bytearray(struct.pack(">IHHHH", flavour, count, search_range,
                                entry_selector, count * 16 - search_range))
    directory = len(out)
    out += b"\0" * (count * 16)
    for index, (name, data) in enumerate(items):
        while len(out) % 4:
            out += b"\0"
        offset = len(out)
        out += data
        struct.pack_into(">IIII", out, directory + index * 16, tag(name),
                         checksum(data, name == "head"), offset, len(data))
    return bytes(out)


def collection(fonts):
    """A ttcf whose faces each carry their own tables."""
    out = bytearray(struct.pack(">IHHI", tag("ttcf"), 1, 0, len(fonts)))
    offsets = len(out)
    out += b"\0" * (len(fonts) * 4)
    for index, tables in enumerate(fonts):
        while len(out) % 4:
            out += b"\0"
        struct.pack_into(">I", out, offsets + index * 4, len(out))
        # The face's own offset table and directory, with absolute offsets.
        body = font(tables)
        start = len(out)
        out += body
        # Rewrite each table offset, which font() wrote relative to the face.
        items = sorted(tables.items())
        for i in range(len(items)):
            at = start + 12 + i * 16 + 8
            relative = struct.unpack_from(">I", out, at)[0]
            struct.pack_into(">I", out, at, relative + start)
    return bytes(out)


def head(units_per_em=1000):
    return struct.pack(">HHIIIHHqqhhhhHHhhh", 1, 0, 0x00010000, 0,
                       0x5F0F3CF5, 0x000B, units_per_em, 0, 0, -100, -250,
                       1200, 900, 0, 8, 2, 0, 0)


def maxp(num_glyphs):
    return struct.pack(">IH", 0x00010000, num_glyphs) + b"\0" * 26


def hhea(metrics):
    return struct.pack(">HHhhhHhhhhhh", 1, 0, 800, -200, 100, 1500, -30, -40,
                       1250, 1, 0, 0) + b"\0" * 8 + struct.pack(">hH", 0,
                                                                metrics)


def hmtx(entries, trailing=()):
    out = b"".join(struct.pack(">Hh", advance, bearing)
                   for advance, bearing in entries)
    return out + b"".join(struct.pack(">h", b) for b in trailing)


def delta16(value):
    """idDelta as the file spells it: the arithmetic is modulo 65536, so a
    delta that maps 0xF041 to glyph 1 is a small positive number rather than a
    large negative one."""
    value %= 65536
    return value - 65536 if value >= 32768 else value


def cmap_format4(segments):
    """segments: [(start, end, delta)], delta runs only."""
    count = len(segments)
    entry_selector = 0
    while (1 << (entry_selector + 1)) <= count:
        entry_selector += 1
    body = struct.pack(">HHH", count * 2, 2 << entry_selector, entry_selector)
    body += struct.pack(">H", count * 2 - (2 << entry_selector))
    body += b"".join(struct.pack(">H", end) for _, end, _ in segments)
    body += b"\0\0"
    body += b"".join(struct.pack(">H", start) for start, _, _ in segments)
    body += b"".join(struct.pack(">h", delta16(delta))
                     for _, _, delta in segments)
    body += b"\0" * (count * 2)
    return struct.pack(">HHH", 4, len(body) + 6, 0) + body


def cmap_format12(groups):
    body = b"".join(struct.pack(">III", *group) for group in groups)
    return struct.pack(">HHIII", 12, 0, 16 + len(body), 0, len(groups)) + body


def cmap_format0(mapping):
    array = bytearray(256)
    for code, glyph in mapping.items():
        array[code] = glyph
    return struct.pack(">HHH", 0, 262, 0) + bytes(array)


def cmap(records):
    """records: [(platform, encoding, subtable bytes)]."""
    out = bytearray(struct.pack(">HH", 0, len(records)))
    offsets = len(out)
    out += b"\0" * (len(records) * 8)
    for index, (platform, encoding, subtable) in enumerate(records):
        struct.pack_into(">HHI", out, offsets + index * 8, platform, encoding,
                         len(out))
        out += subtable
    return bytes(out)


def name(records):
    """records: [(platform, encoding, language, name_id, text bytes)]."""
    storage_offset = 6 + len(records) * 12
    out = bytearray(struct.pack(">HHH", 0, len(records), storage_offset))
    storage = bytearray()
    for platform, encoding, language, name_id, text in records:
        out += struct.pack(">HHHHHH", platform, encoding, language, name_id,
                           len(text), len(storage))
        storage += text
    return bytes(out + storage)


def utf16be(text):
    return text.encode("utf-16-be")


def os2(version=4):
    out = struct.pack(">HhHHH", version, 600, 400, 5, 0)
    out += struct.pack(">hhhhhhhhhh", 650, 600, 0, 75, 650, 600, 0, 350, 50,
                       250)
    out += struct.pack(">h", 0x0801)
    out += bytes(range(1, 11))
    out += struct.pack(">IIII", 0x10000000, 0x20000000, 0x30000000, 0x40000000)
    out += b"GHTI"
    out += struct.pack(">HHHhhhHH", 0x0080, 0x20, 0xFFFD, 800, -200, 100, 900,
                       250)
    if version >= 1:
        out += struct.pack(">II", 0x1F, 0)
    if version >= 2:
        out += struct.pack(">hhHHH", 500, 700, 0, 0x20, 3)
    if version >= 5:
        out += struct.pack(">HH", 80, 240)
    return out


def post(version=0x00030000):
    return struct.pack(">IIhhIIIII", version, 0xFFF40000, -75, 50, 1, 0, 0, 0,
                       0)


def woff(sfnt, compress):
    """The sfnt in @p sfnt wrapped as a WOFF 1, tables stored or zlib-compressed.

    A seed, not an expectation: the tests and the fixtures are the authority on the
    format, and this only has to be a valid input for the harness to start from.
    """
    import zlib

    flavour, count = struct.unpack(">IH", sfnt[:6])
    entries = []
    for i in range(count):
        t, csum, offset, length = struct.unpack(">4sIII", sfnt[12 + 16 * i:28 + 16 * i])
        entries.append((t, csum, sfnt[offset:offset + length]))
    entries.sort()
    cursor = 44 + 20 * count
    directory = b""
    body = b""
    for t, csum, table in entries:
        stored = zlib.compress(table, 9) if compress else table
        if len(stored) >= len(table):
            stored = table
        directory += struct.pack(">4sIIII", t, cursor + len(body), len(stored),
                                 len(table), csum)
        body += stored + b"\0" * (-len(stored) % 4)
    total = 12 + 16 * count + sum(len(t) + (-len(t) % 4) for _, _, t in entries)
    head = struct.pack(">4sIIHHIHHIIIII", b"wOFF", flavour,
                       44 + len(directory) + len(body), count, 0, total,
                       1, 0, 0, 0, 0, 0, 0)
    return head + directory + body


def write(path, options, payload):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes([options]) + payload)
    print("%s: %d bytes" % (path.relative_to(root), 1 + len(payload)))


def write_pair(path, options, second, payload):
    """A seed for a harness whose header is two bytes rather than one.

    `fuzz_glyf` reads a split point after its options byte and `fuzz_raster`
    reads a shape byte, so a seed written with one header byte would have its
    first payload byte eaten - and would still be a valid input, which is how a
    seed comes to exercise something other than what it was written for.
    """
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes([options, second]) + payload)
    print("%s: %d bytes" % (path.relative_to(root), 2 + len(payload)))


def simple_glyph(contours, instructions=b""):
    """A `glyf` simple glyph from [[(x, y, on_curve), ...], ...]."""
    points = [point for contour in contours for point in contour]
    ends = []
    total = 0
    for contour in contours:
        total += len(contour)
        ends.append(total - 1)
    xs = [p[0] for p in points]
    ys = [p[1] for p in points]
    out = bytearray(struct.pack(">hhhhh", len(contours),
                                min(xs) if xs else 0, min(ys) if ys else 0,
                                max(xs) if xs else 0, max(ys) if ys else 0))
    for end in ends:
        out += struct.pack(">H", end)
    out += struct.pack(">H", len(instructions)) + instructions
    # One flag byte per point, never repeated: a seed is a starting point and
    # the fuzzer is what finds the REPEAT encoding.
    for point in points:
        out += bytes([1 if point[2] else 0])
    previous = 0
    for x in xs:
        out += struct.pack(">h", x - previous)
        previous = x
    previous = 0
    for y in ys:
        out += struct.pack(">h", y - previous)
        previous = y
    return bytes(out)


def fvar_table(axes, instances):
    """An `fvar`: axes as (tag, min, default, max, flags, name) in whole units."""
    with_ps = any(ps is not None for _, _, ps in instances)
    size = 4 + 4 * len(axes) + (2 if with_ps else 0)
    out = bytearray(struct.pack(">HHHHHHHH", 1, 0, 16, 2, len(axes), 20,
                                len(instances), size))
    for name, low, default, high, flags, label in axes:
        out += name.encode("ascii") + struct.pack(
            ">iiiHH", low << 16, default << 16, high << 16, flags, label)
    for label, coordinates, ps in instances:
        out += struct.pack(">HH", label, 0)
        for value in coordinates:
            out += struct.pack(">i", value << 16)
        if with_ps:
            out += struct.pack(">H", 0xFFFF if ps is None else ps)
    return bytes(out)


def avar_table(maps):
    """An `avar` version 1 from one list of (from, to) 2.14 pairs per axis."""
    out = bytearray(struct.pack(">HHHH", 1, 0, 0, len(maps)))
    for pairs in maps:
        out += struct.pack(">H", len(pairs))
        for source, target in pairs:
            out += struct.pack(">hh", source, target)
    return bytes(out)


def packed_deltas(values):
    """A list of deltas in `gvar`'s packed form: runs of at most 64."""
    out = bytearray()
    index = 0
    while index < len(values):
        run = 1
        zero = values[index] == 0
        wide = not -128 <= values[index] <= 127
        while (index + run < len(values) and run < 64
               and (values[index + run] == 0) == zero
               and (zero or (not -128 <= values[index + run] <= 127) == wide)):
            run += 1
        chunk = values[index:index + run]
        if zero:
            out.append(0x80 | (run - 1))
        elif wide:
            out.append(0x40 | (run - 1))
            for value in chunk:
                out += struct.pack(">h", value)
        else:
            out.append(run - 1)
            for value in chunk:
                out += struct.pack(">b", value)
        index += run
    return bytes(out)


def packed_points(numbers):
    """A list of point numbers in `gvar`'s packed form, as deltas between them."""
    out = bytearray()
    if len(numbers) < 128:
        out.append(len(numbers))
    else:
        out += struct.pack(">H", 0x8000 | len(numbers))
    previous = 0
    index = 0
    while index < len(numbers):
        chunk = numbers[index:index + 128]
        steps = []
        for number in chunk:
            steps.append(number - previous)
            previous = number
        if all(step < 256 for step in steps):
            out.append(len(chunk) - 1)
            out += bytes(steps)
        else:
            out.append(0x80 | (len(chunk) - 1))
            for step in steps:
                out += struct.pack(">H", step)
        index += len(chunk)
    return bytes(out)


def gvar_tuple(peak, data, private=False, start=None, end=None, shared_index=0):
    """(header bytes, serialised bytes) for one tuple."""
    index = shared_index
    header = bytearray()
    if peak is not None:
        index = 0x8000
    if start is not None:
        index |= 0x4000
    if private:
        index |= 0x2000
    header += struct.pack(">HH", len(data), index)
    for group in (peak, start, end):
        for value in group or []:
            header += struct.pack(">h", value)
    return bytes(header), data


def glyph_variation(*tuples, shared_points=None):
    """A `GlyphVariationData` from tuples, and optional shared point numbers."""
    count = len(tuples) | (0x8000 if shared_points is not None else 0)
    headers = b"".join(header for header, _ in tuples)
    serialised = (shared_points or b"") + b"".join(data for _, data in tuples)
    return (struct.pack(">HH", count, 4 + len(headers)) + headers + serialised)


def gvar_table(glyphs, shared_tuples, long_offsets):
    """A `gvar` for one axis from per-glyph data."""
    data = bytearray()
    offsets = []
    for glyph in glyphs:
        offsets.append(len(data))
        data += glyph
        while len(data) % 2:
            data += b"\0"
    offsets.append(len(data))
    width = 4 if long_offsets else 2
    shared_at = 20 + len(offsets) * width
    shared_bytes = len(shared_tuples) * 2
    out = bytearray(struct.pack(">HHHHIHHI", 1, 0, 1, len(shared_tuples),
                                shared_at, len(glyphs),
                                1 if long_offsets else 0,
                                shared_at + shared_bytes))
    for offset in offsets:
        out += struct.pack(">I" if long_offsets else ">H",
                           offset if long_offsets else offset // 2)
    for tuple_ in shared_tuples:
        for value in tuple_:
            out += struct.pack(">h", value)
    return bytes(out + data)


def composite_glyph(components):
    """A `glyf` composite from [(glyph, dx, dy), ...], words throughout."""
    out = bytearray(struct.pack(">hhhhh", -1, 0, 0, 1000, 1000))
    for index, (glyph, dx, dy) in enumerate(components):
        flags = 0x0001 | 0x0002  # ARG_1_AND_2_ARE_WORDS | ARGS_ARE_XY_VALUES
        if index + 1 < len(components):
            flags |= 0x0020      # MORE_COMPONENTS
        out += struct.pack(">HHhh", flags, glyph, dx, dy)
    return bytes(out)


def loca_short(offsets):
    return b"".join(struct.pack(">H", offset // 2) for offset in offsets)


def raster_points(contours):
    """The point records fuzz_raster reads: x, y, tag, five bytes each."""
    out = bytearray()
    for contour in contours:
        for index, (x, y, tag_value) in enumerate(contour):
            out += struct.pack(">hh", x, y)
            out += bytes([tag_value | (0x40 if index == 0 else 0)])
    return bytes(out)


def ivs_store(regions, groups, fmt=1, axis_count=1):
    """An item variation store: `regions` as [[(start, peak, end) per axis]] and
    `groups` as [(wide, words, region indices, rows)]."""
    header = 8 + 4 * len(groups)
    rlist = struct.pack(">HH", axis_count, len(regions))
    for region in regions:
        for triple in region:
            rlist += struct.pack(">hhh", *triple)
    blocks = []
    for wide, words, indices, rows in groups:
        block = struct.pack(">HHH", len(rows), words | (0x8000 if wide else 0),
                            len(indices))
        block += b"".join(struct.pack(">H", i) for i in indices)
        for row in rows:
            for k, value in enumerate(row):
                if k < words:
                    block += struct.pack(">i" if wide else ">h", value)
                else:
                    block += struct.pack(">h" if wide else ">b", value)
        blocks.append(block)
    out = struct.pack(">HIH", fmt, header, len(groups))
    offset = header + len(rlist)
    for block in blocks:
        out += struct.pack(">I", offset)
        offset += len(block)
    return out + rlist + b"".join(blocks)


def delta_map(fmt, entry_format, entries):
    """A delta-set index map."""
    width = ((entry_format >> 4) & 3) + 1
    out = bytes([fmt, entry_format])
    out += struct.pack(">H" if fmt == 0 else ">I", len(entries))
    for entry in entries:
        out += entry.to_bytes(width, "big")
    return out


def hvar_table(store, advance_map=b"", bearing_map=b""):
    at = 20
    out = struct.pack(">HH", 1, 0) + struct.pack(">I", at)
    at += len(store)
    out += struct.pack(">I", at if advance_map else 0)
    at += len(advance_map)
    out += struct.pack(">I", at if bearing_map else 0) + struct.pack(">I", 0)
    return out + store + advance_map + bearing_map


def mvar_table(store, records, record_size=8):
    out = struct.pack(">HHHHHH", 1, 0, 0, record_size, len(records),
                      12 + len(records) * record_size)
    for tag, outer, inner in records:
        out += tag + struct.pack(">HH", outer, inner) + bytes(record_size - 8)
    return out + store


def stat_table(axes, values, minor=2, fallback=2, axis_size=8):
    """A `STAT` from [(tag, name, ordering)] and a list of raw axis value bytes."""
    header = 20 if minor >= 1 else 18
    offsets = header + len(axes) * axis_size
    out = struct.pack(">HHHHIHI", 1, minor, axis_size, len(axes), header,
                      len(values), offsets)
    if minor >= 1:
        out += struct.pack(">H", fallback)
    for tag_, name_id, ordering in axes:
        out += tag_ + struct.pack(">HH", name_id, ordering) + bytes(axis_size - 8)
    at = 2 * len(values)
    for value in values:
        out += struct.pack(">H", at)
        at += len(value)
    return out + b"".join(values)


def stat_value(fmt, axis, flags, name_id, *fixed):
    """Format 1 to 3 axis value: format, axis index, flags, name, then 16.16s."""
    return struct.pack(">HHHH", fmt, axis, flags, name_id) + b"".join(
        struct.pack(">i", v) for v in fixed)


def stat_multi(flags, name_id, pairs):
    out = struct.pack(">HHHH", 4, len(pairs), flags, name_id)
    for axis, value in pairs:
        out += struct.pack(">Hi", axis, value)
    return out


def cond_range(axis, low, high):
    return struct.pack(">HHhh", 1, axis, low, high)


def cond_list(fmt, children):
    out = struct.pack(">HB", fmt, len(children))
    at = 3 + 3 * len(children)
    for child in children:
        out += at.to_bytes(3, "big")
        at += len(child)
    return out + b"".join(children)


def cond_not(child):
    return struct.pack(">H", 5) + (5).to_bytes(3, "big") + child


def condition_set(conditions):
    out = struct.pack(">H", len(conditions))
    at = 2 + 4 * len(conditions)
    for condition in conditions:
        out += struct.pack(">I", at)
        at += len(condition)
    return out + b"".join(conditions)


def substitution_table(substitutes):
    out = struct.pack(">HHH", 1, 0, len(substitutes))
    at = 6 + 6 * len(substitutes)
    for feature, lookups in substitutes:
        out += struct.pack(">HI", feature, at)
        at += 4 + 2 * len(lookups)
    for feature, lookups in substitutes:
        out += struct.pack(">HH", 0, len(lookups))
        out += b"".join(struct.pack(">H", i) for i in lookups)
    return out


def layout_table(records):
    """A GSUB 1.1 from [(condition set bytes, substitution bytes)]."""
    at = 8 + 8 * len(records)
    body = struct.pack(">HHI", 1, 0, len(records))
    bodies = b""
    for conditions, substitution in records:
        body += struct.pack(">II", at, at + len(conditions))
        at += len(conditions) + len(substitution)
        bodies += conditions + substitution
    return struct.pack(">HHHHHI", 1, 1, 0, 0, 0, 14) + body + bodies


def cvar_table(tuples, shared_points=None):
    """A `cvar` from [(peak, data, private points?)] with one axis."""
    headers = b""
    serial = shared_points or b""
    for peak, data, private in tuples:
        headers += struct.pack(">HHh", len(data), 0x8000 | (0x2000 if private else 0),
                               peak)
        serial += data
    count = len(tuples) | (0x8000 if shared_points else 0)
    return struct.pack(">HHHH", 1, 0, count, 8 + len(headers)) + headers + serial


def avar2_table(maps, store, index_map=b""):
    out = bytearray(struct.pack(">HHHH", 2, 0, 0, len(maps)))
    for pairs in maps:
        out += struct.pack(">H", len(pairs))
        for source, target in pairs:
            out += struct.pack(">hh", source, target)
    base = len(out) + 8
    out += struct.pack(">II", base if index_map else 0,
                       base + len(index_map) if store else 0)
    return bytes(out) + index_map + store


def sfnt_table(path, name):
    """One table of a committed fixture font, or None."""
    data = Path(path).read_bytes()
    count = struct.unpack(">H", data[4:6])[0]
    for index in range(count):
        entry = data[12 + index * 16:28 + index * 16]
        if entry[:4] == name.encode("ascii"):
            offset, length = struct.unpack(">II", entry[8:16])
            return data[offset:offset + length]
    return None


def cff_index(data, at):
    """The items of the INDEX at @p at, and the offset just past it."""
    count = struct.unpack(">H", data[at:at + 2])[0]
    if count == 0:
        return [], at + 2
    size = data[at + 2]
    offsets = [int.from_bytes(data[at + 3 + i * size:at + 3 + (i + 1) * size], "big") for i in range(count + 1)]
    base = at + 3 + (count + 1) * size - 1
    return [data[base + offsets[i]:base + offsets[i + 1]] for i in range(count)], base + offsets[-1]


def cff_charstrings(cff):
    """The CharStrings INDEX of a CFF, by reading its Top DICT's operator 17."""
    _, after = cff_index(cff, cff[2])
    tops, _ = cff_index(cff, after)
    dict_data, stack, i = tops[0], [], 0
    while i < len(dict_data):
        b = dict_data[i]
        if b <= 21:
            op = b if b != 12 else (12, dict_data[i + 1])
            i += 2 if b == 12 else 1
            if op == 17 and stack:
                return cff_index(cff, stack[-1])[0]
            stack = []
        elif b == 28:
            stack.append(struct.unpack(">h", dict_data[i + 1:i + 3])[0])
            i += 3
        elif b == 29:
            stack.append(struct.unpack(">i", dict_data[i + 1:i + 5])[0])
            i += 5
        elif b == 30:
            i += 1
            while i < len(dict_data) and (dict_data[i] & 0x0F) != 0x0F and (dict_data[i] >> 4) != 0x0F:
                i += 1
            i += 1
            stack.append(0)
        elif 32 <= b <= 246:
            stack.append(b - 139)
            i += 1
        elif 247 <= b <= 250:
            stack.append((b - 247) * 256 + dict_data[i + 1] + 108)
            i += 2
        else:
            stack.append(-(b - 251) * 256 - dict_data[i + 1] - 108)
            i += 2
    return []


def charstring_and_cff_seeds():
    """Seeds for `fuzz_cff` and `fuzz_charstring` from the committed CFF fixtures.

    `fuzz_cff` takes an options byte and the whole table; its 0x01 bit hints every glyph it reaches, so
    the seeds include the fixtures whose glyphs have stems, masks, blue zones and accents. `fuzz_charstring`
    takes an options byte, a cut byte and the program (with whatever follows as its subroutines): each seed
    is one glyph's charstring and four `endchar`s, the cut chosen to leave the program whole.
    """
    fonts = root / "tests/data/fonts"
    names = ["cff-hints", "cff-seac", "cff-seac-hints", "cff-subrs", "cff-curves", "cff-arith", "cff-cid", "cff-cid3",
             "cff-subset", "cff-type1"]
    for name in names:
        path = fonts / (name + ".otf")
        if not path.exists():
            continue
        cff = sfnt_table(path, "CFF ")
        if cff is None:
            continue
        write(corpus / ("cff/%s.seed" % name), 0x61, cff)
        for number, program in enumerate(cff_charstrings(cff)[:6]):
            tail = program + b"\x0e" * 4
            cut = min(255, (len(program) * 256 + len(tail) - 1) // len(tail))
            write_pair(corpus / ("charstring/%s-%d.seed" % (name, number)), 0xA0, cut, tail)


def main():
    latin = {
        "head": head(),
        "maxp": maxp(5),
        "hhea": hhea(3),
        "hmtx": hmtx([(500, 10), (600, 20), (700, 30)], (40, 50)),
        "cmap": cmap([(3, 1, cmap_format4([(0x41, 0x45, -0x41 + 1),
                                           (0xFFFF, 0xFFFF, 1)]))]),
        "name": name([(3, 1, 0x409, 1, utf16be("Ghoti Seed")),
                      (3, 1, 0x409, 6, utf16be("GhotiSeed-Regular")),
                      (1, 0, 0, 1, b"Ghoti Seed")]),
        "OS/2": os2(4),
        "post": post(),
    }
    astral = dict(latin)
    astral["cmap"] = cmap([
        (1, 0, cmap_format0({0x41: 1})),
        (3, 1, cmap_format4([(0x41, 0x45, -0x41 + 1), (0xFFFF, 0xFFFF, 1)])),
        (3, 10, cmap_format12([(0x41, 0x45, 1), (0x1F600, 0x1F60F, 10)])),
    ])

    write(corpus / "sfnt/latin.seed", 0x00, font(latin))
    write(corpus / "sfnt/astral-dumped.seed", 0x40, font(astral))
    write(corpus / "sfnt/capped.seed", 0x0F, font(latin))
    write(corpus / "sfnt/woff-stored.seed", 0x00, woff(font(latin), False))
    write(corpus / "sfnt/woff-compressed.seed", 0x00, woff(font(latin), True))
    write(corpus / "sfnt/collection.seed", 0x10,
          collection([latin, {"head": head(2048), "maxp": maxp(2)}]))
    write(corpus / "sfnt/cff-flavoured.seed", 0x00,
          font({"CFF ": b"\x01\x00\x04\x01", "maxp": maxp(1)},
               flavour=tag("OTTO")))

    write(corpus / "cmap/format4.seed", 0x00,
          cmap([(3, 1, cmap_format4([(0x41, 0x45, -0x41 + 1),
                                     (0xFFFF, 0xFFFF, 1)]))]))
    write(corpus / "cmap/format12.seed", 0x80,
          cmap([(3, 10, cmap_format12([(0x41, 0x45, 1),
                                       (0x1F600, 0x1F60F, 10)]))]))
    write(corpus / "cmap/format0.seed", 0x00,
          cmap([(1, 0, cmap_format0({0x41: 1, 0xFF: 2}))]))
    write(corpus / "cmap/symbol.seed", 0x41,
          cmap([(3, 0, cmap_format4([(0xF041, 0xF045, -0xF041 + 1),
                                     (0xFFFF, 0xFFFF, 1)]))]))

    # glyf and loca together, with the split byte placed so that the whole loca
    # and the whole glyf are where the harness looks for them. One seed per
    # construction the reader has a branch for.
    leaf = simple_glyph([[(100, 0, True), (100, 400, False),
                          (400, 400, True), (400, 0, False)]])
    implied = simple_glyph([[(100, 0, True), (200, 500, False),
                             (400, 500, False), (500, 0, True)]])
    hinted = simple_glyph([[(0, 0, True), (100, 0, True), (100, 100, True)]],
                          instructions=b"\x00\x01\x02")
    stack = composite_glyph([(1, 100, 50), (2, -200, 300)])
    for label, glyphs in (("simple", [leaf, implied]),
                          ("instructions", [hinted]),
                          ("composite", [leaf, implied, stack])):
        blob = b""
        offsets = [0]
        for glyph in glyphs:
            blob += glyph + (b"\0" * (-len(glyph) % 2))
            offsets.append(len(blob))
        table = loca_short(offsets)
        # The split byte is a fraction of the payload: 256 * len(loca) / total.
        total = len(table) + len(blob)
        split = max(1, min(255, (256 * len(table)) // total))
        write_pair(corpus / ("glyf/%s.seed" % label), 0x00, split,
                   table + blob)
    # And one with a backwards entry, which condemns a single glyph (M11).
    broken = loca_short([0, len(leaf) + 2, 2]) + leaf + b"\0\0"
    write_pair(corpus / "glyf/backwards-loca.seed", 0x10,
               max(1, (256 * 6) // len(broken)), broken)

    # fvar and avar together, split where the harness looks for the boundary. One
    # seed per shape the readers have a branch for: both record sizes, an avar with
    # a map on every axis, and an avar that disagrees with its fvar (which has to
    # be refused as a pair and not as two tables).
    plain_fvar = fvar_table([("wght", 100, 400, 900, 0, 256)],
                            [(257, [300], None), (258, [700], 259)])
    two_fvar = fvar_table([("wght", 100, 400, 900, 0, 256),
                           ("wdth", 75, 100, 125, 1, 257)], [])
    bent = avar_table([[(-16384, -16384), (-8192, -4096), (0, 0),
                        (8192, 12288), (16384, 16384)]])
    both = avar_table([[(-16384, -16384), (0, 0), (16384, 16384)], []])
    for label, first, second in (("one-axis", plain_fvar, bent),
                                 ("two-axes", two_fvar, both),
                                 ("no-avar", plain_fvar, b""),
                                 ("axis-count-mismatch", two_fvar, bent)):
        total = len(first) + len(second)
        write_pair(corpus / ("variation/%s.seed" % label), 0x00,
                   max(0, min(255, (256 * len(first)) // max(1, total))),
                   first + second)

    # gvar for fuzz_gvar: the options byte, four coordinates, then the table. The
    # harness's glyph 0 has seven points, so every point list names 0..10 once the
    # four phantoms are counted; glyph 1 is a composite of two components and glyph
    # 3 is point-matched. Each seed is one construction: every point by shorthand,
    # named points and the inference between them, shared points and shared
    # tuples, an intermediate region, component offsets, and 32-bit offsets.
    peak = [16384]
    all_points = gvar_tuple(peak, packed_deltas([3] * 11 + [0] * 0)
                            + packed_deltas([-2] * 11))
    named = gvar_tuple(peak, packed_points([0, 3, 5])
                       + packed_deltas([10, -4, 6]) + packed_deltas([0, 9, -9]),
                       private=True)
    shared_a = gvar_tuple(None, packed_deltas([5, -5, 5]) + packed_deltas([1, 1, 1]),
                          shared_index=0)
    shared_b = gvar_tuple(None, packed_deltas([-8, 8, -8]) + packed_deltas([0, 0, 0]),
                          shared_index=1)
    ramp = gvar_tuple([8192], packed_deltas([12] * 11) + packed_deltas([0] * 11),
                      start=[4096], end=[16384])
    offsets = gvar_tuple(peak, packed_deltas([7, -3, 0, 0, 0, 0])
                         + packed_deltas([0, 9, 0, 0, 0, 0]))
    for label, glyph_data, shared, long_offsets in (
            ("all-points", [glyph_variation(all_points)], [], False),
            ("named-points", [glyph_variation(named)], [], False),
            ("shared", [glyph_variation(shared_a, shared_b,
                                        shared_points=packed_points([0, 3, 5]))],
             [[16384], [-16384]], False),
            ("intermediate", [glyph_variation(ramp)], [], False),
            ("composite-offsets", [b"", glyph_variation(offsets)], [], False),
            ("long-offsets", [glyph_variation(all_points)], [], True)):
        table = gvar_table(glyph_data, shared, long_offsets)
        path = corpus / ("gvar/%s.seed" % label)
        path.parent.mkdir(parents=True, exist_ok=True)
        # Options 0x04 writes the harness's axis count over the table's; the four
        # coordinates are one full axis and zeros.
        path.write_bytes(bytes([0x04]) + struct.pack(">hhhh", 16384, 0, 0, 0)
                         + table)
        print("%s: %d bytes" % (path.relative_to(root), 9 + len(table)))

    # HVAR and MVAR for fuzz_metvar: the options byte, a split, then the two tables.
    ramp = [[(0, 16384, 16384)]]
    one = ivs_store(ramp, [(False, 1, [0], [[100], [-50], [7], [20]])])
    wide = ivs_store(ramp, [(True, 1, [0], [[70000]])])
    mixed = ivs_store([[(0, 16384, 16384)], [(0, 8192, 16384)]],
                      [(False, 1, [0, 1], [[100, 10], [-8, 3]])])
    groups = ivs_store(ramp, [(False, 1, [0], [[100], [-50]]),
                              (False, 0, [0], [[30]])])
    mv_store = ivs_store(ramp, [(False, 1, [0], [[40], [-25], [3], [20], [6],
                                                  [25], [-9], [4]])])
    for label, hvar, mvar in (
            ("per-glyph-rows", hvar_table(one), b""),
            ("wide-deltas", hvar_table(wide), b""),
            ("two-regions", hvar_table(mixed), b""),
            ("advance-map", hvar_table(groups, delta_map(0, 0x11,
                                                         [1, 0, 4])), b""),
            ("bearing-map", hvar_table(one, b"", delta_map(0, 0x00,
                                                           [1, 0, 1, 0])), b""),
            ("map-format-one", hvar_table(one, delta_map(1, 0x00, [3, 2, 1, 0])),
             b""),
            ("line-metrics", b"", mvar_table(mv_store, [
                (b"hasc", 0, 0), (b"hcla", 0, 3), (b"hcld", 0, 4),
                (b"hdsc", 0, 1), (b"hlgp", 0, 2), (b"tasc", 0, 5),
                (b"tdsc", 0, 6), (b"tlgp", 0, 7)])),
            ("both", hvar_table(one), mvar_table(mv_store, [(b"hasc", 0, 0)])),
            ("longer-records", b"", mvar_table(mv_store, [(b"hasc", 0, 0)], 12)),
            ("store-format-two", hvar_table(ivs_store(ramp, [(False, 1, [0],
                                                              [[1]])], fmt=2)),
             b"")):
        total = len(hvar) + len(mvar)
        write_pair(corpus / ("metvar/%s.seed" % label), 0x00,
                   max(0, min(255, (256 * len(hvar)) // max(1, total))),
                   hvar + mvar)

    # The tables fuzz_vartables reads: options 0x00-0x03 pick the axis count and
    # bits 4-5 the table (0 STAT, 1 GSUB, 2 cvt and cvar, 3 avar).
    stat = stat_table([(b"wght", 256, 0), (b"wdth", 257, 1)], [
        stat_value(1, 0, 0, 10, 400 << 16),
        stat_value(2, 0, 1, 11, 600 << 16, 550 << 16, 650 << 16),
        stat_value(3, 1, 2, 12, 100 << 16, 125 << 16),
        stat_multi(0, 13, [(0, 700 << 16), (1, 75 << 16)])])
    write_pair(corpus / "vartables/stat.seed", 0x01, 0x00, stat)
    write_pair(corpus / "vartables/stat-1-0.seed", 0x01, 0x00,
               stat_table([(b"wght", 256, 0)], [stat_value(1, 0, 0, 10, 0)], 0))
    layout = layout_table([
        (condition_set([cond_range(0, 8192, 16384)]),
         substitution_table([(3, [7, 9])])),
        (condition_set([cond_list(4, [cond_range(0, -16384, 0),
                                      cond_not(cond_range(0, 0, 0))])]),
         substitution_table([(5, []), (6, [1])])),
        (condition_set([]), substitution_table([(0, [2])]))])
    write_pair(corpus / "vartables/featurevar-gsub.seed", 0x11, 0x00, layout)
    write_pair(corpus / "vartables/featurevar-gpos.seed", 0x51, 0x00, layout)
    cvt = struct.pack(">hhhh", 100, -50, 300, 7)
    cvar = cvar_table([(16384, bytes([0x03, 10, 0xEC, 0, 7]), False),
                       (8192, bytes([0x02, 0x01, 0x01, 0x02, 0x01, 40, 0xD8]), True)])
    write_pair(corpus / "vartables/cvar.seed", 0x20,
               (256 * len(cvt)) // (len(cvt) + len(cvar)), cvt + cvar)
    store = ivs_store([[(0, 16384, 16384), (0, 0, 0)], [(0, 0, 0), (0, 16384, 16384)]],
                      [(False, 2, [0, 1], [[0, 3000], [-2500, 0]])], axis_count=2)
    write_pair(corpus / "vartables/avar2.seed", 0x31, 0x00,
               avar2_table([[], []], store, delta_map(0, 0x00, [1, 0])))
    # The tables fuzz_shape reads: the layout fixtures' own GSUB, GPOS and GDEF,
    # which fontTools wrote and which between them hold every lookup type. The
    # second header byte places the cut between GSUB and the rest; the options byte
    # picks features and direction, and a spread of them is written so that each
    # lookup family is reached on the first run and not by luck.
    for fixture in ("layout-gsub", "layout-gpos"):
        fixture_bytes = (root / ("tests/data/fonts/%s.ttf" % fixture)).read_bytes()
        count = struct.unpack(">H", fixture_bytes[4:6])[0]
        found = {}
        for i in range(count):
            entry = fixture_bytes[12 + 16 * i:28 + 16 * i]
            table_tag, _, offset, length = struct.unpack(">4sIII", entry)
            found[table_tag] = fixture_bytes[offset:offset + length]
        gsub, gpos, gdef = (found.get(b"GSUB", b""), found.get(b"GPOS", b""),
                            found.get(b"GDEF", b""))
        total = len(gsub) + len(gpos) + len(gdef)
        for options in (0x00, 0x01, 0x03, 0x07, 0x10, 0x17, 0x47, 0x0F, 0x1F):
            write_pair(corpus / ("shape/%s-%02x.seed" % (fixture, options)), options,
                       (256 * len(gsub)) // max(1, total), gsub + gpos + gdef)
    # `SVG ` for fuzz_svg: the fixture fontTools wrote (plain and gzip documents, ranges and
    # gaps), with and without a tight cap on what a document may inflate to.
    svg_font = (root / "tests/data/fonts/svg-docs.ttf").read_bytes()
    svg_count = struct.unpack(">H", svg_font[4:6])[0]
    for i in range(svg_count):
        entry = svg_font[12 + 16 * i:28 + 16 * i]
        if entry[:4] == b"SVG ":
            offset, length = struct.unpack(">II", entry[8:16])
            svg_table = svg_font[offset:offset + length]
            write(corpus / "svg/fixture.seed", 0x00, svg_table)
            write(corpus / "svg/fixture-tight.seed", 0x01, svg_table)
            write(corpus / "svg/truncated.seed", 0x00, svg_table[:len(svg_table) // 2])
    write_pair(corpus / "vartables/avar2-no-store.seed", 0x31, 0x00,
               avar2_table([[(-16384, -16384), (0, 0), (16384, 16384)], []], b""))

    # CFF2 for fuzz_cff2: the fixture's own table, which fontTools wrote, under
    # options that pick the axis count (bit 0) and tighten no cap, then the cap
    # variants. The table is read out of the committed fixture so the seed cannot
    # drift from the font it was cut from.
    cff2_font = (root / "tests/data/fonts/variable-cff2.otf").read_bytes()
    count = struct.unpack(">H", cff2_font[4:6])[0]
    cff2_table = b""
    for i in range(count):
        entry = cff2_font[12 + 16 * i:28 + 16 * i]
        if entry[:4] == b"CFF2":
            offset, length = struct.unpack(">II", entry[8:16])
            cff2_table = cff2_font[offset:offset + length]
    for label, options in (("fixture", 0x01), ("one-axis", 0x00),
                           ("few-points", 0x13), ("shallow", 0x45),
                           ("few-ops", 0x69)):
        write(corpus / ("cff2/%s.seed" % label), options, cff2_table)
    write(corpus / "cff2/truncated.seed", 0x01, cff2_table[:len(cff2_table) // 2])

    # Paths for the rasteriser, which reads no font at all.
    write_pair(corpus / "raster/square.seed", 0x00, 0x00, raster_points([
        [(0, 0, 0), (256, 0, 0), (256, 256, 0), (0, 256, 0)]]))
    write_pair(corpus / "raster/curve.seed", 0x40, 0x08, raster_points([
        [(0, 0, 0), (256, 640, 1), (512, 0, 0)]]))
    write_pair(corpus / "raster/cubic.seed", 0x08, 0x00, raster_points([
        [(0, 0, 0), (0, 640, 2), (512, 640, 2), (512, 0, 0)]]))
    write_pair(corpus / "raster/hole.seed", 0x10, 0x20, raster_points([
        [(0, 0, 0), (640, 0, 0), (640, 640, 0), (0, 640, 0)],
        [(128, 128, 0), (128, 512, 0), (512, 512, 0), (512, 128, 0)]]))
    write_pair(corpus / "raster/one-point.seed", 0x01, 0x10, raster_points([
        [(64, 64, 0)]]))

    # Subsetter: a fixture with an options byte in front, so the fuzzer starts from
    # fonts that have composites, ligatures and every layout lookup.
    for fixture, label in (("outline-composite.ttf", "composite"),
                        ("layout-gsub.ttf", "gsub"), ("layout-gpos.ttf", "gpos"),
                        ("basic.ttf", "basic"), ("variable-gvar.ttf", "variable-gvar"),
                        ("variable-hvar.ttf", "variable-hvar"),
                        ("variable-cvar.ttf", "variable-cvar"),
                        ("cff-names.otf", "cff-names"), ("cff-cid-names.otf", "cff-cid-names"),
                        ("cff2-fds.otf", "cff2-fds"), ("cff-repeats.otf", "cff-repeats"),
                        ("variable-featurevars-nested.ttf", "featurevars-nested")):
        data = (root / "tests/data/fonts" / fixture).read_bytes()
        for options, kind in ((0x00, "renumber"), (0x01, "retain"),
                              (0x05, "retain-unhinted"), (0x43, "restricted"),
                              (0x80, "renamed"), (0x81, "retain-renamed")):
            write(corpus / ("subset/%s-%s.seed" % (label, kind)), options, data)

    # The glyph path provider and the COLR lowering, which read a font's bytes on the way to a scene
    # (tests/fuzz/fuzz_scene.cpp, story 16 of the shape family's first milestone). Four option bytes - the
    # hint mode and the route (0x04 turns the run onto the general route, 0x08 lowers the color glyph too),
    # the ppem less 6, the first glyph, the count less 1 - then a fixture whole.
    for fixture, label, options, ppem in (("basic.ttf", "basic-fast", 0x00, 16),
                                          ("basic.ttf", "basic-turned", 0x04, 16),
                                          ("outline-composite.ttf", "composite-unhinted", 0x01, 24),
                                          ("cff-curves.otf", "cff", 0x00, 20),
                                          ("variable-gvar.ttf", "gvar-strict", 0x02, 12),
                                          ("color-v0.ttf", "colr-v0", 0x08, 24),
                                          ("color-v1-scene.ttf", "colr-v1", 0x0C, 24),
                                          ("color-v1.ttf", "colr-v1-refusals", 0x08, 24)):
        data = (root / "tests/data/fonts" / fixture).read_bytes()
        write(corpus / ("scene/%s.seed" % label), options, bytes([ppem - 6, 0, 7]) + data)
    # Color-paint story P4: the glyphs the harness's default range (the first eight) misses, drawn and not refused:
    # the scene fixture's gradients, plane fills, clip boxes and blend modes (glyphs 15 to 22, in the standard's
    # space and, with 0x80, the encoded one), and the variable fixture's Var paints at a location (0x40: header
    # bytes 2 and 3 are the coordinates, 128 per step from -1) over its two base glyphs.
    data = (root / "tests/data/fonts" / "color-v1-scene.ttf").read_bytes()
    write(corpus / "scene/colr-v1-gradients.seed", 0x08, bytes([24 - 6, 15, 7]) + data)
    write(corpus / "scene/colr-v1-gradients-encoded.seed", 0x88, bytes([24 - 6, 15, 7]) + data)
    data = (root / "tests/data/fonts" / "color-v1-var.ttf").read_bytes()
    write(corpus / "scene/colr-v1-var-default.seed", 0x08, bytes([24 - 6, 0, 15]) + data)
    write(corpus / "scene/colr-v1-var-moved.seed", 0x48, bytes([24 - 6, 1, 7]) + data)

    # A kept font set: two faces and an alias. The harness takes the body after its options
    # byte and adds the magic and the checksum itself.
    def lstr(text):
        raw = text.encode()
        return struct.pack("<I", len(raw)) + raw

    def face(path, family, style, legacy, index, slant, axes):
        out = lstr(path) + lstr(family) + lstr(style)
        out += lstr(family + " " + style) + lstr(family + "-" + style)
        out += bytes([1 if legacy else 0]) + lstr(legacy or "")
        out += struct.pack("<QHH", index, 400, 5) + bytes([slant])
        out += struct.pack("<I", 0x00010000) + struct.pack("<4I", 1, 0, 0, 0)
        out += struct.pack("<i", 14 << 16)
        for present, lo, hi in axes:
            out += bytes([present]) + struct.pack("<ii", lo << 16, hi << 16)
        out += struct.pack("<Qq", 1234, 1700000000000000000)
        return out
    no_axes = [(0, 0, 0)] * 4
    body = struct.pack("<II", 2, 1)
    body += face("/fonts/a.ttf", "Alpha", "Regular", None, 0, 0, no_axes)
    body += face("/fonts/b.ttf", "Beta", "Italic", "Beta Legacy", 1, 1,
                 [(1, 100, 900), (1, 75, 125), (0, 0, 0), (0, 0, 0)])
    body += lstr("sans-serif") + lstr("Alpha")
    write(corpus / "fontset/two-faces.seed", 0, body)
    write(corpus / "fontset/empty.seed", 0, struct.pack("<II", 0, 0))

    # fuzz_scan: the length of an X11 index, the index, and a font file.
    def scan(options, index, font):
        raw = index.encode()
        data = (root / "tests/data/fonts" / font).read_bytes() if font else b""
        write(corpus / f"scan/{len(raw)}-{font or 'none'}.seed", options, struct.pack(">H", len(raw)) + raw + data)
    scan(0, 'sans "latin boxes"\nfixed sans\n! a comment\n', "latin-boxes.ttf")
    scan(1, "1\na.ttf -misc-fixed-medium-r-normal--13-120-75-75-c-70-iso10646-1\n", "latin-boxes.ttf")
    scan(2, "a b\nb a\n", "variable-cff2.otf")
    scan(0, "FILE_NAMES_ALIASES\n", None)
    charstring_and_cff_seeds()
    return 0


if __name__ == "__main__":
    sys.exit(main())
