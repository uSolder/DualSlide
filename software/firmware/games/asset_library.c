/**
 * @file asset_library.c
 * @brief The assets installed in the ASSETS folder, and those loaded for the
 *        game in asset memory.
 *
 * A game's assets are its shared ones, named in its DEPS chunk and found in
 * the ASSETS folder, and its private ones, inside its own file (the ASET
 * chunk). Each asset's data is read into asset memory as it is in the file,
 * checked, and wrapped in the firmware structure games expect (a Font,
 * Sound_TypeDef, Mixer_SoundTypeDef or Render_ImageTypeDef) whose pointers
 * lead into it. Images are unpacked: an RLE image's packed pixels are read
 * into the free end of asset memory and unpacked into place.
 *
 * Loaded assets are found by the CRC-32 of their identifier, so each takes a
 * small record; a game whose assets share an identifier CRC is refused.
 */

#include "asset_library.h"

#include "assets.h"
#include "asset_watch.h"
#include "clip_stream.h"
#include "draw_stream.h"
#include "render.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* Private configuration                                                      */
/* -------------------------------------------------------------------------- */

/* Each asset's data starts on a multiple of this many bytes in asset memory. */
#define ASSET_LIBRARY_ALIGNMENT             (32U)

/* Bytes read at a time while checking a CRC, and the start of an asset file. */
#define ASSET_LIBRARY_BUFFER_SIZE           (ASSET_FILE_SUMMARY_BYTES)

#define ASSET_LIBRARY_BYTES_PER_KILOBYTE    (1024U)

/* Most assets one game loads: its shared and its private ones. */
#define ASSET_LIBRARY_MAX_LOADED            (GAME_FILE_MAX_DEPENDENCIES + GAME_FILE_MAX_PRIVATE_ASSETS)

/* Bytes of an asset file a CRC covers: those after FileCRC. */
#define ASSET_LIBRARY_CRC_START             (offsetof(AssetFile_HeaderTypeDef, FileCRC) + sizeof(uint32_t))

/* Tables only the processor uses, kept out of the DTCM so asset memory has it all. */
#define ASSET_LIBRARY_TABLE                 __attribute__((section(".ahb_sram")))

/* -------------------------------------------------------------------------- */
/* Private types                                                              */
/* -------------------------------------------------------------------------- */

/* One of the game's assets, found and checked, ready to load. */
typedef struct
{
    FAT_FileTypeDef File;                   /* The asset file, or for a private asset the game file */
    uint32_t Base;                          /* Where the asset file starts in File */
    uint32_t Size;                          /* The asset file's size */
    uint32_t Type;
    uint16_t TypeVersion;
    bool CheckCrc;                          /* A private asset's bytes are covered by the game's CRC */
    uint32_t FileCRC;
    uint32_t DataOffset;
    uint32_t DataSize;
    uint32_t LoadedSize;                    /* Bytes in asset memory */
    uint32_t PackedSize;                    /* Always 0: nothing needs extra room while loading */
    uint32_t IdentifierCrc;
    bool Stream;                            /* A sample played from the drive (clip_stream.h), or a font or
                                               sprite drawn from it (draw_stream.h) */
    bool InAssetsFolder;                    /* A shared asset, in ASSETS */
} AssetLibrary_CandidateTypeDef;

/* An asset loaded for the game in asset memory. */
typedef struct
{
    uint32_t IdentifierCrc;
    uint32_t Type;
    const uint8_t *Data;
    uint32_t Size;

    union
    {
        Font Font;
        Sound_TypeDef Sound;
        Mixer_SoundTypeDef Sample;
        Render_SpriteTypeDef Sprite;
    } Object;
} AssetLibrary_LoadedTypeDef;

/* -------------------------------------------------------------------------- */
/* Private data                                                               */
/* -------------------------------------------------------------------------- */

extern uint8_t __asset_memory_start__[];
extern uint8_t __asset_memory_end__[];

static AssetLibrary_AssetTypeDef AssetLibrary_Assets[ASSET_LIBRARY_MAX_ASSETS] ASSET_LIBRARY_TABLE;
static AssetLibrary_CandidateTypeDef AssetLibrary_Candidates[ASSET_LIBRARY_MAX_LOADED] ASSET_LIBRARY_TABLE;
static AssetLibrary_LoadedTypeDef AssetLibrary_Loaded[ASSET_LIBRARY_MAX_LOADED] ASSET_LIBRARY_TABLE;
static uint8_t AssetLibrary_Buffer[ASSET_LIBRARY_BUFFER_SIZE] ASSET_LIBRARY_TABLE __attribute__((aligned(4)));

static uint16_t AssetLibrary_Count;
static uint16_t AssetLibrary_CandidateCount;
static uint16_t AssetLibrary_LoadedCount;

/* -------------------------------------------------------------------------- */
/* Private functions                                                          */
/* -------------------------------------------------------------------------- */

static uint32_t AssetLibrary_Align(uint32_t Value)
{
    return (Value + ASSET_LIBRARY_ALIGNMENT - 1U) & ~(ASSET_LIBRARY_ALIGNMENT - 1U);
}

static bool AssetLibrary_Fits(uint32_t Offset, uint32_t Size, uint32_t Limit)
{
    return (Offset <= Limit) && (Size <= (Limit - Offset));
}

