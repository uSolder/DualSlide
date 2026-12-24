# DualSlide file formats: firmware 1.2.0

This document defines the files that DualSlide firmware 1.2.0 reads:

- asset files (`.dsa`), including the new sprite type (SPR), ADPCM samples and lower sample rates;
- game files (`.dsg`) format 2, which name their shared assets in plain words (DEPS), carry private assets (ASET) and can carry a bundle of shared assets to install (BNDL);
- how the firmware installs a bundle, and what it shows when something is missing;
- the System Font assets, their identifiers and their file names;
- Game API 2.0 and the limits.

The reference code is `sdk/tools/dsformat.py`. Every encoder and decoder in this document is implemented there, and the firmware is tested against it. When this text and that code disagree, report it, because one of them is wrong.

The sample files are in `docs/format-samples/`, and `expected.json` gives what a correct reader gets from each one. They are rebuilt with `python sdk/tools/make_format_samples.py`.

## 1. Conventions

- All numbers are little-endian. Structures have no hidden padding.
- **Offsets** count bytes from the start of the structure named with them. Unless the text says otherwise, that is the start of the file.
- **CRC** means CRC-32 as used by zlib, PNG and JavaScript libraries such as `crc-32`: polynomial 0xEDB88320, start value 0xFFFFFFFF, final XOR 0xFFFFFFFF. The CRC of the ASCII bytes `123456789` is 0xCBF43926.
- **Text fields** have a fixed size. They hold UTF-8 text ending with a 0 byte, and the rest of the field is 0. A field of N bytes holds at most N − 1 bytes of text.
- A **version** is four u16 values: Major, Minor, Patch, Reserved (0). It is written here as 1.2.0.
- An **identifier** is lower-case ASCII words of `a-z` and `0-9`, joined by `.` or `-`. There are at least two words, for example `dualslide.system.font-16`. It is at most 47 bytes long.
- **Reserved** fields and flag bits are written as 0. A reader refuses a file in which they are not 0, unless the text says otherwise.
- `u8`, `u16` and `u32` are unsigned integers and `i16` is signed. `char[N]` is a text field.

A reader must check every size and offset before using it: nothing may be read or written outside the file or outside its buffers. A file that fails any check is refused as damaged, and the reader does not try to repair it.

## 2. What changes in 1.2.0

| | Firmware 1.1 | Firmware 1.2.0 |
|---|---|---|
| Game file format | 1.0 | 2.0. Format 1 games show "Game update needed" |
| Game API | 1.1, with a table of built-in fonts | 2.0: no built-in fonts; `Assets.GetSprite` and `Render.DrawSprite` are added; samples can be ADPCM |
| Fonts for games | Built into the firmware | Ordinary shared assets: System Font 12–36 and System Font Bold 12–36 |
| Asset types | FONT, SND, PCM (16-bit, 24000 Hz), DATA | adds SPR (small sprites, packed); PCM type version 2 adds IMA ADPCM and the rates 12000 and 8000 Hz |
| A game's assets | Shared only, named by identifier | Shared (DEPS, now with a plain name) and private (ASET, inside the game file) |
| Installing shared assets | The user copies `.dsa` files into ASSETS | Still possible. A game file can also carry them (BNDL), and the firmware installs them |
| Sounds, fonts and sprites | Loaded into asset memory | Kept on the drive and read as they are played or drawn: samples (6.5), fonts (3.4) and sprites (4.4). Only headers and tables take asset memory |

## 3. Asset files (`.dsa`)

The header format is still 1.0 and is unchanged. Only the types are new.

```
File:   Header (72) | Info (240) | padding to 16 | Data (DataSize)
```

### 3.1 Header, 72 bytes

| Offset | Type | Field | Value |
|---|---|---|---|
| 0 | u8[8] | Signature | `89 44 53 41 0D 0A 1A 0A` (`\x89DSA\r\n\x1A\n`) |
| 8 | u16 | FormatMajor | 1 |
| 10 | u16 | FormatMinor | 0 |
| 12 | u32 | HeaderSize | 72. It may be larger in later minor versions |
| 16 | u32 | FileSize | the length of the whole file |
| 20 | u32 | FileCRC | CRC of bytes 24 to FileSize |
| 24 | u32 | Type | see 3.3 |
| 28 | u16 | TypeVersion | the layout of the data for that type, see 3.3 |
| 30 | u16 | Flags | 0 |
| 32 | version | AssetVersion | the asset's own version |
| 40 | version | MinimumFirmware | 1.2.0 for SPR and for PCM type version 2 |
| 48 | u32 | InfoOffset | 72 |
| 52 | u32 | DataOffset | a multiple of 16, at or after InfoOffset + 240 |
| 56 | u32 | DataSize | at most FileSize − DataOffset |
| 60 | u32[3] | Reserved | 0 |

A reader refuses a file with FormatMajor other than 1. It reports "needs newer firmware" for a MinimumFirmware newer than its own, a TypeVersion newer than it knows, or a Type it does not know.

### 3.2 Info, 240 bytes

| Offset | Type | Field |
|---|---|---|
| 0 | char[48] | Identifier |
| 48 | char[32] | Name: the plain name people see, such as `System Font 16` |
| 80 | char[32] | Author |
| 112 | char[128] | Description |

### 3.3 Types

| Type | Value | TypeVersion | Data |
|---|---|---|---|
| `FONT` | 0x544E4F46 | 1 | bitmap font, unchanged (`firmware/games/asset_file.h`); drawn from the drive, 3.4 |
| `SND ` | 0x20444E53 | 1 | synthesised sound, unchanged |
| `PCM ` | 0x204D4350 | 2 (1 is still read) | recorded sound, section 6 |
| `DATA` | 0x41544144 | 1 | bytes, for the game to interpret |
| `SPR ` | 0x20525053 | 1 | sprite, section 4. **New** |

Each type value is its four ASCII letters read as a little-endian u32. For example, `SPR ` is the bytes `53 50 52 20`.

