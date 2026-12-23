cmake_minimum_required(VERSION 3.25)
# The asset test game, built against this checkout's SDK. It makes tests/bundle/fixtures/G1.DSG.
set(FETCHCONTENT_SOURCE_DIR_DUALSLIDE "${CMAKE_CURRENT_LIST_DIR}/../../.." CACHE PATH "")
include(FetchContent)
FetchContent_Declare(DualSlide GIT_REPOSITORY https://github.com/uSolder/DualSlide.git GIT_TAG main SOURCE_SUBDIR software/sdk)
FetchContent_MakeAvailable(DualSlide)
if(NOT CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE "${dualslide_SOURCE_DIR}/software/sdk/cmake/toolchain.cmake")
endif()
project(AssetTest LANGUAGES C)
include("${dualslide_SOURCE_DIR}/software/sdk/cmake/DualSlideGame.cmake")
dualslide_add_game(asset_test
    APP            AssetTest_App
    ID             dualslide.test.assets
    NAME           "Asset Test"
    VERSION        1.0.0
    AUTHOR         "DualSlide tests"
    DESCRIPTION    "Checks Game API 2.0: bundled fonts, sprites, samples at every rate, accented text."
    SOURCES        ${CMAKE_CURRENT_LIST_DIR}/src/asset_test.c
    INCLUDES       ${CMAKE_CURRENT_LIST_DIR}/inc
    ASSETS         ${DUALSLIDE_SDK_DIR}/assets/SYSTEM-FONT-20.DSA
                   ${DUALSLIDE_SDK_DIR}/assets/SYSTEM-FONT-BOLD-28.DSA
                   ${CMAKE_CURRENT_LIST_DIR}/assets/GEM.DSA
    PRIVATE_ASSETS ${CMAKE_CURRENT_LIST_DIR}/assets/HERO.DSA ${CMAKE_CURRENT_LIST_DIR}/assets/BANDS.DSA
                   ${CMAKE_CURRENT_LIST_DIR}/assets/C24P.DSA ${CMAKE_CURRENT_LIST_DIR}/assets/C24A.DSA
                   ${CMAKE_CURRENT_LIST_DIR}/assets/C12P.DSA ${CMAKE_CURRENT_LIST_DIR}/assets/C12A.DSA
                   ${CMAKE_CURRENT_LIST_DIR}/assets/C8P.DSA  ${CMAKE_CURRENT_LIST_DIR}/assets/C8A.DSA)
