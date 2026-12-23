/**
 * @file game_loader.c
 * @brief Loads a game file from the game disk into game memory and starts it.
 *
 * The file is read straight from the disk in pieces, so loading needs no
 * buffer the size of the game:
 *
 *   1. the first GAME_FILE_SUMMARY_BYTES: header, chunk table and INFO
 *   2. the whole file, to check its CRC
 *   3. the load image, into game memory, then the zeroed memory is cleared
 *   4. the relocations, a piece at a time, each adding the load address to
 *      one word of the image
 *   5. its assets: the shared ones its DEPS chunk names, and the private
 *      ones in its ASET chunk (asset_library.h)
 *
 * A game whose file still carries a bundle is not run until the bundle is
 * installed (bundle_install.h).
 */

#include "game_loader.h"

#include "bundle_install.h"
#include "game_api.h"
#include "game_memory.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* Private configuration                                                      */
/* -------------------------------------------------------------------------- */

/* Bytes read at a time while checking the CRC. */
#define GAME_LOADER_CHUNK_SIZE              (2048U)

/* Relocations read at a time. */
#define GAME_LOADER_RELOCATION_BATCH        (128U)

/* -------------------------------------------------------------------------- */
/* Private data                                                               */
/* -------------------------------------------------------------------------- */

static uint8_t GameLoader_Buffer[GAME_LOADER_CHUNK_SIZE] __attribute__((aligned(4)));

/* The game's assets, from its DEPS and ASET chunks. Kept out of the DTCM, which asset memory has. */
static GameFile_DependencyTypeDef GameLoader_Dependencies[GAME_FILE_MAX_DEPENDENCIES] __attribute__((section(".ahb_sram")));
static uint32_t GameLoader_DependencyCount;
static GameFile_FileEntryTypeDef GameLoader_PrivateEntries[GAME_FILE_MAX_PRIVATE_ASSETS] __attribute__((section(".ahb_sram")));
static AssetLibrary_PrivateTypeDef GameLoader_Private;
static FAT_FileTypeDef GameLoader_File;

_Static_assert(GAME_LOADER_CHUNK_SIZE >= GAME_FILE_SUMMARY_BYTES, "The buffer must hold a summary");
_Static_assert((GAME_LOADER_RELOCATION_BATCH * sizeof(uint32_t)) <= GAME_LOADER_CHUNK_SIZE, "Relocations must fit the buffer");

/* -------------------------------------------------------------------------- */
/* Private functions                                                          */
/* -------------------------------------------------------------------------- */

/* Reads the start of the file into the buffer; returns how many bytes it holds. */
static uint32_t GameLoader_ReadStart(const FAT_FileTypeDef *File)
{
    uint32_t Size = (File->Size < GAME_FILE_SUMMARY_BYTES) ? File->Size : GAME_FILE_SUMMARY_BYTES;

    return FAT_Read(File, 0U, GameLoader_Buffer, Size) ? Size : 0U;
}

/*
 * Reads the DEPS chunk, if any, into GameLoader_Dependencies. The buffer
 * holds the start of the file, as GameLoader_ReadStart() left it.
 */
static bool GameLoader_ReadDependencies(const FAT_FileTypeDef *File, uint32_t StartSize, const GameFile_HeaderTypeDef *Header)
{
    GameFile_ChunkTypeDef Chunk;
    GameFile_DependenciesTypeDef List;
    uint32_t Index;

    GameLoader_DependencyCount = 0U;

    if(!GameFile_FindChunk(GameLoader_Buffer, StartSize, Header, GAME_FILE_CHUNK_DEPENDENCIES, &Chunk))
    {
        return true;
    }

    /* GameFile_ReadSummary() checked the chunk lies in the file and holds the list header. */
    if(!FAT_Read(File, Chunk.Offset, &List, sizeof(List)) ||
       (List.EntrySize < sizeof(GameFile_DependencyTypeDef)) || ((List.EntrySize % 4U) != 0U) ||
       (List.Count > GAME_FILE_MAX_DEPENDENCIES) || (Chunk.Size != (sizeof(List) + (List.Count * List.EntrySize))))
    {
        return false;
    }

    for(Index = 0U; Index < List.Count; Index++)
    {
        GameFile_DependencyTypeDef *Dependency = &GameLoader_Dependencies[Index];

        if(!FAT_Read(File, Chunk.Offset + sizeof(List) + (Index * List.EntrySize), Dependency, sizeof(*Dependency)))
        {
            return false;
        }

        Dependency->Identifier[GAME_FILE_IDENTIFIER_SIZE - 1U] = '\0';
        Dependency->Name[GAME_FILE_NAME_SIZE - 1U] = '\0';
    }

    GameLoader_DependencyCount = List.Count;
    return true;
}

