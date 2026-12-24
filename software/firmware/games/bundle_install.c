/**
 * @file bundle_install.c
 * @brief Installs the shared assets a game file carries in its bundle.
 *
 * For each game file in the root folder with a bundle that checks out:
 *
 *   1. every bundled asset is checked: its CRC, that the game's DEPS chunk
 *      names it, and that an image uses the standard palette;
 *   2. assets with an equal or newer copy in ASSETS already are skipped, and
 *      the rest must fit on the drive, or nothing is installed;
 *   3. each is written as ASSETS/<name>.NEW and read back, then any
 *      <name>.DSA is deleted, the .NEW renamed, and older copies of the same
 *      asset under other names deleted;
 *   4. the game file is cut back to FileSize.
 */

#include "bundle_install.h"

#include "asset_file.h"
#include "game_file.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* Private configuration                                                      */
/* -------------------------------------------------------------------------- */

/* Holds the start of a game (its summary) or of an asset. */
#define BUNDLE_INSTALL_BUFFER_SIZE          (GAME_FILE_SUMMARY_BYTES)

/* Most .NEW files BundleInstall_Recover() deals with. */
#define BUNDLE_INSTALL_MAX_RECOVERIES       (64U)

/* Games whose bundles found no room, remembered for the launcher. */
#define BUNDLE_INSTALL_MAX_NO_ROOM          (8U)

/* Bytes of the CRC-32 every file here checks: from just after FileCRC. */
#define BUNDLE_INSTALL_CRC_START            (offsetof(AssetFile_HeaderTypeDef, FileCRC) + sizeof(uint32_t))

static const char BundleInstall_AssetsFolder[11] = { 'A', 'S', 'S', 'E', 'T', 'S', ' ', ' ', ' ', ' ', ' ' };

/* -------------------------------------------------------------------------- */
/* Private types                                                              */
/* -------------------------------------------------------------------------- */

/* One bundled asset that checked out. */
typedef struct
{
    uint32_t Offset;                        /* In the game file */
    uint32_t Size;
    uint32_t FileCRC;
    char Identifier[GAME_FILE_IDENTIFIER_SIZE];
    AssetFile_VersionTypeDef Version;
    bool Install;                           /* No equal or newer copy in ASSETS */
} BundleInstall_ItemTypeDef;

/* -------------------------------------------------------------------------- */
/* Private data                                                               */
/* -------------------------------------------------------------------------- */

/* Used only while installing, so kept in the slower AHB SRAM (on the PC, anywhere). */
#if defined(__arm__)
#define BUNDLE_INSTALL_TABLE                __attribute__((section(".ahb_sram")))
#else
#define BUNDLE_INSTALL_TABLE
#endif

static uint8_t BundleInstall_Buffer[BUNDLE_INSTALL_BUFFER_SIZE] __attribute__((aligned(4))) BUNDLE_INSTALL_TABLE;
static GameFile_DependencyTypeDef BundleInstall_Dependencies[GAME_FILE_MAX_DEPENDENCIES] BUNDLE_INSTALL_TABLE;
static uint32_t BundleInstall_DependencyCount;

/* Set when BundleInstall_FindCopies() deletes a file. */
static bool BundleInstall_Deleted;
static BundleInstall_ItemTypeDef BundleInstall_Items[GAME_FILE_MAX_BUNDLED_ASSETS] BUNDLE_INSTALL_TABLE;

static uint32_t BundleInstall_NoRoom[BUNDLE_INSTALL_MAX_NO_ROOM];   /* First clusters of those games */
static uint32_t BundleInstall_NoRoomCount;

/* -------------------------------------------------------------------------- */
/* Private functions                                                          */
/* -------------------------------------------------------------------------- */

static bool BundleInstall_Fits(uint32_t Offset, uint32_t Size, uint32_t Limit)
{
    return (Offset <= Limit) && (Size <= (Limit - Offset));
}

