/**
 * @file firmware_image.h
 * @brief Where the bootloader, the firmware and a downloaded update live in
 *        Bank 1, and how a staged update is checked. Shared by the bootloader
 *        (bootloader/) and the firmware's updater (firmware_update.h).
 *
 *   0x08000000   16 KB   bootloader       never changed by an update
 *   0x08004000  240 KB   firmware         what runs
 *   0x08040000  256 KB   staging          a downloaded update: header, then image
 *
 * The firmware downloads a new image into staging while it keeps running, and
 * writes the header last, once the whole image is in and its CRC matches. At
 * every start the bootloader looks for a valid header; if there is one it
 * copies the image over the firmware, checks the copy, erases the header and
 * starts the new firmware. Power lost at any point leaves either the old
 * firmware or a valid staged image, which the next start installs again.
 *
 * Bank 2 (the DUALSLIDE drive and saves) is never touched.
 */

#ifndef FIRMWARE_IMAGE_H
#define FIRMWARE_IMAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FIRMWARE_IMAGE_SECTOR_SIZE          (8192UL)
#define FIRMWARE_IMAGE_BANK_1_ADDRESS       (0x08000000UL)

#define FIRMWARE_IMAGE_BOOTLOADER_ADDRESS   (0x08000000UL)
#define FIRMWARE_IMAGE_BOOTLOADER_SIZE      (16UL * 1024UL)

#define FIRMWARE_IMAGE_APPLICATION_ADDRESS  (0x08004000UL)
#define FIRMWARE_IMAGE_APPLICATION_SIZE     (240UL * 1024UL)

#define FIRMWARE_IMAGE_STAGING_ADDRESS      (0x08040000UL)
#define FIRMWARE_IMAGE_STAGING_SIZE         (256UL * 1024UL)

/** The staged image starts after its header, on a flash word. */
#define FIRMWARE_IMAGE_HEADER_SIZE          (32UL)
#define FIRMWARE_IMAGE_STAGED_DATA_ADDRESS  (FIRMWARE_IMAGE_STAGING_ADDRESS + FIRMWARE_IMAGE_HEADER_SIZE)

/** "DSFW" */
#define FIRMWARE_IMAGE_MAGIC                (0x57465344UL)

/**
 * @brief Header at the start of staging, written once the image is complete.
 */
typedef struct
{
    uint32_t Magic;                         /* FIRMWARE_IMAGE_MAGIC */
    uint32_t ImageSize;                     /* Bytes, at most FIRMWARE_IMAGE_APPLICATION_SIZE */
    uint32_t ImageCRC;                      /* CRC-32 (zlib) of the image */
    uint16_t VersionMajor;                  /* As the computer described it; for information */
    uint16_t VersionMinor;
    uint16_t VersionPatch;
    uint16_t Reserved0;
    uint32_t Reserved1[2];
    uint32_t HeaderCRC;                     /* CRC-32 of the 28 bytes before this member */
} FirmwareImage_HeaderTypeDef;

_Static_assert(sizeof(FirmwareImage_HeaderTypeDef) == FIRMWARE_IMAGE_HEADER_SIZE, "Firmware image header layout changed");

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
