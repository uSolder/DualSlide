/*
 * When usb_drive.c installs bundles: the real usb_drive.c, with the USB
 * device, the disk and the installer replaced by stand-ins that keep time
 * and record what happens.
 *
 * Log letters: S survey, D off the bus, R install run, I on the bus,
 * F firmware check with the computer finished, f without.
 */
#include "usb_drive.h"

#include "bundle_install.h"
#include "disk.h"
#include "drive_info.h"
#include "drive_update.h"
#include "fat_format.h"
#include "firmware_update.h"
#include "system_time.h"
#include "usb_composite.h"
#include "usb_msc.h"

#include <stdio.h>
#include <string.h>

static int Failures;
#define CHECK(c) do { if(!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); Failures++; } } while(0)

/* ---------------------------------------------------------------- stand-ins */

static uint32_t Now;
static char Log[256];
static void Note(char C) { size_t N = strlen(Log); if(N + 1 < sizeof(Log)) { Log[N] = C; Log[N + 1] = 0; } }

static const USBMSC_MediaTypeDef *Media;
static bool OnBus, HostConfigured = true, Ejected;
static BundleInstall_SurveyTypeDef Found;
static bool DiskChangedUnderHost;      /* The installer ran while a computer was on the bus */

uint32_t SystemTime_GetMilliseconds(void) { return Now; }
uint32_t Chip_GetSerialNumber(void) { return 0x1234U; }
bool USBComposite_Init(const USBMSC_MediaTypeDef *M) { Media = M; OnBus = true; Ejected = false; Note('I'); return true; }
void USBComposite_Deinit(void) { OnBus = false; Note('D'); }
void USBMSC_Process(void) { }
bool USBMSC_IsConfigured(void) { return OnBus && HostConfigured; }
bool USBMSC_IsEjected(void) { return Ejected; }

bool Disk_Init(void) { return true; }
Disk_StatusTypeDef Disk_GetStatus(void) { return DISK_STATUS_READY; }
bool Disk_Erase(void) { return true; }
uint32_t Disk_GetBlockCount(void) { return 1000U; }
bool Disk_Read(uint32_t Block, void *Data, uint32_t Count) { (void)Block; memset(Data, 0, Count * 512U); return true; }
bool Disk_Write(uint32_t Block, const void *Data, uint32_t Count) { (void)Block; (void)Data; (void)Count; return true; }
bool Disk_Flush(void) { return true; }
void Disk_Process(void) { }
void DriveInfo_Prepare(void) { }
void DriveInfo_Read(uint32_t Block, uint8_t *Data, uint32_t Count) { (void)Block; (void)Data; (void)Count; }
void DriveInfo_NoteWrite(uint32_t Block, uint32_t Count) { (void)Block; (void)Count; }
void DriveInfo_KeepUpdateProblem(void) { }
/* A FIRMWARE.BIN that never checks out: looked at again until the computer has finished. */
DriveUpdate_ResultTypeDef DriveUpdate_Check(bool HostFinished) { Note(HostFinished ? 'F' : 'f'); return HostFinished ? DRIVE_UPDATE_NONE : DRIVE_UPDATE_WAITING; }
bool FATFormat_IsFormatted(void) { return true; }
bool FATFormat_Format(const char *Label, uint32_t Serial) { (void)Label; (void)Serial; return true; }
void FirmwareUpdate_RequestRestart(void) { }

bool BundleInstall_Recover(void) { return false; }
BundleInstall_SurveyTypeDef BundleInstall_Survey(void) { Note('S'); return Found; }
bool BundleInstall_Run(void)
{
    /* Only counts as an install from usb_drive.c's loop, not at start-up. */
    if(Media != NULL) { Note('R'); DiskChangedUnderHost = DiskChangedUnderHost || USBMSC_IsConfigured(); }
    return Found.Ready;
}

/* ---------------------------------------------------------------- helpers */

static void Start(void)
{
    Media = NULL; OnBus = false; HostConfigured = true; Ejected = false; Now = 0;
    Found = (BundleInstall_SurveyTypeDef){ false, false };
    DiskChangedUnderHost = false;
    USBDrive_SetGameRunning(false);
    CHECK(USBDrive_Init(true));
    (void)USBDrive_TakeChanges();
    Log[0] = 0;
}

