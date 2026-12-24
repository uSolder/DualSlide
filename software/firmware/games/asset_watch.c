/**
 * @file asset_watch.c
 * @brief Keeps watch over asset files read from the drive while a game runs
 *        (asset_watch.h).
 *
 * Files and assets are kept apart. A file holds what the FAT and directory
 * checks need: its entry and its cluster chain as runs of blocks, in file
 * order. An asset holds where it sits in its file, its CRC and its state. A
 * write into a file's data is turned back into the file's byte offsets, and
 * only the assets in those bytes are checked again.
 */

#include "asset_watch.h"

#include "asset_file.h"
#include "disk.h"
#include "game_file.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* Private configuration                                                      */
/* -------------------------------------------------------------------------- */

/* Bytes of an asset file its CRC covers: those after FileCRC. */
#define ASSET_WATCH_CRC_START               (offsetof(AssetFile_HeaderTypeDef, FileCRC) + sizeof(uint32_t))

/* Runs remembered for the ASSETS folder's own clusters. */
#define ASSET_WATCH_MAX_FOLDER_RUNS         (8U)

/* Bytes read at a time while checking a CRC. */
#define ASSET_WATCH_CHECK_CHUNK             (512U)

/* Kept out of the DTCM, which is all asset memory. */
#if defined(__arm__)
#define ASSET_WATCH_MEMORY                  __attribute__((section(".ahb_sram")))
#else
#define ASSET_WATCH_MEMORY
#endif

_Static_assert(ASSET_WATCH_MAX_ASSETS <= 255U, "Handles are 8 bits");

/* -------------------------------------------------------------------------- */
/* Private types                                                              */
/* -------------------------------------------------------------------------- */

typedef struct
{
    FAT_FileTypeDef File;
    bool InAssetsFolder;
    uint32_t ChainHash;
    uint32_t RunCount;                      /* More than ASSET_WATCH_MAX_RUNS: any data write touches every asset */
    FAT_RunTypeDef Runs[ASSET_WATCH_MAX_RUNS];
} AssetWatch_FileTypeDef;

typedef struct
{
    AssetWatch_SourceTypeDef Source;
    uint8_t FileIndex;
    uint8_t State;                          /* AssetWatch_StateTypeDef */
    bool DataTouched;
    uint32_t CheckOffset;
    uint32_t CheckCrc;
    FAT_CursorTypeDef CheckCursor;
} AssetWatch_AssetTypeDef;

/* -------------------------------------------------------------------------- */
/* Private data                                                               */
/* -------------------------------------------------------------------------- */

static AssetWatch_FileTypeDef AssetWatch_Files[ASSET_WATCH_MAX_FILES] ASSET_WATCH_MEMORY;
static AssetWatch_AssetTypeDef AssetWatch_Assets[ASSET_WATCH_MAX_ASSETS] ASSET_WATCH_MEMORY;
static uint8_t AssetWatch_Buffer[ASSET_WATCH_CHECK_CHUNK] ASSET_WATCH_MEMORY __attribute__((aligned(4)));
static uint32_t AssetWatch_FileCount;
static uint32_t AssetWatch_AssetCount;

static FAT_LayoutTypeDef AssetWatch_Layout;
static FAT_RunTypeDef AssetWatch_FolderRuns[ASSET_WATCH_MAX_FOLDER_RUNS];
static uint32_t AssetWatch_FolderRunCount;

/* Set by AssetWatch_NoteWrite(), cleared by AssetWatch_ProcessWrites(). */
static bool AssetWatch_Written;
static bool AssetWatch_FatTouched;
static bool AssetWatch_FolderTouched;

/* -------------------------------------------------------------------------- */
/* Private functions                                                          */
/* -------------------------------------------------------------------------- */

static bool AssetWatch_Overlaps(uint32_t Block, uint32_t End, uint32_t First, uint32_t Count)
{
    return (Block < (First + Count)) && (First < End);
}

static bool AssetWatch_OverlapsRuns(uint32_t Block, uint32_t End, const FAT_RunTypeDef *Runs, uint32_t Count)
{
    for(uint32_t Index = 0U; Index < Count; Index++)
    {
        if(AssetWatch_Overlaps(Block, End, Runs[Index].Block, Runs[Index].Count))
        {
            return true;
        }
    }

    return false;
}

