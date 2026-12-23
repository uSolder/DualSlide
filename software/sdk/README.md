# DualSlide game SDK

Builds DualSlide games as `.dsg` game files, which players copy onto the
DUALSLIDE drive. Each game lives in its own repository beside this one.

## Writing a game

Start from the `DualSlide-GameTemplate` repository. A game uses the ordinary
DualSlide headers (`render.h`, `controls.h`, `sound.h`, `mixer.h`, `music.h`,
`save.h`, `random.h`, `open_sans.h` and so on) and defines an
`AppManager_AppTypeDef` with its `Init`, `Update`, `Render` and other
callbacks.

Its `CMakeLists.txt` fetches this repository at a release tag, so every game
builds against a known SDK, then names the game:

```cmake
set(DUALSLIDE_VERSION v1.1.0)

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

Fonts, sounds, recorded samples and data files can live in asset files
(`.dsa`) of their own, shared between games, in the `ASSETS` folder of the
DUALSLIDE drive. A game names the assets it needs:

```cmake
dualslide_add_game(mygame
    ...
    ASSETS      dualslide.fonts.pixel-16@1.0.0:font
                mygame.sounds.jump@1.2.0:sound)
```

Each entry is `IDENTIFIER@MAJOR.MINOR.PATCH:TYPE`, the type being `font`,
`sound`, `sample` or `data`. An installed asset satisfies it when it has the
same major version and at least that minor and patch. The launcher only
starts the game when every asset is there and usable, and says which one is
missing otherwise. The assets are loaded with the game, and `assets.h` hands
them out by identifier (`Assets_GetFont`, `Assets_GetSound`,
`Assets_GetSample`, `Assets_GetData`).

Make assets with `tools/make_dsa.py` (`--help` on each command):

```sh
python tools/make_dsa.py font   --font Pixel.ttf --size 16 --out PIXEL16.DSA \
       --id dualslide.fonts.pixel-16 --name "Pixel 16" --version 1.0.0
python tools/make_dsa.py sound  --json jump.json --out JUMP.DSA --id mygame.sounds.jump --name Jump --version 1.2.0
python tools/make_dsa.py sample --wav chime.wav  --out CHIME.DSA --id mygame.samples.chime --name Chime --version 1.0.0
python tools/make_dsa.py data   --file level1.bin --out LEVEL1.DSA --id mygame.levels.one --name "Level 1" --version 1.0.0
```

Fonts need Pillow. Give an asset a short 8.3 file name ending in `.DSA`. The
file layout is in `firmware/games/asset_file.h`. Asset memory is separate
from game memory (about 100 KB, reported by the DualSlide over USB).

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
`assets.h`, `stream.h`, `app_manager.h`, and the SDK's `open_sans.h` and `open_sans_bold.h`. The rest
of the firmware is out of reach.

## How it works

| Part | Job |
| --- | --- |
| `src/dualslide_sdk.c` | The firmware functions a game calls, forwarding to the firmware through the game API (`firmware/games/game_api.h`), plus the entry point |
| `include/` | Font headers that point at the firmware's fonts |
| `game.ld` | Links the game at address zero as one block, keeping its relocations |
| `tools/make_dsg.py` | Packs the linked game into a `.dsg` (`firmware/games/game_file.h`), with the assets it needs |
| `tools/make_dsa.py` | Makes asset files (`firmware/games/asset_file.h`) |
| `cmake/` | `dualslide_add_game()` and the toolchain |

Games are compiled with `-mword-relocations`, so every absolute address is a
whole word the firmware can relocate; `make_dsg.py` refuses anything else.
Each game carries its own copy of the C and maths libraries.

## Limits

- Fonts are reached through the API, so `&OpenSans20` and friends cannot
  appear in static initialisers.
- No `malloc`, `printf` or file access: use `Render_FormatText()` for text.
