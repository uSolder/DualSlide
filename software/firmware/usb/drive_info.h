/**
 * @file drive_info.h
 * @brief DSINFO.TXT: the DualSlide describes itself on its own drive.
 *
 * A read-only text file at the top of the DUALSLIDE drive, for computers and
 * the website in any browser (docs/web-integration.md, "The drive"):
 *
 *     DualSlide
 *     firmware=1.1.0
 *     serial=A1B2C3D4
 *     drive_bytes=491520
 *     free_bytes=350208
 *
 * The file is made at start-up, before the computer sees the drive, and has a
 * fixed size (the text is padded with spaces). Its contents are written as
 * the computer reads them, so free_bytes is always as the drive is then.
 * Should the computer write over its sectors (it deleted the file and reused
 * the space, or reformatted the drive), the file is left alone until the next
 * start, which makes it again.
 */

#ifndef DRIVE_INFO_H
#define DRIVE_INFO_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Make DSINFO.TXT, or find it. Call once the disk is formatted and
 *        before the drive is shared.
 */
void DriveInfo_Prepare(void);

/**
 * @brief Put the current text into blocks the computer is reading, where they
 *        are DSINFO.TXT's.
 */
void DriveInfo_Read(uint32_t Block, uint8_t *Data, uint32_t Count);

/**
 * @brief Note blocks the computer is writing.
 */
void DriveInfo_NoteWrite(uint32_t Block, uint32_t Count);

/**
 * @brief Report a firmware file on the drive that was not installed, as
 *        update_problem= until the next start. NULL clears it.
 */
void DriveInfo_SetUpdateProblem(const char *Problem);

/**
 * @brief Keep the current update_problem= over the restart that follows, so
 *        it can still be read after the DualSlide restarts to bring the drive
 *        back. It lasts that one restart only.
 */
void DriveInfo_KeepUpdateProblem(void);

#ifdef __cplusplus
}
#endif

#endif /* DRIVE_INFO_H */
