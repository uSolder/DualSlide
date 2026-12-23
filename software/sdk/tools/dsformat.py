"""Reference encoders and decoders for the DualSlide file formats (docs/file-formats.md).

make_dsa.py and make_dsg.py build with these, and the tests and the format
samples check the firmware against them. Every decoder here refuses damaged
input with FormatError instead of reading or writing past its buffers, as the
firmware must.
"""

import struct
import zlib


class FormatError(ValueError):
    """Damaged or impossible data."""


def crc32(data):
    return zlib.crc32(data) & 0xFFFFFFFF


def align(value, alignment):
    return (value + alignment - 1) // alignment * alignment


# ---------------------------------------------------------------------------
# IMA ADPCM, in blocks of 256 samples
# ---------------------------------------------------------------------------
#
# Each block: int16 Predictor, uint8 StepIndex (0..88), uint8 0, then the
# block's samples as 4-bit codes, two per byte, the earlier sample in the low
# nibble. The header is the decoder's state before the block's first sample;
# it is not itself a sample. Every block holds 256 samples except the last,
# which holds the rest (its data is rounded up to a whole byte).

ADPCM_BLOCK_SAMPLES = 256
ADPCM_BLOCK_HEADER = 4
ADPCM_BLOCK_BYTES = ADPCM_BLOCK_HEADER + ADPCM_BLOCK_SAMPLES // 2

ADPCM_STEPS = [
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
    107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
    5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
    27086, 29794, 32767,
]
ADPCM_INDEX_CHANGE = [-1, -1, -1, -1, 2, 4, 6, 8]


