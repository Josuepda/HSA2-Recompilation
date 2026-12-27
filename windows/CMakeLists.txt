# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.16)
project(Hitman2SilentAssassinRecomp VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "This project targets 64-bit Windows x64 (sizeof(void*) == 8).")
endif()

include_directories(${CMAKE_SOURCE_DIR}/include)

file(GLOB RECOMP_GEN_SOURCES "${CMAKE_SOURCE_DIR}/src/recomp/gen/*.c")

add_library(hm2_common STATIC
    src/common/hm2_sha256.c
    src/common/hm2_config.c
    src/common/hm2_gamepad.c
    src/common/hm2_mod_hooks.c
)

add_executable(hm2_recomp WIN32
    src/app/hm2_recomp_main.c
    src/vfs/hm2_vfs.c
    src/formats/hm2_formats.c
    src/i18n/hm2_i18n.c
    src/audio/hm2_audio.c
    src/render/hm2_gfx_common.c
    src/render/hm2_gfx_d3d11.c
    src/render/hm2_gfx_opengl.c
    src/render/hm2_gfx_vulkan.c
    src/bridge/hm2_arena_rt.c
    src/bridge/hm2_win32_gl_dx.c
    src/recomp/hm2_x86_core.c
    src/recomp/hm2_decompiled_core.c
    ${RECOMP_GEN_SOURCES}
)

target_compile_options(hm2_recomp PRIVATE
    $<$<C_COMPILER_ID:GNU,Clang>:-fno-strict-aliasing>
)

target_link_libraries(hm2_recomp PRIVATE
    hm2_common
    d3d11 dxgi d3dcompiler uuid opengl32 gdi32 user32 winmm shell32 ole32
)

add_executable(hm2_launcher WIN32
    src/launcher/hm2_launcher_main.c
)

target_link_libraries(hm2_launcher PRIVATE
    hm2_common
    gdi32 user32 comctl32 winmm shell32 ole32 uxtheme dwmapi
)
