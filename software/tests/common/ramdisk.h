#ifndef RAMDISK_H
#define RAMDISK_H
#include <stdbool.h>
#include <stdint.h>
#include "disk.h"

#define RAMDISK_BLOCKS 1232U  /* The drive of firmware 1.2: 77 groups of 16 blocks */

extern uint8_t RamDisk[RAMDISK_BLOCKS][DISK_BLOCK_SIZE];

/* Every write and flush, in order, for replaying a power cut. */
typedef struct { uint32_t Block; bool Flush; uint8_t Data[DISK_BLOCK_SIZE]; } RamDisk_EventTypeDef;
extern RamDisk_EventTypeDef *RamDisk_Log;
extern uint32_t RamDisk_LogCount;
void RamDisk_StartLog(void);
void RamDisk_StopLog(void);
extern int RamDisk_FailAfter;
extern uint32_t RamDisk_ReadBytes;  /* Bytes read, for measuring */     /* Writes left before every write fails; -1 never */
#endif
