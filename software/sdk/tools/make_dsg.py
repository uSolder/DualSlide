"""Package a linked DualSlide game (ELF) as a .dsg game file.

The layout is in docs/file-formats.md; this script writes format 2.0, using
dsformat.py. Only the Python standard library is needed.

    python make_dsg.py --elf pong.elf --out pong.dsg --api-header game_api.h ^
        --id dualslide.pong --name Pong --version 1.0.0 ^
        --author "Jack Herron" --description "Classic bat and ball." ^
        --asset SYSTEM-FONT-16.DSA --private-asset court.dsa

The game's assets:

    --asset FILE.dsa         a shared asset: listed in DEPS (with its name, and
                             its version as the least the game accepts) and,
                             unless --no-bundle, carried in the file's bundle,
                             which the DualSlide installs in ASSETS
    --private-asset FILE.dsa an asset only this game uses, inside its ASET chunk
    --need ID@1.2.3:TYPE=Name  a shared asset the game needs but does not carry;
                             TYPE is font, sound, sample, sprite or data

The script checks that the assets fit in asset memory, and that no two of a
game's assets have the same identifier CRC (the firmware tells them apart by
it).

The ELF must be linked at address zero with --emit-relocs (sdk/game.ld does
this). Every absolute 32-bit address in the image becomes a relocation the
firmware applies after loading; PC-relative references need nothing. Any
other kind of relocation is refused, as the firmware could not apply it.
"""

import argparse
import re
import struct
import sys
import zlib

import dsformat as ds

# --------------------------------------------------------------------------
# game_file.h
# --------------------------------------------------------------------------

SIGNATURE = bytes([0x89, ord("D"), ord("S"), ord("G"), ord("\r"), ord("\n"), 0x1A, ord("\n")])
FORMAT_MAJOR = 2
FORMAT_MINOR = 0
ARCHITECTURE_CORTEX_M7_HARD_FLOAT = 0x4648374D  # "M7HF"

CHUNK_INFO = 0x4F464E49         # "INFO"
CHUNK_CODE = 0x45444F43         # "CODE"
CHUNK_RELOCATIONS = 0x4F4C4552  # "RELO"
CHUNK_DEPENDENCIES = ds.CHUNK_DEPENDENCIES
CHUNK_ASSETS = ds.CHUNK_ASSETS
CHUNK_REQUIRED = 0x00000001

ASSET_TYPES = {
    "font": ds.TYPE_FONT,
    "sound": ds.TYPE_SOUND,
    "sample": ds.TYPE_SAMPLE,
    "sprite": ds.TYPE_SPRITE,
    "data": ds.TYPE_DATA,
}
TYPE_NAMES = {value: key for key, value in ASSET_TYPES.items()}

RELOCATION_ABSOLUTE_32 = 0
RELOCATION_OFFSET_MASK = 0x0FFFFFFF

HEADER_FORMAT = "<8sHHIIIIHH4H4HIII3I"  # GameFile_HeaderTypeDef, 72 bytes
CHUNK_FORMAT = "<IIII"                  # GameFile_ChunkTypeDef
CODE_FORMAT = "<IIII"                   # GameFile_CodeTypeDef

IDENTIFIER_SIZE = 48
NAME_SIZE = 32
AUTHOR_SIZE = 32
DESCRIPTION_SIZE = 128

SUMMARY_BYTES = 1024
ENTRY_SYMBOL = "DualSlideGame_Entry"

assert struct.calcsize(HEADER_FORMAT) == 72

# --------------------------------------------------------------------------
# ELF
# --------------------------------------------------------------------------

SHT_SYMTAB = 2
SHT_NOBITS = 8
SHT_REL = 9
SHT_RELA = 4
SHF_ALLOC = 0x2
SHN_UNDEF = 0
SHN_ABS = 0xFFF1
EM_ARM = 40

R_ARM_ABS32 = 2
R_ARM_TARGET1 = 38

