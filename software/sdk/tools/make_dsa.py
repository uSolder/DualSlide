"""Package a font, sound, sample, sprite or data file as a DualSlide asset (.dsa).

The layout is in docs/file-formats.md; dsformat.py writes it. Fonts and
sprites need Pillow (pip install pillow); everything else needs only the
Python standard library.

    python make_dsa.py font --font PixelFont.ttf --size 16 ^
        --out pixel16.dsa --id dualslide.fonts.pixel-16 --name "Pixel 16" --version 1.0.0

    python make_dsa.py sound --json jump.json ^
        --out jump.dsa --id mygame.sounds.jump --name Jump --version 1.0.0

    python make_dsa.py sample --wav roar.wav --adpcm --rate 12000 ^
        --out roar.dsa --id mygame.samples.roar --name Roar --version 1.0.0

    python make_dsa.py sprite --png ship.png --frame-width 16 --frame-height 16 --colours standard ^
        --out ship.dsa --id mygame.sprites.ship --name Ship --version 1.0.0

    python make_dsa.py data --file level1.bin ^
        --out level1.dsa --id mygame.levels.one --name "Level 1" --version 1.0.0

A sound's JSON describes a Sound_TypeDef (firmware/system/sound.h), with the
same fields in lower case, words joined by underscores. Anything left out is 0,
which the firmware reads as its usual default:

    {
        "volume": 1.0, "loop": false, "single": false,
        "repeat_seconds": 0, "repeat_count": 0,
        "random_pitch": 0.05, "random_volume": 0,
        "layers": [
            { "wave": "square", "hz": 440, "end_hz": 880, "decay": 0.15 },
            { "wave": "noise", "filter": "lowpass", "filter_hz": 3000, "decay": 0.1 }
        ]
    }

Samples are converted to mono at --rate: 24000 Hz (the mixer's own rate, the
default), 12000 or 8000 Hz (half or a third the size; the mixer fills in
between samples, docs/file-formats.md section 6.4). --adpcm stores them as IMA
ADPCM, about a quarter of the size of 16-bit samples.

Sprites are small details: a ship, a coin, an icon. DualSlide games draw
their scenes with code, so a sprite is at most 128 x 128 pixels a frame, with
at most 32 colours, and 20 KB of pixels in all (8 frames of 64 x 64 at 32
colours). The PNG holds the frames side
by side, left to right then top to bottom, each --frame-width x
--frame-height (by default the whole PNG is one frame).

    --colours standard   the firmware's 18 standard colours (render.h). Needed
                         for a sprite several games share; each game shows it
                         in the nearest colours of its own palette. Each pixel
                         of the PNG must be one of the 18 colours exactly.
    --colours game       the game's own palette. A PNG with a palette (mode P)
                         keeps its colour numbers; otherwise give --palette, a
                         JSON list of "#RRGGBB" in the game's palette order,
                         and each pixel must be one of them exactly.

Pixels with alpha below 128 are see-through. Each colour, and see-through,
takes a slot. A sprite is stored at the fewest bits a pixel its slots need: 2
bits for up to 4 slots, 4 for up to 16, 5 for up to 32.
"""

import argparse
import array
import json
import re
import struct
import sys
import wave
import zlib
from pathlib import Path

import dsformat as ds

# --------------------------------------------------------------------------
# asset_file.h
# --------------------------------------------------------------------------

SIGNATURE = bytes([0x89, ord("D"), ord("S"), ord("A"), ord("\r"), ord("\n"), 0x1A, ord("\n")])
FORMAT_MAJOR = 1
FORMAT_MINOR = 0
DATA_ALIGNMENT = 16

TYPE_FONT = 0x544E4F46    # "FONT"
TYPE_SOUND = 0x20444E53   # "SND "
TYPE_SAMPLE = 0x204D4350  # "PCM "
TYPE_DATA = 0x41544144    # "DATA"
TYPE_VERSION = 1          # Data layout of every type in this script

HEADER_FORMAT = "<8sHHIIIIHH4H4HIII3I"  # AssetFile_HeaderTypeDef, 72 bytes
FONT_FORMAT = "<IHBBBBHIIII"            # AssetFile_FontTypeDef, 28 bytes
GLYPH_FORMAT = "<IBBBbb3x"              # FontGlyph (font.h), 12 bytes
SOUND_FORMAT = "<IIffffHBBI"            # AssetFile_SoundTypeDef, 32 bytes
LAYER_FORMAT = "<I9fI11fI4f"            # Sound_LayerTypeDef (sound.h), 108 bytes
SAMPLE_FORMAT = "<IIII"                 # AssetFile_SampleTypeDef, 16 bytes

