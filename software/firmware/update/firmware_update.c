/**
 * @file firmware_update.c
 * @brief Firmware update download into staging (firmware_update.h).
 */

#include "firmware_update.h"

#include "firmware_image.h"
#include "flash_controller.h"
#include "system_time.h"

#include "stm32h7xx.h"

#include <string.h>

/* Long enough for FINISH's status stage to reach the computer before the restart. */
#define FIRMWARE_UPDATE_RESTART_DELAY_MILLISECONDS (100U)

typedef enum
{
    FIRMWARE_UPDATE_IDLE = 0,
    FIRMWARE_UPDATE_RECEIVING,
    FIRMWARE_UPDATE_SEALED
} FirmwareUpdate_StateTypeDef;

static FlashController_HandleTypeDef FirmwareUpdate_Flash;
static FirmwareUpdate_StateTypeDef FirmwareUpdate_State;
static FirmwareImage_HeaderTypeDef FirmwareUpdate_Header;
static uint32_t FirmwareUpdate_Received;            /* Bytes of the image stored so far */
static uintptr_t FirmwareUpdate_ErasedEnd;          /* Staging is erased from its start up to here */
static volatile bool FirmwareUpdate_RestartRequested;
static volatile uint32_t FirmwareUpdate_SealedMilliseconds;

static uint32_t FirmwareUpdate_Read32(const uint8_t *Data)
{
    return (uint32_t)Data[0] | ((uint32_t)Data[1] << 8U) | ((uint32_t)Data[2] << 16U) | ((uint32_t)Data[3] << 24U);
}

static uint16_t FirmwareUpdate_Read16(const uint8_t *Data)
{
    return (uint16_t)((uint16_t)Data[0] | ((uint16_t)Data[1] << 8U));
}

static size_t FirmwareUpdate_SectorOf(uintptr_t Address)
{
    return (size_t)((Address - FIRMWARE_IMAGE_BANK_1_ADDRESS) / FIRMWARE_IMAGE_SECTOR_SIZE);
}

/* Erase staging sector by sector, as far as the next write needs. */
static bool FirmwareUpdate_EraseUpTo(uintptr_t End)
{
    while(FirmwareUpdate_ErasedEnd < End)
    {
        if(FlashController_EraseSector(&FirmwareUpdate_Flash, FirmwareUpdate_SectorOf(FirmwareUpdate_ErasedEnd)) != FLASH_CONTROLLER_RESULT_OK)
        {
            return false;
        }

        FirmwareUpdate_ErasedEnd += FIRMWARE_IMAGE_SECTOR_SIZE;
    }

    return true;
}

bool FirmwareUpdate_Begin(const uint8_t *Data, uint16_t Length)
{
    uint32_t Size;

    FirmwareUpdate_State = FIRMWARE_UPDATE_IDLE;

    if((Data == NULL) || (Length != FIRMWARE_UPDATE_BEGIN_SIZE))
    {
        return false;
    }

    Size = FirmwareUpdate_Read32(&Data[0]);

    if((Size < 8U) || (Size > FIRMWARE_IMAGE_MAX_IMAGE_SIZE))
    {
        return false;
    }

    memset(&FirmwareUpdate_Header, 0, sizeof(FirmwareUpdate_Header));
    FirmwareUpdate_Header.ImageSize = Size;
    FirmwareUpdate_Header.ImageCRC = FirmwareUpdate_Read32(&Data[4]);
    FirmwareUpdate_Header.VersionMajor = FirmwareUpdate_Read16(&Data[8]);
    FirmwareUpdate_Header.VersionMinor = FirmwareUpdate_Read16(&Data[10]);
    FirmwareUpdate_Header.VersionPatch = FirmwareUpdate_Read16(&Data[12]);

    /* The first sector holds the header: erasing it forgets any earlier update straight away. */
    (void)FlashController_Init(&FirmwareUpdate_Flash);
    FirmwareUpdate_ErasedEnd = FIRMWARE_IMAGE_STAGING_ADDRESS;

    if(!FirmwareUpdate_EraseUpTo(FIRMWARE_IMAGE_STAGING_ADDRESS + 1U))
    {
        return false;
    }

    FirmwareUpdate_Received = 0U;
    FirmwareUpdate_State = FIRMWARE_UPDATE_RECEIVING;
    return true;
}

