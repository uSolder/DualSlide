# Streaming test fixtures: ADPCM and 16-bit PCM samples, and what dsformat.play_sample says the mixer plays.
import math, struct, sys
sys.path.insert(0, sys.argv[1] + "/sdk/tools")
import dsformat as ds

def signal(count, seed):
    # Stays well above zero, so a 0 in the mixer's output is always a gap.
    return [int(4000 + 1800 * math.sin(i * 0.0021 * seed) + 900 * math.sin(i * 0.031 + seed)) for i in range(count)]

def make(name, ident, rate, count, seed, encoding=ds.IMA_ADPCM):
    samples = signal(count, seed)
    data = ds.build_sample(samples, encoding, rate)
    asset = ds.build_asset(ds.TYPE_SAMPLE, data, ident, name, "1.0.0", "1.2.0")
    open(f"fix/{name}.DSA", "wb").write(asset)
    decoded = ds.read_sample(data)
    assert min(decoded) > 0
    step = 24000 // rate
    once = ds.play_sample(decoded, rate, False, count * step + 10)
    looped = ds.play_sample(decoded, rate, True, count * step * 2 + 5000)
    assert len(once) == count * step and min(once) > 0 and min(looped) > 0
    open(f"fix/{name}.ONCE", "wb").write(struct.pack(f"<{len(once)}i", *once))
    open(f"fix/{name}.LOOP", "wb").write(struct.pack(f"<{len(looped)}i", *looped))
    print(name, len(asset), "bytes,", count, "samples at", rate, "Hz")

make("S24", "test.stream.s24", 24000, 580000, 1)   # About 300 KB: the CRC timing case
make("S12", "test.stream.s12", 12000, 100000, 2)
make("S8",  "test.stream.s8",  8000,  70001, 3)    # Not a whole number of blocks
make("T24", "test.stream.t24", 24000, 60000, 4)    # Same size as T24B, different sound
make("T24B", "test.stream.t24", 24000, 60000, 5)
make("SHORT", "test.stream.short", 24000, 20000, 6) # 10 KB of ADPCM: streamed like the rest
make("P24", "test.stream.p24", 24000, 30000, 7, ds.PCM16)   # 16-bit PCM streams too
make("P12", "test.stream.p12", 12000, 15001, 8, ds.PCM16)   # Not a whole number of blocks
make("P8",  "test.stream.p8",  8000,  10003, 9, ds.PCM16)