IDENTIFIER_SIZE = 48
NAME_SIZE = 32
AUTHOR_SIZE = 32
DESCRIPTION_SIZE = 128

# The first firmware with format 2 games, IMG, ADPCM and the lower sample rates.
MINIMUM_FIRMWARE = "1.2.0"

MIXER_SAMPLE_RATE_HZ = 24000            # mixer.h
SOUND_MAX_LAYERS = 32                   # sound.h

WAVES = {"sine": 0, "triangle": 1, "square": 2, "saw": 3, "noise": 4}
FILTERS = {"none": 0, "lowpass": 1, "highpass": 2, "bandpass": 3}

# Sound_LayerTypeDef's floats, in order, around Wave, Filter and Patch.
LAYER_FLOATS_BEFORE_FILTER = ["hz", "end_hz", "slide_seconds", "delay", "attack", "hold", "decay", "volume", "duty"]
LAYER_FLOATS_AFTER_FILTER = ["filter_hz", "filter_end_hz", "resonance", "vibrato", "vibrato_hz", "tremolo",
                             "tremolo_hz", "fm_depth", "fm_ratio", "fm_decay", "drive"]
LAYER_KEYS = {"wave", "filter", "settings", *LAYER_FLOATS_BEFORE_FILTER, *LAYER_FLOATS_AFTER_FILTER}
SOUND_KEYS = {"volume", "loop", "single", "repeat_seconds", "repeat_count", "random_pitch", "random_volume", "layers"}

assert struct.calcsize(HEADER_FORMAT) == 72
assert struct.calcsize(FONT_FORMAT) == 28
assert struct.calcsize(GLYPH_FORMAT) == 12
assert struct.calcsize(SOUND_FORMAT) == 32
assert struct.calcsize(LAYER_FORMAT) == 108
assert struct.calcsize(SAMPLE_FORMAT) == 16


def fail(message):
    sys.exit(f"make_dsa: {message}")


def align(value, alignment):
    return (value + alignment - 1) // alignment * alignment


def parse_version(text, what):
    match = re.fullmatch(r"(\d+)\.(\d+)\.(\d+)", text)
    if not match:
        fail(f"{what} must look like 1.2.3, not '{text}'")
    numbers = tuple(int(part) for part in match.groups())
    if any(number > 0xFFFF for number in numbers):
        fail(f"{what} numbers must be below 65536")
    return numbers


def text_field(text, size, what):
    encoded = text.encode("utf-8")
    if len(encoded) >= size:
        fail(f"{what} is {len(encoded)} bytes; at most {size - 1} fit")
    return encoded.ljust(size, b"\0")

# --------------------------------------------------------------------------
# Types
# --------------------------------------------------------------------------


def build_font(args):
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "font_generator"))
    try:
        from bitmap_font_generator import generate_font
    except ImportError as error:
        fail(f"fonts need Pillow and tools/font_generator ({error})")

    if args.characters:
        codepoints = sorted({ord(character) for character in args.characters})
    else:
        if args.last < args.first:
            fail("--last must not be below --first")
        codepoints = list(range(args.first, args.last + 1))

    if not codepoints or len(codepoints) > 0xFFFF:
        fail("a font holds 1 to 65535 characters")

    font = generate_font(Path(args.font), args.size, codepoints, args.threshold)
    sparse = codepoints != list(range(codepoints[0], codepoints[0] + len(codepoints)))

    glyphs = bytearray()
    for glyph in font.glyphs:
        if not (0 <= glyph.width <= 255 and 0 <= glyph.height <= 255 and 0 <= glyph.advance <= 255
                and -128 <= glyph.offset_x <= 127 and -128 <= glyph.offset_y <= 127):
            fail(f"the glyph for U+{glyph.codepoint:04X} is too large for a DualSlide font; try a smaller --size")
        glyphs += struct.pack(GLYPH_FORMAT, glyph.bitmap_offset, glyph.width, glyph.height, glyph.advance,
                              glyph.offset_x, glyph.offset_y)

    for name, value in (("line height", font.line_height), ("ascent", font.ascent), ("descent", font.descent)):
        if not 0 <= value <= 255:
            fail(f"the font's {name} ({value}) does not fit; try a smaller --size")

    header_size = struct.calcsize(FONT_FORMAT)
    glyphs_offset = header_size
    codepoints_offset = glyphs_offset + len(glyphs) if sparse else 0
    codepoint_table = struct.pack(f"<{len(codepoints)}I", *codepoints) if sparse else b""
    bitmap_offset = glyphs_offset + len(glyphs) + len(codepoint_table)

    header = struct.pack(FONT_FORMAT, codepoints[0], len(codepoints), min(args.size, 255), font.line_height,
                         font.ascent, font.descent, 0, glyphs_offset, codepoints_offset, bitmap_offset, len(font.bitmap))
    return TYPE_FONT, header + glyphs + codepoint_table + font.bitmap


