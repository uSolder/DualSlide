/*
******************************************************************************
**
**  File        : STM32H7A3RGT6_FLASH.ld
**
**  Author      : STM32CubeIDE / modified for DualSlide
**
**  Abstract    : Linker script for STM32H7A3RGT6.
**
**                The 1 MB device has two discontinuous 512 KB Flash banks:
**
**                  Flash Bank 1: 0x08000000-0x0807FFFF
**                  Flash Bank 2: 0x08100000-0x0817FFFF
**
**                Bank 1 holds the bootloader (first 16 KB, a separate
**                program), this firmware, and room for a downloaded update
**                (update/firmware_image.h). The game disk fills Bank 2
**                except for the final two sectors, which hold persistent
**                storage.
**
**                The DTCM holds the request to come back on after an update
**                restart, which survives the reset, the USB stream's
**                buffers, and the loaded game's assets.
**
******************************************************************************
*/

ENTRY(Reset_Handler)

_Min_Heap_Size = 0x200;
_Min_Stack_Size = 0x8000;    /* Reserved for the stack, which loaded games share */
_Game_Memory_Size = 168K;    /* RAM for one loaded game's code and data */

MEMORY
{
  ITCMRAM   (xrw) : ORIGIN = 0x00000000, LENGTH = 64K
  FLASH     (rx)  : ORIGIN = 0x08004000, LENGTH = 240K   /* After the bootloader; update/firmware_image.h */
  DISK      (rw)  : ORIGIN = 0x08100000, LENGTH = 496K
  STORAGE   (rw)  : ORIGIN = 0x0817C000, LENGTH = 16K
  DTCMRAM   (xrw) : ORIGIN = 0x20000000, LENGTH = 128K
  AXI_SRAM1 (xrw) : ORIGIN = 0x24000000, LENGTH = 256K
  AXI_SRAM2 (xrw) : ORIGIN = 0x24040000, LENGTH = 384K
  AXI_SRAM3 (xrw) : ORIGIN = 0x240A0000, LENGTH = 384K
  RAM_CD    (xrw) : ORIGIN = 0x30000000, LENGTH = 128K
  RAM_SRD   (xrw) : ORIGIN = 0x38000000, LENGTH = 32K
}

__disk_flash_start__ = ORIGIN(DISK);
__disk_flash_end__ = ORIGIN(DISK) + LENGTH(DISK);
__storage_flash_start__ = ORIGIN(STORAGE);
__storage_flash_end__ = ORIGIN(STORAGE) + LENGTH(STORAGE);
_estack = ORIGIN(AXI_SRAM1) + LENGTH(AXI_SRAM1);

