/**
 * @file fat_reader.c
 * @brief Reads files from the FAT12 or FAT16 filesystem on the game disk.
 */

#include "fat_reader.h"

#include "disk.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* Filesystem definitions                                                     */
/* -------------------------------------------------------------------------- */

#define FAT_READER_ENTRY_SIZE               (32U)
#define FAT_READER_ENTRIES_PER_SECTOR       (DISK_BLOCK_SIZE / FAT_READER_ENTRY_SIZE)
#define FAT_READER_ENTRY_END                (0x00U)
#define FAT_READER_ENTRY_DELETED            (0xE5U)
#define FAT_READER_ATTRIBUTE_VOLUME_ID      (0x08U)
#define FAT_READER_ATTRIBUTE_DIRECTORY      (0x10U)
#define FAT_READER_ATTRIBUTE_LONG_NAME      (0x0FU)

#define FAT_READER_MAX_FAT12_CLUSTERS       (4084U)
#define FAT_READER_MAX_FAT16_CLUSTERS       (65524U)
#define FAT_READER_FIRST_CLUSTER            (2U)

/* -------------------------------------------------------------------------- */
/* Private types                                                              */
/* -------------------------------------------------------------------------- */

typedef struct
{
    bool Mounted;
    bool Fat16;
    uint32_t SectorsPerCluster;
    uint32_t FatSector;
    uint32_t FatCount;
    uint32_t SectorsPerFat;
    uint32_t RootSector;
    uint32_t RootEntryCount;
    uint32_t DataSector;
    uint32_t ClusterCount;
} FAT_VolumeTypeDef;

/* Where the last read ended, so the next one can continue from there. */
typedef struct
{
    uint32_t FirstCluster;
    uint32_t ClusterIndex;
    uint32_t Cluster;
} FAT_PositionTypeDef;

/* -------------------------------------------------------------------------- */
/* Private data                                                               */
/* -------------------------------------------------------------------------- */

static FAT_VolumeTypeDef FAT_Volume;
static FAT_PositionTypeDef FAT_Position;

/* One sector of the FAT, or of the root directory, at a time. */
static uint8_t FAT_Sector[DISK_BLOCK_SIZE] __attribute__((aligned(4)));
static uint32_t FAT_SectorNumber = UINT32_MAX;
static bool FAT_SectorDirty;                        /* Changed, and not yet written back */

/* -------------------------------------------------------------------------- */
/* Private functions                                                          */
/* -------------------------------------------------------------------------- */

static uint16_t FAT_ReadLittleEndian16(const uint8_t *Data)
{
    return (uint16_t)(Data[0] | ((uint16_t)Data[1] << 8U));
}

static uint32_t FAT_ReadLittleEndian32(const uint8_t *Data)
{
    return (uint32_t)Data[0] | ((uint32_t)Data[1] << 8U) | ((uint32_t)Data[2] << 16U) | ((uint32_t)Data[3] << 24U);
}

/* Write a changed sector back to the disk. */
static bool FAT_StoreSector(void)
{
    if(!FAT_SectorDirty)
    {
        return true;
    }

    FAT_SectorDirty = false;
    return Disk_Write(FAT_SectorNumber, FAT_Sector, 1U);
}

static bool FAT_LoadSector(uint32_t Sector)
{
    if(Sector == FAT_SectorNumber)
    {
        return true;
    }

    if(!FAT_StoreSector())
    {
        return false;
    }

    FAT_SectorNumber = UINT32_MAX;

    if(!Disk_Read(Sector, FAT_Sector, 1U))
    {
        return false;
    }

    FAT_SectorNumber = Sector;
    return true;
}

static bool FAT_ReadFatByte(uint32_t Offset, uint8_t *Value)
{
    if(!FAT_LoadSector(FAT_Volume.FatSector + (Offset / DISK_BLOCK_SIZE)))
    {
        return false;
    }

    *Value = FAT_Sector[Offset % DISK_BLOCK_SIZE];
    return true;
}

/* The cluster after Cluster in its chain, from the first FAT. */
static bool FAT_NextCluster(uint32_t Cluster, uint32_t *Next)
{
    uint8_t Low;
    uint8_t High;
    uint32_t Offset = FAT_Volume.Fat16 ? (Cluster * 2U) : (Cluster + (Cluster / 2U));

    /* A FAT12 entry may straddle two sectors, so read it a byte at a time. */
    if(!FAT_ReadFatByte(Offset, &Low) || !FAT_ReadFatByte(Offset + 1U, &High))
    {
        return false;
    }

    *Next = (uint32_t)Low | ((uint32_t)High << 8U);

    if(!FAT_Volume.Fat16)
    {
        *Next = ((Cluster & 1U) != 0U) ? (*Next >> 4U) : (*Next & 0x0FFFU);
    }

    return true;
}

static bool FAT_IsDataCluster(uint32_t Cluster)
{
    return (Cluster >= FAT_READER_FIRST_CLUSTER) && (Cluster < (FAT_READER_FIRST_CLUSTER + FAT_Volume.ClusterCount));
}

/* Finds the Index'th cluster of the file that starts at FirstCluster. */
static bool FAT_SeekCluster(uint32_t FirstCluster, uint32_t Index, uint32_t *Cluster)
{
    uint32_t Step = 0U;
    uint32_t Current = FirstCluster;

    if((FAT_Position.FirstCluster == FirstCluster) && (FAT_Position.ClusterIndex <= Index))
    {
        Step = FAT_Position.ClusterIndex;
        Current = FAT_Position.Cluster;
    }

    for(; Step < Index; Step++)
    {
        if(!FAT_NextCluster(Current, &Current) || !FAT_IsDataCluster(Current))
        {
            return false;
        }
    }

    if(!FAT_IsDataCluster(Current))
    {
        return false;
    }

    FAT_Position.FirstCluster = FirstCluster;
    FAT_Position.ClusterIndex = Index;
    FAT_Position.Cluster = Current;
    *Cluster = Current;

    return true;
}

/* Writes a short name such as "PONG    DSG" as "PONG.DSG". */
static void FAT_FormatName(const uint8_t *Entry, char Name[FAT_READER_NAME_SIZE])
{
    uint32_t Length = 0U;
    uint32_t Index;

    for(Index = 0U; (Index < 8U) && (Entry[Index] != ' '); Index++)
    {
        Name[Length++] = (char)Entry[Index];
    }

    if(Entry[8] != ' ')
    {
        Name[Length++] = '.';

        for(Index = 8U; (Index < 11U) && (Entry[Index] != ' '); Index++)
        {
            Name[Length++] = (char)Entry[Index];
        }
    }

    Name[Length] = '\0';
}

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