/* The CRC-32 of From to To in File, or false on a read error. */
static bool BundleInstall_Crc(const FAT_FileTypeDef *File, uint32_t From, uint32_t To, uint32_t *Crc)
{
    uint32_t State = GAME_FILE_CRC_START;

    while(From < To)
    {
        uint32_t Count = To - From;

        Count = (Count > sizeof(BundleInstall_Buffer)) ? sizeof(BundleInstall_Buffer) : Count;

        if(!FAT_Read(File, From, BundleInstall_Buffer, Count))
        {
            return false;
        }

        State = GameFile_UpdateCrc(State, BundleInstall_Buffer, Count);
        From += Count;
    }

    *Crc = ~State;
    return true;
}

/*
 * Read the asset file of Size bytes at Base in File, and check its header,
 * size and CRC. Summary receives what was read.
 */
static bool BundleInstall_CheckAsset(const FAT_FileTypeDef *File, uint32_t Base, uint32_t Size, AssetFile_SummaryTypeDef *Summary)
{
    const uint32_t Count = (Size < sizeof(BundleInstall_Buffer)) ? Size : sizeof(BundleInstall_Buffer);
    uint32_t Crc;

    if(!BundleInstall_Fits(Base, Size, File->Size) || (Size < sizeof(AssetFile_HeaderTypeDef)) ||
       !FAT_Read(File, Base, BundleInstall_Buffer, Count) ||
       (AssetFile_ReadSummary(BundleInstall_Buffer, Count, Summary) != ASSET_FILE_OK) ||
       (Summary->Header.FileSize != Size) ||
       !BundleInstall_Crc(File, Base + BUNDLE_INSTALL_CRC_START, Base + Size, &Crc) || (Crc != Summary->Header.FileCRC))
    {
        return false;
    }

    /* A shared sprite has to suit any game's palette: standard colours only. */
    if(Summary->Header.Type == ASSET_FILE_TYPE_SPRITE)
    {
        AssetFile_SpriteTypeDef Sprite;

        if((Summary->Header.DataSize < sizeof(Sprite)) ||
           !FAT_Read(File, Base + Summary->Header.DataOffset, BundleInstall_Buffer, sizeof(Sprite)) ||
           (memcpy(&Sprite, BundleInstall_Buffer, sizeof(Sprite)), Sprite.Colours != ASSET_FILE_SPRITE_STANDARD_COLOURS))
        {
            return false;
        }
    }

    return true;
}

static int BundleInstall_CompareVersions(const AssetFile_VersionTypeDef *First, const AssetFile_VersionTypeDef *Second)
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

static bool BundleInstall_IsAssetName(const char *Name, const char *Extension)
{
    const char *Dot = strrchr(Name, '.');

    return (Dot != NULL) && (strcmp(Dot + 1, Extension) == 0);
}

static void BundleInstall_ToFileName(const char ShortName[11], char Name[FAT_READER_NAME_SIZE])
{
    uint32_t Length = 0U;

    for(uint32_t Index = 0U; (Index < 8U) && (ShortName[Index] != ' '); Index++)
    {
        Name[Length++] = ShortName[Index];
    }

    Name[Length++] = '.';

    for(uint32_t Index = 8U; (Index < 11U) && (ShortName[Index] != ' '); Index++)
    {
        Name[Length++] = ShortName[Index];
    }

    Name[Length] = '\0';
}

/*
 * Look through ASSETS for valid copies of Identifier at major Version.Major.
 * With Delete, delete those older than Version, except the file at KeepEntry.
 * Returns whether an equal or newer valid copy is there.
 */