### 3.4 Fonts are drawn from the drive

The FONT data is unchanged. It is a 28-byte header, then the glyph table, an optional codepoint table and the bitmap. The header holds FirstCodepoint (u32), GlyphCount (u16), NominalSize, LineHeight, Ascent and Descent (u8 each), 2 reserved bytes, and then GlyphsOffset, CodepointsOffset, BitmapOffset and BitmapSize (u32 each). Firmware 1.2.0 doesn't load a font's bitmap. It keeps the header and tables in asset memory and reads each glyph from the file as text is drawn.

- **Which ones.** Every font whose bitmap comes last: BitmapOffset + BitmapSize = DataSize, with the header and tables before it. `dsformat.build_font_data()` and the font generator always lay fonts out this way. A font whose bitmap is not last is loaded whole. There is no limit on size or number.
- **Asset memory.** A font uses its BitmapOffset (the header and tables), rounded up to a multiple of 32 bytes. For 95 characters that is about 1.2 KB, whatever the size of the type.
- **What a game sees.** The same `Font` from `Assets_GetFont`. `Render_DrawText`, `Render_DrawTextAligned`, `Render_DrawTextf` and `Render_TextWidth` work as before. The glyph table and metrics stay in memory, so widths and layout never need the drive. The font's `bitmap` member doesn't point at the pixels, so a game must not read a font's pixels itself. None of the published games does.
- **Cache.** Glyphs and sprite frames (4.4) share a 24 KB cache holding at most 192 pieces. The cache is in memory outside asset memory.
  - The largest glyph there can be, 255 × 255 pixels, is 8,129 bytes.
  - A full screen of 160 px text (3 lines, about 35 characters) needs about 17 KB. It is read once and then drawn from the cache.
  - A glyph not in the cache is read from the drive while the text is drawn, in the main loop. That is one read of the glyph's own bytes, at most 8 KB (to be measured on the device).
  - Text that cycles through more glyphs than the cache holds still draws correctly, with more reads.
- **Changes from a computer.** These are handled as for sounds (6.5). After a write into the asset's bytes, its CRC is checked before the next glyph is read from it. The check is done at once, in the frame that next draws a glyph the cache doesn't hold: that frame takes as long as one read of the asset.
  - If the file was changed, deleted, cut short or replaced, the font's glyphs are no longer drawn until the game is started again.
  - Its text keeps its place and width, and other text is not affected.
  - A glyph is never drawn from bytes that have not passed the check.
- The firmware's own screens use built-in fonts and never read the drive.

## 4. Sprites (SPR)

A sprite is a small picture for details: a ship, a coin, an icon. DualSlide games draw their scenes with code, and sprites are not meant for backgrounds or whole screens. So a sprite is small: at most 128 × 128 pixels a frame and at most 32 colours. It may hold up to 64 frames of the same size, for animation. There is no other size limit: a sprite is loaded whole, so it only has to fit in asset memory (section 14) with the game's other assets.

A sprite stays packed, at 2, 4 or 5 bits a pixel, and stays on the drive (4.4). `Render_DrawSprite` (section 5) expands the pixels as it draws.

### 4.1 Data: 16-byte header, the colour table, then the pixels

| Offset in data | Type | Field | Value |
|---|---|---|---|
| 0 | u16 | Width | 1 to 128 |
| 2 | u16 | Height | 1 to 128 |
| 4 | u16 | FrameCount | 1 to 64 |
| 6 | u8 | BitsPerPixel | 2 (4 slots), 4 (16 slots) or 5 (32 slots) |
| 7 | u8 | Colours | 0 = Table holds the game's own palette numbers, 1 = Table holds standard colours (0 to 17) |
| 8 | u8 | TransparentSlot | the slot drawn see-through, or 255 for none |
| 9 | u8 | Reserved | 0 |
| 10 | u16 | Reserved | 0 |
| 12 | u32 | PixelsOffset | from the start of the data: exactly 16 + Slots, so 20, 32 or 48 |
| 16 | u8[Slots] | Table | the colour of each slot; Slots = 2^BitsPerPixel |

Each pixel is a slot number, and the slot's Table entry gives its colour. The table has one entry for each slot BitsPerPixel can reach, so a sprite with fewer colours carries a shorter table.

- **Pixels.** Frame after frame. Each frame is Height rows, top row first. Each row is `RowBytes = ceil(Width × BitsPerPixel / 8)` bytes. A row is a stream of bits, lowest bit of each byte first: pixel x takes bits `x × BitsPerPixel` to `x × BitsPerPixel + BitsPerPixel − 1` of the row. At 2 and 4 bits no pixel crosses a byte, and the first pixel of a byte is in its lowest bits. At 5 bits a pixel may cross into the next byte. Its low bits are then the top bits of one byte, and its high bits the bottom bits of the next. Read a pixel as `((row[b] | row[b + 1] << 8) >> s) & (Slots − 1)`, with `b = x × BitsPerPixel / 8` and `s = x × BitsPerPixel % 8`; the second byte is only needed when `s + BitsPerPixel > 8`. Unused bits at the end of a row are 0. The pixels take exactly `FrameCount × Height × RowBytes` bytes and end exactly at the end of the data (PixelsOffset + that size = DataSize).
- **Table.** The TransparentSlot's entry is 0. With Colours = 1 every entry is below 18 (`RENDER_STANDARD_COLOUR_COUNT`). With Colours = 0 the entries are numbers in the game's palette, which has at most 224 colours (`APP_MANAGER_SPLASH_PALETTE_ENTRY_COUNT`).
- **A shared sprite (named in DEPS or carried in a bundle) must use standard colours (Colours = 1)**, because several games may use it, each with its own palette. Private sprites may use either.
- **Standard colours in a game's palette.** When the game loads, the firmware gives each slot of a standard-colour sprite the nearest colour in the game's own palette: the palette number with the least `2·ΔR² + 4·ΔG² + 3·ΔB²` from the standard colour's RGB, the lowest number on a tie. This is the rule `Render_MakeShadeTable` already uses. A game without a palette of its own uses the standard palette, so nothing changes. `dsformat.sprite_colours()` is the reference.
- The firmware refuses a sprite that breaks any rule above. It reads the pixels only within the sizes above, so it does not need to check each pixel.
- In asset memory a sprite costs only its header and colour table (PixelsOffset), rounded up to 32 bytes: 32 bytes at 2 or 4 bits a pixel, 64 at 5, however many frames it has (4.4). On the drive a 64 × 64 frame is 1,024 bytes of pixels with 4 colours, 2,048 with 16 and 2,560 with 32.

