/**
 * @file bootloader.c
 * @brief DualSlide bootloader: installs a staged firmware update, then starts
 *        the firmware.
 *
 * Runs at every start, from the first 16 KB of Bank 1, on the reset clock,
 * with no interrupts. It has no USB and no screen: the firmware downloads
 * updates itself (firmware_update.h) and only restarts to have them copied
 * into place, so an update needs nothing from the user and the DualSlide comes
 * straight back on. The layout and the guarantees are in firmware_image.h.
 *
 * It uses AXI SRAM only. DTCM is left alone, so what the firmware keeps there
 * across a restart (such as the request to come back on) survives.
 *
 * Should no firmware be runnable, ST's ROM bootloader remains as a last
 * resort: hold the secondary button while plugged in and off.
 */

#include "firmware_image.h"
#include "flash_controller.h"

#include "stm32h7xx.h"

#include <stdbool.h>
#include <stdint.h>

/* Attempts at copying a staged image before giving up until the next start. */
#define BOOTLOADER_INSTALL_ATTEMPTS         (3U)

static FlashController_HandleTypeDef Bootloader_Flash;

/* Set while the firmware slot is being rewritten, when only staging holds a whole image. */
static volatile bool Bootloader_Copying;

static size_t Bootloader_SectorOf(uintptr_t Address)
{
    return (size_t)((Address - FIRMWARE_IMAGE_BANK_1_ADDRESS) / FIRMWARE_IMAGE_SECTOR_SIZE);
}

static bool Bootloader_EraseRange(uintptr_t Address, uint32_t Size)
{
    const size_t First = Bootloader_SectorOf(Address);
    const size_t Last = Bootloader_SectorOf(Address + Size - 1U);

    for(size_t Sector = First; Sector <= Last; Sector++)
    {
        if(FlashController_EraseSector(&Bootloader_Flash, Sector) != FLASH_CONTROLLER_RESULT_OK)
        {
            return false;
        }
    }

    return true;
}

/* Copy the staged image over the firmware and check the copy. */
static bool Bootloader_CopyStagedImage(uint32_t ImageSize)
{
    /* Programming is by 16-byte flash words; staging is erased past the image, so the tail is 0xFF. */
    const uint32_t ProgramSize = (ImageSize + 15U) & ~15UL;

    if(!Bootloader_EraseRange(FIRMWARE_IMAGE_APPLICATION_ADDRESS, ProgramSize))
    {
        return false;
    }

    if(FlashController_Program(&Bootloader_Flash, FIRMWARE_IMAGE_APPLICATION_ADDRESS,
                               (const void *)FIRMWARE_IMAGE_STAGED_DATA_ADDRESS, ProgramSize) != FLASH_CONTROLLER_RESULT_OK)
    {
        return false;
    }

    return FlashController_Verify(&Bootloader_Flash, FIRMWARE_IMAGE_APPLICATION_ADDRESS,
                                  (const void *)FIRMWARE_IMAGE_STAGED_DATA_ADDRESS, ProgramSize) == FLASH_CONTROLLER_RESULT_OK;
}

static void Bootloader_InstallStagedImage(void)
{
    const FirmwareImage_HeaderTypeDef *Header = (const FirmwareImage_HeaderTypeDef *)FIRMWARE_IMAGE_STAGING_ADDRESS;

    for(uint32_t Attempt = 0U; Attempt < BOOTLOADER_INSTALL_ATTEMPTS; Attempt++)
    {
        bool Copied;

        Bootloader_Copying = true;
        Copied = Bootloader_CopyStagedImage(Header->ImageSize);
        Bootloader_Copying = false;

        if(Copied)
        {
            /* Installed: forget the update, so the next start goes straight to the firmware. */
            (void)FlashController_EraseSector(&Bootloader_Flash, Bootloader_SectorOf(FIRMWARE_IMAGE_STAGING_ADDRESS));
            return;
        }
    }

    /* Still staged: the next start tries again. Never start a half-written firmware. */
    for(;;)
    {
    }
}

static void Bootloader_StartFirmware(void)
{
    const uint32_t *Vectors = (const uint32_t *)FIRMWARE_IMAGE_APPLICATION_ADDRESS;

    if(!FirmwareImage_IsRunnable(Vectors))
    {
        /* Nothing to run. ST's ROM bootloader (the button chord) can still load one. */
        for(;;)
        {
        }
    }

    /* As reset left the chip, apart from the vector table: the firmware sets up everything itself. */
    __disable_irq();
    SCB->VTOR = FIRMWARE_IMAGE_APPLICATION_ADDRESS;
    __set_MSP(Vectors[0]);
    __DSB();
    __ISB();
    __enable_irq();

    ((void (*)(void))(uintptr_t)Vectors[1])();

    for(;;)
    {
    }
}

int main(void)
{
    (void)FlashController_Init(&Bootloader_Flash);

    if(FirmwareImage_IsStagedImageValid())
    {
        Bootloader_InstallStagedImage();
    }

    Bootloader_StartFirmware();
    return 0;
}

/*
 * A fault here most likely means reading a flash word whose programming was
 * cut short, which outside a copy can only be the staging header (the image
 * is complete and checked before the header is written). Erase the header and
 * start again: the old firmware runs, and the update can simply be repeated.
 */
static void Bootloader_Recover(void)
{
    /* Mid-copy, staging is the only whole image: keep it and copy again after the reset. */
    if(Bootloader_Copying)
    {
        NVIC_SystemReset();
    }

    (void)FlashController_EraseSector(&Bootloader_Flash, Bootloader_SectorOf(FIRMWARE_IMAGE_STAGING_ADDRESS));
    NVIC_SystemReset();
}

void NMI_Handler(void)
{
    Bootloader_Recover();
}

void HardFault_Handler(void)
{
    Bootloader_Recover();
}

void BusFault_Handler(void)
{
    Bootloader_Recover();
}
