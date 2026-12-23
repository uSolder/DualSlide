"""Write the sample files of docs/file-formats.md into docs/format-samples.

    python make_format_samples.py

Every file is built and then read back with dsformat.py, and expected.json
records what a correct reader gets from each one.
"""

import json
import re
import struct
import sys
from pathlib import Path

import dsformat as ds

OUT = Path(__file__).resolve().parents[2] / "docs" / "format-samples"

# A 5 x 4 arrow in two frames, 2 bits a pixel: slot 0 see-through, 1 white, 2 blue, 3 dark blue.
ARROW = [[0, 0, 1, 0, 0,
          0, 1, 2, 1, 0,
          1, 2, 2, 2, 1,
          0, 3, 3, 3, 0],
         [0, 0, 1, 0, 0,
          0, 1, 3, 1, 0,
          1, 3, 3, 3, 1,
          0, 2, 2, 2, 0]]
ARROW_TABLE = [0, 1, 12, 13]              # Standard colours: (see-through), white, blue, dark blue
# A 3 x 2 sprite with 6 of a game's own colours, 4 bits a pixel, nothing see-through.
GEM = [[0, 1, 2,
        3, 4, 5]]
GEM_TABLE = [10, 11, 12, 13, 14, 15]
# A 9 x 3 sprite in two frames with 21 of a game's own colours and see-through: 22 slots, so 5 bits a pixel.
# Nine columns put a pixel at every bit position, so some pixels cross a byte boundary.
GLOW = [[(x * 7 + y * 3 + f * 5) % 22 for y in range(3) for x in range(9)] for f in range(2)]
GLOW_TABLE = [0] + list(range(100, 121))
# A game palette, to show how standard colours are matched to a game's own.
EXAMPLE_PALETTE = [0x000000, 0xF0F0F0, 0x2060C0, 0x102040, 0xFF0000]
SAMPLES = [0, 1000, 2000, 1000, 0, -1000, -2000, -1000, 0]

ARCHITECTURE_M7HF = 0x4648374D
CHUNK_INFO, CHUNK_CODE, CHUNK_RELOCATIONS = 0x4F464E49, 0x45444F43, 0x4F4C4552
REQUIRED = 1


def asset(kind, data, identifier, name):
    return ds.build_asset(kind, data, identifier, name, "1.0.0", "1.2.0", author="DualSlide")


