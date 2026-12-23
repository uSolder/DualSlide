/**
 * @file asset_watch.c
 * @brief Keeps watch over asset files read from the drive while a game runs
 *        (asset_watch.h).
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

/* -------------------------------------------------------------------------- */
/* Private types                                                              */
/* -------------------------------------------------------------------------- */

typedef struct
{
    AssetWatch_SourceTypeDef Source;
    uint32_t ChainHash;
    uint32_t RunCount;                      /* More than ASSET_WATCH_MAX_RUNS: any data write touches it */
    FAT_RunTypeDef Runs[ASSET_WATCH_MAX_RUNS];
    uint8_t State;                          /* AssetWatch_StateTypeDef */
    bool DataTouched;
    uint32_t CheckOffset;
    uint32_t CheckCrc;
    FAT_CursorTypeDef CheckCursor;
} AssetWatch_FileTypeDef;

/* -------------------------------------------------------------------------- */
/* Private data                                                               */
/* -------------------------------------------------------------------------- */

static AssetWatch_FileTypeDef AssetWatch_Files[ASSET_WATCH_MAX_FILES] ASSET_WATCH_MEMORY;
static uint8_t AssetWatch_Buffer[ASSET_WATCH_CHECK_CHUNK] ASSET_WATCH_MEMORY __attribute__((aligned(4)));
static uint32_t AssetWatch_FileCount;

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

    for(uint32_t Index = 0U; Index < AssetWatch_FileCount; Index++)
    {
        AssetWatch_FileTypeDef *File = &AssetWatch_Files[Index];

        if((File->RunCount > ASSET_WATCH_MAX_RUNS) || AssetWatch_OverlapsRuns(Block, End, File->Runs, File->RunCount))
        {
            File->DataTouched = true;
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

    if(Watched->Source.InAssetsFolder)
    {
        Found = FAT_OpenDirectory(ASSET_FILE_FOLDER, &Folder) && FAT_FindFileIn(&Folder, Watched->Source.File.Name, &File, &Entry);
    }
    else
    {
        Found = FAT_FindFile(Watched->Source.File.Name, &File, &Entry);
    }

    return Found && (File.FirstCluster == Watched->Source.File.FirstCluster) && (File.Size == Watched->Source.File.Size);
}

/* The file's cluster chain is the one it had. */
static bool AssetWatch_ChainUnchanged(AssetWatch_FileTypeDef *Watched)
{
    uint32_t Hash;
    uint32_t Count;

    return FAT_ListRuns(Watched->Source.File.FirstCluster, Watched->Source.File.Size, Watched->Runs, ASSET_WATCH_MAX_RUNS, &Count, &Hash) &&
           (Hash == Watched->ChainHash) && (Count == Watched->RunCount);
}

/* Check the file's CRC, at most Budget bytes; returns the bytes used. */
static uint32_t AssetWatch_CheckData(AssetWatch_FileTypeDef *Watched, uint32_t Budget)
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

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

bool AssetWatch_Add(const AssetWatch_SourceTypeDef *Source, AssetWatch_HandleTypeDef *Handle)
{
    AssetWatch_FileTypeDef *Watched;

    if((Source == NULL) || (Handle == NULL) || (AssetWatch_FileCount >= ASSET_WATCH_MAX_FILES) ||
       (Source->Base > Source->File.Size) || (Source->AssetSize > (Source->File.Size - Source->Base)) ||
       !FAT_GetLayout(&AssetWatch_Layout))
    {
        return false;
    }

    Watched = &AssetWatch_Files[AssetWatch_FileCount];
    memset(Watched, 0, sizeof(*Watched));
    Watched->Source = *Source;
    Watched->State = ASSET_WATCH_GOOD;

    if(!FAT_ListRuns(Source->File.FirstCluster, Source->File.Size, Watched->Runs, ASSET_WATCH_MAX_RUNS, &Watched->RunCount, &Watched->ChainHash))
    {
        return false;
    }

    if(Source->InAssetsFolder && (AssetWatch_FolderRunCount == 0U) && !AssetWatch_ListFolderRuns())
    {
        return false;
    }

    *Handle = (AssetWatch_HandleTypeDef)AssetWatch_FileCount;
    AssetWatch_FileCount++;
    Disk_SetWriteObserver(AssetWatch_NoteWrite);
    return true;
}

void AssetWatch_Reset(void)
{
    Disk_SetWriteObserver(NULL);
    AssetWatch_FileCount = 0U;
    AssetWatch_FolderRunCount = 0U;
    AssetWatch_Written = false;
    AssetWatch_FatTouched = false;
    AssetWatch_FolderTouched = false;
}

void AssetWatch_ProcessWrites(void)
{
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
        const bool DataTouched = Watched->DataTouched;

        Watched->DataTouched = false;

        if(Watched->State == ASSET_WATCH_BAD)
        {
            continue;
        }

        if((Folder && !AssetWatch_EntryUnchanged(Watched)) || (Fat && !AssetWatch_ChainUnchanged(Watched)))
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

    for(uint32_t Index = 0U; (Index < AssetWatch_FileCount) && (Budget != 0U); Index++)
    {
        Budget -= AssetWatch_CheckData(&AssetWatch_Files[Index], Budget);
    }
}

void AssetWatch_CheckNow(AssetWatch_HandleTypeDef Handle)
{
    AssetWatch_ProcessWrites();

    if(Handle < AssetWatch_FileCount)
    {
        (void)AssetWatch_CheckData(&AssetWatch_Files[Handle], UINT32_MAX);
    }
}

AssetWatch_StateTypeDef AssetWatch_GetState(AssetWatch_HandleTypeDef Handle)
{
    return (Handle < AssetWatch_FileCount) ? (AssetWatch_StateTypeDef)AssetWatch_Files[Handle].State : ASSET_WATCH_BAD;
}

void AssetWatch_MarkBad(AssetWatch_HandleTypeDef Handle)
{
    if(Handle < AssetWatch_FileCount)
    {
        AssetWatch_Files[Handle].State = ASSET_WATCH_BAD;
    }
}

const AssetWatch_SourceTypeDef *AssetWatch_GetSource(AssetWatch_HandleTypeDef Handle)
{
    return (Handle < AssetWatch_FileCount) ? &AssetWatch_Files[Handle].Source : NULL;
}