static bool AssetLibrary_IsAssetFileName(const char *Name)
{
    const char *Dot = strrchr(Name, '.');

    return (Dot != NULL) && (strcmp(Dot + 1, ASSET_FILE_EXTENSION) == 0);
}

static uint32_t AssetLibrary_IdentifierCrc(const char *Identifier)
{
    uint32_t Length = 0U;

    while((Length < (GAME_FILE_IDENTIFIER_SIZE - 1U)) && (Identifier[Length] != '\0'))
    {
        Length++;
    }

    return ~GameFile_UpdateCrc(GAME_FILE_CRC_START, Identifier, Length);
}

/* Negative, zero or positive as First is older than, the same as or newer than Second. */
static int AssetLibrary_CompareVersions(const AssetFile_VersionTypeDef *First, const AssetFile_VersionTypeDef *Second)
{
    if(First->Major != Second->Major)
    {
        return (First->Major < Second->Major) ? -1 : 1;
    }

    if(First->Minor != Second->Minor)
    {
        return (First->Minor < Second->Minor) ? -1 : 1;
    }

    return (First->Patch < Second->Patch) ? -1 : ((First->Patch > Second->Patch) ? 1 : 0);
}

/* Adds an asset, or replaces an older copy of it (same identifier and major version). */
static void AssetLibrary_Add(const AssetLibrary_AssetTypeDef *Asset)
{
    uint16_t Index;

    for(Index = 0U; Index < AssetLibrary_Count; Index++)
    {
        AssetLibrary_AssetTypeDef *Existing = &AssetLibrary_Assets[Index];

        if((strcmp(Existing->Identifier, Asset->Identifier) == 0) && (Existing->Version.Major == Asset->Version.Major))
        {
            const bool CandidateUsable = Asset->Result == ASSET_FILE_OK;

            if((CandidateUsable != (Existing->Result == ASSET_FILE_OK)) ? CandidateUsable :
               (AssetLibrary_CompareVersions(&Asset->Version, &Existing->Version) > 0))
            {
                *Existing = *Asset;
            }

            return;
        }
    }

    if(AssetLibrary_Count < ASSET_LIBRARY_MAX_ASSETS)
    {
        AssetLibrary_Assets[AssetLibrary_Count++] = *Asset;
    }
}

/*
 * The installed asset that satisfies Dependency, or failing that the closest
 * one that would if it were usable, or NULL when there is none.
 */
static const AssetLibrary_AssetTypeDef *AssetLibrary_Find(const GameFile_DependencyTypeDef *Dependency)
{
    const AssetLibrary_AssetTypeDef *Unusable = NULL;
    uint16_t Index;

    for(Index = 0U; Index < AssetLibrary_Count; Index++)
    {
        const AssetLibrary_AssetTypeDef *Asset = &AssetLibrary_Assets[Index];

        if((strncmp(Asset->Identifier, Dependency->Identifier, sizeof(Asset->Identifier)) != 0) ||
           (Asset->Type != Dependency->Type) ||
           !AssetFile_IsVersionCompatible(&Asset->Version, &Dependency->MinimumVersion))
        {
            continue;
        }

        if(Asset->Result == ASSET_FILE_OK)
        {
            return Asset;
        }

        Unusable = Asset;
    }

    return Unusable;
}

static void AssetLibrary_SetProblem(AssetLibrary_ProblemTypeDef *Problem, AssetLibrary_ResultTypeDef Result,
                                    const GameFile_DependencyTypeDef *Dependency, bool Private, uint32_t MemoryNeeded)
{
    if(Problem == NULL)
    {
        return;
    }

    memset(Problem, 0, sizeof(*Problem));
    Problem->Result = Result;
    Problem->Private = Private;
    Problem->MemoryNeeded = MemoryNeeded;

    if(Dependency != NULL)
    {
        Problem->Dependency = *Dependency;
        Problem->Dependency.Identifier[sizeof(Problem->Dependency.Identifier) - 1U] = '\0';
        Problem->Dependency.Name[sizeof(Problem->Dependency.Name) - 1U] = '\0';
    }
}

static bool AssetLibrary_CheckCrc(const AssetLibrary_CandidateTypeDef *Asset)
{
    uint32_t Offset = Asset->Base + ASSET_LIBRARY_CRC_START;
    const uint32_t End = Asset->Base + Asset->Size;
    uint32_t State = GAME_FILE_CRC_START;

    while(Offset < End)
    {
        uint32_t Count = End - Offset;

        Count = (Count > sizeof(AssetLibrary_Buffer)) ? sizeof(AssetLibrary_Buffer) : Count;

        if(!FAT_Read(&Asset->File, Offset, AssetLibrary_Buffer, Count))
        {
            return false;
        }

        State = GameFile_UpdateCrc(State, AssetLibrary_Buffer, Count);
        Offset += Count;
    }

    return ~State == Asset->FileCRC;
}

/*
 * The bytes an asset needs in asset memory, and for an RLE image the packed
 * bytes that need room while it loads. Reads an image's header.
 */
static bool AssetLibrary_MeasureData(const FAT_FileTypeDef *File, uint32_t Base, uint32_t Type, uint32_t DataOffset, uint32_t DataSize,
                                     uint32_t *LoadedSize, uint32_t *PackedSize)
{
    /* Every type, sprites included, stays as stored. */
    (void)File;
    (void)Base;
    (void)Type;
    (void)DataOffset;
    *LoadedSize = DataSize;
    *PackedSize = 0U;
    return true;
}