def game(dependencies, private):
    """A structurally complete format 2 game. Its code is a placeholder: it is a format sample, not a game."""
    info = struct.pack(ds.ASSET_INFO, ds._text("dualslide.samples.format-sample", 48), ds._text("Format Sample", 32),
                       ds._text("DualSlide", 32), ds._text("Shows the layout of a game file.", 128))
    code = struct.pack("<IIII", 16, 0, 1, 4) + bytes(16)
    chunks = [(CHUNK_INFO, info), (CHUNK_CODE, code), (CHUNK_RELOCATIONS, b""),
              (ds.CHUNK_DEPENDENCIES, ds.build_dependencies(dependencies)),
              (ds.CHUNK_ASSETS, ds.build_private_assets(private))]
    table_offset = 72
    position = table_offset + 16 * len(chunks)
    table, body = b"", b""
    for identifier, data in chunks:
        position = ds.align(position, 4)
        body += bytes(position - (table_offset + 16 * len(chunks) + len(body)))
        table += struct.pack(ds.CHUNK, identifier, REQUIRED, position, len(data))
        body += data
        position += len(data)
    size = 72 + len(table) + len(body)

    def header(crc):
        return struct.pack(ds.GAME_HEADER, b"\x89DSG\r\n\x1a\n", 2, 0, 72, size, crc, ARCHITECTURE_M7HF, 2, 0,
                           1, 2, 0, 0, 1, 0, 0, 0, table_offset, len(chunks), 32, 0, 0, 0)

    file = header(0) + table + body
    return header(ds.crc32(file[ds.CRC_START:])) + table + body


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    expected = {}

    arrow = asset(ds.TYPE_SPRITE, ds.build_sprite(5, 4, ARROW, ARROW_TABLE, ds.SPRITE_STANDARD_COLOURS, transparent=0),
                  "dualslide.samples.arrow", "Arrow")
    gem = asset(ds.TYPE_SPRITE, ds.build_sprite(3, 2, GEM, GEM_TABLE, ds.SPRITE_GAME_PALETTE),
                "dualslide.samples.gem", "Gem")
    glow = asset(ds.TYPE_SPRITE, ds.build_sprite(9, 3, GLOW, GLOW_TABLE, ds.SPRITE_GAME_PALETTE, transparent=0),
                 "dualslide.samples.glow", "Glow")
    adpcm = asset(ds.TYPE_SAMPLE, ds.build_sample(SAMPLES, ds.IMA_ADPCM), "dualslide.samples.wobble", "Wobble")
    pcm = asset(ds.TYPE_SAMPLE, ds.build_sample(SAMPLES, ds.PCM16), "dualslide.samples.wobble-pcm", "Wobble PCM")
    data = asset(ds.TYPE_DATA, b"Hello, DualSlide!", "dualslide.samples.greeting", "Greeting")
    slow = {rate: asset(ds.TYPE_SAMPLE, ds.build_sample(SAMPLES, ds.PCM16, rate), f"dualslide.samples.wobble-{rate}",
                        f"Wobble {rate}") for rate in (12000, 8000)}
    slow_adpcm = asset(ds.TYPE_SAMPLE, ds.build_sample(SAMPLES, ds.IMA_ADPCM, 8000), "dualslide.samples.wobble-adpcm-8000",
                       "Wobble ADPCM 8000")
    bad_rate = bytearray(ds.build_sample(SAMPLES, ds.PCM16))
    struct.pack_into("<I", bad_rate, 0, 16000)            # Not one of the three rates
    bad_rate = asset(ds.TYPE_SAMPLE, bytes(bad_rate), "dualslide.samples.bad-rate", "Bad Rate")

    # Damaged on purpose, each with a correct CRC so only the inner check catches it.
    bad_sprite = bytearray(ds.build_sprite(5, 4, ARROW, ARROW_TABLE, ds.SPRITE_STANDARD_COLOURS, transparent=0))
    struct.pack_into("<H", bad_sprite, 4, 3)              # Says three frames; the data holds two
    bad_sprite = asset(ds.TYPE_SPRITE, bytes(bad_sprite), "dualslide.samples.bad-sprite", "Bad Sprite")
    bad_bits = bytearray(ds.build_sprite(9, 3, GLOW, GLOW_TABLE, ds.SPRITE_GAME_PALETTE, transparent=0))
    bad_bits[6] = 3                                       # 3 bits a pixel: only 2, 4 and 5 exist
    bad_bits = asset(ds.TYPE_SPRITE, bytes(bad_bits), "dualslide.samples.bad-sprite-bits", "Bad Sprite Bits")
    bad_adpcm = bytearray(ds.build_sample(SAMPLES, ds.IMA_ADPCM))
    bad_adpcm[16 + 2] = 89                                # Step index past 88
    bad_adpcm = asset(ds.TYPE_SAMPLE, bytes(bad_adpcm), "dualslide.samples.bad-adpcm", "Bad ADPCM")

    dependencies = [("dualslide.samples.arrow", ds.TYPE_SPRITE, "1.0.0", "Arrow"),
                    ("dualslide.samples.wobble", ds.TYPE_SAMPLE, "1.0.0", "Wobble")]
    plain = game(dependencies, [data])
    bundled = ds.build_bundle(plain, [arrow, adpcm])

    files = {
        "sprite-arrow.dsa": arrow, "sprite-gem.dsa": gem, "sprite-glow.dsa": glow, "sample-adpcm.dsa": adpcm, "sample-pcm16.dsa": pcm, "data.dsa": data,
        "sample-12000.dsa": slow[12000], "sample-8000.dsa": slow[8000], "sample-adpcm-8000.dsa": slow_adpcm,
        "bad-sprite.dsa": bad_sprite, "bad-sprite-bits.dsa": bad_bits, "bad-adpcm.dsa": bad_adpcm, "bad-rate.dsa": bad_rate,
        "game.dsg": plain, "game-bundled.dsg": bundled,
    }
    for name, content in files.items():
        (OUT / name).write_bytes(content)

    def rows(drawing):
        return ["".join("." if value is None else format(value, "x") if value < 16 else f"[{value}]" for value in line)
                for line in drawing]

    for name, content in (("sprite-arrow.dsa", arrow), ("sprite-gem.dsa", gem), ("sprite-glow.dsa", glow)):
        file = ds.read_asset(content)
        sprite = ds.read_sprite(file["data"])
        expected[name] = {
            "identifier": file["identifier"], "width": sprite["width"], "height": sprite["height"],
            "bits": sprite["bits"], "colours": "standard" if sprite["colours"] else "game",
            "transparent_slot": sprite["transparent"], "table": sprite["table"], "frames": sprite["frames"],
            "drawn": "rows of palette numbers in hex ([n] above 15), '.' where nothing is drawn",
            "frame_0_scale_1": rows(ds.draw_sprite(sprite, 0)),
            "frame_0_scale_2_flipped_horizontally": rows(ds.draw_sprite(sprite, 0, 2, ds.FLIP_HORIZONTAL)),
            f"frame_{len(sprite['frames']) - 1}_scale_3_flipped_both_ways":
                rows(ds.draw_sprite(sprite, len(sprite["frames"]) - 1, 3, ds.FLIP_HORIZONTAL | ds.FLIP_VERTICAL)),
        }
    expected["sprite-arrow.dsa"]["example_game_palette"] = [f"#{colour:06X}" for colour in EXAMPLE_PALETTE]
    expected["sprite-arrow.dsa"]["colours_in_example_game_palette"] = ds.sprite_colours(
        ds.read_sprite(ds.read_asset(arrow)["data"]), EXAMPLE_PALETTE)
    expected["sample-adpcm.dsa"] = {"identifier": "dualslide.samples.wobble",
                                    "samples": ds.read_sample(ds.read_asset(adpcm)["data"])}
    expected["sample-pcm16.dsa"] = {"identifier": "dualslide.samples.wobble-pcm",
                                    "samples": ds.read_sample(ds.read_asset(pcm)["data"])}
    # What the mixer plays (before channel volume), once and looped, at its 24000 Hz.
    for name, content in (("sample-12000.dsa", slow[12000]), ("sample-8000.dsa", slow[8000]),
                          ("sample-adpcm-8000.dsa", slow_adpcm)):
        file = ds.read_asset(content)
        rate, samples = ds.read_sample_info(file["data"])
        step = ds.SAMPLE_RATE_HZ // rate
        expected[name] = {"identifier": file["identifier"], "rate": rate, "samples": samples,
                          "played_once": ds.play_sample(samples, rate, False, len(samples) * step + 10),
                          "played_looped": ds.play_sample(samples, rate, True, len(samples) * step + 10)}
    expected["data.dsa"] = {"identifier": "dualslide.samples.greeting", "data": ds.read_asset(data)["data"].decode()}
    for name, content, reader in (("bad-sprite.dsa", bad_sprite, ds.read_sprite), ("bad-sprite-bits.dsa", bad_bits, ds.read_sprite),
                                  ("bad-adpcm.dsa", bad_adpcm, ds.read_sample),
                                  ("bad-rate.dsa", bad_rate, ds.read_sample)):
        try:
            reader(ds.read_asset(content)["data"])
        except ds.FormatError as error:
            expected[name] = {"refused": str(error)}
        else:
            sys.exit(f"{name} was not refused")

    game_part, bundle = ds.split_bundle(bundled)
    assert game_part == plain and ds.split_bundle(plain)[1] is None
    chunks = {struct.unpack_from(ds.CHUNK, plain, 72 + 16 * i)[0]: struct.unpack_from(ds.CHUNK, plain, 72 + 16 * i)[2:]
              for i in range(5)}
    deps_offset, deps_size = chunks[ds.CHUNK_DEPENDENCIES]
    aset_offset, aset_size = chunks[ds.CHUNK_ASSETS]
    expected["game.dsg"] = {
        "file_size": len(plain),
        "dependencies": [{"identifier": i, "type": hex(t), "minimum_version": ".".join(map(str, v)), "name": n}
                         for i, t, v, n in ds.read_dependencies(plain[deps_offset:deps_offset + deps_size])],
        "private_assets": [a["identifier"] for a in ds.read_private_assets(plain[aset_offset:aset_offset + aset_size])],
        "bundle": None,
    }
    expected["game-bundled.dsg"] = {"file_size": len(plain), "length": len(bundled),
                                    "bundle": [a["identifier"] for a in bundle],
                                    "after_install": "the first file_size bytes, identical to game.dsg"}

    text = json.dumps(expected, indent=2)
    text = re.sub(r"\[\s+(-?\d+(?:,\s+-?\d+)*)\s+\]", lambda m: "[" + re.sub(r",\s+", ", ", m.group(1)) + "]", text)
    text = text.replace("\n", "\r\n") + "\r\n"
    (OUT / "expected.json").write_bytes(text.encode())
    for name in sorted(files):
        print(f"{name}: {len(files[name])} bytes")


if __name__ == "__main__":
    main()
