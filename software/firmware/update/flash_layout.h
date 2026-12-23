/**
 * @file flash_layout.h
 * @brief The one place that says where everything lives in flash.
 *
 * Read by the C code (firmware_image.h, disk.c through the linker), by both
 * linker scripts (run through the C preprocessor, CMakeLists.txt), and by
 * tools/firmware_release.py. Plain numbers and + only, so all of them can.
 *
 *   Bank 1 (512 KB, 64 sectors of 8 KB)
 *     0x08000000   16 KB   bootloader       never changed by an update
 *     0x08004000  176 KB   firmware slot    what runs
 *     0x08030000  176 KB   staging          a downloaded update: header, then image
 *     0x0805C000  144 KB   drive, part 2    18 sectors
 *   Bank 2 (512 KB, 64 sectors of 8 KB)
 *     0x08100000  496 KB   drive, part 1    62 sectors, the map sectors first
 *     0x0817C000   16 KB   storage          settings and saves
 *
 * The drive is 80 sectors in two parts. disk.c numbers them part 1 then part
 * 2, so its two map sectors, written at every flush, are in Bank 2, away
 * from the code that runs from Bank 1.
 */

#ifndef FLASH_LAYOUT_H
#define FLASH_LAYOUT_H

#define FLASH_LAYOUT_SECTOR_SIZE            8192

#define FLASH_LAYOUT_BANK_1_ADDRESS         0x08000000
#define FLASH_LAYOUT_BANK_2_ADDRESS         0x08100000
#define FLASH_LAYOUT_BANK_SIZE              0x80000

#define FLASH_LAYOUT_BOOTLOADER_ADDRESS     FLASH_LAYOUT_BANK_1_ADDRESS
#define FLASH_LAYOUT_BOOTLOADER_SIZE        0x4000      /* 16 KB */

#define FLASH_LAYOUT_SLOT_ADDRESS           (FLASH_LAYOUT_BOOTLOADER_ADDRESS + FLASH_LAYOUT_BOOTLOADER_SIZE)
#define FLASH_LAYOUT_SLOT_SIZE              0x2C000     /* 176 KB */

#define FLASH_LAYOUT_STAGING_ADDRESS        (FLASH_LAYOUT_SLOT_ADDRESS + FLASH_LAYOUT_SLOT_SIZE)
#define FLASH_LAYOUT_STAGING_SIZE           0x2C000     /* 176 KB */

/* The drive's second part fills the rest of Bank 1. */
#define FLASH_LAYOUT_DRIVE_2_ADDRESS        (FLASH_LAYOUT_STAGING_ADDRESS + FLASH_LAYOUT_STAGING_SIZE)
#define FLASH_LAYOUT_DRIVE_2_SIZE           0x24000     /* 144 KB */

#define FLASH_LAYOUT_DRIVE_1_ADDRESS        FLASH_LAYOUT_BANK_2_ADDRESS
#define FLASH_LAYOUT_DRIVE_1_SIZE           0x7C000     /* 496 KB */

#define FLASH_LAYOUT_STORAGE_ADDRESS        (FLASH_LAYOUT_DRIVE_1_ADDRESS + FLASH_LAYOUT_DRIVE_1_SIZE)
#define FLASH_LAYOUT_STORAGE_SIZE           0x4000      /* 16 KB */

#endif /* FLASH_LAYOUT_H */
