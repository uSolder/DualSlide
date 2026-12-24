# DualSlide game SDK

Builds DualSlide games as `.dsg` game files, which players copy onto the
DUALSLIDE drive. Each game lives in its own repository beside this one.

## Writing a game

Start from the `DualSlide-GameTemplate` repository. A game uses the ordinary
DualSlide headers (`render.h`, `controls.h`, `sound.h`, `mixer.h`, `music.h`,
`save.h`, `random.h`, `assets.h` and so on) and defines an
`AppManager_AppTypeDef` with its `Init`, `Update`, `Render` and other
callbacks.

Its `CMakeLists.txt` fetches this repository at a release tag, so every game
builds against a known SDK, then names the game:

```cmake
set(DUALSLIDE_VERSION v1.2.0)

include(FetchContent)
FetchContent_Declare(DualSlide
    GIT_REPOSITORY https://github.com/uSolder/DualSlide.git
    GIT_TAG        ${DUALSLIDE_VERSION}
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  software/sdk)
FetchContent_MakeAvailable(DualSlide)

if(NOT CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE "${dualslide_SOURCE_DIR}/software/sdk/cmake/toolchain.cmake")
endif()

project(Pong LANGUAGES C)

include("${dualslide_SOURCE_DIR}/software/sdk/cmake/DualSlideGame.cmake")

dualslide_add_game(pong
    APP         Pong_App
    ID          dualslide.pong
    NAME        "Pong"
    VERSION     1.0.0
    AUTHOR      "Jack Herron"
    DESCRIPTION "Calm, modern Pong for one or two players."
    SOURCES     src/pong.c src/pong_audio.c
    INCLUDES    inc)
```

- `ID` identifies the game for good: keep it when releasing new versions.
- `VERSION` is the game's own version, shown to players. Raise it with every
  release.
- `DUALSLIDE_VERSION` is the DualSlide release the game is built for. Each
  game repository also has a `local` preset that sets
  `FETCHCONTENT_SOURCE_DIR_DUALSLIDE` to a checkout beside it, for changing
  the SDK and a game together.

## Assets

Fonts, sprites, sounds, recorded samples and data files live in asset files
(`.dsa`). Shared assets can serve many games and are installed in the
`ASSETS` folder of the DUALSLIDE drive; private assets belong to one game and
travel inside it.

```cmake
dualslide_add_game(mygame
    ...
    ASSETS         ${DUALSLIDE_SDK_DIR}/assets/SYSTEM-FONT-20.DSA
                   assets/JUMP.DSA
    PRIVATE_ASSETS assets/COURT.DSA)
```

- `ASSETS` are shared asset files. The game records each one it needs and
  carries a copy in a bundle at the end of the `.dsg`. Once the drive is
  ejected or unplugged (or at the next start), the DualSlide installs any
  bundled asset that is missing or newer than the one it has, then removes
  the bundle from the game file. An entry can
  also be `IDENTIFIER@MAJOR.MINOR.PATCH:TYPE` to need an asset without
  carrying it.
- `PRIVATE_ASSETS` stay inside the game and nothing else can see them.
- An installed asset satisfies a need when it has the same major version and
  at least that minor and patch. The launcher only starts the game when every
  asset is there and usable, and says which one is missing otherwise.

The assets are loaded with the game, and `assets.h` hands them out by
identifier: `Assets_GetFont`, `Assets_GetSprite`, `Assets_GetSound`,
`Assets_GetSample` and `Assets_GetData`. Draw a sprite with
`Render_DrawSprite(Target, Sprite, Frame, X, Y, Scale, Flip)`, at any whole
number of times its size from 1 to 255, flipped with `RENDER_FLIP_HORIZONTAL`
and `RENDER_FLIP_VERTICAL`. Drawing costs about one processor cycle or two for
every screen pixel covered, so a sprite that fills the whole screen takes
several milliseconds of a 16.7 ms frame.

### The System Font