def number(value, what):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        fail(f"{what} must be a number")
    return float(value)


def build_sound(args):
    with open(args.json, encoding="utf-8") as file:
        sound = json.load(file)

    unknown = set(sound) - SOUND_KEYS
    if unknown:
        fail(f"unknown sound fields: {', '.join(sorted(unknown))}")

    layers = sound.get("layers", [])
    if not 1 <= len(layers) <= SOUND_MAX_LAYERS:
        fail(f"a sound has 1 to {SOUND_MAX_LAYERS} layers")

    layer_data = bytearray()
    for index, layer in enumerate(layers):
        where = f"layer {index + 1}"
        unknown = set(layer) - LAYER_KEYS
        if unknown:
            fail(f"{where}: unknown fields: {', '.join(sorted(unknown))}")

        wave_name = layer.get("wave", "sine")
        filter_name = layer.get("filter", "none")
        if wave_name not in WAVES:
            fail(f"{where}: wave must be one of {', '.join(WAVES)}")
        if filter_name not in FILTERS:
            fail(f"{where}: filter must be one of {', '.join(FILTERS)}")

        settings = layer.get("settings", [0, 0, 0, 0])
        if not isinstance(settings, list) or len(settings) != 4:
            fail(f"{where}: settings must be a list of four numbers")

        layer_data += struct.pack(
            LAYER_FORMAT,
            WAVES[wave_name],
            *(number(layer.get(key, 0), f"{where}: {key}") for key in LAYER_FLOATS_BEFORE_FILTER),
            FILTERS[filter_name],
            *(number(layer.get(key, 0), f"{where}: {key}") for key in LAYER_FLOATS_AFTER_FILTER),
            0,  # Patch: code, which an asset cannot carry
            *(number(value, f"{where}: settings") for value in settings))

    repeat_count = sound.get("repeat_count", 0)
    if not isinstance(repeat_count, int) or not 0 <= repeat_count <= 0xFFFF:
        fail("repeat_count must be a whole number from 0 to 65535")

    header = struct.pack(SOUND_FORMAT, len(layers), struct.calcsize(SOUND_FORMAT),
                         number(sound.get("volume", 0), "volume"),
                         number(sound.get("repeat_seconds", 0), "repeat_seconds"),
                         number(sound.get("random_pitch", 0), "random_pitch"),
                         number(sound.get("random_volume", 0), "random_volume"),
                         repeat_count, int(bool(sound.get("loop", False))), int(bool(sound.get("single", False))), 0)
    return TYPE_SOUND, header + layer_data


def build_sample(args):
    with wave.open(args.wav, "rb") as file:
        channels = file.getnchannels()
        width = file.getsampwidth()
        rate = file.getframerate()
        frames = file.readframes(file.getnframes())

    if width == 1:
        values = [(byte - 128) << 8 for byte in frames]
    elif width == 2:
        values = array.array("h")
        values.frombytes(frames)
        if sys.byteorder == "big":
            values.byteswap()
        values = list(values)
    else:
        fail("only 8-bit and 16-bit PCM WAV files are supported")

    mono = [sum(values[index:index + channels]) / channels for index in range(0, len(values), channels)]
    if not mono:
        fail("the WAV file holds no sound")

    # Below the target rate, a moving average over each output sample's span first, so high notes
    # that the lower rate cannot hold are softened rather than folded back as noise.
    target = args.rate
    if rate > target:
        span = rate / target
        sums = [0.0]
        for value in mono:
            sums.append(sums[-1] + value)
        mono = [(sums[min(len(mono), int(index + span))] - sums[int(index)]) / max(1, min(len(mono), int(index + span)) - int(index))
                for index in range(len(mono))]

    # Linear interpolation to the target rate.
    count = max(1, round(len(mono) * target / rate))
    samples = []
    for index in range(count):
        position = index * rate / target
        left = min(int(position), len(mono) - 1)
        right = min(left + 1, len(mono) - 1)
        value = mono[left] + (mono[right] - mono[left]) * (position - left)
        samples.append(max(-32768, min(32767, round(value * args.gain))))

    return TYPE_SAMPLE, ds.build_sample(samples, ds.IMA_ADPCM if args.adpcm else ds.PCM16, target)


