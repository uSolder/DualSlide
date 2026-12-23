"""Write the image size and CRC into a firmware image's info block (firmware/update/firmware_image.h).

    python tools/stamp_firmware.py DualSlideFirmware.bin

The CRC is zlib's CRC-32 of the whole image with the CRC member itself zero.
Run after objcopy, on the raw image; the DualSlide checks both before it
installs a copy of the image found on its drive.
"""

import struct
import sys
import zlib

INFO_OFFSET = 0x400
INFO_MAGIC = 0x4F464E49  # "INFO"
INFO_FORMAT = "<IHHHHHHII"
SIZE_OFFSET = INFO_OFFSET + 16
CRC_OFFSET = INFO_OFFSET + 20


def main():
    path = sys.argv[1]
    image = bytearray(open(path, "rb").read())
    if len(image) < INFO_OFFSET + struct.calcsize(INFO_FORMAT):
        sys.exit(f"{path} is too short to hold an info block")
    magic, info_version, board, major, minor, patch, _, _, _ = struct.unpack_from(INFO_FORMAT, image, INFO_OFFSET)
    if magic != INFO_MAGIC:
        sys.exit(f"{path} has no info block at {INFO_OFFSET:#x}")
    struct.pack_into("<II", image, SIZE_OFFSET, len(image), 0)
    struct.pack_into("<I", image, CRC_OFFSET, zlib.crc32(image) & 0xFFFFFFFF)
    open(path, "wb").write(image)
    print(f"{path}: firmware {major}.{minor}.{patch} for board {board}, {len(image)} bytes, "
          f"CRC {struct.unpack_from('<I', image, CRC_OFFSET)[0]:08x}")


if __name__ == "__main__":
    main()