- `make_dsa.py` stores a sprite at the fewest bits its slots need (see-through counts as a slot): 2 for up to 4 slots, 4 for up to 16, 5 for up to 32.

### 4.2 Example: `format-samples/sprite-arrow.dsa`

A 5 × 4 arrow in two frames, 2 bits a pixel, standard colours: slot 0 see-through, 1 white (1), 2 blue (12), 3 dark blue (13).

```
frame 0:  . . 1 . .     frame 1:  . . 1 . .
          . 1 2 1 .               . 1 3 1 .
          1 2 2 2 1               1 3 3 3 1
          . 3 3 3 .               . 2 2 2 .
```

Its data, at file offset 320, is 36 bytes:

```
05 00 04 00 02 00 02 01 00 00 00 00 14 00 00 00    5 x 4, 2 frames, 2 bits, standard colours, slot 0 see-through, pixels at 20
00 01 0C 0D                                        Table, 4 slots: -, 1, 12, 13
10 00 64 00 A9 01 FC 00                            frame 0, 2 bytes a row
10 00 74 00 FD 01 A8 00                            frame 1
```

For example, frame 0's first row `10 00` holds the slots 0, 0, 1, 0 in the first byte (bits 0–1, 2–3, 4–5, 6–7) and slot 0 in the second.

Drawn in a game whose palette is `#000000, #F0F0F0, #2060C0, #102040, #FF0000`, the slots take the colours 0, 1, 2, 3 of that palette. `sprite-gem.dsa` is a 3 × 2 sprite at 4 bits a pixel in a game's own palette numbers 10 to 15. `bad-sprite.dsa` says three frames but holds two, and must be refused.

### 4.3 Example: `format-samples/sprite-glow.dsa`, 5 bits a pixel

A 9 × 3 sprite in two frames, in a game's own palette numbers 100 to 120 and see-through: 22 slots, so 5 bits a pixel. Frame f's pixel (x, y) is slot `(7x + 3y + 5f) mod 22`, and slot 0 is see-through. Its data, at file offset 320, is 84 bytes:

```
09 00 03 00 02 00 05 00 00 00 00 00 30 00 00 00    9 x 3, 2 frames, 5 bits, game palette, slot 0 see-through, pixels at 48
00 64 65 66 67 68 69 6A 6B 6C 6D 6E 6F 70 71 72    Table, 32 slots: -, 100, 101, ... 120, then 0
73 74 75 76 77 78 00 00 00 00 00 00 00 00 00 00
E0 B8 6A 1A 2D 0C                                  frame 0, row 0: 6 bytes a row (45 bits)
...
```

Frame 0's row 0 holds slots 0, 7, 14, 21, 6, 13, 20, 5, 12. Pixel 1 (slot 7) is bits 5 to 9: the top 3 bits of `E0` (`111`) and the lowest 2 of `B8` (`00`), so `00111` = 7. `bad-sprite-bits.dsa` says 3 bits a pixel and must be refused.

### 4.4 Sprites are drawn from the drive

- **What stays in memory.** The header and colour table. Every frame stays in the file.
- **Drawing.** `Render_DrawSprite` reads the frame it draws into the cache that fonts use (3.4), then draws it. A frame drawn again while it is still in the cache costs no read; a sprite entirely off the screen or outside the clip rectangle is never read. The largest frame, 128 × 128 at 5 bits, is 10,240 bytes, about 0.1 ms to read (to be measured on the device). Drawing more different frames in one frame than the cache holds still draws correctly, with a read for each.
- **What a game sees.** The same `Render_SpriteTypeDef` from `Assets_GetSprite`, with its sizes and colours. Its `Pixels` member doesn't point at the pixels, so a game must not read an asset sprite's pixels itself; draw it with `Render_DrawSprite`. A sprite a game makes in code is drawn from its own memory as before.
- **Changes from a computer.** As for fonts (3.4): after a write into the asset, its CRC is checked before the next frame is read; if it was changed, deleted, cut short or replaced, the sprite is no longer drawn until the game is started again.

## 5. Drawing a sprite

```
void Render_DrawSprite(Render_TargetTypeDef *Target, const Render_SpriteTypeDef *Sprite, uint16_t Frame,
                       int16_t X, int16_t Y, uint8_t Scale, uint8_t Flip);
```

- (X, Y) is the top-left corner of what is drawn, which is `Width × Scale` by `Height × Scale` pixels. Scale is any whole number from 1 to 255 (`RENDER_SPRITE_MAX_SCALE`); each sprite pixel becomes a Scale × Scale square, with sharp edges.
- Flip is `RENDER_FLIP_NONE` (0), or `RENDER_FLIP_HORIZONTAL` (1), `RENDER_FLIP_VERTICAL` (2) or both. Drawn pixel (dx, dy) shows sprite pixel `sx = dx / Scale`, `sy = dy / Scale` (whole-number division), mirrored to `Width − 1 − sx` when flipped horizontally and `Height − 1 − sy` when flipped vertically.
- The TransparentSlot is not drawn. Every other slot is drawn in its colour.
- Drawing follows the clip rectangle (`Render_SetClipRect`), like everything else. A Frame past the last, a Scale of 0, or a NULL sprite draws nothing. Any position from −32768 to 32767 is allowed; whatever falls off the screen is not drawn.
- `dsformat.draw_sprite()` is the reference, and `expected.json` gives each sample sprite drawn at several scales and flips.