static void HostWrites(void) { uint8_t Block[512] = { 0 }; CHECK(Media->Write(Media->Context, 10U, Block, 1U)); }

/* Run the main loop every 10 ms until Until. */
static void RunTo(uint32_t Until) { while(Now < Until) { Now += 10U; USBDrive_Process(); } }

static uint32_t Count(char C) { uint32_t N = 0; for(const char *P = Log; *P; P++) N += (*P == C); return N; }

static void Expect(const char *What, const char *Want)
{
    char Got[256]; size_t N = 0;
    for(const char *P = Log; *P; P++) if(*P != 'f') Got[N++] = *P;   /* The quiet firmware check isn't the point here */
    Got[N] = 0;
    if(strcmp(Got, Want) != 0) { printf("FAIL %s: log \"%s\", expected \"%s\"\n", What, Got, Want); Failures++; }
    else printf("  %-58s %s\n", What, Want[0] ? Want : "(nothing)");
}

/* ---------------------------------------------------------------- tests */

int main(void)
{
    printf("installing with the computer attached\n");

    /* A whole bundled game: nothing until 3 s of quiet, then off the bus, install, back on. */
    Start(); Found.Ready = true;
    HostWrites(); RunTo(2990);
    Expect("before 3 s of quiet", "");
    RunTo(3100);
    Expect("after 3 s: surveyed, off the bus, installed, back", "SDRI");
    CHECK(!DiskChangedUnderHost);
    CHECK(USBDrive_TakeChanges());
    RunTo(20000);
    Expect("and only once", "SDRI");

    /* Writes keep coming: the 3 s starts again from the last one. */
    Start(); Found.Ready = true;
    for(uint32_t t = 0; t < 10000; t += 2500) { Now = t; HostWrites(); RunTo(t + 2500); }
    Expect("a write every 2.5 s for 10 s", "");
    RunTo(13100);
    Expect("then 3 s quiet", "SDRI");

    /* No bundle waiting: the drive is left alone. */
    Start();
    HostWrites(); RunTo(60000);
    Expect("game without a bundle", "S");

    /* A copy still incomplete holds everything back until 30 s of quiet. */
    Start(); Found.Ready = true; Found.Incomplete = true;
    HostWrites(); RunTo(29990);
    Expect("whole game beside an incomplete one, up to 30 s", "S");
    RunTo(30100);
    Expect("at 30 s the incomplete copy counts as abandoned", "SDRI");

    /* The incomplete one finishes: its next write makes the survey run again. */
    Start(); Found.Ready = true; Found.Incomplete = true;
    HostWrites(); RunTo(5000);
    Found.Incomplete = false; Now = 5000; HostWrites(); RunTo(7990);
    Expect("finished at 5 s, under 3 s later", "S");
    RunTo(8100);
    Expect("finished at 5 s, 3 s later", "SSDRI");

    /* Nothing installs while a game runs; it does when the game closes. */
    Start(); Found.Ready = true;
    USBDrive_SetGameRunning(true);
    HostWrites(); RunTo(60000);
    Expect("game running", "");
    USBDrive_SetGameRunning(false); RunTo(60200);
    Expect("game closed", "SDRI");

    /* Ejected: installs straight away, as before, then comes back. */
    Start(); Found.Ready = true;
    HostWrites(); Now += 10; Ejected = true; RunTo(Now + 300);
    CHECK(strchr(Log, 'R') != NULL); CHECK(strchr(Log, 'S') == NULL);
    Expect("ejected", "FRDI");

    /* Off the bus for an install isn't the computer finishing with FIRMWARE.BIN. */
    Start(); Found.Ready = true;
    HostWrites(); RunTo(3100);
    CHECK(Count('F') == 0);

    /* The survey runs once per quiet spell, not every frame. */
    Start(); Found.Incomplete = true;
    HostWrites(); RunTo(60000);
    CHECK(Count('S') == 1);

    CHECK(!DiskChangedUnderHost);
    printf(Failures ? "%d FAILED\n" : "drive: all passed\n", Failures);
    return Failures ? 1 : 0;
}
