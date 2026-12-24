/**
 * @file bundle_install.h
 * @brief Installs the shared assets a game file carries in its bundle.
 *
 * A game file may end with a bundle (game_file.h): the shared assets its
 * DEPS chunk names. Once the computer has finished with the drive, the
 * firmware copies each one into the ASSETS folder, unless an equal or newer
 * version is there already, removes older copies, and cuts the game file
 * back to the game alone. docs/file-formats.md, section 9, gives the rules.
 *
 * Every step is ordered so that power lost at any moment leaves a usable
 * drive; BundleInstall_Recover() finishes or tidies up at the next start.
 *
 * Every function must be called from the main loop, with the filesystem
 * mounted (fat_reader.h) and no computer using the drive.
 */

#ifndef BUNDLE_INSTALL_H
#define BUNDLE_INSTALL_H

#include "fat_reader.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Finish what a power cut interrupted: put complete .NEW assets in
 *        place, delete incomplete ones, and free lost clusters.
 *
 * @return true when the drive changed.
 */
bool BundleInstall_Recover(void);

/**
 * @brief Install every bundle on the drive.
 *
 * @return true when the drive changed.
 */
bool BundleInstall_Run(void);

/** What BundleInstall_Survey() found among the game files. */
typedef struct
{
    bool Ready;                             /* A whole game carries a whole bundle to install */
    bool Incomplete;                        /* A game file isn't whole yet: still being copied, or abandoned */
} BundleInstall_SurveyTypeDef;

/**
 * @brief Look over every game file without changing anything.
 *
 * A game file is whole when its game checks out (its size and CRC) and so
 * does every asset in its bundle, if it has one. A computer that is still
 * copying leaves the file short, or the right size with data still to come,
 * and either fails these checks. Safe to call with a computer using the
 * drive: it only reads.
 */
BundleInstall_SurveyTypeDef BundleInstall_Survey(void);

/**
 * @brief Whether a game file carries a bundle still to install.
 *
 * Checks only the bundle's header, which is enough to say so.
 *
 * @param File The game file.
 * @param FileSize The game's FileSize, from its header.
 */
bool BundleInstall_IsWaiting(const FAT_FileTypeDef *File, uint32_t FileSize);

/**
 * @brief Whether the last BundleInstall_Run() left this game's bundle for want of room.
 */
bool BundleInstall_LacksRoom(const FAT_FileTypeDef *File);

/**
 * @brief The 8.3 file name, in directory form, the firmware gives an asset:
 *        the CRC-32 of "<identifier>@<major>" as eight hex digits, and Extension.
 *
 * @param Identifier The asset's identifier.
 * @param Major      Its major version.
 * @param Extension  "DSA" or "NEW".
 * @param ShortName  Receives 11 characters, such as "AFCFB2E2DSA".
 */
void BundleInstall_MakeName(const char *Identifier, uint16_t Major, const char *Extension, char ShortName[11]);

#ifdef __cplusplus
}
#endif

#endif /* BUNDLE_INSTALL_H */