The existing `Render_DrawImage` functions, for images a game builds in code, are unchanged.

## 6. Recorded sounds (PCM), type version 2

Sounds are mono. The mixer plays at 24,000 samples a second (`MIXER_SAMPLE_RATE_HZ`). A sound can be recorded at 24000, 12000 or 8000 Hz; a lower rate makes it half or a third the size, and loses the high notes. 6.4 says exactly how the mixer plays one.

### 6.1 Data, 16-byte header then the samples

| Offset in data | Type | Field | Value |
|---|---|---|---|
| 0 | u32 | SampleRate | 24000, 12000 or 8000. Any other value is refused. **12000 and 8000 are new in version 2** |
| 4 | u32 | SampleCount | at least 1 |
| 8 | u32 | SamplesOffset | from the start of the data; at least 16. A multiple of 2 for PCM16 and of 4 for ADPCM |
| 12 | u16 | Encoding | 0 = 16-bit PCM, 1 = IMA ADPCM. **New in version 2** |
| 14 | u16 | Reserved | 0 |

In type version 1, bytes 12 to 15 were one reserved u32 that was always 0, and SampleRate was always 24000. A version 1 file therefore reads as Encoding 0, and the firmware still accepts it. A version 1 file with any other rate is refused.

- **PCM16:** SampleCount i16 values follow, taking 2 × SampleCount bytes.
- **IMA ADPCM:** blocks follow, taking the number of bytes in 6.2 (about a quarter of PCM16). The mixer decodes it as it plays. Samples of either encoding take no asset memory (6.5).

### 6.2 IMA ADPCM blocks

Samples are coded in blocks of 256. Every block is 132 bytes except the last, which holds whatever samples are left.

```
Block:  i16 Predictor | u8 StepIndex (0..88) | u8 0 | codes, 4 bits per sample, two per byte (earlier sample in the low 4 bits)
Size:   (SampleCount / 256) full blocks x 132, plus, if SampleCount % 256 = R > 0, 4 + ceil(R / 2)
```

The block header is the decoder's state before the block's first sample. It is not itself a sample. When the last block has an odd number of samples, its final high 4 bits are 0.

Decoding uses the standard IMA tables (`ADPCM_STEPS` and `ADPCM_INDEX_CHANGE` in `dsformat.py`). For each 4-bit code:

```
step = STEPS[index]
diff = step >> 3
if code & 4: diff += step
if code & 2: diff += step >> 1
if code & 1: diff += step >> 2
predictor = predictor - diff if code & 8 else predictor + diff, clamped to -32768..32767
index = index + INDEX_CHANGE[code & 7], clamped to 0..88
output predictor
```

A decoder refuses the data if its size is not exactly the size given above, or if a block header has StepIndex above 88 or a non-zero fourth byte.

### 6.3 Example: `format-samples/sample-adpcm.dsa`

The source samples are `0, 1000, 2000, 1000, 0, -1000, -2000, -1000, 0` (9 samples). Its data is 25 bytes:

```
C0 5D 00 00 09 00 00 00 10 00 00 00 01 00 00 00    24000 Hz, 9 samples, at 16, ADPCM
00 00 2D 00                                         block header: predictor 0, step index 45
70 B3 CC 3A 03                                      9 codes: 0 7 3 B C C A 3 3
```

It decodes to `68, 993, 1920, 1079, 94, -1098, -1899, -880, 47`. `sample-pcm16.dsa` holds the same samples as PCM16. `bad-adpcm.dsa` has step index 89 and must be refused.

### 6.4 Playing a sound recorded below 24000 Hz

Each recorded sample lasts `step = 24000 / SampleRate` mixer samples: 1, 2 or 3. The mixer fills in between neighbouring samples in a straight line, in whole numbers. Recorded sample `s[i]` gives, for `phase` = 0 to step − 1:

```
s[i] + ((s[i+1] - s[i]) * phase) / step        division rounds towards zero, as in C
```

- After the last sample, `s[i+1]` is the first sample when the sound loops. Otherwise it is the last sample again. A sound that does not loop therefore plays `SampleCount × step` values and then stops.
- At 24000 Hz, step is 1 and the mixer plays the samples as they are.
- ADPCM is decoded first (6.2). The formula then uses the decoded values.
- The channel volume and then the master volume are applied afterwards, exactly as at 24000 Hz: `(value × volume) / 256`, also rounding towards zero.
- Looping restarts at sample 0, phase 0. Nothing in API 2.0 changes a sample sound's pitch or reads its position, so nothing else depends on the rate.

`dsformat.play_sample()` is the reference. `sample-12000.dsa`, `sample-8000.dsa` and `sample-adpcm-8000.dsa` hold the samples of 6.3 at the lower rates. `expected.json` lists what the mixer plays for each, once and looped. For example, `sample-8000.dsa` starts `0, 333, 666, 1000, 1333, 1666, 2000, 1667, 1334, 1000`. `bad-rate.dsa` says 16000 Hz and must be refused.

### 6.5 Sounds play from the drive

No sample is loaded into asset memory. The firmware plays each one from its file on the drive, a few blocks ahead of the sound.

- **Which ones.** Every sample, PCM16 or IMA ADPCM, of any length. There is no limit on how many a game has.
- **What a game sees.** The same `Mixer_SoundTypeDef` (section 13), with `Samples` NULL. `Mixer_PlaySound` plays it like any other sound, looped or not, on any channel, and two channels may play the same one. A game cannot read an asset sound's samples. A game that reads samples itself must skip a sound whose `Samples` is NULL. Sounds a game makes in code play from its own memory as before.
- **How many at once.** There are 12 streams: two for each application channel (6). Each `Mixer_PlaySound` of an asset sound takes a free stream. The stream it replaces, or one `Mixer_Stop` ended, is free again after the next audio buffer (at most 11 ms). So every channel can start a sound again in the same frame, and again in the next.
- **Starting.** The first blocks are read when the game calls `Mixer_PlaySound`, so the sound starts with the next audio buffer, as one in memory would.
- **Frame rate.** Each frame the firmware fills each stream's 4 KB buffer: 31 ADPCM blocks (7,936 samples) or 2,048 PCM16 samples. A game that keeps its frame rate is never short of sound. The longest frame that leaves no gap:

  | Rate | IMA ADPCM | PCM16 |
  |---|---|---|
  | 24000 Hz | about 330 ms | about 70 ms |
  | 12000 Hz | about 640 ms | about 150 ms |
  | 8000 Hz | about 960 ms | about 220 ms |

  A longer frame leaves a short silence, and the sound carries on where it was. A game that may run slower than about 15 frames a second should use ADPCM or a lower rate.
