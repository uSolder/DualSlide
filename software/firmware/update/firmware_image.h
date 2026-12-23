/**
 * @file firmware_image.h
 * @brief Where the bootloader, the firmware and a downloaded update live in
 *        Bank 1, and how a staged update is checked. Shared by the bootloader
 *        (bootloader/) and the firmware's updater (firmware_update.h). The
 *        addresses and sizes are in flash_layout.h.
 *
 * The firmware downloads a new image into staging while it keeps running, and
 * writes the header last, once the whole image is in and its CRC matches. At
 * every start the bootloader looks for a valid header; if there is one it
 * copies the image over the firmware, checks the copy, erases the header and
 * starts the new firmware. Power lost at any point leaves either the old
 * firmware or a valid staged image, which the next start installs again.
 *
 * The drive and the saves are never touched.
 */

#ifndef FIRMWARE_IMAGE_H
#define FIRMWARE_IMAGE_H

#include "flash_layout.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FIRMWARE_IMAGE_SECTOR_SIZE          ((uint32_t)FLASH_LAYOUT_SECTOR_SIZE)
#define FIRMWARE_IMAGE_BANK_1_ADDRESS       ((uint32_t)FLASH_LAYOUT_BANK_1_ADDRESS)

#define FIRMWARE_IMAGE_BOOTLOADER_ADDRESS   ((uint32_t)FLASH_LAYOUT_BOOTLOADER_ADDRESS)
#define FIRMWARE_IMAGE_BOOTLOADER_SIZE      ((uint32_t)FLASH_LAYOUT_BOOTLOADER_SIZE)

#define FIRMWARE_IMAGE_APPLICATION_ADDRESS  ((uint32_t)FLASH_LAYOUT_SLOT_ADDRESS)
#define FIRMWARE_IMAGE_APPLICATION_SIZE     ((uint32_t)FLASH_LAYOUT_SLOT_SIZE)

#define FIRMWARE_IMAGE_STAGING_ADDRESS      ((uint32_t)FLASH_LAYOUT_STAGING_ADDRESS)
#define FIRMWARE_IMAGE_STAGING_SIZE         ((uint32_t)FLASH_LAYOUT_STAGING_SIZE)

/** The staged image starts after its header, on a flash word. */
#define FIRMWARE_IMAGE_HEADER_SIZE          (32UL)
#define FIRMWARE_IMAGE_STAGED_DATA_ADDRESS  (FIRMWARE_IMAGE_STAGING_ADDRESS + FIRMWARE_IMAGE_HEADER_SIZE)

/** The largest image: it must fit the slot, and staging with its header (176 KB less 32 bytes). */
#define FIRMWARE_IMAGE_MAX_IMAGE_SIZE       ((FIRMWARE_IMAGE_STAGING_SIZE - FIRMWARE_IMAGE_HEADER_SIZE) < FIRMWARE_IMAGE_APPLICATION_SIZE ? \
                                             (FIRMWARE_IMAGE_STAGING_SIZE - FIRMWARE_IMAGE_HEADER_SIZE) : FIRMWARE_IMAGE_APPLICATION_SIZE)

_Static_assert((FLASH_LAYOUT_SLOT_ADDRESS % FLASH_LAYOUT_SECTOR_SIZE) == 0, "The slot must start on a sector");
_Static_assert((FLASH_LAYOUT_STAGING_ADDRESS % FLASH_LAYOUT_SECTOR_SIZE) == 0, "Staging must start on a sector");
_Static_assert((FLASH_LAYOUT_DRIVE_2_ADDRESS % FLASH_LAYOUT_SECTOR_SIZE) == 0, "The drive must start on a sector");
_Static_assert((FLASH_LAYOUT_DRIVE_2_ADDRESS + FLASH_LAYOUT_DRIVE_2_SIZE) == (FLASH_LAYOUT_BANK_1_ADDRESS + FLASH_LAYOUT_BANK_SIZE), "Bank 1 must be filled exactly");
_Static_assert((FLASH_LAYOUT_STORAGE_ADDRESS + FLASH_LAYOUT_STORAGE_SIZE) == (FLASH_LAYOUT_BANK_2_ADDRESS + FLASH_LAYOUT_BANK_SIZE), "Bank 2 must be filled exactly");
_Static_assert(((FLASH_LAYOUT_DRIVE_1_SIZE + FLASH_LAYOUT_DRIVE_2_SIZE) / FLASH_LAYOUT_SECTOR_SIZE) == 80, "The drive is 80 sectors");