bool FAT_Mount(void)
{
    uint8_t Boot[DISK_BLOCK_SIZE];
    uint32_t ReservedSectors;
    uint32_t FatCount;
    uint32_t SectorsPerFat;
    uint32_t TotalSectors;
    uint32_t RootSectors;

    (void)FAT_StoreSector();
    memset(&FAT_Volume, 0, sizeof(FAT_Volume));
    memset(&FAT_Position, 0, sizeof(FAT_Position));
    FAT_SectorNumber = UINT32_MAX;

    if(!Disk_Read(0U, Boot, 1U) || (Boot[510] != 0x55U) || (Boot[511] != 0xAAU) ||
       (FAT_ReadLittleEndian16(&Boot[11]) != DISK_BLOCK_SIZE))
    {
        return false;
    }

    FAT_Volume.SectorsPerCluster = Boot[13];
    ReservedSectors = FAT_ReadLittleEndian16(&Boot[14]);
    FatCount = Boot[16];
    FAT_Volume.RootEntryCount = FAT_ReadLittleEndian16(&Boot[17]);
    TotalSectors = FAT_ReadLittleEndian16(&Boot[19]);
    SectorsPerFat = FAT_ReadLittleEndian16(&Boot[22]);

    if(TotalSectors == 0U)
    {
        TotalSectors = FAT_ReadLittleEndian32(&Boot[32]);
    }

    /* FAT32 keeps its root directory in clusters and has no 16-bit FAT size. */
    if((FAT_Volume.SectorsPerCluster == 0U) || ((FAT_Volume.SectorsPerCluster & (FAT_Volume.SectorsPerCluster - 1U)) != 0U) ||
       (ReservedSectors == 0U) || (FatCount == 0U) || (SectorsPerFat == 0U) || (FAT_Volume.RootEntryCount == 0U) ||
       (TotalSectors > Disk_GetBlockCount()))
    {
        return false;
    }

    RootSectors = ((FAT_Volume.RootEntryCount * FAT_READER_ENTRY_SIZE) + DISK_BLOCK_SIZE - 1U) / DISK_BLOCK_SIZE;
    FAT_Volume.FatSector = ReservedSectors;
    FAT_Volume.FatCount = FatCount;
    FAT_Volume.SectorsPerFat = SectorsPerFat;
    FAT_Volume.RootSector = ReservedSectors + (FatCount * SectorsPerFat);
    FAT_Volume.DataSector = FAT_Volume.RootSector + RootSectors;

    if(FAT_Volume.DataSector >= TotalSectors)
    {
        return false;
    }

    FAT_Volume.ClusterCount = (TotalSectors - FAT_Volume.DataSector) / FAT_Volume.SectorsPerCluster;

    if(FAT_Volume.ClusterCount > FAT_READER_MAX_FAT16_CLUSTERS)
    {
        return false;
    }

    FAT_Volume.Fat16 = FAT_Volume.ClusterCount > FAT_READER_MAX_FAT12_CLUSTERS;

    /* The FAT must have an entry for every cluster. */
    if((FAT_Volume.Fat16 ? ((FAT_Volume.ClusterCount + 2U) * 2U) : ((((FAT_Volume.ClusterCount + 2U) * 3U) + 1U) / 2U)) >
       (SectorsPerFat * DISK_BLOCK_SIZE))
    {
        return false;
    }

    FAT_Volume.Mounted = true;
    return true;
}

/*
 * Points Entry at directory entry Index, loading its sector. Returns false
 * past the end of the directory or on a read error.
 */
static bool FAT_LoadEntry(const FAT_DirectoryTypeDef *Directory, uint32_t Index, const uint8_t **Entry)
{
    uint32_t Sector;

    if(Directory->FirstCluster == 0U)
    {
        if(Index >= FAT_Volume.RootEntryCount)
        {
            return false;
        }

        Sector = FAT_Volume.RootSector + (Index / FAT_READER_ENTRIES_PER_SECTOR);
    }
    else
    {
        const uint32_t EntriesPerCluster = FAT_Volume.SectorsPerCluster * FAT_READER_ENTRIES_PER_SECTOR;
        uint32_t Cluster;

        /* The chain ends where the directory does. */
        if(!FAT_SeekCluster(Directory->FirstCluster, Index / EntriesPerCluster, &Cluster))
        {
            return false;
        }

        Sector = FAT_Volume.DataSector + ((Cluster - FAT_READER_FIRST_CLUSTER) * FAT_Volume.SectorsPerCluster) +
                 ((Index % EntriesPerCluster) / FAT_READER_ENTRIES_PER_SECTOR);
    }

    if(!FAT_LoadSector(Sector))
    {
        return false;
    }

    *Entry = &FAT_Sector[(Index % FAT_READER_ENTRIES_PER_SECTOR) * FAT_READER_ENTRY_SIZE];
    return true;
}

/* Finds the next file, or with WantDirectory the next subdirectory, from Position. */
static bool FAT_NextEntry(const FAT_DirectoryTypeDef *Directory, uint32_t *Position, bool WantDirectory, FAT_FileTypeDef *File)
{
    const uint8_t *Entry;

    while(FAT_Volume.Mounted && (*Position != UINT32_MAX) && FAT_LoadEntry(Directory, *Position, &Entry))
    {
        const uint8_t Attributes = Entry[11];
        const bool IsDirectory = (Attributes & FAT_READER_ATTRIBUTE_DIRECTORY) != 0U;

        (*Position)++;

        if(Entry[0] == FAT_READER_ENTRY_END)
        {
            *Position = UINT32_MAX;
            return false;
        }

        /* Also skips the "." and ".." entries of a subdirectory. */
        if((Entry[0] == FAT_READER_ENTRY_DELETED) || (Entry[0] == '.') || (Attributes == FAT_READER_ATTRIBUTE_LONG_NAME) ||
           ((Attributes & FAT_READER_ATTRIBUTE_VOLUME_ID) != 0U) || (IsDirectory != WantDirectory))
        {
            continue;
        }

        FAT_FormatName(Entry, File->Name);
        File->Attributes = Attributes;
        File->FirstCluster = FAT_ReadLittleEndian16(&Entry[26]);
        File->Size = IsDirectory ? 0U : FAT_ReadLittleEndian32(&Entry[28]);

        return true;
    }

    return false;
}

