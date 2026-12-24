/**
 * @file usb_drive.c
 * @brief Prepares the game disk and shares it with a USB host as a drive.
 */

#include "usb_drive.h"

#include "bundle_install.h"
#include "chip.h"
#include "disk.h"
#include "drive_info.h"
#include "drive_update.h"
#include "fat_format.h"
#include "firmware_update.h"
#include "system_time.h"
#include "usb_composite.h"
#include "usb_msc.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

_Static_assert(USB_MSC_BLOCK_SIZE == DISK_BLOCK_SIZE, "USB and disk block sizes must match");

#define USB_DRIVE_VOLUME_LABEL              "DUALSLIDE"

/* The host counts as finished once it has written nothing for this long. */
#define USB_DRIVE_QUIET_MILLISECONDS        (1000U)

/*
 * Bundles are installed with the computer still attached once it has written
 * nothing for this long and every game file is whole; or, if one stays
 * incomplete, once it has written nothing for the longer time, as that copy
 * was abandoned.
 */
#define USB_DRIVE_INSTALL_QUIET_MILLISECONDS        (3000U)
#define USB_DRIVE_ABANDONED_QUIET_MILLISECONDS      (30000U)

/* Off the bus for this long, so the computer sees the drive go and come back. */
#define USB_DRIVE_RECONNECT_MILLISECONDS    (100U)

/* -------------------------------------------------------------------------- */
/* Private data                                                               */
/* -------------------------------------------------------------------------- */

static bool USBDrive_Shared;
static bool USBDrive_Changed;
static USBDrive_StateTypeDef USBDrive_State = USB_DRIVE_STATE_FAILED;
static uint32_t USBDrive_LastWriteMilliseconds;

/* FIRMWARE.BIN (drive_update.h): written to since it was last looked at, and looked at while still in use. */
static bool USBDrive_FirmwareCheckDue;
static bool USBDrive_FirmwareCheckedQuiet;

/* Bundles (bundle_install.h): written to since the last install, a game is running, and off the bus since. */
static bool USBDrive_InstallDue;
static bool USBDrive_GameRunning;
static bool USBDrive_Reconnecting;
static uint32_t USBDrive_DisconnectMilliseconds;

/* The game files as found once the computer went quiet; looked at again after its next write. */
static bool USBDrive_Surveyed;
static BundleInstall_SurveyTypeDef USBDrive_Survey;

/* -------------------------------------------------------------------------- */
/* Medium                                                                     */
/* -------------------------------------------------------------------------- */

static bool USBDrive_Read(void *Context, uint32_t Block, uint8_t *Data, uint32_t Count)
{
    (void)Context;

    if(!Disk_Read(Block, Data, Count))
    {
        return false;
    }

    DriveInfo_Read(Block, Data, Count);
    return true;
}

static bool USBDrive_Write(void *Context, uint32_t Block, const uint8_t *Data, uint32_t Count)
{
    (void)Context;

    USBDrive_Changed = true;
    USBDrive_LastWriteMilliseconds = SystemTime_GetMilliseconds();
    USBDrive_FirmwareCheckDue = true;
    USBDrive_FirmwareCheckedQuiet = false;
    USBDrive_InstallDue = true;
    USBDrive_Surveyed = false;
    DriveInfo_NoteWrite(Block, Count);

    return Disk_Write(Block, Data, Count);
}

static bool USBDrive_Flush(void *Context)
{
    (void)Context;

    return Disk_Flush();
}

static USBMSC_MediaTypeDef USBDrive_Media =
{
    .BlockCount = 0U,
    .Read = USBDrive_Read,
    .Write = USBDrive_Write,
    .Flush = USBDrive_Flush,
    .Context = NULL
};

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

/* USB without the drive: the computer sees no disk in it, and the stream (firmware updates) still works. */
static bool USBDrive_ShareNothing(USBDrive_StateTypeDef State)
{
    USBDrive_State = State;
    USBDrive_Media.BlockCount = 0U;
    USBDrive_Shared = USBComposite_Init(&USBDrive_Media);

    return false;
}

