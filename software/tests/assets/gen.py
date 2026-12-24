"""Differential test vectors: mutated asset data, with the reference reader's verdict."""
import random, struct, sys
sys.path.insert(0, sys.argv[1] + "/sdk/tools")
import dsformat as ds
random.seed(int(sys.argv[3]) if len(sys.argv) > 3 else 1)
N = int(sys.argv[2])

def asset_with(kind, data, tv):
    f = bytearray(ds.build_asset(kind, data, "fuzz.asset", "Fuzz", "1.0.0", "1.2.0"))
    struct.pack_into("<H", f, 28, tv)
    struct.pack_into("<I", f, 20, ds.crc32(bytes(f[24:])))
    return bytes(f)

pixels = bytes(random.choice([0, 0, 0, 5, 9, 17]) for _ in range(40 * 30))
samples = [int(8000 * ((i * 37) % 200 - 100) / 100) for i in range(700)]
seeds = [
    ("spr", ds.TYPE_SPRITE, 1, ds.build_sprite(13, 9, [[random.randrange(16) for _ in range(117)] for _ in range(3)], list(range(1, 17)), transparent=0)),
    ("spr", ds.TYPE_SPRITE, 1, ds.build_sprite(5, 4, [[random.randrange(4) for _ in range(20)] for _ in range(2)], [0, 3, 7, 12], ds.SPRITE_STANDARD_COLOURS, transparent=0)),
    ("spr", ds.TYPE_SPRITE, 1, ds.build_sprite(128, 2, [[random.randrange(4) for _ in range(256)]], [9, 8, 7, 6])),
    ("spr", ds.TYPE_SPRITE, 1, ds.build_sprite(1, 1, [[1]] * 64, [0, 200], bits=4)),
    ("spr", ds.TYPE_SPRITE, 1, ds.build_sprite(9, 5, [[random.randrange(32) for _ in range(45)] for _ in range(2)], list(range(90, 122)), transparent=3)),
    ("spr", ds.TYPE_SPRITE, 1, ds.build_sprite(64, 64, [[random.randrange(19) for _ in range(4096)] for _ in range(8)], list(range(18)) + [0], ds.SPRITE_STANDARD_COLOURS, transparent=18)),
    ("spr", ds.TYPE_SPRITE, 1, ds.build_sprite(3, 2, [[random.randrange(20) for _ in range(6)]], list(range(20)), bits=5)),
    # 61,440 bytes of pixels: past the 20,480-byte limit that 1.2 test builds had.
    ("spr", ds.TYPE_SPRITE, 1, ds.build_sprite(128, 128, [[random.randrange(32) for _ in range(16384)] for _ in range(6)], list(range(32)), bits=5)),
    ("pcm", ds.TYPE_SAMPLE, 2, ds.build_sample(samples, ds.IMA_ADPCM)),
    ("pcm", ds.TYPE_SAMPLE, 2, ds.build_sample(samples[:513], ds.IMA_ADPCM, 8000)),
    ("pcm", ds.TYPE_SAMPLE, 2, ds.build_sample(samples[:50], ds.PCM16, 12000)),
    ("pcm", ds.TYPE_SAMPLE, 1, ds.build_sample(samples[:50], ds.PCM16)),
]
INTERESTING = [0, 1, 2, 3, 4, 15, 16, 17, 23, 24, 25, 255, 256, 1023, 1024, 1025, 8000, 12000, 16000, 24000,
               0x7FFFFFFF, 0x80000000, 0xFFFFFFFE, 0xFFFFFFFF, 0xFFFF, 0x10000]

def mutate(data):
    d = bytearray(data)
    for _ in range(random.randint(1, 3)):
        r = random.random()
        if r < 0.35 and d:
            d[random.randrange(len(d))] = random.randrange(256)
        elif r < 0.6 and len(d) >= 24:
            off = random.choice([0, 2, 4, 5, 6, 7, 8, 9, 10, 12, 14, 16, 20])
            width = random.choice([1, 2, 4])
            value = random.choice(INTERESTING + [len(d), len(d) - 1, len(d) + 1, len(d) - 16, random.randrange(1 << 32)])
            if off + width <= len(d):
                d[off:off + width] = (value & ((1 << (8 * width)) - 1)).to_bytes(width, "little")
        elif r < 0.75 and d:
            del d[random.randrange(len(d)):]
        elif r < 0.85:
            d += bytes(random.randrange(256) for _ in range(random.randint(1, 40)))
        else:
            start = random.randrange(16, max(17, len(d)))
            d[start:] = bytes(random.randrange(256) for _ in range(len(d) - start))
    return bytes(d)

out = bytearray()
count = 0
for i in range(N):
    name, kind, tv, base = random.choice(seeds)
    data = base if i < len(seeds) else mutate(base)
    file = asset_with(kind, data, tv)
    try:
        if kind == ds.TYPE_SPRITE:
            spr = ds.read_sprite(data)
            result = bytearray()
            for f in range(spr["frame_count"] if "frame_count" in spr else len(spr["frames"])):
                for line in ds.draw_sprite(spr, f):
                    result += bytes(0xEE if v is None else v for v in line)
            result = bytes(result)
        else:
            rate, s = ds.read_sample_info(data, tv)
            result = struct.pack("<I", rate) + struct.pack(f"<{len(s)}h", *s)
        verdict = 1
    except ds.FormatError:
        verdict, result = 0, b""
    out += struct.pack("<IIII", 1 if kind == ds.TYPE_SPRITE else 2, verdict, len(file), len(result)) + file + result
    count += 1
open("vectors.bin", "wb").write(out)
print(count, "vectors")