/* Every asset of file FileIndex with a byte in [Start, End) of the file is checked again. */
static void AssetWatch_TouchAssets(uint32_t FileIndex, uint32_t Start, uint32_t End)
{
    for(uint32_t Index = 0U; Index < AssetWatch_AssetCount; Index++)
    {
        AssetWatch_AssetTypeDef *Asset = &AssetWatch_Assets[Index];

        if((Asset->FileIndex == FileIndex) && (Start < (Asset->Source.Base + Asset->Source.AssetSize)) && (Asset->Source.Base < End))
        {
            Asset->DataTouched = true;
        }
    }
}

/* Disk observer: inside Disk_Write(), so it only takes note. */
static void AssetWatch_NoteWrite(uint32_t Block, uint32_t Count)
{
    const uint32_t End = Block + Count;
    const FAT_LayoutTypeDef *Layout = &AssetWatch_Layout;

    AssetWatch_Written = true;

    if(AssetWatch_Overlaps(Block, End, Layout->FatBlock, Layout->FatBlocks))
    {
        AssetWatch_FatTouched = true;
    }

    if(AssetWatch_Overlaps(Block, End, Layout->RootBlock, Layout->RootBlocks))
    {
        AssetWatch_FolderTouched = true;
    }

    if(End <= Layout->DataBlock)
    {
        return;
    }

    if((AssetWatch_FolderRunCount > ASSET_WATCH_MAX_FOLDER_RUNS) ||
       AssetWatch_OverlapsRuns(Block, End, AssetWatch_FolderRuns, AssetWatch_FolderRunCount))
    {
        AssetWatch_FolderTouched = true;
    }

    for(uint32_t FileIndex = 0U; FileIndex < AssetWatch_FileCount; FileIndex++)
    {
        const AssetWatch_FileTypeDef *File = &AssetWatch_Files[FileIndex];
        uint32_t FileBlock = 0U;                /* The file's block where the run starts */

        if(File->RunCount > ASSET_WATCH_MAX_RUNS)
        {
            AssetWatch_TouchAssets(FileIndex, 0U, UINT32_MAX);
            continue;
        }

        for(uint32_t Run = 0U; Run < File->RunCount; Run++)
        {
            const uint32_t First = File->Runs[Run].Block;
            const uint32_t Last = First + File->Runs[Run].Count;

            if(AssetWatch_Overlaps(Block, End, First, File->Runs[Run].Count))
            {
                const uint32_t From = ((Block > First) ? Block : First) - First + FileBlock;
                const uint32_t To = ((End < Last) ? End : Last) - First + FileBlock;

                AssetWatch_TouchAssets(FileIndex, From * DISK_BLOCK_SIZE, To * DISK_BLOCK_SIZE);
            }

            FileBlock += File->Runs[Run].Count;
        }
    }
}

static bool AssetWatch_ListFolderRuns(void)
{
    FAT_DirectoryTypeDef Folder;
    uint32_t Hash;

    AssetWatch_FolderRunCount = 0U;

    return FAT_OpenDirectory(ASSET_FILE_FOLDER, &Folder) &&
           FAT_ListRuns(Folder.FirstCluster, 0U, AssetWatch_FolderRuns, ASSET_WATCH_MAX_FOLDER_RUNS, &AssetWatch_FolderRunCount, &Hash);
}

/* The file's directory entry still names the same first cluster and size. */
static bool AssetWatch_EntryUnchanged(const AssetWatch_FileTypeDef *Watched)
{
    FAT_DirectoryTypeDef Folder;
    FAT_FileTypeDef File;
    uint32_t Entry;
    bool Found;

    if(Watched->InAssetsFolder)
    {
        Found = FAT_OpenDirectory(ASSET_FILE_FOLDER, &Folder) && FAT_FindFileIn(&Folder, Watched->File.Name, &File, &Entry);
    }
    else
    {
        Found = FAT_FindFile(Watched->File.Name, &File, &Entry);
    }

    return Found && (File.FirstCluster == Watched->File.FirstCluster) && (File.Size == Watched->File.Size);
}

/* The file's cluster chain is the one it had. */
static bool AssetWatch_ChainUnchanged(AssetWatch_FileTypeDef *Watched)
{
    uint32_t Hash;
    uint32_t Count;

    return FAT_ListRuns(Watched->File.FirstCluster, Watched->File.Size, Watched->Runs, ASSET_WATCH_MAX_RUNS, &Count, &Hash) &&
           (Hash == Watched->ChainHash) && (Count == Watched->RunCount);
}

