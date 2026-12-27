# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.16)
project(Hitman2SilentAssassinRecomp VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(HM2_WASM_PTHREADS "Enable Emscripten pthreads/Web Workers (requires COOP/COEP headers)" OFF)
option(HM2_WASM_ASYNCIFY "Enable Emscripten Asyncify for single-thread game loop yield" ON)

if(WIN32 AND NOT EMSCRIPTEN AND NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Windows native builds require 64-bit x64 (sizeof(void*) == 8).")
endif()

include_directories(${CMAKE_SOURCE_DIR}/include)

file(GLOB RECOMP_GEN_SOURCES "${CMAKE_SOURCE_DIR}/src/recomp/gen/*.c")
if(NOT RECOMP_GEN_SOURCES)
    set(RECOMP_GEN_SOURCES "${CMAKE_SOURCE_DIR}/src/recomp/hm2_recomp_stub_registry.c")
endif()

if(WIN32 AND NOT EMSCRIPTEN)
    set(HM2_PLATFORM_SOURCES src/platform/hm2_platform_win32.c)
else()
    set(HM2_PLATFORM_SOURCES src/platform/hm2_platform_posix.c)
endif()

add_library(hm2_common STATIC
    ${HM2_PLATFORM_SOURCES}
    src/common/hm2_sha256.c
    src/common/hm2_config.c
)

if(EMSCRIPTEN)
    # Portable C11 Core Library for WebAssembly (Etapa 8.1+)
    add_library(hm2_core_wasm STATIC
        src/vfs/hm2_vfs.c
        src/formats/hm2_formats.c
        src/i18n/hm2_i18n.c
        src/audio/hm2_audio.c
        src/bridge/hm2_arena_rt.c
        src/recomp/hm2_x86_core.c
        src/recomp/hm2_decompiled_core.c
        ${RECOMP_GEN_SOURCES}
    )

    target_compile_options(hm2_core_wasm PRIVATE
        -fno-strict-aliasing
        -O2
        -Wall
        -Wextra
        -Wno-unused-parameter
    )

    target_link_libraries(hm2_core_wasm PUBLIC hm2_common m)

    if(HM2_WASM_PTHREADS)
        target_compile_options(hm2_common PRIVATE -pthread)
        target_compile_options(hm2_core_wasm PRIVATE -pthread)
    elseif(HM2_WASM_ASYNCIFY)
        target_compile_definitions(hm2_common PRIVATE HM2_USE_ASYNCIFY=1)
        target_compile_definitions(hm2_core_wasm PRIVATE HM2_USE_ASYNCIFY=1)
    endif()

    # Full WebAssembly executable (enabled once Etapas 8.2-8.4 bridge/WebGL2/WebAudio land)
    if(EXISTS "${CMAKE_SOURCE_DIR}/src/bridge/hm2_wasm_bridge.c" AND
       EXISTS "${CMAKE_SOURCE_DIR}/src/render/hm2_gfx_webgl2.c")
        add_executable(hm2_recomp_wasm
            src/app/hm2_recomp_main.c
            src/audio/hm2_dsound_webaudio.c
            src/render/hm2_gfx_common.c
            src/render/hm2_gfx_webgl2.c
            src/bridge/hm2_gl1_webgl2.c
            src/bridge/hm2_wasm_bridge.c
        )
        target_link_libraries(hm2_recomp_wasm PRIVATE hm2_core_wasm)
        set(HM2_WASM_LINK_FLAGS
            "-sUSE_WEBGL2=1"
            "-sFULL_ES3=1"
            "-sALLOW_MEMORY_GROWTH=1"
            "-sINITIAL_MEMORY=64MB"
            "-sMAXIMUM_MEMORY=2048MB"
            "-sSTACK_SIZE=8MB"
            "-sFORCE_FILESYSTEM=1"
            "-lidbfs.js"
            "-sEXPORTED_RUNTIME_METHODS=ccall,cwrap,FS,IDBFS,callMain"
        )
        if(HM2_WASM_PTHREADS)
            list(APPEND HM2_WASM_LINK_FLAGS "-pthread" "-sPROXY_TO_PTHREAD" "-sPTHREAD_POOL_SIZE=8")
        elseif(HM2_WASM_ASYNCIFY)
            list(APPEND HM2_WASM_LINK_FLAGS "-sASYNCIFY=1" "-sASYNCIFY_STACK_SIZE=1048576")
        endif()
        target_link_options(hm2_recomp_wasm PRIVATE ${HM2_WASM_LINK_FLAGS})
        set_target_properties(hm2_recomp_wasm PROPERTIES OUTPUT_NAME "hm2_recomp" SUFFIX ".js")
    endif()
elseif(WIN32)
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
        gdi32 user32 comctl32 shell32 ole32 uxtheme dwmapi
    )
endif()
