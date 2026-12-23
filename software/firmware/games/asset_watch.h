/**
 * @file asset_watch.h
 * @brief Keeps watch over the asset files a game reads from the drive while it
 *        runs: long sounds (clip_stream.h) and large fonts (font_stream.h).
 *
 * While a game runs, a computer may still write to the drive. Every write is
 * noted (Disk_SetWriteObserver()) and sorted by what it touches:
 *   - the FAT:                 every watched file's cluster chain is followed
 *                              again and must be unchanged;
 *   - a directory:             every watched file's entry is found again and
 *                              must name the same first cluster and size;
 *   - a watched file's data:   that file's CRC is checked again, a little at a
 *                              time (ASSET_WATCH_CHECK_BYTES_PER_SERVICE), or
 *                              all at once with AssetWatch_CheckNow();
 *   - anything else:           nothing to do.
 *
 * A file is GOOD (may be read), CHECKING (its data was written to: nothing
 * read from it may be used until the check passes) or BAD (failed a check, or
 * a read of it failed: never read again). Every function runs in the main
 * loop.
 */

#ifndef ASSET_WATCH_H
#define ASSET_WATCH_H

#include "fat_reader.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Files watched at once: every streamed sample and every streamed font. */
#define ASSET_WATCH_MAX_FILES               (24U)

/** Runs of blocks remembered per file; a file in more pieces is checked again after any data write. */
#define ASSET_WATCH_MAX_RUNS                (32U)

/** Bytes of CRC checking done per AssetWatch_Service() call. */
#define ASSET_WATCH_CHECK_BYTES_PER_SERVICE (32768U)

typedef enum
{
    ASSET_WATCH_GOOD = 0,                   /* May be read */
    ASSET_WATCH_CHECKING,                   /* Its data was written to: its CRC is being checked */
    ASSET_WATCH_BAD                         /* Failed a check: never read again */
} AssetWatch_StateTypeDef;

/** Where a watched asset is, as the asset library found it. */
typedef struct
{
    FAT_FileTypeDef File;                   /* The asset file, or for a private asset the game file */
    bool InAssetsFolder;                    /* File is in ASSETS rather than the root folder */
    uint32_t Base;                          /* Where the asset file starts in File */
    uint32_t AssetSize;                     /* The asset file's size */
    uint32_t FileCRC;                       /* The asset file's CRC, as its header gives it */
} AssetWatch_SourceTypeDef;

/** A watched file. */
typedef uint8_t AssetWatch_HandleTypeDef;

/**
 * @brief Start watching a file.
 * @return false when it can't be watched (its chain or folder unreadable, or too many files).
 */
bool AssetWatch_Add(const AssetWatch_SourceTypeDef *Source, AssetWatch_HandleTypeDef *Handle);

/** @brief Stop watching every file, when the game's assets are unloaded. */
void AssetWatch_Reset(void);

/** @brief Look at the writes since the last call. Cheap when there were none. */
void AssetWatch_ProcessWrites(void);

/** @brief Process writes, then do up to ASSET_WATCH_CHECK_BYTES_PER_SERVICE bytes of CRC checks. */
void AssetWatch_Service(void);

/** @brief Process writes, then finish the file's check if one is under way. */
void AssetWatch_CheckNow(AssetWatch_HandleTypeDef Handle);

/** @brief The file's state. */
AssetWatch_StateTypeDef AssetWatch_GetState(AssetWatch_HandleTypeDef Handle);

/** @brief A read of the file failed or gave impossible data: never read it again. */
void AssetWatch_MarkBad(AssetWatch_HandleTypeDef Handle);

/** @brief The file being watched. */
const AssetWatch_SourceTypeDef *AssetWatch_GetSource(AssetWatch_HandleTypeDef Handle);

#ifdef __cplusplus
}
#endif

#endif /* ASSET_WATCH_H */