/* Check the asset's CRC, at most Budget bytes; returns the bytes used. */
static uint32_t AssetWatch_CheckData(AssetWatch_AssetTypeDef *Watched, uint32_t Budget)
{
    const uint32_t End = Watched->Source.Base + Watched->Source.AssetSize;
    uint32_t Used = 0U;

    while((Watched->State == ASSET_WATCH_CHECKING) && (Watched->CheckOffset < End) && (Used < Budget))
    {
        uint32_t Count = End - Watched->CheckOffset;

        Count = (Count > sizeof(AssetWatch_Buffer)) ? sizeof(AssetWatch_Buffer) : Count;
        Count = (Count > (Budget - Used)) ? (Budget - Used) : Count;

        if(!FAT_ReadWithCursor(&Watched->Source.File, &Watched->CheckCursor, Watched->CheckOffset, AssetWatch_Buffer, Count))
        {
            Watched->State = ASSET_WATCH_BAD;
            break;
        }

        Watched->CheckCrc = GameFile_UpdateCrc(Watched->CheckCrc, AssetWatch_Buffer, Count);
        Watched->CheckOffset += Count;
        Used += Count;
    }

    if((Watched->State == ASSET_WATCH_CHECKING) && (Watched->CheckOffset >= End))
    {
        Watched->State = (~Watched->CheckCrc == Watched->Source.FileCRC) ? ASSET_WATCH_GOOD : ASSET_WATCH_BAD;
    }

    return Used;
}

/* The watched file Source is in, added if need be; ASSET_WATCH_MAX_FILES when it can't be. */
static uint32_t AssetWatch_FindFile(const AssetWatch_SourceTypeDef *Source)
{
    AssetWatch_FileTypeDef *Watched;

    for(uint32_t Index = 0U; Index < AssetWatch_FileCount; Index++)
    {
        Watched = &AssetWatch_Files[Index];

        if((Watched->InAssetsFolder == Source->InAssetsFolder) && (Watched->File.FirstCluster == Source->File.FirstCluster) &&
           (Watched->File.Size == Source->File.Size) && (strncmp(Watched->File.Name, Source->File.Name, sizeof(Watched->File.Name)) == 0))
        {
            return Index;
        }
    }

    if(AssetWatch_FileCount >= ASSET_WATCH_MAX_FILES)
    {
        return ASSET_WATCH_MAX_FILES;
    }

    Watched = &AssetWatch_Files[AssetWatch_FileCount];
    memset(Watched, 0, sizeof(*Watched));
    Watched->File = Source->File;
    Watched->InAssetsFolder = Source->InAssetsFolder;

    if(!FAT_ListRuns(Source->File.FirstCluster, Source->File.Size, Watched->Runs, ASSET_WATCH_MAX_RUNS, &Watched->RunCount, &Watched->ChainHash))
    {
        return ASSET_WATCH_MAX_FILES;
    }

    if(Source->InAssetsFolder && (AssetWatch_FolderRunCount == 0U) && !AssetWatch_ListFolderRuns())
    {
        return ASSET_WATCH_MAX_FILES;
    }

    return AssetWatch_FileCount++;
}

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

bool AssetWatch_Add(const AssetWatch_SourceTypeDef *Source, AssetWatch_HandleTypeDef *Handle)
{
    AssetWatch_AssetTypeDef *Watched;
    uint32_t FileIndex;

    if((Source == NULL) || (Handle == NULL) || (AssetWatch_AssetCount >= ASSET_WATCH_MAX_ASSETS) ||
       (Source->Base > Source->File.Size) || (Source->AssetSize > (Source->File.Size - Source->Base)) ||
       !FAT_GetLayout(&AssetWatch_Layout))
    {
        return false;
    }

    FileIndex = AssetWatch_FindFile(Source);

    if(FileIndex >= ASSET_WATCH_MAX_FILES)
    {
        return false;
    }

    Watched = &AssetWatch_Assets[AssetWatch_AssetCount];
    memset(Watched, 0, sizeof(*Watched));
    Watched->Source = *Source;
    Watched->FileIndex = (uint8_t)FileIndex;
    Watched->State = ASSET_WATCH_GOOD;

    *Handle = (AssetWatch_HandleTypeDef)AssetWatch_AssetCount;
    AssetWatch_AssetCount++;
    Disk_SetWriteObserver(AssetWatch_NoteWrite);
    return true;
}