/* Wraps loaded data in the structure games use. The data has been checked. */
static void AssetLibrary_MakeObject(AssetLibrary_LoadedTypeDef *Loaded)
{
    const uint8_t *Data = Loaded->Data;

    switch(Loaded->Type)
    {
        case ASSET_FILE_TYPE_FONT:
        {
            AssetFile_FontTypeDef Header;

            memcpy(&Header, Data, sizeof(Header));
            Loaded->Object.Font = (Font)
            {
                .bitmap = &Data[Header.BitmapOffset],
                .glyphs = (const FontGlyph *)(const void *)&Data[Header.GlyphsOffset],
                .glyphCodepoints = (Header.CodepointsOffset != 0U) ? (const uint32_t *)(const void *)&Data[Header.CodepointsOffset] : NULL,
                .firstCodepoint = Header.FirstCodepoint,
                .glyphCount = Header.GlyphCount,
                .nominalSize = Header.NominalSize,
                .lineHeight = Header.LineHeight,
                .ascent = Header.Ascent,
                .descent = Header.Descent
            };
            break;
        }

        case ASSET_FILE_TYPE_SOUND:
        {
            AssetFile_SoundTypeDef Header;

            memcpy(&Header, Data, sizeof(Header));
            Loaded->Object.Sound = (Sound_TypeDef)
            {
                .Layers = (const Sound_LayerTypeDef *)(const void *)&Data[Header.LayersOffset],
                .LayerCount = (uint8_t)Header.LayerCount,
                .Volume = Header.Volume,
                .Loop = Header.Loop != 0U,
                .RepeatSeconds = Header.RepeatSeconds,
                .RepeatCount = Header.RepeatCount,
                .RandomPitch = Header.RandomPitch,
                .RandomVolume = Header.RandomVolume,
                .Single = Header.Single != 0U
            };
            break;
        }

        case ASSET_FILE_TYPE_SPRITE:
        {
            AssetFile_SpriteTypeDef Header;

            /* Checked already; this reads the table, whose length depends on the bits. */
            (void)AssetFile_ReadSpriteHeader(Data, Loaded->Size, &Header);
            Loaded->Object.Sprite = (Render_SpriteTypeDef)
            {
                .Width = Header.Width,
                .Height = Header.Height,
                .FrameCount = Header.FrameCount,
                .BitsPerPixel = Header.BitsPerPixel,
                .TransparentSlot = Header.TransparentSlot,
                .RowBytes = (uint16_t)((((uint32_t)Header.Width * Header.BitsPerPixel) + 7U) / 8U),
                .Pixels = &Data[Header.PixelsOffset]
            };
            /* Standard colours are standard palette numbers until AssetLibrary_MatchColours(). */
            memcpy(Loaded->Object.Sprite.Colours, Header.Table, sizeof(Header.Table));
            break;
        }

        case ASSET_FILE_TYPE_SAMPLE:
        {
            AssetFile_SampleTypeDef Header;

            memcpy(&Header, Data, sizeof(Header));
            Loaded->Object.Sample = (Mixer_SoundTypeDef)
            {
                .Samples = (const Audio_SampleTypeDef *)(const void *)&Data[Header.SamplesOffset],
                .SampleCount = Header.SampleCount,
                .Encoding = Header.Encoding,
                .SampleRate = (uint16_t)Header.SampleRate
            };
            break;
        }

        default:
            break;
    }
}

static const AssetLibrary_LoadedTypeDef *AssetLibrary_GetLoaded(const char *Identifier, uint32_t Type)
{
    uint32_t Crc;
    uint16_t Index;

    if(Identifier == NULL)
    {
        return NULL;
    }

    Crc = AssetLibrary_IdentifierCrc(Identifier);

    for(Index = 0U; Index < AssetLibrary_LoadedCount; Index++)
    {
        const AssetLibrary_LoadedTypeDef *Loaded = &AssetLibrary_Loaded[Index];

        if((Loaded->Type == Type) && (Loaded->IdentifierCrc == Crc))
        {
            return Loaded;
        }
    }

    return NULL;
}

/* Adds a shared asset to the candidates. */
static void AssetLibrary_AddShared(const AssetLibrary_AssetTypeDef *Asset)
{
    AssetLibrary_CandidateTypeDef *Candidate = &AssetLibrary_Candidates[AssetLibrary_CandidateCount++];

    Candidate->File = Asset->File;
    Candidate->Base = 0U;
    Candidate->Size = Asset->File.Size;
    Candidate->Type = Asset->Type;
    Candidate->TypeVersion = Asset->TypeVersion;
    Candidate->CheckCrc = true;
    Candidate->FileCRC = Asset->FileCRC;
    Candidate->DataOffset = Asset->DataOffset;
    Candidate->DataSize = Asset->DataSize;
    Candidate->LoadedSize = Asset->LoadedSize;
    Candidate->PackedSize = Asset->PackedSize;
    Candidate->IdentifierCrc = AssetLibrary_IdentifierCrc(Asset->Identifier);
    Candidate->Stream = false;
    Candidate->InAssetsFolder = true;
}

