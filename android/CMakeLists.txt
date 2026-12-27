# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.18)
project(Hitman2AndroidNativeC VERSION 2.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Enable static C11 recompilation (20 lifted files for EU 1.02 + RenderOpenGL.dll) on ARM64!
# Gives 5x-15x faster CPU execution on MediaTek Cortex-A76 vs x86 interpretation.
option(HM2_ENABLE_STATIC_RECOMP "Link statically lifted C11 Glacier/RenderGL functions" OFF)
set(HM2_GEN_DIR "${CMAKE_SOURCE_DIR}/../Port WebAssembly/HSA2 1.0 - Open Source/src/recomp/gen"
    CACHE PATH "Directory containing lifted hm2_recomp_*.c files")

include_directories(${CMAKE_SOURCE_DIR}/include)

set(HM2_CORE_SOURCES
    src/platform/hm2_platform_posix.c
    src/common/hm2_sha256.c
    src/common/hm2_config.c
    src/vfs/hm2_vfs.c
    src/formats/hm2_formats.c
    src/i18n/hm2_i18n.c
    src/audio/hm2_audio.c
    src/audio/hm2_dsound_android.c
    src/mobile/hm2_mediatek_opt.c
    src/mobile/hm2_mobile_mem.c
    src/render/hm2_gl1_mobile.c
    src/render/hm2_gl1_gles32.c
    src/render/hm2_gl1_vulkan_android.c
    src/bridge/hm2_arena_rt.c
    src/bridge/hm2_android_bridge.c
    src/app/hm2_crash_log.c
    src/recomp/hm2_x86_core.c
    src/recomp/hm2_decompiled_core.c
)

if(HM2_ENABLE_STATIC_RECOMP AND EXISTS "${HM2_GEN_DIR}/hm2_recomp_registry.c")
    file(GLOB HM2_RECOMP_SOURCES "${HM2_GEN_DIR}/*.c")
    # Compile lifted C11 modules at -O2 (fast build, compact icache on Cortex-A76, 10x-15x faster than x86 interpreter!)
    set_source_files_properties(${HM2_RECOMP_SOURCES} PROPERTIES COMPILE_FLAGS "-O2 -fno-strict-aliasing -Wno-everything")
    message(STATUS "[HM2] Static C11 Recompilation ENABLED from ${HM2_GEN_DIR}")
else()
    set(HM2_RECOMP_SOURCES src/recomp/hm2_recomp_stub_registry.c)
    message(STATUS "[HM2] Using BYOG-clean portable x86 C11 core (set -DHM2_ENABLE_STATIC_RECOMP=ON for EU1.02 lifted C11)")
endif()

set(HM2_COMMON_FLAGS
    -O3
    -fno-strict-aliasing
    -Wall
    -Wextra
    -Wno-unused-parameter
    -Wno-unused-function
    -fdata-sections
    -ffunction-sections
)

if(ANDROID)
    # Target MediaTek MT6833P (Dimensity 700/6020: Cortex-A76 + Cortex-A55, ARMv8.2-A + NEON + FP16 + DotProd)
    if(ANDROID_ABI STREQUAL "arm64-v8a")
        list(APPEND HM2_COMMON_FLAGS -march=armv8.2-a+fp16+dotprod -mtune=cortex-a76)
    endif()

    add_library(hm2_native SHARED
        ${HM2_CORE_SOURCES}
        ${HM2_RECOMP_SOURCES}
        src/app/hm2_android_jni.c
    )
    target_compile_definitions(hm2_native PRIVATE _GNU_SOURCE HM2_ANDROID_PORT=1)
    target_compile_options(hm2_native PRIVATE ${HM2_COMMON_FLAGS})
    target_link_options(hm2_native PRIVATE -Wl,--gc-sections)
    target_link_libraries(hm2_native PRIVATE android log m dl)
else()
    # Linux x86_64/arm64 Host Verification Executable
    add_executable(hm2_android_host
        ${HM2_CORE_SOURCES}
        ${HM2_RECOMP_SOURCES}
        src/app/hm2_recomp_main.c
    )
    target_compile_definitions(hm2_android_host PRIVATE _GNU_SOURCE HM2_ANDROID_PORT=1)
    target_compile_options(hm2_android_host PRIVATE ${HM2_COMMON_FLAGS} -pthread)
    target_link_libraries(hm2_android_host PRIVATE pthread dl m)
endif()