def build_sprite(args):
    try:
        from PIL import Image
    except ImportError:
        fail("sprites need Pillow (pip install pillow)")

    picture = Image.open(args.png)
    sheet_width, sheet_height = picture.size
    width = args.frame_width or sheet_width
    height = args.frame_height or sheet_height
    if not (1 <= width <= ds.SPRITE_MAX_SIDE and 1 <= height <= ds.SPRITE_MAX_SIDE):
        fail(f"a sprite frame is 1 to {ds.SPRITE_MAX_SIDE} pixels on each side, not {width} x {height}")
    if sheet_width % width or sheet_height % height:
        fail(f"the PNG ({sheet_width} x {sheet_height}) is not a whole number of {width} x {height} frames")

    standard = args.colours == "standard"
    rgba = list(picture.convert("RGBA").getdata())
    if picture.mode == "P" and not standard and args.palette is None:
        numbers_of = list(picture.getdata())
        number = lambda index: numbers_of[index]
    else:
        if standard:
            palette = ds.STANDARD_PALETTE
        elif args.palette is not None:
            with open(args.palette, encoding="utf-8") as file:
                entries = json.load(file)
            if not isinstance(entries, list) or not 1 <= len(entries) <= 128:
                fail("--palette must be a JSON list of 1 to 128 colours")
            palette = []
            for entry in entries:
                if not isinstance(entry, str) or not re.fullmatch(r"#[0-9A-Fa-f]{6}", entry):
                    fail(f"--palette: '{entry}' is not a colour like #1E88E5")
                palette.append(int(entry[1:], 16))
        else:
            fail("--colours game needs a PNG with a palette, or --palette")
        lookup = {}
        for index, colour in enumerate(palette):
            lookup.setdefault(colour, index)

        def number(index):
            red, green, blue, _ = rgba[index]
            colour = (red << 16) | (green << 8) | blue
            if colour not in lookup:
                fail(f"the pixel at {index % sheet_width}, {index // sheet_width} is #{colour:06X}, which is not in the "
                     f"{'standard' if standard else 'game'} palette")
            return lookup[colour]

    # Slots: see-through first, if any, then the colours in the order they appear.
    see_through = any(alpha < 128 for *_, alpha in rgba)
    table = [0] if see_through else []
    slot_of = {}
    frames = []
    for top in range(0, sheet_height, height):
        for left in range(0, sheet_width, width):
            frame = []
            for y in range(top, top + height):
                for x in range(left, left + width):
                    index = y * sheet_width + x
                    if rgba[index][3] < 128:
                        frame.append(0)
                        continue
                    colour = number(index)
                    if colour not in slot_of:
                        slot_of[colour] = len(table)
                        table.append(colour)
                    frame.append(slot_of[colour])
            frames.append(frame)

    if len(table) > 32:
        fail(f"the sprite uses {len(table) - see_through} colours{' and see-through' if see_through else ''}; at most 32 slots fit")
    if len(frames) > ds.SPRITE_MAX_FRAMES:
        fail(f"a sprite has at most {ds.SPRITE_MAX_FRAMES} frames, not {len(frames)}")
    bits = ds.sprite_bits(len(table))
    size = len(frames) * height * ds.sprite_row_bytes(width, bits)
    if size > ds.SPRITE_MAX_PIXEL_BYTES:
        fail(f"the frames take {size} bytes; a sprite holds at most {ds.SPRITE_MAX_PIXEL_BYTES}")

    data = ds.build_sprite(width, height, frames, table,
                           ds.SPRITE_STANDARD_COLOURS if standard else ds.SPRITE_GAME_PALETTE,
                           transparent=0 if see_through else None, bits=bits)
    print(f"{len(frames)} frame(s) of {width} x {height}, {len(table)} slots, {bits} bits a pixel")
    return ds.TYPE_SPRITE, data


def build_data(args):
    with open(args.file, "rb") as file:
        return TYPE_DATA, file.read()

# --------------------------------------------------------------------------
# Asset file
# --------------------------------------------------------------------------


