/**
 * @file firmware_update.h
 * @brief Downloads a firmware update into staging while the DualSlide keeps
 *        running, then asks for the restart that installs it.
 *
 * The computer drives it through vendor requests on the stream interface
 * (usb_stream.h, docs/web-integration.md):
 *
 *   BEGIN   size, CRC and version of the image to come; forgets any earlier one
 *   WRITE   the image in order, FIRMWARE_UPDATE_BLOCK_SIZE bytes at a time
 *   FINISH  checks the whole image and seals it; the DualSlide then restarts,
 *           the bootloader installs it, and the new firmware comes straight on
 *
 * Each step refuses (the request stalls) rather than store anything doubtful,
 * and nothing is installed until FINISH has sealed a complete, checked image.
 * The steps run in USB interrupt context; each erases or programs at most a
 * sector and a block of flash.
 */

#ifndef FIRMWARE_UPDATE_H
#define FIRMWARE_UPDATE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Bytes per WRITE, apart from the last, which may be shorter. */
#define FIRMWARE_UPDATE_BLOCK_SIZE          (1024U)

/** Bytes of BEGIN's data: u32 size, u32 CRC-32, u16 major, minor, patch, reserved. */
#define FIRMWARE_UPDATE_BEGIN_SIZE          (16U)

/**
 * @brief Start receiving an image.
 *
 * @param Data FIRMWARE_UPDATE_BEGIN_SIZE bytes, little-endian.
 * @return false when the size does not fit or the flash cannot be erased.
 */
bool FirmwareUpdate_Begin(const uint8_t *Data, uint16_t Length);

/**
 * @brief Store the next block of the image.
 *
 * @param Block  Index of the block; blocks must come in order from 0.
 * @param Data   The block, in a buffer of at least FIRMWARE_UPDATE_BLOCK_SIZE
 *               bytes: a short last block is padded in place.
 * @param Length FIRMWARE_UPDATE_BLOCK_SIZE, or less for the last block.
 */
bool FirmwareUpdate_Write(uint16_t Block, uint8_t *Data, uint16_t Length);

/**
 * @brief Check the complete image and seal it for the bootloader.
 *
 * @return false when bytes are missing, the CRC differs, or the image would
 *         not run from the firmware slot. Nothing is installed then.
 */
bool FirmwareUpdate_Finish(void);

/**
 * @brief Report, once, that an update is sealed and the DualSlide should
 *        restart to install it (Board_RestartAndResume()). Holds back for a
 *        moment after FINISH, so the computer hears that FINISH succeeded.
 */
bool FirmwareUpdate_TakeRestartRequest(void);

/**
 * @brief Ask for a restart with nothing to install, held back like one after
 *        FINISH. Used to bring the drive back after the computer ejected it
 *        (drive_update.h).
 */
void FirmwareUpdate_RequestRestart(void);

#ifdef __cplusplus
}
#endif

#endif /* FIRMWARE_UPDATE_H */
