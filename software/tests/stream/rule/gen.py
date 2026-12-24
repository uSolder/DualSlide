# Fixtures for the memory rule: the firmware's MemoryNeeded against dsformat.asset_memory().
import json, math, random, sys
sys.path.insert(0, sys.argv[1] + "/sdk/tools")
import dsformat as ds
def sig(n, k): return [int(3000 * math.sin(i * 0.01 * (k + 1))) for i in range(n)]
files = []
def keep(name, ident, a):
    open(f"rule/{name}.DSA", "wb").write(a); files.append((name, ident, ds.read_asset(a)))
def sample(name, ident, samples, enc):
    keep(name, ident, ds.build_asset(ds.TYPE_SAMPLE, ds.build_sample(samples, enc, 24000), ident, name, "1.0.0", "1.2.0"))
# Every sample streams and takes no asset memory, whatever its size or encoding.
sample("EDGE", "rule.edge", sig(124 * 256, 0), ds.IMA_ADPCM)
sample("PCM", "rule.pcm", sig(10000, 1), ds.PCM16)
sample("TINY", "rule.tiny", sig(30, 2), ds.PCM16)
for k in range(6): sample(f"M{k:02d}", f"rule.m{k:02d}", sig(125 * 256, k + 3), ds.IMA_ADPCM)
# Fonts: with the bitmap last only the header and tables count, small or large; with the bitmap first, all of it.
sys.path.insert(0, sys.argv[1] + "/tests/fontstream")
from fontgen import make_font, bitmap_first, asset
def font(name, ident, data): keep(name, ident, asset(data, ident, name))
font("FSMALL", "rule.fsmall", make_font(1, range(65, 75), [(12, 14)] * 10, 12, 14))
assert ds.font_streams_from_drive(files[-1][2]) and ds.memory_cost(files[-1][2]) < len(files[-1][2]["data"])
font("FFIRST", "rule.ffirst", bitmap_first(make_font(2, [32] + list(range(65, 80)), [(20, 18)] * 16, 18, 20)))
assert not ds.font_streams_from_drive(files[-1][2]) and ds.memory_cost(files[-1][2]) == ds.align(len(files[-1][2]["data"]), 32)
for k in range(6):
    n = 10 + 3 * k; cps = range(48, 48 + n) if k % 2 == 0 else [48 + 5 * i for i in range(n)]
    font(f"F{k:02d}", f"rule.f{k:02d}", make_font(10 + k, cps, [(100, 17000 * 8 // (100 * n))] * n, 120, 130))
    assert ds.font_streams_from_drive(files[-1][2])
# Sprites: the header and colour table only, however many frames.
rng = random.Random(5)
def sprite(name, ident, w, h, frames, slots):
    table = [rng.randrange(ds.STANDARD_COLOUR_COUNT) for _ in range(slots)]   # Standard colours, so any may be shared
    px = [[rng.randrange(slots) for _ in range(w * h)] for _ in range(frames)]
    data = ds.build_sprite(w, h, px, table, ds.SPRITE_STANDARD_COLOURS, bits={4: 2, 16: 4, 32: 5}[slots])
    keep(name, ident, ds.build_asset(ds.TYPE_SPRITE, data, ident, name, "1.0.0", "1.2.0"))
sprite("SP2", "rule.sp2", 8, 8, 1, 4)
sprite("SP4", "rule.sp4", 64, 64, 8, 16)
sprite("SP5", "rule.sp5", 128, 128, 12, 32)        # 122,880 bytes of frames: more than asset memory, and fine
assert [ds.memory_cost(f[2]) for f in files[-3:]] == [32, 32, 64]   # 16 + 4, 16 + 16, 16 + 32 bytes, rounded up to 32
# Data: loaded whole.
def data(name, ident, size):
    keep(name, ident, ds.build_asset(ds.TYPE_DATA, bytes(rng.randrange(256) for _ in range(size)), ident, name, "1.0.0", "1.2.0"))
data("D1", "rule.d1", 1000)
data("D2", "rule.d2", 33)
kinds = {ds.TYPE_FONT: "F", ds.TYPE_SAMPLE: "S", ds.TYPE_SPRITE: "I", ds.TYPE_DATA: "D"}
types = {f[1]: kinds[f[2]["type"]] for f in files}
cases = {}
M = [f"rule.m{k:02d}" for k in range(6)]
F = [f"rule.f{k:02d}" for k in range(6)]
SP = ["rule.sp2", "rule.sp4", "rule.sp5"]
for name, shared, private in [("samples-only", ["rule.edge", "rule.pcm"] + M[:3], M[3:] + ["rule.tiny"]),
                              ("fonts", ["rule.fsmall", "rule.ffirst"] + F[:3], F[3:]),
                              ("sprites", SP[:1], SP[1:]),
                              ("everything", ["rule.edge", "rule.fsmall", "rule.sp4", "rule.d1"] + F[:2],
                               ["rule.ffirst", "rule.sp5", "rule.pcm", "rule.d2", "rule.sp2"] + F[2:] + M),
                              ("private-only", [], ["rule.sp5", "rule.ffirst", "rule.d1", "rule.tiny"]),
                              ("data", ["rule.d1"], ["rule.d2"])]:
    assets = [next(f[2] for f in files if f[1] == i) for i in shared + private]
    need, streamed = ds.asset_memory(assets)
    cases[name] = {"shared": shared, "private": private, "need": need, "streamed": streamed}
json.dump({"types": types, "cases": cases}, open("rule/cases.json", "w"), indent=1)
for k, v in cases.items(): print(k, v["need"], "bytes,", v["streamed"], "streamed")
