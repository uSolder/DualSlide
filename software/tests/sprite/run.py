"""Render_DrawSprite() against dsformat.draw_sprite(): python run.py CASES SEED [test_sprite.exe]. Scales 0 to 255,
all flips, positions near the edges and at the ends of int16_t, clip rectangles."""
import random, struct, subprocess, sys
import numpy as np
import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "sdk", "tools"))
import dsformat as d

W, H = 800, 480
rng = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
N = int(sys.argv[1]) if len(sys.argv) > 1 else 500
bg = ((np.arange(W)[None, :] * 3 + np.arange(H)[:, None] * 5) & 255).astype(np.uint8)
p = subprocess.Popen([sys.argv[3] if len(sys.argv) > 3 else "./test_sprite.exe"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
bad = 0
full_cases = [0]
big = 0
for case in range(N):
    w = rng.choice([1, 2, 3, 5, 7, 8, 13, 16, 31, 64, 127, 128]); h = rng.choice([1, 2, 3, 9, 16, 33, 128])
    bits = rng.choice([2, 4, 5]); slots = 1 << bits
    # Up to 64 frames, within asset memory (the only size limit), so some cases are far past the old 20,480 bytes.
    most = max(1, min(64, d.ASSET_MEMORY_BYTES // (h * d.sprite_row_bytes(w, bits))))
    nf = rng.randint(1, min(4, most)) if rng.random() < 0.8 else rng.randint(1, most)
    trans = rng.choice([None, rng.randrange(slots)])
    table = [rng.randrange(256) for _ in range(slots)]
    big += h * d.sprite_row_bytes(w, bits) * nf > 20480
    frames = [[rng.randrange(slots) for _ in range(w * h)] for _ in range(nf)]
    data = d.build_sprite(w, h, frames, table, transparent=trans, bits=bits)
    spr = d.read_sprite(data)
    scale = rng.randint(1, 8) if rng.random() < 0.5 else rng.choice([9, 15, 16, 31, 64, 100, 127, 128, 200, 254, 255, rng.randint(9, 255)])
    flip = rng.randrange(4); frame = rng.randrange(nf)
    i16 = lambda v: max(-32768, min(32767, v))
    x = rng.randint(i16(-w * scale - 5), W + 5); y = rng.randint(i16(-h * scale - 5), H + 5)
    if rng.random() < 0.5:   # near an edge
        x = i16(rng.choice([-w * scale + 1, -1, 0, W - 1, W - w * scale, rng.randint(0, W - 1)]))
        y = i16(rng.choice([-h * scale + 1, -1, 0, H - 1, H - h * scale, rng.randint(0, H - 1)]))
    if rng.random() < 0.05:  # the ends of int16_t
        x = rng.choice([-32768, 32767, x]); y = rng.choice([-32768, 32767, y])
    if rng.random() < 0.05:
        scale = 0            # draws nothing
    use_clip = rng.random() < 0.4
    cx, cy = rng.randint(-50, W), rng.randint(-50, H); cw, ch = rng.randint(0, 400), rng.randint(0, 300)
    row = d.sprite_row_bytes(w, bits); offset = d.sprite_pixels_offset(bits)
    pixels = data[offset:]
    colours = d.sprite_colours(spr)
    head = [w, h, nf, bits, 255 if trans is None else trans, row, x & 0xFFFF, y & 0xFFFF, scale, frame,
            cx & 0xFFFF, cy & 0xFFFF, cw, ch, int(use_clip), flip]
    p.stdin.write(struct.pack("<16HI", *head, len(pixels)) + pixels + bytes(colours + [0] * (32 - len(colours))))
    p.stdin.flush()
    got = np.frombuffer(p.stdout.read(W * H), np.uint8).reshape(H, W)
    exp = bg.copy()
    L, T, R, B = 0, 0, W, H
    if use_clip:
        L, T = max(cx, 0), max(cy, 0); R, B = min(cx + cw, W), min(cy + ch, H)
        if R <= L or B <= T: L = T = R = B = 0
    # dsformat.draw_sprite() itself where it is small enough to build; otherwise its scale-1 image
    # enlarged by the spec's rule (sx = dx / Scale, sy = dy / Scale), only over the screen.
    if scale and w * scale * h * scale <= 250000:
        img, k = d.draw_sprite(spr, frame, scale, flip), 1; full_cases[0] += 1
    else:
        img, k = d.draw_sprite(spr, frame, 1, flip), scale
    if scale:
        arr = np.array([[-1 if v is None else v for v in line] for line in img])
        Y0, Y1 = max(T, y), min(B, y + h * scale); X0, X1 = max(L, x), min(R, x + w * scale)
        if Y0 < Y1 and X0 < X1:
            ys = (np.arange(Y0, Y1) - y) // k; xs = (np.arange(X0, X1) - x) // k
            blk = arr[np.ix_(ys, xs)]
            region = exp[Y0:Y1, X0:X1]
            region[blk >= 0] = blk[blk >= 0]
    if not np.array_equal(got, exp):
        bad += 1
        if bad < 5:
            ys, xs = np.nonzero(got != exp)
            print("MISMATCH", case, dict(w=w, h=h, bits=bits, scale=scale, flip=flip, x=x, y=y, clip=(use_clip, cx, cy, cw, ch)), len(ys), "pixels, first", ys[0], xs[0])
p.stdin.close(); p.wait()
print(f"{N} cases ({full_cases[0]} drawn whole by dsformat, {big} over 20,480 bytes of pixels), {bad} mismatches")
sys.exit(bad != 0)