/* Reads and adds a private asset to the candidates. */
static AssetLibrary_ResultTypeDef AssetLibrary_AddPrivate(const AssetLibrary_PrivateTypeDef *Private, uint32_t Index)
{
    AssetLibrary_CandidateTypeDef *Candidate = &AssetLibrary_Candidates[AssetLibrary_CandidateCount];
    const GameFile_FileEntryTypeDef *Entry = &Private->Entries[Index];
    const uint32_t TableEnd = sizeof(GameFile_AssetsTypeDef) + (Private->Count * sizeof(GameFile_FileEntryTypeDef));
    AssetFile_SummaryTypeDef Summary;
    AssetFile_ResultTypeDef Result;
    uint32_t Count;

    if((Entry->Offset < TableEnd) || !AssetLibrary_Fits(Entry->Offset, Entry->Size, Private->ChunkSize) ||
       (Entry->Size < sizeof(AssetFile_HeaderTypeDef)))
    {
        return ASSET_LIBRARY_DAMAGED;
    }

    Candidate->File = *Private->File;
    Candidate->Base = Private->ChunkOffset + Entry->Offset;
    Candidate->Size = Entry->Size;
    Count = (Entry->Size < sizeof(AssetLibrary_Buffer)) ? Entry->Size : sizeof(AssetLibrary_Buffer);

    if(!FAT_Read(Private->File, Candidate->Base, AssetLibrary_Buffer, Count))
    {
        return ASSET_LIBRARY_DAMAGED;
    }

    Result = AssetFile_ReadSummary(AssetLibrary_Buffer, Count, &Summary);

    if(Result == ASSET_FILE_NEEDS_NEWER_FIRMWARE)
    {
        return ASSET_LIBRARY_NEEDS_NEWER_FIRMWARE;
    }

    if((Result != ASSET_FILE_OK) || (Summary.Header.FileSize != Entry->Size))
    {
        return ASSET_LIBRARY_DAMAGED;
    }

    Candidate->Type = Summary.Header.Type;
    Candidate->TypeVersion = Summary.Header.TypeVersion;
    Candidate->CheckCrc = false;
    Candidate->Stream = false;
    Candidate->InAssetsFolder = false;
    Candidate->FileCRC = Summary.Header.FileCRC;
    Candidate->DataOffset = Summary.Header.DataOffset;
    Candidate->DataSize = Summary.Header.DataSize;
    Candidate->IdentifierCrc = AssetLibrary_IdentifierCrc(Summary.Info.Identifier);

    if(!AssetLibrary_MeasureData(&Candidate->File, Candidate->Base, Candidate->Type, Candidate->DataOffset, Candidate->DataSize,
                                 &Candidate->LoadedSize, &Candidate->PackedSize))
    {
        return ASSET_LIBRARY_DAMAGED;
    }

    AssetLibrary_CandidateCount++;
    return ASSET_LIBRARY_OK;
}

/*
 * What stays on the drive instead of asset memory: every sample, which then
 * takes no asset memory; every font whose bitmap comes last, of which only
 * the header and tables (the data before the bitmap) take asset memory; and
 * every sprite, of which only the header and colour table do.
 */
static void AssetLibrary_ChooseStreams(void)
{
    for(uint32_t Index = 0U; Index < AssetLibrary_CandidateCount; Index++)
    {
        AssetLibrary_CandidateTypeDef *Candidate = &AssetLibrary_Candidates[Index];
        const uint32_t DataStart = Candidate->Base + Candidate->DataOffset;

        switch(Candidate->Type)
        {
            case ASSET_FILE_TYPE_SAMPLE:
            {
                AssetFile_SampleTypeDef Sample;

                if((Candidate->DataSize >= sizeof(Sample)) && FAT_Read(&Candidate->File, DataStart, &Sample, sizeof(Sample)) &&
                   ((Sample.Encoding == MIXER_ENCODING_IMA_ADPCM) || (Sample.Encoding == MIXER_ENCODING_PCM16)))
                {
                    Candidate->Stream = true;
                    Candidate->LoadedSize = 0U;
                }

                break;
            }

            case ASSET_FILE_TYPE_FONT:
            {
                AssetFile_FontTypeDef Header;

                /* Only the bitmap stays on the drive, so it must come last, after the header and tables. */
                if((Candidate->DataSize >= sizeof(Header)) && FAT_Read(&Candidate->File, DataStart, &Header, sizeof(Header)) &&
                   (Header.BitmapOffset >= sizeof(Header)) && (Header.BitmapOffset <= Candidate->DataSize) &&
                   (Header.BitmapSize == (Candidate->DataSize - Header.BitmapOffset)))
                {
                    Candidate->Stream = true;
                    Candidate->LoadedSize = Header.BitmapOffset;
                }

                break;
            }

            case ASSET_FILE_TYPE_SPRITE:
            {
                AssetFile_SpriteTypeDef Header;

                if((Candidate->DataSize >= ASSET_FILE_SPRITE_HEADER_SIZE) &&
                   FAT_Read(&Candidate->File, DataStart, &Header, ASSET_FILE_SPRITE_HEADER_SIZE) &&
                   (Header.PixelsOffset >= ASSET_FILE_SPRITE_HEADER_SIZE) && (Header.PixelsOffset <= Candidate->DataSize))
                {
                    Candidate->Stream = true;
                    Candidate->LoadedSize = Header.PixelsOffset;
                }

                break;
            }

            default:
                break;
        }
    }
}

