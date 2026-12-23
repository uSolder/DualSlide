"""Art and sounds for the asset test game: PNGs and WAVs, then make_dsa.py on each."""
import json, math, struct, subprocess, sys, wave
from pathlib import Path
from PIL import Image
SDK = Path(__file__).resolve().parents[3] / "sdk"
sys.path.insert(0, str(SDK / "tools"))
import dsformat as d
here = Path(__file__).parent; out = here.parent / "assets"
PALETTE = ["#101820", "#F2AA4C", "#E94B3C", "#2D9CDB", "#F5F5F5", "#6FCF97", "#9B51E0", "#333F4F"]
# 8 to 31: a colour wheel for the bands, the same as AssetTest_Palette in src/asset_test.c.
import colorsys
for _i in range(24):
    _r, _g, _b = colorsys.hsv_to_rgb(_i / 24, 0.75, 0.95)
    PALETTE.append(f"#{round(_r * 255):02X}{round(_g * 255):02X}{round(_b * 255):02X}")
(here / "palette.json").write_text(json.dumps(PALETTE))
rgb = lambda h: tuple(int(h[i:i + 2], 16) for i in (1, 3, 5))

# Hero: 16x16, 4 frames, game palette, 0 see-through (shown as magenta in the PNG? no: alpha 0).
img = Image.new("RGBA", (64, 16), (0, 0, 0, 0))
for f in range(4):
    for y in range(16):
        for x in range(16):
            cx, cy = x - 7.5, y - 7.5
            if cx * cx + cy * cy < 49:
                c = PALETTE[1] if (x + f * 2) % 8 < 4 else PALETTE[2]
                if abs(cx - 2) < 1.5 and abs(cy + 2) < 1.5: c = PALETTE[4]
                if y == 15 - f: c = PALETTE[3]
                img.putpixel((f * 16 + x, y), rgb(c) + (255,))
img.save(here / "hero.png")

# Gem: 12x12, 2 frames, standard colours (a shared sprite), three colours + see-through: 2 bits.
std = d.STANDARD_PALETTE
img = Image.new("RGBA", (24, 12), (0, 0, 0, 0))
for f in range(2):
    for y in range(12):
        for x in range(12):
            if abs(x - 5.5) + abs(y - 5.5) < 6:
                c = std[3] if (x + y + f) % 3 else std[5]
                if x < 4 and y < 6: c = std[1]
                img.putpixel((f * 12 + x, y), ((c >> 16) & 255, (c >> 8) & 255, c & 255, 255))
img.save(here / "gem.png")

# Bands: 24 x 8, 2 frames, every column one of the 24 wheel colours, some pixels see-through: 25 slots, so 5 bits.
img = Image.new("RGBA", (48, 8), (0, 0, 0, 0))
for f in range(2):
    for y in range(8):
        for x in range(24):
            if (x + y + f) % 7:
                img.putpixel((f * 24 + x, y), rgb(PALETTE[8 + (x + f * 3) % 24]) + (255,))
img.save(here / "bands.png")

# Chime: two falling tones with a decay, 0.6 s at 48000 Hz.
rate = 48000
with wave.open(str(here / "chime.wav"), "wb") as w:
    w.setnchannels(1); w.setsampwidth(2); w.setframerate(rate)
    frames = bytearray()
    for i in range(int(rate * 0.6)):
        t = i / rate
        f = 880 if t < 0.25 else 587
        v = math.sin(2 * math.pi * f * t) * math.exp(-4 * (t % 0.25 if t < 0.25 else t - 0.25)) * 0.6
        frames += struct.pack("<h", int(v * 32767))
    w.writeframes(bytes(frames))

def dsa(*args):
    subprocess.run([sys.executable, str(SDK / "tools" / "make_dsa.py"), *map(str, args)], check=True)

common = ["--version", "1.0.0", "--author", "DualSlide tests"]
dsa("sprite", "--png", here / "hero.png", "--frame-width", 16, "--colours", "game", "--palette", here / "palette.json",
    "--out", out / "HERO.DSA", "--id", "dualslide.test.hero", "--name", "Hero", *common)
dsa("sprite", "--png", here / "gem.png", "--frame-width", 12, "--colours", "standard",
    "--out", out / "GEM.DSA", "--id", "dualslide.test.gem", "--name", "Gem", *common)
dsa("sprite", "--png", here / "bands.png", "--frame-width", 24, "--colours", "game", "--palette", here / "palette.json",
    "--out", out / "BANDS.DSA", "--id", "dualslide.test.bands", "--name", "Bands", *common)
for r in (24000, 12000, 8000):
    for adpcm in (False, True):
        name = f"C{r // 1000}{'A' if adpcm else 'P'}"
        dsa("sample", "--wav", here / "chime.wav", "--rate", r, *(["--adpcm"] if adpcm else []),
            "--out", out / f"{name}.DSA", "--id", f"dualslide.test.chime-{r}-{'adpcm' if adpcm else 'pcm16'}",
            "--name", f"Chime {r} {'ADPCM' if adpcm else 'PCM16'}", *common)
print("assets made")