static char FAT_Upper(char Character)
{
    return ((Character >= 'a') && (Character <= 'z')) ? (char)(Character - 'a' + 'A') : Character;
}

bool FAT_NextFile(uint32_t *Position, FAT_FileTypeDef *File)
{
    static const FAT_DirectoryTypeDef Root = { 0U };

    return FAT_NextEntry(&Root, Position, false, File);
}

bool FAT_NextFileIn(const FAT_DirectoryTypeDef *Directory, uint32_t *Position, FAT_FileTypeDef *File)
{
    return FAT_NextEntry(Directory, Position, false, File);
}

bool FAT_OpenDirectory(const char *Name, FAT_DirectoryTypeDef *Directory)
{
    static const FAT_DirectoryTypeDef Root = { 0U };
    FAT_FileTypeDef Entry;
    uint32_t Position = 0U;

    while(FAT_NextEntry(&Root, &Position, true, &Entry))
    {
        uint32_t Index = 0U;

        while((Entry.Name[Index] != '\0') && (FAT_Upper(Name[Index]) == Entry.Name[Index]))
        {
            Index++;
        }

        if((Entry.Name[Index] == '\0') && (Name[Index] == '\0') && FAT_IsDataCluster(Entry.FirstCluster))
        {
            Directory->FirstCluster = Entry.FirstCluster;
            return true;
        }
    }

    return false;
}

bool FAT_Read(const FAT_FileTypeDef *File, uint32_t Offset, void *Data, uint32_t Size)
{
    const uint32_t ClusterBytes = FAT_Volume.SectorsPerCluster * DISK_BLOCK_SIZE;
    uint8_t *Destination = Data;

    if(!FAT_Volume.Mounted || (Offset > File->Size) || (Size > (File->Size - Offset)))
    {
        return false;
    }

    while(Size != 0U)
    {
        uint32_t Cluster;
        uint32_t InCluster = Offset % ClusterBytes;
        uint32_t Sector;
        uint32_t InSector = InCluster % DISK_BLOCK_SIZE;
        uint32_t Count;

        if(!FAT_SeekCluster(File->FirstCluster, Offset / ClusterBytes, &Cluster))
        {
            return false;
        }

        Sector = FAT_Volume.DataSector + ((Cluster - FAT_READER_FIRST_CLUSTER) * FAT_Volume.SectorsPerCluster) + (InCluster / DISK_BLOCK_SIZE);

        if((InSector == 0U) && (Size >= DISK_BLOCK_SIZE))
        {
            /* Whole sectors, up to the end of this cluster, straight into Data. */
            uint32_t Sectors = (ClusterBytes - InCluster) / DISK_BLOCK_SIZE;

            if(Sectors > (Size / DISK_BLOCK_SIZE))
            {
                Sectors = Size / DISK_BLOCK_SIZE;
            }

            if(!Disk_Read(Sector, Destination, Sectors))
            {
                return false;
            }

            Count = Sectors * DISK_BLOCK_SIZE;
        }
        else
        {
            if(!FAT_LoadSector(Sector))
            {
                return false;
            }

            Count = DISK_BLOCK_SIZE - InSector;
            Count = (Count > Size) ? Size : Count;
            memcpy(Destination, &FAT_Sector[InSector], Count);
        }

        Destination += Count;
        Offset += Count;
        Size -= Count;
    }

    return true;
}

/* -------------------------------------------------------------------------- */
/* Changes                                                                    */
/* -------------------------------------------------------------------------- */

#define FAT_READER_FREE_CLUSTER             (0U)
#define FAT_READER_END_OF_CHAIN_FAT12       (0x0FFFU)
#define FAT_READER_END_OF_CHAIN_FAT16       (0xFFFFU)
#define FAT_READER_LONG_NAME_LAST           (0x40U)

static void FAT_WriteLittleEndian16(uint8_t *Data, uint16_t Value)
{
    Data[0] = (uint8_t)Value;
    Data[1] = (uint8_t)(Value >> 8U);
}

static void FAT_WriteLittleEndian32(uint8_t *Data, uint32_t Value)
{
    Data[0] = (uint8_t)Value;
    Data[1] = (uint8_t)(Value >> 8U);
    Data[2] = (uint8_t)(Value >> 16U);
    Data[3] = (uint8_t)(Value >> 24U);
}

/* Forget the cached sector, so the next read sees what the host has written since. */
static bool FAT_Refresh(void)
{
    if(!FAT_StoreSector())
    {
        return false;
    }

    FAT_SectorNumber = UINT32_MAX;
    memset(&FAT_Position, 0, sizeof(FAT_Position));
    return true;
}

static bool FAT_WriteFatByte(uint32_t Offset, uint8_t Value)
{
    if(!FAT_LoadSector(FAT_Volume.FatSector + (Offset / DISK_BLOCK_SIZE)))
    {
        return false;
    }

    FAT_Sector[Offset % DISK_BLOCK_SIZE] = Value;
    FAT_SectorDirty = true;
    return true;
}

/* Set a cluster's entry in the first FAT; FAT_CopyFat() brings the others in line. */
static bool FAT_SetNextCluster(uint32_t Cluster, uint32_t Next)
{
    uint8_t Low;
    uint8_t High;

    if(FAT_Volume.Fat16)
    {
        return FAT_WriteFatByte(Cluster * 2U, (uint8_t)Next) && FAT_WriteFatByte((Cluster * 2U) + 1U, (uint8_t)(Next >> 8U));
    }

    /* Two twelve-bit entries share the middle byte of each three. */
    const uint32_t Offset = Cluster + (Cluster / 2U);

    if(!FAT_ReadFatByte(Offset, &Low) || !FAT_ReadFatByte(Offset + 1U, &High))
    {
        return false;
    }

    if((Cluster & 1U) != 0U)
    {
        Low = (uint8_t)((Low & 0x0FU) | ((Next << 4U) & 0xF0U));
        High = (uint8_t)(Next >> 4U);
    }
    else
    {
        Low = (uint8_t)Next;
        High = (uint8_t)((High & 0xF0U) | ((Next >> 8U) & 0x0FU));
    }

    return FAT_WriteFatByte(Offset, Low) && FAT_WriteFatByte(Offset + 1U, High);
}