SECTIONS
{
  .isr_vector :
  {
    . = ALIGN(4);
    KEEP(*(.isr_vector))
    . = ALIGN(4);
  } >FLASH

  .text :
  {
    . = ALIGN(4);
    *(.text)
    *(.text*)
    *(.glue_7)
    *(.glue_7t)
    *(.eh_frame)
    KEEP(*(.init))
    KEEP(*(.fini))
    . = ALIGN(4);
    _etext = .;
  } >FLASH

  .rodata :
  {
    . = ALIGN(4);
    *(.rodata)
    *(.rodata*)
    . = ALIGN(4);
  } >FLASH

  .ARM.extab :
  {
    *(.ARM.extab* .gnu.linkonce.armextab.*)
  } >FLASH

  .ARM :
  {
    __exidx_start = .;
    *(.ARM.exidx*)
    __exidx_end = .;
  } >FLASH

  .preinit_array :
  {
    PROVIDE_HIDDEN(__preinit_array_start = .);
    KEEP(*(.preinit_array*))
    PROVIDE_HIDDEN(__preinit_array_end = .);
  } >FLASH

  .init_array :
  {
    PROVIDE_HIDDEN(__init_array_start = .);
    KEEP(*(SORT(.init_array.*)))
    KEEP(*(.init_array*))
    PROVIDE_HIDDEN(__init_array_end = .);
  } >FLASH

  .fini_array :
  {
    PROVIDE_HIDDEN(__fini_array_start = .);
    KEEP(*(SORT(.fini_array.*)))
    KEEP(*(.fini_array*))
    PROVIDE_HIDDEN(__fini_array_end = .);
  } >FLASH

  _sidata = LOADADDR(.data);

  .data :
  {
    . = ALIGN(4);
    _sdata = .;
    *(.data)
    *(.data*)
    *(.RamFunc)
    *(.RamFunc*)
    . = ALIGN(4);
    _edata = .;
  } >AXI_SRAM1 AT>FLASH

  .bss :
  {
    . = ALIGN(4);
    _sbss = .;
    __bss_start__ = _sbss;
    *(.bss)
    *(.bss*)
    *(COMMON)
    . = ALIGN(4);
    _ebss = .;
    __bss_end__ = _ebss;
  } >AXI_SRAM1

  /* Loaded games run here: code and data together (game_memory.h). */
  .game_memory (NOLOAD) :
  {
    . = ALIGN(32);
    __game_memory_start__ = .;
    . = . + _Game_Memory_Size;
    __game_memory_end__ = .;
  } >AXI_SRAM1

  /* Kept through a reset (the bootloader leaves DTCM alone), such as the request to come back on (board.c). */
  .noinit (NOLOAD) :
  {
    . = ALIGN(4);
    *(.noinit)
    *(.noinit*)
    . = ALIGN(4);
  } >DTCMRAM

  /* Buffers only the processor touches. Start-up does not clear them; their owners do. */
  .dtcm (NOLOAD) :
  {
    . = ALIGN(8);
    *(.dtcm)
    *(.dtcm*)
    . = ALIGN(32);
  } >DTCMRAM

  /* The loaded game's assets (asset_library.h): the rest of the DTCM. */
  .asset_memory (NOLOAD) :
  {
    . = ALIGN(32);
    __asset_memory_start__ = .;
    . = ORIGIN(DTCMRAM) + LENGTH(DTCMRAM);
    __asset_memory_end__ = .;
  } >DTCMRAM

  .ltdc_framebuffer0 (NOLOAD) :
  {
    . = ALIGN(128);
    __ltdc_framebuffer0_start__ = .;
    KEEP(*(.ltdc_framebuffer0))
    KEEP(*(.ltdc_framebuffer0.*))
    . = ALIGN(128);
    __ltdc_framebuffer0_end__ = .;
  } >AXI_SRAM2

  .ltdc_framebuffer1 (NOLOAD) :
  {
    . = ALIGN(128);
    __ltdc_framebuffer1_start__ = .;
    KEEP(*(.ltdc_framebuffer1))
    KEEP(*(.ltdc_framebuffer1.*))
    . = ALIGN(128);
    __ltdc_framebuffer1_end__ = .;
  } >AXI_SRAM3

  ._user_heap_stack :
  {
    . = ALIGN(8);
    PROVIDE(end = .);
    PROVIDE(_end = .);
    . = . + _Min_Heap_Size;
    . = . + _Min_Stack_Size;
    . = ALIGN(8);
  } >AXI_SRAM1

  .ARM.attributes 0 :
  {
    *(.ARM.attributes)
  }

  ASSERT((__ltdc_framebuffer0_end__ - __ltdc_framebuffer0_start__) <= LENGTH(AXI_SRAM2), "Framebuffer 0 exceeds AXI SRAM2")
  ASSERT((__ltdc_framebuffer1_end__ - __ltdc_framebuffer1_start__) <= LENGTH(AXI_SRAM3), "Framebuffer 1 exceeds AXI SRAM3")
  ASSERT(_end <= (ORIGIN(AXI_SRAM1) + LENGTH(AXI_SRAM1)), "Program data, BSS, heap, and stack exceed AXI SRAM1")
}