/**
 * @file disk.c
 * @brief Game disk in the internal Flash, in two parts.
 *
 * The disk is two regions of Flash sectors (DISK_1 and DISK_2 in the linker
 * script, update/flash_layout.h), numbered as one list: DISK_1's sectors,
 * then DISK_2's. The first two are map sectors; the rest are data sectors.
 * DISK_1 is in Bank 2, so the map sectors, written at every flush, are away
 * from the code running from Bank 1. The disk is
 * divided into groups of one Flash sector each, and one data sector more
 * than there are groups is kept, so a free sector always exists.
 *
 * A group is never rewritten in place. Flushing a group writes it to the free
 * data sector, then appends a record "group -> data sector" to the active map
 * sector. The sector the group used to occupy becomes the free one. Losing
 * power at any moment therefore leaves either the old or the new copy mapped.
 *
 * The map is rebuilt at start-up by replaying the records of the active map
 * sector in order. When the active map sector is full, the current map is
 * written to the other map sector, whose header is programmed last with a
 * higher generation, and that sector becomes active.
 *
 * A power cut while a Flash word is programmed or a sector erased can leave
 * words that can't be read (a double ECC error, reported by
 * FlashController_Read() rather than faulting). Replay skips any word it
 * can't read or that isn't a whole record, and goes on to the end of the
 * sector, so a damaged word never hides newer records. After a start, new
 * records go one word past the last word used: a word cut short can read as
 * erased, and is never programmed again. A map whose header can't be read is
 * not used; if neither can be, the disk is left alone (DISK_STATUS_UNREADABLE)
 * rather than started empty over what it holds.
 *
 * Writes go to a one-group RAM cache, which is flushed when a write moves to
 * another group, when writing pauses, or on Disk_Flush().
 */

#include "disk.h"

#include "flash_controller.h"
#include "system_time.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* Disk format                                                                */
/* -------------------------------------------------------------------------- */

#define DISK_MAP_SECTOR_COUNT               (2U)
#define DISK_MAX_SECTORS                    (96U)
#define DISK_MAX_GROUPS                     (DISK_MAX_SECTORS - DISK_MAP_SECTOR_COUNT - 1U)
#define DISK_MAX_SECTOR_SIZE                (8192U)
#define DISK_UNMAPPED                       (0xFFU)

#define DISK_HEADER_MAGIC                   (0x4D4B5344UL) /* "DSKM" */
#define DISK_RECORD_MAGIC                   (0x524B5344UL) /* "DSKR" */
#define DISK_ERASED_WORD                    (0xFFFFFFFFUL)

/* Writing must pause this long before the cache is flushed. */
#define DISK_IDLE_FLUSH_MILLISECONDS        (250U)

/**
 * @brief First Flash word of a map sector.
 */
typedef struct
{
    uint32_t Magic;
    uint32_t Generation;
    uint32_t Geometry;                      /* Group count | (data sector count << 16) */
    uint32_t CRC;
} Disk_HeaderTypeDef;

/**
 * @brief One Flash word of a map sector after the header: group -> data sector.
 */
typedef struct
{
    uint32_t Magic;
    uint16_t Group;
    uint16_t DataSector;
    uint32_t Reserved;
    uint32_t CRC;
} Disk_RecordTypeDef;

_Static_assert(sizeof(Disk_HeaderTypeDef) == 16U, "Map header must be one Flash word");
_Static_assert(sizeof(Disk_RecordTypeDef) == 16U, "Map record must be one Flash word");
_Static_assert(DISK_MAX_SECTORS < DISK_UNMAPPED, "Data sectors are numbered in a byte");

/* -------------------------------------------------------------------------- */
/* Private data                                                               */
/* -------------------------------------------------------------------------- */

extern uint8_t __disk_flash_start__;
extern uint8_t __disk_flash_end__;
extern uint8_t __disk_flash_2_start__;
extern uint8_t __disk_flash_2_end__;