/* Reads the ASET chunk's table, if any, into GameLoader_Private. */
static bool GameLoader_ReadPrivateAssets(const FAT_FileTypeDef *File, uint32_t StartSize, const GameFile_HeaderTypeDef *Header)
{
    GameFile_ChunkTypeDef Chunk;
    GameFile_AssetsTypeDef List;

    memset(&GameLoader_Private, 0, sizeof(GameLoader_Private));
    GameLoader_File = *File;

    if(!GameFile_FindChunk(GameLoader_Buffer, StartSize, Header, GAME_FILE_CHUNK_ASSETS, &Chunk))
    {
        return true;
    }

    if(!FAT_Read(File, Chunk.Offset, &List, sizeof(List)) || (List.Count == 0U) || (List.Count > GAME_FILE_MAX_PRIVATE_ASSETS) ||
       (List.Reserved != 0U) || (Chunk.Size < (sizeof(List) + (List.Count * sizeof(GameFile_FileEntryTypeDef)))) ||
       !FAT_Read(File, Chunk.Offset + sizeof(List), GameLoader_PrivateEntries, List.Count * sizeof(GameFile_FileEntryTypeDef)))
    {
        return false;
    }

    GameLoader_Private.File = &GameLoader_File;
    GameLoader_Private.ChunkOffset = Chunk.Offset;
    GameLoader_Private.ChunkSize = Chunk.Size;
    GameLoader_Private.Entries = GameLoader_PrivateEntries;
    GameLoader_Private.Count = List.Count;
    return true;
}

static GameFile_ResultTypeDef GameLoader_CheckCrc(const FAT_FileTypeDef *File, const GameFile_HeaderTypeDef *Header)
{
    uint32_t Offset = offsetof(GameFile_HeaderTypeDef, FileCRC) + sizeof(Header->FileCRC);
    uint32_t State = GAME_FILE_CRC_START;

    /* Anything after FileSize is a bundle, or ignored. */
    if(Header->FileSize > File->Size)
    {
        return GAME_FILE_DAMAGED;
    }

    while(Offset < Header->FileSize)
    {
        uint32_t Count = Header->FileSize - Offset;

        Count = (Count > GAME_LOADER_CHUNK_SIZE) ? GAME_LOADER_CHUNK_SIZE : Count;

        if(!FAT_Read(File, Offset, GameLoader_Buffer, Count))
        {
            return GAME_FILE_DAMAGED;
        }

        State = GameFile_UpdateCrc(State, GameLoader_Buffer, Count);
        Offset += Count;
    }

    return (~State == Header->FileCRC) ? GAME_FILE_OK : GAME_FILE_DAMAGED;
}

