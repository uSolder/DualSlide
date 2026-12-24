# Sprite streaming fixtures: sprites of every bit depth, some far larger than asset memory could ever hold.
import random, sys, os
sys.path.insert(0, os.path.join(sys.argv[1], "sdk", "tools"))
import dsformat as ds

rng = random.Random(11)
def make(name, ident, w, h, frames, slots, transparent):
    # Standard colours, so the sprites can be shared; slot 0 is see-through when transparent.
    table = [0 if (transparent and s == 0) else rng.randrange(1, ds.STANDARD_COLOUR_COUNT) for s in range(slots)]
    px = [[rng.randrange(slots) for _ in range(w * h)] for _ in range(frames)]
    data = ds.build_sprite(w, h, px, table, ds.SPRITE_STANDARD_COLOURS, transparent=0 if transparent else None,
                           bits={4: 2, 16: 4, 32: 5}[slots])
    blob = ds.build_asset(ds.TYPE_SPRITE, data, ident, name, "1.0.0", "1.2.0")
    open(f"fix/{name}.DSA", "wb").write(blob)
    asset = ds.read_asset(blob)
    assert ds.sprite_streams_from_drive(asset)
    print(f"{name}: {w} x {h}, {frames} frames, {slots} colours: {len(data)} bytes, {ds.memory_cost(asset)} bytes of asset memory")

make("SPA", "test.sprite.a", 128, 128, 12, 32, True)    # 122,880 bytes of frames: more than asset memory
make("SPB", "test.sprite.b", 64, 64, 16, 16, False)
make("SPC", "test.sprite.c", 9, 5, 3, 4, True)
