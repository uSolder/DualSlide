"""Build and run the firmware's PC tests.

    python run_tests.py              every suite
    python run_tests.py stream fat   only these

Needs gcc for the computer (MinGW on Windows), and Python 3 with numpy (and
Pillow only to remake the test game's art). The firmware's own sources are
compiled for the computer, with a RAM drive in place of the flash drive.
Everything built or generated goes into tests/build/.
"""
import os, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SOFTWARE = os.path.dirname(HERE)
F = os.path.join(SOFTWARE, "firmware")
BUILD = os.path.join(HERE, "build")
EXE = ".exe" if os.name == "nt" else ""
INCLUDES = [os.path.join(HERE, "common"), os.path.join(F, "games"), os.path.join(F, "system"), os.path.join(F, "apps"),
            os.path.join(F, "chip"), os.path.join(F, "usb"), F, os.path.join(SOFTWARE, "assets", "fonts")]

def fw(*names):
    return [os.path.join(F, name) for name in names]

COMMON = [os.path.join(HERE, "common", "ramdisk.c")]
FAT = fw("games/fat_reader.c", "games/fat_format.c")
ASSETS = fw("games/asset_file.c", "games/asset_library.c", "games/asset_watch.c", "games/clip_stream.c", "games/draw_stream.c", "games/game_file.c",
            "system/adpcm.c", "system/mixer.c", "system/render.c")

def folder(name):
    path = os.path.join(BUILD, name)
    os.makedirs(path, exist_ok=True)
    return path

def cc(where, out, sources, *extra):
    command = ["gcc", "-std=gnu11", "-O2", "-g", "-Wall", "-Wno-unused-function", "-o", os.path.join(where, out + EXE)]
    command += [f"-I{path}" for path in [where] + INCLUDES] + list(extra) + sources
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode:
        print(result.stdout + result.stderr)
        raise RuntimeError(f"{out} did not build")
    return os.path.join(where, out + EXE)

def run(command, where):
    result = subprocess.run(command, cwd=where, capture_output=True, text=True)
    print("".join("    " + line + "\n" for line in (result.stdout + result.stderr).strip().splitlines()[-40:]), end="")
    return result.returncode == 0

def python(*args):
    return [sys.executable] + [str(arg) for arg in args]

def fat():
    where = folder("fat")
    exe = cc(where, "test_fat", [os.path.join(HERE, "fat", "test_fat.c"), os.path.join(HERE, "common", "fsck.c")] + COMMON + FAT)
    return run([exe], where)

def bundle():
    where = folder("bundle"); fix = os.path.join(where, "fix")
    os.makedirs(fix, exist_ok=True)
    for name in os.listdir(os.path.join(HERE, "bundle", "fixtures")):
        shutil.copy(os.path.join(HERE, "bundle", "fixtures", name), fix)
    shutil.copy(os.path.join(SOFTWARE, "sdk", "assets", "SYSTEM-FONT-20.DSA"), os.path.join(fix, "FONT20.DSA"))
    shutil.copy(os.path.join(SOFTWARE, "sdk", "assets", "SYSTEM-FONT-BOLD-28.DSA"), os.path.join(fix, "BOLD28.DSA"))
    damaged = bytearray(open(os.path.join(fix, "G1.DSG"), "rb").read())
    damaged[-40] ^= 0x5A                                  # Inside the last bundled asset
    open(os.path.join(fix, "GBAD.DSG"), "wb").write(damaged)
    exe = cc(where, "test_bundle", [os.path.join(HERE, "bundle", "test_bundle.c"), os.path.join(HERE, "common", "fsck.c")]
             + COMMON + FAT + fw("games/bundle_install.c", "games/game_file.c", "games/asset_file.c", "system/adpcm.c", "system/render.c"))
    return run([exe], where)

def mixer():
    where = folder("mixer")
    if not run(python(os.path.join(HERE, "mixer", "gen.py"), SOFTWARE), where):
        return False
    exe = cc(where, "test_mixer", [os.path.join(HERE, "mixer", "test_mixer.c"), os.path.join(HERE, "stream", "memory.c")] + COMMON + FAT + ASSETS)
    return run([exe], where)

def assets():
    where = folder("assets")
    if not run(python(os.path.join(HERE, "assets", "gen.py"), SOFTWARE, 60000), where):
        return False
    exe = cc(where, "test_assets", [os.path.join(HERE, "assets", "test_assets.c")]
             + fw("games/asset_file.c", "games/game_file.c", "system/adpcm.c", "system/render.c"))
    return run([exe], where)