static FlashController_HandleTypeDef Disk_Flash;
static bool Disk_Initialized;
static Disk_StatusTypeDef Disk_Status = DISK_STATUS_FAILED;

/* What a map sector's header says. */
typedef enum
{
    DISK_MAP_BLANK,                         /* Erased */
    DISK_MAP_VALID,                         /* A map of this disk */
    DISK_MAP_OTHER_LAYOUT,                  /* A whole header for another geometry: another firmware's disk */
    DISK_MAP_DAMAGED                        /* Unreadable, or not a whole header */
} Disk_MapStateTypeDef;

/* Geometry: the two regions, each a run of Flash sectors. */
typedef struct
{
    uintptr_t Address;                      /* Of its first sector */
    size_t FirstFlashSector;
    size_t SectorCount;
} Disk_RegionTypeDef;

static Disk_RegionTypeDef Disk_Regions[2];
static size_t Disk_SectorSize;
static uint32_t Disk_DataSectorCount;
static uint32_t Disk_GroupCount;
static uint32_t Disk_BlocksPerGroup;

/* Map. */
static uint8_t Disk_Map[DISK_MAX_GROUPS];
static uint32_t Disk_ActiveMapSector;
static uint32_t Disk_Generation;
static size_t Disk_MapWriteOffset;
static uint32_t Disk_NextDataSector;

/* Cache of one group. */
static uint8_t Disk_Cache[DISK_MAX_SECTOR_SIZE] __attribute__((aligned(4)));
static uint32_t Disk_CacheGroup;
static bool Disk_CacheValid;
static bool Disk_CacheDirty;

static Disk_WriteObserverTypeDef Disk_WriteObserver;
static uint32_t Disk_LastWriteMilliseconds;

/* -------------------------------------------------------------------------- */
/* Private functions                                                          */
/* -------------------------------------------------------------------------- */

static uint32_t Disk_CalculateCrc(const void *Data, size_t Size)
{
    const uint8_t *Bytes = Data;
    uint32_t CRC = 0xFFFFFFFFUL;
    size_t Index;
    uint8_t Bit;

    for(Index = 0U; Index < Size; Index++)
    {
        CRC ^= Bytes[Index];

        for(Bit = 0U; Bit < 8U; Bit++)
        {
            CRC = (CRC >> 1U) ^ ((CRC & 1U) != 0U ? 0xEDB88320UL : 0U);
        }
    }

    return ~CRC;
}

/* Which region holds a disk sector, and the sector's place in it. */
static const Disk_RegionTypeDef *Disk_FindSector(uint32_t *Sector)
{
    if(*Sector < Disk_Regions[0].SectorCount)
    {
        return &Disk_Regions[0];
    }

    *Sector -= (uint32_t)Disk_Regions[0].SectorCount;
    return &Disk_Regions[1];
}

static uintptr_t Disk_GetSectorAddress(uint32_t Sector)
{
    const Disk_RegionTypeDef *Region = Disk_FindSector(&Sector);

    return Region->Address + ((uintptr_t)Sector * Disk_SectorSize);
}

static uintptr_t Disk_GetDataSectorAddress(uint32_t DataSector)
{
    return Disk_GetSectorAddress(DISK_MAP_SECTOR_COUNT + DataSector);
}

static bool Disk_EraseSector(uint32_t Sector)
{
    const Disk_RegionTypeDef *Region = Disk_FindSector(&Sector);

    return FlashController_EraseSector(&Disk_Flash, Region->FirstFlashSector + Sector) == FLASH_CONTROLLER_RESULT_OK;
}

static uint32_t Disk_GetGeometry(void)
{
    return Disk_GroupCount | (Disk_DataSectorCount << 16U);
}

