cmake_minimum_required(VERSION 3.20)

project(clones_link LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_subdirectory(dusklight/sdk)

add_mod(clones_link
    MOD_JSON
        mod.json
    FEATURES
        fmt
        game
    SOURCES
        src/mod.cpp
    OVERLAY_DIR
        overlay
)
