/**
 * @file drive_update.c
 * @brief FIRMWARE.BIN on the drive (drive_update.h).
 */

#include "drive_update.h"

#include "disk.h"
#include "drive_info.h"
#include "fat_reader.h"
#include "firmware_image.h"
#include "firmware_update.h"
#include "firmware_version.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define DRIVE_UPDATE_FILE_NAME              "FIRMWARE.BIN"
#define DRIVE_UPDATE_CRC_OFFSET             (FIRMWARE_IMAGE_INFO_OFFSET + offsetof(FirmwareImage_InfoTypeDef, ImageCRC))

/* The running firmware's own info block. Read through a pointer: its size and CRC were written in after linking. */
extern const FirmwareImage_InfoTypeDef FirmwareInfo;

typedef enum
{
    DRIVE_UPDATE_GOOD = 0,
    DRIVE_UPDATE_ALREADY_INSTALLED,
    DRIVE_UPDATE_NOT_FIRMWARE,
    DRIVE_UPDATE_DAMAGED,
    DRIVE_UPDATE_OLDER
} DriveUpdate_VerdictTypeDef;

static uint32_t DriveUpdate_VersionNumber(uint16_t Major, uint16_t Minor, uint16_t Patch)
{
    return ((uint32_t)Major << 20U) | ((uint32_t)(Minor & 0x3FFU) << 10U) | (uint32_t)(Patch & 0x3FFU);
}

/*
 * Check the file and work out the CRC-32 of the whole of it, which the update
 * path is given as for a USB update.
 */
static DriveUpdate_VerdictTypeDef DriveUpdate_Judge(const FAT_FileTypeDef *File, FirmwareImage_InfoTypeDef *Info, uint32_t *FileCrc)
{
    const volatile FirmwareImage_InfoTypeDef *Running = &FirmwareInfo;
    uint8_t Buffer[FIRMWARE_UPDATE_BLOCK_SIZE];
    uint32_t Vectors[2];
    uint32_t StampedCrc = 0U;
    uint32_t Offset;

    if((File->Size < (FIRMWARE_IMAGE_INFO_OFFSET + sizeof(*Info))) || (File->Size > FIRMWARE_IMAGE_MAX_IMAGE_SIZE) ||
       !FAT_Read(File, 0U, Vectors, sizeof(Vectors)) ||
       !FAT_Read(File, FIRMWARE_IMAGE_INFO_OFFSET, Info, sizeof(*Info)))
    {
        return DRIVE_UPDATE_NOT_FIRMWARE;
    }

    if((Info->Magic != FIRMWARE_IMAGE_INFO_MAGIC) || (Info->InfoVersion != FIRMWARE_IMAGE_INFO_VERSION) ||
       (Info->Board != FIRMWARE_IMAGE_BOARD) || !FirmwareImage_IsRunnable(Vectors))
    {
        return DRIVE_UPDATE_NOT_FIRMWARE;
    }

    if(Info->ImageSize != File->Size)
    {
        return DRIVE_UPDATE_DAMAGED;
    }

    /* Both CRCs in one pass: the stamped one counts its own member as zero. */
    *FileCrc = 0U;

    for(Offset = 0U; Offset < File->Size; Offset += FIRMWARE_UPDATE_BLOCK_SIZE)
    {
        const uint32_t Count = ((File->Size - Offset) > FIRMWARE_UPDATE_BLOCK_SIZE) ? FIRMWARE_UPDATE_BLOCK_SIZE : (File->Size - Offset);

        if(!FAT_Read(File, Offset, Buffer, Count))
        {
            return DRIVE_UPDATE_DAMAGED;
        }

        *FileCrc = FirmwareImage_Crc32Continue(*FileCrc, Buffer, Count);

        if((DRIVE_UPDATE_CRC_OFFSET >= Offset) && (DRIVE_UPDATE_CRC_OFFSET < (Offset + Count)))
        {
            memset(&Buffer[DRIVE_UPDATE_CRC_OFFSET - Offset], 0, sizeof(uint32_t));
        }

        StampedCrc = FirmwareImage_Crc32Continue(StampedCrc, Buffer, Count);
    }

    if(StampedCrc != Info->ImageCRC)
    {
        return DRIVE_UPDATE_DAMAGED;
    }

    /* This very image already runs: it was installed, and the file outlived a restart. */
    if((Running->ImageCRC != 0U) && (Running->ImageCRC == Info->ImageCRC) && (Running->ImageSize == Info->ImageSize))
    {
        return DRIVE_UPDATE_ALREADY_INSTALLED;
    }

    if(DriveUpdate_VersionNumber(Info->VersionMajor, Info->VersionMinor, Info->VersionPatch) <
       DriveUpdate_VersionNumber(FIRMWARE_VERSION_MAJOR, FIRMWARE_VERSION_MINOR, FIRMWARE_VERSION_PATCH))
    {
        return DRIVE_UPDATE_OLDER;
    }

    return DRIVE_UPDATE_GOOD;
}