/* Copy the first FAT over the others. */
static bool FAT_CopyFat(void)
{
    uint8_t Sector[DISK_BLOCK_SIZE];

    if(!FAT_StoreSector())
    {
        return false;
    }

    for(uint32_t Index = 0U; Index < FAT_Volume.SectorsPerFat; Index++)
    {
        if(!Disk_Read(FAT_Volume.FatSector + Index, Sector, 1U))
        {
            return false;
        }

        for(uint32_t Copy = 1U; Copy < FAT_Volume.FatCount; Copy++)
        {
            if(!Disk_Write(FAT_Volume.FatSector + (Copy * FAT_Volume.SectorsPerFat) + Index, Sector, 1U))
            {
                return false;
            }
        }
    }

    FAT_SectorNumber = UINT32_MAX;
    return true;
}

/* Whether every FAT copy matches the first. A power cut during FAT_CopyFat() leaves them different. */
static bool FAT_FatCopiesMatch(bool *Match)
{
    uint8_t Sector[DISK_BLOCK_SIZE];

    *Match = true;

    if(!FAT_StoreSector())
    {
        return false;
    }

    /* The cache holds each copy's sector in turn. */
    FAT_SectorNumber = UINT32_MAX;

    for(uint32_t Index = 0U; (Index < FAT_Volume.SectorsPerFat) && *Match; Index++)
    {
        if(!Disk_Read(FAT_Volume.FatSector + Index, Sector, 1U))
        {
            return false;
        }

        for(uint32_t Copy = 1U; (Copy < FAT_Volume.FatCount) && *Match; Copy++)
        {
            if(!Disk_Read(FAT_Volume.FatSector + (Copy * FAT_Volume.SectorsPerFat) + Index, FAT_Sector, 1U))
            {
                return false;
            }

            *Match = (memcmp(Sector, FAT_Sector, DISK_BLOCK_SIZE) == 0);
        }
    }

    return true;
}

static bool FAT_IsEndOfChain(uint32_t Cluster)
{
    return Cluster >= (FAT_Volume.Fat16 ? 0xFFF8U : 0x0FF8U);
}

static uint32_t FAT_ClusterBlock(uint32_t Cluster)
{
    return FAT_Volume.DataSector + ((Cluster - FAT_READER_FIRST_CLUSTER) * FAT_Volume.SectorsPerCluster);
}

/* Turn an 8.3 name such as "fw.bin" into the directory form "FW      BIN". */
static bool FAT_ToShortName(const char *Name, char ShortName[11])
{
    uint32_t Index = 0U;
    uint32_t Length = 0U;

    memset(ShortName, ' ', 11U);

    while((Name[Index] != '\0') && (Name[Index] != '.'))
    {
        if(Length == 8U)
        {
            return false;
        }

        ShortName[Length++] = FAT_Upper(Name[Index++]);
    }

    if(Name[Index] == '.')
    {
        Index++;
        Length = 8U;

        while(Name[Index] != '\0')
        {
            if(Length == 11U)
            {
                return false;
            }

            ShortName[Length++] = FAT_Upper(Name[Index++]);
        }
    }

    return true;
}

static const FAT_DirectoryTypeDef FAT_Root = { 0U };

/* Write the cached sector and everything the disk caches, so later writes land after it. */
static bool FAT_Sync(void)
{
    return FAT_StoreSector() && Disk_Flush();
}

static uint32_t FAT_EndOfChain(void)
{
    return FAT_Volume.Fat16 ? FAT_READER_END_OF_CHAIN_FAT16 : FAT_READER_END_OF_CHAIN_FAT12;
}

static uint32_t FAT_ClusterBytes(void)
{
    return FAT_Volume.SectorsPerCluster * DISK_BLOCK_SIZE;
}

/* The entry at Index, writable. The caller sets FAT_SectorDirty after changing it. */
static bool FAT_LoadWritableEntry(const FAT_DirectoryTypeDef *Directory, uint32_t Index, uint8_t **Entry)
{
    const uint8_t *Data;

    if(!FAT_LoadEntry(Directory, Index, &Data))
    {
        return false;
    }

    *Entry = (uint8_t *)Data;
    return true;
}

static void FAT_ReadEntry(const uint8_t *Data, FAT_FileTypeDef *File)
{
    FAT_FormatName(Data, File->Name);
    File->Attributes = Data[11];
    File->FirstCluster = FAT_ReadLittleEndian16(&Data[26]);
    File->Size = FAT_ReadLittleEndian32(&Data[28]);
}

/* Fill a fresh directory entry. */
static void FAT_FillEntry(uint8_t *Entry, const char ShortName[11], uint8_t Attributes, uint32_t FirstCluster, uint32_t Size)
{
    const uint16_t Date = (uint16_t)(((2026U - 1980U) << 9U) | (1U << 5U) | 1U); /* 2026-01-01 */
    const uint16_t Time = (uint16_t)(12U << 11U);                                /* 12:00 */

    memset(Entry, 0, FAT_READER_ENTRY_SIZE);
    memcpy(Entry, ShortName, 11U);
    Entry[11] = Attributes;
    FAT_WriteLittleEndian16(&Entry[14], Time);
    FAT_WriteLittleEndian16(&Entry[16], Date);
    FAT_WriteLittleEndian16(&Entry[18], Date);
    FAT_WriteLittleEndian16(&Entry[22], Time);
    FAT_WriteLittleEndian16(&Entry[24], Date);
    FAT_WriteLittleEndian16(&Entry[26], (uint16_t)FirstCluster);
    FAT_WriteLittleEndian32(&Entry[28], Size);
}

/* Free a chain; it can be no longer than the disk has clusters. */
static bool FAT_FreeChain(uint32_t Cluster)
{
    uint32_t Steps = 0U;

    while(FAT_IsDataCluster(Cluster) && (Steps++ < FAT_Volume.ClusterCount))
    {
        uint32_t Next;

        if(!FAT_NextCluster(Cluster, &Next) || !FAT_SetNextCluster(Cluster, FAT_READER_FREE_CLUSTER))
        {
            return false;
        }

        Cluster = Next;
    }

    return true;
}

