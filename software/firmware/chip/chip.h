/**
 * @file chip.h
 * @brief STM32H7A3 start-up: clocks, caches and memory protection, and the
 *        chip's unique ID.
 */

#ifndef CHIP_H
#define CHIP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Set up the processor: FPU, memory protection, caches and clocks.
 *
 * Call first, before the board is set up.
 */
void Chip_Init(void);

/**
 * @brief Reset the processor at once.
 */
void Chip_Reset(void);

/**
 * @brief Point interrupts at this program's vector table.
 *
 * Call first thing in main(): the bootloader (bootloader/) starts the
 * firmware with the bootloader's table still selected.
 */
void Chip_UseOwnVectorTable(void);

/**
 * @brief Sleep until the next interrupt (the millisecond tick at the latest).
 */
void Chip_WaitForInterrupt(void);

/** Words in the chip's unique ID. */
#define CHIP_UNIQUE_ID_WORDS                (3U)

/**
 * @brief Read the 96-bit ID that ST programs into every chip at the factory.
 *
 * @param Id Destination for CHIP_UNIQUE_ID_WORDS words.
 */
void Chip_GetUniqueId(uint32_t Id[CHIP_UNIQUE_ID_WORDS]);

/**
 * @brief A 32-bit number for this DualSlide alone, made from the unique ID.
 *
 * The same chip always gives the same number, and it is never 0.
 */
uint32_t Chip_GetSerialNumber(void);

/**
 * @brief Restarts caused by faults since Chip_ClearFaultRestarts() (interrupts.c).
 *        A fault restarts the chip unless a debugger is attached; the count
 *        survives the restart, but not a power cut.
 */
uint32_t Chip_GetFaultRestarts(void);

/** @brief Forget the fault restarts, once the firmware has run well for a while. */
void Chip_ClearFaultRestarts(void);

#ifdef __cplusplus
}
#endif

#endif /* CHIP_H */
