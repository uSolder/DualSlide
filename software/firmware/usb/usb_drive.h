/**
 * @file usb_drive.h
 * @brief Prepares the game disk (disk.h) and shares it with a USB host as a drive.
 *
 * A disk without a filesystem is formatted as FAT12, labelled DUALSLIDE,
 * before it is shared. The drive is one interface of the composite USB
 * device (usb_composite.h); the stream (usb_stream.h) is the other.
 */

#ifndef USB_DRIVE_H
#define USB_DRIVE_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** What USBDrive_Init() made of the drive. */
typedef enum
{
    USB_DRIVE_STATE_READY = 0,              /* Shared, with its games */
    USB_DRIVE_STATE_UNREADABLE,             /* Can't be read; not erased unless the person chooses (USBDrive_EraseUnreadable()) */
    USB_DRIVE_STATE_LEFT_OUT,               /* Not read at all, after starts that kept failing */
    USB_DRIVE_STATE_FAILED                  /* The Flash couldn't be set up, formatted or written */
} USBDrive_StateTypeDef;

/**
 * @brief Prepare the game disk and attach to the bus as a USB drive and stream.
 *        USB always comes up; without a usable disk (or WithDisk false) the
 *        computer sees a drive with no disk in it.
 *
 * @return true when the drive is shared.
 */
bool USBDrive_Init(bool WithDisk);

/** @brief What USBDrive_Init() made of the drive. Unless READY, USB still works, with no disk in the drive. */
USBDrive_StateTypeDef USBDrive_GetState(void);

/**
 * @brief Erase a drive that couldn't be read and start it again, empty, when
 *        the person chooses to. Everything on it is lost.
 * @return true when the drive is ready again.
 */
bool USBDrive_EraseUnreadable(void);

/**
 * @brief Serve the host and write cached data to the disk. Call every frame.
 */
void USBDrive_Process(void);

/**
 * @brief Say whether a game is running. Bundled assets are installed only
 *        while none is (bundle_install.h).
 *
 * They install by themselves: once the computer ejects the drive or is
 * unplugged, or, still attached, once it has written nothing for 3 s and
 * every game file is whole. Then the drive leaves the bus for the install
 * and comes back, so the computer reads it afresh.
 */
void USBDrive_SetGameRunning(bool Running);

/**
 * @brief Report, once, that the host has finished changing the disk.
 *
 * The host counts as finished when it has written nothing for a second, or
 * has ejected the drive.
 *
 * @return true when the disk changed since the last true; the caller should
 *         read it afresh.
 */
bool USBDrive_TakeChanges(void);

/**
 * @brief Detach from the bus and make everything written permanent.
 */
void USBDrive_Deinit(void);

#ifdef __cplusplus
}
#endif

#endif /* USB_DRIVE_H */
