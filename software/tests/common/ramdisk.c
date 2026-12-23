#include "ramdisk.h"
#include <stdlib.h>
#include <string.h>

uint8_t RamDisk[RAMDISK_BLOCKS][DISK_BLOCK_SIZE];
RamDisk_EventTypeDef *RamDisk_Log;
uint32_t RamDisk_LogCount;
static uint32_t Capacity;
static bool Logging;
int RamDisk_FailAfter = -1;
uint32_t RamDisk_ReadBytes;
static Disk_WriteObserverTypeDef Observer;
void Disk_SetWriteObserver(Disk_WriteObserverTypeDef O) { Observer = O; }

void RamDisk_StartLog(void) { RamDisk_LogCount = 0; Logging = true; }
void RamDisk_StopLog(void) { Logging = false; }

static void Add(uint32_t Block, bool Flush, const void *Data)
{
    if(!Logging) return;
    if(RamDisk_LogCount == Capacity) { Capacity = Capacity ? Capacity * 2 : 1024; RamDisk_Log = realloc(RamDisk_Log, Capacity * sizeof(*RamDisk_Log)); }
    RamDisk_Log[RamDisk_LogCount].Block = Block;
    RamDisk_Log[RamDisk_LogCount].Flush = Flush;
    if(Data) memcpy(RamDisk_Log[RamDisk_LogCount].Data, Data, DISK_BLOCK_SIZE);
    RamDisk_LogCount++;
}

bool Disk_Init(void) { return true; }
uint32_t Disk_GetBlockCount(void) { return RAMDISK_BLOCKS; }
bool Disk_Read(uint32_t Block, void *Data, uint32_t Count)
{
    if(Block + Count > RAMDISK_BLOCKS) return false;
    memcpy(Data, RamDisk[Block], Count * DISK_BLOCK_SIZE);
    RamDisk_ReadBytes += Count * DISK_BLOCK_SIZE;
    return true;
}
bool Disk_Write(uint32_t Block, const void *Data, uint32_t Count)
{
    if(Block + Count > RAMDISK_BLOCKS) return false;
    if(Observer) Observer(Block, Count);
    for(uint32_t i = 0; i < Count; i++)
    {
        if(RamDisk_FailAfter == 0) return false;
        if(RamDisk_FailAfter > 0) RamDisk_FailAfter--;
        memcpy(RamDisk[Block + i], (const uint8_t *)Data + i * DISK_BLOCK_SIZE, DISK_BLOCK_SIZE);
        Add(Block + i, false, RamDisk[Block + i]);
    }
    return true;
}
bool Disk_Flush(void) { Add(0, true, NULL); return true; }
void Disk_Process(void) {}