static bool BundleInstall_FindCopies(const FAT_DirectoryTypeDef *Assets, const char *Identifier, const AssetFile_VersionTypeDef *Version,
                                     bool Delete, uint32_t KeepEntry)
{
    FAT_FileTypeDef File;
    AssetFile_SummaryTypeDef Summary;
    uint32_t Position = 0U;
    bool Found = false;

    while(FAT_NextFileIn(Assets, &Position, &File))
    {
        /* FAT_NextFileIn() advanced Position past this file's entry. */
        const uint32_t Entry = Position - 1U;

        if(((File.Attributes & (FAT_READER_ATTRIBUTE_HIDDEN | FAT_READER_ATTRIBUTE_SYSTEM)) != 0U) ||
           !BundleInstall_IsAssetName(File.Name, ASSET_FILE_EXTENSION) ||
           !BundleInstall_CheckAsset(&File, 0U, File.Size, &Summary) ||
           (strncmp(Summary.Info.Identifier, Identifier, GAME_FILE_IDENTIFIER_SIZE) != 0) ||
           (Summary.Header.AssetVersion.Major != Version->Major))
        {
            continue;
        }

        if(BundleInstall_CompareVersions(&Summary.Header.AssetVersion, Version) >= 0)
        {
            Found = true;
        }
        else if(Delete && (Entry != KeepEntry))
        {
            /* Deleting changes nothing before Position, so the walk carries on. */
            if(FAT_DeleteFileIn(Assets, Entry))
            {
                BundleInstall_Deleted = true;
            }
        }
    }

    return Found;
}

/* Bring a checked .NEW into place as <name>.DSA, then delete older copies. */
static bool BundleInstall_Promote(const FAT_DirectoryTypeDef *Assets, uint32_t NewEntry, const char *Identifier,
                                  const AssetFile_VersionTypeDef *Version)
{
    char ShortName[11];
    char Name[FAT_READER_NAME_SIZE];
    FAT_FileTypeDef Old;
    uint32_t OldEntry;

    BundleInstall_MakeName(Identifier, Version->Major, ASSET_FILE_EXTENSION, ShortName);
    BundleInstall_ToFileName(ShortName, Name);

    if(FAT_FindFileIn(Assets, Name, &Old, &OldEntry) && !FAT_DeleteFileIn(Assets, OldEntry))
    {
        return false;
    }

    if(!FAT_RenameIn(Assets, NewEntry, ShortName))
    {
        return false;
    }

    (void)BundleInstall_FindCopies(Assets, Identifier, Version, true, NewEntry);
    return true;
}

/* Reads a bundled asset for FAT_CreateFileFrom(). */
typedef struct
{
    const FAT_FileTypeDef *File;
    uint32_t Base;
} BundleInstall_SourceTypeDef;

static bool BundleInstall_Source(void *Context, uint32_t Offset, void *Data, uint32_t Size)
{
    const BundleInstall_SourceTypeDef *Source = Context;

    return FAT_Read(Source->File, Source->Base + Offset, Data, Size);
}

/* The DEPS entry Identifier satisfies, if any. */
static const GameFile_DependencyTypeDef *BundleInstall_FindDependency(const AssetFile_SummaryTypeDef *Summary)
{
    for(uint32_t Index = 0U; Index < BundleInstall_DependencyCount; Index++)
    {
        const GameFile_DependencyTypeDef *Dependency = &BundleInstall_Dependencies[Index];

        if((strncmp(Dependency->Identifier, Summary->Info.Identifier, GAME_FILE_IDENTIFIER_SIZE) == 0) &&
           (Dependency->Type == Summary->Header.Type) &&
           AssetFile_IsVersionCompatible(&Summary->Header.AssetVersion, &Dependency->MinimumVersion))
        {
            return Dependency;
        }
    }

    return NULL;
}

/* Read and check the game's DEPS chunk into BundleInstall_Dependencies. */
static bool BundleInstall_ReadDependencies(const FAT_FileTypeDef *Game, const GameFile_HeaderTypeDef *Header, uint32_t StartSize)
{
    GameFile_ChunkTypeDef Chunk;
    GameFile_DependenciesTypeDef List;

    BundleInstall_DependencyCount = 0U;

    if(!GameFile_FindChunk(BundleInstall_Buffer, StartSize, Header, GAME_FILE_CHUNK_DEPENDENCIES, &Chunk))
    {
        return true;
    }

    if((Chunk.Size < sizeof(List)) || !FAT_Read(Game, Chunk.Offset, &List, sizeof(List)) ||
       (List.EntrySize < sizeof(GameFile_DependencyTypeDef)) || ((List.EntrySize % 4U) != 0U) ||
       (List.Count > GAME_FILE_MAX_DEPENDENCIES) || (Chunk.Size != (sizeof(List) + (List.Count * List.EntrySize))))
    {
        return false;
    }

    for(uint32_t Index = 0U; Index < List.Count; Index++)
    {
        GameFile_DependencyTypeDef *Dependency = &BundleInstall_Dependencies[Index];

        if(!FAT_Read(Game, Chunk.Offset + sizeof(List) + (Index * List.EntrySize), Dependency, sizeof(*Dependency)))
        {
            return false;
        }

        Dependency->Identifier[GAME_FILE_IDENTIFIER_SIZE - 1U] = '\0';
    }

    BundleInstall_DependencyCount = List.Count;
    return true;
}

