/**
 * @file firmware_image.c
 * @brief Checks on the firmware slot and staged updates (firmware_image.h).
 */

#include "firmware_image.h"

/* RAM the firmware's stack may start in: DTCM or AXI SRAM. */
#define FIRMWARE_IMAGE_DTCM_START           (0x20000000UL)
#define FIRMWARE_IMAGE_DTCM_END             (0x20020000UL)
#define FIRMWARE_IMAGE_AXI_SRAM_START       (0x24000000UL)
#define FIRMWARE_IMAGE_AXI_SRAM_END         (0x24100000UL)

uint32_t FirmwareImage_Crc32(const void *Data, size_t Size)
{
    return FirmwareImage_Crc32Continue(0U, Data, Size);
}

uint32_t FirmwareImage_Crc32Continue(uint32_t Previous, const void *Data, size_t Size)
{
    /* Four bits at a time: small enough for the bootloader, fast enough for 176 KB. */
    static const uint32_t Table[16] =
    {
        0x00000000UL, 0x1DB71064UL, 0x3B6E20C8UL, 0x26D930ACUL,
        0x76DC4190UL, 0x6B6B51F4UL, 0x4DB26158UL, 0x5005713CUL,
        0xEDB88320UL, 0xF00F9344UL, 0xD6D6A3E8UL, 0xCB61B38CUL,
        0x9B64C2B0UL, 0x86D3D2D4UL, 0xA00AE278UL, 0xBDBDF21CUL
    };
    const uint8_t *Bytes = Data;
    uint32_t Crc = ~Previous;

    while(Size-- != 0U)
    {
        Crc ^= *Bytes++;
        Crc = (Crc >> 4U) ^ Table[Crc & 0x0FU];
        Crc = (Crc >> 4U) ^ Table[Crc & 0x0FU];
    }

    return ~Crc;
}

void FirmwareImage_SealHeader(FirmwareImage_HeaderTypeDef *Header)
{
    Header->Magic = FIRMWARE_IMAGE_MAGIC;
    Header->HeaderCRC = FirmwareImage_Crc32(Header, offsetof(FirmwareImage_HeaderTypeDef, HeaderCRC));
}

bool FirmwareImage_IsStagedImageValid(void)
{
    const FirmwareImage_HeaderTypeDef *Header = (const FirmwareImage_HeaderTypeDef *)FIRMWARE_IMAGE_STAGING_ADDRESS;

    if((Header->Magic != FIRMWARE_IMAGE_MAGIC) ||
       (Header->HeaderCRC != FirmwareImage_Crc32(Header, offsetof(FirmwareImage_HeaderTypeDef, HeaderCRC))) ||
       (Header->ImageSize < 8U) || (Header->ImageSize > FIRMWARE_IMAGE_MAX_IMAGE_SIZE))
    {
        return false;
    }

    return FirmwareImage_Crc32((const void *)FIRMWARE_IMAGE_STAGED_DATA_ADDRESS, Header->ImageSize) == Header->ImageCRC;
}

bool FirmwareImage_IsRunnable(const uint32_t Vectors[2])
{
    const uint32_t Stack = Vectors[0];
    const uint32_t Entry = Vectors[1];
    const bool StackInRam = ((Stack > FIRMWARE_IMAGE_DTCM_START) && (Stack <= FIRMWARE_IMAGE_DTCM_END)) ||
                            ((Stack > FIRMWARE_IMAGE_AXI_SRAM_START) && (Stack <= FIRMWARE_IMAGE_AXI_SRAM_END));
    const bool EntryInSlot = ((Entry & 1U) != 0U) &&
                             (Entry > FIRMWARE_IMAGE_APPLICATION_ADDRESS) &&
                             (Entry < (FIRMWARE_IMAGE_APPLICATION_ADDRESS + FIRMWARE_IMAGE_APPLICATION_SIZE));

    return StackInRam && EntryInSlot;
}