static bool GameLoader_Relocate(const FAT_FileTypeDef *File, const GameFile_ChunkTypeDef *Chunk, uint8_t *Image, uint32_t ImageSize)
{
    const uint32_t Base = (uint32_t)(uintptr_t)Image;
    const uint32_t Count = Chunk->Size / sizeof(uint32_t);
    uint32_t Done = 0U;

    while(Done < Count)
    {
        uint32_t Batch = Count - Done;
        uint32_t Index;

        Batch = (Batch > GAME_LOADER_RELOCATION_BATCH) ? GAME_LOADER_RELOCATION_BATCH : Batch;

        if(!FAT_Read(File, Chunk->Offset + (Done * sizeof(uint32_t)), GameLoader_Buffer, Batch * sizeof(uint32_t)))
        {
            return false;
        }

        for(Index = 0U; Index < Batch; Index++)
        {
            uint32_t Entry;
            uint32_t Offset;
            uint32_t Word;

            memcpy(&Entry, &GameLoader_Buffer[Index * sizeof(uint32_t)], sizeof(Entry));
            Offset = Entry & GAME_FILE_RELOCATION_OFFSET_MASK;

            if(((Entry >> GAME_FILE_RELOCATION_TYPE_SHIFT) != GAME_FILE_RELOCATION_ABSOLUTE_32) ||
               (Offset > (ImageSize - sizeof(Word))))
            {
                return false;
            }

            /* Words need not be aligned, so go through memcpy. */
            memcpy(&Word, &Image[Offset], sizeof(Word));
            Word += Base;
            memcpy(&Image[Offset], &Word, sizeof(Word));
        }

        Done += Batch;
    }

    return true;
}

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

uint32_t GameLoader_GetAvailableMemory(void)
{
    return GameMemory_GetSize();
}

GameFile_ResultTypeDef GameLoader_ReadSummary(const FAT_FileTypeDef *File, GameFile_SummaryTypeDef *Summary,
                                              AssetLibrary_ProblemTypeDef *AssetProblem)
{
    const uint32_t Size = GameLoader_ReadStart(File);
    GameFile_ResultTypeDef Result;

    if(Size == 0U)
    {
        memset(Summary, 0, sizeof(*Summary));
        return GAME_FILE_DAMAGED;
    }

    Result = GameFile_ReadSummary(GameLoader_Buffer, Size, Summary);

    if(Result != GAME_FILE_OK)
    {
        return Result;
    }

    Result = GameFile_CheckCompatibility(Summary, GameLoader_GetAvailableMemory());

    if(Result != GAME_FILE_OK)
    {
        return Result;
    }

    if(Summary->Header.FileSize > File->Size)
    {
        return GAME_FILE_DAMAGED;
    }

    /* Its bundle first: the assets it carries may be what it needs. */
    if(BundleInstall_IsWaiting(File, Summary->Header.FileSize))
    {
        return BundleInstall_LacksRoom(File) ? GAME_FILE_INSTALL_NO_ROOM : GAME_FILE_INSTALL_WAITING;
    }

    /* BundleInstall_IsWaiting() read nothing into the buffer, which still holds the start of the file. */
    if(!GameLoader_ReadDependencies(File, Size, &Summary->Header) || !GameLoader_ReadPrivateAssets(File, Size, &Summary->Header))
    {
        return GAME_FILE_DAMAGED;
    }

    return AssetLibrary_Check(GameLoader_Dependencies, GameLoader_DependencyCount, &GameLoader_Private, AssetProblem) ?
           GAME_FILE_OK : GAME_FILE_ASSET_PROBLEM;
}

