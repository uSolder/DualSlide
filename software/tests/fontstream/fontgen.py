"""Test fonts: random glyph bitmaps of chosen sizes, as dsformat builds them, or with the bitmap before a table."""
import random, struct, sys, os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "sdk", "tools"))
import dsformat as ds


def glyph_bits(rng, width, height):
    """Random pixels, about 40% set: every pixel matters when comparing."""
    size = (width * height + 7) // 8
    return bytes(rng.getrandbits(8) & rng.getrandbits(8) | rng.getrandbits(8) & 0x11 for _ in range(size))


def make_font(seed, codepoints, sizes, ascent, line_height, pad=0, bits_seed=None):
    """sizes: (width, height) per codepoint. bits_seed draws other pixels with the same metrics."""
    rng = random.Random(seed); bits = random.Random(seed if bits_seed is None else bits_seed)
    glyphs, bitmap = [], bytearray()
    for width, height in sizes:
        offset_y = max(-128, -min(height, ascent) + rng.randint(0, 6))
        glyphs.append((len(bitmap), width, height, min(255, width + rng.randint(1, 12)), rng.randint(-3, 3), offset_y))
        bitmap += glyph_bits(bits, width, height)
    bitmap += bytes(pad)
    return ds.build_font_data(codepoints, ascent, line_height, ascent, line_height - ascent, glyphs, bitmap)


def bitmap_first(data):
    """The same font with its codepoint table moved after the bitmap: valid, but it can't stream."""
    h = list(struct.unpack_from(ds.FONT_HEADER, data)); count = h[1]
    glyphs_offset, codepoints_offset, bitmap_offset, bitmap_size = h[7:11]
    assert codepoints_offset, "needs sparse codepoints"
    table = data[glyphs_offset:glyphs_offset + count * 12]
    codepoints = data[codepoints_offset:codepoints_offset + count * 4]
    bitmap = data[bitmap_offset:bitmap_offset + bitmap_size] + bytes((-bitmap_size) % 4)
    h[9] = 28 + len(table); h[8] = h[9] + len(bitmap)
    out = struct.pack(ds.FONT_HEADER, *h) + table + bitmap + codepoints
    return out


def asset(data, identifier, name):
    return ds.build_asset(ds.TYPE_FONT, data, identifier, name, "1.0.0", "1.2.0")
