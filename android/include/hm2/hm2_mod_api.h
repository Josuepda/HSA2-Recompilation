/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_mod_api.h — 100% Independent Native Mod Plugin SDK for Hitman 2: Silent Assassin Recomp (x64)
 *
 * Any mod folder inside mods/<mod_id>/ can ship a standalone x64 DLL declared in mod.ini:
 *     plugin = my_mod.dll
 *
 * The DLL only needs to export:
 *     __declspec(dllexport) bool hm2_mod_init(const Hm2ModHostApi *api, Hm2ModCallbacks *out_cb);
 *
 * Binary Compatibility:
 *   HM2_MOD_API_VERSION remains 1u. All new fields are strictly appended at the end of
 *   Hm2ModHostApi and Hm2ModCallbacks; hosts always zero-initialize Hm2ModCallbacks and
 *   expose api->host_struct_size so plugins can safely check optional extensions.
 */
#ifndef HM2_MOD_API_H
#define HM2_MOD_API_H

#include <stdint.h>
#include <stdbool.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <stddef.h>
typedef void     *HWND;
typedef uint32_t  UINT;
typedef uintptr_t WPARAM;
typedef intptr_t  LPARAM;
typedef intptr_t  LRESULT;
#endif

#define HM2_MOD_API_VERSION 1u

typedef struct Hm2ModHostApi {
    /* ---- Core v1 ABI (DO NOT REORDER) ---- */
    uint32_t api_version;
    uint8_t *mem_base; /* 4 GB Glacier 1 Virtual Arena base pointer */

    uint32_t (*arena_alloc)(void *cpu, uint32_t size);
    uint32_t (*invoke_thiscall)(void *cpu, uint32_t fn_va, uint32_t this_va, int argc, const uint32_t *args);
    uint32_t (*invoke_stdcall)(void *cpu, uint32_t fn_va, int argc, const uint32_t *args);
    HWND     (*get_hwnd)(void);
    void     (*set_window_title)(const char *title_utf8);

    /* ---- Extended v1.1+ Hooks (appended safely; check api->host_struct_size) ---- */
    uint32_t host_struct_size; /* sizeof(Hm2ModHostApi) provided by host */

    /* On-screen 2D HUD & UTF-8 Text Overlay (rendered in D3D11, Vulkan, and OpenGL) */
    void     (*hud_draw_rect)(float x, float y, float w, float h, uint32_t rgba);
    void     (*hud_draw_text)(float x, float y, float pixel_height, uint32_t rgba, const char *utf8_text);
    void     (*get_framebuffer_size)(int *out_w, int *out_h);

    /* Free Camera, Player Transform & Raw Input Mouse Helpers */
    bool     (*get_camera_pose)(void *cpu, float out_pos[3], float out_fwd[3], float out_right[3]);
    bool     (*get_player_pos)(void *cpu, uint32_t zplayer_va, float out_pos[3]);
    bool     (*teleport_player)(void *cpu, uint32_t zplayer_va, const float pos[3], const float mat3_opt[9]);
    void     (*get_mouse_delta)(int32_t *out_dx, int32_t *out_dy, int32_t *out_dz);

    /* Glacier Engine Globals & Physics / Inventory Helpers */
    uint32_t (*get_sys_interface_va)(void);
    uint32_t (*get_last_player_va)(void);
    float    (*get_frame_dt)(void);
} Hm2ModHostApi;

typedef struct Hm2ModCallbacks {
    /* ---- Core v1 ABI (DO NOT REORDER) ---- */
    /* Called once per frame at the end of ZPlayer::Update when Agent 47 is playable */
    void (*on_player_update)(void *cpu, uint32_t zplayer_va);

    /* Called for game window messages; return true and set *out_res to consume the message */
    bool (*on_window_msg)(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT *out_res);

    /* Return true to suppress a DirectInput keyboard scancode (DIK_*) from reaching the game */
    bool (*should_suppress_dik)(uint8_t dik);

    /* Called cleanly when the game shuts down */
    void (*on_shutdown)(void);

    /* ---- Extended v1.1+ Callbacks (optional; leave NULL if unused) ---- */
    /* Called once per frame right before presentation — draw HUD text/rects here */
    void (*on_frame_present)(void *cpu, int fb_w, int fb_h);

    /* Called once per playable frame for free-camera overrides */
    void (*on_camera_update)(void *cpu, uint32_t zplayer_va, float dt);

    /* Called once per playable frame for inventory / ammo mods */
    void (*on_inventory_update)(void *cpu, uint32_t zplayer_va);

    /* Called once per playable frame for custom physics / gravity overrides */
    void (*on_physics_update)(void *cpu, uint32_t zplayer_va, float dt);
} Hm2ModCallbacks;

typedef bool (*PFN_hm2_mod_init)(const Hm2ModHostApi *api, Hm2ModCallbacks *out_cb);

#endif /* HM2_MOD_API_H */
