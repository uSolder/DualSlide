# DualSlide firmware for the STM32H7A3 on DualSlide board revision 1.
#
#   chip/     the STM32H7A3: start-up, clocks, peripherals, CMSIS
#   board/    this board: pins, power, the display panel
#   system/   services: display, drawing, sound, controls, saves, the main loop
#   usb/      the USB device and the DUALSLIDE drive
#   games/    the game disk, game files and the API games call
#   apps/     the launcher and the app manager
#   update/   firmware updates: the flash layout and the download
#   bootloader/ a separate program in the first 16 KB, which installs updates

set(DS_ASSETS_DIR "${CMAKE_CURRENT_LIST_DIR}/../assets")

file(GLOB DS_FIRMWARE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_LIST_DIR}/chip/*.c"
    "${CMAKE_CURRENT_LIST_DIR}/chip/*.s"
    "${CMAKE_CURRENT_LIST_DIR}/board/*.c"
    "${CMAKE_CURRENT_LIST_DIR}/system/*.c"
    "${CMAKE_CURRENT_LIST_DIR}/usb/*.c"
    "${CMAKE_CURRENT_LIST_DIR}/games/*.c"
    "${CMAKE_CURRENT_LIST_DIR}/apps/*.c"
    "${CMAKE_CURRENT_LIST_DIR}/update/*.c"
)

# Fonts, and music instruments made by tools/music_converter/instrument_converter.py.
file(GLOB DS_ASSET_SOURCES CONFIGURE_DEPENDS
    "${DS_ASSETS_DIR}/fonts/*.c"
    "${DS_ASSETS_DIR}/instruments/*.c"
)

add_executable(DualSlideFirmware
    main.c
    ${DS_FIRMWARE_SOURCES}
    ${DS_ASSET_SOURCES}
)

set_target_properties(DualSlideFirmware PROPERTIES
    SUFFIX ".elf"
)

target_include_directories(DualSlideFirmware PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/chip"
    "${CMAKE_CURRENT_LIST_DIR}/chip/cmsis"
    "${CMAKE_CURRENT_LIST_DIR}/board"
    "${CMAKE_CURRENT_LIST_DIR}/system"
    "${CMAKE_CURRENT_LIST_DIR}/usb"
    "${CMAKE_CURRENT_LIST_DIR}/games"
    "${CMAKE_CURRENT_LIST_DIR}/apps"
    "${CMAKE_CURRENT_LIST_DIR}/update"
    "${DS_ASSETS_DIR}/fonts"
    "${DS_ASSETS_DIR}/instruments"
)

# The exact part, for the CMSIS device header, and the board's 8 MHz crystal.
target_compile_definitions(DualSlideFirmware PRIVATE
    STM32H7A3xxQ
    HSE_VALUE=8000000UL
)

set(DS_CPU_OPTIONS
    -mcpu=cortex-m7
    -mthumb
    -mfpu=fpv5-d16
    -mfloat-abi=hard
)

target_compile_options(DualSlideFirmware PRIVATE
    -O2
    -g3
    ${DS_CPU_OPTIONS}
    -ffunction-sections
    -fdata-sections
    -Wall
    -Wextra
    -Wpedantic
)

set(DS_LINKER_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/chip/STM32H7A3RGT6_FLASH.ld")

target_link_options(DualSlideFirmware PRIVATE
    ${DS_CPU_OPTIONS}
    "-T${DS_LINKER_SCRIPT}"
    -Wl,--gc-sections
    -Wl,--print-memory-usage
    "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/DualSlideFirmware.map"
)

set_target_properties(DualSlideFirmware PROPERTIES LINK_DEPENDS "${DS_LINKER_SCRIPT}")

target_link_libraries(DualSlideFirmware PRIVATE m c nosys)

# A raw image of the firmware slot from 0x08004000, for the website's updater
# (docs/web-integration.md), which sends it to the running firmware over USB.
add_custom_command(TARGET DualSlideFirmware POST_BUILD
    COMMAND "${CMAKE_OBJCOPY}" -O binary -j .isr_vector -j .text -j .rodata -j .ARM.extab -j .ARM
            -j .preinit_array -j .init_array -j .fini_array -j .data
            "$<TARGET_FILE:DualSlideFirmware>" "${CMAKE_CURRENT_BINARY_DIR}/DualSlideFirmware.bin"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/DualSlideFirmware.bin"
    COMMENT "Writing DualSlideFirmware.bin"
    VERBATIM
)

# The bootloader: the first 16 KB of Bank 1. Flashed once, by ST's USB
# bootloader or a debugger, together with the firmware; updates never change it.
add_executable(DualSlideBootloader
    bootloader/bootloader.c
    update/firmware_image.c
    chip/flash_controller.c
    chip/system_stm32h7xx.c
    chip/startup_stm32h7a3.s
)

set_target_properties(DualSlideBootloader PROPERTIES SUFFIX ".elf")

target_include_directories(DualSlideBootloader PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/chip"
    "${CMAKE_CURRENT_LIST_DIR}/chip/cmsis"
    "${CMAKE_CURRENT_LIST_DIR}/update"
)

target_compile_definitions(DualSlideBootloader PRIVATE
    STM32H7A3xxQ
    HSE_VALUE=8000000UL
)

target_compile_options(DualSlideBootloader PRIVATE
    -Os
    -g3
    ${DS_CPU_OPTIONS}
    -ffunction-sections
    -fdata-sections
    -Wall
    -Wextra
    -Wpedantic
)

set(DS_BOOTLOADER_LINKER_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/bootloader/bootloader.ld")

target_link_options(DualSlideBootloader PRIVATE
    ${DS_CPU_OPTIONS}
    "-T${DS_BOOTLOADER_LINKER_SCRIPT}"
    -Wl,--gc-sections
    -Wl,--print-memory-usage
    "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/DualSlideBootloader.map"
)

set_target_properties(DualSlideBootloader PROPERTIES LINK_DEPENDS "${DS_BOOTLOADER_LINKER_SCRIPT}")

target_link_libraries(DualSlideBootloader PRIVATE c nosys)