/* Registers a streamed sample: its header is checked like one in memory, its samples as it plays. */
static bool AssetLibrary_LoadStream(const AssetLibrary_CandidateTypeDef *Candidate, AssetLibrary_LoadedTypeDef *Loaded)
{
    ClipStream_SourceTypeDef Source;
    AssetFile_SampleTypeDef Sample;
    const uint32_t DataStart = Candidate->Base + Candidate->DataOffset;

    if(!FAT_Read(&Candidate->File, DataStart, &Sample, sizeof(Sample)) ||
       !AssetFile_CheckSampleHeader(Candidate->TypeVersion, &Sample, Candidate->DataSize) ||
       ((Sample.Encoding != MIXER_ENCODING_IMA_ADPCM) && (Sample.Encoding != MIXER_ENCODING_PCM16)))
    {
        return false;
    }

    Loaded->Data = NULL;
    Loaded->Size = 0U;
    Loaded->Object.Sample = (Mixer_SoundTypeDef)
    {
        .Samples = NULL,
        .SampleCount = Sample.SampleCount,
        .Encoding = (uint16_t)Sample.Encoding,
        .SampleRate = (uint16_t)Sample.SampleRate
    };

    Source.File = Candidate->File;
    Source.InAssetsFolder = Candidate->InAssetsFolder;
    Source.Base = Candidate->Base;
    Source.AssetSize = Candidate->Size;
    Source.FileCRC = Candidate->FileCRC;
    Source.SamplesStart = DataStart + Sample.SamplesOffset;
    Source.SampleCount = Sample.SampleCount;
    Source.Encoding = (uint16_t)Sample.Encoding;

    return ClipStream_AddClip(&Loaded->Object.Sample, &Source);
}

/* Where a streamed font's bitmap or sprite's frames are: Size bytes from Start in the candidate's file. */
static void AssetLibrary_DrawSource(const AssetLibrary_CandidateTypeDef *Candidate, uint32_t Start, uint32_t Size, DrawStream_SourceTypeDef *Source)
{
    Source->Watched.File = Candidate->File;
    Source->Watched.InAssetsFolder = Candidate->InAssetsFolder;
    Source->Watched.Base = Candidate->Base;
    Source->Watched.AssetSize = Candidate->Size;
    Source->Watched.FileCRC = Candidate->FileCRC;
    Source->Start = Start;
    Source->Size = Size;
}

/* Loads a streamed font's header and tables, and registers its bitmap with draw_stream.h. */
static bool AssetLibrary_LoadStreamedFont(const AssetLibrary_CandidateTypeDef *Candidate, AssetLibrary_LoadedTypeDef *Loaded)
{
    DrawStream_SourceTypeDef Source;
    uint8_t *Data = (uint8_t *)Loaded->Data;
    const uint32_t DataStart = Candidate->Base + Candidate->DataOffset;
    AssetFile_FontTypeDef Header;

    if(!FAT_Read(&Candidate->File, DataStart, Data, Candidate->LoadedSize) ||
       !AssetFile_CheckFontTables(Data, Candidate->LoadedSize, Candidate->DataSize))
    {
        return false;
    }

    memcpy(&Header, Data, sizeof(Header));

    if((Header.BitmapOffset != Candidate->LoadedSize) || (Header.BitmapSize != (Candidate->DataSize - Candidate->LoadedSize)))
    {
        return false;
    }

    AssetLibrary_MakeObject(Loaded);
    Loaded->Object.Font.bitmap = DrawStream_NoData();
    AssetLibrary_DrawSource(Candidate, DataStart + Header.BitmapOffset, Header.BitmapSize, &Source);

    return DrawStream_AddFont(&Loaded->Object.Font, &Source);
}

/*
 * Loads a streamed sprite's header and colour table, and registers its frames
 * with draw_stream.h. Loaded->Size is the whole data's size, as
 * AssetFile_ReadSpriteHeader() needs it; only the header and table are in
 * memory.
 */
static bool AssetLibrary_LoadStreamedSprite(const AssetLibrary_CandidateTypeDef *Candidate, AssetLibrary_LoadedTypeDef *Loaded)
{
    DrawStream_SourceTypeDef Source;
    uint8_t *Data = (uint8_t *)Loaded->Data;
    const uint32_t DataStart = Candidate->Base + Candidate->DataOffset;
    AssetFile_SpriteTypeDef Header;

    /* Checks the header and table, and that the frames fill the rest of the data exactly. */
    if(!FAT_Read(&Candidate->File, DataStart, Data, Candidate->LoadedSize) ||
       !AssetFile_ReadSpriteHeader(Data, Candidate->DataSize, &Header) || (Header.PixelsOffset != Candidate->LoadedSize))
    {
        return false;
    }

    Loaded->Size = Candidate->DataSize;
    AssetLibrary_MakeObject(Loaded);
    Loaded->Object.Sprite.Pixels = DrawStream_NoData();
    AssetLibrary_DrawSource(Candidate, DataStart + Header.PixelsOffset, Candidate->DataSize - Header.PixelsOffset, &Source);

    return DrawStream_AddSprite(&Loaded->Object.Sprite, &Source);
}

