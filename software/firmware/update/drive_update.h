/**
 * @file drive_update.h
 * @brief Installs FIRMWARE.BIN from the top of the DUALSLIDE drive.
 *
 * The website saves the newest firmware image there, in any browser
 * (docs/web-integration.md, "The drive"). Once the computer has finished
 * with the drive, the file is checked as thoroughly as an update sent over
 * USB, using the image's own info block (firmware_image.h): firmware for this
 * board, complete, not damaged, and at least as new as what runs. A good one
 * is copied into staging, deleted, and the DualSlide restarts to install it;
 * games, assets and saves stay. Anything else is deleted and reported in
 * DSINFO.TXT (drive_info.h) as update_problem=.
 *
 * Call from the main loop only.
 */

#ifndef DRIVE_UPDATE_H
#define DRIVE_UPDATE_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    DRIVE_UPDATE_NONE = 0,                  /* No FIRMWARE.BIN */
    DRIVE_UPDATE_WAITING,                   /* Not good yet; the computer may still be writing it */
    DRIVE_UPDATE_INSTALLING,                /* Staged and deleted: a restart is requested (firmware_update.h) */
    DRIVE_UPDATE_REJECTED                   /* Deleted, and the reason given in DSINFO.TXT */
} DriveUpdate_ResultTypeDef;

/**
 * @brief Look at FIRMWARE.BIN and act on it.
 *
 * @param HostFinished true when the computer can no longer be writing the
 *        file: at start-up, after an eject, or once it is unplugged. Until
 *        then a file that is not good is left alone, as it may be unfinished.
 */
DriveUpdate_ResultTypeDef DriveUpdate_Check(bool HostFinished);

#ifdef __cplusplus
}
#endif

#endif /* DRIVE_UPDATE_H */
