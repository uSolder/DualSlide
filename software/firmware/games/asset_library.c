/**
 * @file asset_library.c
 * @brief The assets installed in the ASSETS folder, and those loaded for the
 *        game in game memory.
 *
 * Loaded assets are used in place: each asset's data is read into asset
 * memory as it is in the file, checked, and wrapped in the firmware structure
 * games expect (a Font, Sound_TypeDef or Mixer_SoundTypeDef) whose pointers
 * lead into it.
 */

#include "asset_library.h"

#include "assets.h"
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

/* Bytes read at a time while checking a CRC. */
#define ASSET_LIBRARY_BUFFER_SIZE           (ASSET_FILE_SUMMARY_BYTES)

#define ASSET_LIBRARY_BYTES_PER_KILOBYTE    (1024U)

/* -------------------------------------------------------------------------- */
/* Private types                                                              */
/* -------------------------------------------------------------------------- */

/* An asset loaded for the game in game memory. */
typedef struct
{
    char Identifier[GAME_FILE_IDENTIFIER_SIZE];
    uint32_t Type;
    const uint8_t *Data;
    uint32_t Size;

    union
    {
        Font Font;
        Sound_TypeDef Sound;
        Mixer_SoundTypeDef Sample;
    } Object;
} AssetLibrary_LoadedTypeDef;

/* -------------------------------------------------------------------------- */
/* Private data                                                               */
/* -------------------------------------------------------------------------- */

extern uint8_t __asset_memory_start__[];
extern uint8_t __asset_memory_end__[];

/* Only the processor uses these, so they live in the DTCM beside asset memory. */
static AssetLibrary_AssetTypeDef AssetLibrary_Assets[ASSET_LIBRARY_MAX_ASSETS] __attribute__((section(".dtcm")));
static AssetLibrary_LoadedTypeDef AssetLibrary_Loaded[GAME_FILE_MAX_DEPENDENCIES] __attribute__((section(".dtcm")));
static uint8_t AssetLibrary_Buffer[ASSET_LIBRARY_BUFFER_SIZE] __attribute__((section(".dtcm"), aligned(4)));

static uint16_t AssetLibrary_Count;
static uint16_t AssetLibrary_LoadedCount;

/* -------------------------------------------------------------------------- */
/* Private functions                                                          */
/* -------------------------------------------------------------------------- */

static uint32_t AssetLibrary_Align(uint32_t Value)
{
    return (Value + ASSET_LIBRARY_ALIGNMENT - 1U) & ~(ASSET_LIBRARY_ALIGNMENT - 1U);
}

static bool AssetLibrary_IsAssetFileName(const char *Name)
{
    const char *Dot = strrchr(Name, '.');

    return (Dot != NULL) && (strcmp(Dot + 1, ASSET_FILE_EXTENSION) == 0);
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
                                    const GameFile_DependencyTypeDef *Dependency, uint32_t MemoryNeeded)
{
    if(Problem == NULL)
    {
        return;
    }

    memset(Problem, 0, sizeof(*Problem));
    Problem->Result = Result;
    Problem->MemoryNeeded = MemoryNeeded;

    if(Dependency != NULL)
    {
        Problem->Dependency = *Dependency;
        Problem->Dependency.Identifier[sizeof(Problem->Dependency.Identifier) - 1U] = '\0';
    }
}

static bool AssetLibrary_CheckCrc(const AssetLibrary_AssetTypeDef *Asset)
{
    uint32_t Offset = offsetof(AssetFile_HeaderTypeDef, FileCRC) + sizeof(uint32_t);
    uint32_t State = GAME_FILE_CRC_START;

    while(Offset < Asset->File.Size)
    {
        uint32_t Count = Asset->File.Size - Offset;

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

        case ASSET_FILE_TYPE_SAMPLE:
        {
            AssetFile_SampleTypeDef Header;

            memcpy(&Header, Data, sizeof(Header));
            Loaded->Object.Sample = (Mixer_SoundTypeDef)
            {
                .Samples = (const Audio_SampleTypeDef *)(const void *)&Data[Header.SamplesOffset],
                .SampleCount = Header.SampleCount
            };
            break;
        }

        default:
            break;
    }
}

