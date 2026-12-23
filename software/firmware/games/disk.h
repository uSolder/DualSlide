/**
 * @file disk.h
 * @brief The game disk: a block device in the internal Flash (two regions, disk.c).
 *
 * The game disk is a block device of DISK_BLOCK_SIZE-byte blocks that keeps
 * its contents when the device is off. It holds a FAT filesystem, which the
 * device shares with a USB host as a mass-storage drive.
 *
 * Writes may be held in a cache. They reach permanent storage on
 * Disk_Flush(), or from Disk_Process() once writing has paused. Every
 * function must be called from the main loop, never from an interrupt.
 */

#ifndef DISK_H
#define DISK_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Size of one disk block, in bytes. */
#define DISK_BLOCK_SIZE                     (512U)

/** What Disk_Init() found. */
typedef enum
{
    DISK_STATUS_READY = 0,                  /* In use */
    DISK_STATUS_NEW,                        /* Blank, or made for another layout (firmware 1.1): started empty */
    DISK_STATUS_UNREADABLE,                 /* Neither map can be read: not in use, and not erased (Disk_Erase()) */
    DISK_STATUS_FAILED                      /* The Flash couldn't be set up or written */
} Disk_StatusTypeDef;

/**
 * @brief Prepare the disk for use.
 *
 * A disk that has never been used, or that another Flash layout made, starts
 * empty and reads as zeros. A disk whose map can't be read is left as it is:
 * Disk_Init() fails with DISK_STATUS_UNREADABLE, and only Disk_Erase() makes
 * it usable again, empty.
 *
 * @return true when the disk is ready; otherwise false (see Disk_GetStatus()).
 */
bool Disk_Init(void);

/** @brief What the last Disk_Init() or Disk_Erase() found. */
Disk_StatusTypeDef Disk_GetStatus(void);

/**
 * @brief Start an empty disk, throwing away whatever it held. Only for a disk
 *        the person chose to erase after DISK_STATUS_UNREADABLE.
 *
 * @return true when the disk is ready.
 */
bool Disk_Erase(void);

/** @brief Return the number of DISK_BLOCK_SIZE blocks on the disk. */
uint32_t Disk_GetBlockCount(void);

/**
 * @brief Read blocks.
 *
 * @param Block First block to read.
 * @param Data  Receives Count * DISK_BLOCK_SIZE bytes.
 * @param Count Number of blocks.
 *
 * @return true on success; false when a block can't be read (a Flash word
 *         damaged, for example by a power cut), which never faults.
 */
bool Disk_Read(uint32_t Block, void *Data, uint32_t Count);

/**
 * @brief Write blocks.
 *
 * @param Block First block to write.
 * @param Data  Count * DISK_BLOCK_SIZE bytes to write.
 * @param Count Number of blocks.
 *
 * @return true on success; otherwise false.
 */
bool Disk_Write(uint32_t Block, const void *Data, uint32_t Count);

/**
 * @brief Write any cached blocks to permanent storage.
 *
 * @return true on success; otherwise false.
 */
bool Disk_Flush(void);

/**
 * @brief Flush cached blocks once writing has paused. Call every frame.
 */
void Disk_Process(void);

/** Told of every Disk_Write(), before the blocks change. It must only take note. */
typedef void (*Disk_WriteObserverTypeDef)(uint32_t Block, uint32_t Count);

/**
 * @brief Set the function told of every write, or NULL for none.
 *
 * Streamed sounds (clip_stream.h) use it to notice a computer changing the
 * files they play from.
 */
void Disk_SetWriteObserver(Disk_WriteObserverTypeDef Observer);

#ifdef __cplusplus
}
#endif

#endif /* DISK_H */
