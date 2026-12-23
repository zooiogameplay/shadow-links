cmake_minimum_required(VERSION 3.26)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if (NOT DEFINED CMAKE_BUILD_TYPE AND NOT DEFINED ENV{CMAKE_BUILD_TYPE})
    set(CMAKE_BUILD_TYPE "RelWithDebInfo" CACHE STRING "Build type")
endif ()

project(my_mod VERSION 1.0.0 LANGUAGES CXX)

# The Dusklight version to build against: a release tag (e.g. "v2.0.0") or a commit SHA.
if (NOT DUSKLIGHT_VERSION)
    set(DUSKLIGHT_VERSION "v2.0.2")
endif ()
# Fetches the Dusklight sources into ./dusklight and provides DUSKLIGHT_DIR.
# Use -DDUSKLIGHT_DIR= to point at an existing Dusklight checkout.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FetchDusklight.cmake")
add_subdirectory("${DUSKLIGHT_DIR}/sdk" dusklight-sdk EXCLUDE_FROM_ALL)

# Converte res/Object/DarkLnk.arc em array C++ embutido diretamente na DLL
set(DARKLNK_ARC_PATH "${CMAKE_CURRENT_SOURCE_DIR}/res/Object/DarkLnk.arc")
set(DARKLNK_HEADER_PATH "${CMAKE_CURRENT_BINARY_DIR}/darklnk_embedded.h")
file(READ "${DARKLNK_ARC_PATH}" DARKLNK_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," DARKLNK_BYTES "${DARKLNK_HEX}")
file(WRITE "${DARKLNK_HEADER_PATH}" "#pragma once\n#include <cstddef>\nstatic const unsigned char g_darklnk_arc_data[] = { ${DARKLNK_BYTES} };\nstatic constexpr size_t g_darklnk_arc_size = sizeof(g_darklnk_arc_data);\n")

configure_file(mod.json.in "${CMAKE_CURRENT_BINARY_DIR}/mod.json" @ONLY NEWLINE_STYLE LF)

add_mod(clones_link
        FEATURES game fmt          # remove for service/asset-only mods; add webgpu for GfxService
        SOURCES src/mod.cpp
        MOD_JSON "${CMAKE_CURRENT_BINARY_DIR}/mod.json"
        RES_DIR res            # mod resources, including icon.png and banner.png
        OVERLAY_DIR overlay    # game file overlays; remove if unused
        TEXTURES_DIR textures  # texture replacements; remove if unused
)

target_include_directories(clones_link PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