/* The disk is ready: format it if it is new, catch up on what is waiting, and share it. */
static bool USBDrive_Start(void)
{
    uint8_t Boot[DISK_BLOCK_SIZE];

    /*
     * Each DualSlide's drive has its own serial number, from its chip. Only a
     * drive whose first block reads, and holds no filesystem, is formatted:
     * one that can't be read is left for the person to decide.
     */
    if(!Disk_Read(0U, Boot, 1U))
    {
        return USBDrive_ShareNothing(USB_DRIVE_STATE_UNREADABLE);
    }

    if(!FATFormat_IsFormatted() && !FATFormat_Format(USB_DRIVE_VOLUME_LABEL, Chip_GetSerialNumber()))
    {
        return USBDrive_ShareNothing(USB_DRIVE_STATE_FAILED);
    }

    /*
     * Before the computer sees the drive: firmware left there, then an install
     * cut short and bundles still waiting (the cable may have been pulled to
     * finish them), then DSINFO.TXT, so its free space is as they left it.
     */
    (void)DriveUpdate_Check(true);
    (void)BundleInstall_Recover();
    (void)BundleInstall_Run();
    DriveInfo_Prepare();

    USBDrive_State = USB_DRIVE_STATE_READY;
    USBDrive_Media.BlockCount = Disk_GetBlockCount();
    USBDrive_Shared = USBComposite_Init(&USBDrive_Media);

    return USBDrive_Shared;
}

bool USBDrive_Init(bool WithDisk)
{
    USBDrive_Shared = false;
    USBDrive_Changed = false;
    USBDrive_FirmwareCheckDue = false;
    USBDrive_FirmwareCheckedQuiet = false;
    USBDrive_InstallDue = false;
    USBDrive_Reconnecting = false;
    USBDrive_Surveyed = false;

    /* Left out after starts that kept failing (board.h): the disk is not even read. */
    if(!WithDisk)
    {
        return USBDrive_ShareNothing(USB_DRIVE_STATE_LEFT_OUT);
    }

    if(!Disk_Init())
    {
        return USBDrive_ShareNothing((Disk_GetStatus() == DISK_STATUS_UNREADABLE) ? USB_DRIVE_STATE_UNREADABLE : USB_DRIVE_STATE_FAILED);
    }

    return USBDrive_Start();
}

USBDrive_StateTypeDef USBDrive_GetState(void)
{
    return USBDrive_State;
}

bool USBDrive_EraseUnreadable(void)
{
    if(USBDrive_State != USB_DRIVE_STATE_UNREADABLE)
    {
        return false;
    }

    if(USBDrive_Shared)
    {
        USBComposite_Deinit();
        USBDrive_Shared = false;
    }

    /* A disk whose map can't be read starts again empty; one whose filesystem can't be read is formatted. */
    if(((Disk_GetStatus() == DISK_STATUS_UNREADABLE) && !Disk_Erase()) ||
       !FATFormat_Format(USB_DRIVE_VOLUME_LABEL, Chip_GetSerialNumber()))
    {
        return USBDrive_ShareNothing(USB_DRIVE_STATE_FAILED);
    }

    USBDrive_Changed = true;
    return USBDrive_Start();
}

/* Off the bus, so the computer lets go of the drive; USBDrive_ProcessInstall() brings it back. */
static void USBDrive_Disconnect(void)
{
    USBComposite_Deinit();
    USBDrive_Shared = false;
    USBDrive_Reconnecting = true;
    USBDrive_DisconnectMilliseconds = SystemTime_GetMilliseconds();
}

/*
 * With the computer still attached, nothing is changed under it: its view of
 * the drive would no longer match. So once it has gone quiet and every game
 * file is whole, and only if a bundle is waiting, the drive leaves the bus,
 * the bundles install, and the drive comes back, read afresh. A pause alone
 * is not enough, as the computer may still be copying, and a file still
 * short or with data to come holds everything back (bundle_install.h).
 */
static bool USBDrive_ReadyWhileAttached(void)
{
    const uint32_t Quiet = (uint32_t)(SystemTime_GetMilliseconds() - USBDrive_LastWriteMilliseconds);

    if(Quiet < USB_DRIVE_INSTALL_QUIET_MILLISECONDS)
    {
        return false;
    }

    if(!USBDrive_Surveyed)
    {
        USBDrive_Survey = BundleInstall_Survey();
        USBDrive_Surveyed = true;
    }

    /* Nothing to install: leave the drive alone until the computer writes again. */
    if(!USBDrive_Survey.Ready)
    {
        USBDrive_InstallDue = false;
        return false;
    }

    return !USBDrive_Survey.Incomplete || (Quiet >= USB_DRIVE_ABANDONED_QUIET_MILLISECONDS);
}

