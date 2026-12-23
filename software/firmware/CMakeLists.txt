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

# The uSolder wordmark font, and music instruments made by tools/music_converter/instrument_converter.py.
file(GLOB DS_ASSET_SOURCES CONFIGURE_DEPENDS
    "${DS_ASSETS_DIR}/fonts/*.c"
    "${DS_ASSETS_DIR}/instruments/*.c"
)

find_package(Python3 REQUIRED COMPONENTS Interpreter)

# The built-in System Font, trimmed to what the firmware's own screens draw
# (tools/system_fonts.py). It reads the firmware's source to find the bold
# texts, so it runs again whenever a source file changes.
set(DS_SYSTEM_FONT_SOURCES
    "${CMAKE_CURRENT_BINARY_DIR}/system_font.c"
    "${CMAKE_CURRENT_BINARY_DIR}/system_font_bold.c"
)
add_custom_command(
    OUTPUT ${DS_SYSTEM_FONT_SOURCES}
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/../tools/system_fonts.py" firmware
            "${CMAKE_CURRENT_BINARY_DIR}"
    DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../tools/system_fonts.py"
            "${CMAKE_CURRENT_LIST_DIR}/../tools/font_generator/generated/system_font.c"
            "${CMAKE_CURRENT_LIST_DIR}/../tools/font_generator/generated/system_font_bold.c"
            "${CMAKE_CURRENT_LIST_DIR}/../sdk/tools/dsformat.py"
            ${DS_FIRMWARE_SOURCES}
    COMMENT "Building the System Font"
    VERBATIM
)

add_executable(DualSlideFirmware
    main.c
    ${DS_FIRMWARE_SOURCES}
    ${DS_ASSET_SOURCES}
    ${DS_SYSTEM_FONT_SOURCES}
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
# DATA_IN_D2_SRAM: SystemInit() turns on the AHB SRAM, for the .ahb_sram tables.
target_compile_definitions(DualSlideFirmware PRIVATE
    STM32H7A3xxQ
    HSE_VALUE=8000000UL
    DATA_IN_D2_SRAM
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

# Both linker scripts take their addresses from update/flash_layout.h, through the C preprocessor.
function(ds_preprocess_linker_script Source Output)
    add_custom_command(
        OUTPUT "${Output}"
        COMMAND "${CMAKE_C_COMPILER}" -E -P -x c "-I${CMAKE_CURRENT_LIST_DIR}/update" "${Source}" -o "${Output}"
        DEPENDS "${Source}" "${CMAKE_CURRENT_LIST_DIR}/update/flash_layout.h"
        COMMENT "Preprocessing ${Source}"
        VERBATIM
    )
endfunction()

set(DS_LINKER_SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/STM32H7A3RGT6_FLASH.ld")
ds_preprocess_linker_script("${CMAKE_CURRENT_LIST_DIR}/chip/STM32H7A3RGT6_FLASH.ld" "${DS_LINKER_SCRIPT}")
add_custom_target(DualSlideFirmwareLinkerScript DEPENDS "${DS_LINKER_SCRIPT}")
add_dependencies(DualSlideFirmware DualSlideFirmwareLinkerScript)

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
# (docs/web-integration.md), which sends it to the running firmware over USB
# or saves it on the drive as FIRMWARE.BIN. Its info block gets its size and CRC.
add_custom_command(TARGET DualSlideFirmware POST_BUILD
    COMMAND "${CMAKE_OBJCOPY}" -O binary -j .isr_vector -j .text -j .rodata -j .ARM.extab -j .ARM
            -j .preinit_array -j .init_array -j .fini_array -j .data
            "$<TARGET_FILE:DualSlideFirmware>" "${CMAKE_CURRENT_BINARY_DIR}/DualSlideFirmware.bin"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/../tools/stamp_firmware.py" "${CMAKE_CURRENT_BINARY_DIR}/DualSlideFirmware.bin"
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

set(DS_BOOTLOADER_LINKER_SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/bootloader.ld")
ds_preprocess_linker_script("${CMAKE_CURRENT_LIST_DIR}/bootloader/bootloader.ld" "${DS_BOOTLOADER_LINKER_SCRIPT}")
add_custom_target(DualSlideBootloaderLinkerScript DEPENDS "${DS_BOOTLOADER_LINKER_SCRIPT}")
add_dependencies(DualSlideBootloader DualSlideBootloaderLinkerScript)

target_link_options(DualSlideBootloader PRIVATE
    ${DS_CPU_OPTIONS}
    "-T${DS_BOOTLOADER_LINKER_SCRIPT}"
    -Wl,--gc-sections
    -Wl,--print-memory-usage
    "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/DualSlideBootloader.map"
)

set_target_properties(DualSlideBootloader PROPERTIES LINK_DEPENDS "${DS_BOOTLOADER_LINKER_SCRIPT}")

target_link_libraries(DualSlideBootloader PRIVATE c nosys)