# References relative to the code itself: correct wherever the game is loaded.
POSITION_INDEPENDENT_RELOCATIONS = {
    0,    # R_ARM_NONE
    3,    # R_ARM_REL32
    10,   # R_ARM_THM_CALL
    11,   # R_ARM_THM_PC8
    28,   # R_ARM_CALL
    29,   # R_ARM_JUMP24
    30,   # R_ARM_THM_JUMP24
    40,   # R_ARM_V4BX
    41,   # R_ARM_TARGET2 (relative on bare metal)
    42,   # R_ARM_PREL31
    51,   # R_ARM_THM_JUMP19
    53,   # R_ARM_THM_ALU_PREL_11_0
    54,   # R_ARM_THM_PC12
    102,  # R_ARM_THM_JUMP11
    103,  # R_ARM_THM_JUMP8
}


class Section:
    def __init__(self, name, type_, flags, address, offset, size, link, info, alignment, data):
        self.name = name
        self.type = type_
        self.flags = flags
        self.address = address
        self.offset = offset
        self.size = size
        self.link = link
        self.info = info
        self.alignment = max(alignment, 1)
        self.data = data


def fail(message):
    sys.exit(f"make_dsg: {message}")


def read_elf(path):
    with open(path, "rb") as file:
        elf = file.read()

    if elf[:4] != b"\x7fELF" or elf[4] != 1 or elf[5] != 1:
        fail(f"{path} is not a 32-bit little-endian ELF file")

    machine, = struct.unpack_from("<H", elf, 18)
    if machine != EM_ARM:
        fail(f"{path} is not ARM code")

    section_offset, = struct.unpack_from("<I", elf, 32)
    section_entry_size, section_count, names_index = struct.unpack_from("<HHH", elf, 46)

    raw = []
    for index in range(section_count):
        raw.append(struct.unpack_from("<IIIIIIIIII", elf, section_offset + index * section_entry_size))

    names = raw[names_index]
    sections = []
    for name_offset, type_, flags, address, offset, size, link, info, alignment, _ in raw:
        start = names[4] + name_offset
        name = elf[start:elf.index(b"\0", start)].decode("ascii")
        data = b"" if type_ == SHT_NOBITS else elf[offset:offset + size]
        sections.append(Section(name, type_, flags, address, offset, size, link, info, alignment, data))

    return sections


def read_symbols(sections):
    symbol_table = next((section for section in sections if section.type == SHT_SYMTAB), None)
    if symbol_table is None:
        fail("the ELF has no symbol table; do not strip it")

    strings = sections[symbol_table.link].data
    symbols = []
    for offset in range(0, len(symbol_table.data), 16):
        name_offset, value, size, info, other, section_index = struct.unpack_from("<IIIBBH", symbol_table.data, offset)
        name = strings[name_offset:strings.index(b"\0", name_offset)].decode("ascii")
        symbols.append((name, value, section_index))

    return symbols

# --------------------------------------------------------------------------
# Image and relocations
# --------------------------------------------------------------------------


def build_image(sections):
    loaded = [s for s in sections if (s.flags & SHF_ALLOC) and s.type != SHT_NOBITS and s.size]
    zeroed = [s for s in sections if (s.flags & SHF_ALLOC) and s.type == SHT_NOBITS and s.size]

    image_size = max((s.address + s.size for s in loaded), default=0)
    image = bytearray(image_size)
    for section in loaded:
        image[section.address:section.address + section.size] = section.data

    for section in zeroed:
        if section.address < image_size:
            fail(f"zeroed section {section.name} lies inside the load image; check the linker script")

    memory_end = max([image_size] + [s.address + s.size for s in zeroed])
    alignment = max([8] + [s.alignment for s in sections if s.flags & SHF_ALLOC])

    return image, memory_end - image_size, alignment