def build_asset_file(args, asset_type, data):
    if not re.fullmatch(r"[a-z0-9]+(?:[.-][a-z0-9]+)+", args.id):
        fail(f"identifier '{args.id}' must be lower case words joined by dots or dashes, such as dualslide.fonts.pixel-16")

    parse_version(args.version, "--version")
    parse_version(args.minimum_firmware, "--minimum-firmware")
    for text, size, what in ((args.id, IDENTIFIER_SIZE, "--id"), (args.name, NAME_SIZE, "--name"),
                             (args.author, AUTHOR_SIZE, "--author"), (args.description, DESCRIPTION_SIZE, "--description")):
        text_field(text, size, what)

    body = ds.build_asset(asset_type, data, args.id, args.name, args.version, args.minimum_firmware,
                          args.author, args.description)
    asset = ds.read_asset(body)

    with open(args.out, "wb") as file:
        file.write(body)

    print(f"{args.out}: {args.name} {args.version}, {args.command}, {len(data)} bytes of data")
    if ds.streams_from_drive(asset):
        print(f"  over {ds.STREAM_THRESHOLD_BYTES} bytes of ADPCM: it plays from the drive and needs no asset memory "
              f"(one of a game's {ds.MAX_STREAMED_SAMPLES} long samples)")
    if ds.font_streams_from_drive(asset):
        print(f"  over {ds.FONT_STREAM_THRESHOLD_BYTES} bytes: it is drawn from the drive and needs only "
              f"{ds.streamed_font_size(asset)} bytes of asset memory for its tables (one of a game's {ds.MAX_STREAMED_FONTS} large fonts)")


def main():
    parser = argparse.ArgumentParser(description="Package a font, sound, sample, sprite or data file as a DualSlide asset (.dsa).")
    commands = parser.add_subparsers(dest="command", required=True)

    font = commands.add_parser("font", help="a bitmap font, rendered from a TTF or OTF file")
    font.add_argument("--font", required=True, help="TTF or OTF file")
    font.add_argument("--size", type=int, required=True, help="size in pixels")
    font.add_argument("--first", type=int, default=32, help="first character (default 32, space)")
    font.add_argument("--last", type=int, default=126, help="last character (default 126, ~)")
    font.add_argument("--characters", help="only these characters, instead of --first to --last")
    font.add_argument("--threshold", type=int, default=128, help="coverage, 0 to 255, that makes a pixel set (default 128)")

    sound = commands.add_parser("sound", help="a sound for Sound_Play(), described in JSON")
    sound.add_argument("--json", required=True, help="the sound, as described at the top of this script")

    sample = commands.add_parser("sample", help="a recorded sound, from a PCM WAV file")
    sample.add_argument("--wav", required=True, help="8-bit or 16-bit PCM WAV file, any rate, mono or stereo")
    sample.add_argument("--gain", type=float, default=1.0, help="volume multiplier (default 1.0)")
    sample.add_argument("--rate", type=int, choices=ds.SAMPLE_RATES, default=MIXER_SAMPLE_RATE_HZ,
                        help="rate to store it at: 24000 (default), 12000 or 8000 Hz")
    sample.add_argument("--adpcm", action="store_true", help="store as IMA ADPCM, about a quarter of the size")

    sprite = commands.add_parser("sprite", help="a small picture for details, from a PNG file; can hold several frames")
    sprite.add_argument("--png", required=True, help="PNG file, frames side by side")
    sprite.add_argument("--frame-width", type=int, help="width of a frame (default: the whole PNG)")
    sprite.add_argument("--frame-height", type=int, help="height of a frame (default: the whole PNG)")
    sprite.add_argument("--colours", choices=("standard", "game"), required=True,
                        help="standard: the firmware's 18 colours, for shared sprites; game: the game's own palette")
    sprite.add_argument("--palette", help="for --colours game: JSON list of \"#RRGGBB\" in the game's palette order")

    data = commands.add_parser("data", help="any file, for the game to read")
    data.add_argument("--file", required=True, help="the file")

    for command in (font, sound, sample, sprite, data):
        command.add_argument("--out", required=True, help="asset file to write, such as pixel16.dsa")
        command.add_argument("--id", required=True, help="unique, permanent identifier, such as dualslide.fonts.pixel-16")
        command.add_argument("--name", required=True, help="a name people can read")
        command.add_argument("--version", required=True, help="asset version, such as 1.0.0")
        command.add_argument("--author", default="", help="who made it")
        command.add_argument("--description", default="", help="a sentence about it")
        command.add_argument("--minimum-firmware", default=MINIMUM_FIRMWARE,
                             help=f"first firmware that can use it (default {MINIMUM_FIRMWARE})")

    args = parser.parse_args()
    builders = {"font": build_font, "sound": build_sound, "sample": build_sample, "sprite": build_sprite, "data": build_data}
    asset_type, payload = builders[args.command](args)
    build_asset_file(args, asset_type, payload)


if __name__ == "__main__":
    main()
