"""Remake the bundle test's fixtures from the asset test game.

Build the game first (needs the Arm toolchain):
    cmake -S testgame -B build/testgame -G Ninja && cmake --build build/testgame
then, from tests/:
    python bundle/make_fixtures.py

G1.DSG    the asset test game, bundling two System Fonts and the Gem
G2.DSG    another game bundling System Font 20 and Gem 1.1.0
G3.DSG    a third game bundling Gem 1.0.0
GEM10.DSA, GEM11.DSA   the Gem sprite at 1.0.0 and 1.1.0
run_tests.py adds the fonts from sdk/assets and makes GBAD.DSG (G1 damaged) itself.
"""
import os, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
TESTS = os.path.dirname(HERE)
SDK = os.path.join(os.path.dirname(TESTS), "sdk")
GAME = os.path.join(TESTS, "testgame")
BUILT = os.path.join(TESTS, "build", "testgame")
OUT = os.path.join(HERE, "fixtures")

def tool(name, *args):
    subprocess.run([sys.executable, os.path.join(SDK, "tools", name)] + [str(a) for a in args], check=True, stdout=subprocess.DEVNULL)

def game(out, identifier, *assets):
    args = ["--elf", os.path.join(BUILT, "asset_test.elf"), "--out", os.path.join(OUT, out),
            "--api-header", os.path.join(os.path.dirname(SDK), "firmware", "games", "game_api.h"),
            "--id", identifier, "--name", identifier, "--version", "1.0.0", "--author", "t", "--description", "t"]
    for asset in assets:
        args += ["--asset", asset]
    tool("make_dsg.py", *args)

shutil.copy(os.path.join(BUILT, "asset_test.dsg"), os.path.join(OUT, "G1.DSG"))
shutil.copy(os.path.join(GAME, "assets", "GEM.DSA"), os.path.join(OUT, "GEM10.DSA"))
tool("make_dsa.py", "sprite", "--png", os.path.join(GAME, "art", "gem.png"), "--frame-width", 12, "--colours", "standard",
     "--out", os.path.join(OUT, "GEM11.DSA"), "--id", "dualslide.test.gem", "--name", "Gem", "--version", "1.1.0")
game("G2.DSG", "dualslide.test.two", os.path.join(SDK, "assets", "SYSTEM-FONT-20.DSA"), os.path.join(OUT, "GEM11.DSA"))
game("G3.DSG", "dualslide.test.three", os.path.join(OUT, "GEM10.DSA"))
for name in sorted(os.listdir(OUT)):
    print(name, os.path.getsize(os.path.join(OUT, name)))
