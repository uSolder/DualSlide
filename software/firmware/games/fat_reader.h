/**
 * @file fat_reader.h
 * @brief Reads files from the FAT12 or FAT16 filesystem on the game disk.
 *
 * Limited to what the firmware needs: the files in the root directory and in
 * the root's subdirectories (such as ASSETS). The host writes to the disk,
 * through the USB drive. The firmware changes it only while the host cannot
 * be using the drive or is about to lose it: DSINFO.TXT, FIRMWARE.BIN once
 * installed, and bundles (bundle_install.h). Every change is ordered so that
 * power lost part way leaves a usable filesystem, at worst with clusters no
 * file reaches, which FAT_ReclaimLostClusters() gives back.
 *
 * Every function must be called from the main loop (disk.h).
 */

#ifndef FAT_READER_H
#define FAT_READER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Length of a short (8.3) name as text, such as "PONG.DSG", with its terminator. */
#define FAT_READER_NAME_SIZE                (13U)

/**
 * @brief A file in the root directory.
 */
typedef struct
{
    char Name[FAT_READER_NAME_SIZE];        /* Short name, such as "PONG.DSG" */
    uint8_t Attributes;                     /* FAT_READER_ATTRIBUTE_* */
    uint32_t FirstCluster;
    uint32_t Size;                          /* Bytes */
} FAT_FileTypeDef;

#define FAT_READER_ATTRIBUTE_READ_ONLY      (0x01U)
#define FAT_READER_ATTRIBUTE_HIDDEN         (0x02U)
#define FAT_READER_ATTRIBUTE_SYSTEM         (0x04U)

/**
 * @brief A directory whose files can be listed: the root, or one inside it.
 */
typedef struct
{
    uint32_t FirstCluster;                  /* 0 for the root directory */
} FAT_DirectoryTypeDef;

/**
 * @brief Read the filesystem's layout from the disk.
 *
 * Call again whenever the host may have changed the disk.
 *
 * @return true when the disk holds a FAT12 or FAT16 filesystem.
 */
bool FAT_Mount(void);

/**
 * @brief Find the next file in the root directory.
 *
 * Directories, the volume label and deleted entries are skipped.
 *
 * @param Position Where to look from; start at 0. Advanced past the file found.
 * @param File     Receives the file.
 *
 * @return true when a file was found; false at the end of the directory.
 */
bool FAT_NextFile(uint32_t *Position, FAT_FileTypeDef *File);

/**
 * @brief Find a directory in the root directory by its short name.
 *
 * @param Name      Short name, such as "ASSETS"; case is ignored.
 * @param Directory Receives the directory.
 *
 * @return true when the directory exists.
 */
bool FAT_OpenDirectory(const char *Name, FAT_DirectoryTypeDef *Directory);

/**
 * @brief Find the next file in a directory, as FAT_NextFile() does in the root.
 *
 * @param Directory From FAT_OpenDirectory().
 * @param Position  Where to look from; start at 0. Advanced past the file found.
 * @param File      Receives the file.
 *
 * @return true when a file was found; false at the end of the directory.
 */
bool FAT_NextFileIn(const FAT_DirectoryTypeDef *Directory, uint32_t *Position, FAT_FileTypeDef *File);

/**
 * @brief Read bytes from a file.
 *
 * Reading onwards from where the last read of the same file ended is fast;
 * reading anywhere else follows the file's clusters from its start.
 *
 * @param File   From FAT_NextFile().
 * @param Offset Byte to start at.
 * @param Data   Receives Size bytes.
 * @param Size   Number of bytes; Offset + Size must not pass the end of the file.
 *
 * @return true on success.
 */
bool FAT_Read(const FAT_FileTypeDef *File, uint32_t Offset, void *Data, uint32_t Size);

/**
 * @brief Find a file in the root directory by its short name.
 *
 * @param Name  Such as "FIRMWARE.BIN", in any case.
 * @param File  Receives the file.
 * @param Entry Receives its place in the root directory, for FAT_DeleteFile().
 */
bool FAT_FindFile(const char *Name, FAT_FileTypeDef *File, uint32_t *Entry);

/**
 * @brief Find a file in a directory by its short name, as FAT_FindFile() does in the root.
 */
bool FAT_FindFileIn(const FAT_DirectoryTypeDef *Directory, const char *Name, FAT_FileTypeDef *File, uint32_t *Entry);

/**
 * @brief Read the file at a directory entry afresh.
 *
 * @return false when the entry holds no file.
 */
bool FAT_GetEntry(const FAT_DirectoryTypeDef *Directory, uint32_t Entry, FAT_FileTypeDef *File);

/**
 * @brief Delete a file from the root directory, with its long name, and free
 *        its clusters in every FAT.
 *
 * @param Entry From FAT_FindFile().
 */
bool FAT_DeleteFile(uint32_t Entry);

/** @brief Delete a file from a directory, as FAT_DeleteFile() does in the root. */
bool FAT_DeleteFileIn(const FAT_DirectoryTypeDef *Directory, uint32_t Entry);

/**
 * @brief Give a file a new short name, such as "AFCFB2E2DSA" in directory form.
 *
 * Only for files without a long name, such as those the firmware creates.
 */
bool FAT_RenameIn(const FAT_DirectoryTypeDef *Directory, uint32_t Entry, const char ShortName[11]);