/* Take Count free clusters, chained in order and ending the chain; First is 0 when Count is 0. */
static bool FAT_AllocateChain(uint32_t Count, uint32_t *First)
{
    uint32_t Previous = 0U;
    uint32_t Found = 0U;

    *First = 0U;

    for(uint32_t Cluster = FAT_READER_FIRST_CLUSTER; (Found < Count) && FAT_IsDataCluster(Cluster); Cluster++)
    {
        uint32_t Next;

        if(!FAT_NextCluster(Cluster, &Next))
        {
            return false;
        }

        if(Next != FAT_READER_FREE_CLUSTER)
        {
            continue;
        }

        if(!FAT_SetNextCluster(Cluster, FAT_EndOfChain()) || ((Previous != 0U) && !FAT_SetNextCluster(Previous, Cluster)))
        {
            return false;
        }

        *First = (*First == 0U) ? Cluster : *First;
        Previous = Cluster;
        Found++;
    }

    if(Found < Count)
    {
        /* Not enough room: give back what was taken. */
        (void)FAT_FreeChain(*First);
        (void)FAT_StoreSector();
        *First = 0U;
        return false;
    }

    return true;
}

static bool FAT_ZeroCluster(uint32_t Cluster)
{
    uint8_t Block[DISK_BLOCK_SIZE];

    memset(Block, 0, sizeof(Block));

    for(uint32_t Sector = 0U; Sector < FAT_Volume.SectorsPerCluster; Sector++)
    {
        if(!Disk_Write(FAT_ClusterBlock(Cluster) + Sector, Block, 1U))
        {
            return false;
        }
    }

    return true;
}

/*
 * A free entry in Directory: a deleted one, or the end marker. A full
 * subdirectory grows by one zeroed cluster; a full root directory cannot.
 */
static bool FAT_FindFreeEntry(const FAT_DirectoryTypeDef *Directory, uint32_t *Free)
{
    const uint8_t *Entry;
    uint32_t Index;

    for(Index = 0U; FAT_LoadEntry(Directory, Index, &Entry); Index++)
    {
        if((Entry[0] == FAT_READER_ENTRY_END) || (Entry[0] == FAT_READER_ENTRY_DELETED))
        {
            *Free = Index;
            return true;
        }
    }

    if(Directory->FirstCluster == 0U)
    {
        return false;
    }

    /* Index entries fill the chain exactly; add a cluster after its last. */
    {
        const uint32_t EntriesPerCluster = FAT_Volume.SectorsPerCluster * FAT_READER_ENTRIES_PER_SECTOR;
        uint32_t Last;
        uint32_t Added;

        if((Index == 0U) || ((Index % EntriesPerCluster) != 0U) ||
           !FAT_SeekCluster(Directory->FirstCluster, (Index / EntriesPerCluster) - 1U, &Last) ||
           !FAT_AllocateChain(1U, &Added) || !FAT_ZeroCluster(Added) || !FAT_SetNextCluster(Last, Added) ||
           !FAT_CopyFat())
        {
            return false;
        }

        memset(&FAT_Position, 0, sizeof(FAT_Position));
        *Free = Index;
        return true;
    }
}

bool FAT_FindFileIn(const FAT_DirectoryTypeDef *Directory, const char *Name, FAT_FileTypeDef *File, uint32_t *Entry)
{
    char Wanted[11];
    const uint8_t *Data;

    if(!FAT_Volume.Mounted || !FAT_ToShortName(Name, Wanted) || !FAT_Refresh())
    {
        return false;
    }

    for(uint32_t Index = 0U; FAT_LoadEntry(Directory, Index, &Data); Index++)
    {
        if(Data[0] == FAT_READER_ENTRY_END)
        {
            return false;
        }

        if((Data[0] == FAT_READER_ENTRY_DELETED) || (Data[11] == FAT_READER_ATTRIBUTE_LONG_NAME) ||
           ((Data[11] & (FAT_READER_ATTRIBUTE_VOLUME_ID | FAT_READER_ATTRIBUTE_DIRECTORY)) != 0U) ||
           (memcmp(Data, Wanted, sizeof(Wanted)) != 0))
        {
            continue;
        }

        FAT_ReadEntry(Data, File);
        *Entry = Index;
        return true;
    }

    return false;
}

bool FAT_FindFile(const char *Name, FAT_FileTypeDef *File, uint32_t *Entry)
{
    return FAT_FindFileIn(&FAT_Root, Name, File, Entry);
}

bool FAT_GetEntry(const FAT_DirectoryTypeDef *Directory, uint32_t Entry, FAT_FileTypeDef *File)
{
    const uint8_t *Data;

    if(!FAT_Volume.Mounted || !FAT_Refresh() || !FAT_LoadEntry(Directory, Entry, &Data) ||
       (Data[0] == FAT_READER_ENTRY_END) || (Data[0] == FAT_READER_ENTRY_DELETED) ||
       (Data[11] == FAT_READER_ATTRIBUTE_LONG_NAME) ||
       ((Data[11] & (FAT_READER_ATTRIBUTE_VOLUME_ID | FAT_READER_ATTRIBUTE_DIRECTORY)) != 0U))
    {
        return false;
    }

    FAT_ReadEntry(Data, File);
    return true;
}

bool FAT_DeleteFileIn(const FAT_DirectoryTypeDef *Directory, uint32_t Entry)
{
    uint8_t *Writable;
    uint32_t Cluster;

    if(!FAT_Volume.Mounted || !FAT_Refresh() || !FAT_LoadWritableEntry(Directory, Entry, &Writable))
    {
        return false;
    }

    Cluster = FAT_ReadLittleEndian16(&Writable[26]);

    /* The entry, then its long-name entries, which sit just before it. */
    Writable[0] = FAT_READER_ENTRY_DELETED;
    FAT_SectorDirty = true;

    for(uint32_t Index = Entry; Index > 0U; Index--)
    {
        if(!FAT_LoadWritableEntry(Directory, Index - 1U, &Writable) || (Writable[11] != FAT_READER_ATTRIBUTE_LONG_NAME) ||
           (Writable[0] == FAT_READER_ENTRY_DELETED))
        {
            break;
        }

        {
            const bool Last = (Writable[0] & FAT_READER_LONG_NAME_LAST) != 0U;

            Writable[0] = FAT_READER_ENTRY_DELETED;
            FAT_SectorDirty = true;

            if(Last)
            {
                break;
            }
        }
    }

    /* The entry goes first, so a cut-off delete leaves lost clusters, never a file with freed ones. */
    return FAT_Sync() && FAT_FreeChain(Cluster) && FAT_CopyFat() && FAT_Sync() && FAT_Refresh();
}

bool FAT_DeleteFile(uint32_t Entry)
{
    return FAT_DeleteFileIn(&FAT_Root, Entry);
}

