/**
 * @file asset_library.h
 * @brief The assets installed in the ASSETS folder, and those loaded for the
 *        game in game memory.
 *
 * The library lists the asset files (asset_file.h) whenever the games are
 * listed. A game names the assets it needs in its DEPS chunk; before the game
 * is offered they are checked against the list, and when it is loaded they
 * are loaded into asset memory, where Assets_Get*() (assets.h) find them.
 *
 * Every function must be called from the main loop (disk.h).
 */

#ifndef ASSET_LIBRARY_H
#define ASSET_LIBRARY_H

#include "asset_file.h"
#include "fat_reader.h"
#include "game_file.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Most assets listed at once. */
#define ASSET_LIBRARY_MAX_ASSETS            (64U)

/**
 * @brief Why a game's assets cannot be used.
 */
typedef enum
{
    ASSET_LIBRARY_OK = 0,
    ASSET_LIBRARY_MISSING,                  /* Not installed, or only in an unsuitable version */
    ASSET_LIBRARY_DAMAGED,                  /* Installed but damaged, or a private asset damaged */
    ASSET_LIBRARY_NEEDS_NEWER_FIRMWARE,     /* Installed, but made for newer firmware */
    ASSET_LIBRARY_TOO_LARGE                 /* Together, more than asset memory holds */
} AssetLibrary_ResultTypeDef;

/**
 * @brief A problem with a game's assets, for the launcher to explain.
 */
typedef struct
{
    AssetLibrary_ResultTypeDef Result;
    bool Private;                           /* The game's own assets, rather than a shared one */
    GameFile_DependencyTypeDef Dependency;  /* The shared asset concerned, unless Private or ASSET_LIBRARY_TOO_LARGE */
    uint32_t MemoryNeeded;                  /* ASSET_LIBRARY_TOO_LARGE: bytes all the game's assets need */
} AssetLibrary_ProblemTypeDef;

/**
 * @brief One installed asset.
 */
typedef struct
{
    FAT_FileTypeDef File;
    char Identifier[GAME_FILE_IDENTIFIER_SIZE];
    uint32_t Type;                          /* ASSET_FILE_TYPE_* */
    uint16_t TypeVersion;
    AssetFile_VersionTypeDef Version;
    uint32_t FileCRC;
    uint32_t DataOffset;
    uint32_t DataSize;
    uint32_t LoadedSize;                    /* Bytes it takes in asset memory */
    uint32_t PackedSize;                    /* RLE images: packed bytes, which need room while loading */
    AssetFile_ResultTypeDef Result;         /* ASSET_FILE_OK, or why it cannot be used */
} AssetLibrary_AssetTypeDef;

/**
 * @brief List the assets in the ASSETS folder afresh.
 *
 * The filesystem must be mounted (FAT_Mount()). Asset files are the folder's
 * .DSA files that are not hidden. Where several copies share an identifier
 * and major version, only the newest usable one is kept. Unloads any loaded
 * assets.
 *
 * @return Number of assets listed.
 */
uint16_t AssetLibrary_Scan(void);

/** @brief Return the number of assets listed. */
uint16_t AssetLibrary_GetCount(void);

/** @brief Return a listed asset, or NULL for an index past the end. */
const AssetLibrary_AssetTypeDef *AssetLibrary_GetAsset(uint16_t Index);

/** @brief Return the bytes of asset memory, for all of one game's assets. */
uint32_t AssetLibrary_GetMemorySize(void);

/**
 * @brief A game's private assets: the table of its ASET chunk.
 */
typedef struct
{
    const FAT_FileTypeDef *File;                    /* The game file */
    uint32_t ChunkOffset;                           /* Where the ASET chunk starts in it */
    uint32_t ChunkSize;
    const GameFile_FileEntryTypeDef *Entries;       /* Offsets from the start of the chunk */
    uint32_t Count;
} AssetLibrary_PrivateTypeDef;

/**
 * @brief Decide whether a game's assets are usable and fit in asset memory.
 *
 * Shared assets must be installed; private ones are read from the game file.
 *
 * @param Dependencies From the game's DEPS chunk.
 * @param Count        Number of dependencies.
 * @param Private      The game's private assets; may be NULL.
 * @param Problem      Receives the first problem found; may be NULL.
 *
 * @return true when the game can be loaded with its assets.
 */
bool AssetLibrary_Check(const GameFile_DependencyTypeDef *Dependencies, uint32_t Count, const AssetLibrary_PrivateTypeDef *Private,
                        AssetLibrary_ProblemTypeDef *Problem);

/**
 * @brief Load a game's assets into asset memory, replacing any loaded before.
 *
 * Checks each shared asset's CRC (the game's own CRC covers its private
 * ones) and every asset's data, unpacking images.
 *
 * @return true on success. Nothing is loaded after a failure.
 */
bool AssetLibrary_Load(const GameFile_DependencyTypeDef *Dependencies, uint32_t Count, const AssetLibrary_PrivateTypeDef *Private,
                       AssetLibrary_ProblemTypeDef *Problem);

/**
 * @brief Give each loaded standard-colour sprite the nearest colours of the
 *        game's palette (docs/file-formats.md, section 4.1). Call once the
 *        game has given its palette, before it runs.
 *
 * @param Palette The game's colours, or NULL for the standard palette.
 * @param Count   Colours in Palette, 1 to 256.
 */
void AssetLibrary_MatchColours(const uint32_t *Palette, uint32_t Count);

/**
 * @brief Forget the loaded assets. Call when the game is unloaded.
 */
void AssetLibrary_Unload(void);

/**
 * @brief Keep streamed sounds playing and check what a computer wrote to the
 *        files of assets read from the drive. Call every frame, in the main loop.
 */
void AssetLibrary_Service(void);

/**
 * @brief Explain an asset problem to the player.
 *
 * @param Problem  From AssetLibrary_Check() or AssetLibrary_Load().
 * @param GameName The game's name.
 * @param Title    Receives a short heading.
 * @param Detail   Receives a sentence or two saying what to do.
 */
void AssetLibrary_DescribeProblem(const AssetLibrary_ProblemTypeDef *Problem, const char *GameName,
                                  char Title[GAME_FILE_MESSAGE_SIZE], char Detail[GAME_FILE_MESSAGE_SIZE]);

#ifdef __cplusplus
}
#endif

#endif /* ASSET_LIBRARY_H */
