/**
 * @file firmware_info.c
 * @brief This firmware's info block (firmware_image.h), at a fixed place in
 *        the image. The size and CRC are written in after linking.
 */

#include "firmware_image.h"
#include "firmware_version.h"

__attribute__((used, section(".firmware_info")))
const FirmwareImage_InfoTypeDef FirmwareInfo =
{
    .Magic = FIRMWARE_IMAGE_INFO_MAGIC,
    .InfoVersion = FIRMWARE_IMAGE_INFO_VERSION,
    .Board = FIRMWARE_IMAGE_BOARD,
    .VersionMajor = FIRMWARE_VERSION_MAJOR,
    .VersionMinor = FIRMWARE_VERSION_MINOR,
    .VersionPatch = FIRMWARE_VERSION_PATCH,
    .Reserved = 0U,
    .ImageSize = 0U,
    .ImageCRC = 0U
};
