# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.16)
project(Hitman2SilentAssassinLinux VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "This Linux port targets 64-bit x86_64 (sizeof(void*) == 8).")
endif()

include_directories(${CMAKE_SOURCE_DIR}/include)

file(GLOB RECOMP_GEN_SOURCES "${CMAKE_SOURCE_DIR}/src/recomp/gen/*.c")
if(NOT RECOMP_GEN_SOURCES)
    set(RECOMP_GEN_SOURCES "${CMAKE_SOURCE_DIR}/src/recomp/hm2_recomp_stub_registry.c")
endif()

add_library(hm2_common STATIC
    src/platform/hm2_platform_posix.c
    src/common/hm2_sha256.c
    src/common/hm2_config.c
    src/common/hm2_gamepad.c
    src/common/hm2_mod_hooks.c
)

add_executable(hm2_recomp
    src/app/hm2_recomp_main.c
    src/platform/hm2_sdl2_dyn.c
    src/vfs/hm2_vfs.c
    src/formats/hm2_formats.c
    src/i18n/hm2_i18n.c
    src/audio/hm2_audio.c
    src/audio/hm2_dsound_linux.c
    src/render/hm2_gl1_linux.c
    src/bridge/hm2_arena_rt.c
    src/bridge/hm2_linux_bridge.c
    src/recomp/hm2_x86_core.c
    src/recomp/hm2_decompiled_core.c
    ${RECOMP_GEN_SOURCES}
)

target_compile_definitions(hm2_recomp PRIVATE _GNU_SOURCE)
target_compile_options(hm2_recomp PRIVATE
    -O2
    -fno-strict-aliasing
    -pthread
)

target_link_libraries(hm2_recomp PRIVATE
    hm2_common
    pthread
    dl
    m
)

add_executable(hm2_launcher
    src/launcher/hm2_launcher_linux.c
)
target_compile_definitions(hm2_launcher PRIVATE _GNU_SOURCE)