/**
 * @brief Cut a file back to Size bytes (at least 1) and free the clusters past it.
 *
 * The size is written first, so a file cut off part way is whole, with a
 * chain that runs on; FAT_ReclaimLostClusters() cuts that back.
 */
bool FAT_TruncateIn(const FAT_DirectoryTypeDef *Directory, uint32_t Entry, uint32_t Size);

/**
 * @brief Create an empty directory in the root directory.
 *
 * @param ShortName Directory form, such as "ASSETS     ".
 * @param Directory Receives the new directory.
 */
bool FAT_CreateDirectory(const char ShortName[11], FAT_DirectoryTypeDef *Directory);

/**
 * @brief Supplies a new file's contents: Size bytes from Offset into Data.
 *
 * @return false to give up; the new file is not created.
 */
typedef bool (*FAT_SourceTypeDef)(void *Context, uint32_t Offset, void *Data, uint32_t Size);

/**
 * @brief Create a file in a directory, its contents read from Source.
 *
 * The clusters are written first and the directory entry last, so until the
 * entry is written the file does not exist. A full subdirectory grows.
 *
 * @param Entry Receives the new file's place in the directory; may be NULL.
 * @return false when the directory or the disk is full, or Source gave up.
 */
bool FAT_CreateFileFrom(const FAT_DirectoryTypeDef *Directory, const char ShortName[11], uint8_t Attributes, uint32_t Size,
                        FAT_SourceTypeDef Source, void *Context, FAT_FileTypeDef *File, uint32_t *Entry);

/**
 * @brief Create a file in the root directory.
 *
 * @param ShortName  The 11-character directory form, such as "DSINFO  TXT".
 * @param Attributes FAT_READER_ATTRIBUTE_*.
 * @param Data       The contents; the rest of the last cluster is zeroed.
 * @param Size       Bytes.
 * @param File       Receives the new file.
 * @return false when the root directory or the disk is full.
 */
bool FAT_CreateFile(const char ShortName[11], uint8_t Attributes, const void *Data, uint32_t Size, FAT_FileTypeDef *File);

/**
 * @brief Free clusters that no file or directory reaches, and cut back chains
 *        that run on past their file's size.
 *
 * Reads the whole directory tree first. If anything in it is wrong (an
 * unreadable directory, a chain that breaks off, a cluster two files share,
 * a chain too short for its file), it changes nothing and returns false.
 *
 * @param Freed Receives the number of clusters freed.
 */
bool FAT_ReclaimLostClusters(uint32_t *Freed);

/** @brief Bytes in a cluster, or 0 when nothing is mounted. */
uint32_t FAT_GetClusterBytes(void);

/** Where a reader is in a file, kept by the caller so several readers can each continue where they were. */
typedef struct
{
    uint32_t FirstCluster;                  /* 0: not yet set; the next read starts from the first cluster */
    uint32_t ClusterIndex;
    uint32_t Cluster;
} FAT_CursorTypeDef;

/**
 * @brief FAT_Read(), continuing from Cursor rather than from the file's start.
 *
 * Clear Cursor to zeros before the first read, and whenever the file's
 * cluster chain may have changed.
 */
bool FAT_ReadWithCursor(const FAT_FileTypeDef *File, FAT_CursorTypeDef *Cursor, uint32_t Offset, void *Data, uint32_t Size);

/** The blocks of the filesystem's areas. */
typedef struct
{
    uint32_t FatBlock;                      /* First block of the first FAT */
    uint32_t FatBlocks;                     /* Blocks of every FAT copy together */
    uint32_t RootBlock;                     /* First block of the root directory */
    uint32_t RootBlocks;
    uint32_t DataBlock;                     /* First block of cluster 2 */
    uint32_t BlocksPerCluster;
} FAT_LayoutTypeDef;

/** @brief The filesystem's layout; false when nothing is mounted. */
bool FAT_GetLayout(FAT_LayoutTypeDef *Layout);

/** A run of consecutive blocks. */
typedef struct
{
    uint32_t Block;
    uint32_t Count;
} FAT_RunTypeDef;

/**
 * @brief Follow a cluster chain, as runs of consecutive blocks.
 *
 * @param FirstCluster The chain's first cluster.
 * @param Size         Bytes the chain must hold, or 0 to follow it to its end (a directory).
 * @param Runs         Receives up to MaxRuns runs.
 * @param RunCount     Receives the number of runs, which may be more than MaxRuns.
 * @param Hash         Receives a hash of every cluster number in order, so a changed chain can be noticed.
 * @return false when the chain is broken, loops or is too short for Size.
 */
bool FAT_ListRuns(uint32_t FirstCluster, uint32_t Size, FAT_RunTypeDef *Runs, uint32_t MaxRuns, uint32_t *RunCount, uint32_t *Hash);

/**
 * @brief Forget the cached FAT and directory sector and the last read's place,
 *        after the host has written to the disk.
 */
bool FAT_ForgetCache(void);

/**
 * @brief Bytes the filesystem can hold in files, and how many are free now.
 *
 * Reads the FAT from the disk afresh, so it sees what the host has written.
 */
bool FAT_GetSpace(uint32_t *TotalBytes, uint32_t *FreeBytes);

/**
 * @brief The first disk block of a file's first cluster.
 */
uint32_t FAT_GetFirstBlock(const FAT_FileTypeDef *File);

#ifdef __cplusplus
}
#endif

#endif /* FAT_READER_H */
