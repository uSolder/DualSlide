"""The System Font: the firmware's built-in copy, and the asset files games use.

    python tools/system_fonts.py firmware OUT_DIR   (the firmware build runs this)
    python tools/system_fonts.py assets OUT_DIR     (run when the fonts change; the output is committed)

Both start from the same bitmaps: tools/font_generator/generated/system_font.c
and system_font_bold.c, the complete fonts at 12, 16, 20, 28 and 36 pixels as
bitmap_font_generator.py made them. Nothing is rendered again, so the fonts
look exactly as they always have.

`firmware` writes system_font.c and system_font_bold.c with only what the
firmware's own screens draw:

    SystemFont20, SystemFont36   every character, for game names and messages
    SystemFontBold20, 28, 36     only the characters of the fixed texts drawn in
                                 them, found in the firmware's source

Games cannot reach these. A character a font lacks is drawn as a box
(render.c), so a missed one shows but does no harm. The build also checks the
fixed texts: a string literal on a line that draws in a bold font, and every
message title (Render_FormatText(Title, ...)), must fit the font it uses.

`assets` writes the ten System Font asset files (docs/file-formats.md,
section 12), complete fonts for games, as SYSTEM-FONT-16.DSA and so on.
"""

import pathlib
import re
import sys

SOFTWARE = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SOFTWARE / "sdk" / "tools"))
import dsformat  # noqa: E402

GENERATED = SOFTWARE / "tools" / "font_generator" / "generated"
FIRMWARE = SOFTWARE / "firmware"
SIZES = (12, 16, 20, 28, 36)
VERSION = "1.0.0"
MINIMUM_FIRMWARE = "1.2.0"
AUTHOR = "The Open Sans Project Authors"
DESCRIPTION = "Open Sans, SIL Open Font License 1.1"

FULL = "".join(chr(code) for code in range(32, 127))

# Texts the firmware builds at run time, or passes to a bold font away from
# the line that names the font. Everything else is found in the source.
BOLD_TEXTS = {
    20: ["CH +", "START", "0123456789.V"],   # Launcher tabs and the battery voltage
    28: ["uSolder"],                          # The brand name
    36: ["CH 123456789"],                     # The channel shown while tuning
}

# Fonts built into the firmware, and where their characters come from.
FIRMWARE_FONTS = {
    "system_font": [("SystemFont", 20, FULL), ("SystemFont", 36, FULL)],
    "system_font_bold": [("SystemFontBold", 20, None), ("SystemFontBold", 28, None), ("SystemFontBold", 36, None)],
}


def fail(message):
    sys.exit(f"system_fonts: {message}")


# ---------------------------------------------------------------------------
# Reading the generated fonts
# ---------------------------------------------------------------------------

def read_fonts(path):
    text = path.read_text(encoding="utf-8")
    fonts = {}
    for match in re.finditer(r"const Font (\w+) =\s*\{(.*?)\};", text, re.S):
        name, body = match.groups()
        fields = dict(re.findall(r"\.(\w+)\s*=\s*([^,\n]+)", body))
        number = lambda key: int(fields[key].rstrip("U"))  # noqa: E731
        bitmap = re.search(rf"{name}_Bitmap\[\]\s*=\s*\{{(.*?)\}};", text, re.S).group(1)
        bitmap = bytes(int(value, 16) for value in re.findall(r"0x([0-9A-Fa-f]{2})", bitmap))
        glyph_text = re.search(rf"{name}_Glyphs\[\]\s*=\s*\{{(.*?)\n\}};", text, re.S).group(1)
        glyphs = [tuple(int(value.rstrip("U")) for value in entry) for entry in re.findall(
            r"\.bitmapOffset = (\d+U),\s*\.width = (\d+U),\s*\.height = (\d+U),\s*\.advance = (\d+U),"
            r"\s*\.offsetX = (-?\d+),\s*\.offsetY = (-?\d+)", glyph_text)]
        if "glyphCodepoints" in fields:
            table = re.search(rf"{name}_GlyphCodepoints\[\]\s*=\s*\{{(.*?)\}};", text, re.S).group(1)
            codepoints = [int(value, 0) for value in re.findall(r"(0x[0-9A-Fa-f]+|\d+)U", table)]
        else:
            codepoints = list(range(number("firstCodepoint"), number("firstCodepoint") + number("glyphCount")))
        if len(glyphs) != len(codepoints) or len(glyphs) != number("glyphCount"):
            fail(f"could not read {name} from {path.name}")
        fonts[name] = {
            "glyphs": dict(zip(codepoints, glyphs)), "bitmap": bitmap, "size": number("nominalSize"),
            "line_height": number("lineHeight"), "ascent": number("ascent"), "descent": number("descent"),
        }
    return fonts


def load_fonts():
    fonts = read_fonts(GENERATED / "system_font.c")
    fonts.update(read_fonts(GENERATED / "system_font_bold.c"))
    for family in ("SystemFont", "SystemFontBold"):
        for size in SIZES:
            if f"{family}{size}" not in fonts:
                fail(f"{family}{size} is missing from {GENERATED}")
    return fonts


def subset(font, characters):
    """The glyphs for these characters, with the bitmap packed again to hold only them."""
    codepoints = sorted({ord(character) for character in characters})
    glyphs, bitmap = [], bytearray()
    for codepoint in codepoints:
        if codepoint not in font["glyphs"]:
            fail(f"U+{codepoint:04X} is not in the System Font")
        offset, width, height, advance, offset_x, offset_y = font["glyphs"][codepoint]
        size = (width * height + 7) // 8
        glyphs.append((len(bitmap), width, height, advance, offset_x, offset_y))
        bitmap += font["bitmap"][offset:offset + size]
    return codepoints, glyphs, bytes(bitmap)