def adpcm_size(sample_count):
    full, rest = divmod(sample_count, ADPCM_BLOCK_SAMPLES)
    return full * ADPCM_BLOCK_BYTES + ((ADPCM_BLOCK_HEADER + (rest + 1) // 2) if rest else 0)


def _adpcm_step(code, predictor, index):
    step = ADPCM_STEPS[index]
    difference = step >> 3
    if code & 4:
        difference += step
    if code & 2:
        difference += step >> 1
    if code & 1:
        difference += step >> 2
    predictor = predictor - difference if code & 8 else predictor + difference
    predictor = max(-32768, min(32767, predictor))
    index = max(0, min(88, index + ADPCM_INDEX_CHANGE[code & 7]))
    return predictor, index


def adpcm_encode(samples):
    out = bytearray()
    # Start from the first sample, with a step to suit how fast the sound moves.
    predictor = samples[0] if samples else 0
    swing = max((abs(samples[i + 1] - samples[i]) for i in range(min(len(samples) - 1, 16))), default=0)
    index = next((i for i, step in enumerate(ADPCM_STEPS) if step * 2 >= swing), 88)
    for start in range(0, len(samples), ADPCM_BLOCK_SAMPLES):
        block = samples[start:start + ADPCM_BLOCK_SAMPLES]
        out += struct.pack("<hBB", predictor, index, 0)
        codes = []
        for sample in block:
            step = ADPCM_STEPS[index]
            difference = sample - predictor
            code = 0
            if difference < 0:
                code = 8
                difference = -difference
            if difference >= step:
                code |= 4
                difference -= step
            if difference >= step >> 1:
                code |= 2
                difference -= step >> 1
            if difference >= step >> 2:
                code |= 1
            predictor, index = _adpcm_step(code, predictor, index)
            codes.append(code)
        if len(codes) % 2:
            codes.append(0)
        out += bytes(codes[i] | (codes[i + 1] << 4) for i in range(0, len(codes), 2))
    return bytes(out)


def adpcm_decode(encoded, sample_count):
    if len(encoded) != adpcm_size(sample_count):
        raise FormatError("ADPCM data is the wrong size for its sample count")
    samples = []
    position = 0
    while len(samples) < sample_count:
        count = min(ADPCM_BLOCK_SAMPLES, sample_count - len(samples))
        predictor, index, zero = struct.unpack_from("<hBB", encoded, position)
        if index > 88 or zero != 0:
            raise FormatError("ADPCM block header is damaged")
        position += ADPCM_BLOCK_HEADER
        for sample in range(count):
            byte = encoded[position + sample // 2]
            code = (byte >> 4) if sample % 2 else (byte & 15)
            predictor, index = _adpcm_step(code, predictor, index)
            samples.append(predictor)
        position += (count + 1) // 2
    return samples


# ---------------------------------------------------------------------------
# Asset files (.dsa)
# ---------------------------------------------------------------------------

ASSET_SIGNATURE = bytes([0x89, ord("D"), ord("S"), ord("A"), ord("\r"), ord("\n"), 0x1A, ord("\n")])
ASSET_FORMAT_MAJOR = 1
ASSET_FORMAT_MINOR = 0
ASSET_HEADER = "<8sHHIIIIHH4H4HIII3I"   # 72 bytes
ASSET_INFO = "<48s32s32s128s"           # 240 bytes
ASSET_DATA_ALIGNMENT = 16
CRC_START = 24                          # Every CRC here covers the bytes from offset 24

TYPE_FONT = 0x544E4F46                  # "FONT"
TYPE_SOUND = 0x20444E53                 # "SND "
TYPE_SAMPLE = 0x204D4350                # "PCM "
TYPE_DATA = 0x41544144                  # "DATA"
TYPE_SPRITE = 0x20525053                # "SPR "
TYPE_VERSIONS = {TYPE_FONT: 1, TYPE_SOUND: 1, TYPE_SAMPLE: 2, TYPE_DATA: 1, TYPE_SPRITE: 1}

IDENTIFIER_SIZE = 48
NAME_SIZE = 32


def _text(value, size):
    data = value.encode("utf-8")
    if len(data) >= size:
        raise FormatError(f"'{value}' is longer than {size - 1} bytes")
    return data + bytes(size - len(data))


def _untext(data):
    end = data.find(b"\0")
    if end < 0:
        raise FormatError("text field is not terminated")
    return data[:end].decode("utf-8")


def _version(text):
    parts = [int(part) for part in text.split(".")]
    if len(parts) != 3 or not all(0 <= part <= 0xFFFF for part in parts):
        raise FormatError(f"version '{text}' is not MAJOR.MINOR.PATCH")
    return parts


def build_asset(asset_type, data, identifier, name, version, minimum_firmware, author="", description=""):
    info = struct.pack(ASSET_INFO, _text(identifier, 48), _text(name, 32), _text(author, 32), _text(description, 128))
    header_size = struct.calcsize(ASSET_HEADER)
    data_offset = align(header_size + len(info), ASSET_DATA_ALIGNMENT)
    file = bytearray(data_offset + len(data))
    file[header_size:header_size + len(info)] = info
    file[data_offset:] = data

    def header(crc):
        return struct.pack(ASSET_HEADER, ASSET_SIGNATURE, ASSET_FORMAT_MAJOR, ASSET_FORMAT_MINOR, header_size,
                           len(file), crc, asset_type, TYPE_VERSIONS[asset_type], 0, *_version(version), 0,
                           *_version(minimum_firmware), 0, header_size, data_offset, len(data), 0, 0, 0)

    file[:header_size] = header(0)
    file[:header_size] = header(crc32(bytes(file[CRC_START:])))
    return bytes(file)


def read_asset(file):
    """Check a whole .dsa and return its fields; FormatError if anything is wrong."""
    file = bytes(file)
    if len(file) < 72:
        raise FormatError("too short for an asset header")
    (signature, major, _minor, header_size, file_size, crc, asset_type, type_version, _flags,
     v0, v1, v2, _vr, f0, f1, f2, _fr, info_offset, data_offset, data_size, *_reserved) = struct.unpack_from(ASSET_HEADER, file)
    if signature != ASSET_SIGNATURE or major != ASSET_FORMAT_MAJOR:
        raise FormatError("not an asset file this reader knows")
    if header_size < 72 or file_size != len(file) or header_size > file_size:
        raise FormatError("sizes don't match the file")
    if info_offset < header_size or info_offset + 240 > file_size:
        raise FormatError("info lies outside the file")
    if data_offset % ASSET_DATA_ALIGNMENT or data_offset < info_offset + 240 or data_size > file_size - data_offset:
        raise FormatError("data lies outside the file")
    if crc32(file[CRC_START:]) != crc:
        raise FormatError("CRC doesn't match")
    identifier, name, author, description = (_untext(part) for part in struct.unpack_from(ASSET_INFO, file, info_offset))
    return {
        "type": asset_type, "type_version": type_version, "version": (v0, v1, v2), "minimum_firmware": (f0, f1, f2),
        "identifier": identifier, "name": name, "author": author, "description": description,
        "data": file[data_offset:data_offset + data_size],
    }


# ---------------------------------------------------------------------------
# FONT data
# ---------------------------------------------------------------------------

FONT_HEADER = "<IHBBBBHIIII"            # 28 bytes
FONT_GLYPH = "<IBBBbb3x"                # 12 bytes, FontGlyph (font.h)


def build_font_data(codepoints, nominal_size, line_height, ascent, descent, glyphs, bitmap):
    """glyphs: (bitmap_offset, width, height, advance, offset_x, offset_y) for each codepoint, in order."""
    codepoints = list(codepoints)
    if not 1 <= len(codepoints) <= 0xFFFF or len(glyphs) != len(codepoints):
        raise FormatError("a font holds 1 to 65535 characters, one glyph each")
    sparse = codepoints != list(range(codepoints[0], codepoints[0] + len(codepoints)))
    table = b"".join(struct.pack(FONT_GLYPH, *glyph) for glyph in glyphs)
    codepoint_table = struct.pack(f"<{len(codepoints)}I", *codepoints) if sparse else b""
    glyphs_offset = struct.calcsize(FONT_HEADER)
    codepoints_offset = glyphs_offset + len(table) if sparse else 0
    bitmap_offset = glyphs_offset + len(table) + len(codepoint_table)
    header = struct.pack(FONT_HEADER, codepoints[0], len(codepoints), min(nominal_size, 255), line_height, ascent,
                         descent, 0, glyphs_offset, codepoints_offset, bitmap_offset, len(bitmap))
    return header + table + codepoint_table + bytes(bitmap)


# ---------------------------------------------------------------------------
# SPR data: small sprites, kept packed
# ---------------------------------------------------------------------------

SPRITE_HEADER = "<HHHBBBBHI"               # 16 bytes, then the table: one byte for each of 1 << BitsPerPixel slots
SPRITE_BITS = (2, 4, 5)                    # 4, 16 or 32 slots
SPRITE_MAX_SIDE = 128
SPRITE_MAX_FRAMES = 64
SPRITE_MAX_PIXEL_BYTES = 20480
SPRITE_GAME_PALETTE = 0
SPRITE_STANDARD_COLOURS = 1
SPRITE_NO_TRANSPARENT = 0xFF
STANDARD_COLOUR_COUNT = 18                 # render.h, RENDER_STANDARD_COLOUR_COUNT
STANDARD_PALETTE = [0x000000, 0xFFFFFF, 0x808080, 0x404040, 0xC0C0C0, 0xE53935, 0x8E1B1B, 0xFB8C00, 0xFDD835,
                    0x43A047, 0x1B5E20, 0x00BCD4, 0x1E88E5, 0x0D2A6B, 0x8E24AA, 0xF06292, 0x795548, 0x87CEEB]
FLIP_HORIZONTAL = 1
FLIP_VERTICAL = 2


def sprite_row_bytes(width, bits):
    return (width * bits + 7) // 8


def sprite_pixels_offset(bits):
    """Where the pixels start: right after the header and the table (20, 32 or 48)."""
    return struct.calcsize(SPRITE_HEADER) + (1 << bits)


def sprite_bits(slots):
    """The fewest bits a pixel for this many slots: 2, 4 or 5."""
    for bits in SPRITE_BITS:
        if slots <= 1 << bits:
            return bits
    raise FormatError(f"a sprite has at most {1 << SPRITE_BITS[-1]} colours")


def build_sprite(width, height, frames, table, colours=SPRITE_GAME_PALETTE, transparent=None, bits=None):
    """SPR data. frames: lists of Width x Height slot numbers, row by row. table: palette numbers for the slots.
    bits None picks the fewest that hold every slot used: 2, 4 or 5."""
    table = list(table)
    if bits is None:
        bits = sprite_bits(max([len(table)] + [max(frame, default=0) + 1 for frame in frames]))
    if bits not in SPRITE_BITS:
        raise FormatError("a sprite has 2, 4 or 5 bits a pixel")
    slots = 1 << bits
    if len(table) > slots:
        raise FormatError(f"{bits} bits a pixel give at most {slots} colours")
    table = table + [0] * (slots - len(table))
    if transparent is not None:
        table[transparent] = 0
    row = sprite_row_bytes(width, bits)
    pixels = bytearray()
    for frame in frames:
        if len(frame) != width * height:
            raise FormatError("a frame's pixel count doesn't match the size")
        for y in range(height):
            line = bytearray(row)
            for x in range(width):
                value = frame[y * width + x]
                if not 0 <= value < slots:
                    raise FormatError("pixel value doesn't fit the bits")
                bit = x * bits                      # A row is a stream of bits, lowest first
                line[bit // 8] |= (value << (bit % 8)) & 0xFF
                if bit % 8 + bits > 8:
                    line[bit // 8 + 1] |= value >> (8 - bit % 8)
            pixels += line
    header = struct.pack(SPRITE_HEADER, width, height, len(frames), bits, colours,
                         SPRITE_NO_TRANSPARENT if transparent is None else transparent, 0, 0,
                         sprite_pixels_offset(bits)) + bytes(table)
    data = header + bytes(pixels)
    read_sprite(data)
    return data


def read_sprite(data):
    """Check SPR data and return its fields, with frames as lists of slot numbers."""
    data = bytes(data)
    if len(data) < struct.calcsize(SPRITE_HEADER):
        raise FormatError("too short for a sprite header")
    width, height, count, bits, colours, transparent, r0, r1, offset = struct.unpack_from(SPRITE_HEADER, data)
    if not (1 <= width <= SPRITE_MAX_SIDE and 1 <= height <= SPRITE_MAX_SIDE and 1 <= count <= SPRITE_MAX_FRAMES):
        raise FormatError("sprite size out of range")
    if bits not in SPRITE_BITS or colours not in (SPRITE_GAME_PALETTE, SPRITE_STANDARD_COLOURS) or r0 or r1:
        raise FormatError("unknown sprite settings")
    slots = 1 << bits
    if len(data) < sprite_pixels_offset(bits):
        raise FormatError("too short for the colour table")
    table = data[struct.calcsize(SPRITE_HEADER):sprite_pixels_offset(bits)]
    if transparent != SPRITE_NO_TRANSPARENT and (transparent >= slots or table[transparent]):
        raise FormatError("transparent slot is wrong")
    if colours == SPRITE_STANDARD_COLOURS and max(table) >= STANDARD_COLOUR_COUNT:
        raise FormatError("standard colour out of range")
    row = sprite_row_bytes(width, bits)
    size = count * height * row
    if size > SPRITE_MAX_PIXEL_BYTES:
        raise FormatError("sprite has too many pixels")
    if offset != sprite_pixels_offset(bits) or offset + size != len(data):
        raise FormatError("pixels don't follow the table, or don't fill the data exactly")
    frames = []
    for frame in range(count):
        values = []
        for y in range(height):
            line = data[offset + (frame * height + y) * row:][:row]
            line += bytes(1)                        # Room to read a pixel that ends in the last byte
            values += [((line[(x * bits) // 8] | line[(x * bits) // 8 + 1] << 8) >> ((x * bits) % 8)) & (slots - 1)
                       for x in range(width)]
        frames.append(values)
    return {"width": width, "height": height, "bits": bits, "colours": colours,
            "transparent": None if transparent == SPRITE_NO_TRANSPARENT else transparent,
            "table": list(table[:slots]), "frames": frames}


def nearest_colour(rgb, palette):
    """The palette number the firmware uses for a colour: the least 2dR^2 + 4dG^2 + 3dB^2, lowest number on a tie
    (render.c, as Render_MakeShadeTable)."""
    best, nearest = None, 0
    for index, entry in enumerate(palette):
        distance = (2 * (((entry >> 16) & 255) - ((rgb >> 16) & 255)) ** 2 + 4 * (((entry >> 8) & 255) - ((rgb >> 8) & 255)) ** 2
                    + 3 * ((entry & 255) - (rgb & 255)) ** 2)
        if best is None or distance < best:
            best, nearest = distance, index
    return nearest


def sprite_colours(sprite, game_palette=None):
    """The screen palette numbers a loaded sprite draws its slots in. Standard colours are mapped to the nearest
    colours of the game's palette (none: the standard palette, which needs no mapping)."""
    if sprite["colours"] == SPRITE_GAME_PALETTE or game_palette is None:
        return list(sprite["table"])
    return [nearest_colour(STANDARD_PALETTE[entry], game_palette) for entry in sprite["table"]]


def draw_sprite(sprite, frame, scale=1, flip=0, game_palette=None):
    """What Render_DrawSprite() draws, unclipped: rows of palette numbers, None where nothing is drawn.
    Scale is 1 to 255 (0 draws nothing); building the whole image at a large scale is slow."""
    colours = sprite_colours(sprite, game_palette)
    width, height = sprite["width"], sprite["height"]
    values = sprite["frames"][frame]
    out = []
    for dy in range(height * scale):
        sy = dy // scale
        sy = height - 1 - sy if flip & FLIP_VERTICAL else sy
        line = []
        for dx in range(width * scale):
            sx = dx // scale
            sx = width - 1 - sx if flip & FLIP_HORIZONTAL else sx
            slot = values[sy * width + sx]
            line.append(None if slot == sprite["transparent"] else colours[slot])
        out.append(line)
    return out


# ---------------------------------------------------------------------------
# PCM data
# ---------------------------------------------------------------------------

SAMPLE_HEADER = "<IIIHH"                # 16 bytes
SAMPLE_RATE_HZ = 24000                  # mixer.h, the rate the mixer plays at
SAMPLE_RATES = (24000, 12000, 8000)     # Rates a clip can be recorded at (type version 2; version 1 only 24000)
PCM16 = 0
IMA_ADPCM = 1


def build_sample(samples, encoding=PCM16, rate=SAMPLE_RATE_HZ):
    if rate not in SAMPLE_RATES:
        raise FormatError(f"a sample is recorded at {', '.join(map(str, SAMPLE_RATES))} Hz, not {rate}")
    header_size = struct.calcsize(SAMPLE_HEADER)
    if encoding == PCM16:
        body = struct.pack(f"<{len(samples)}h", *samples)
    else:
        body = adpcm_encode(samples)
    return struct.pack(SAMPLE_HEADER, rate, len(samples), header_size, encoding, 0) + body


def read_sample(data, type_version=2):
    """Check PCM data and return the decoded 16-bit samples."""
    return read_sample_info(data, type_version)[1]


def read_sample_info(data, type_version=2):
    """Check PCM data and return (rate, decoded 16-bit samples)."""
    data = bytes(data)
    if len(data) < 16:
        raise FormatError("too short for a sample header")
    rate, count, offset, encoding, reserved = struct.unpack_from(SAMPLE_HEADER, data)
    if type_version == 1 and (encoding or reserved or rate != SAMPLE_RATE_HZ):
        raise FormatError("unknown sample settings")  # Version 1: one 32-bit Reserved, 0, and only 24000 Hz
    if rate not in SAMPLE_RATES or count == 0 or reserved or encoding not in (PCM16, IMA_ADPCM):
        raise FormatError("unknown sample settings")
    if offset < 16 or offset > len(data):
        raise FormatError("samples lie outside the data")
    if encoding == PCM16:
        if offset % 2 or count > (len(data) - offset) // 2:
            raise FormatError("samples lie outside the data")
        return rate, list(struct.unpack_from(f"<{count}h", data, offset))
    if offset % 4 or adpcm_size(count) > len(data) - offset:
        raise FormatError("samples lie outside the data")
    return rate, adpcm_decode(data[offset:offset + adpcm_size(count)], count)


def _divide(numerator, denominator):
    """Whole-number division rounding towards zero, as C does."""
    quotient = abs(numerator) // abs(denominator)
    return quotient if (numerator >= 0) == (denominator > 0) else -quotient


def play_sample(samples, rate, loop, count):
    """The first `count` values the mixer plays for a clip, at 24000 Hz, before
    its channel volume (firmware/system/mixer.c, Mixer_MixSlowSound).

    Each recorded sample s[i] lasts step = 24000 / rate mixer samples:

        s[i] + ((s[i + 1] - s[i]) * phase) // step    for phase 0 .. step - 1

    with // rounding towards zero. After the last sample comes the first when
    the clip loops; otherwise the last one again, and the clip then ends, so
    an unlooped clip plays len(samples) * step values. Then each value v is
    added to the mix as (v * volume) // 256, also rounding towards zero.
    """
    step = SAMPLE_RATE_HZ // rate
    out = []
    position, phase = 0, 0
    while len(out) < count:
        current = samples[position]
        following = samples[position + 1] if position + 1 < len(samples) else (samples[0] if loop else current)
        out.append(current + _divide((following - current) * phase, step))
        phase += 1
        if phase == step:
            phase, position = 0, position + 1
            if position == len(samples):
                if not loop:
                    break
                position = 0
    return out


# ---------------------------------------------------------------------------
# Game files (.dsg) format 2: DEPS, ASET and the bundle trailer
# ---------------------------------------------------------------------------

GAME_HEADER = "<8sHHIIIIHH4H4HIII3I"    # 72 bytes
CHUNK = "<IIII"
CHUNK_DEPENDENCIES = 0x53504544         # "DEPS"
CHUNK_ASSETS = 0x54455341               # "ASET"
DEPENDENCY = "<48sI4H32sI"              # 96 bytes
DEPENDENCY_SIZE = 96
MAX_DEPENDENCIES = 16
MAX_PRIVATE_ASSETS = 64
MAX_BUNDLED_ASSETS = 16
BUNDLE_MAGIC = 0x4C444E42               # "BNDL"
BUNDLE_VERSION = 1
BUNDLE_HEADER = "<IIIIII"               # 24 bytes


# Asset memory a running game's assets share, in firmware 1.2.0 (docs/file-formats.md, section 14).
ASSET_MEMORY_BYTES = 121152


STREAM_THRESHOLD_BYTES = 16384         # clip_stream.h: longer IMA ADPCM samples play from the drive
MAX_STREAMED_SAMPLES = 16               # A game's first 16 such samples, in load order
FONT_STREAM_THRESHOLD_BYTES = 16384     # font_stream.h: larger fonts, bitmap last, are drawn from the drive
MAX_STREAMED_FONTS = 8                  # A game's first 8 such fonts, in load order


def loaded_size(asset):
    """Bytes an asset uses in asset memory when loaded, for read_asset()'s result. Everything stays as stored,
    sprites included. A sample that streams (streams_from_drive) uses none, and a font that streams
    (font_streams_from_drive) only streamed_font_size(); see asset_memory()."""
    return align(len(asset["data"]), 32)


def streams_from_drive(asset):
    """Whether the firmware may play this sample from the drive instead of loading it: an IMA ADPCM sample
    (type version 2) with more than STREAM_THRESHOLD_BYTES of data."""
    data = asset["data"]
    return (asset["type"] == TYPE_SAMPLE and asset["type_version"] >= 2 and len(data) > STREAM_THRESHOLD_BYTES
            and struct.unpack_from(SAMPLE_HEADER, data)[3] == IMA_ADPCM)


def font_streams_from_drive(asset):
    """Whether the firmware may draw this font from the drive instead of loading it whole: a font with more than
    FONT_STREAM_THRESHOLD_BYTES of data whose bitmap comes last, after the header and tables."""
    data = asset["data"]
    if asset["type"] != TYPE_FONT or len(data) <= FONT_STREAM_THRESHOLD_BYTES or len(data) < struct.calcsize(FONT_HEADER):
        return False
    bitmap_offset, bitmap_size = struct.unpack_from(FONT_HEADER, data)[9:11]
    return struct.calcsize(FONT_HEADER) <= bitmap_offset <= len(data) and bitmap_size == len(data) - bitmap_offset


def streamed_font_size(asset):
    """Asset memory a streamed font uses: its header and tables (the data before the bitmap), aligned."""
    return align(struct.unpack_from(FONT_HEADER, asset["data"])[9], 32)


def asset_memory(assets, slots_taken=0, font_slots_taken=0):
    """(bytes, streamed) for a game's assets in the order the firmware loads them: shared ones in DEPS order,
    then private ones in ASET order. The first MAX_STREAMED_SAMPLES - slots_taken samples that stream use no
    asset memory, and the first MAX_STREAMED_FONTS - font_slots_taken fonts that stream use only
    streamed_font_size(); every other asset uses loaded_size(). streamed counts both. slots_taken and
    font_slots_taken are the samples and fonts the game needs but does not carry, which may take places first."""
    total, samples, fonts = 0, 0, 0
    for asset in assets:
        if samples + slots_taken < MAX_STREAMED_SAMPLES and streams_from_drive(asset):
            samples += 1
        elif fonts + font_slots_taken < MAX_STREAMED_FONTS and font_streams_from_drive(asset):
            fonts += 1
            total += streamed_font_size(asset)
        else:
            total += loaded_size(asset)
    return total, samples + fonts


def build_dependencies(entries):
    """entries: (identifier, type, "major.minor.patch", plain name)."""
    if len(entries) > MAX_DEPENDENCIES:
        raise FormatError("too many dependencies")
    out = struct.pack("<II", DEPENDENCY_SIZE, len(entries))
    for identifier, asset_type, version, name in entries:
        out += struct.pack(DEPENDENCY, _text(identifier, 48), asset_type, *_version(version), 0, _text(name, 32), 0)
    return out


def read_dependencies(chunk):
    chunk = bytes(chunk)
    if len(chunk) < 8:
        raise FormatError("DEPS too short")
    entry_size, count = struct.unpack_from("<II", chunk)
    if entry_size < DEPENDENCY_SIZE or entry_size % 4 or count > MAX_DEPENDENCIES or len(chunk) != 8 + count * entry_size:
        raise FormatError("DEPS sizes are wrong")
    entries = []
    for index in range(count):
        identifier, asset_type, major, minor, patch, _r, name, _reserved = struct.unpack_from(DEPENDENCY, chunk, 8 + index * entry_size)
        entries.append((_untext(identifier), asset_type, (major, minor, patch), _untext(name)))
    return entries


def _file_table(files, base, count_limit, alignment):
    if not 1 <= len(files) <= count_limit:
        raise FormatError("wrong number of files")
    table_end = base + 8 * len(files)
    offsets, position = [], align(table_end, alignment)
    for file in files:
        offsets.append(position)
        position = align(position + len(file), alignment)
    body = bytearray(position)
    for offset, file in zip(offsets, files):
        body[offset:offset + len(file)] = file
    body[base:table_end] = b"".join(struct.pack("<II", offset, len(file)) for offset, file in zip(offsets, files))
    return body


def _read_file_table(block, base, count, limit):
    if not 1 <= count <= limit or base + 8 * count > len(block):
        raise FormatError("file table is wrong")
    files = []
    for index in range(count):
        offset, size = struct.unpack_from("<II", block, base + 8 * index)
        if offset < base + 8 * count or offset > len(block) or size > len(block) - offset:
            raise FormatError("file lies outside its block")
        files.append(read_asset(block[offset:offset + size]))
    return files


def build_private_assets(files):
    """The ASET chunk: Count, Reserved, then Count x (Offset, Size) from the chunk start, then the .dsa files."""
    body = _file_table(files, 8, MAX_PRIVATE_ASSETS, 4)
    body[0:8] = struct.pack("<II", len(files), 0)
    return bytes(body)


def read_private_assets(chunk):
    chunk = bytes(chunk)
    if len(chunk) < 8:
        raise FormatError("ASET too short")
    count, reserved = struct.unpack_from("<II", chunk)
    if reserved:
        raise FormatError("ASET reserved field is not 0")
    return _read_file_table(chunk, 8, count, MAX_PRIVATE_ASSETS)


def build_bundle(game, files):
    """Append a bundle trailer to a complete .dsg (whose FileSize is its length)."""
    body = _file_table(files, 24, MAX_BUNDLED_ASSETS, 4)
    body[0:24] = struct.pack(BUNDLE_HEADER, BUNDLE_MAGIC, BUNDLE_VERSION, len(body), 0, len(files), 0)
    body[12:16] = struct.pack("<I", crc32(bytes(body[16:])))
    return bytes(game) + bytes(body)


def split_bundle(file):
    """Return (game, bundled asset list or None). A trailer that isn't exactly right is ignored, as the firmware does."""
    file = bytes(file)
    file_size = struct.unpack_from("<I", file, 16)[0]
    if file_size > len(file):
        raise FormatError("file is shorter than its FileSize")
    game, rest = file[:file_size], file[file_size:]
    if len(rest) < 24:
        return game, None
    magic, version, size, crc, count, reserved = struct.unpack_from(BUNDLE_HEADER, rest)
    if magic != BUNDLE_MAGIC or version != BUNDLE_VERSION or size != len(rest) or reserved or crc32(rest[16:]) != crc:
        return game, None
    return game, _read_file_table(rest, 24, count, MAX_BUNDLED_ASSETS)