/* Copy the file into staging through the same steps as a USB update. */
static bool DriveUpdate_Stage(const FAT_FileTypeDef *File, const FirmwareImage_InfoTypeDef *Info, uint32_t FileCrc)
{
    uint8_t Buffer[FIRMWARE_UPDATE_BLOCK_SIZE];
    uint8_t Begin[FIRMWARE_UPDATE_BEGIN_SIZE] = { 0 };
    const uint32_t Size = File->Size;

    memcpy(&Begin[0], &Size, sizeof(Size));
    memcpy(&Begin[4], &FileCrc, sizeof(FileCrc));
    memcpy(&Begin[8], &Info->VersionMajor, sizeof(uint16_t));
    memcpy(&Begin[10], &Info->VersionMinor, sizeof(uint16_t));
    memcpy(&Begin[12], &Info->VersionPatch, sizeof(uint16_t));

    if(!FirmwareUpdate_Begin(Begin, sizeof(Begin)))
    {
        return false;
    }

    for(uint32_t Offset = 0U; Offset < Size; Offset += FIRMWARE_UPDATE_BLOCK_SIZE)
    {
        const uint16_t Count = (uint16_t)(((Size - Offset) > FIRMWARE_UPDATE_BLOCK_SIZE) ? FIRMWARE_UPDATE_BLOCK_SIZE : (Size - Offset));

        if(!FAT_Read(File, Offset, Buffer, Count) ||
           !FirmwareUpdate_Write((uint16_t)(Offset / FIRMWARE_UPDATE_BLOCK_SIZE), Buffer, Count))
        {
            return false;
        }
    }

    return FirmwareUpdate_Finish();
}

static DriveUpdate_ResultTypeDef DriveUpdate_Reject(uint32_t Entry, const char *Problem)
{
    (void)FAT_DeleteFile(Entry);
    (void)Disk_Flush();
    DriveInfo_SetUpdateProblem(Problem);
    return DRIVE_UPDATE_REJECTED;
}

DriveUpdate_ResultTypeDef DriveUpdate_Check(bool HostFinished)
{
    FirmwareImage_InfoTypeDef Info;
    FAT_FileTypeDef File;
    uint32_t Entry;
    uint32_t FileCrc = 0U;
    DriveUpdate_VerdictTypeDef Verdict;

    if(!FAT_Mount() || !FAT_FindFile(DRIVE_UPDATE_FILE_NAME, &File, &Entry))
    {
        return DRIVE_UPDATE_NONE;
    }

    Verdict = DriveUpdate_Judge(&File, &Info, &FileCrc);

    if(Verdict == DRIVE_UPDATE_ALREADY_INSTALLED)
    {
        (void)FAT_DeleteFile(Entry);
        (void)Disk_Flush();
        return DRIVE_UPDATE_NONE;
    }

    /* Perhaps only half copied: wait until the computer is done with the drive. */
    if((Verdict != DRIVE_UPDATE_GOOD) && !HostFinished)
    {
        return DRIVE_UPDATE_WAITING;
    }

    switch(Verdict)
    {
        case DRIVE_UPDATE_GOOD:
            break;

        case DRIVE_UPDATE_NOT_FIRMWARE:
            return DriveUpdate_Reject(Entry, "it isn't firmware for this DualSlide");

        case DRIVE_UPDATE_OLDER:
            return DriveUpdate_Reject(Entry, "it is older than the firmware this DualSlide has");

        case DRIVE_UPDATE_DAMAGED:
        default:
            return DriveUpdate_Reject(Entry, "it is incomplete or damaged");
    }

    if(!DriveUpdate_Stage(&File, &Info, FileCrc))
    {
        return DriveUpdate_Reject(Entry, "it could not be stored; try again");
    }

    /* Staged and sealed: the file has done its job. The restart follows (firmware_update.h). */
    (void)FAT_DeleteFile(Entry);
    (void)Disk_Flush();
    DriveInfo_SetUpdateProblem(NULL);
    return DRIVE_UPDATE_INSTALLING;
}