# ---------------------------------------------------------------------------
# The firmware's fixed texts
# ---------------------------------------------------------------------------

LITERAL = re.compile(r'"((?:[^"\\]|\\.)*)"')


def unescape(text):
    return re.sub(r"\\(.)", lambda match: {"n": "\n", "t": "\t"}.get(match.group(1), match.group(1)), text)


def fixed_texts():
    """{bold size: [(text, where)]} for every literal drawn in a bold font, and every message title (bold 36)."""
    found = {size: [] for size in BOLD_TEXTS}
    for path in sorted(FIRMWARE.rglob("*.c")):
        if "build" in path.parts:
            continue
        for number, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            where = f"{path.relative_to(SOFTWARE)}:{number}"
            sizes = [int(size) for size in re.findall(r"&SystemFontBold(\d+)", line)]
            if "Render_FormatText(Title," in line:
                sizes.append(36)
            for size in sizes:
                if size not in found:
                    fail(f"{where} draws in SystemFontBold{size}, which the firmware does not build in")
                for literal in LITERAL.findall(line):
                    found[size].append((unescape(literal), where))
    return found


def bold_characters():
    texts = fixed_texts()
    return {size: "".join(sorted(set("".join(BOLD_TEXTS[size]) + "".join(text for text, _ in texts[size])) - {"\n"}))
            for size in BOLD_TEXTS}


# ---------------------------------------------------------------------------
# Output
# ---------------------------------------------------------------------------

def c_bytes(data, indent="    ", columns=12):
    lines = [indent + ", ".join(f"0x{value:02X}" for value in data[start:start + columns]) + ","
             for start in range(0, len(data), columns)]
    return "\n".join(lines) if lines else indent + "0x00"


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    data = text.replace("\r\n", "\n").replace("\n", "\r\n").encode("utf-8")
    if not path.exists() or path.read_bytes() != data:
        path.write_bytes(data)


def firmware(out):
    fonts = load_fonts()
    bold = bold_characters()
    total = 0
    for stem, members in FIRMWARE_FONTS.items():
        parts = [f'/* Generated by tools/system_fonts.py from tools/font_generator/generated. Do not edit. */\n\n'
                 f'#include "{stem}.h"\n']
        for family, size, characters in members:
            name = f"{family}{size}"
            codepoints, glyphs, bitmap = subset(fonts[name], characters if characters is not None else bold[size])
            font = fonts[name]
            sparse = codepoints != list(range(codepoints[0], codepoints[0] + len(codepoints)))
            total += len(bitmap) + 12 * len(glyphs) + (4 * len(codepoints) if sparse else 0) + 28
            parts.append(f"\n/* {name}: {len(codepoints)} characters */\n\n"
                         f"static const uint8_t {name}_Bitmap[] =\n{{\n{c_bytes(bitmap)}\n}};\n\n"
                         f"static const FontGlyph {name}_Glyphs[] =\n{{\n" +
                         "\n".join(f"    {{ {g[0]}U, {g[1]}U, {g[2]}U, {g[3]}U, {g[4]}, {g[5]} }}," for g in glyphs) +
                         "\n};\n")
            if sparse:
                parts.append(f"\nstatic const uint32_t {name}_GlyphCodepoints[] =\n{{\n" +
                             "\n".join(f"    {codepoint}U," for codepoint in codepoints) + "\n};\n")
            parts.append(f"\nconst Font {name} =\n{{\n"
                         f"    .bitmap = {name}_Bitmap,\n    .glyphs = {name}_Glyphs,\n"
                         f"    .glyphCodepoints = {name + '_GlyphCodepoints' if sparse else 'NULL'},\n"
                         f"    .firstCodepoint = {codepoints[0]}U,\n    .glyphCount = {len(codepoints)}U,\n"
                         f"    .nominalSize = {font['size']}U,\n    .lineHeight = {font['line_height']}U,\n"
                         f"    .ascent = {font['ascent']}U,\n    .descent = {font['descent']}U\n}};\n")
        write(out / f"{stem}.c", "".join(parts))
    print(f"system_fonts: built-in System Font, {total} bytes")


def assets(out):
    fonts = load_fonts()
    for family, label, stem, identifier in (("SystemFont", "System Font", "SYSTEM-FONT", "font"),
                                            ("SystemFontBold", "System Font Bold", "SYSTEM-FONT-BOLD", "font-bold")):
        for size in SIZES:
            font = fonts[f"{family}{size}"]
            codepoints, glyphs, bitmap = subset(font, FULL)
            data = dsformat.build_font_data(codepoints, font["size"], font["line_height"], font["ascent"],
                                            font["descent"], glyphs, bitmap)
            file = dsformat.build_asset(dsformat.TYPE_FONT, data, f"dualslide.system.{identifier}-{size}",
                                        f"{label} {size}", VERSION, MINIMUM_FIRMWARE, AUTHOR, DESCRIPTION)
            dsformat.read_asset(file)
            out.mkdir(parents=True, exist_ok=True)
            (out / f"{stem}-{size}.DSA").write_bytes(file)
            print(f"{stem}-{size}.DSA: {len(file)} bytes")


def main():
    if len(sys.argv) != 3 or sys.argv[1] not in ("firmware", "assets"):
        sys.exit(__doc__)
    (firmware if sys.argv[1] == "firmware" else assets)(pathlib.Path(sys.argv[2]))


if __name__ == "__main__":
    main()
