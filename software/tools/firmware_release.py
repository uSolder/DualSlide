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
      "update_from": "1.2.0",                      the oldest running firmware this may update over USB
      "url": "https://raw.githubusercontent.com/uSolder/DualSlide/firmware/v1.1.0/DualSlideFirmware.bin",
      "release": "https://github.com/uSolder/DualSlide/releases/tag/v1.1.0"
    }

With --tag, refuses to package unless the tag is v<version>, so a release can
never carry firmware that reports another version. The image must also carry a
stamped info block (tools/stamp_firmware.py) for this board and version, as
the DualSlide refuses FIRMWARE.BIN without one.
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
LAYOUT_HEADER = SOFTWARE / "firmware" / "update" / "flash_layout.h"


# The oldest running firmware that may take this image as an ordinary update (USB or FIRMWARE.BIN).
# Firmware 1.2.0 changed the flash layout (firmware/update/flash_layout.h) and the bootloader: older
# firmware needs the full install instead. Raise this whenever the layout or bootloader changes again.
UPDATE_FROM = "1.2.0"


def flash_layout():
    """The FLASH_LAYOUT_ numbers, from the header the firmware and both linker scripts use."""
    values = {}
    for name, expression in re.findall(r"^#define FLASH_LAYOUT_(\w+)[ \t]+(.+?)[ \t]*(?:/\*.*)?$", LAYOUT_HEADER.read_text(), re.M):
        expression = re.sub(r"FLASH_LAYOUT_(\w+)", lambda m: str(values[m.group(1)]), expression)
        if not re.fullmatch(r"[\s()+0-9A-Fa-fx]+", expression):
            sys.exit(f"cannot read FLASH_LAYOUT_{name} in {LAYOUT_HEADER}")
        values[name] = eval(expression)
    return values


# The firmware slot (firmware/update/flash_layout.h): images that would not run there are refused by the device.
LAYOUT = flash_layout()
APPLICATION_ADDRESS = LAYOUT["SLOT_ADDRESS"]
APPLICATION_SIZE = LAYOUT["SLOT_SIZE"]
# An update is staged after a 32-byte header (firmware/update/firmware_image.h), so it can be no larger than this.
MAX_IMAGE_SIZE = min(APPLICATION_SIZE, LAYOUT["STAGING_SIZE"] - 32)

# The image info block (firmware/update/firmware_image.h), stamped after the build.
INFO_OFFSET = 0x400
INFO_FORMAT = "<IHHHHHHII"
INFO_MAGIC = 0x4F464E49                 # "INFO"
INFO_VERSION = 1
INFO_BOARD = 1


def firmware_version():
    text = VERSION_HEADER.read_text()
    parts = [re.search(rf"#define FIRMWARE_VERSION_{name}\s+\((\d+)U\)", text) for name in ("MAJOR", "MINOR", "PATCH")]
    if not all(parts):
        sys.exit(f"cannot read the version from {VERSION_HEADER}")
    return ".".join(p.group(1) for p in parts)


def check_info(image, version):
    if len(image) < INFO_OFFSET + struct.calcsize(INFO_FORMAT):
        sys.exit("DualSlideFirmware.bin is too short to hold an info block")
    magic, info_version, board, major, minor, patch, _, size, crc = struct.unpack_from(INFO_FORMAT, image, INFO_OFFSET)
    if magic != INFO_MAGIC or info_version != INFO_VERSION:
        sys.exit("DualSlideFirmware.bin has no info block at 0x400")
    if board != INFO_BOARD:
        sys.exit(f"DualSlideFirmware.bin is for board {board}, not {INFO_BOARD}")
    if f"{major}.{minor}.{patch}" != version:
        sys.exit(f"DualSlideFirmware.bin's info block says {major}.{minor}.{patch}, not {version}")
    crc_offset = INFO_OFFSET + struct.calcsize(INFO_FORMAT) - 4
    unstamped = image[:crc_offset] + bytes(4) + image[crc_offset + 4:]
    if size != len(image) or crc != zlib.crc32(unstamped) & 0xFFFFFFFF:
        sys.exit("DualSlideFirmware.bin's info block is not stamped with its size and CRC (tools/stamp_firmware.py)")


def check_image(image):
    if not 8 <= len(image) <= MAX_IMAGE_SIZE:
        sys.exit(f"DualSlideFirmware.bin is {len(image)} bytes; an update holds at most {MAX_IMAGE_SIZE}")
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
    check_info(image, version)

    args.out.mkdir(parents=True, exist_ok=True)
    for name in ("DualSlideFirmware.bin", "DualSlideFirmware.elf", "DualSlideBootloader.elf"):
        shutil.copyfile(args.build / name, args.out / name)

    manifest = {
        "version": version,
        "update_from": UPDATE_FROM,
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
        "Update from the DualSlide website with the DualSlide plugged in by USB-C, on or off, or copy "
        "`DualSlideFirmware.bin` to the DUALSLIDE drive as `FIRMWARE.BIN` and eject it. "
        "`firmware.json` describes `DualSlideFirmware.bin` for the website's updater.\n\n"
        "First install on a new board (once): put it in ST's DFU mode (plugged in and off, press the secondary button), "
        "then write `DualSlideBootloader.elf` and `DualSlideFirmware.elf` with STM32CubeProgrammer. "
        "Use firmware with drive updates (1.2.0 or later), so the board can later be updated from any browser.\n")

    print(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
