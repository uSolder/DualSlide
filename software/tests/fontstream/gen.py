# Font streaming fixtures: fonts that stream and fonts that load, a long sound to stream beside them, and what
# dsformat.asset_memory() says the game needs.
import math, random, struct, sys, os
sys.path.insert(0, os.path.join(sys.argv[1], "sdk", "tools"))
sys.path.insert(0, os.path.join(sys.argv[1], "tests", "fontstream"))
import dsformat as ds
from fontgen import make_font, bitmap_first, asset

files = {}
def put(name, data, ident, kind=ds.TYPE_FONT):
    blob = asset(data, ident, name) if kind == ds.TYPE_FONT else data
    open(f"fix/{name}.DSA", "wb").write(blob)
    files[name] = (ident, ds.read_asset(blob))
    if kind == ds.TYPE_FONT:
        open(f"fix/{name}.FNT", "wb").write(data)      # The font data alone, drawn from memory for reference
    print(f"{name}: {len(blob)} bytes, {'streams' if ds.font_streams_from_drive(files[name][1]) or ds.streams_from_drive(files[name][1]) else 'loaded'}")

rng = random.Random(7)
ascii_sizes = [(0, 0)] + [(rng.randint(30, 100), rng.randint(50, 120)) for _ in range(94)]   # About 160 px type
big = make_font(1, range(32, 127), ascii_sizes, 120, 160)
put("BIG", big, "test.font.big")
put("BIG2", make_font(1, range(32, 127), ascii_sizes, 120, 160, bits_seed=99), "test.font.big")   # Same metrics, other pixels
huge = make_font(2, [0x41, 0x42, 0x43, 0x263A, 0x1F600], [(255, 255), (200, 180), (10, 10), (255, 255), (0, 0)], 200, 255)
put("HUGE", huge, "test.font.huge")               # The largest glyph twice, sparse codepoints
put("MANY", make_font(3, range(0x100, 0x100 + 300), [(16, 30)] * 300, 26, 34), "test.font.many")   # More glyphs than the cache has records
put("SMALL", make_font(4, range(32, 127), [(8, 12)] * 95, 11, 14), "test.font.small")   # Small: streams too
notlast = bitmap_first(make_font(5, [32] + list(range(48, 58)) + list(range(65, 91)), [(60, 80)] * 37, 80, 90))
assert not ds.font_streams_from_drive({"type": ds.TYPE_FONT, "data": notlast})
put("NOTLAST", notlast, "test.font.notlast")

samples = [int(4000 + 1800 * math.sin(i * 0.0021) + 900 * math.sin(i * 0.031)) for i in range(240000)]
sound = ds.build_asset(ds.TYPE_SAMPLE, ds.build_sample(samples, ds.IMA_ADPCM, 24000), "test.font.sound", "SOUND", "1.0.0", "1.2.0")
put("SOUND", sound, "test.font.sound", ds.TYPE_SAMPLE)
once = ds.play_sample(ds.read_sample(files["SOUND"][1]["data"]), 24000, False, len(samples) + 10)
assert min(once) > 0
open("fix/SOUND.ONCE", "wb").write(struct.pack(f"<{len(once)}i", *once))

# The game: in this order.
order = ["BIG", "HUGE", "MANY", "SMALL", "NOTLAST", "SOUND"]
need, streamed = ds.asset_memory([files[n][1] for n in order])
assert streamed == 5, streamed
open("fix/MEMORY", "w").write(f"{need}\n")
print("game needs", need, "bytes of asset memory,", streamed, "streamed")