- **Drive reading.** ADPCM: 132 bytes per 256 samples, 12,375 B/s at 24000 Hz, 6,188 B/s at 12000 Hz and 4,125 B/s at 8000 Hz. PCM16: 48,000, 24,000 and 16,000 B/s.
- **Changes from a computer.** The drive stays writable while a game runs, so the firmware notices every write.
  - A write to the directory or the FAT that leaves the file's entry and cluster chain unchanged costs nothing. This covers what a computer writes when plugged in.
  - A write into an asset's own bytes starts a CRC check of that asset: 32 KB per frame, about 0.17 s for a 300 KB asset at 60 frames a second. Other assets in the same file (a game's private assets) are checked only if the write touched them. Meanwhile the sound plays what it had read ahead and then waits in silence.
  - If the file was changed, deleted, cut short or replaced (even by an asset of the same size), the sound stops and `Mixer_PlaySound` refuses it until the game is started again. Nothing read after a change is played before its check has passed.

## 7. Game files (`.dsg`) format 2.0

Format 2 keeps format 1's layout and changes three things:

- DEPS gains plain names.
- The new ASET chunk carries private assets.
- A bundle may follow the file (section 8).

The major version goes up so that firmware 1.1 says "needs newer firmware" rather than "damaged".

### 7.1 Header, 72 bytes

| Offset | Type | Field | Value |
|---|---|---|---|
| 0 | u8[8] | Signature | `89 44 53 47 0D 0A 1A 0A` (`\x89DSG\r\n\x1A\n`) |
| 8 | u16 | FormatMajor | **2** |
| 10 | u16 | FormatMinor | 0 |
| 12 | u32 | HeaderSize | 72 |
| 16 | u32 | FileSize | the length of the game. A bundle, if any, follows it (section 8) |
| 20 | u32 | FileCRC | CRC of bytes 24 to FileSize. **The bundle is not included** |
| 24 | u32 | Architecture | `M7HF`, 0x4648374D |
| 28 | u16 | ApiMajor | **2** |
| 30 | u16 | ApiMinor | 0 |
| 32 | version | MinimumFirmware | 1.2.0 |
| 40 | version | GameVersion | the game's own version |
| 48 | u32 | ChunkTableOffset | |
| 52 | u32 | ChunkCount | |
| 56 | u32 | MemorySize | bytes of game memory the code uses; at most 172,032 |
| 60 | u32[3] | Reserved | 0 |

Each chunk table entry is 16 bytes: {u32 Identifier, u32 Flags (bit 0 = required), u32 Offset, u32 Size}. Each chunk lies within FileSize. A reader skips chunks it does not know unless they are marked required. In that case it reports "needs newer firmware".

| Chunk | Value | Required | Change in format 2 |
|---|---|---|---|
| `INFO` | 0x4F464E49 | yes | none (240 bytes, the same as the asset Info) |
| `CODE` | 0x45444F43 | yes | none |
| `RELO` | 0x4F4C4552 | yes | none |
| `DEPS` | 0x53504544 | yes, when the game uses shared assets | new layout, 7.2 |
| `ASET` | 0x54455341 | yes, when the game has private assets | **new**, 7.3 |

The game's identifier is unchanged from format 1 and stays permanent.

### 7.2 DEPS: shared assets with plain names

```
u32 EntrySize   96. A reader accepts a larger multiple of 4 and reads the first 96 bytes of each entry
u32 Count       0 to 16
Count entries, each EntrySize bytes. The chunk size is exactly 8 + Count x EntrySize
```

| Offset in entry | Type | Field |
|---|---|---|
| 0 | char[48] | Identifier of the asset |
| 48 | u32 | Type, as in 3.3 |
| 52 | version | MinimumVersion: the asset must have the same Major and be at least this Minor.Patch |
| 60 | char[32] | Name: the asset's plain name, for messages. **New** |
| 92 | u32 | Reserved, 0 |

The firmware puts Name into messages, so a player never sees an identifier. If Name is empty, the firmware uses the identifier instead. `make_dsg.py` copies Name from the asset file.

### 7.3 ASET: private assets

ASET holds the game's own assets. They are complete `.dsa` files that only this game uses. The firmware never installs them anywhere, and they need no ASSETS folder.

```
u32 Count       1 to 64
u32 Reserved    0
Count x { u32 Offset (from the start of the chunk), u32 Size }
the .dsa files, each starting at a multiple of 4
```

Each file must be a valid `.dsa` (section 3) whose FileSize equals its Size. Each must lie inside the chunk, after the table. The identifiers of the private assets must all differ from each other and from every DEPS identifier. The firmware refuses the game as damaged otherwise.

The game finds a private asset with the same `Get…` functions it uses for shared ones.

## 8. Bundles (BNDL)

A bundle carries shared assets that the game needs, so that copying one `.dsg` onto the drive is enough. It is appended after the game. The header's FileSize and FileCRC cover only the game, so a file cut back to FileSize is the same valid game without its bundle.

```
File:   Game (FileSize bytes, header to last chunk) | Bundle (BundleSize bytes)
```

### 8.1 Trailer, at file offset FileSize

