"""Package a font, sound, sample or data file as a DualSlide asset (.dsa).

The layout is defined in firmware/games/asset_file.h; this script writes
format 1.0. Fonts need Pillow (pip install pillow); everything else needs only
the Python standard library.

    python make_dsa.py font --font PixelFont.ttf --size 16 ^
        --out pixel16.dsa --id dualslide.fonts.pixel-16 --name "Pixel 16" --version 1.0.0

    python make_dsa.py sound --json jump.json ^
        --out jump.dsa --id mygame.sounds.jump --name Jump --version 1.0.0

    python make_dsa.py sample --wav roar.wav ^
        --out roar.dsa --id mygame.samples.roar --name Roar --version 1.0.0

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

Samples are converted to mono 16-bit at the firmware's mixer rate.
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

# firmware_version.h when assets arrived; an asset needs no newer firmware than this.
MINIMUM_FIRMWARE = "1.1.0"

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

    # Linear interpolation to the mixer's rate.
    count = max(1, round(len(mono) * MIXER_SAMPLE_RATE_HZ / rate))
    samples = array.array("h")
    for index in range(count):
        position = index * rate / MIXER_SAMPLE_RATE_HZ
        left = min(int(position), len(mono) - 1)
        right = min(left + 1, len(mono) - 1)
        value = mono[left] + (mono[right] - mono[left]) * (position - left)
        samples.append(max(-32768, min(32767, round(value * args.gain))))

    if sys.byteorder == "big":
        samples.byteswap()

    header = struct.pack(SAMPLE_FORMAT, MIXER_SAMPLE_RATE_HZ, len(samples), struct.calcsize(SAMPLE_FORMAT), 0)
    return TYPE_SAMPLE, header + samples.tobytes()


def build_data(args):
    with open(args.file, "rb") as file:
        return TYPE_DATA, file.read()

# --------------------------------------------------------------------------
# Asset file
# --------------------------------------------------------------------------


def build_asset_file(args, asset_type, data):
    if not re.fullmatch(r"[a-z0-9]+(?:[.-][a-z0-9]+)+", args.id):
        fail(f"identifier '{args.id}' must be lower case words joined by dots or dashes, such as dualslide.fonts.pixel-16")

    version = parse_version(args.version, "--version")
    minimum_firmware = parse_version(args.minimum_firmware, "--minimum-firmware")

    info = (text_field(args.id, IDENTIFIER_SIZE, "--id")
            + text_field(args.name, NAME_SIZE, "--name")
            + text_field(args.author, AUTHOR_SIZE, "--author")
            + text_field(args.description, DESCRIPTION_SIZE, "--description"))

    header_size = struct.calcsize(HEADER_FORMAT)
    info_offset = header_size
    data_offset = align(info_offset + len(info), DATA_ALIGNMENT)
    file_size = data_offset + len(data)

    body = bytearray(file_size)
    body[info_offset:info_offset + len(info)] = info
    body[data_offset:] = data

    def header(crc):
        return struct.pack(HEADER_FORMAT, SIGNATURE, FORMAT_MAJOR, FORMAT_MINOR, header_size, file_size, crc,
                           asset_type, TYPE_VERSION, 0, *version, 0, *minimum_firmware, 0,
                           info_offset, data_offset, len(data), 0, 0, 0)

    body[0:header_size] = header(0)
    crc = zlib.crc32(bytes(body[24:])) & 0xFFFFFFFF
    body[0:header_size] = header(crc)

    with open(args.out, "wb") as file:
        file.write(body)

    print(f"{args.out}: {args.name} {args.version}, {args.command}, {len(data)} bytes of data")


def main():
    parser = argparse.ArgumentParser(description="Package a font, sound, sample or data file as a DualSlide asset (.dsa).")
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

    data = commands.add_parser("data", help="any file, for the game to read")
    data.add_argument("--file", required=True, help="the file")

    for command in (font, sound, sample, data):
        command.add_argument("--out", required=True, help="asset file to write, such as pixel16.dsa")
        command.add_argument("--id", required=True, help="unique, permanent identifier, such as dualslide.fonts.pixel-16")
        command.add_argument("--name", required=True, help="a name people can read")
        command.add_argument("--version", required=True, help="asset version, such as 1.0.0")
        command.add_argument("--author", default="", help="who made it")
        command.add_argument("--description", default="", help="a sentence about it")
        command.add_argument("--minimum-firmware", default=MINIMUM_FIRMWARE,
                             help=f"first firmware that can use it (default {MINIMUM_FIRMWARE})")

    args = parser.parse_args()
    builders = {"font": build_font, "sound": build_sound, "sample": build_sample, "data": build_data}
    asset_type, payload = builders[args.command](args)
    build_asset_file(args, asset_type, payload)


if __name__ == "__main__":
    main()
