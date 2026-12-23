cmake_minimum_required(VERSION 3.20)

project(clones_link LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(DUSK_BUILD_MOD ON)
add_subdirectory(dusklight)

add_mod(
    NAME "clones_link"
    DISPLAY_NAME "Shadow Clones (Dark Link)"
    AUTHOR "Modder"
    VERSION "1.0.0"
    DESCRIPTION "Invoca ate 7 clones independentes de Dark Link"
    SOURCES src/mod.cpp
    OVERLAY_DIR overlay
)
