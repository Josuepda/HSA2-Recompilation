/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_mod_api.h — Cross-Platform (Windows x64 + Linux x86_64 + WebAssembly) Independent Native Mod Plugin SDK
 *
 * Any mod folder inside mods/<mod_id>/ can ship a standalone native plugin declared in mod.ini:
 *     plugin = my_mod.dll    (Windows loads my_mod.dll; Linux resolves my_mod.so; WebAssembly resolves my_mod.wasm)
 *
 * The plugin only needs to export:
 *     HM2_MOD_EXPORT bool hm2_mod_init(const Hm2ModHostApi *api, Hm2ModCallbacks *out_cb);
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
#include <stddef.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define HM2_MOD_EXPORT __declspec(dllexport)
#else
typedef void     *HWND;
typedef uint32_t  UINT;
typedef uintptr_t WPARAM;
typedef intptr_t  LPARAM;
typedef intptr_t  LRESULT;
#define HM2_MOD_EXPORT __attribute__((visibility("default")))
#endif

#define HM2_MOD_API_VERSION 1u

/* Flags for hud_draw_3d_avatar */
#define HM2_AVATAR_CROUCHING    (1u << 0)
#define HM2_AVATAR_AIMING       (1u << 1)
#define HM2_AVATAR_FIRING       (1u << 2)
#define HM2_AVATAR_DEAD         (1u << 3)
#define HM2_AVATAR_IN_CUTSCENE  (1u << 4)
#define HM2_AVATAR_IS_HOST      (1u << 5)

/* Flags for hud_draw_text_styled (v2.0) */
#define HM2_TEXT_STYLE_BOLD      (1u << 0)
#define HM2_TEXT_STYLE_SMALLCAPS (1u << 1)

/* Runtime function hook callback (receives Hm2CpuState* as void* cpu) */
typedef void (*Hm2ModHookFn)(void *cpu, uint32_t fn_va, void *user_data);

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

    /* ---- Extended v1.2+ Cross-Platform Co-op / UI Hooks ---- */
    int         (*get_language)(void); /* Hm2LangId: 0=en, 1=pt, 2=es, 3=fr, 4=de, 5=it */
    void        (*get_mouse_pos)(int *out_x, int *out_y, uint8_t *out_btns);
    bool        (*is_key_down)(uint8_t dik);
    void        (*inject_key)(uint8_t dik, bool down);
    const char *(*get_active_scene)(void); /* e.g., "MainMenu", "C1-1", "C2-1" */
    void        (*set_save_blocked)(bool blocked); /* Blocks Save/ writing for Co-op Client */
    void        (*hud_draw_3d_avatar)(const float pos[3], float yaw_rad, uint32_t flags,
                                      const char *label_utf8, float hp_ratio);
    void        (*hud_draw_3d_item)(const float pos[3], uint32_t item_type, const char *label_utf8);

    /* ---- Extended v2.0 Runtime Code Injection & Patching API (100% Reversible) ---- */
    /* Temporarily hook/replace any guest function VA without modifying source code */
    bool        (*register_fn_hook)(uint32_t fn_va, Hm2ModHookFn hook, void *user_data);
    bool        (*unregister_fn_hook)(uint32_t fn_va);
    void        (*call_original_fn)(void *cpu, uint32_t fn_va);

    /* Temporarily patch bytes inside the 4 GB arena (backed up & auto-restored on shutdown) */
    bool        (*patch_memory)(uint32_t va, const void *bytes, uint32_t len);
    void        (*revert_memory_patches)(void);

    /* Smooth antialiased TrueType text with optional Hitman 2 small-caps / bold styling */
    void        (*hud_draw_text_styled)(float x, float y, float pixel_height, uint32_t rgba,
                                        uint32_t style_flags, const char *utf8_text);
} Hm2ModHostApi;

typedef struct Hm2ModCallbacks {
    /* ---- Core v1 ABI (DO NOT REORDER) ---- */
    /* Called once per frame at the end of ZPlayer::Update when Agent 47 is playable */
    void (*on_player_update)(void *cpu, uint32_t zplayer_va);

    /* Called for game window messages (Win32); return true and set *out_res to consume */
    bool (*on_window_msg)(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT *out_res);

    /* Return true to suppress a DirectInput keyboard scancode (DIK_*) from reaching the game */
    bool (*should_suppress_dik)(uint8_t dik);

    /* Called cleanly when the game shuts down */
    void (*on_shutdown)(void);

    /* ---- Extended v1.1+ Callbacks (optional; leave NULL if unused) ---- */
    /* Called once per frame right before presentation — draw HUD/menus/3D entities here */
    void (*on_frame_present)(void *cpu, int fb_w, int fb_h);

    /* Called once per playable frame for free-camera overrides */
    void (*on_camera_update)(void *cpu, uint32_t zplayer_va, float dt);

    /* Called once per playable frame for inventory / ammo mods */
    void (*on_inventory_update)(void *cpu, uint32_t zplayer_va);

    /* Called once per playable frame for custom physics / gravity overrides */
    void (*on_physics_update)(void *cpu, uint32_t zplayer_va, float dt);

    /* ---- Extended v1.2+ Cross-Platform Input Callbacks (Windows + Linux) ---- */
    /* Return true to consume the key event so it does not reach the game */
    bool (*on_key_event)(uint8_t dik, bool down, uint32_t ascii_char);

    /* Return true to consume the mouse button event (button: 0=LMB, 1=RMB, 2=MMB) */
    bool (*on_mouse_event)(int x, int y, int button, bool down);
} Hm2ModCallbacks;

typedef bool (*PFN_hm2_mod_init)(const Hm2ModHostApi *api, Hm2ModCallbacks *out_cb);

#endif /* HM2_MOD_API_H */
