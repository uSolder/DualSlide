/**
 * @file main.c
 * @brief DualSlide embedded firmware entry point.
 */

#include "board.h"
#include "chip.h"
#include "system.h"

int main(void)
{
    /* Started by the bootloader, which leaves its own vector table selected. */
    Chip_UseOwnVectorTable();

    Board_Init();

    /* Plugged in with no button pressed: off, but on USB. Ends in a restart. */
    if(Board_GetWakeReason() == BOARD_WAKE_REASON_EXTERNAL_POWER)
    {
        System_RunStandby();
    }

    System_Run();

    Board_PowerOff();
    for(;;)
    {
    }
}