/*
 * The game's header if it is whole and has a bundle. The bundle's own CRC is
 * not required: each asset in it is checked on its own, so a damaged one is
 * left out while the rest install, and the bundle never stays for good.
 */
static bool BundleInstall_ReadBundle(const FAT_FileTypeDef *Game, GameFile_HeaderTypeDef *Header, GameFile_BundleTypeDef *Bundle,
                                     uint32_t *StartSize)
{
    GameFile_SummaryTypeDef Summary;
    uint32_t Crc;

    *StartSize = (Game->Size < GAME_FILE_SUMMARY_BYTES) ? Game->Size : GAME_FILE_SUMMARY_BYTES;

    if(!FAT_Read(Game, 0U, BundleInstall_Buffer, (*StartSize < sizeof(BundleInstall_Buffer)) ? *StartSize : sizeof(BundleInstall_Buffer)))
    {
        return false;
    }

    *StartSize = (*StartSize < sizeof(BundleInstall_Buffer)) ? *StartSize : sizeof(BundleInstall_Buffer);

    if((GameFile_ReadSummary(BundleInstall_Buffer, *StartSize, &Summary) != GAME_FILE_OK) ||
       !BundleInstall_IsWaiting(Game, Summary.Header.FileSize) ||
       !FAT_Read(Game, Summary.Header.FileSize, Bundle, sizeof(*Bundle)) ||
       (Bundle->Count == 0U) || (Bundle->Count > GAME_FILE_MAX_BUNDLED_ASSETS) || (Bundle->Reserved != 0U) ||
       (Bundle->BundleSize < (sizeof(*Bundle) + (Bundle->Count * sizeof(GameFile_FileEntryTypeDef)))))
    {
        return false;
    }

    /* The game itself must be whole: its assets are no use otherwise. */
    if(!BundleInstall_Crc(Game, BUNDLE_INSTALL_CRC_START, Summary.Header.FileSize, &Crc) || (Crc != Summary.Header.FileCRC))
    {
        return false;
    }

    *Header = Summary.Header;

    /* The buffer held the start of the game for GameFile_FindChunk(); read it again. */
    return FAT_Read(Game, 0U, BundleInstall_Buffer, *StartSize);
}

static void BundleInstall_NoteNoRoom(const FAT_FileTypeDef *Game)
{
    if(BundleInstall_NoRoomCount < BUNDLE_INSTALL_MAX_NO_ROOM)
    {
        BundleInstall_NoRoom[BundleInstall_NoRoomCount++] = Game->FirstCluster;
    }
}