The firmware keeps the System Font for its own screens only. A game that
wants it bundles it from `assets/`: `SYSTEM-FONT-12.DSA` to
`SYSTEM-FONT-36.DSA` and `SYSTEM-FONT-BOLD-12.DSA` to
`SYSTEM-FONT-BOLD-36.DSA`, with identifiers `dualslide.system.font-20`,
`dualslide.system.font-bold-20` and so on. They are Open Sans, under the SIL
Open Font License in `assets/SYSTEM-FONT-LICENSE.txt`. Text is UTF-8: fonts
hold printable ASCII, accented letters are drawn without their accents, and
anything else is drawn as a box.

### Making assets

Make assets with `tools/make_dsa.py` (`--help` on each command):

```sh
python tools/make_dsa.py font   --font Pixel.ttf --size 16 --out PIXEL16.DSA \
       --id dualslide.fonts.pixel-16 --name "Pixel 16" --version 1.0.0
python tools/make_dsa.py sprite --png hero.png --frame-width 16 --colours game --palette palette.json \
       --out HERO.DSA --id mygame.sprites.hero --name Hero --version 1.0.0
python tools/make_dsa.py sound  --json jump.json --out JUMP.DSA --id mygame.sounds.jump --name Jump --version 1.2.0
python tools/make_dsa.py sample --wav chime.wav --rate 12000 --adpcm \
       --out CHIME.DSA --id mygame.samples.chime --name Chime --version 1.0.0
python tools/make_dsa.py data   --file level1.bin --out LEVEL1.DSA --id mygame.levels.one --name "Level 1" --version 1.0.0
```

- Sprites hold up to 64 frames of up to 128 by 128 pixels, side by side in
  the PNG. They have up to 32 colours, one of which can be see-through, and
  are stored at 2, 4 or 5 bits a pixel, whichever their colours need. A sprite
  stays on the drive (below), so even 64 frames of 128 by 128 cost only 32 or
  64 bytes of asset memory. `--colours
  game` uses the game's own palette, given in order as a JSON list of
  `"#RRGGBB"`. `--colours standard` uses the firmware's 18 standard colours
  and is required for shared sprites; the DualSlide maps them to the nearest
  colours of the game's palette when the game starts.
- Samples play at 24000, 12000 or 8000 Hz. `--adpcm` stores them in about a
  quarter of the space. 12000 Hz suits speech and most effects, and 8000 Hz
  suits low sounds.
- Fonts and sprites from PNG need Pillow. Give an asset a short 8.3 file name
  ending in `.DSA`.

Asset memory is separate from game memory: 121,152 bytes, which every loaded
asset shares. Sounds, fonts and sprites stay on the drive and are read as they
are played or drawn, so they take little or none of it:

| Asset | Asset memory (rounded up to 32 bytes) |
|---|---|
| Sample, PCM16 or ADPCM | none |
| Font | its header and glyph tables: about 1.2 KB for the 95 ASCII characters, at any size |
| Sprite | its header and colours: 32 bytes, or 64 at 32 colours |
| Sound (`--json`), data | its whole data |

`make_dsg.py` prints the total and refuses a game whose assets don't fit. The
file layouts are in `../docs/file-formats.md`.

### Sounds

Every recorded sample plays straight from the drive. Its `Samples` is NULL,
so play it with `Mixer_PlaySound` and don't read it yourself. All six game
channels can play at once, and each can start a sound again in the same
frame.

The firmware reads ahead into a 4 KB buffer per sound, refilled every frame.
A frame slower than the buffer lasts leaves a short silence; the sound then
carries on where it was.

| Rate | Slowest frame with no gap, `--adpcm` | Without `--adpcm` (PCM16) | Drive read per second, ADPCM / PCM16 |
|---|---|---|---|
| 24000 Hz | about 330 ms | about 70 ms | 12,375 B / 48,000 B |
| 12000 Hz | about 640 ms | about 150 ms | 6,188 B / 24,000 B |
| 8000 Hz | about 960 ms | about 220 ms | 4,125 B / 16,000 B |

