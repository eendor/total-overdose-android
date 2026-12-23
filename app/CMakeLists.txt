cmake_minimum_required(VERSION 3.22)
project(total_overdose_recomp LANGUAGES C)

if(NOT DEFINED RECOMP_LIB OR NOT EXISTS "${RECOMP_LIB}")
    message(FATAL_ERROR
        "The recompiled image archive was not found at '${RECOMP_LIB}'.\n"
        "Build it first:  pwsh -File recomp/build_recomp.ps1")
endif()

set(RUNTIME_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../recomp/runtime")
set(GENERATED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../build/recomp/src")

# Compiled here rather than taken from the archive: the generated import stubs
# are weak definitions of the same symbols, and these strong ones must win.
file(GLOB RUNTIME_SOURCES CONFIGURE_DEPENDS "${RUNTIME_DIR}/*.c")
list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "(recomp_main|gles_provider)\\.c$")

add_library(recompjni SHARED src/main/cpp/jni_boot.c ${RUNTIME_SOURCES})
target_include_directories(recompjni PRIVATE "${RUNTIME_DIR}" "${GENERATED_DIR}")
target_compile_options(recompjni PRIVATE
    -O3
    -ffp-contract=off
    -mtune=cortex-a76   # scheduling only: runs on every arm64-v8a CPU
    -fno-strict-aliasing
    -fwrapv
    -Wno-unused-label
)
# Guest addresses still resolve through the exported symbols (dladdr can name
# a fault), but calls within the one shared library need not go through PLT.
# 16 KiB pages are required for new devices.
target_link_options(recompjni PRIVATE -Wl,-Bsymbolic-functions -Wl,-z,max-page-size=16384)
target_link_libraries(recompjni PRIVATE "${RECOMP_LIB}" log m android dl EGL GLESv3 OpenSLES)