/** "DSFW" */
#define FIRMWARE_IMAGE_MAGIC                (0x57465344UL)

/**
 * @brief Header at the start of staging, written once the image is complete.
 */
typedef struct
{
    uint32_t Magic;                         /* FIRMWARE_IMAGE_MAGIC */
    uint32_t ImageSize;                     /* Bytes, at most FIRMWARE_IMAGE_MAX_IMAGE_SIZE */
    uint32_t ImageCRC;                      /* CRC-32 (zlib) of the image */
    uint16_t VersionMajor;                  /* As the computer described it; for information */
    uint16_t VersionMinor;
    uint16_t VersionPatch;
    uint16_t Reserved0;
    uint32_t Reserved1[2];
    uint32_t HeaderCRC;                     /* CRC-32 of the 28 bytes before this member */
} FirmwareImage_HeaderTypeDef;

_Static_assert(sizeof(FirmwareImage_HeaderTypeDef) == FIRMWARE_IMAGE_HEADER_SIZE, "Firmware image header layout changed");

/*
 * Every firmware image describes itself in an info block at a fixed offset,
 * after the vector table, so a copy of it (FIRMWARE.BIN on the drive) can be
 * checked with nothing else to go on. The build writes the size and CRC in
 * after linking (tools/stamp_firmware.py).
 */
#define FIRMWARE_IMAGE_INFO_OFFSET          (0x400UL)
#define FIRMWARE_IMAGE_INFO_MAGIC           (0x4F464E49UL)  /* "INFO" */
#define FIRMWARE_IMAGE_INFO_VERSION         (1U)

/** The board this firmware is for: DualSlide board revision 1. */
#define FIRMWARE_IMAGE_BOARD                (1U)

typedef struct
{
    uint32_t Magic;                         /* FIRMWARE_IMAGE_INFO_MAGIC */
    uint16_t InfoVersion;                   /* FIRMWARE_IMAGE_INFO_VERSION */
    uint16_t Board;                         /* FIRMWARE_IMAGE_BOARD */
    uint16_t VersionMajor;
    uint16_t VersionMinor;
    uint16_t VersionPatch;
    uint16_t Reserved;
    uint32_t ImageSize;                     /* Bytes, written in after linking */
    uint32_t ImageCRC;                      /* CRC-32 of the image with this member zero, written in after linking */
} FirmwareImage_InfoTypeDef;

_Static_assert(sizeof(FirmwareImage_InfoTypeDef) == 24U, "Firmware image info layout changed");

/**
 * @brief Continue a CRC-32 over more bytes: zlib's crc32(Crc, Data, Size).
 *        Start from 0.
 */
uint32_t FirmwareImage_Crc32Continue(uint32_t Crc, const void *Data, size_t Size);

/**
 * @brief CRC-32 as zlib computes it (crc32() in Python, JS libraries alike).
 */
uint32_t FirmwareImage_Crc32(const void *Data, size_t Size);

/**
 * @brief Fill in Magic and HeaderCRC of a header whose other members are set.
 */
void FirmwareImage_SealHeader(FirmwareImage_HeaderTypeDef *Header);

/**
 * @brief Whether staging holds a complete update: the header is sealed, the
 *        size fits and the image's CRC matches.
 */
bool FirmwareImage_IsStagedImageValid(void);

/**
 * @brief Whether an image starts with a vector table the firmware slot can
 *        run: a stack in RAM, and a reset handler inside the firmware slot.
 *
 * @param Vectors The image's first two words.
 */
bool FirmwareImage_IsRunnable(const uint32_t Vectors[2]);

#ifdef __cplusplus
}
#endif

#endif /* FIRMWARE_IMAGE_H */