bool FirmwareUpdate_Write(uint16_t Block, uint8_t *Data, uint16_t Length)
{
    const uint32_t Remaining = FirmwareUpdate_Header.ImageSize - FirmwareUpdate_Received;
    uintptr_t Destination;
    uint16_t Padded;

    if((FirmwareUpdate_State != FIRMWARE_UPDATE_RECEIVING) || (Data == NULL) ||
       (((uint32_t)Block * FIRMWARE_UPDATE_BLOCK_SIZE) != FirmwareUpdate_Received) ||
       (Length == 0U) || (Length > FIRMWARE_UPDATE_BLOCK_SIZE) || (Length > Remaining) ||
       ((Length != FIRMWARE_UPDATE_BLOCK_SIZE) && (Length != Remaining)))
    {
        return false;
    }

    /* Flash takes 16-byte words: pad the last block with erased bytes. */
    Padded = (uint16_t)((Length + 15U) & ~15U);
    memset(&Data[Length], 0xFF, (size_t)(Padded - Length));

    Destination = FIRMWARE_IMAGE_STAGED_DATA_ADDRESS + FirmwareUpdate_Received;

    if(!FirmwareUpdate_EraseUpTo(Destination + Padded) ||
       (FlashController_Program(&FirmwareUpdate_Flash, Destination, Data, Padded) != FLASH_CONTROLLER_RESULT_OK) ||
       (FlashController_Verify(&FirmwareUpdate_Flash, Destination, Data, Padded) != FLASH_CONTROLLER_RESULT_OK))
    {
        FirmwareUpdate_State = FIRMWARE_UPDATE_IDLE;
        return false;
    }

    FirmwareUpdate_Received += Length;
    return true;
}

bool FirmwareUpdate_Finish(void)
{
    const uint32_t *Vectors = (const uint32_t *)FIRMWARE_IMAGE_STAGED_DATA_ADDRESS;
    uint32_t Crc;

    if((FirmwareUpdate_State != FIRMWARE_UPDATE_RECEIVING) || (FirmwareUpdate_Received != FirmwareUpdate_Header.ImageSize))
    {
        return false;
    }

    FirmwareUpdate_State = FIRMWARE_UPDATE_IDLE;

    /* Read what the flash holds, not what the cache remembers from before the erase. */
    SCB_InvalidateDCache_by_Addr((void *)FIRMWARE_IMAGE_STAGING_ADDRESS, (int32_t)(FIRMWARE_IMAGE_HEADER_SIZE + FirmwareUpdate_Header.ImageSize));

    Crc = FirmwareImage_Crc32(Vectors, FirmwareUpdate_Header.ImageSize);

    if((Crc != FirmwareUpdate_Header.ImageCRC) || !FirmwareImage_IsRunnable(Vectors))
    {
        return false;
    }

    /* Sealing is the last write: until it lands, the bootloader ignores staging. */
    FirmwareImage_SealHeader(&FirmwareUpdate_Header);

    if((FlashController_Program(&FirmwareUpdate_Flash, FIRMWARE_IMAGE_STAGING_ADDRESS,
                                &FirmwareUpdate_Header, sizeof(FirmwareUpdate_Header)) != FLASH_CONTROLLER_RESULT_OK) ||
       !FirmwareImage_IsStagedImageValid())
    {
        return false;
    }

    FirmwareUpdate_State = FIRMWARE_UPDATE_SEALED;
    FirmwareUpdate_SealedMilliseconds = SystemTime_GetMilliseconds();
    FirmwareUpdate_RestartRequested = true;
    return true;
}

void FirmwareUpdate_RequestRestart(void)
{
    FirmwareUpdate_SealedMilliseconds = SystemTime_GetMilliseconds();
    FirmwareUpdate_RestartRequested = true;
}

bool FirmwareUpdate_TakeRestartRequest(void)
{
    if(!FirmwareUpdate_RestartRequested ||
       ((uint32_t)(SystemTime_GetMilliseconds() - FirmwareUpdate_SealedMilliseconds) < FIRMWARE_UPDATE_RESTART_DELAY_MILLISECONDS))
    {
        return false;
    }

    FirmwareUpdate_RestartRequested = false;
    return true;
}
