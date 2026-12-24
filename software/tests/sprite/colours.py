"""AssetLibrary_NearestColour() against dsformat.nearest_colour(): python colours.py CASES test_colours.exe.
Ties included: palettes repeat colours and use colours the same distance away."""
import os, random, subprocess, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "sdk", "tools"))
import dsformat as d
rng = random.Random(5); n = int(sys.argv[1])
cases, lines = [], []
for _ in range(n):
    count = rng.choice([1, 2, 3, 8, 16, 18, 64, 128, 224, 256])
    if rng.random() < 0.3:
        base = rng.randrange(1 << 24); palette = [base ^ rng.choice([0, 1, 0x100, 0x10000, 0x010101]) for _ in range(count)]
    else:
        palette = [rng.randrange(1 << 24) for _ in range(count)]
    colour = rng.choice(d.STANDARD_PALETTE + [rng.randrange(1 << 24)])
    cases.append((colour, palette)); lines.append(f"{colour} {count} " + " ".join(map(str, palette)))
out = subprocess.run([sys.argv[2]], input="\n".join(lines) + "\n", capture_output=True, text=True).stdout.split()
bad = sum(int(got) != d.nearest_colour(c, p) for got, (c, p) in zip(out, cases)) + (len(out) != n)
print(f"{n} colours, {bad} disagree with dsformat.nearest_colour")
sys.exit(bad != 0)
