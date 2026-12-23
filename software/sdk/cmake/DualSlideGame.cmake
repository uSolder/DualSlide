# Builds DualSlide games as .dsg game files.
#
#   dualslide_add_game(pong
#       APP         Pong_App              # the game's AppManager_AppTypeDef
#       ID          dualslide.pong        # unique and permanent
#       NAME        "Pong"
#       VERSION     1.0.0
#       AUTHOR      "Jack Herron"
#       DESCRIPTION "Classic bat and ball."
#       SOURCES     src/pong.c src/pong_audio.c
#       INCLUDES    inc
#       ASSETS      ${DUALSLIDE_SDK_DIR}/assets/SYSTEM-FONT-16.DSA   # optional: shared assets
#       PRIVATE_ASSETS assets/court.dsa)                             # optional: its own assets
#
# ASSETS are shared asset files (.dsa). The game names each in its DEPS chunk
# and carries it in a bundle, which the DualSlide installs in its ASSETS
# folder; the game then runs where that asset, in that major version and at
# least that version, is installed. An entry of the form
# IDENTIFIER@MAJOR.MINOR.PATCH:TYPE[=Name] names an asset without carrying it.
# PRIVATE_ASSETS are asset files only this game uses, kept inside it.
# docs/file-formats.md describes both.
#
# Produces <target>.dsg in the build folder. The game is compiled with the
# firmware's compiler settings and its own copy of the C and maths libraries,
# and calls the firmware through the SDK (sdk/src/dualslide_sdk.c). It sees
# only the headers in DUALSLIDE_SDK_HEADERS.

set(DUALSLIDE_SDK_DIR "${CMAKE_CURRENT_LIST_DIR}/.." CACHE INTERNAL "")
set(DUALSLIDE_SOFTWARE_DIR "${DUALSLIDE_SDK_DIR}/.." CACHE INTERNAL "")

find_package(Python3 REQUIRED COMPONENTS Interpreter)

# The headers a game may use, copied from the firmware so games see nothing
# else of it. game_api.h is here because the SDK's own sources need it.
set(DUALSLIDE_SDK_HEADERS
    firmware/system/assets.h
    firmware/system/audio.h
    firmware/system/display.h
    firmware/system/render.h
    firmware/chip/system_time.h
    firmware/system/controls.h
    firmware/games/game_api.h
    firmware/system/mixer.h
    firmware/system/music.h
    firmware/system/random.h
    firmware/system/save.h
    firmware/system/sound.h
    firmware/system/stream.h
    firmware/system/system.h
    firmware/apps/app_manager.h
    assets/fonts/font.h
)

set(DUALSLIDE_SDK_INCLUDE_DIR "${CMAKE_BINARY_DIR}/dualslide_sdk/include" CACHE INTERNAL "")

foreach(HEADER ${DUALSLIDE_SDK_HEADERS})
    get_filename_component(HEADER_NAME "${HEADER}" NAME)
    configure_file("${DUALSLIDE_SOFTWARE_DIR}/${HEADER}" "${DUALSLIDE_SDK_INCLUDE_DIR}/${HEADER_NAME}" COPYONLY)
endforeach()

function(dualslide_add_game TARGET)
    cmake_parse_arguments(GAME "" "APP;ID;NAME;VERSION;AUTHOR;DESCRIPTION" "SOURCES;INCLUDES;ASSETS;PRIVATE_ASSETS" ${ARGN})

    foreach(REQUIRED APP ID NAME VERSION SOURCES)
        if(NOT GAME_${REQUIRED})
            message(FATAL_ERROR "dualslide_add_game(${TARGET}) needs ${REQUIRED}")
        endif()
    endforeach()

    add_executable(${TARGET}
        ${GAME_SOURCES}
        "${DUALSLIDE_SDK_DIR}/src/dualslide_sdk.c"
    )

    set_target_properties(${TARGET} PROPERTIES
        SUFFIX ".elf"
        C_STANDARD 11
        C_STANDARD_REQUIRED ON
        C_EXTENSIONS OFF
    )

    # The SDK's own headers, then the game-facing firmware headers.
    target_include_directories(${TARGET} PRIVATE
        ${GAME_INCLUDES}
        "${DUALSLIDE_SDK_DIR}/include"
        "${DUALSLIDE_SDK_INCLUDE_DIR}"
    )

    target_compile_definitions(${TARGET} PRIVATE DUALSLIDE_GAME_APP=${GAME_APP})

    target_compile_options(${TARGET} PRIVATE
        -O2
        -g3
        -mcpu=cortex-m7
        -mthumb
        -mfpu=fpv5-d16
        -mfloat-abi=hard
        -ffunction-sections
        -fdata-sections
        # Absolute addresses only as whole words, so the firmware can relocate them.
        -mword-relocations
        -Wall
        -Wextra
        -Wpedantic
    )

    target_link_options(${TARGET} PRIVATE
        -mcpu=cortex-m7
        -mthumb
        -mfpu=fpv5-d16
        -mfloat-abi=hard
        --specs=nano.specs
        -nostartfiles
        "-T${DUALSLIDE_SDK_DIR}/game.ld"
        -Wl,--emit-relocs
        -Wl,--gc-sections
        -Wl,--no-undefined
        # The game is one block of code and data by design.
        -Wl,--no-warn-rwx-segments
        "-Wl,-Map=$<TARGET_FILE_DIR:${TARGET}>/${TARGET}.map"
    )

    target_link_libraries(${TARGET} PRIVATE m c gcc)

    set(GAME_ASSET_ARGUMENTS "")
    set(GAME_ASSET_FILES "")
    foreach(ASSET ${GAME_ASSETS})
        if(ASSET MATCHES "^[a-z0-9.-]+@[0-9]+\\.[0-9]+\\.[0-9]+:[a-z]+")
            list(APPEND GAME_ASSET_ARGUMENTS --need "${ASSET}")
        else()
            get_filename_component(ASSET_PATH "${ASSET}" ABSOLUTE)
            list(APPEND GAME_ASSET_ARGUMENTS --asset "${ASSET_PATH}")
            list(APPEND GAME_ASSET_FILES "${ASSET_PATH}")
        endif()
    endforeach()
    foreach(ASSET ${GAME_PRIVATE_ASSETS})
        get_filename_component(ASSET_PATH "${ASSET}" ABSOLUTE)
        list(APPEND GAME_ASSET_ARGUMENTS --private-asset "${ASSET_PATH}")
        list(APPEND GAME_ASSET_FILES "${ASSET_PATH}")
    endforeach()

    # Repackage when an asset file changes, not only when the code does.
    set_property(TARGET ${TARGET} APPEND PROPERTY LINK_DEPENDS ${GAME_ASSET_FILES})

    add_custom_command(TARGET ${TARGET} POST_BUILD
        COMMAND "${Python3_EXECUTABLE}" "${DUALSLIDE_SDK_DIR}/tools/make_dsg.py"
            --elf "$<TARGET_FILE:${TARGET}>"
            --out "$<TARGET_FILE_DIR:${TARGET}>/${TARGET}.dsg"
            --api-header "${DUALSLIDE_SOFTWARE_DIR}/firmware/games/game_api.h"
            --id "${GAME_ID}"
            --name "${GAME_NAME}"
            --version "${GAME_VERSION}"
            --author "${GAME_AUTHOR}"
            --description "${GAME_DESCRIPTION}"
            ${GAME_ASSET_ARGUMENTS}
        COMMENT "Packaging ${GAME_NAME} as ${TARGET}.dsg"
        VERBATIM
    )
endfunction()
