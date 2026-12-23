# Fixtures for the memory rule: the firmware's MemoryNeeded against dsformat.asset_memory().
import json, math, sys
sys.path.insert(0, sys.argv[1] + "/sdk/tools")
import dsformat as ds
def sig(n, k): return [int(3000 * math.sin(i * 0.01 * (k + 1))) for i in range(n)]
files = []
def make(name, ident, samples, enc):
    data = ds.build_sample(samples, enc, 24000)
    a = ds.build_asset(ds.TYPE_SAMPLE, data, ident, name, "1.0.0", "1.2.0")
    open(f"rule/{name}.DSA", "wb").write(a); files.append((name, ident, ds.read_asset(a)))
make("EDGE", "rule.edge", sig(124 * 256, 0), ds.IMA_ADPCM)          # Exactly 16,384 B of data: loaded
make("PCM", "rule.pcm", sig(10000, 1), ds.PCM16)                    # Long, but PCM16: loaded
for k in range(18): make(f"M{k:02d}", f"rule.m{k:02d}", sig(125 * 256, k + 2), ds.IMA_ADPCM)  # 16,516 B: streams
assert len(files[0][2]["data"]) == 16384 and len(files[2][2]["data"]) == 16516
# Fonts: exactly 16,384 B (loaded), a large one with its bitmap before a table (loaded), and ten that stream.
sys.path.insert(0, sys.argv[1] + "/tests/fontstream")
from fontgen import make_font, bitmap_first, asset
def font(name, ident, data):
    a = asset(data, ident, name)
    open(f"rule/{name}.DSA", "wb").write(a); files.append((name, ident, ds.read_asset(a)))
font("FEDGE", "rule.fedge", make_font(1, range(65, 75), [(120, 100)] * 10, 100, 110, pad=1236))
assert len(files[-1][2]["data"]) == 16384 and not ds.font_streams_from_drive(files[-1][2])
font("FLAST", "rule.flast", bitmap_first(make_font(2, [32] + list(range(65, 80)), [(100, 90)] * 16, 90, 100)))
assert len(files[-1][2]["data"]) > 16384 and not ds.font_streams_from_drive(files[-1][2])
for k in range(10):
    n = 10 + 3 * k; cps = range(48, 48 + n) if k % 2 == 0 else [48 + 5 * i for i in range(n)]
    font(f"F{k:02d}", f"rule.f{k:02d}", make_font(10 + k, cps, [(100, 17000 * 8 // (100 * n))] * n, 120, 130))
    assert ds.font_streams_from_drive(files[-1][2])
types = {f[1]: ("F" if f[2]["type"] == ds.TYPE_FONT else "S") for f in files}
cases = {}
M = [f"rule.m{k:02d}" for k in range(18)]
F = [f"rule.f{k:02d}" for k in range(10)]
for name, shared, private in [("all", ["rule.edge", "rule.pcm"] + M[:14], M[14:]),
                              ("streams-first", M[:14], M[14:] + ["rule.edge", "rule.pcm"]),
                              ("few", ["rule.m00", "rule.pcm"], ["rule.m01"]),
                              ("private-only", [], M[:3] + ["rule.edge"]),
                              ("fonts", ["rule.fedge", "rule.flast"] + F[:6], F[6:]),
                              ("fonts-and-samples", M[:10] + F[:5], F[5:] + M[10:]),
                              ("private-fonts", ["rule.m00"], F[:3] + ["rule.fedge"])]:
    assets = [next(f[2] for f in files if f[1] == i) for i in shared + private]
    need, streamed = ds.asset_memory(assets)
    cases[name] = {"shared": shared, "private": private, "need": need, "streamed": streamed}
json.dump({"types": types, "cases": cases}, open("rule/cases.json", "w"), indent=1)
for k, v in cases.items(): print(k, v["need"], "bytes,", v["streamed"], "streamed")