def sprite():
    where = folder("sprite")
    exe = cc(where, "test_sprite", [os.path.join(HERE, "sprite", "test_sprite.c")] + fw("system/render.c"))
    ok = run(python(os.path.join(HERE, "sprite", "run.py"), 1500, 31, exe), where)
    colours = cc(where, "test_colours", [os.path.join(HERE, "sprite", "test_colours.c"), os.path.join(HERE, "stream", "memory.c")]
                 + COMMON + FAT + [s for s in ASSETS if not s.endswith("asset_library.c")])
    return run(python(os.path.join(HERE, "sprite", "colours.py"), 20000, colours), where) and ok

def stream():
    where = folder("stream")
    os.makedirs(os.path.join(where, "fix"), exist_ok=True); os.makedirs(os.path.join(where, "rule"), exist_ok=True)
    if not run(python(os.path.join(HERE, "stream", "gen.py"), SOFTWARE), where):
        return False
    exe = cc(where, "test_stream", [os.path.join(HERE, "stream", "test_stream.c"), os.path.join(HERE, "stream", "memory.c")]
             + COMMON + FAT + [s for s in ASSETS if not s.endswith("clip_stream.c")])
    ok = run([exe], where)
    if not run(python(os.path.join(HERE, "stream", "rule", "gen.py"), SOFTWARE), where):
        return False
    cc(os.path.join(where, "rule"), "test_rule", [os.path.join(HERE, "stream", "rule", "test_rule.c"), os.path.join(HERE, "stream", "memory.c")]
       + COMMON + FAT + ASSETS, "-DASSET_MEMORY=32")
    return run(python(os.path.join(HERE, "stream", "rule", "run.py")), where) and ok

def fontstream():
    where = folder("fontstream")
    os.makedirs(os.path.join(where, "fix"), exist_ok=True)
    if not run(python(os.path.join(HERE, "fontstream", "gen.py"), SOFTWARE), where):
        return False
    exe = cc(where, "test_fontstream", [os.path.join(HERE, "fontstream", "test_fontstream.c"), os.path.join(HERE, "stream", "memory.c")]
             + COMMON + FAT + [s for s in ASSETS if not s.endswith("draw_stream.c")])
    return run([exe], where)

def spritestream():
    where = folder("spritestream")
    os.makedirs(os.path.join(where, "fix"), exist_ok=True)
    if not run(python(os.path.join(HERE, "spritestream", "gen.py"), SOFTWARE), where):
        return False
    exe = cc(where, "test_spritestream", [os.path.join(HERE, "spritestream", "test_spritestream.c"), os.path.join(HERE, "stream", "memory.c")]
             + COMMON + FAT + [s for s in ASSETS if not s.endswith("draw_stream.c")])
    return run([exe], where)

def circle():
    where = folder("circle")
    exe = cc(where, "test_circle", [os.path.join(HERE, "circle", "test_circle.c")] + fw("system/render.c"),
             "-include", os.path.join(HERE, "circle", "count.h"))
    return run([exe], where)

def audio():
    where = folder("audio")
    exe = cc(where, "test_audio", [os.path.join(HERE, "audio", "test_audio.c")] + fw("system/audio.c"), "-lm")
    return run([exe], where)

def drive():
    where = folder("drive")
    exe = cc(where, "test_drive", [os.path.join(HERE, "drive", "test_drive.c")] + fw("usb/usb_drive.c"), f"-I{os.path.join(F, 'update')}")
    return run([exe], where)

def disk():
    where = folder("disk")
    exe = cc(where, "test_disk", [os.path.join(HERE, "disk", "test_disk.c"), os.path.join(F, "games", "disk.c")], f"-I{os.path.join(F, 'update')}")
    return run([exe], where)

SUITES = {"fat": fat, "disk": disk, "bundle": bundle, "mixer": mixer, "assets": assets, "sprite": sprite, "stream": stream, "fontstream": fontstream, "spritestream": spritestream, "circle": circle, "audio": audio, "drive": drive}

def main():
    names = sys.argv[1:] or list(SUITES)
    failed = []
    for name in names:
        print(f"{name}:")
        try:
            ok = SUITES[name]()
        except RuntimeError as error:
            print(f"    {error}"); ok = False
        print(f"  {'passed' if ok else 'FAILED'}")
        if not ok:
            failed.append(name)
    print("all tests passed" if not failed else "FAILED: " + ", ".join(failed))
    return 1 if failed else 0

if __name__ == "__main__":
    sys.exit(main())