/* Loads one checked candidate into asset memory at Used, as the next loaded asset. */
static bool AssetLibrary_LoadOne(const AssetLibrary_CandidateTypeDef *Candidate, uint32_t Used)
{
    uint8_t *Memory = __asset_memory_start__;
    const uint32_t MemorySize = AssetLibrary_GetMemorySize();
    AssetLibrary_LoadedTypeDef *Loaded = &AssetLibrary_Loaded[AssetLibrary_LoadedCount];
    const uint32_t DataStart = Candidate->Base + Candidate->DataOffset;

    if((Candidate->CheckCrc && !AssetLibrary_CheckCrc(Candidate)) ||
       !AssetLibrary_Fits(Used, Candidate->LoadedSize, MemorySize))
    {
        return false;
    }

    memset(Loaded, 0, sizeof(*Loaded));
    Loaded->IdentifierCrc = Candidate->IdentifierCrc;
    Loaded->Type = Candidate->Type;
    Loaded->Data = &Memory[Used];
    Loaded->Size = Candidate->LoadedSize;

    if(Candidate->Stream && (Candidate->Type == ASSET_FILE_TYPE_FONT))
    {
        if(!AssetLibrary_LoadStreamedFont(Candidate, Loaded))
        {
            return false;
        }
    }
    else if(Candidate->Stream && (Candidate->Type == ASSET_FILE_TYPE_SPRITE))
    {
        if(!AssetLibrary_LoadStreamedSprite(Candidate, Loaded))
        {
            return false;
        }
    }
    else if(Candidate->Stream)
    {
        if(!AssetLibrary_LoadStream(Candidate, Loaded))
        {
            return false;
        }
    }
    else
    {
        if(!FAT_Read(&Candidate->File, DataStart, &Memory[Used], Candidate->DataSize) ||
           !AssetFile_CheckData(Candidate->Type, Candidate->TypeVersion, &Memory[Used], Candidate->DataSize))
        {
            return false;
        }

        AssetLibrary_MakeObject(Loaded);
    }

    AssetLibrary_LoadedCount++;
    return true;
}

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

uint16_t AssetLibrary_Scan(void)
{
    FAT_DirectoryTypeDef Folder;
    AssetLibrary_AssetTypeDef Asset;
    AssetFile_SummaryTypeDef Summary;
    uint32_t Position = 0U;

    AssetLibrary_Unload();
    AssetLibrary_Count = 0U;

    if(!FAT_OpenDirectory(ASSET_FILE_FOLDER, &Folder))
    {
        return 0U;
    }

    memset(&Asset, 0, sizeof(Asset));

    while(FAT_NextFileIn(&Folder, &Position, &Asset.File))
    {
        uint32_t Size = (Asset.File.Size < sizeof(AssetLibrary_Buffer)) ? Asset.File.Size : sizeof(AssetLibrary_Buffer);

        /* Hidden files include the "._" copies macOS leaves beside each file. */
        if(((Asset.File.Attributes & (FAT_READER_ATTRIBUTE_HIDDEN | FAT_READER_ATTRIBUTE_SYSTEM)) != 0U) ||
           !AssetLibrary_IsAssetFileName(Asset.File.Name) || !FAT_Read(&Asset.File, 0U, AssetLibrary_Buffer, Size))
        {
            continue;
        }

        Asset.Result = AssetFile_ReadSummary(AssetLibrary_Buffer, Size, &Summary);

        /* Without an identifier, no game could ask for it. */
        if((Asset.Result == ASSET_FILE_NOT_AN_ASSET) || (Summary.Info.Identifier[0] == '\0'))
        {
            continue;
        }

        (void)strncpy(Asset.Identifier, Summary.Info.Identifier, sizeof(Asset.Identifier) - 1U);
        Asset.Identifier[sizeof(Asset.Identifier) - 1U] = '\0';
        Asset.Type = Summary.Header.Type;
        Asset.TypeVersion = Summary.Header.TypeVersion;
        Asset.Version = Summary.Header.AssetVersion;
        Asset.FileCRC = Summary.Header.FileCRC;
        Asset.DataOffset = Summary.Header.DataOffset;
        Asset.DataSize = Summary.Header.DataSize;

        if((Asset.Result == ASSET_FILE_OK) &&
           ((Summary.Header.FileSize != Asset.File.Size) ||
            !AssetLibrary_MeasureData(&Asset.File, 0U, Asset.Type, Asset.DataOffset, Asset.DataSize, &Asset.LoadedSize, &Asset.PackedSize)))
        {
            Asset.Result = ASSET_FILE_DAMAGED;
        }

        AssetLibrary_Add(&Asset);
    }

    return AssetLibrary_Count;
}

uint16_t AssetLibrary_GetCount(void)
{
    return AssetLibrary_Count;
}

const AssetLibrary_AssetTypeDef *AssetLibrary_GetAsset(uint16_t Index)
{
    return (Index < AssetLibrary_Count) ? &AssetLibrary_Assets[Index] : NULL;
}

uint32_t AssetLibrary_GetMemorySize(void)
{
    return (uint32_t)(__asset_memory_end__ - __asset_memory_start__);
}