def build_relocations(sections, symbols, image):
    relocations = []

    for section in sections:
        if section.type == SHT_RELA:
            fail(f"{section.name}: RELA relocations are not supported")

        if section.type != SHT_REL:
            continue

        target = sections[section.info]
        if not (target.flags & SHF_ALLOC) or target.type == SHT_NOBITS:
            continue  # Debug information and the like

        for offset in range(0, len(section.data), 8):
            address, info = struct.unpack_from("<II", section.data, offset)
            kind = info & 0xFF
            symbol_name, _, symbol_section = symbols[info >> 8]

            if kind in POSITION_INDEPENDENT_RELOCATIONS:
                continue

            if kind not in (R_ARM_ABS32, R_ARM_TARGET1):
                fail(f"relocation type {kind} against '{symbol_name}' in {target.name} cannot be loaded; "
                     "build with -mword-relocations")

            # Absolute symbols, and undefined weak symbols (NULL), do not move with the game.
            if symbol_section in (SHN_ABS, SHN_UNDEF):
                continue

            if address + 4 > len(image) or address > RELOCATION_OFFSET_MASK:
                fail(f"relocation at 0x{address:x} lies outside the load image")

            relocations.append(address)

    relocations.sort()
    return relocations

# --------------------------------------------------------------------------
# Game file
# --------------------------------------------------------------------------


def parse_version(text, what):
    match = re.fullmatch(r"(\d+)\.(\d+)\.(\d+)", text)
    if not match:
        fail(f"{what} must look like 1.2.3, not '{text}'")
    numbers = tuple(int(part) for part in match.groups())
    if any(number > 0xFFFF for number in numbers):
        fail(f"{what} numbers must be below 65536")
    return numbers


def read_api_version(path):
    with open(path, encoding="utf-8") as file:
        text = file.read()

    def define(name):
        match = re.search(rf"#define\s+{name}\s+\((\d+)U\)", text)
        if not match:
            fail(f"{name} not found in {path}")
        return int(match.group(1))

    api = (define("GAME_API_VERSION_MAJOR"), define("GAME_API_VERSION_MINOR"))
    firmware = (define("GAME_API_MINIMUM_FIRMWARE_MAJOR"),
                define("GAME_API_MINIMUM_FIRMWARE_MINOR"),
                define("GAME_API_MINIMUM_FIRMWARE_PATCH"))
    return api, firmware


def text_field(text, size, what):
    encoded = text.encode("utf-8")
    if len(encoded) >= size:
        fail(f"{what} is {len(encoded)} bytes; at most {size - 1} fit")
    return encoded.ljust(size, b"\0")


def align(value, alignment):
    return (value + alignment - 1) // alignment * alignment


def parse_need(text):
    match = re.fullmatch(r"([a-z0-9]+(?:[.-][a-z0-9]+)+)@(\d+\.\d+\.\d+):([a-z]+)(?:=(.+))?", text)
    if not match:
        fail(f"--need '{text}' must look like dualslide.fonts.pixel-16@1.0.0:font=Pixel 16")
    identifier, version, kind, name = match.groups()
    if kind not in ASSET_TYPES:
        fail(f"--need '{text}': the type must be one of {', '.join(ASSET_TYPES)}")
    if name is None:
        name = identifier
    text_field(identifier, IDENTIFIER_SIZE, f"--need '{text}': the identifier")
    text_field(name, NAME_SIZE, f"--need '{text}': the name (give a shorter one after =)")
    parse_version(version, f"--need '{text}'")
    return identifier, ASSET_TYPES[kind], version, name


def read_asset_file(path, shared):
    with open(path, "rb") as file:
        data = file.read()
    try:
        asset = ds.read_asset(data)
        if asset["type"] == ds.TYPE_SPRITE:
            colours = ds.read_sprite(asset["data"])["colours"]
            if shared and colours != ds.SPRITE_STANDARD_COLOURS:
                fail(f"{path}: a shared sprite must use the standard colours (make_dsa.py sprite --colours standard)")
        elif asset["type"] == ds.TYPE_SAMPLE:
            ds.read_sample(asset["data"], asset["type_version"])
    except ds.FormatError as error:
        fail(f"{path}: {error}")
    if asset["type"] not in TYPE_NAMES:
        fail(f"{path}: unknown asset type")
    return data, asset