static const AssetLibrary_LoadedTypeDef *AssetLibrary_GetLoaded(const char *Identifier, uint32_t Type)
{
    uint16_t Index;

    if(Identifier == NULL)
    {
        return NULL;
    }

    for(Index = 0U; Index < AssetLibrary_LoadedCount; Index++)
    {
        const AssetLibrary_LoadedTypeDef *Loaded = &AssetLibrary_Loaded[Index];

        if((Loaded->Type == Type) && (strcmp(Loaded->Identifier, Identifier) == 0))
        {
            return Loaded;
        }
    }

    return NULL;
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
        Asset.Version = Summary.Header.AssetVersion;
        Asset.FileCRC = Summary.Header.FileCRC;
        Asset.DataOffset = Summary.Header.DataOffset;
        Asset.DataSize = Summary.Header.DataSize;

        if((Asset.Result == ASSET_FILE_OK) && (Summary.Header.FileSize != Asset.File.Size))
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

bool AssetLibrary_Check(const GameFile_DependencyTypeDef *Dependencies, uint32_t Count, AssetLibrary_ProblemTypeDef *Problem)
{
    uint32_t MemoryNeeded = 0U;
    uint32_t Index;

    AssetLibrary_SetProblem(Problem, ASSET_LIBRARY_OK, NULL, 0U);

    for(Index = 0U; Index < Count; Index++)
    {
        const AssetLibrary_AssetTypeDef *Asset = AssetLibrary_Find(&Dependencies[Index]);

        if(Asset == NULL)
        {
            AssetLibrary_SetProblem(Problem, ASSET_LIBRARY_MISSING, &Dependencies[Index], 0U);
            return false;
        }

        if(Asset->Result != ASSET_FILE_OK)
        {
            AssetLibrary_SetProblem(Problem, (Asset->Result == ASSET_FILE_NEEDS_NEWER_FIRMWARE) ? ASSET_LIBRARY_NEEDS_NEWER_FIRMWARE : ASSET_LIBRARY_DAMAGED,
                                    &Dependencies[Index], 0U);
            return false;
        }

        /* Data sizes fit in the drive, so this cannot overflow. */
        MemoryNeeded += AssetLibrary_Align(Asset->DataSize);
    }

    if(MemoryNeeded > AssetLibrary_GetMemorySize())
    {
        AssetLibrary_SetProblem(Problem, ASSET_LIBRARY_TOO_LARGE, NULL, MemoryNeeded);
        return false;
    }

    return true;
}

bool AssetLibrary_Load(const GameFile_DependencyTypeDef *Dependencies, uint32_t Count, AssetLibrary_ProblemTypeDef *Problem)
{
    uint8_t *Memory = __asset_memory_start__;
    uint32_t Used = 0U;
    uint32_t Index;

    AssetLibrary_Unload();

    if((Count > GAME_FILE_MAX_DEPENDENCIES) || !AssetLibrary_Check(Dependencies, Count, Problem))
    {
        return false;
    }

    for(Index = 0U; Index < Count; Index++)
    {
        const AssetLibrary_AssetTypeDef *Asset = AssetLibrary_Find(&Dependencies[Index]);
        AssetLibrary_LoadedTypeDef *Loaded = &AssetLibrary_Loaded[Index];

        /* AssetLibrary_Check() found every asset usable and the total fits. */
        if(!AssetLibrary_CheckCrc(Asset) ||
           !FAT_Read(&Asset->File, Asset->DataOffset, &Memory[Used], Asset->DataSize) ||
           !AssetFile_CheckData(Asset->Type, &Memory[Used], Asset->DataSize))
        {
            AssetLibrary_Unload();
            AssetLibrary_SetProblem(Problem, ASSET_LIBRARY_DAMAGED, &Dependencies[Index], 0U);
            return false;
        }

        memset(Loaded, 0, sizeof(*Loaded));
        memcpy(Loaded->Identifier, Asset->Identifier, sizeof(Loaded->Identifier));
        Loaded->Type = Asset->Type;
        Loaded->Data = &Memory[Used];
        Loaded->Size = Asset->DataSize;
        AssetLibrary_MakeObject(Loaded);

        Used += AssetLibrary_Align(Asset->DataSize);
        AssetLibrary_LoadedCount = (uint16_t)(Index + 1U);
    }

    return true;
}

void AssetLibrary_Unload(void)
{
    AssetLibrary_LoadedCount = 0U;
}

void AssetLibrary_DescribeProblem(const AssetLibrary_ProblemTypeDef *Problem, const char *GameName,
                                  char Title[GAME_FILE_MESSAGE_SIZE], char Detail[GAME_FILE_MESSAGE_SIZE])
{
    const GameFile_DependencyTypeDef *Dependency = &Problem->Dependency;
    const char *Type = AssetFile_DescribeType(Dependency->Type);

    switch(Problem->Result)
    {
        case ASSET_LIBRARY_MISSING:
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Asset needed");
            (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "%s needs the %s %s %u.%u.%u or newer in the ASSETS folder.",
                                    GameName, Type, Dependency->Identifier,
                                    (unsigned int)Dependency->MinimumVersion.Major,
                                    (unsigned int)Dependency->MinimumVersion.Minor,
                                    (unsigned int)Dependency->MinimumVersion.Patch);
            break;

        case ASSET_LIBRARY_DAMAGED:
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Damaged asset");
            (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "Copy the %s %s into the ASSETS folder again.", Type, Dependency->Identifier);
            break;

        case ASSET_LIBRARY_NEEDS_NEWER_FIRMWARE:
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Update needed");
            (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "The %s %s needs newer DualSlide firmware.", Type, Dependency->Identifier);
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