| Offset in bundle | Type | Field | Value |
|---|---|---|---|
| 0 | u32 | Magic | `BNDL`, 0x4C444E42 |
| 4 | u32 | Version | 1 |
| 8 | u32 | BundleSize | the length of the whole bundle, this header included |
| 12 | u32 | BundleCRC | CRC of bundle bytes 16 to BundleSize |
| 16 | u32 | Count | 1 to 16 |
| 20 | u32 | Reserved | 0 |
| 24 | | table | Count × { u32 Offset (from the start of the bundle), u32 Size } |
| | | files | the `.dsa` files, each starting at a multiple of 4 |

- A bundle counts only if the file's length is exactly FileSize + BundleSize and its Magic, Version, Count and Reserved fields check out. Otherwise the firmware ignores the bytes after FileSize and runs the game as usual. A half-copied file therefore loses its bundle but is never harmed by it.
- Tools write BundleCRC and check it. The firmware does not require it: it checks each bundled asset on its own (header, size and CRC), so one damaged asset is left out while the others install, and a damaged bundle never leaves its game waiting for good (section 9).
- Each bundled asset must match a DEPS entry of the same game: the same identifier and type, with a version that satisfies the entry. Bundled sprites must use standard colours. The firmware skips any asset that does not match.
- The bundle must not repeat an identifier.

`format-samples/game-bundled.dsg` is `game.dsg` (980 bytes) followed by a 744-byte bundle carrying `sprite-arrow.dsa` and `sample-adpcm.dsa`. Its first 40 bundle bytes are:

```
42 4E 44 4C 01 00 00 00 E8 02 00 00 9A 40 89 6B 02 00 00 00 00 00 00 00    BNDL, version 1, 744 bytes, CRC 6B89409A, 2 files
28 00 00 00 64 01 00 00 8C 01 00 00 59 01 00 00                            file 1 at 40, 356 bytes; file 2 at 396, 345 bytes
```

That sample game's code is a placeholder. It shows the layout only and does not run.

## 9. How the firmware installs a bundle

The firmware installs only when the computer has finished with the drive. Nobody needs to eject, unplug or restart:

- at startup;
- when the drive is ejected;
- when USB is disconnected while the DualSlide is on, running from its battery. When the DualSlide is off, unplugging it cuts its power, so the install happens at the next startup;
- with the computer still attached, once it has written nothing for 3 seconds and every `.dsg` in the root folder is whole. A `.dsg` is whole when its size is at least FileSize, the game's CRC is right, and anything after FileSize is a bundle whose size matches the rest of the file and whose every asset passes its own checks. A computer that is still copying leaves the file short, or the right size with data still to come, and fails these checks. If a `.dsg` stays incomplete, the firmware waits until the computer has written nothing for 30 seconds, treats that copy as abandoned, and installs the others. It does this only when some bundle is waiting; otherwise the drive is left alone.

If a game is running, the install waits until it closes, before the game list is shown again: the game may be reading its assets from the drive.

The firmware never changes the drive while a computer holds it. With the computer attached, it first disconnects USB, then installs, then reconnects (step 4), so the computer reads the drive afresh. On Windows the drive's window closes and the drive comes back. A Mac shows "Disk Not Ejected Properly". A computer that caches writes for longer than 3 seconds (Windows set to "Better performance", or some Mac and Linux setups) could lose writes it has not yet sent; Windows' default, quick removal, sends them straight away.

For each `.dsg` in the root folder that has a valid bundle:

Only a game whose own CRC is right is considered; a damaged game is left as it is. Each bundled asset is checked on its own (header, size and CRC). One that fails, or that the game's DEPS chunk does not name, is left out, and the others are installed as below.

1. **Room.** The firmware adds up the clusters that the assets still to be installed need (step 2), plus one spare cluster for the ASSETS folder if it does not exist. If the drive does not have that much free, it installs nothing. The bundle stays in place, and the game shows "full drive" (section 10).
2. **Each asset in turn.** The firmware skips the asset if ASSETS already holds a valid asset with the same identifier and major version, at the same or a newer version. Otherwise:
   1. It writes the asset to `ASSETS/<name>.NEW`, creating ASSETS if needed, and reads the file back to check its CRC.
   2. It deletes `ASSETS/<name>.DSA` if that file exists.
   3. It renames `<name>.NEW` to `<name>.DSA`.
   4. It deletes every other file in ASSETS that is a valid asset with the same identifier and major version and an older version, whatever its name. For example, an older `SYSTEM-FONT-16.DSA` goes once `AFCFB2E2.DSA` is in place. Files that are not valid assets are left alone, so the firmware never deletes something it cannot read.

   `<name>` is the CRC of the text `<identifier>@<major>`, written as 8 upper-case hex digits. For example, `dualslide.system.font-16@1` gives `AFCFB2E2`.

   An asset that is skipped because a copy at the same or a newer version is already there is not written again. Copies older than the bundled version are still deleted, as in step 2.4. This tidies up after power lost between steps 2.3 and 2.4. Installing therefore never leaves a second copy of an identifier and major version.
3. **Truncate.** The firmware first writes FileSize into the game's directory entry, and only then frees the clusters past FileSize. The game is now byte for byte the game without its bundle.
4. **Hand the drive back.** After an eject, or after an install with the computer attached (which disconnected USB first), the firmware reconnects USB after a brief pause, so the computer reads the directory again rather than its old copy. At startup and after an unplug no reconnect is needed, because no computer holds the drive.

If power fails, the next startup completes the work as follows:

- A `.NEW` file that is a complete, valid asset is renamed into place, and older copies are deleted as in step 2.4. A damaged one is deleted.
- Clusters that the FAT marks as used but no file reaches are freed. This tidies up after a truncation that stopped between writing the new size and freeing the clusters. The firmware does this only after it has read the whole directory tree, subfolders included, without finding anything wrong: every directory readable, every cluster chain ending properly, no cluster used twice, and every file's chain long enough for its size. If anything looks wrong, it frees nothing.
- If the FAT copies differ, because power was lost while the firmware was copying the first FAT over the others, the first is copied over them again.
- A bundle that is still there is simply installed again. Assets already installed are skipped as equal versions.