def check_assets(needs, shared, private):
    """Identifier CRCs, and asset memory; prints the total."""
    seen = {}
    for identifier in [need[0] for need in needs] + [asset["identifier"] for _, asset in shared + private]:
        crc = zlib.crc32(identifier.encode("utf-8")) & 0xFFFFFFFF
        if crc in seen:
            if seen[crc] == identifier:
                fail(f"the game names '{identifier}' twice")
            fail(f"'{identifier}' and '{seen[crc]}' have the same identifier CRC; rename one of them")
        seen[crc] = identifier

    # DEPS lists needed assets first: each needed sample or font may take one of the streaming places.
    taken = sum(1 for need in needs if need[1] == ds.TYPE_SAMPLE)
    fonts_taken = sum(1 for need in needs if need[1] == ds.TYPE_FONT)
    carried = [asset for _, asset in shared + private]
    total, streamed = ds.asset_memory(carried, taken, fonts_taken)
    unknown = f", plus {len(needs)} needed asset(s) it does not carry" if needs else ""
    streaming = f"; {streamed} long sample(s) and large font(s) are read from the drive" if streamed else ""
    print(f"asset memory: {total} of {ds.ASSET_MEMORY_BYTES} bytes{unknown}{streaming}")
    if total > ds.ASSET_MEMORY_BYTES:
        fail(f"the assets need {total} bytes of asset memory; the DualSlide has {ds.ASSET_MEMORY_BYTES}")


