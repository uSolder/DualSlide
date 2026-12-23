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
    ASSET_LIBRARY_DAMAGED,                  /* Installed, but the file is damaged */
    ASSET_LIBRARY_NEEDS_NEWER_FIRMWARE,     /* Installed, but made for newer firmware */
    ASSET_LIBRARY_TOO_LARGE                 /* Together, more than asset memory holds */
} AssetLibrary_ResultTypeDef;

/**
 * @brief A problem with a game's assets, for the launcher to explain.
 */
typedef struct
{
    AssetLibrary_ResultTypeDef Result;
    GameFile_DependencyTypeDef Dependency;  /* The asset concerned, unless ASSET_LIBRARY_TOO_LARGE */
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
    AssetFile_VersionTypeDef Version;
    uint32_t FileCRC;
    uint32_t DataOffset;
    uint32_t DataSize;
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
 * @brief Decide whether a game's assets are installed and fit in asset memory.
 *
 * @param Dependencies From the game's DEPS chunk.
 * @param Count        Number of dependencies.
 * @param Problem      Receives the first problem found; may be NULL.
 *
 * @return true when the game can be loaded with its assets.
 */
bool AssetLibrary_Check(const GameFile_DependencyTypeDef *Dependencies, uint32_t Count, AssetLibrary_ProblemTypeDef *Problem);

/**
 * @brief Load a game's assets into asset memory, replacing any loaded before.
 *
 * Checks each file's CRC and its data's layout.
 *
 * @return true on success. Nothing is loaded after a failure.
 */
bool AssetLibrary_Load(const GameFile_DependencyTypeDef *Dependencies, uint32_t Count, AssetLibrary_ProblemTypeDef *Problem);

/**
 * @brief Forget the loaded assets. Call when the game is unloaded.
 */
void AssetLibrary_Unload(void);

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