bool FAT_RenameIn(const FAT_DirectoryTypeDef *Directory, uint32_t Entry, const char ShortName[11])
{
    uint8_t *Writable;

    if(!FAT_Volume.Mounted || !FAT_Refresh() || !FAT_LoadWritableEntry(Directory, Entry, &Writable) ||
       (Writable[0] == FAT_READER_ENTRY_END) || (Writable[0] == FAT_READER_ENTRY_DELETED))
    {
        return false;
    }

    memcpy(Writable, ShortName, 11U);
    FAT_SectorDirty = true;
    return FAT_Sync() && FAT_Refresh();
}

bool FAT_TruncateIn(const FAT_DirectoryTypeDef *Directory, uint32_t Entry, uint32_t Size)
{
    const uint32_t ClusterBytes = FAT_ClusterBytes();
    const uint32_t Keep = (Size + ClusterBytes - 1U) / ClusterBytes;
    uint8_t *Writable;
    uint32_t First;
    uint32_t Last;
    uint32_t Next;

    if(!FAT_Volume.Mounted || !FAT_Refresh() || !FAT_LoadWritableEntry(Directory, Entry, &Writable) ||
       (Writable[0] == FAT_READER_ENTRY_END) || (Writable[0] == FAT_READER_ENTRY_DELETED) ||
       ((Writable[11] & (FAT_READER_ATTRIBUTE_VOLUME_ID | FAT_READER_ATTRIBUTE_DIRECTORY)) != 0U) ||
       (Size > FAT_ReadLittleEndian32(&Writable[28])) || (Keep == 0U))
    {
        return false;
    }

    First = FAT_ReadLittleEndian16(&Writable[26]);

    /* The size first: a file whose chain runs on past its size is still whole (FAT_ReclaimLostClusters()). */
    FAT_WriteLittleEndian32(&Writable[28], Size);
    FAT_SectorDirty = true;

    if(!FAT_Sync() || !FAT_SeekCluster(First, Keep - 1U, &Last) || !FAT_NextCluster(Last, &Next))
    {
        return false;
    }

    if(FAT_IsEndOfChain(Next))
    {
        return FAT_Refresh();
    }

    return FAT_SetNextCluster(Last, FAT_EndOfChain()) && FAT_FreeChain(Next) && FAT_CopyFat() && FAT_Sync() && FAT_Refresh();
}

bool FAT_CreateDirectory(const char ShortName[11], FAT_DirectoryTypeDef *Directory)
{
    static const char Dot[11] = { '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ' };
    static const char DotDot[11] = { '.', '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ' };
    uint8_t Block[DISK_BLOCK_SIZE];
    uint8_t *Writable;
    uint32_t Free;
    uint32_t Cluster;

    if(!FAT_Volume.Mounted || !FAT_Refresh() || !FAT_FindFreeEntry(&FAT_Root, &Free) ||
       !FAT_AllocateChain(1U, &Cluster) || !FAT_CopyFat() || !FAT_ZeroCluster(Cluster))
    {
        return false;
    }

    memset(Block, 0, sizeof(Block));
    FAT_FillEntry(&Block[0], Dot, FAT_READER_ATTRIBUTE_DIRECTORY, Cluster, 0U);
    FAT_FillEntry(&Block[FAT_READER_ENTRY_SIZE], DotDot, FAT_READER_ATTRIBUTE_DIRECTORY, 0U, 0U);

    if(!Disk_Write(FAT_ClusterBlock(Cluster), Block, 1U) || !Disk_Flush() || !FAT_LoadWritableEntry(&FAT_Root, Free, &Writable))
    {
        return false;
    }

    FAT_FillEntry(Writable, ShortName, FAT_READER_ATTRIBUTE_DIRECTORY, Cluster, 0U);
    FAT_SectorDirty = true;
    Directory->FirstCluster = Cluster;

    return FAT_Sync() && FAT_Refresh();
}

bool FAT_CreateFileFrom(const FAT_DirectoryTypeDef *Directory, const char ShortName[11], uint8_t Attributes, uint32_t Size,
                        FAT_SourceTypeDef Source, void *Context, FAT_FileTypeDef *File, uint32_t *Entry)
{
    const uint32_t ClusterBytes = FAT_ClusterBytes();
    const uint32_t Needed = (Size + ClusterBytes - 1U) / ClusterBytes;
    uint8_t Block[DISK_BLOCK_SIZE];
    uint8_t *Writable;
    uint32_t Free;
    uint32_t First;
    uint32_t Cluster;
    uint32_t Written = 0U;

    if(!FAT_Volume.Mounted || !FAT_Refresh() || !FAT_FindFreeEntry(Directory, &Free) || !FAT_AllocateChain(Needed, &First))
    {
        return false;
    }

    /* The contents, cluster by cluster, zero after the end. */
    for(Cluster = First; Written < (Needed * ClusterBytes);)
    {
        for(uint32_t Sector = 0U; Sector < FAT_Volume.SectorsPerCluster; Sector++, Written += DISK_BLOCK_SIZE)
        {
            const uint32_t Remaining = (Written < Size) ? (Size - Written) : 0U;
            const uint32_t Count = (Remaining > DISK_BLOCK_SIZE) ? DISK_BLOCK_SIZE : Remaining;

            memset(Block, 0, sizeof(Block));

            if(((Count != 0U) && !Source(Context, Written, Block, Count)) ||
               !Disk_Write(FAT_ClusterBlock(Cluster) + Sector, Block, 1U))
            {
                (void)FAT_FreeChain(First);
                (void)FAT_CopyFat();
                return false;
            }
        }

        if((Written < (Needed * ClusterBytes)) && (!FAT_NextCluster(Cluster, &Cluster) || !FAT_IsDataCluster(Cluster)))
        {
            return false;
        }
    }

    /* The directory entry last: until it is written, the file does not exist. */
    if(!FAT_CopyFat() || !Disk_Flush() || !FAT_LoadWritableEntry(Directory, Free, &Writable))
    {
        return false;
    }

    FAT_FillEntry(Writable, ShortName, Attributes, First, Size);
    FAT_SectorDirty = true;

    FAT_FormatName((const uint8_t *)ShortName, File->Name);
    File->Attributes = Attributes;
    File->FirstCluster = First;
    File->Size = Size;

    if(Entry != NULL)
    {
        *Entry = Free;
    }

    return FAT_Sync() && FAT_Refresh();
}