/*
 * Installs the bundles in game files once the computer has finished with the
 * drive (docs/file-formats.md, section 9): it ejected it, it is unplugged, or
 * it is still attached but done (USBDrive_ReadyWhileAttached()). Never under
 * a running game, which may be reading its assets from the drive.
 */
static void USBDrive_ProcessInstall(void)
{
    if(USBDrive_Reconnecting)
    {
        if((uint32_t)(SystemTime_GetMilliseconds() - USBDrive_DisconnectMilliseconds) >= USB_DRIVE_RECONNECT_MILLISECONDS)
        {
            USBDrive_Reconnecting = false;
            DriveInfo_Prepare();
            USBDrive_Shared = USBComposite_Init(&USBDrive_Media);
        }

        return;
    }

    if(!USBDrive_InstallDue || USBDrive_GameRunning || !USBDrive_Shared)
    {
        return;
    }

    const bool Ejected = USBMSC_IsEjected();
    const bool Attached = !Ejected && USBMSC_IsConfigured();

    if(Attached)
    {
        if(!USBDrive_ReadyWhileAttached())
        {
            return;
        }

        USBDrive_Disconnect();
    }

    USBDrive_InstallDue = false;

    if(!BundleInstall_Run())
    {
        return;
    }

    /* Rescan the games, and let the computer see what changed: after an eject it won't look again by itself. */
    USBDrive_Changed = true;

    if(Ejected && USBMSC_IsConfigured())
    {
        USBDrive_Disconnect();
    }
}

void USBDrive_Process(void)
{
    if(USBDrive_Shared)
    {
        USBMSC_Process();
    }

    Disk_Process();

    /*
     * FIRMWARE.BIN, once the computer has finished writing: a good file once
     * it has paused, anything else only once it can no longer be writing
     * (an eject, or the cable unplugged).
     */
    if(USBDrive_FirmwareCheckDue)
    {
        /* Off the bus for an install (USBDrive_Disconnect()) doesn't count: the computer may come back to it. */
        const bool HostFinished = (USBMSC_IsEjected() || !USBMSC_IsConfigured()) && !USBDrive_Reconnecting;
        const bool Quiet = (uint32_t)(SystemTime_GetMilliseconds() - USBDrive_LastWriteMilliseconds) >= USB_DRIVE_QUIET_MILLISECONDS;

        if(HostFinished || (Quiet && !USBDrive_FirmwareCheckedQuiet))
        {
            USBDrive_FirmwareCheckedQuiet = true;

            const DriveUpdate_ResultTypeDef Result = DriveUpdate_Check(HostFinished);

            /*
             * Turned down after an eject: the computer won't look at the drive
             * again until it reappears, so restart to bring it back, with the
             * reason still in DSINFO.TXT. (A good file restarts anyway, and
             * once unplugged there is nothing to bring back.)
             */
            if((Result == DRIVE_UPDATE_REJECTED) && USBMSC_IsEjected() && USBMSC_IsConfigured())
            {
                DriveInfo_KeepUpdateProblem();
                FirmwareUpdate_RequestRestart();
            }

            /* Waiting means looked at too early: look again after an eject or unplug, or the next write. */
            if((Result != DRIVE_UPDATE_WAITING) || HostFinished)
            {
                USBDrive_FirmwareCheckDue = false;
            }
        }
    }

    USBDrive_ProcessInstall();
}

void USBDrive_SetGameRunning(bool Running)
{
    USBDrive_GameRunning = Running;
}

bool USBDrive_TakeChanges(void)
{
    if(!USBDrive_Changed)
    {
        return false;
    }

    if(!USBMSC_IsEjected() &&
       ((uint32_t)(SystemTime_GetMilliseconds() - USBDrive_LastWriteMilliseconds) < USB_DRIVE_QUIET_MILLISECONDS))
    {
        return false;
    }

    USBDrive_Changed = false;

    /* Read the disk as the host left it, including writes still in the cache. */
    return true;
}

void USBDrive_Deinit(void)
{
    USBDrive_Reconnecting = false;

    if(USBDrive_Shared)
    {
        USBComposite_Deinit();
        USBDrive_Shared = false;
    }

    (void)Disk_Flush();
}