/* Install one game's bundle. Returns whether the drive changed. */
static bool BundleInstall_Game(const FAT_FileTypeDef *Game, uint32_t GameEntry)
{
    static const FAT_DirectoryTypeDef Root = { 0U };
    GameFile_HeaderTypeDef Header;
    GameFile_BundleTypeDef Bundle;
    FAT_DirectoryTypeDef Assets;
    uint32_t StartSize;
    uint32_t Count = 0U;
    uint32_t ClustersNeeded = 0U;
    uint32_t Total;
    uint32_t Free;
    bool HaveAssets;
    bool Changed = false;
    const uint32_t ClusterBytes = FAT_GetClusterBytes();

    if((ClusterBytes == 0U) || !BundleInstall_ReadBundle(Game, &Header, &Bundle, &StartSize) ||
       !BundleInstall_ReadDependencies(Game, &Header, StartSize))
    {
        return false;
    }

    HaveAssets = FAT_OpenDirectory(ASSET_FILE_FOLDER, &Assets);

    /* 1 and 2: check every asset, and decide which to install. */
    for(uint32_t Index = 0U; Index < Bundle.Count; Index++)
    {
        GameFile_FileEntryTypeDef Entry;
        AssetFile_SummaryTypeDef Summary;
        BundleInstall_ItemTypeDef *Item = &BundleInstall_Items[Count];
        const uint32_t TableEntry = Header.FileSize + sizeof(Bundle) + (Index * sizeof(Entry));
        bool Repeated = false;

        if(!FAT_Read(Game, TableEntry, &Entry, sizeof(Entry)) ||
           (Entry.Offset < (sizeof(Bundle) + (Bundle.Count * sizeof(Entry)))) ||
           !BundleInstall_Fits(Entry.Offset, Entry.Size, Bundle.BundleSize) ||
           !BundleInstall_CheckAsset(Game, Header.FileSize + Entry.Offset, Entry.Size, &Summary) ||
           (BundleInstall_FindDependency(&Summary) == NULL))
        {
            continue;
        }

        for(uint32_t Earlier = 0U; Earlier < Count; Earlier++)
        {
            Repeated = Repeated || (strncmp(BundleInstall_Items[Earlier].Identifier, Summary.Info.Identifier, GAME_FILE_IDENTIFIER_SIZE) == 0);
        }

        if(Repeated)
        {
            continue;
        }

        Item->Offset = Header.FileSize + Entry.Offset;
        Item->Size = Entry.Size;
        Item->FileCRC = Summary.Header.FileCRC;
        memcpy(Item->Identifier, Summary.Info.Identifier, sizeof(Item->Identifier));
        Item->Version = Summary.Header.AssetVersion;
        Item->Install = !HaveAssets || !BundleInstall_FindCopies(&Assets, Item->Identifier, &Item->Version, false, UINT32_MAX);
        ClustersNeeded += Item->Install ? ((Item->Size + ClusterBytes - 1U) / ClusterBytes) : 0U;
        Count++;
    }

    /* Room for the new files, a new ASSETS folder, and the folder growing by a cluster. */
    if(ClustersNeeded != 0U)
    {
        ClustersNeeded += HaveAssets ? 1U : 2U;

        if(!FAT_GetSpace(&Total, &Free) || (Free < (ClustersNeeded * ClusterBytes)))
        {
            BundleInstall_NoteNoRoom(Game);
            return false;
        }
    }

    /* 3: each asset in turn. */
    for(uint32_t Index = 0U; Index < Count; Index++)
    {
        const BundleInstall_ItemTypeDef *Item = &BundleInstall_Items[Index];
        BundleInstall_SourceTypeDef Source = { Game, Item->Offset };
        char ShortName[11];
        FAT_FileTypeDef New;
        uint32_t NewEntry;
        uint32_t Crc;

        if(!Item->Install)
        {
            /* An equal or newer copy is there. Older ones can remain from a power cut between its rename and their
             * deletion: they go now. */
            if(HaveAssets)
            {
                BundleInstall_Deleted = false;
                (void)BundleInstall_FindCopies(&Assets, Item->Identifier, &Item->Version, true, UINT32_MAX);
                Changed = Changed || BundleInstall_Deleted;
            }

            continue;
        }

        if(!HaveAssets)
        {
            if(!FAT_CreateDirectory(BundleInstall_AssetsFolder, &Assets))
            {
                return Changed;
            }

            HaveAssets = true;
            Changed = true;
        }

        /* A .NEW left by an earlier attempt goes first. */
        BundleInstall_MakeName(Item->Identifier, Item->Version.Major, "NEW", ShortName);
        {
            char Name[FAT_READER_NAME_SIZE];
            FAT_FileTypeDef Stale;
            uint32_t StaleEntry;

            BundleInstall_ToFileName(ShortName, Name);

            if(FAT_FindFileIn(&Assets, Name, &Stale, &StaleEntry) && !FAT_DeleteFileIn(&Assets, StaleEntry))
            {
                return Changed;
            }
        }

        if(!FAT_CreateFileFrom(&Assets, ShortName, 0U, Item->Size, BundleInstall_Source, &Source, &New, &NewEntry))
        {
            return Changed;
        }

        Changed = true;

        /* Read it back before anything older goes. */
        if(!BundleInstall_Crc(&New, BUNDLE_INSTALL_CRC_START, New.Size, &Crc) || (Crc != Item->FileCRC))
        {
            (void)FAT_DeleteFileIn(&Assets, NewEntry);
            return Changed;
        }

        if(!BundleInstall_Promote(&Assets, NewEntry, Item->Identifier, &Item->Version))
        {
            return Changed;
        }
    }

    /* 4: the game without its bundle. */
    return FAT_TruncateIn(&Root, GameEntry, Header.FileSize) || Changed;
}

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