GameFile_ResultTypeDef GameLoader_Load(const FAT_FileTypeDef *File, const AppManager_AppTypeDef **Application,
                                       AssetLibrary_ProblemTypeDef *AssetProblem)
{
    uint8_t *Memory = GameMemory_GetAddress();
    const uint32_t MemorySize = GameMemory_GetSize();
    GameFile_SummaryTypeDef Summary;
    GameFile_ChunkTypeDef CodeChunk;
    GameFile_ChunkTypeDef RelocationChunk;
    GameFile_CodeTypeDef Code;
    GameAPI_EntryTypeDef Entry;
    const AppManager_AppTypeDef *Loaded;
    GameFile_ResultTypeDef Result;
    uint32_t Size;

    *Application = NULL;
    AssetLibrary_Unload();

    Result = GameLoader_ReadSummary(File, &Summary, AssetProblem);

    if(Result != GAME_FILE_OK)
    {
        return Result;
    }

    /* The summary read left the start of the file in the buffer. */
    Size = (File->Size < GAME_FILE_SUMMARY_BYTES) ? File->Size : GAME_FILE_SUMMARY_BYTES;

    if(!GameFile_FindChunk(GameLoader_Buffer, Size, &Summary.Header, GAME_FILE_CHUNK_CODE, &CodeChunk) ||
       !GameFile_FindChunk(GameLoader_Buffer, Size, &Summary.Header, GAME_FILE_CHUNK_RELOCATIONS, &RelocationChunk) ||
       (CodeChunk.Size < sizeof(Code)) ||
       !FAT_Read(File, CodeChunk.Offset, &Code, sizeof(Code)))
    {
        return GAME_FILE_DAMAGED;
    }

    if((Code.ImageSize != (CodeChunk.Size - sizeof(Code))) || (Code.ImageSize < sizeof(uint32_t)) ||
       (Code.EntryOffset >= Code.ImageSize) || ((Code.EntryOffset & 1U) == 0U) ||
       (Code.Alignment == 0U) || ((Code.Alignment & (Code.Alignment - 1U)) != 0U))
    {
        return GAME_FILE_DAMAGED;
    }

    if((Code.Alignment > GAME_MEMORY_ALIGNMENT) || (Code.ZeroSize > MemorySize) || (Code.ImageSize > (MemorySize - Code.ZeroSize)))
    {
        return GAME_FILE_TOO_LARGE;
    }

    Result = GameLoader_CheckCrc(File, &Summary.Header);

    if(Result != GAME_FILE_OK)
    {
        return Result;
    }

    if(!FAT_Read(File, CodeChunk.Offset + sizeof(Code), Memory, Code.ImageSize))
    {
        return GAME_FILE_DAMAGED;
    }

    memset(&Memory[Code.ImageSize], 0, Code.ZeroSize);

    if(!GameLoader_Relocate(File, &RelocationChunk, Memory, Code.ImageSize))
    {
        /* Leave nothing that looks runnable behind. */
        memset(Memory, 0, Code.ImageSize);
        return GAME_FILE_DAMAGED;
    }

    /* Before the entry point, so the game can fetch its assets from the start. */
    if(!AssetLibrary_Load(GameLoader_Dependencies, GameLoader_DependencyCount, &GameLoader_Private, AssetProblem))
    {
        memset(Memory, 0, Code.ImageSize);
        return GAME_FILE_ASSET_PROBLEM;
    }

    GameMemory_PrepareCode(Memory, Code.ImageSize + Code.ZeroSize);

    /* The entry offset carries the Thumb bit, so this is a callable address. */
    Entry = (GameAPI_EntryTypeDef)(uintptr_t)((uintptr_t)Memory + Code.EntryOffset);
    GameAPI_SetGame(Summary.Info.Identifier);
    Loaded = Entry(&GameAPI_Firmware);

    if((Loaded == NULL) ||
       ((const uint8_t *)Loaded < Memory) || ((const uint8_t *)(Loaded + 1) > &Memory[Code.ImageSize + Code.ZeroSize]) ||
       (Loaded->Init == NULL) || (Loaded->Render == NULL) ||
       ((Loaded->Palette != NULL) &&
        ((Loaded->PaletteCount == 0U) || (Loaded->PaletteCount > APP_MANAGER_SPLASH_PALETTE_ENTRY_COUNT) ||
         ((const uint8_t *)Loaded->Palette < Memory) ||
         ((const uint8_t *)&Loaded->Palette[Loaded->PaletteCount] > &Memory[Code.ImageSize + Code.ZeroSize]))))
    {
        GameAPI_SetGame(NULL);
        AssetLibrary_Unload();
        return GAME_FILE_REFUSED;
    }

    /* Shared sprites' standard colours, in the colours this game has. */
    AssetLibrary_MatchColours(Loaded->Palette, Loaded->PaletteCount);

    *Application = Loaded;
    return GAME_FILE_OK;
}