bool AssetLibrary_Check(const GameFile_DependencyTypeDef *Dependencies, uint32_t Count, const AssetLibrary_PrivateTypeDef *Private,
                        AssetLibrary_ProblemTypeDef *Problem)
{
    const uint32_t PrivateCount = (Private != NULL) ? Private->Count : 0U;
    uint32_t MemoryNeeded = 0U;
    uint32_t LargestPacked = 0U;
    uint32_t Index;

    AssetLibrary_SetProblem(Problem, ASSET_LIBRARY_OK, NULL, false, 0U);
    AssetLibrary_CandidateCount = 0U;

    if((Count > GAME_FILE_MAX_DEPENDENCIES) || (PrivateCount > GAME_FILE_MAX_PRIVATE_ASSETS))
    {
        AssetLibrary_SetProblem(Problem, ASSET_LIBRARY_DAMAGED, NULL, true, 0U);
        return false;
    }

    for(Index = 0U; Index < Count; Index++)
    {
        const AssetLibrary_AssetTypeDef *Asset = AssetLibrary_Find(&Dependencies[Index]);

        if(Asset == NULL)
        {
            AssetLibrary_SetProblem(Problem, ASSET_LIBRARY_MISSING, &Dependencies[Index], false, 0U);
            return false;
        }

        if(Asset->Result != ASSET_FILE_OK)
        {
            AssetLibrary_SetProblem(Problem, (Asset->Result == ASSET_FILE_NEEDS_NEWER_FIRMWARE) ? ASSET_LIBRARY_NEEDS_NEWER_FIRMWARE : ASSET_LIBRARY_DAMAGED,
                                    &Dependencies[Index], false, 0U);
            return false;
        }

        AssetLibrary_AddShared(Asset);
    }

    for(Index = 0U; Index < PrivateCount; Index++)
    {
        const AssetLibrary_ResultTypeDef Result = AssetLibrary_AddPrivate(Private, Index);

        if(Result != ASSET_LIBRARY_OK)
        {
            AssetLibrary_SetProblem(Problem, Result, NULL, true, 0U);
            return false;
        }
    }

    AssetLibrary_ChooseStreams();

    for(Index = 0U; Index < AssetLibrary_CandidateCount; Index++)
    {
        const AssetLibrary_CandidateTypeDef *Candidate = &AssetLibrary_Candidates[Index];

        /* Every asset must be found by its own name: no two may share an identifier CRC. */
        for(uint32_t Other = 0U; Other < Index; Other++)
        {
            if(AssetLibrary_Candidates[Other].IdentifierCrc == Candidate->IdentifierCrc)
            {
                AssetLibrary_SetProblem(Problem, ASSET_LIBRARY_DAMAGED, NULL, true, 0U);
                return false;
            }
        }

        /* Sizes fit in the drive, so these cannot overflow. */
        MemoryNeeded += AssetLibrary_Align(Candidate->LoadedSize);
        LargestPacked = (Candidate->PackedSize > LargestPacked) ? Candidate->PackedSize : LargestPacked;
    }

    if((MemoryNeeded > AssetLibrary_GetMemorySize()) || (LargestPacked > (AssetLibrary_GetMemorySize() - MemoryNeeded)))
    {
        AssetLibrary_SetProblem(Problem, ASSET_LIBRARY_TOO_LARGE, NULL, false, MemoryNeeded + LargestPacked);
        return false;
    }

    return true;
}

bool AssetLibrary_Load(const GameFile_DependencyTypeDef *Dependencies, uint32_t Count, const AssetLibrary_PrivateTypeDef *Private,
                       AssetLibrary_ProblemTypeDef *Problem)
{
    uint32_t Used = 0U;
    uint32_t Index;

    AssetLibrary_Unload();

    if(!AssetLibrary_Check(Dependencies, Count, Private, Problem))
    {
        return false;
    }

    for(Index = 0U; Index < AssetLibrary_CandidateCount; Index++)
    {
        const AssetLibrary_CandidateTypeDef *Candidate = &AssetLibrary_Candidates[Index];

        /* AssetLibrary_Check() found every asset usable and the total fits. */
        if(!AssetLibrary_LoadOne(Candidate, Used))
        {
            const bool Shared = Index < Count;

            AssetLibrary_Unload();
            AssetLibrary_SetProblem(Problem, ASSET_LIBRARY_DAMAGED, Shared ? &Dependencies[Index] : NULL, !Shared, 0U);
            return false;
        }

        Used += AssetLibrary_Align(Candidate->LoadedSize);
    }

    return true;
}

/* The palette number nearest Colour: the least 2dR^2 + 4dG^2 + 3dB^2, the lowest number on a tie (as Render_MakeShadeTable). */
static Render_ColourIndexTypeDef AssetLibrary_NearestColour(uint32_t Colour, const uint32_t *Palette, uint32_t Count)
{
    int32_t Nearest = INT32_MAX;
    uint32_t Best = 0U;

    for(uint32_t Index = 0U; Index < Count; Index++)
    {
        const int32_t DeltaRed = (int32_t)((Palette[Index] >> 16) & 0xFFU) - (int32_t)((Colour >> 16) & 0xFFU);
        const int32_t DeltaGreen = (int32_t)((Palette[Index] >> 8) & 0xFFU) - (int32_t)((Colour >> 8) & 0xFFU);
        const int32_t DeltaBlue = (int32_t)(Palette[Index] & 0xFFU) - (int32_t)(Colour & 0xFFU);
        const int32_t Distance = (2 * DeltaRed * DeltaRed) + (4 * DeltaGreen * DeltaGreen) + (3 * DeltaBlue * DeltaBlue);

        if(Distance < Nearest)
        {
            Nearest = Distance;
            Best = Index;
        }
    }

    return (Render_ColourIndexTypeDef)Best;
}