void BundleInstall_MakeName(const char *Identifier, uint16_t Major, const char *Extension, char ShortName[11])
{
    static const char Hex[] = "0123456789ABCDEF";
    char Suffix[8];
    uint32_t State = GAME_FILE_CRC_START;
    uint32_t Length = 0U;
    uint32_t Crc;

    /* "<identifier>@<major>" */
    while((Length < GAME_FILE_IDENTIFIER_SIZE) && (Identifier[Length] != '\0'))
    {
        Length++;
    }

    State = GameFile_UpdateCrc(State, Identifier, Length);
    Length = 0U;
    Suffix[Length++] = '@';

    {
        char Digits[5];
        uint32_t DigitCount = 0U;
        uint32_t Value = Major;

        do
        {
            Digits[DigitCount++] = (char)('0' + (Value % 10U));
            Value /= 10U;
        } while(Value != 0U);

        while(DigitCount != 0U)
        {
            Suffix[Length++] = Digits[--DigitCount];
        }
    }

    State = GameFile_UpdateCrc(State, Suffix, Length);
    Crc = ~State;

    for(uint32_t Index = 0U; Index < 8U; Index++)
    {
        ShortName[Index] = Hex[(Crc >> (28U - (Index * 4U))) & 0x0FU];
    }

    memcpy(&ShortName[8], Extension, 3U);
}

bool BundleInstall_IsWaiting(const FAT_FileTypeDef *File, uint32_t FileSize)
{
    GameFile_BundleTypeDef Bundle;

    return (FileSize < File->Size) && ((File->Size - FileSize) >= sizeof(Bundle)) &&
           FAT_Read(File, FileSize, &Bundle, sizeof(Bundle)) &&
           (Bundle.Magic == GAME_FILE_BUNDLE_MAGIC) && (Bundle.Version == GAME_FILE_BUNDLE_VERSION) &&
           (Bundle.BundleSize == (File->Size - FileSize));
}

/* Whether one game file is whole, and whether it carries a bundle to install. */
static bool BundleInstall_IsWhole(const FAT_FileTypeDef *Game, bool *HasBundle)
{
    GameFile_SummaryTypeDef Summary;
    GameFile_BundleTypeDef Bundle;
    const uint32_t StartSize = (Game->Size < sizeof(BundleInstall_Buffer)) ? Game->Size : sizeof(BundleInstall_Buffer);
    uint32_t Crc;

    *HasBundle = false;

    if(!FAT_Read(Game, 0U, BundleInstall_Buffer, StartSize) ||
       (GameFile_ReadSummary(BundleInstall_Buffer, StartSize, &Summary) != GAME_FILE_OK) ||
       (Game->Size < Summary.Header.FileSize) ||
       !BundleInstall_Crc(Game, BUNDLE_INSTALL_CRC_START, Summary.Header.FileSize, &Crc) || (Crc != Summary.Header.FileCRC))
    {
        return false;
    }

    if(Game->Size == Summary.Header.FileSize)
    {
        return true;
    }

    /* Anything after the game must be a whole bundle, every asset in it sound. */
    if(!BundleInstall_IsWaiting(Game, Summary.Header.FileSize) ||
       !FAT_Read(Game, Summary.Header.FileSize, &Bundle, sizeof(Bundle)) ||
       (Bundle.Count == 0U) || (Bundle.Count > GAME_FILE_MAX_BUNDLED_ASSETS))
    {
        return false;
    }

    for(uint32_t Index = 0U; Index < Bundle.Count; Index++)
    {
        GameFile_FileEntryTypeDef Entry;
        AssetFile_SummaryTypeDef Asset;
        const uint32_t TableEntry = Summary.Header.FileSize + sizeof(Bundle) + (Index * sizeof(Entry));

        if(!FAT_Read(Game, TableEntry, &Entry, sizeof(Entry)) ||
           !BundleInstall_Fits(Entry.Offset, Entry.Size, Bundle.BundleSize) ||
           !BundleInstall_CheckAsset(Game, Summary.Header.FileSize + Entry.Offset, Entry.Size, &Asset))
        {
            return false;
        }
    }

    *HasBundle = true;
    return true;
}