static bool FAT_MemorySource(void *Context, uint32_t Offset, void *Data, uint32_t Size)
{
    memcpy(Data, &((const uint8_t *)Context)[Offset], Size);
    return true;
}

bool FAT_CreateFile(const char ShortName[11], uint8_t Attributes, const void *Data, uint32_t Size, FAT_FileTypeDef *File)
{
    return FAT_CreateFileFrom(&FAT_Root, ShortName, Attributes, Size, FAT_MemorySource, (void *)(uintptr_t)Data, File, NULL);
}

/* -------------------------------------------------------------------------- */
/* Lost clusters                                                              */
/* -------------------------------------------------------------------------- */

/* Most clusters FAT_ReclaimLostClusters() keeps track of; more than any game disk has. */
#define FAT_READER_MAX_TRACKED_CLUSTERS     (4096U)

/* Deepest folder it follows, counting the root as 0. */
#define FAT_READER_MAX_DEPTH                (8U)

/* Most files whose chains run on past their size that it cuts back at once. */
#define FAT_READER_MAX_TRIMS                (16U)

typedef struct
{
    uint8_t Used[FAT_READER_MAX_TRACKED_CLUSTERS / 8U];
    uint32_t Trims[FAT_READER_MAX_TRIMS];   /* Last cluster each over-long file keeps */
    uint32_t TrimCount;
} FAT_ReclaimTypeDef;

/* Used only by FAT_ReclaimLostClusters(), so kept in the slower AHB SRAM (on the PC, anywhere). */
#if defined(__arm__)
static FAT_ReclaimTypeDef FAT_Reclaim __attribute__((section(".ahb_sram")));
#else
static FAT_ReclaimTypeDef FAT_Reclaim;
#endif

static bool FAT_IsMarked(uint32_t Cluster)
{
    return (FAT_Reclaim.Used[Cluster / 8U] & (1U << (Cluster % 8U))) != 0U;
}

/* Mark Cluster as reached; false when something already reached it. */
static bool FAT_Mark(uint32_t Cluster)
{
    if(!FAT_IsDataCluster(Cluster) || FAT_IsMarked(Cluster))
    {
        return false;
    }

    FAT_Reclaim.Used[Cluster / 8U] |= (uint8_t)(1U << (Cluster % 8U));
    return true;
}

/*
 * Mark a chain: all of it (Count 0, for folders), or Count clusters of it,
 * noting where to cut it if it runs on. False for anything wrong. Length,
 * when not NULL, receives the number of clusters marked.
 */
static bool FAT_MarkChain(uint32_t Cluster, uint32_t Count, uint32_t *Length)
{
    uint32_t Marked = 0U;

    while(true)
    {
        uint32_t Next;

        if(!FAT_Mark(Cluster) || !FAT_NextCluster(Cluster, &Next))
        {
            return false;
        }

        Marked++;

        if(Length != NULL)
        {
            *Length = Marked;
        }

        if(FAT_IsEndOfChain(Next))
        {
            /* A file's chain must hold its size. */
            return (Count == 0U) || (Marked == Count);
        }

        if(!FAT_IsDataCluster(Next))
        {
            return false;                       /* Free, reserved or bad, in the middle of a chain */
        }

        if((Count != 0U) && (Marked == Count))
        {
            if(FAT_Reclaim.TrimCount == FAT_READER_MAX_TRIMS)
            {
                return false;
            }

            FAT_Reclaim.Trims[FAT_Reclaim.TrimCount++] = Cluster;
            return true;
        }

        Cluster = Next;
    }
}

static bool FAT_MarkDirectory(const FAT_DirectoryTypeDef *Directory, uint32_t Depth)
{
    const uint32_t ClusterBytes = FAT_ClusterBytes();
    uint32_t EntryCount = FAT_Volume.RootEntryCount;
    uint32_t Index;
    const uint8_t *Data;

    if(Directory->FirstCluster != 0U)
    {
        uint32_t Clusters = 0U;

        if(!FAT_MarkChain(Directory->FirstCluster, 0U, &Clusters))
        {
            return false;
        }

        EntryCount = Clusters * FAT_Volume.SectorsPerCluster * FAT_READER_ENTRIES_PER_SECTOR;
    }

    for(Index = 0U; Index < EntryCount; Index++)
    {
        if(!FAT_LoadEntry(Directory, Index, &Data))
        {
            return false;
        }

        uint8_t Attributes;
        uint32_t First;
        uint32_t Size;

        if(Data[0] == FAT_READER_ENTRY_END)
        {
            return true;
        }

        Attributes = Data[11];

        if((Data[0] == FAT_READER_ENTRY_DELETED) || (Attributes == FAT_READER_ATTRIBUTE_LONG_NAME) ||
           ((Attributes & FAT_READER_ATTRIBUTE_VOLUME_ID) != 0U) || (Data[0] == '.'))
        {
            continue;
        }

        First = FAT_ReadLittleEndian16(&Data[26]);
        Size = FAT_ReadLittleEndian32(&Data[28]);

        if((Attributes & FAT_READER_ATTRIBUTE_DIRECTORY) != 0U)
        {
            const FAT_DirectoryTypeDef Inner = { First };

            if((Depth == FAT_READER_MAX_DEPTH) || !FAT_IsDataCluster(First) || !FAT_MarkDirectory(&Inner, Depth + 1U))
            {
                return false;
            }
        }
        else if(Size != 0U)
        {
            if(!FAT_MarkChain(First, (Size + ClusterBytes - 1U) / ClusterBytes, NULL))
            {
                return false;
            }
        }
        else if((First != 0U) && !FAT_MarkChain(First, 0U, NULL))
        {
            /* An empty file normally has no clusters; one that has keeps them. */
            return false;
        }
    }

    /* Every entry in use, with no end marker. */
    return true;
}