Every state on the way is a valid drive. The worst case is a bundle that stays until the computer next goes quiet, or the next eject, unplug or startup.

While a bundle waits, the game's tile shows "<game> finishes installing a few seconds after the computer stops copying."

## 10. Messages

The firmware names games and assets by their plain names (INFO Name and DEPS Name). It says what to do next.

| When | Message (title / text) |
|---|---|
| A shared asset is missing | Asset needed / "Neon Rail needs System Font 16, which isn't on this DualSlide. Copy Neon Rail onto it again from dualslide.usolder.com." |
| A shared asset is damaged or too old | Asset needed / the same text as when it is missing |
| The bundle is waiting | Almost ready / "Neon Rail finishes installing a few seconds after the computer stops copying." |
| The drive is full | Drive full / "There isn't room to finish installing Neon Rail. Delete something from the DUALSLIDE drive and it will try again." |
| A private asset is damaged | Damaged game / "Copy Neon Rail onto this DualSlide again from dualslide.usolder.com." |
| The assets need more memory than there is | Too large / as today, with the number of bytes |

## 11. Shared assets on the drive

- The firmware looks for shared assets only in the `ASSETS` folder, as `.dsa` files. It reads at most 64 of them.
- When several files hold the same identifier and major version, the firmware uses the newest valid one. If they are equal, it uses any one of them, since they should be identical. Different major versions can live side by side.
- A user can still copy a `.dsa` into ASSETS by hand, under any name. The website offers the System Font assets under readable names (section 12).

## 12. System Font assets

The fonts that games used to get from the firmware are now ordinary shared assets. They keep the same look, and they carry the full set of printable ASCII characters (32 to 126).

| Identifier | Name | Website file name | Firmware file name |
|---|---|---|---|
| `dualslide.system.font-12` | System Font 12 | `SYSTEM-FONT-12.DSA` | `A8C61A3E.DSA` |
| `dualslide.system.font-16` | System Font 16 | `SYSTEM-FONT-16.DSA` | `AFCFB2E2.DSA` |
| `dualslide.system.font-20` | System Font 20 | `SYSTEM-FONT-20.DSA` | `B9F761BE.DSA` |
| `dualslide.system.font-28` | System Font 28 | `SYSTEM-FONT-28.DSA` | `B7E43006.DSA` |
| `dualslide.system.font-36` | System Font 36 | `SYSTEM-FONT-36.DSA` | `05C67A69.DSA` |
| `dualslide.system.font-bold-12` | System Font Bold 12 | `SYSTEM-FONT-BOLD-12.DSA` | `3247C1AA.DSA` |
| `dualslide.system.font-bold-16` | System Font Bold 16 | `SYSTEM-FONT-BOLD-16.DSA` | `354E6976.DSA` |
| `dualslide.system.font-bold-20` | System Font Bold 20 | `SYSTEM-FONT-BOLD-20.DSA` | `2376BA2A.DSA` |
| `dualslide.system.font-bold-28` | System Font Bold 28 | `SYSTEM-FONT-BOLD-28.DSA` | `2D65EB92.DSA` |
| `dualslide.system.font-bold-36` | System Font Bold 36 | `SYSTEM-FONT-BOLD-36.DSA` | `9F47A1FD.DSA` |

- All of them are type FONT, version 1.0.0, minimum firmware 1.2.0.
- Author: The Open Sans Project Authors. Description: "Open Sans, SIL Open Font License 1.1".
- The firmware file name is what bundle installation writes (section 9). The website file name is what the website offers for download. Both work in ASSETS.
- The firmware's own screens use a separate, trimmed copy of these fonts that is built in. Games cannot reach it.

## 13. Game API 2.0

`GAME_API_VERSION_MAJOR` is 2 and `GAME_API_VERSION_MINOR` is 0. Firmware 1.2.0 runs only API 2 games, and every game must be rebuilt for it.

- **Removed:** `GameAPI_TypeDef.Fonts` and `GameAPI_FontsTypeDef`. A game that used `API->Fonts->SystemFont16` lists `dualslide.system.font-16` in its assets and calls `API->Assets->GetFont("dualslide.system.font-16")`. The SDK's `system_font.h`, `system_font_bold.h`, `open_sans.h` and `open_sans_bold.h` are removed.
- **Added** at the end of `GameAPI_AssetsTypeDef`:
  `const Render_SpriteTypeDef *(*GetSprite)(const char *Identifier);`
  It returns the sprite, or NULL. Its colours are already the game's palette numbers (4.1). Its frames stay on the drive (4.4).
- **Added** at the end of `GameAPI_RenderTypeDef`: `DrawSprite`, section 5.
- **Added** to `render.h`, for sprites from assets or made in code:

  ```
  typedef struct
  {
      uint16_t Width, Height, FrameCount;
      uint8_t BitsPerPixel;              /* 2, 4 or 5 */
      uint8_t TransparentSlot;           /* RENDER_SPRITE_NO_TRANSPARENT (255) for none */
      uint16_t RowBytes;                 /* ceil(Width x BitsPerPixel / 8) */
      uint16_t Reserved;
      const uint8_t *Pixels;             /* FrameCount x Height x RowBytes, as in 4.1 */
      Render_ColourIndexTypeDef Colours[32];  /* palette number of each slot; slots past 2^BitsPerPixel unused */
  } Render_SpriteTypeDef;
  ```
- **Changed:** `Mixer_SoundTypeDef` gains two members after SampleCount (and for every sample from `Assets_GetSample`, `Samples` is NULL: it plays from the drive, section 6.5):
  `uint16_t Encoding;` /* MIXER_ENCODING_PCM16 (0) or MIXER_ENCODING_IMA_ADPCM (1) */
  `uint16_t SampleRate;` /* 24000, 12000 or 8000; 0 means 24000 */
  SampleCount counts recorded samples. `Mixer_PlaySound` refuses any other rate. For ADPCM, `Samples` points to the blocks of section 6.2, not to 16-bit samples. A game that builds its own sound in code and leaves both 0 gets PCM16 at 24000 Hz, as before. A game that reads a sound's samples itself must check Encoding first.