BundleInstall_SurveyTypeDef BundleInstall_Survey(void)
{
    BundleInstall_SurveyTypeDef Survey = { false, false };
    FAT_FileTypeDef Game;
    uint32_t Position = 0U;

    while(FAT_NextFile(&Position, &Game))
    {
        bool HasBundle;

        if(((Game.Attributes & (FAT_READER_ATTRIBUTE_HIDDEN | FAT_READER_ATTRIBUTE_SYSTEM)) != 0U) ||
           !BundleInstall_IsAssetName(Game.Name, GAME_FILE_EXTENSION))
        {
            continue;
        }

        if(BundleInstall_IsWhole(&Game, &HasBundle))
        {
            Survey.Ready = Survey.Ready || HasBundle;
        }
        else
        {
            Survey.Incomplete = true;
        }
    }

    return Survey;
}

bool BundleInstall_LacksRoom(const FAT_FileTypeDef *File)
{
    for(uint32_t Index = 0U; Index < BundleInstall_NoRoomCount; Index++)
    {
        if(BundleInstall_NoRoom[Index] == File->FirstCluster)
        {
            return true;
        }
    }

    return false;
}

bool BundleInstall_Recover(void)
{
    FAT_DirectoryTypeDef Assets;
    FAT_FileTypeDef File;
    AssetFile_SummaryTypeDef Summary;
    uint32_t Position = 0U;
    uint32_t Freed = 0U;
    uint32_t Recoveries = 0U;
    bool Changed = false;

    if(FAT_OpenDirectory(ASSET_FILE_FOLDER, &Assets))
    {
        while((Recoveries < BUNDLE_INSTALL_MAX_RECOVERIES) && FAT_NextFileIn(&Assets, &Position, &File))
        {
            const uint32_t Entry = Position - 1U;

            if(!BundleInstall_IsAssetName(File.Name, "NEW"))
            {
                continue;
            }

            Changed = true;
            Recoveries++;

            /* Complete and sound: finish the swap. Otherwise it never was. */
            if(BundleInstall_CheckAsset(&File, 0U, File.Size, &Summary))
            {
                (void)BundleInstall_Promote(&Assets, Entry, Summary.Info.Identifier, &Summary.Header.AssetVersion);
            }
            else
            {
                (void)FAT_DeleteFileIn(&Assets, Entry);
            }

            /* The folder changed under the walk; start it again. */
            Position = 0U;
        }
    }

    if(FAT_ReclaimLostClusters(&Freed) && (Freed != 0U))
    {
        Changed = true;
    }

    return Changed;
}

bool BundleInstall_Run(void)
{
    FAT_FileTypeDef Game;
    uint32_t Position = 0U;
    bool Changed = false;

    BundleInstall_NoRoomCount = 0U;

    while(FAT_NextFile(&Position, &Game))
    {
        const uint32_t Entry = Position - 1U;

        if(((Game.Attributes & (FAT_READER_ATTRIBUTE_HIDDEN | FAT_READER_ATTRIBUTE_SYSTEM)) != 0U) ||
           !BundleInstall_IsAssetName(Game.Name, GAME_FILE_EXTENSION))
        {
            continue;
        }

        Changed = BundleInstall_Game(&Game, Entry) || Changed;
    }

    return Changed;
}