static bool Disk_IsHeaderValid(const Disk_HeaderTypeDef *Header)
{
    return (Header->Magic == DISK_HEADER_MAGIC) &&
           (Header->Geometry == Disk_GetGeometry()) &&
           (Header->CRC == Disk_CalculateCrc(Header, offsetof(Disk_HeaderTypeDef, CRC)));
}

static bool Disk_IsWordErased(const void *Word)
{
    const uint32_t *Words = Word;
    size_t Index;

    for(Index = 0U; Index < (Disk_Flash.ProgramUnitBytes / sizeof(uint32_t)); Index++)
    {
        if(Words[Index] != DISK_ERASED_WORD)
        {
            return false;
        }
    }

    return true;
}

static bool Disk_ProgramRecord(uint32_t MapSector, size_t Offset, uint32_t Group, uint32_t DataSector)
{
    Disk_RecordTypeDef Record =
    {
        .Magic = DISK_RECORD_MAGIC,
        .Group = (uint16_t)Group,
        .DataSector = (uint16_t)DataSector,
        .Reserved = 0U
    };

    Record.CRC = Disk_CalculateCrc(&Record, offsetof(Disk_RecordTypeDef, CRC));

    return FlashController_Program(&Disk_Flash, Disk_GetSectorAddress(MapSector) + Offset, &Record, sizeof(Record)) == FLASH_CONTROLLER_RESULT_OK;
}

static bool Disk_ProgramHeader(uint32_t MapSector, uint32_t Generation)
{
    Disk_HeaderTypeDef Header =
    {
        .Magic = DISK_HEADER_MAGIC,
        .Generation = Generation,
        .Geometry = Disk_GetGeometry()
    };

    Header.CRC = Disk_CalculateCrc(&Header, offsetof(Disk_HeaderTypeDef, CRC));

    return FlashController_Program(&Disk_Flash, Disk_GetSectorAddress(MapSector), &Header, sizeof(Header)) == FLASH_CONTROLLER_RESULT_OK;
}

/*
 * Writes the current map to the other map sector and makes it active. Its
 * header is programmed last, so until then the old map sector stays in use.
 */
static bool Disk_CompactMap(void)
{
    uint32_t MapSector = (Disk_ActiveMapSector + 1U) % DISK_MAP_SECTOR_COUNT;
    size_t Offset = sizeof(Disk_HeaderTypeDef);
    uint32_t Group;

    if(!Disk_EraseSector(MapSector))
    {
        return false;
    }

    for(Group = 0U; Group < Disk_GroupCount; Group++)
    {
        if(Disk_Map[Group] == DISK_UNMAPPED)
        {
            continue;
        }

        if(!Disk_ProgramRecord(MapSector, Offset, Group, Disk_Map[Group]))
        {
            return false;
        }

        Offset += sizeof(Disk_RecordTypeDef);
    }

    if(!Disk_ProgramHeader(MapSector, Disk_Generation + 1U))
    {
        return false;
    }

    Disk_ActiveMapSector = MapSector;
    Disk_Generation++;
    Disk_MapWriteOffset = Offset;

    return true;
}

static bool Disk_AppendRecord(uint32_t Group, uint32_t DataSector)
{
    if(((Disk_MapWriteOffset + sizeof(Disk_RecordTypeDef)) > Disk_SectorSize) && !Disk_CompactMap())
    {
        return false;
    }

    if(!Disk_ProgramRecord(Disk_ActiveMapSector, Disk_MapWriteOffset, Group, DataSector))
    {
        return false;
    }

    Disk_MapWriteOffset += sizeof(Disk_RecordTypeDef);

    return true;
}

/* Starts an empty map in the first map sector. */
static bool Disk_CreateMap(void)
{
    memset(Disk_Map, DISK_UNMAPPED, sizeof(Disk_Map));

    if(!Disk_EraseSector(0U) || !Disk_ProgramHeader(0U, 1U))
    {
        return false;
    }

    Disk_ActiveMapSector = 0U;
    Disk_Generation = 1U;
    Disk_MapWriteOffset = sizeof(Disk_HeaderTypeDef);

    return true;
}