- `Assets_GetFont` returns a `Font` as before. For a font drawn from the drive (3.4), its `bitmap` member doesn't point at the pixels; draw it with the `Render` text functions. Likewise an asset sprite's `Pixels` (4.4).
- All `Get…` functions look in the game's private assets first and then in its DEPS assets. Only assets named in one of the two can be found.

## 14. Limits

| What | Limit |
|---|---|
| Shared assets the firmware reads from ASSETS | 64 files |
| Shared assets per game (DEPS) | 16 |
| Private assets per game (ASET) | 64 |
| Assets per bundle | 16 |
| Sprite | 1 to 128 pixels on each side, 1 to 64 frames, up to 32 colours; no byte limit beyond asset memory |
| Asset memory per game | 121,152 B, see below |
| Game memory (code and data, MemorySize) | 172,032 B (168 KiB) |
| Identifier | 47 bytes |
| Name | 31 bytes |
| Sample rate | 24000, 12000 or 8000 Hz, mono; played at 24000 Hz |
| Samples, fonts and sprites on the drive | No limit beyond the asset counts; 6 sounds at once, one per channel (sections 3.4, 4.4, 6.5) |

**Asset memory.** All of a running game's assets, shared and private, share 121,152 B, as the 1.2.0 build measures it. The firmware keeps a 52-byte record for each of up to 80 loaded assets (16 shared + 64 private), in other memory. The record holds a CRC of the identifier instead of the identifier's text, so no two assets of one game may have the same identifier CRC. `make_dsg.py` checks this, and the firmware refuses such a game as damaged. Each asset uses, rounded up to a multiple of 32 bytes:

| Asset | Asset memory |
|---|---|
| Sample (PCM), either encoding | 0 |
| Font whose bitmap comes last | BitmapOffset (its header and tables) |
| Font whose bitmap is not last | DataSize |
| Sprite | PixelsOffset (16 + its colour slots): 32 bytes at 2 or 4 bits, 64 at 5 |
| Sound (SND), data (DATA) | DataSize |

Nothing needs extra room while loading. The read-ahead buffers and the glyph and frame cache live in other memory that every game shares. `dsformat.memory_cost()` gives one asset's figure and `dsformat.asset_memory()` the total.

`make_dsg.py` prints the total and refuses a game that does not fit.

## 15. Sample files

| File | Bytes | A correct reader… |
|---|---|---|
| `sprite-arrow.dsa` | 356 | gets the sprite of 4.2, and draws it as `expected.json` says |
| `sprite-gem.dsa` | 356 | gets a 3 × 2 sprite at 4 bits a pixel, and draws it as `expected.json` says |
| `sprite-glow.dsa` | 404 | gets the 5-bit sprite of 4.3, and draws it as `expected.json` says |
| `bad-sprite-bits.dsa` | 404 | refuses it: 3 bits a pixel |
| `sample-adpcm.dsa` | 345 | gets the 9 samples of 6.3 |
| `sample-pcm16.dsa` | 354 | gets `0, 1000, 2000, 1000, 0, -1000, -2000, -1000, 0` |
| `data.dsa` | 337 | gets the 17 bytes `Hello, DualSlide!` |
| `bad-sprite.dsa` | 356 | refuses it: three frames are claimed, two are there |
| `sample-12000.dsa` | 354 | gets the samples of `sample-pcm16.dsa` at 12000 Hz, and plays them as `expected.json` says (6.4) |
| `sample-8000.dsa` | 354 | the same at 8000 Hz |
| `sample-adpcm-8000.dsa` | 345 | gets the samples of 6.3 at 8000 Hz, and plays them as `expected.json` says |
| `bad-adpcm.dsa` | 345 | refuses it: step index 89 |
| `bad-rate.dsa` | 354 | refuses it: 16000 Hz is not one of the three rates |
| `game.dsg` | 980 | finds DEPS {Arrow, Wobble}, ASET {greeting}, and no bundle |
| `game-bundled.dsg` | 1,724 | finds the same game plus a bundle of `arrow` and `wobble`; after installation the file is `game.dsg` |

## 16. For the website

- **Room.** Installing needs space for the bundled `.dsg` and for the new assets at the same time, and only then gives the bundle's space back. Before copying a game, check that `free_bytes` in DSINFO.TXT is at least the peak: the bundled `.dsg`, plus every bundled asset that is not already installed at the same or a newer version, plus one cluster if there is no ASSETS folder yet. Round each file up to whole 512-byte clusters. Older copies that installation replaces are deleted only after the new copy is checked, so they don't count towards free space. After installation, the drive uses the `.dsg` without its bundle plus the new assets, minus the older copies deleted.
- Offer each game as its bundled `.dsg`. Copying that one file onto the drive installs everything the game needs, a few seconds after the copy ends, with no eject. There is nothing else to copy.
- The page can avoid the USB disconnect that installing causes: write each shared asset the game needs into `ASSETS` itself (unless an equal or newer version is there), with the firmware's name for it (section 9, step 2), then write the game's first FileSize bytes only. A game with no bundle appears about a second after the last write, and nothing is disconnected. Write the assets before the game.
- To show what a game needs, read its DEPS Names. To show what is installed, read the Info Names of the files in `ASSETS`.
- Firmware 1.1 shows "needs newer firmware" for every format 2 game. Before copying a game, check `firmware=` in DSINFO.TXT (web-integration.md, section 7), and offer the firmware update first if it is below 1.2.0.
- Replacing or deleting an asset file while a game is running stops any sound playing from it (section 6.5), and its fonts and sprites are no longer drawn (sections 3.4 and 4.4). Copy files while no game is running, or expect the game to need a restart.
- A bundled `.dsg` becomes shorter on the drive after installation. Comparing its first FileSize bytes with the download tells you whether it is the same game.