void AssetLibrary_MatchColours(const uint32_t *Palette, uint32_t Count)
{
    /* The standard palette is what the standard colours already are. */
    if((Palette == NULL) || (Count == 0U) || (Count > 256U))
    {
        return;
    }

    for(uint32_t Index = 0U; Index < AssetLibrary_LoadedCount; Index++)
    {
        AssetLibrary_LoadedTypeDef *Loaded = &AssetLibrary_Loaded[Index];
        AssetFile_SpriteTypeDef Header;

        if(Loaded->Type != ASSET_FILE_TYPE_SPRITE)
        {
            continue;
        }

        (void)AssetFile_ReadSpriteHeader(Loaded->Data, Loaded->Size, &Header);

        if(Header.Colours != ASSET_FILE_SPRITE_STANDARD_COLOURS)
        {
            continue;
        }

        /* From the stored table, which was checked to hold only standard colours. */
        for(uint32_t Slot = 0U; Slot < (1UL << Header.BitsPerPixel); Slot++)
        {
            Loaded->Object.Sprite.Colours[Slot] = AssetLibrary_NearestColour(Render_StandardPalette[Header.Table[Slot]], Palette, Count);
        }
    }
}

void AssetLibrary_Unload(void)
{
    ClipStream_Reset();
    DrawStream_Reset();
    AssetWatch_Reset();
    AssetLibrary_LoadedCount = 0U;
}

void AssetLibrary_Service(void)
{
    ClipStream_Service();
}

void AssetLibrary_DescribeProblem(const AssetLibrary_ProblemTypeDef *Problem, const char *GameName,
                                  char Title[GAME_FILE_MESSAGE_SIZE], char Detail[GAME_FILE_MESSAGE_SIZE])
{
    const GameFile_DependencyTypeDef *Dependency = &Problem->Dependency;

    /* People see an asset's plain name, never its identifier unless it has no name. */
    const char *AssetName = (Dependency->Name[0] != '\0') ? Dependency->Name : Dependency->Identifier;

    switch(Problem->Result)
    {
        case ASSET_LIBRARY_MISSING:
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Asset needed");
            (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "%s needs %s, which isn't on this DualSlide. Copy %s onto it again from dualslide.usolder.com.",
                                    GameName, AssetName, GameName);
            break;

        case ASSET_LIBRARY_DAMAGED:
            if(Problem->Private)
            {
                (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Damaged game");
                (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "Copy %s onto this DualSlide again from dualslide.usolder.com.", GameName);
            }
            else
            {
                /* A damaged copy is as good as none: the same words. */
                (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Asset needed");
                (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "%s needs %s, which isn't on this DualSlide. Copy %s onto it again from dualslide.usolder.com.",
                                        GameName, AssetName, GameName);
            }
            break;

        case ASSET_LIBRARY_NEEDS_NEWER_FIRMWARE:
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Update needed");
            (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "%s needs newer DualSlide firmware.", Problem->Private ? GameName : AssetName);
            break;

        case ASSET_LIBRARY_TOO_LARGE:
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Too large");
            (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "%s's assets need %u KB. This DualSlide has %u KB for assets.",
                                    GameName,
                                    (unsigned int)((Problem->MemoryNeeded + ASSET_LIBRARY_BYTES_PER_KILOBYTE - 1U) / ASSET_LIBRARY_BYTES_PER_KILOBYTE),
                                    (unsigned int)(AssetLibrary_GetMemorySize() / ASSET_LIBRARY_BYTES_PER_KILOBYTE));
            break;

        default:
            Title[0] = '\0';
            Detail[0] = '\0';
            break;
    }
}

/* -------------------------------------------------------------------------- */
/* Game-facing functions (assets.h)                                           */
/* -------------------------------------------------------------------------- */

const Font *Assets_GetFont(const char *Identifier)
{
    const AssetLibrary_LoadedTypeDef *Loaded = AssetLibrary_GetLoaded(Identifier, ASSET_FILE_TYPE_FONT);

    return (Loaded != NULL) ? &Loaded->Object.Font : NULL;
}

const Sound_TypeDef *Assets_GetSound(const char *Identifier)
{
    const AssetLibrary_LoadedTypeDef *Loaded = AssetLibrary_GetLoaded(Identifier, ASSET_FILE_TYPE_SOUND);

    return (Loaded != NULL) ? &Loaded->Object.Sound : NULL;
}

const Mixer_SoundTypeDef *Assets_GetSample(const char *Identifier)
{
    const AssetLibrary_LoadedTypeDef *Loaded = AssetLibrary_GetLoaded(Identifier, ASSET_FILE_TYPE_SAMPLE);

    return (Loaded != NULL) ? &Loaded->Object.Sample : NULL;
}

const void *Assets_GetData(const char *Identifier, uint32_t *Size)
{
    const AssetLibrary_LoadedTypeDef *Loaded = AssetLibrary_GetLoaded(Identifier, ASSET_FILE_TYPE_DATA);

    if(Size != NULL)
    {
        *Size = (Loaded != NULL) ? Loaded->Size : 0U;
    }

    return (Loaded != NULL) ? Loaded->Data : NULL;
}

const Render_SpriteTypeDef *Assets_GetSprite(const char *Identifier)
{
    const AssetLibrary_LoadedTypeDef *Loaded = AssetLibrary_GetLoaded(Identifier, ASSET_FILE_TYPE_SPRITE);

    return (Loaded != NULL) ? &Loaded->Object.Sprite : NULL;
}