static Disk_MapStateTypeDef Disk_ReadHeader(uint32_t MapSector, Disk_HeaderTypeDef *Header)
{
    if(FlashController_Read(&Disk_Flash, Disk_GetSectorAddress(MapSector), Header, sizeof(*Header)) != FLASH_CONTROLLER_RESULT_OK)
    {
        return DISK_MAP_DAMAGED;
    }

    if(Disk_IsWordErased(Header))
    {
        return DISK_MAP_BLANK;
    }

    if((Header->Magic == DISK_HEADER_MAGIC) && (Header->CRC == Disk_CalculateCrc(Header, offsetof(Disk_HeaderTypeDef, CRC))))
    {
        return Disk_IsHeaderValid(Header) ? DISK_MAP_VALID : DISK_MAP_OTHER_LAYOUT;
    }

    return DISK_MAP_DAMAGED;
}

/* Group -> data sector, forgetting any other group still mapped there: its own newer record was lost. */
static void Disk_ApplyRecord(uint32_t Group, uint32_t DataSector)
{
    uint32_t Other;

    for(Other = 0U; Other < Disk_GroupCount; Other++)
    {
        if((Other != Group) && (Disk_Map[Other] == DataSector))
        {
            Disk_Map[Other] = DISK_UNMAPPED;
        }
    }

    Disk_Map[Group] = (uint8_t)DataSector;
}

/* Replays the records of the active map sector; false with Disk_Status set when there is no map to use. */
static bool Disk_LoadMap(void)
{
    Disk_HeaderTypeDef Headers[DISK_MAP_SECTOR_COUNT];
    Disk_MapStateTypeDef States[DISK_MAP_SECTOR_COUNT];
    Disk_RecordTypeDef Record;
    uint32_t MapSector;
    size_t Offset;
    size_t LastUsed = 0U;

    for(MapSector = 0U; MapSector < DISK_MAP_SECTOR_COUNT; MapSector++)
    {
        States[MapSector] = Disk_ReadHeader(MapSector, &Headers[MapSector]);
    }

    if((States[0] != DISK_MAP_VALID) && (States[1] != DISK_MAP_VALID))
    {
        /* Never used, or another layout's: start empty. Anything else may still hold games. */
        if(((States[0] == DISK_MAP_BLANK) || (States[0] == DISK_MAP_OTHER_LAYOUT)) &&
           ((States[1] == DISK_MAP_BLANK) || (States[1] == DISK_MAP_OTHER_LAYOUT)))
        {
            Disk_Status = Disk_CreateMap() ? DISK_STATUS_NEW : DISK_STATUS_FAILED;
            return Disk_Status == DISK_STATUS_NEW;
        }

        Disk_Status = DISK_STATUS_UNREADABLE;
        return false;
    }

    Disk_ActiveMapSector = ((States[0] == DISK_MAP_VALID) && ((States[1] != DISK_MAP_VALID) || (Headers[0].Generation >= Headers[1].Generation))) ? 0U : 1U;
    Disk_Generation = Headers[Disk_ActiveMapSector].Generation;

    memset(Disk_Map, DISK_UNMAPPED, sizeof(Disk_Map));

    for(Offset = sizeof(Disk_HeaderTypeDef); (Offset + sizeof(Record)) <= Disk_SectorSize; Offset += sizeof(Record))
    {
        /* An unreadable word is skipped: later records still count. */
        if(FlashController_Read(&Disk_Flash, Disk_GetSectorAddress(Disk_ActiveMapSector) + Offset, &Record, sizeof(Record)) != FLASH_CONTROLLER_RESULT_OK)
        {
            LastUsed = Offset;
            continue;
        }

        if(Disk_IsWordErased(&Record))
        {
            continue;
        }

        LastUsed = Offset;

        /* A record cut short fails its CRC and is skipped too. */
        if((Record.Magic == DISK_RECORD_MAGIC) &&
           (Record.CRC == Disk_CalculateCrc(&Record, offsetof(Disk_RecordTypeDef, CRC))) &&
           (Record.Group < Disk_GroupCount) && (Record.DataSector < Disk_DataSectorCount))
        {
            Disk_ApplyRecord(Record.Group, Record.DataSector);
        }
    }

    /* One word past the last used: the word after it may be a program cut short that reads as erased. */
    Disk_MapWriteOffset = LastUsed + (2U * sizeof(Record));
    Disk_Status = DISK_STATUS_READY;

    return true;
}