def build_game_file(args):
    if not re.fullmatch(r"[a-z0-9]+(?:[.-][a-z0-9]+)+", args.id):
        fail(f"identifier '{args.id}' must be lower case words joined by dots or dashes, such as dualslide.pong")

    sections = read_elf(args.elf)
    symbols = read_symbols(sections)
    image, zero_size, alignment = build_image(sections)
    relocations = build_relocations(sections, symbols, image)

    entry = next((value for name, value, _ in symbols if name == ENTRY_SYMBOL), None)
    if entry is None or (entry & ~1) >= len(image):
        fail(f"{ENTRY_SYMBOL} is missing from the image")

    (api_major, api_minor), minimum_firmware = read_api_version(args.api_header)
    game_version = parse_version(args.version, "--version")

    info = (text_field(args.id, IDENTIFIER_SIZE, "--id")
            + text_field(args.name, NAME_SIZE, "--name")
            + text_field(args.author, AUTHOR_SIZE, "--author")
            + text_field(args.description, DESCRIPTION_SIZE, "--description"))
    code = struct.pack(CODE_FORMAT, len(image), zero_size, entry, alignment) + bytes(image)
    relocation_data = b"".join(struct.pack("<I", (RELOCATION_ABSOLUTE_32 << 28) | offset) for offset in relocations)

    needs = [parse_need(text) for text in args.need]
    shared = [read_asset_file(path, True) for path in args.asset]
    private = [read_asset_file(path, False) for path in args.private_asset]
    if len(needs) + len(shared) > ds.MAX_DEPENDENCIES:
        fail(f"a game may name at most {ds.MAX_DEPENDENCIES} shared assets")
    if len(private) > ds.MAX_PRIVATE_ASSETS:
        fail(f"a game may hold at most {ds.MAX_PRIVATE_ASSETS} private assets")
    check_assets(needs, shared, private)

    dependencies = needs + [(asset["identifier"], asset["type"], ".".join(map(str, asset["version"])), asset["name"])
                            for _, asset in shared]
    chunk_data = [(CHUNK_INFO, info), (CHUNK_CODE, code), (CHUNK_RELOCATIONS, relocation_data)]
    # Required: firmware that cannot provide them must not run the game.
    if dependencies:
        chunk_data.append((CHUNK_DEPENDENCIES, ds.build_dependencies(dependencies)))
    if private:
        chunk_data.append((CHUNK_ASSETS, ds.build_private_assets([data for data, _ in private])))

    header_size = struct.calcsize(HEADER_FORMAT)
    chunk_table_offset = header_size
    position = chunk_table_offset + len(chunk_data) * struct.calcsize(CHUNK_FORMAT)
    offsets = []
    for identifier, data in chunk_data:
        position = align(position, 8 if identifier == CHUNK_CODE else 4)
        offsets.append(position)
        position += len(data)
    file_size = position

    if offsets[0] + len(info) > SUMMARY_BYTES:
        fail("the header and INFO chunk must fit in the first 1 KB")

    body = bytearray(file_size)
    chunks = b"".join(struct.pack(CHUNK_FORMAT, identifier, CHUNK_REQUIRED, offset, len(data))
                      for (identifier, data), offset in zip(chunk_data, offsets))
    body[chunk_table_offset:chunk_table_offset + len(chunks)] = chunks
    for (_, data), offset in zip(chunk_data, offsets):
        body[offset:offset + len(data)] = data

    memory_size = len(image) + zero_size

    def header(crc):
        return struct.pack(HEADER_FORMAT,
                           SIGNATURE, FORMAT_MAJOR, FORMAT_MINOR, header_size, file_size, crc,
                           ARCHITECTURE_CORTEX_M7_HARD_FLOAT, api_major, api_minor,
                           *minimum_firmware, 0,
                           *game_version, 0,
                           chunk_table_offset, len(chunk_data), memory_size, 0, 0, 0)

    body[0:header_size] = header(0)
    crc = zlib.crc32(bytes(body[24:])) & 0xFFFFFFFF
    body[0:header_size] = header(crc)

    bundled = [data for data, _ in shared] if shared and not args.no_bundle else []
    if len(bundled) > ds.MAX_BUNDLED_ASSETS:
        fail(f"a bundle holds at most {ds.MAX_BUNDLED_ASSETS} assets")
    output = ds.build_bundle(bytes(body), bundled) if bundled else bytes(body)

    # Read it back as the firmware will.
    game, bundle = ds.split_bundle(output)
    assert game == bytes(body) and (bundle is None) == (not bundled)

    with open(args.out, "wb") as file:
        file.write(output)

    print(f"{args.out}: {args.name} {args.version}, {len(image)} bytes of image, {zero_size} zeroed, "
          f"{len(relocations)} relocations, {memory_size // 1024 + 1} KB in memory, API {api_major}.{api_minor}"
          + (f", {len(dependencies)} shared assets" if dependencies else "")
          + (f", {len(private)} private" if private else "")
          + (f", {len(bundled)} bundled; {len(output)} bytes, {file_size} after installing" if bundled else f"; {len(output)} bytes"))


def main():
    parser = argparse.ArgumentParser(description="Package a linked DualSlide game as a .dsg game file.")
    parser.add_argument("--elf", required=True, help="linked game, from sdk/game.ld with --emit-relocs")
    parser.add_argument("--out", required=True, help="game file to write")
    parser.add_argument("--api-header", required=True, help="game_api.h the game was built with")
    parser.add_argument("--id", required=True, help="unique, permanent identifier, such as dualslide.pong")
    parser.add_argument("--name", required=True, help="name shown in the launcher")
    parser.add_argument("--version", required=True, help="game version, such as 1.0.0")
    parser.add_argument("--author", default="", help="who made the game")
    parser.add_argument("--description", default="", help="one or two sentences about the game")
    parser.add_argument("--asset", action="append", default=[],
                        help="a shared asset file (.dsa) the game needs and carries in its bundle; repeatable")
    parser.add_argument("--private-asset", action="append", default=[],
                        help="an asset file (.dsa) only this game uses, kept inside it; repeatable")
    parser.add_argument("--need", action="append", default=[],
                        help="a shared asset the game needs but does not carry, as ID@MAJOR.MINOR.PATCH:TYPE=Name; repeatable")
    parser.add_argument("--no-bundle", action="store_true",
                        help="list the --asset files in DEPS without carrying them")
    build_game_file(parser.parse_args())


if __name__ == "__main__":
    main()
