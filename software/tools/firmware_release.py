"""Package a firmware build as a GitHub release: the update image, its manifest, and first-install files.

    python tools/firmware_release.py --build build/embedded-debug/firmware --out release [--tag v1.1.0]

Writes into --out:

    firmware.json             what the website reads to decide on an update (below)
    DualSlideFirmware.bin     the update image, sent over USB (docs/web-integration.md)
    DualSlideFirmware.elf     the same firmware, for STM32CubeProgrammer
    DualSlideBootloader.elf   the bootloader, flashed once with the first firmware
    notes.md                  the release notes

The asset names never change. The release workflow also copies firmware.json
and the .bin onto the firmware branch, in <tag>/ and latest/, because browsers
can read raw.githubusercontent.com (it sends CORS headers) but not release
downloads:

    https://raw.githubusercontent.com/uSolder/DualSlide/firmware/latest/firmware.json

firmware.json:

    {
      "version": "1.1.0",                          firmware/system/firmware_version.h
      "tag": "v1.1.0",
      "file": "DualSlideFirmware.bin",
      "size": 133776,                              bytes, for UPDATE_BEGIN
      "crc32": "2171c319",                         zlib CRC-32, for UPDATE_BEGIN
      "sha256": "...",                             to check the download
      "url": "https://raw.githubusercontent.com/uSolder/DualSlide/firmware/v1.1.0/DualSlideFirmware.bin",
      "release": "https://github.com/uSolder/DualSlide/releases/tag/v1.1.0"
    }

With --tag, refuses to package unless the tag is v<version>, so a release can
never carry firmware that reports another version.
"""

import argparse
import hashlib
import json
import pathlib
import re
import shutil
import struct
import sys
import zlib

REPOSITORY = "uSolder/DualSlide"
SOFTWARE = pathlib.Path(__file__).resolve().parents[1]
VERSION_HEADER = SOFTWARE / "firmware" / "system" / "firmware_version.h"

# The firmware slot (firmware/update/firmware_image.h): images that would not run there are refused by the device.
APPLICATION_ADDRESS = 0x08004000
APPLICATION_SIZE = 240 * 1024


def firmware_version():
    text = VERSION_HEADER.read_text()
    parts = [re.search(rf"#define FIRMWARE_VERSION_{name}\s+\((\d+)U\)", text) for name in ("MAJOR", "MINOR", "PATCH")]
    if not all(parts):
        sys.exit(f"cannot read the version from {VERSION_HEADER}")
    return ".".join(p.group(1) for p in parts)


def check_image(image):
    if not 8 <= len(image) <= APPLICATION_SIZE:
        sys.exit(f"DualSlideFirmware.bin is {len(image)} bytes; the firmware slot holds {APPLICATION_SIZE}")
    _, entry = struct.unpack_from("<II", image)
    if not (entry & 1 and APPLICATION_ADDRESS < entry < APPLICATION_ADDRESS + APPLICATION_SIZE):
        sys.exit(f"DualSlideFirmware.bin starts at {entry:#010x}, outside the firmware slot: is it linked for the bootloader?")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build", required=True, type=pathlib.Path, help="the firmware build folder")
    parser.add_argument("--out", required=True, type=pathlib.Path, help="folder to write the release files into")
    parser.add_argument("--tag", help="the git tag being released, which must be v<firmware version>")
    args = parser.parse_args()

    version = firmware_version()
    tag = args.tag or f"v{version}"
    if tag != f"v{version}":
        sys.exit(f"tag {tag} does not match firmware version {version} ({VERSION_HEADER.name})")

    image = (args.build / "DualSlideFirmware.bin").read_bytes()
    check_image(image)

    args.out.mkdir(parents=True, exist_ok=True)
    for name in ("DualSlideFirmware.bin", "DualSlideFirmware.elf", "DualSlideBootloader.elf"):
        shutil.copyfile(args.build / name, args.out / name)

    manifest = {
        "version": version,
        "tag": tag,
        "file": "DualSlideFirmware.bin",
        "size": len(image),
        "crc32": f"{zlib.crc32(image) & 0xFFFFFFFF:08x}",
        "sha256": hashlib.sha256(image).hexdigest(),
        "url": f"https://raw.githubusercontent.com/{REPOSITORY}/firmware/{tag}/DualSlideFirmware.bin",
        "release": f"https://github.com/{REPOSITORY}/releases/tag/{tag}",
    }
    (args.out / "firmware.json").write_text(json.dumps(manifest, indent=2) + "\n")

    (args.out / "notes.md").write_text(
        f"DualSlide firmware {version}.\n\n"
        "Update from the DualSlide website with the DualSlide plugged in by USB-C, on or off. "
        "`firmware.json` describes `DualSlideFirmware.bin` for the website's updater.\n\n"
        "First install on a new board (once): put it in ST's DFU mode (plugged in and off, press the secondary button), "
        "then write `DualSlideBootloader.elf` and `DualSlideFirmware.elf` with STM32CubeProgrammer.\n")

    print(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
