/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HM2_TYPES_H
#define HM2_TYPES_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define HM2_PROJECT_NAME    "Hitman 2: Silent Assassin — Open x64 Recompilation"
#define HM2_PROJECT_VERSION "0.1.0-x64"
#define HM2_GAME_SUBDIR     "game_files"
#define HM2_MODS_SUBDIR     "mods"
#define HM2_LOCALES_SUBDIR  "locales"
#define HM2_USERDATA_SUBDIR "user_data"

/* 32-bit virtual pointer inside the 4 GB Arena hosted in our 64-bit process */
typedef uint32_t hm2_ptr32_t;

typedef enum Hm2RenderApi {
    HM2_RENDER_D3D11  = 0,
    HM2_RENDER_VULKAN = 1,
    HM2_RENDER_OPENGL = 2,
    HM2_RENDER_WEBGL2 = 3,
    HM2_RENDER_GLES32 = 4,
    HM2_RENDER_COUNT  = 5
} Hm2RenderApi;

typedef enum Hm2WindowMode {
    HM2_WIN_BORDERLESS = 0,
    HM2_WIN_WINDOWED   = 1,
    HM2_WIN_FULLSCREEN = 2
} Hm2WindowMode;

typedef enum Hm2AspectMode {
    HM2_ASPECT_AUTO_HORPLUS = 0,
    HM2_ASPECT_16_9         = 1,
    HM2_ASPECT_21_9         = 2,
    HM2_ASPECT_4_3_PILLAR   = 3,
    HM2_ASPECT_STRETCH      = 4
} Hm2AspectMode;

typedef enum Hm2LangId {
    HM2_LANG_EN = 0, /* English (Original) */
    HM2_LANG_PT = 1, /* Português          */
    HM2_LANG_ES = 2, /* Español            */
    HM2_LANG_FR = 3, /* Français           */
    HM2_LANG_DE = 4, /* Deutsch            */
    HM2_LANG_IT = 5, /* Italiano           */
    HM2_LANG_COUNT = 6
} Hm2LangId;

typedef struct Hm2Vec3 {
    float x, y, z;
} Hm2Vec3;

typedef struct Hm2Mat4 {
    float m[16]; /* Column-major 4x4 matrix */
} Hm2Mat4;

#endif /* HM2_TYPES_H */