- A game that may drop below about 15 frames a second should use `--adpcm`
  or a lower rate.
- If someone changes or deletes the file on the drive while the game runs,
  the sound stops and won't play again until the game restarts.
- A minute of music at 12000 Hz is 371 KB of drive space as ADPCM. For long
  background music, consider notes on instruments instead (`music.h`): a
  song costs its note data plus one short recorded note per instrument,
  whatever its length, and it can be converted from a MIDI file.

### Fonts and sprites

Fonts and sprites are drawn straight from the drive. Only a font's glyph
table and metrics, and a sprite's header and colours, are in memory; each
glyph or frame is read when it is drawn, through a 24 KB cache that all of
them share.

- Use them with `Assets_GetFont`, `Assets_GetSprite`, the `Render` text
  functions and `Render_DrawSprite` as usual. `Render_TextWidth` and layout
  never touch the drive. Don't read a font's `bitmap` or an asset sprite's
  `Pixels` yourself; they don't point at the pixels.
- A glyph or frame drawn again while it is still cached costs nothing. One
  that isn't is read when it is drawn: the largest frame, 128 by 128 at 32
  colours, is 10,240 bytes. A sprite off the screen is never read.
- If someone changes or deletes the file while the game runs, its text and
  sprites are no longer drawn (text keeps its place and width) until the game
  restarts.
- A font whose bitmap is not last is loaded whole. `make_dsa.py` always puts
  it last.

## Streaming over USB

While a game runs, it can exchange messages with a computer over the USB-C
cable through `stream.h`. The website's emulator uses this to take the real
DualSlide's controls, and any app can stream its own data the same way:

```c
Stream_Open();                                   /* in Init */
if(Stream_IsHostListening())
{
    Stream_Send(0x10, &Report, sizeof(Report));  /* types 0x10..0xFF are the app's */
}
uint8_t Type; uint8_t Data[64]; uint16_t Size;
while(Stream_Receive(&Type, Data, sizeof(Data), &Size)) { /* ... */ }
Stream_Close();                                  /* in Shutdown */
```

Messages are up to 1024 bytes and arrive whole and in order. `Stream_Send`
returns false rather than wait when the computer isn't reading. The USB
protocol, for the computer's side, is in `../docs/web-integration.md`. The
`DualSlide-USBController` repository is a complete example.

## What games can include

Only the game-facing firmware headers, which the SDK copies into the game's
build folder (`DUALSLIDE_SDK_HEADERS` in `cmake/DualSlideGame.cmake`):
`render.h`, `display.h`, `audio.h`, `font.h`, `system_time.h`, `controls.h`,
`sound.h`, `mixer.h`, `music.h`, `save.h`, `random.h`, `system.h`,
`assets.h`, `stream.h` and `app_manager.h`. The rest of the firmware is
out of reach.

## How it works

| Part | Job |
| --- | --- |
| `src/dualslide_sdk.c` | The firmware functions a game calls, forwarding to the firmware through the game API (`firmware/games/game_api.h`), plus the entry point |
| `include/` | `dualslide_sdk.h`, the SDK's own declarations |
| `assets/` | The System Font as asset files, with its licence |
| `game.ld` | Links the game at address zero as one block, keeping its relocations |
| `tools/make_dsg.py` | Packs the linked game into a `.dsg` (`firmware/games/game_file.h`), with its assets and bundle |
| `tools/make_dsa.py` | Makes asset files (`firmware/games/asset_file.h`) |
| `cmake/` | `dualslide_add_game()` and the toolchain |

Games are compiled with `-mword-relocations`, so every absolute address is a
whole word the firmware can relocate; `make_dsg.py` refuses anything else.
Each game carries its own copy of the C and maths libraries.

## Limits

- Assets are handed out when the game runs, so their addresses cannot appear
  in static initialisers: call `Assets_Get...` in `Init`.
- No `malloc`, `printf` or file access: use `Render_FormatText()` for text.