void AssetWatch_Reset(void)
{
    Disk_SetWriteObserver(NULL);
    AssetWatch_FileCount = 0U;
    AssetWatch_AssetCount = 0U;
    AssetWatch_FolderRunCount = 0U;
    AssetWatch_Written = false;
    AssetWatch_FatTouched = false;
    AssetWatch_FolderTouched = false;
}

void AssetWatch_ProcessWrites(void)
{
    bool FileBad[ASSET_WATCH_MAX_FILES];
    bool Fat;
    bool Folder;

    if(!AssetWatch_Written)
    {
        return;
    }

    Fat = AssetWatch_FatTouched;
    Folder = AssetWatch_FolderTouched;
    AssetWatch_Written = false;
    AssetWatch_FatTouched = false;
    AssetWatch_FolderTouched = false;

    /* What the FAT reader holds may be from before the writes. */
    (void)FAT_ForgetCache();

    for(uint32_t Index = 0U; Index < AssetWatch_FileCount; Index++)
    {
        AssetWatch_FileTypeDef *Watched = &AssetWatch_Files[Index];

        FileBad[Index] = (Folder && !AssetWatch_EntryUnchanged(Watched)) || (Fat && !AssetWatch_ChainUnchanged(Watched));
    }

    for(uint32_t Index = 0U; Index < AssetWatch_AssetCount; Index++)
    {
        AssetWatch_AssetTypeDef *Watched = &AssetWatch_Assets[Index];
        const bool DataTouched = Watched->DataTouched;

        Watched->DataTouched = false;

        if(Watched->State == ASSET_WATCH_BAD)
        {
            continue;
        }

        if(FileBad[Watched->FileIndex])
        {
            Watched->State = ASSET_WATCH_BAD;
            continue;
        }

        if(DataTouched)
        {
            /* From the start again, even if a check was under way. */
            Watched->State = ASSET_WATCH_CHECKING;
            Watched->CheckOffset = Watched->Source.Base + ASSET_WATCH_CRC_START;
            Watched->CheckCrc = GAME_FILE_CRC_START;
            memset(&Watched->CheckCursor, 0, sizeof(Watched->CheckCursor));
        }
    }

    if(Folder || Fat)
    {
        /* The folder may have moved or grown; an unreadable one makes every write a folder write. */
        if(!AssetWatch_ListFolderRuns())
        {
            AssetWatch_FolderRunCount = ASSET_WATCH_MAX_FOLDER_RUNS + 1U;
        }
    }
}

void AssetWatch_Service(void)
{
    uint32_t Budget = ASSET_WATCH_CHECK_BYTES_PER_SERVICE;

    AssetWatch_ProcessWrites();

    for(uint32_t Index = 0U; (Index < AssetWatch_AssetCount) && (Budget != 0U); Index++)
    {
        Budget -= AssetWatch_CheckData(&AssetWatch_Assets[Index], Budget);
    }
}

void AssetWatch_CheckNow(AssetWatch_HandleTypeDef Handle)
{
    AssetWatch_ProcessWrites();

    if(Handle < AssetWatch_AssetCount)
    {
        (void)AssetWatch_CheckData(&AssetWatch_Assets[Handle], UINT32_MAX);
    }
}

AssetWatch_StateTypeDef AssetWatch_GetState(AssetWatch_HandleTypeDef Handle)
{
    return (Handle < AssetWatch_AssetCount) ? (AssetWatch_StateTypeDef)AssetWatch_Assets[Handle].State : ASSET_WATCH_BAD;
}

void AssetWatch_MarkBad(AssetWatch_HandleTypeDef Handle)
{
    if(Handle < AssetWatch_AssetCount)
    {
        AssetWatch_Assets[Handle].State = ASSET_WATCH_BAD;
    }
}

const AssetWatch_SourceTypeDef *AssetWatch_GetSource(AssetWatch_HandleTypeDef Handle)
{
    return (Handle < AssetWatch_AssetCount) ? &AssetWatch_Assets[Handle].Source : NULL;
}