bool FAT_ReclaimLostClusters(uint32_t *Freed)
{
    *Freed = 0U;

    if(!FAT_Volume.Mounted || !FAT_Refresh() || ((FAT_READER_FIRST_CLUSTER + FAT_Volume.ClusterCount) > FAT_READER_MAX_TRACKED_CLUSTERS))
    {
        return false;
    }

    memset(&FAT_Reclaim, 0, sizeof(FAT_Reclaim));

    /* The whole tree first; anything odd, and nothing is changed. */
    if(!FAT_MarkDirectory(&FAT_Root, 0U))
    {
        (void)FAT_Refresh();
        return false;
    }

    for(uint32_t Index = 0U; Index < FAT_Reclaim.TrimCount; Index++)
    {
        if(!FAT_SetNextCluster(FAT_Reclaim.Trims[Index], FAT_EndOfChain()))
        {
            return false;
        }
    }

    for(uint32_t Cluster = FAT_READER_FIRST_CLUSTER; FAT_IsDataCluster(Cluster); Cluster++)
    {
        uint32_t Next;

        if(!FAT_NextCluster(Cluster, &Next))
        {
            return false;
        }

        /* Bad clusters stay marked bad. */
        if((Next != FAT_READER_FREE_CLUSTER) && !FAT_IsMarked(Cluster) && (Next != (FAT_Volume.Fat16 ? 0xFFF7U : 0x0FF7U)))
        {
            if(!FAT_SetNextCluster(Cluster, FAT_READER_FREE_CLUSTER))
            {
                return false;
            }

            (*Freed)++;
        }
    }

    if((*Freed == 0U) && (FAT_Reclaim.TrimCount == 0U))
    {
        bool Match;

        /* Nothing to free, but the copies may still differ after a power cut. */
        if(!FAT_FatCopiesMatch(&Match))
        {
            return false;
        }

        if(Match)
        {
            return FAT_Refresh();
        }
    }

    return FAT_CopyFat() && FAT_Sync() && FAT_Refresh();
}

bool FAT_ReadWithCursor(const FAT_FileTypeDef *File, FAT_CursorTypeDef *Cursor, uint32_t Offset, void *Data, uint32_t Size)
{
    const FAT_PositionTypeDef Saved = FAT_Position;
    bool Result;

    /* FAT_Read() continues from FAT_Position: lend it the cursor, and keep where the read ended. */
    FAT_Position.FirstCluster = Cursor->FirstCluster;
    FAT_Position.ClusterIndex = Cursor->ClusterIndex;
    FAT_Position.Cluster = Cursor->Cluster;

    Result = FAT_Read(File, Offset, Data, Size);

    if(Result && (FAT_Position.FirstCluster == File->FirstCluster))
    {
        Cursor->FirstCluster = FAT_Position.FirstCluster;
        Cursor->ClusterIndex = FAT_Position.ClusterIndex;
        Cursor->Cluster = FAT_Position.Cluster;
    }
    else
    {
        memset(Cursor, 0, sizeof(*Cursor));
    }

    FAT_Position = Saved;
    return Result;
}

bool FAT_GetLayout(FAT_LayoutTypeDef *Layout)
{
    if(!FAT_Volume.Mounted)
    {
        return false;
    }

    Layout->FatBlock = FAT_Volume.FatSector;
    Layout->FatBlocks = FAT_Volume.FatCount * FAT_Volume.SectorsPerFat;
    Layout->RootBlock = FAT_Volume.RootSector;
    Layout->RootBlocks = FAT_Volume.DataSector - FAT_Volume.RootSector;
    Layout->DataBlock = FAT_Volume.DataSector;
    Layout->BlocksPerCluster = FAT_Volume.SectorsPerCluster;
    return true;
}

bool FAT_ListRuns(uint32_t FirstCluster, uint32_t Size, FAT_RunTypeDef *Runs, uint32_t MaxRuns, uint32_t *RunCount, uint32_t *Hash)
{
    const uint32_t ClusterBytes = FAT_ClusterBytes();
    const uint32_t Needed = (Size + ClusterBytes - 1U) / ClusterBytes;
    uint32_t Cluster = FirstCluster;
    uint32_t State = 2166136261UL;
    uint32_t Count = 0U;
    uint32_t Steps = 0U;

    *RunCount = 0U;

    if(!FAT_Volume.Mounted || !FAT_IsDataCluster(Cluster))
    {
        return false;
    }

    for(;;)
    {
        const uint32_t Block = FAT_ClusterBlock(Cluster);
        uint32_t Next;

        State = (State ^ Cluster) * 16777619UL;

        if((Count != 0U) && (Count <= MaxRuns) && ((Runs[Count - 1U].Block + Runs[Count - 1U].Count) == Block))
        {
            Runs[Count - 1U].Count += FAT_Volume.SectorsPerCluster;
        }
        else
        {
            if(Count < MaxRuns)
            {
                Runs[Count].Block = Block;
                Runs[Count].Count = FAT_Volume.SectorsPerCluster;
            }

            Count++;
        }

        Steps++;

        /* A file needs no more than its size; a directory goes to the end. Longer than the disk: a loop. */
        if(((Size != 0U) && (Steps == Needed)) || (Steps > FAT_Volume.ClusterCount))
        {
            break;
        }

        if(!FAT_NextCluster(Cluster, &Next))
        {
            return false;
        }

        if(FAT_IsEndOfChain(Next))
        {
            if(Size != 0U)
            {
                return false;
            }

            break;
        }

        if(!FAT_IsDataCluster(Next))
        {
            return false;
        }

        Cluster = Next;
    }

    if(Steps > FAT_Volume.ClusterCount)
    {
        return false;
    }

    *RunCount = Count;
    *Hash = State;
    return true;
}

bool FAT_ForgetCache(void)
{
    return FAT_Refresh();
}

uint32_t FAT_GetClusterBytes(void)
{
    return FAT_Volume.Mounted ? FAT_ClusterBytes() : 0U;
}

bool FAT_GetSpace(uint32_t *TotalBytes, uint32_t *FreeBytes)
{
    const uint32_t ClusterBytes = FAT_Volume.SectorsPerCluster * DISK_BLOCK_SIZE;
    uint32_t Free = 0U;

    if(!FAT_Volume.Mounted || !FAT_Refresh())
    {
        return false;
    }

    for(uint32_t Cluster = FAT_READER_FIRST_CLUSTER; FAT_IsDataCluster(Cluster); Cluster++)
    {
        uint32_t Next;

        if(!FAT_NextCluster(Cluster, &Next))
        {
            return false;
        }

        Free += (Next == FAT_READER_FREE_CLUSTER) ? 1U : 0U;
    }

    *TotalBytes = FAT_Volume.ClusterCount * ClusterBytes;
    *FreeBytes = Free * ClusterBytes;
    return true;
}

uint32_t FAT_GetFirstBlock(const FAT_FileTypeDef *File)
{
    return FAT_ClusterBlock(File->FirstCluster);
}