static bool Disk_IsDataSectorUsed(uint32_t DataSector)
{
    uint32_t Group;

    for(Group = 0U; Group < Disk_GroupCount; Group++)
    {
        if(Disk_Map[Group] == DataSector)
        {
            return true;
        }
    }

    return false;
}

/* Picks the next unmapped data sector after the last one used, spreading wear. */
static bool Disk_FindFreeDataSector(uint32_t *DataSector)
{
    uint32_t Step;

    for(Step = 0U; Step < Disk_DataSectorCount; Step++)
    {
        uint32_t Candidate = (Disk_NextDataSector + Step) % Disk_DataSectorCount;

        if(!Disk_IsDataSectorUsed(Candidate))
        {
            *DataSector = Candidate;
            return true;
        }
    }

    return false;
}

static bool Disk_ReadGroup(uint32_t Group, uint8_t *Data)
{
    if(Disk_Map[Group] == DISK_UNMAPPED)
    {
        memset(Data, 0, Disk_SectorSize);
        return true;
    }

    return FlashController_Read(&Disk_Flash, Disk_GetDataSectorAddress(Disk_Map[Group]), Data, Disk_SectorSize) == FLASH_CONTROLLER_RESULT_OK;
}

/* Writes the cached group to the free data sector and maps it there. */
static bool Disk_FlushCache(void)
{
    uint32_t DataSector;
    uintptr_t Address;

    if(!Disk_CacheDirty)
    {
        return true;
    }

    /*
     * Rewriting what is already there costs an erase for nothing, unless the
     * check had to correct a bit: then the copy is moved while it is still good.
     */
    (void)FlashController_TakeCorrectedError();

    if((Disk_Map[Disk_CacheGroup] != DISK_UNMAPPED) &&
       (FlashController_Verify(&Disk_Flash, Disk_GetDataSectorAddress(Disk_Map[Disk_CacheGroup]), Disk_Cache, Disk_SectorSize) == FLASH_CONTROLLER_RESULT_OK) &&
       !FlashController_TakeCorrectedError())
    {
        Disk_CacheDirty = false;
        return true;
    }

    if(!Disk_FindFreeDataSector(&DataSector))
    {
        return false;
    }

    Address = Disk_GetDataSectorAddress(DataSector);

    /*
     * Always erase rather than read to check: a free sector may hold a
     * program cut short by a power loss, and reading that raises an ECC error.
     */
    if(!Disk_EraseSector(DISK_MAP_SECTOR_COUNT + DataSector))
    {
        return false;
    }

    if((FlashController_Program(&Disk_Flash, Address, Disk_Cache, Disk_SectorSize) != FLASH_CONTROLLER_RESULT_OK) ||
       (FlashController_Verify(&Disk_Flash, Address, Disk_Cache, Disk_SectorSize) != FLASH_CONTROLLER_RESULT_OK) ||
       !Disk_AppendRecord(Disk_CacheGroup, DataSector))
    {
        return false;
    }

    Disk_Map[Disk_CacheGroup] = (uint8_t)DataSector;
    Disk_NextDataSector = (DataSector + 1U) % Disk_DataSectorCount;
    Disk_CacheDirty = false;

    return true;
}

/* Makes the cache hold Group, flushing whatever it held before. */
static bool Disk_SelectCacheGroup(uint32_t Group, bool Load)
{
    if(Disk_CacheValid && (Disk_CacheGroup == Group))
    {
        return true;
    }

    if(!Disk_FlushCache())
    {
        return false;
    }

    Disk_CacheValid = false;

    if(Load && !Disk_ReadGroup(Group, Disk_Cache))
    {
        return false;
    }

    Disk_CacheGroup = Group;
    Disk_CacheValid = true;

    return true;
}

/*
 * Fills in a region from its addresses: it must be a run of whole Flash
 * sectors, all the disk's sector size.
 */
static bool Disk_SetRegion(Disk_RegionTypeDef *Region, uintptr_t Start, uintptr_t End)
{
    FlashController_SectorInformationTypeDef Information;
    size_t Sector;

    Region->SectorCount = 0U;

    for(Sector = 0U; Sector < Disk_Flash.SectorCount; Sector++)
    {
        if((FlashController_GetSectorInformation(&Disk_Flash, Sector, &Information) != FLASH_CONTROLLER_RESULT_OK) ||
           (Information.StartAddress < Start) || (Information.StartAddress >= End))
        {
            continue;
        }

        if((Information.SizeBytes == 0U) || (Information.SizeBytes > DISK_MAX_SECTOR_SIZE) ||
           ((Disk_SectorSize != 0U) && (Information.SizeBytes != Disk_SectorSize)) ||
           (Information.StartAddress != (Start + (Region->SectorCount * Information.SizeBytes))) ||
           ((Region->SectorCount != 0U) && (Sector != (Region->FirstFlashSector + Region->SectorCount))))
        {
            return false;
        }

        if(Region->SectorCount == 0U)
        {
            Region->Address = Start;
            Region->FirstFlashSector = Sector;
        }

        Disk_SectorSize = Information.SizeBytes;
        Region->SectorCount++;
    }

    return (Region->SectorCount != 0U) && ((End - Start) == (Region->SectorCount * Disk_SectorSize));
}

static bool Disk_IsRangeValid(uint32_t Block, const void *Data, uint32_t Count)
{
    return Disk_Initialized && (Data != NULL) && (Block < Disk_GetBlockCount()) && (Count <= (Disk_GetBlockCount() - Block));
}

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

bool Disk_Init(void)
{
    size_t SectorCount;

    Disk_Initialized = false;
    Disk_Status = DISK_STATUS_FAILED;
    Disk_CacheValid = false;
    Disk_CacheDirty = false;
    Disk_NextDataSector = 0U;
    Disk_SectorSize = 0U;

    if((FlashController_Init(&Disk_Flash) != FLASH_CONTROLLER_RESULT_OK) ||
       !Disk_SetRegion(&Disk_Regions[0], (uintptr_t)&__disk_flash_start__, (uintptr_t)&__disk_flash_end__) ||
       !Disk_SetRegion(&Disk_Regions[1], (uintptr_t)&__disk_flash_2_start__, (uintptr_t)&__disk_flash_2_end__))
    {
        return false;
    }

    SectorCount = Disk_Regions[0].SectorCount + Disk_Regions[1].SectorCount;

    if((SectorCount > DISK_MAX_SECTORS) || (SectorCount < (DISK_MAP_SECTOR_COUNT + 2U)) ||
       (Disk_Regions[0].SectorCount < DISK_MAP_SECTOR_COUNT))
    {
        return false;
    }

    Disk_DataSectorCount = (uint32_t)(SectorCount - DISK_MAP_SECTOR_COUNT);
    Disk_GroupCount = Disk_DataSectorCount - 1U;
    Disk_BlocksPerGroup = (uint32_t)(Disk_SectorSize / DISK_BLOCK_SIZE);

    if(!Disk_LoadMap())
    {
        return false;
    }

    Disk_Initialized = true;

    return true;
}

Disk_StatusTypeDef Disk_GetStatus(void)
{
    return Disk_Status;
}

bool Disk_Erase(void)
{
    /* Only once Disk_Init() has the geometry, and never under a disk in use. */
    if(Disk_Initialized || (Disk_Status != DISK_STATUS_UNREADABLE))
    {
        return false;
    }

    /* The second map first: a cut before the first is made leaves a disk that is blank or still unreadable. */
    if(!Disk_EraseSector(1U) || !Disk_CreateMap())
    {
        Disk_Status = DISK_STATUS_FAILED;
        return false;
    }

    Disk_Status = DISK_STATUS_NEW;
    Disk_CacheValid = false;
    Disk_CacheDirty = false;
    Disk_NextDataSector = 0U;
    Disk_Initialized = true;

    return true;
}

uint32_t Disk_GetBlockCount(void)
{
    return Disk_Initialized ? (Disk_GroupCount * Disk_BlocksPerGroup) : 0U;
}

bool Disk_Read(uint32_t Block, void *Data, uint32_t Count)
{
    uint8_t *Destination = Data;

    if(!Disk_IsRangeValid(Block, Data, Count))
    {
        return false;
    }

    for(; Count != 0U; Count--, Block++, Destination += DISK_BLOCK_SIZE)
    {
        uint32_t Group = Block / Disk_BlocksPerGroup;
        size_t Offset = (size_t)(Block % Disk_BlocksPerGroup) * DISK_BLOCK_SIZE;

        if(Disk_CacheValid && (Disk_CacheGroup == Group))
        {
            memcpy(Destination, &Disk_Cache[Offset], DISK_BLOCK_SIZE);
        }
        else if(Disk_Map[Group] == DISK_UNMAPPED)
        {
            memset(Destination, 0, DISK_BLOCK_SIZE);
        }
        else if(FlashController_Read(&Disk_Flash, Disk_GetDataSectorAddress(Disk_Map[Group]) + Offset, Destination, DISK_BLOCK_SIZE) != FLASH_CONTROLLER_RESULT_OK)
        {
            return false;
        }
    }

    return true;
}

void Disk_SetWriteObserver(Disk_WriteObserverTypeDef Observer)
{
    Disk_WriteObserver = Observer;
}

bool Disk_Write(uint32_t Block, const void *Data, uint32_t Count)
{
    const uint8_t *Source = Data;

    if(!Disk_IsRangeValid(Block, Data, Count))
    {
        return false;
    }

    if(Disk_WriteObserver != NULL)
    {
        Disk_WriteObserver(Block, Count);
    }

    while(Count != 0U)
    {
        uint32_t Group = Block / Disk_BlocksPerGroup;
        uint32_t First = Block % Disk_BlocksPerGroup;
        uint32_t Blocks = Disk_BlocksPerGroup - First;

        if(Blocks > Count)
        {
            Blocks = Count;
        }

        /* A write covering the whole group needs nothing read first. */
        if(!Disk_SelectCacheGroup(Group, Blocks != Disk_BlocksPerGroup))
        {
            return false;
        }

        memcpy(&Disk_Cache[First * DISK_BLOCK_SIZE], Source, Blocks * DISK_BLOCK_SIZE);
        Disk_CacheDirty = true;
        Disk_LastWriteMilliseconds = SystemTime_GetMilliseconds();

        Block += Blocks;
        Count -= Blocks;
        Source += Blocks * DISK_BLOCK_SIZE;
    }

    return true;
}

bool Disk_Flush(void)
{
    return Disk_Initialized && Disk_FlushCache();
}

void Disk_Process(void)
{
    if(Disk_Initialized && Disk_CacheDirty &&
       ((uint32_t)(SystemTime_GetMilliseconds() - Disk_LastWriteMilliseconds) >= DISK_IDLE_FLUSH_MILLISECONDS))
    {
        (void)Disk_FlushCache();
    }
}
