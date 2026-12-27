/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_win32_gl_dx.c — Complete x86->x64 Host Bridge for Hitman 2: Silent Assassin
 *
 * Bridges:
 *   1. KERNEL32.dll (File I/O via Mod Overlay VFS, Threads, Sync, Heap, Timers, Strings)
 *   2. USER32.dll & GDI32.dll (1920x1080 Windowing, Re-entrant 32-bit WndProc, Input, SwapBuffers)
 *   3. OPENGL32.dll (All 64 Glacier GL functions + Hor+ Widescreen + HUD Scale + D3D11/Vulkan/GL Presenter)
 *   4. DINPUT8.dll (IDirectInput8A & IDirectInputDevice8A Keyboard/Mouse 32-bit COM Proxies)
 *   5. DSOUND.dll & EAX.DLL (IDirectSound8 & IDirectSoundBuffer 32-bit COM Proxies -> Native x64 DirectSound)
 *   6. ADVAPI32.dll (Virtualized Registry)
 */

#define COBJMACROS
#define CINTERFACE
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>
#include <GL/gl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hm2/hm2_recomp_rt.h"
#include "hm2/hm2_gfx.h"
#include "hm2/hm2_mod_api.h"
#include "hm2/hm2_gamepad.h"
#include "hm2/hm2_gl_overlay.h"

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

static HANDLE        g_pacing_timer = NULL;
static LARGE_INTEGER g_qpc_freq     = {0};
static LARGE_INTEGER g_qpc_last_swp = {0};

/* ============================================================================
 * Calling Convention Return Helper (__stdcall: pops return IP + N*4 arg bytes)
 * ============================================================================ */
static inline uint32_t arg32(Hm2CpuState *c, int idx) {
    return hm2_r32(c, c->esp + 4u + (uint32_t)idx * 4u);
}

static inline float argf32(Hm2CpuState *c, int idx) {
    return hm2_rf32(c, c->esp + 4u + (uint32_t)idx * 4u);
}

static inline double argf64_slot(Hm2CpuState *c, int dword_idx) {
    return hm2_rf64(c, c->esp + 4u + (uint32_t)dword_idx * 4u);
}

static inline void stdcall_ret(Hm2CpuState *c, int num_dwords, uint32_t eax_val) {
    uint32_t ret_ip = hm2_pop32(c);
    c->esp += (uint32_t)num_dwords * 4u;
    c->eax = eax_val;
    c->eip = ret_ip;
}

/* ============================================================================
 * Handle & Object Mapping Tables (SoA + O(1) Free-Stack Object Pool — Zero Loop Alloc!)
 * ============================================================================ */
typedef enum HandleKind {
    HK_NONE = 0,
    HK_WIN_HANDLE,
    HK_MEM_STREAM,
    HK_MEM_BORROWED,
    HK_FIND_FILE
} HandleKind;

static inline bool is_mem_hdl(uint8_t k) {
    return (k == HK_MEM_STREAM || k == HK_MEM_BORROWED);
}

typedef struct MemStream {
    uint8_t *data;
    size_t   size;
    size_t   pos;
    int      cache_slot;
} MemStream;

#define ZIP_CACHE_SLOTS 4
typedef struct ZipCacheEntry {
    char      path[HM2_MAX_PATH];
    Hm2LangId lang;
    uint8_t  *data;
    size_t    size;
    uint64_t  tick;
    int       refcnt;
} ZipCacheEntry;

static ZipCacheEntry g_zip_cache[ZIP_CACHE_SLOTS];
static uint64_t      g_zip_cache_clock = 1;

#define MAX_HANDLES 2048
/* Struct of Arrays (SoA): contiguous hot kind array + O(1) free-stack pool */
static uint8_t          g_hdl_kind[MAX_HANDLES];
static HANDLE           g_hdl_win[MAX_HANDLES];
static MemStream        g_hdl_mem[MAX_HANDLES];
static int              g_hdl_free_stack[MAX_HANDLES];
static int              g_hdl_free_top = 0;
static CRITICAL_SECTION g_handle_cs;

static void init_handle_pool(void) {
    memset(g_hdl_kind, 0, sizeof(g_hdl_kind));
    memset(g_hdl_win,  0, sizeof(g_hdl_win));
    memset(g_hdl_mem,  0, sizeof(g_hdl_mem));
    g_hdl_free_top = 0;
    for (int i = MAX_HANDLES - 1; i >= 4; --i) {
        g_hdl_free_stack[g_hdl_free_top++] = i;
    }
}

static uint32_t alloc_win_handle(HANDLE h) {
    if (h == NULL || h == INVALID_HANDLE_VALUE) return 0xFFFFFFFFu;
    EnterCriticalSection(&g_handle_cs);
    uint32_t out = 0xFFFFFFFFu;
    if (g_hdl_free_top > 0) {
        int idx = g_hdl_free_stack[--g_hdl_free_top];
        g_hdl_kind[idx] = HK_WIN_HANDLE;
        g_hdl_win[idx]  = h;
        out = (uint32_t)(0x1000 + idx);
    }
    LeaveCriticalSection(&g_handle_cs);
    return out;
}

static uint32_t alloc_mem_handle(uint8_t *data, size_t size) {
    EnterCriticalSection(&g_handle_cs);
    uint32_t out = 0xFFFFFFFFu;
    if (g_hdl_free_top > 0) {
        int idx = g_hdl_free_stack[--g_hdl_free_top];
        g_hdl_kind[idx]           = HK_MEM_STREAM;
        g_hdl_mem[idx].data       = data;
        g_hdl_mem[idx].size       = size;
        g_hdl_mem[idx].pos        = 0;
        g_hdl_mem[idx].cache_slot = -1;
        out = (uint32_t)(0x1000 + idx);
    }
    LeaveCriticalSection(&g_handle_cs);
    return out;
}

static void flush_zip_cache(void) {
    EnterCriticalSection(&g_handle_cs);
    for (int i = 0; i < ZIP_CACHE_SLOTS; ++i) {
        if (g_zip_cache[i].data && g_zip_cache[i].refcnt <= 0) {
            free(g_zip_cache[i].data);
            memset(&g_zip_cache[i], 0, sizeof(g_zip_cache[i]));
        }
    }
    LeaveCriticalSection(&g_handle_cs);
}

static uint32_t open_or_cache_patched_zip(const Hm2I18n *i18n, const Hm2Vfs *vfs, const char *real_path) {
    Hm2LangId cur_lang = i18n ? i18n->current_lang : HM2_LANG_EN;
    EnterCriticalSection(&g_handle_cs);
    for (int i = 0; i < ZIP_CACHE_SLOTS; ++i) {
        if (g_zip_cache[i].data && g_zip_cache[i].lang == cur_lang &&
            _stricmp(g_zip_cache[i].path, real_path) == 0) {
            if (g_hdl_free_top > 0) {
                int idx = g_hdl_free_stack[--g_hdl_free_top];
                g_zip_cache[i].refcnt++;
                g_zip_cache[i].tick = ++g_zip_cache_clock;
                g_hdl_kind[idx]           = HK_MEM_BORROWED;
                g_hdl_mem[idx].data       = g_zip_cache[i].data;
                g_hdl_mem[idx].size       = g_zip_cache[i].size;
                g_hdl_mem[idx].pos        = 0;
                g_hdl_mem[idx].cache_slot = i;
                LeaveCriticalSection(&g_handle_cs);
                return (uint32_t)(0x1000 + idx);
            }
            break;
        }
    }
    LeaveCriticalSection(&g_handle_cs);

    size_t patched_sz = 0;
    uint8_t *patched_zip = hm2_i18n_build_patched_zip(i18n, vfs, real_path, &patched_sz);
    if (!patched_zip || patched_sz == 0) {
        free(patched_zip);
        return 0;
    }

    EnterCriticalSection(&g_handle_cs);
    int victim = -1;
    uint64_t oldest = UINT64_MAX;
    for (int i = 0; i < ZIP_CACHE_SLOTS; ++i) {
        if (!g_zip_cache[i].data) { victim = i; break; }
        if (g_zip_cache[i].refcnt <= 0 && g_zip_cache[i].tick < oldest) {
            oldest = g_zip_cache[i].tick;
            victim = i;
        }
    }
    if (victim >= 0 && g_hdl_free_top > 0) {
        free(g_zip_cache[victim].data);
        snprintf(g_zip_cache[victim].path, sizeof(g_zip_cache[victim].path), "%s", real_path);
        g_zip_cache[victim].lang   = cur_lang;
        g_zip_cache[victim].data   = patched_zip;
        g_zip_cache[victim].size   = patched_sz;
        g_zip_cache[victim].tick   = ++g_zip_cache_clock;
        g_zip_cache[victim].refcnt = 1;
        int idx = g_hdl_free_stack[--g_hdl_free_top];
        g_hdl_kind[idx]           = HK_MEM_BORROWED;
        g_hdl_mem[idx].data       = patched_zip;
        g_hdl_mem[idx].size       = patched_sz;
        g_hdl_mem[idx].pos        = 0;
        g_hdl_mem[idx].cache_slot = victim;
        LeaveCriticalSection(&g_handle_cs);
        return (uint32_t)(0x1000 + idx);
    }
    LeaveCriticalSection(&g_handle_cs);
    return alloc_mem_handle(patched_zip, patched_sz);
}

static inline int lookup_handle_idx(uint32_t h32) {
    uint32_t idx = h32 - 0x1000u;
    return (idx >= 4u && idx < MAX_HANDLES && g_hdl_kind[idx] != HK_NONE) ? (int)idx : -1;
}

static void free_handle_idx(int idx) {
    if (idx < 4 || idx >= MAX_HANDLES) return;
    EnterCriticalSection(&g_handle_cs);
    if (g_hdl_kind[idx] != HK_NONE) {
        g_hdl_kind[idx] = HK_NONE;
        g_hdl_win[idx]  = NULL;
        g_hdl_free_stack[g_hdl_free_top++] = idx;
    }
    LeaveCriticalSection(&g_handle_cs);
}

/* ============================================================================
 * Window, Input, OpenGL FBO & Multi-Backend Presenter State
 * ============================================================================ */
static Hm2CpuState *g_main_cpu       = NULL;
static HWND         g_game_hwnd      = NULL;
static HDC          g_game_hdc       = NULL;
static HWND         g_gl_hidden_hwnd = NULL;
static HDC          g_gl_hdc         = NULL;
static HGLRC        g_gl_hglrc       = NULL;
static GLuint       g_gl_fbo         = 0;
static GLuint       g_gl_rbo_color   = 0;
static GLuint       g_gl_rbo_depth   = 0;
static Hm2Gfx      *g_presenter_gfx  = NULL; /* Used when D3D11 or Vulkan is selected! */
static uint32_t     g_frame_tex_id   = 0;
static uint8_t     *g_readback_rgba  = NULL;
static HANDLE       g_dx_interop_dev    = NULL;
static HANDLE       g_dx_interop_obj    = NULL;
static uint32_t     g_dx_interop_tex_id = 0;
static bool         g_dx_interop_locked = false;
typedef HANDLE (WINAPI *PFN_wglDXOpenDeviceNV)(void *);
typedef BOOL   (WINAPI *PFN_wglDXCloseDeviceNV)(HANDLE);
typedef HANDLE (WINAPI *PFN_wglDXRegisterObjectNV)(HANDLE, void *, GLuint, GLenum, GLenum);
typedef BOOL   (WINAPI *PFN_wglDXUnregisterObjectNV)(HANDLE, HANDLE);
typedef BOOL   (WINAPI *PFN_wglDXLockObjectsNV)(HANDLE, GLint, HANDLE *);
typedef BOOL   (WINAPI *PFN_wglDXUnlockObjectsNV)(HANDLE, GLint, HANDLE *);
static PFN_wglDXOpenDeviceNV       g_pfnDXOpenDev   = NULL;
static PFN_wglDXCloseDeviceNV      g_pfnDXCloseDev  = NULL;
static PFN_wglDXRegisterObjectNV   g_pfnDXRegObj    = NULL;
static PFN_wglDXUnregisterObjectNV g_pfnDXUnregObj  = NULL;
static PFN_wglDXLockObjectsNV      g_pfnDXLockObjs  = NULL;
static PFN_wglDXUnlockObjectsNV    g_pfnDXUnlockObjs= NULL;
static GLuint       g_pbo_ids[2]     = { 0, 0 };
static int          g_pbo_idx        = 0;
static bool         g_pbo_primed     = false;
static GLenum       g_cur_draw_buf   = GL_BACK;
static bool         g_front_dirty    = false;
static ULONGLONG    g_last_swap_ms   = 0;
static ULONGLONG    g_last_front_present_ms = 0;
static int          g_fb_w           = 1920;
static int          g_fb_h           = 1080;
static int          g_win_w          = 1920;
static int          g_win_h          = 1080;

static uint32_t     g_guest_wndproc_va = 0;
static GLenum       g_cur_matrix_mode  = GL_MODELVIEW;
static uint32_t     g_gl_str_vendor    = 0;
static uint32_t     g_gl_str_renderer  = 0;
static uint32_t     g_gl_str_version   = 0;
static uint32_t     g_gl_str_exts      = 0;

/* Buffered DirectInput8 keyboard & mouse event queues */
typedef struct DiEvent {
    uint32_t ofs;
    uint32_t data;
    uint32_t ts;
    uint32_t seq;
} DiEvent;

#define DI_QUEUE_CAP 256
static DiEvent  g_dik_queue[DI_QUEUE_CAP];
static int      g_dik_head = 0, g_dik_tail = 0;
static uint32_t g_di_seq = 1;
static uint8_t  g_dik_state[256];

static DiEvent  g_dim_queue[DI_QUEUE_CAP];
static int      g_dim_head = 0, g_dim_tail = 0;
static LONG     g_mouse_dx = 0, g_mouse_dy = 0, g_mouse_dz = 0;
static uint8_t  g_mouse_btns[8];
static POINT    g_last_mouse_pt = { -1, -1 };
static bool     g_mouse_captured = false;

static void push_dik_event(uint8_t dik, bool down) {
    if (!dik) return;
    g_dik_state[dik] = down ? 0x80u : 0x00u;
    int nxt = (g_dik_tail + 1) % DI_QUEUE_CAP;
    if (nxt != g_dik_head) {
        g_dik_queue[g_dik_tail] = (DiEvent){ dik, down ? 0x80u : 0x00u, (uint32_t)GetTickCount64(), g_di_seq++ };
        g_dik_tail = nxt;
    }
}

static void push_dim_event(uint32_t ofs, uint32_t data) {
    int nxt = (g_dim_tail + 1) % DI_QUEUE_CAP;
    if (nxt != g_dim_head) {
        g_dim_queue[g_dim_tail] = (DiEvent){ ofs, data, (uint32_t)GetTickCount64(), g_di_seq++ };
        g_dim_tail = nxt;
    }
}

static bool g_cursor_clipped = false;

static void update_cursor_clip(HWND hwnd, bool active) {
    if (!hwnd) return;
    g_cursor_clipped = active;
    if (active) {
        RECT rc;
        if (GetClientRect(hwnd, &rc) && rc.right > rc.left && rc.bottom > rc.top) {
            POINT tl = { rc.left, rc.top }, br = { rc.right, rc.bottom };
            ClientToScreen(hwnd, &tl);
            ClientToScreen(hwnd, &br);
            RECT screen_rc = { tl.x, tl.y, br.x, br.y };
            ClipCursor(&screen_rc);
        }
    } else {
        ClipCursor(NULL);
        g_mouse_dx = g_mouse_dy = g_mouse_dz = 0;
    }
}

static inline float compute_target_aspect(const Hm2Config *cfg) {
    float fb_aspect = (float)g_fb_w / (float)(g_fb_h > 0 ? g_fb_h : 1);
    if (!cfg) return fb_aspect;
    switch (cfg->aspect_mode) {
        case HM2_ASPECT_16_9:       return 16.0f / 9.0f;
        case HM2_ASPECT_21_9:       return 21.0f / 9.0f;
        case HM2_ASPECT_4_3_PILLAR: return 4.0f / 3.0f;
        case HM2_ASPECT_STRETCH:    return 4.0f / 3.0f;
        default:                    return fb_aspect;
    }
}

static inline void compute_present_rect(const Hm2Config *cfg, int *ox, int *oy, int *ow, int *oh) {
    int dx = 0, dy = 0, dw = g_win_w, dh = g_win_h;
    if (cfg && cfg->aspect_mode == HM2_ASPECT_4_3_PILLAR && g_win_w > 0 && g_win_h > 0) {
        if (g_win_w * 3 > g_win_h * 4) {
            dw = (g_win_h * 4) / 3;
            dx = (g_win_w - dw) / 2;
        } else if (g_win_h * 4 > g_win_w * 3) {
            dh = (g_win_w * 3) / 4;
            dy = (g_win_h - dh) / 2;
        }
    }
    *ox = dx; *oy = dy; *ow = (dw > 0) ? dw : 1; *oh = (dh > 0) ? dh : 1;
}

static inline void win_to_fb_point(const Hm2Config *cfg, LONG *px, LONG *py) {
    int ox, oy, ow, oh;
    compute_present_rect(cfg, &ox, &oy, &ow, &oh);
    LONG fx = ((*px - ox) * g_fb_w) / ow;
    LONG fy = ((*py - oy) * g_fb_h) / oh;
    if (fx < 0) fx = 0; else if (fx >= g_fb_w) fx = g_fb_w - 1;
    if (fy < 0) fy = 0; else if (fy >= g_fb_h) fy = g_fb_h - 1;
    *px = fx; *py = fy;
}

static inline void fb_to_win_point(const Hm2Config *cfg, LONG *px, LONG *py) {
    int ox, oy, ow, oh;
    compute_present_rect(cfg, &ox, &oy, &ow, &oh);
    *px = ox + (*px * ow) / (g_fb_w > 0 ? g_fb_w : 1);
    *py = oy + (*py * oh) / (g_fb_h > 0 ? g_fb_h : 1);
}

/* ============================================================================
 * 100% Independent Native Mod Plugin Loader (loads mods/<id>/<plugin>.dll)
 * ============================================================================ */
typedef struct Hm2LoadedPlugin {
    HMODULE         hmod;
    Hm2ModCallbacks cb;
} Hm2LoadedPlugin;

static Hm2LoadedPlugin g_mod_plugins[HM2_MAX_MODS];
static int             g_mod_plugin_count = 0;

static uint32_t mod_api_arena_alloc(void *cpu, uint32_t size) {
    return hm2_rt_arena_alloc((Hm2CpuState *)cpu, size);
}
static uint32_t mod_api_invoke_thiscall(void *cpu, uint32_t fn_va, uint32_t this_va, int argc, const uint32_t *args) {
    return hm2_rt_invoke_thiscall((Hm2CpuState *)cpu, fn_va, this_va, argc, args);
}
static uint32_t mod_api_invoke_stdcall(void *cpu, uint32_t fn_va, int argc, const uint32_t *args) {
    return hm2_rt_invoke_stdcall_callback((Hm2CpuState *)cpu, fn_va, argc, args);
}
static HWND mod_api_get_hwnd(void) {
    return g_game_hwnd;
}
static void mod_api_set_window_title(const char *title_utf8) {
    if (g_game_hwnd && title_utf8) SetWindowTextA(g_game_hwnd, title_utf8);
}

static uint32_t g_mod_last_player_va = 0;
static float    g_mod_frame_dt       = 0.016f;
static uint32_t g_mod_tp_scratch_va  = 0;

#define HM2_MOD_OVERLAY_MAX 64
typedef struct Hm2ModOverlayCmd {
    bool     is_text;
    float    x, y, w, h;
    uint32_t rgba;
    char     text[256];
} Hm2ModOverlayCmd;

static Hm2ModOverlayCmd g_mod_ov_cmds[HM2_MOD_OVERLAY_MAX];
static int              g_mod_ov_count = 0;

typedef struct Hm2Win3dEntCmd {
    bool     is_avatar;
    float    pos[3];
    float    yaw;
    uint32_t flags_or_type;
} Hm2Win3dEntCmd;

static Hm2Win3dEntCmd g_win_3d_cmds[64];
static int            g_win_3d_count = 0;
static float          g_win_last_3d_proj[16];
static float          g_win_last_3d_view[16];
static bool           g_win_has_3d_proj = false;
static bool           g_win_has_3d_view = false;
static char           g_win_active_scene[64] = "MainMenu";
static bool           g_win_save_blocked     = false;
static int32_t        g_win_ui_mouse_x       = 640;
static int32_t        g_win_ui_mouse_y       = 360;
static bool           g_win_ui_mouse_init    = false;

static void mod_api_hud_draw_rect(float x, float y, float w, float h, uint32_t rgba) {
    if (g_mod_ov_count >= HM2_MOD_OVERLAY_MAX) return;
    Hm2ModOverlayCmd *cmd = &g_mod_ov_cmds[g_mod_ov_count++];
    cmd->is_text = false;
    cmd->x = x; cmd->y = y; cmd->w = w; cmd->h = h;
    cmd->rgba = rgba;
    cmd->text[0] = '\0';
}

static void mod_api_hud_draw_text(float x, float y, float pixel_height, uint32_t rgba, const char *utf8_text) {
    if (!utf8_text || !utf8_text[0] || g_mod_ov_count >= HM2_MOD_OVERLAY_MAX) return;
    Hm2ModOverlayCmd *cmd = &g_mod_ov_cmds[g_mod_ov_count++];
    cmd->is_text = true;
    cmd->x = x; cmd->y = y; cmd->w = 0.0f; cmd->h = pixel_height;
    cmd->rgba = rgba;
    snprintf(cmd->text, sizeof(cmd->text), "%s", utf8_text);
}

static void mod_api_get_framebuffer_size(int *out_w, int *out_h) {
    if (out_w) *out_w = g_win_w;
    if (out_h) *out_h = g_win_h;
}

static uint32_t mod_geom_get_matpos(const uint8_t *mem, uint32_t zgeom_va) {
    if (!mem || zgeom_va < 0x10000u) return 0u;
    uint32_t base = *(const uint32_t *)(mem + zgeom_va + 0x08u);
    return (base >= 0x10000u) ? base : 0u;
}

static void mod_geom_world_pos(const uint8_t *mem, uint32_t matpos_va, float out[3]) {
    float vx = 0.0f, vy = 0.0f, vz = 0.0f;
    uint32_t node = matpos_va;
    for (int g = 0; node >= 0x10000u && g < 32; ++g) {
        const float *m = (const float *)(mem + node);
        float nx = vx * m[6] + vy * m[3] + vz * m[0] + m[9];
        float ny = vx * m[7] + vy * m[4] + vz * m[1] + m[10];
        float nz = vx * m[8] + vy * m[5] + vz * m[2] + m[11];
        vx = nx; vy = ny; vz = nz;
        node = *(const uint32_t *)(mem + node + 0x50u);
    }
    out[0] = vx; out[1] = vy; out[2] = vz;
}

static void mod_geom_world_dir(const uint8_t *mem, uint32_t matpos_va, float ix, float iy, float iz, float out[3]) {
    float vx = ix, vy = iy, vz = iz;
    uint32_t node = matpos_va;
    for (int g = 0; node >= 0x10000u && g < 32; ++g) {
        const float *m = (const float *)(mem + node);
        float nx = vx * m[6] + vy * m[3] + vz * m[0];
        float ny = vx * m[7] + vy * m[4] + vz * m[1];
        float nz = vx * m[8] + vy * m[5] + vz * m[2];
        vx = nx; vy = ny; vz = nz;
        node = *(const uint32_t *)(mem + node + 0x50u);
    }
    float len = sqrtf(vx * vx + vy * vy + vz * vz);
    if (len > 1e-5f) { vx /= len; vy /= len; vz /= len; }
    out[0] = vx; out[1] = vy; out[2] = vz;
}

static bool mod_api_get_camera_pose(void *cpu_ptr, float out_pos[3], float out_fwd[3], float out_right[3]) {
    Hm2CpuState *cpu = (Hm2CpuState *)cpu_ptr;
    if (!cpu || !cpu->mem_base) return false;
    const uint8_t *mem = cpu->mem_base;
    uint32_t sys_ptr_va = hm2_rt_get_sys_interface_ptr_va();
    uint32_t fn_get_geom_ref = hm2_rt_get_geom_by_ref_fn_va();
    if (sys_ptr_va < 0x10000u || fn_get_geom_ref < 0x00400000u) return false;
    uint32_t sys_if = *(const uint32_t *)(mem + sys_ptr_va);
    if (sys_if < 0x10000u) return false;
    uint32_t cam_mgr = *(const uint32_t *)(mem + sys_if + 0x170Cu);
    uint32_t eng_db  = *(const uint32_t *)(mem + sys_if + 0x98u);
    if (cam_mgr < 0x10000u || eng_db < 0x10000u) return false;
    uint32_t eng_db_inner = *(const uint32_t *)(mem + eng_db + 4u);
    if (eng_db_inner < 0x10000u) return false;
    uint32_t cm_vtbl    = *(const uint32_t *)(mem + cam_mgr);
    uint32_t fn_get_cam = *(const uint32_t *)(mem + cm_vtbl + 0x84u);
    if (fn_get_cam < 0x00400000u) return false;
    uint32_t zarg = 0u;
    uint32_t cam_ref = hm2_rt_invoke_thiscall(cpu, fn_get_cam, cam_mgr, 1, &zarg);
    if (!cam_ref) return false;
    uint32_t cam_geom = hm2_rt_invoke_thiscall(cpu, fn_get_geom_ref, eng_db_inner, 1, &cam_ref);
    uint32_t cbase = mod_geom_get_matpos(mem, cam_geom);
    if (!cbase) return false;
    if (out_pos)   mod_geom_world_pos(mem, cbase, out_pos);
    if (out_fwd)   mod_geom_world_dir(mem, cbase, 0.0f, 0.0f, 1.0f, out_fwd);
    if (out_right) mod_geom_world_dir(mem, cbase, 1.0f, 0.0f, 0.0f, out_right);
    return true;
}

static bool mod_api_get_player_pos(void *cpu_ptr, uint32_t zplayer_va, float out_pos[3]) {
    Hm2CpuState *cpu = (Hm2CpuState *)cpu_ptr;
    if (!cpu || !cpu->mem_base || zplayer_va < 0x10000u || !out_pos) return false;
    const uint8_t *mem = cpu->mem_base;
    uint32_t vtbl = *(const uint32_t *)(mem + zplayer_va);
    if (vtbl < 0x00400000u || vtbl >= 0x00700000u) return false;
    uint32_t fn_get_geom = *(const uint32_t *)(mem + vtbl + 0x24u);
    if (fn_get_geom < 0x00400000u) return false;
    uint32_t pgeom = hm2_rt_invoke_thiscall(cpu, fn_get_geom, zplayer_va, 0, NULL);
    uint32_t pbase = mod_geom_get_matpos(mem, pgeom);
    if (!pbase) return false;
    mod_geom_world_pos(mem, pbase, out_pos);
    return true;
}

static bool mod_api_teleport_player(void *cpu_ptr, uint32_t zplayer_va, const float pos[3], const float mat3_opt[9]) {
    Hm2CpuState *cpu = (Hm2CpuState *)cpu_ptr;
    if (!cpu || !cpu->mem_base || zplayer_va < 0x10000u || !pos) return false;
    uint8_t *mem = cpu->mem_base;
    uint32_t vtbl = *(const uint32_t *)(mem + zplayer_va);
    if (vtbl < 0x00400000u || vtbl >= 0x00700000u) return false;
    uint32_t fn_get_geom = *(const uint32_t *)(mem + vtbl + 0x24u);
    uint32_t fn_teleport = *(const uint32_t *)(mem + vtbl + 0x34Cu);
    if (fn_get_geom < 0x00400000u || fn_teleport < 0x00400000u) return false;
    if (!g_mod_tp_scratch_va) g_mod_tp_scratch_va = hm2_rt_arena_alloc(cpu, 64);
    if (!g_mod_tp_scratch_va) return false;
    float pmat[9] = { 0,0,1, 0,1,0, 1,0,0 };
    if (mat3_opt) {
        memcpy(pmat, mat3_opt, 36);
    } else {
        uint32_t pgeom = hm2_rt_invoke_thiscall(cpu, fn_get_geom, zplayer_va, 0, NULL);
        uint32_t pbase = mod_geom_get_matpos(mem, pgeom);
        if (pbase) {
            mod_geom_world_dir(mem, pbase, 0.0f, 0.0f, 1.0f, &pmat[0]);
            mod_geom_world_dir(mem, pbase, 0.0f, 1.0f, 0.0f, &pmat[3]);
            mod_geom_world_dir(mem, pbase, 1.0f, 0.0f, 0.0f, &pmat[6]);
        }
    }
    memcpy(mem + g_mod_tp_scratch_va, pmat, 36);
    memcpy(mem + g_mod_tp_scratch_va + 36u, pos, 12);
    uint32_t targs[2] = { g_mod_tp_scratch_va, g_mod_tp_scratch_va + 36u };
    hm2_rt_invoke_thiscall(cpu, fn_teleport, zplayer_va, 2, targs);
    return true;
}

static void mod_api_get_mouse_delta(int32_t *out_dx, int32_t *out_dy, int32_t *out_dz) {
    if (out_dx) *out_dx = (int32_t)g_mouse_dx;
    if (out_dy) *out_dy = (int32_t)g_mouse_dy;
    if (out_dz) *out_dz = (int32_t)g_mouse_dz;
}

static uint32_t mod_api_get_sys_interface_va(void) {
    if (!g_main_cpu || !g_main_cpu->mem_base) return 0u;
    uint32_t sys_ptr_va = hm2_rt_get_sys_interface_ptr_va();
    if (sys_ptr_va < 0x10000u) return 0u;
    return *(const uint32_t *)(g_main_cpu->mem_base + sys_ptr_va);
}

static uint32_t mod_api_get_last_player_va(void) {
    return g_mod_last_player_va;
}

static float mod_api_get_frame_dt(void) {
    return g_mod_frame_dt;
}

static int mod_api_get_language(void) {
    return (g_main_cpu && g_main_cpu->cfg) ? (int)g_main_cpu->cfg->language : 0;
}

static void mod_api_get_mouse_pos(int *out_x, int *out_y, uint8_t *out_btns) {
    if (!g_win_ui_mouse_init) {
        g_win_ui_mouse_x = g_win_w / 2;
        g_win_ui_mouse_y = g_win_h / 2;
        g_win_ui_mouse_init = true;
    }
    if (!g_cursor_clipped) {
        POINT pt = { 0, 0 };
        if (g_game_hwnd && GetCursorPos(&pt)) {
            ScreenToClient(g_game_hwnd, &pt);
            g_win_ui_mouse_x = (int32_t)pt.x;
            g_win_ui_mouse_y = (int32_t)pt.y;
        }
    }
    if (out_x) *out_x = g_win_ui_mouse_x;
    if (out_y) *out_y = g_win_ui_mouse_y;
    if (out_btns) {
        uint8_t m = 0;
        if (g_mouse_btns[0] & 0x80u) m |= 1u;
        if (g_mouse_btns[1] & 0x80u) m |= 2u;
        if (g_mouse_btns[2] & 0x80u) m |= 4u;
        *out_btns = m;
    }
}

static bool        mod_api_is_key_down(uint8_t dik) { return (g_dik_state[dik] & 0x80u) != 0; }
static void        mod_api_inject_key(uint8_t dik, bool down) { if (dik) push_dik_event(dik, down); }
static const char *mod_api_get_active_scene(void) { return g_win_active_scene; }
static void        mod_api_set_save_blocked(bool blocked) { g_win_save_blocked = blocked; }

static void mod_api_hud_draw_3d_avatar(const float pos[3], float yaw_rad, uint32_t flags, const char *lbl, float hp) {
    (void)lbl; (void)hp;
    if (!pos || g_win_3d_count >= 64) return;
    Hm2Win3dEntCmd *e = &g_win_3d_cmds[g_win_3d_count++];
    e->is_avatar = true;
    e->pos[0] = pos[0]; e->pos[1] = pos[1]; e->pos[2] = pos[2];
    e->yaw = yaw_rad;
    e->flags_or_type = flags;
}

static void mod_api_hud_draw_3d_item(const float pos[3], uint32_t item_type, const char *lbl) {
    (void)lbl;
    if (!pos || g_win_3d_count >= 64) return;
    Hm2Win3dEntCmd *e = &g_win_3d_cmds[g_win_3d_count++];
    e->is_avatar = false;
    e->pos[0] = pos[0]; e->pos[1] = pos[1]; e->pos[2] = pos[2];
    e->yaw = 0.0f;
    e->flags_or_type = item_type;
}

static bool mod_api_register_fn_hook(uint32_t fn_va, Hm2ModHookFn hook, void *ud) {
    return hm2_mod_register_fn_hook(fn_va, hook, ud);
}
static bool mod_api_unregister_fn_hook(uint32_t fn_va) {
    return hm2_mod_unregister_fn_hook(fn_va);
}
static void mod_api_call_original_fn(void *cpu, uint32_t fn_va) {
    hm2_mod_call_original_fn((Hm2CpuState *)cpu, fn_va);
}
static bool mod_api_patch_memory(uint32_t va, const void *bytes, uint32_t len) {
    return hm2_mod_patch_memory(g_main_cpu, va, bytes, len);
}
static void mod_api_revert_memory_patches(void) {
    if (g_main_cpu) hm2_mod_revert_all_patches(g_main_cpu->mem_base);
}
static void mod_api_hud_draw_text_styled(float x, float y, float pixel_height, uint32_t rgba,
                                         uint32_t style_flags, const char *utf8_text) {
    (void)style_flags;
    mod_api_hud_draw_text(x, y, pixel_height, rgba, utf8_text);
}

static void win_gl_begin_wrap(uint32_t m) { glBegin((GLenum)m); }
static void win_gl_end_wrap(void) { glEnd(); }
static void win_gl_v2f_wrap(float x, float y) { glVertex2f(x, y); }
static void win_gl_v3f_wrap(float x, float y, float z) { glVertex3f(x, y, z); }
static void win_gl_c4ub_wrap(uint8_t r, uint8_t g, uint8_t b, uint8_t a) { glColor4ub(r, g, b, a); }
static void win_gl_lw_wrap(float w) { glLineWidth(w); }

static void mods_flush_3d_entities_gl(void) {
    if (g_win_3d_count <= 0 || !g_win_has_3d_proj || !g_win_has_3d_view) {
        g_win_3d_count = 0;
        g_win_has_3d_proj = false;
        g_win_has_3d_view = false;
        return;
    }
    Hm2GlOverlayVtbl vtbl = {
        win_gl_begin_wrap, win_gl_end_wrap, win_gl_v2f_wrap, win_gl_v3f_wrap, win_gl_c4ub_wrap, win_gl_lw_wrap
    };
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glDisable(GL_LIGHTING);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadMatrixf(g_win_last_3d_proj);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadMatrixf(g_win_last_3d_view);
    for (int i = 0; i < g_win_3d_count; ++i) {
        const Hm2Win3dEntCmd *e = &g_win_3d_cmds[i];
        if (e->is_avatar) hm2_gl_draw_hitman_3d(&vtbl, e->pos, e->yaw, e->flags_or_type);
        else              hm2_gl_draw_item_3d(&vtbl, e->pos, e->flags_or_type);
    }
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPopAttrib();
    g_win_3d_count = 0;
    g_win_has_3d_proj = false;
    g_win_has_3d_view = false;
}

static void mods_collect_frame_overlays(Hm2CpuState *cpu) {
    g_mod_ov_count = 0;
    g_win_3d_count = 0;
    if (g_mod_plugin_count <= 0 || !cpu) return;
    for (int i = 0; i < g_mod_plugin_count; ++i) {
        if (g_mod_plugins[i].cb.on_frame_present) {
            g_mod_plugins[i].cb.on_frame_present(cpu, g_win_w, g_win_h);
        }
    }
    mods_flush_3d_entities_gl();
}

static void mods_flush_overlays_gfx(Hm2Gfx *gfx) {
    if (!gfx || g_mod_ov_count <= 0) return;
    for (int i = 0; i < g_mod_ov_count; ++i) {
        const Hm2ModOverlayCmd *cmd = &g_mod_ov_cmds[i];
        if (cmd->is_text) {
            hm2_gfx_draw_text_utf8(gfx, cmd->x, cmd->y, cmd->h, cmd->rgba, cmd->text);
        } else {
            hm2_gfx_draw_rect(gfx, cmd->x, cmd->y, cmd->w, cmd->h, cmd->rgba);
        }
    }
    g_mod_ov_count = 0;
}

static void mods_flush_overlays_gl(void) {
    if (g_mod_ov_count <= 0) return;
    /* Lightweight OpenGL 2D overlay pass (rects + simple solid backing; preserves all GL state) */
    glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_TRANSFORM_BIT | GL_VIEWPORT_BIT);
    glViewport(0, 0, g_win_w, g_win_h);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_LIGHTING);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0.0, (double)g_win_w, (double)g_win_h, 0.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    Hm2GlOverlayVtbl vtbl = {
        win_gl_begin_wrap, win_gl_end_wrap, win_gl_v2f_wrap, win_gl_v3f_wrap, win_gl_c4ub_wrap, win_gl_lw_wrap
    };
    for (int i = 0; i < g_mod_ov_count; ++i) {
        const Hm2ModOverlayCmd *cmd = &g_mod_ov_cmds[i];
        if (!cmd->is_text) {
            uint8_t r = (uint8_t)(cmd->rgba & 0xFFu);
            uint8_t g = (uint8_t)((cmd->rgba >> 8) & 0xFFu);
            uint8_t b = (uint8_t)((cmd->rgba >> 16) & 0xFFu);
            uint8_t a = (uint8_t)((cmd->rgba >> 24) & 0xFFu);
            glColor4ub(r, g, b, a);
            glBegin(GL_QUADS);
            glVertex2f(cmd->x, cmd->y);
            glVertex2f(cmd->x + cmd->w, cmd->y);
            glVertex2f(cmd->x + cmd->w, cmd->y + cmd->h);
            glVertex2f(cmd->x, cmd->y + cmd->h);
            glEnd();
        } else {
            hm2_gl_draw_text_2d(&vtbl, cmd->x, cmd->y, cmd->h, cmd->rgba, cmd->text);
        }
    }
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glPopAttrib();
    g_mod_ov_count = 0;
}

static void load_enabled_mod_plugins(Hm2CpuState *cpu) {
    g_mod_plugin_count = 0;
    g_mod_last_player_va = 0;
    g_mod_tp_scratch_va  = 0;
    g_mod_ov_count       = 0;
    if (!cpu || !cpu->cfg) return;

    Hm2ModHostApi host_api;
    memset(&host_api, 0, sizeof(host_api));
    host_api.api_version          = HM2_MOD_API_VERSION;
    host_api.mem_base             = cpu->mem_base;
    host_api.arena_alloc          = mod_api_arena_alloc;
    host_api.invoke_thiscall      = mod_api_invoke_thiscall;
    host_api.invoke_stdcall       = mod_api_invoke_stdcall;
    host_api.get_hwnd             = mod_api_get_hwnd;
    host_api.set_window_title     = mod_api_set_window_title;
    host_api.host_struct_size     = (uint32_t)sizeof(Hm2ModHostApi);
    host_api.hud_draw_rect        = mod_api_hud_draw_rect;
    host_api.hud_draw_text        = mod_api_hud_draw_text;
    host_api.get_framebuffer_size = mod_api_get_framebuffer_size;
    host_api.get_camera_pose      = mod_api_get_camera_pose;
    host_api.get_player_pos       = mod_api_get_player_pos;
    host_api.teleport_player      = mod_api_teleport_player;
    host_api.get_mouse_delta      = mod_api_get_mouse_delta;
    host_api.get_sys_interface_va = mod_api_get_sys_interface_va;
    host_api.get_last_player_va   = mod_api_get_last_player_va;
    host_api.get_frame_dt         = mod_api_get_frame_dt;
    host_api.get_language         = mod_api_get_language;
    host_api.get_mouse_pos        = mod_api_get_mouse_pos;
    host_api.is_key_down          = mod_api_is_key_down;
    host_api.inject_key           = mod_api_inject_key;
    host_api.get_active_scene     = mod_api_get_active_scene;
    host_api.set_save_blocked     = mod_api_set_save_blocked;
    host_api.hud_draw_3d_avatar   = mod_api_hud_draw_3d_avatar;
    host_api.hud_draw_3d_item     = mod_api_hud_draw_3d_item;
    host_api.register_fn_hook     = mod_api_register_fn_hook;
    host_api.unregister_fn_hook   = mod_api_unregister_fn_hook;
    host_api.call_original_fn     = mod_api_call_original_fn;
    host_api.patch_memory         = mod_api_patch_memory;
    host_api.revert_memory_patches= mod_api_revert_memory_patches;
    host_api.hud_draw_text_styled = mod_api_hud_draw_text_styled;

    hm2_mod_hooks_reset();

    for (int i = 0; i < cpu->cfg->mod_count && g_mod_plugin_count < HM2_MAX_MODS; ++i) {
        const Hm2ModEntry *m = &cpu->cfg->mods[i];
        if (!m->enabled) continue;

        char dll_path[HM2_MAX_PATH];
        if (m->plugin[0]) {
            snprintf(dll_path, sizeof(dll_path), "%s\\%s\\%s", cpu->cfg->mods_dir, m->id, m->plugin);
        } else {
            snprintf(dll_path, sizeof(dll_path), "%s\\%s\\plugin.dll", cpu->cfg->mods_dir, m->id);
        }
        if (GetFileAttributesA(dll_path) == INVALID_FILE_ATTRIBUTES) continue;

        HMODULE hm = LoadLibraryA(dll_path);
        if (!hm) continue;
        PFN_hm2_mod_init init_fn = (PFN_hm2_mod_init)(void *)GetProcAddress(hm, "hm2_mod_init");
        if (!init_fn) { FreeLibrary(hm); continue; }

        Hm2ModCallbacks cb;
        memset(&cb, 0, sizeof(cb));
        if (init_fn(&host_api, &cb)) {
            g_mod_plugins[g_mod_plugin_count].hmod = hm;
            g_mod_plugins[g_mod_plugin_count].cb   = cb;
            g_mod_plugin_count++;
        } else {
            FreeLibrary(hm);
        }
    }
}

static void unload_mod_plugins(void) {
    for (int i = 0; i < g_mod_plugin_count; ++i) {
        if (g_mod_plugins[i].cb.on_shutdown) g_mod_plugins[i].cb.on_shutdown();
        if (g_mod_plugins[i].hmod) FreeLibrary(g_mod_plugins[i].hmod);
    }
    if (g_main_cpu) hm2_mod_revert_all_patches(g_main_cpu->mem_base);
    hm2_mod_hooks_reset();
    g_mod_plugin_count = 0;
}

static inline bool mods_should_suppress_dik(uint8_t dik) {
    for (int i = 0; i < g_mod_plugin_count; ++i) {
        if (g_mod_plugins[i].cb.should_suppress_dik && g_mod_plugins[i].cb.should_suppress_dik(dik)) {
            return true;
        }
    }
    return false;
}

void hm2_mods_on_player_update(Hm2CpuState *cpu) {
    static bool s_in_mod_hook = false;
    static LARGE_INTEGER s_qpc_freq = {0}, s_qpc_prev = {0};
    if (s_in_mod_hook || g_mod_plugin_count <= 0 || !cpu) return;
    uint32_t zplayer = cpu->esi;
    if (zplayer < 0x10000u) return;

    LARGE_INTEGER now;
    if (s_qpc_freq.QuadPart == 0) {
        QueryPerformanceFrequency(&s_qpc_freq);
        QueryPerformanceCounter(&s_qpc_prev);
        g_mod_frame_dt = 0.016f;
    } else {
        QueryPerformanceCounter(&now);
        float dt = (float)((double)(now.QuadPart - s_qpc_prev.QuadPart) / (double)s_qpc_freq.QuadPart);
        s_qpc_prev = now;
        if (dt < 0.0005f) dt = 0.0005f;
        if (dt > 0.05f)   dt = 0.05f;
        g_mod_frame_dt = dt;
    }
    g_mod_last_player_va = zplayer;

    s_in_mod_hook = true;
    for (int i = 0; i < g_mod_plugin_count; ++i) {
        if (g_mod_plugins[i].cb.on_player_update) {
            g_mod_plugins[i].cb.on_player_update(cpu, zplayer);
        }
        if (g_mod_plugins[i].cb.on_camera_update) {
            g_mod_plugins[i].cb.on_camera_update(cpu, zplayer, g_mod_frame_dt);
        }
        if (g_mod_plugins[i].cb.on_inventory_update) {
            g_mod_plugins[i].cb.on_inventory_update(cpu, zplayer);
        }
        if (g_mod_plugins[i].cb.on_physics_update) {
            g_mod_plugins[i].cb.on_physics_update(cpu, zplayer, g_mod_frame_dt);
        }
    }
    s_in_mod_hook = false;
}

static LRESULT CALLBACK host_game_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    for (int i = 0; i < g_mod_plugin_count; ++i) {
        if (g_mod_plugins[i].cb.on_window_msg) {
            LRESULT mod_res = 0;
            if (g_mod_plugins[i].cb.on_window_msg(hwnd, msg, wp, lp, &mod_res)) {
                return mod_res;
            }
        }
    }
    /* Capture keyboard/mouse events for DirectInput8 & hotkeys */
    switch (msg) {
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && GetForegroundWindow() == hwnd) {
                /* Hide Windows OS desktop arrow so only Hitman 2's in-game cursor is shown (zero desync!) */
                SetCursor(NULL);
                return TRUE;
            }
            break;
        case WM_SETFOCUS:
            update_cursor_clip(hwnd, true);
            break;
        case WM_KILLFOCUS:
            update_cursor_clip(hwnd, false);
            break;
        case WM_ACTIVATE:
            update_cursor_clip(hwnd, LOWORD(wp) != WA_INACTIVE);
            break;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) {
                int nw = (int)LOWORD(lp);
                int nh = (int)HIWORD(lp);
                if (nw >= 16 && nh >= 16) {
                    g_win_w = nw;
                    g_win_h = nh;
                    if (g_presenter_gfx) hm2_gfx_resize(g_presenter_gfx, g_win_w, g_win_h);
                    if (g_cursor_clipped && GetForegroundWindow() == hwnd) update_cursor_clip(hwnd, true);
                }
            }
            break;
        case WM_MOVE:
            if (g_cursor_clipped && GetForegroundWindow() == hwnd) update_cursor_clip(hwnd, true);
            break;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            if (wp == VK_F8 && g_main_cpu && g_main_cpu->cfg && g_main_cpu->i18n) {
                /* Live hot-swap across Original English + all 8 translated languages! */
                Hm2LangId nxt = (Hm2LangId)((g_main_cpu->cfg->language + 1) % HM2_LANG_COUNT);
                g_main_cpu->cfg->language = nxt;
                hm2_i18n_set_language(g_main_cpu->i18n, nxt, g_main_cpu->vfs);
                flush_zip_cache();
            } else if (wp == VK_F11 && g_game_hwnd && g_main_cpu && g_main_cpu->cfg) {
                /* Live Borderless Fullscreen <-> Windowed toggle */
                LONG st = GetWindowLongA(g_game_hwnd, GWL_STYLE);
                if (st & WS_OVERLAPPEDWINDOW) {
                    int mw = GetSystemMetrics(SM_CXSCREEN), mh = GetSystemMetrics(SM_CYSCREEN);
                    g_win_w = mw; g_win_h = mh;
                    SetWindowLongA(g_game_hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
                    SetWindowPos(g_game_hwnd, HWND_TOP, 0, 0, mw, mh, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
                } else {
                    RECT rc = { 0, 0, g_fb_w, g_fb_h };
                    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
                    int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
                    g_win_w = g_fb_w; g_win_h = g_fb_h;
                    SetWindowLongA(g_game_hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
                    SetWindowPos(g_game_hwnd, HWND_NOTOPMOST,
                                 (GetSystemMetrics(SM_CXSCREEN) - ww) / 2,
                                 (GetSystemMetrics(SM_CYSCREEN) - wh) / 2,
                                 ww, wh, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
                }
            }
            uint8_t sc = (uint8_t)((lp >> 16) & 0xFFu);
            if (lp & (1 << 24)) sc |= 0x80u; /* Extended DIK scancode (arrows, RControl, etc.) */
            uint32_t asc = (wp >= 32 && wp < 127) ? (uint32_t)wp : 0u;
            if (wp == VK_OEM_PERIOD || wp == VK_DECIMAL) asc = '.';
            for (int i = 0; i < g_mod_plugin_count; ++i) {
                if (g_mod_plugins[i].cb.on_key_event && g_mod_plugins[i].cb.on_key_event(sc, true, asc)) {
                    return 0;
                }
            }
            push_dik_event(sc, true);
            break;
        }
        case WM_KEYUP:
        case WM_SYSKEYUP: {
            uint8_t sc = (uint8_t)((lp >> 16) & 0xFFu);
            if (lp & (1 << 24)) sc |= 0x80u;
            for (int i = 0; i < g_mod_plugin_count; ++i) {
                if (g_mod_plugins[i].cb.on_key_event && g_mod_plugins[i].cb.on_key_event(sc, false, 0)) {
                    return 0;
                }
            }
            push_dik_event(sc, false);
            break;
        }
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP: {
            int mb = (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) ? 0
                   : (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) ? 1 : 2;
            bool down = (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN);
            int mx = g_cursor_clipped ? g_win_ui_mouse_x : (int)(short)LOWORD(lp);
            int my = g_cursor_clipped ? g_win_ui_mouse_y : (int)(short)HIWORD(lp);
            for (int i = 0; i < g_mod_plugin_count; ++i) {
                if (g_mod_plugins[i].cb.on_mouse_event && g_mod_plugins[i].cb.on_mouse_event(mx, my, mb, down)) {
                    return 0;
                }
            }
            uint8_t val = down ? 0x80u : 0x00u;
            g_mouse_btns[mb] = val;
            push_dim_event((uint32_t)(12 + mb), val);
            break;
        }
        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            g_mouse_dz += delta;
            push_dim_event(8, (uint32_t)delta);
            break;
        }
        case WM_INPUT: {
            UINT dwSize = 0;
            GetRawInputData((HRAWINPUT)lp, RID_INPUT, NULL, &dwSize, sizeof(RAWINPUTHEADER));
            if (dwSize > 0 && dwSize <= 256) {
                uint8_t ribuf[256];
                if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, ribuf, &dwSize, sizeof(RAWINPUTHEADER)) == dwSize) {
                    const RAWINPUT *raw = (const RAWINPUT *)ribuf;
                    if (raw->header.dwType == RIM_TYPEMOUSE) {
                        LONG dx = raw->data.mouse.lLastX;
                        LONG dy = raw->data.mouse.lLastY;
                        if (dx != 0) { g_mouse_dx += dx; push_dim_event(0, (uint32_t)dx); }
                        if (dy != 0) { g_mouse_dy += dy; push_dim_event(4, (uint32_t)dy); }
                        if (!g_win_ui_mouse_init) {
                            g_win_ui_mouse_x = g_win_w / 2;
                            g_win_ui_mouse_y = g_win_h / 2;
                            g_win_ui_mouse_init = true;
                        }
                        g_win_ui_mouse_x += (int32_t)dx;
                        g_win_ui_mouse_y += (int32_t)dy;
                        if (g_win_ui_mouse_x < 0) g_win_ui_mouse_x = 0;
                        if (g_win_ui_mouse_y < 0) g_win_ui_mouse_y = 0;
                        if (g_win_ui_mouse_x >= g_win_w) g_win_ui_mouse_x = g_win_w - 1;
                        if (g_win_ui_mouse_y >= g_win_h) g_win_ui_mouse_y = g_win_h - 1;
                    }
                }
            }
            break;
        }
        case WM_MOUSEMOVE: {
            LONG cx = (short)LOWORD(lp), cy = (short)HIWORD(lp);
            win_to_fb_point(g_main_cpu ? g_main_cpu->cfg : NULL, &cx, &cy);
            g_last_mouse_pt.x = cx;
            g_last_mouse_pt.y = cy;
            lp = MAKELPARAM((short)cx, (short)cy);
            break;
        }
        case WM_CLOSE:
            update_cursor_clip(hwnd, false);
            if (g_main_cpu) g_main_cpu->halted = true;
            PostQuitMessage(0);
            return 0;
    }

    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) {
        LONG cx = (short)LOWORD(lp), cy = (short)HIWORD(lp);
        win_to_fb_point(g_main_cpu ? g_main_cpu->cfg : NULL, &cx, &cy);
        lp = MAKELPARAM((short)cx, (short)cy);
    }

    /* Forward safe window messages to Hitman 2's 32-bit WndProc */
    if (g_guest_wndproc_va && g_main_cpu && GetCurrentThreadId() == hm2_r32(g_main_cpu, HM2_TEB32_VA + 0x24)) {
        if (msg == WM_ACTIVATE || msg == WM_ACTIVATEAPP || msg == WM_SETFOCUS || msg == WM_KILLFOCUS ||
            msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_CHAR || msg == WM_MOUSEMOVE ||
            msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP ||
            msg == WM_SIZE || msg == WM_PAINT || msg == WM_USER) {
            uint32_t args[4] = { 0x00020001u, (uint32_t)msg, (uint32_t)wp, (uint32_t)lp };
            return (LRESULT)(int32_t)hm2_rt_invoke_stdcall_callback(g_main_cpu, g_guest_wndproc_va, 4, args);
        }
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

/* ============================================================================
 * Multi-Threading Support (KERNEL32!CreateThread & Lock-Free SoA CriticalSection Table)
 * ============================================================================ */
#define HM2_CS_CAP         4096
#define HM2_CS_MASK        (HM2_CS_CAP - 1)
#define MAX_WORKER_THREADS 48
static volatile uint32_t g_cs_va[HM2_CS_CAP];
static CRITICAL_SECTION  g_cs_host[HM2_CS_CAP];
static CRITICAL_SECTION  g_cs_table_lock;
static uint8_t           g_worker_slot_used[MAX_WORKER_THREADS];

static int alloc_worker_slot(void) {
    EnterCriticalSection(&g_cs_table_lock);
    int found = -1;
    for (int i = 0; i < MAX_WORKER_THREADS; ++i) {
        if (!g_worker_slot_used[i]) {
            g_worker_slot_used[i] = 1;
            found = i;
            break;
        }
    }
    LeaveCriticalSection(&g_cs_table_lock);
    return found;
}

static void free_worker_slot(int slot) {
    if (slot < 0 || slot >= MAX_WORKER_THREADS) return;
    EnterCriticalSection(&g_cs_table_lock);
    g_worker_slot_used[slot] = 0;
    LeaveCriticalSection(&g_cs_table_lock);
}

static inline CRITICAL_SECTION *get_or_init_cs(uint32_t guest_va) {
    if (!guest_va) guest_va = 1u;
    uint32_t s = (guest_va * 2654435761u) >> 20;
    /* Lock-free O(1) read fast-path for already-initialized critical sections */
    for (int p = 0; p < HM2_CS_CAP; ++p) {
        uint32_t idx = (s + (uint32_t)p) & HM2_CS_MASK;
        uint32_t v = g_cs_va[idx];
        if (v == guest_va) return &g_cs_host[idx];
        if (v == 0) break;
    }
    /* Slow-path: first-time registration under lock */
    EnterCriticalSection(&g_cs_table_lock);
    for (int p = 0; p < HM2_CS_CAP; ++p) {
        uint32_t idx = (s + (uint32_t)p) & HM2_CS_MASK;
        uint32_t v = g_cs_va[idx];
        if (v == guest_va) {
            LeaveCriticalSection(&g_cs_table_lock);
            return &g_cs_host[idx];
        }
        if (v == 0) {
            InitializeCriticalSection(&g_cs_host[idx]);
            MemoryBarrier();
            g_cs_va[idx] = guest_va;
            LeaveCriticalSection(&g_cs_table_lock);
            return &g_cs_host[idx];
        }
    }
    LeaveCriticalSection(&g_cs_table_lock);
    return &g_cs_host[0];
}

typedef struct ThreadStartPack {
    Hm2CpuState *parent;
    uint32_t     start_va;
    uint32_t     param32;
    int          slot;
} ThreadStartPack;

static DWORD WINAPI guest_thread_proc(LPVOID lpParam) {
    extern void hm2_rt_set_tls_cpu(Hm2CpuState *cpu);
    ThreadStartPack *pk = (ThreadStartPack *)lpParam;
    int slot = pk->slot;
    uint32_t start_va = pk->start_va;
    uint32_t param32  = pk->param32;
    Hm2CpuState *tcpu = (Hm2CpuState *)calloc(1, sizeof(Hm2CpuState));
    tcpu->mem_base  = pk->parent->mem_base;
    tcpu->cfg       = pk->parent->cfg;
    tcpu->vfs       = pk->parent->vfs;
    tcpu->i18n      = pk->parent->i18n;
    free(pk);

    hm2_rt_set_tls_cpu(tcpu);
    tcpu->thread_id = slot + 1;
    tcpu->teb32_va  = HM2_TEB32_VA + (uint32_t)(slot + 1) * 0x4000u;

    uint32_t stk_base = HM2_WORKER_STACK_BASE + (uint32_t)slot * HM2_STACK32_SIZE;
    VirtualAlloc(tcpu->mem_base + tcpu->teb32_va, 0x4000u, MEM_COMMIT, PAGE_READWRITE);
    VirtualAlloc(tcpu->mem_base + stk_base, HM2_STACK32_SIZE, MEM_COMMIT, PAGE_READWRITE);

    hm2_w32(tcpu, tcpu->teb32_va + 0x00, 0xFFFFFFFFu);
    hm2_w32(tcpu, tcpu->teb32_va + 0x04, stk_base + HM2_STACK32_SIZE);
    hm2_w32(tcpu, tcpu->teb32_va + 0x08, stk_base);
    hm2_w32(tcpu, tcpu->teb32_va + 0x18, tcpu->teb32_va);
    hm2_w32(tcpu, tcpu->teb32_va + 0x24, GetCurrentThreadId());

    tcpu->esp    = stk_base + HM2_STACK32_SIZE - 0x100u;
    tcpu->ebp    = tcpu->esp;
    tcpu->fpu_cw = 0x027Fu;

    hm2_push32(tcpu, param32);
    hm2_push32(tcpu, HM2_SENTINEL_RET_VA);
    hm2_x86_run_until_sentinel(tcpu, start_va, HM2_SENTINEL_RET_VA);

    uint32_t code = tcpu->eax;
    hm2_rt_set_tls_cpu(NULL);
    free(tcpu);
    free_worker_slot(slot);
    return code;
}

/* ============================================================================
 * 32-bit COM Proxies for DirectInput8 & DirectSound8 in the 4 GB Arena
 * ============================================================================ */
static uint32_t g_vt_dinput8   = 0;
static uint32_t g_vt_didevice8 = 0;
static uint32_t g_vt_dsound8   = 0;
static uint32_t g_vt_dsbuf     = 0;
static uint32_t g_vt_ds3db     = 0;
static uint32_t g_vt_ds3dl     = 0;
static uint32_t g_vt_dsnotify  = 0;
static uint64_t g_frames_swapped = 0;
static uint64_t g_postload_warmup = 0;
static uint64_t g_postload_frames = 0;
static LARGE_INTEGER g_postload_t0 = {0};
static LARGE_INTEGER g_postload_t1 = {0};
static LARGE_INTEGER g_postload_freq = {0};

uint64_t hm2_get_frames_swapped(void) { return g_frames_swapped; }

void hm2_get_postload_stats(uint64_t *out_frames, double *out_secs) {
    if (out_frames) *out_frames = g_postload_frames;
    if (out_secs) {
        if (g_postload_freq.QuadPart > 0 && g_postload_t1.QuadPart > g_postload_t0.QuadPart) {
            *out_secs = (double)(g_postload_t1.QuadPart - g_postload_t0.QuadPart) / (double)g_postload_freq.QuadPart;
        } else {
            *out_secs = 0.0;
        }
    }
}

static const GUID k_iid_ds3dl    = { 0x279AFA84u, 0x4981u, 0x11CEu, { 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60 } };
static const GUID k_iid_ds3db    = { 0x279AFA86u, 0x4981u, 0x11CEu, { 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60 } };
static const GUID k_iid_dsnotify = { 0xB0210783u, 0x89CDu, 0x11D0u, { 0xAF, 0x08, 0x00, 0xA0, 0xC9, 0x25, 0xCD, 0x16 } };

#ifndef DSBCAPS_MUTE3DATMAXDISTANCE
#define DSBCAPS_MUTE3DATMAXDISTANCE 0x00020000u
#endif
#ifndef DS3DMODE_NORMAL
#define DS3DMODE_NORMAL       0x00000000u
#define DS3DMODE_HEADRELATIVE 0x00000001u
#define DS3DMODE_DISABLE      0x00000002u
#endif
#ifndef DS3D_IMMEDIATE
#define DS3D_IMMEDIATE        0x00000000u
#endif

#define MAX_DS_BUFS 2048
/* Struct of Arrays (SoA) + O(1) Free-Stack Object Pool for DirectSound8 2D/3D/Stream buffers */
static LPDIRECTSOUND8           g_host_ds8           = NULL;
static IDirectSoundBuffer      *g_host_ds_primary    = NULL;
static IDirectSound3DListener  *g_host_ds3d_listener = NULL;
static uint8_t                  g_ds_in_use[MAX_DS_BUFS];
static uint8_t                  g_ds_owns_shadow[MAX_DS_BUFS];
static uint8_t                  g_ds_soft3d[MAX_DS_BUFS];
static uint8_t                  g_ds_bits[MAX_DS_BUFS];
static LONG                     g_ds_refcnt[MAX_DS_BUFS];
static LONG                     g_ds_guest_vol[MAX_DS_BUFS];
static IDirectSoundBuffer      *g_ds_host_buf[MAX_DS_BUFS];
static IDirectSound3DBuffer    *g_ds_host_3d[MAX_DS_BUFS];
static IDirectSoundNotify      *g_ds_host_notify[MAX_DS_BUFS];
static uint32_t                 g_ds_shadow_va[MAX_DS_BUFS];
static uint32_t                 g_ds_buf_bytes[MAX_DS_BUFS];
static uint32_t                 g_ds_lock_off1[MAX_DS_BUFS];
static uint32_t                 g_ds_lock_len1[MAX_DS_BUFS];
static uint32_t                 g_ds_lock_off2[MAX_DS_BUFS];
static uint32_t                 g_ds_lock_len2[MAX_DS_BUFS];
static float                    g_ds_pos_x[MAX_DS_BUFS];
static float                    g_ds_pos_y[MAX_DS_BUFS];
static float                    g_ds_pos_z[MAX_DS_BUFS];
static float                    g_ds_min_dist[MAX_DS_BUFS];
static float                    g_ds_max_dist[MAX_DS_BUFS];
static uint32_t                 g_ds_mode_3d[MAX_DS_BUFS];
static float                    g_ds_lis_pos[3]   = { 0.0f, 0.0f, 0.0f };
static float                    g_ds_lis_front[3] = { 0.0f, 0.0f, 1.0f };
static float                    g_ds_lis_top[3]   = { 0.0f, 1.0f, 0.0f };
static float                    g_ds_lis_rolloff  = 1.0f;
static float                    g_ds_lis_dfactor  = 1.0f;
static int                      g_ds_free_stack[MAX_DS_BUFS];
static int                      g_ds_free_top = 0;
static CRITICAL_SECTION         g_ds_cs;
static uint32_t                 g_com_obj_bump = HM2_COM_VTABLE_BASE + 0x10000u;

/* Optional zero-overhead audio diagnostics (enabled only when HM2_AUDIO_TRACE=1) */
static bool g_audio_trace_enabled = false;
static char g_audio_userdata_dir[HM2_MAX_PATH];
static int  g_audio_master_vol_cfg = 85;
typedef struct Hm2AudioTrace {
    volatile LONG create_total;
    volatile LONG create_3d;
    volatile LONG create_3d_soft_fallback;
    volatile LONG create_notify;
    volatile LONG create_2d;
    volatile LONG duplicate_total;
    volatile LONG duplicate_failed;
    volatile LONG notify_set_calls;
    volatile LONG notify_set_ok;
    volatile LONG notify_set_fail;
    volatile LONG play_oneshot;
    volatile LONG play_looping;
    volatile LONG stop_calls;
    volatile LONG lock_calls;
    volatile LONG unlock_calls;
    volatile LONG getpos_calls;
    volatile LONG setvol_calls;
    volatile LONG min_applied_vol_mb;
    volatile LONG max_applied_vol_mb;
    volatile LONG ds3db_setall_calls;
    volatile LONG ds3dl_setall_calls;
    volatile LONG ds3dl_commit_calls;
    volatile LONG released_slots;
} Hm2AudioTrace;
static Hm2AudioTrace g_at;

static inline LONG hm2_clamp_ds_mb(LONG v) {
    if (v < DSBVOLUME_MIN) return DSBVOLUME_MIN;
    if (v > DSBVOLUME_MAX) return DSBVOLUME_MAX;
    return v;
}

static LONG hm2_master_volume_to_mb(int vol_pct) {
    if (vol_pct <= 0) return DSBVOLUME_MIN;
    if (vol_pct >= 100) return DSBVOLUME_MAX;
    double mb = 2000.0 * log10((double)vol_pct / 100.0);
    LONG r = (LONG)(mb >= 0.0 ? (mb + 0.5) : (mb - 0.5));
    return hm2_clamp_ds_mb(r);
}

static LONG hm2_apply_master_volume(const Hm2CpuState *c, LONG guest_vol_mb, LONG extra_atten_mb) {
    int vol = (c && c->cfg) ? c->cfg->master_volume : g_audio_master_vol_cfg;
    if (vol <= 0) return DSBVOLUME_MIN;
    LONG master_mb = hm2_master_volume_to_mb(vol);
    LONG total = guest_vol_mb + master_mb + extra_atten_mb;
    return hm2_clamp_ds_mb(total);
}

static void trace_record_vol_mb(LONG applied_mb) {
    if (!g_audio_trace_enabled) return;
    EnterCriticalSection(&g_ds_cs);
    if (applied_mb < g_at.min_applied_vol_mb) g_at.min_applied_vol_mb = applied_mb;
    if (applied_mb > g_at.max_applied_vol_mb) g_at.max_applied_vol_mb = applied_mb;
    LeaveCriticalSection(&g_ds_cs);
}

static IDirectSoundBuffer *acquire_host_ds_buf(uint32_t s) {
    if (s == 0 || s >= MAX_DS_BUFS) return NULL;
    EnterCriticalSection(&g_ds_cs);
    IDirectSoundBuffer *b = g_ds_host_buf[s];
    if (b) IDirectSoundBuffer_AddRef(b);
    LeaveCriticalSection(&g_ds_cs);
    return b;
}

static IDirectSound3DBuffer *acquire_host_ds_3d(uint32_t s) {
    if (s == 0 || s >= MAX_DS_BUFS) return NULL;
    EnterCriticalSection(&g_ds_cs);
    IDirectSound3DBuffer *b = g_ds_host_3d[s];
    if (b) IDirectSound3DBuffer_AddRef(b);
    LeaveCriticalSection(&g_ds_cs);
    return b;
}

static IDirectSoundNotify *acquire_host_ds_notify(uint32_t s) {
    if (s == 0 || s >= MAX_DS_BUFS) return NULL;
    EnterCriticalSection(&g_ds_cs);
    IDirectSoundNotify *n = g_ds_host_notify[s];
    if (n) IDirectSoundNotify_AddRef(n);
    LeaveCriticalSection(&g_ds_cs);
    return n;
}

static LONG compute_soft3d_atten_mb(uint32_t s, LONG *out_pan) {
    if (out_pan) *out_pan = 0;
    if (s == 0 || s >= MAX_DS_BUFS || !g_ds_soft3d[s] || g_ds_mode_3d[s] == DS3DMODE_DISABLE) return 0;
    float dx = g_ds_pos_x[s];
    float dy = g_ds_pos_y[s];
    float dz = g_ds_pos_z[s];
    if (g_ds_mode_3d[s] == DS3DMODE_NORMAL) {
        dx -= g_ds_lis_pos[0];
        dy -= g_ds_lis_pos[1];
        dz -= g_ds_lis_pos[2];
    }
    float dist = sqrtf(dx * dx + dy * dy + dz * dz);
    float min_d = g_ds_min_dist[s] > 0.001f ? g_ds_min_dist[s] : 1.0f;
    float max_d = g_ds_max_dist[s] > min_d ? g_ds_max_dist[s] : min_d;
    if (dist >= max_d) return DSBVOLUME_MIN;

    if (out_pan && dist > 0.0001f) {
        /* Left-handed D3D right vector = cross(top, front) */
        float rx = g_ds_lis_top[1] * g_ds_lis_front[2] - g_ds_lis_top[2] * g_ds_lis_front[1];
        float ry = g_ds_lis_top[2] * g_ds_lis_front[0] - g_ds_lis_top[0] * g_ds_lis_front[2];
        float rz = g_ds_lis_top[0] * g_ds_lis_front[1] - g_ds_lis_top[1] * g_ds_lis_front[0];
        float rlen = sqrtf(rx * rx + ry * ry + rz * rz);
        if (rlen > 0.0001f) {
            float pan_proj = (dx * rx + dy * ry + dz * rz) / (dist * rlen);
            LONG pan_mb = (LONG)(pan_proj * 3000.0f);
            if (pan_mb < DSBPAN_LEFT) pan_mb = DSBPAN_LEFT;
            if (pan_mb > DSBPAN_RIGHT) pan_mb = DSBPAN_RIGHT;
            *out_pan = pan_mb;
        }
    }
    if (dist <= min_d) return 0;
    float roll = g_ds_lis_rolloff > 0.0f ? g_ds_lis_rolloff : 0.0f;
    if (roll <= 0.0f) return 0;
    float eff = min_d + (dist - min_d) * roll;
    double atten = 2000.0 * log10((double)min_d / (double)eff);
    LONG mb = (LONG)(atten >= 0.0 ? (atten + 0.5) : (atten - 0.5));
    return hm2_clamp_ds_mb(mb);
}

static void apply_slot_volume_and_3d(const Hm2CpuState *c, uint32_t s) {
    if (s == 0 || s >= MAX_DS_BUFS) return;
    IDirectSoundBuffer *hb = acquire_host_ds_buf(s);
    if (!hb) return;
    LONG pan = 0;
    LONG extra = g_ds_soft3d[s] ? compute_soft3d_atten_mb(s, &pan) : 0;
    LONG vol = hm2_apply_master_volume(c, g_ds_guest_vol[s], extra);
    IDirectSoundBuffer_SetVolume(hb, vol);
    if (g_ds_soft3d[s]) IDirectSoundBuffer_SetPan(hb, pan);
    trace_record_vol_mb(vol);
    IDirectSoundBuffer_Release(hb);
}

static void apply_all_soft3d_buffers(const Hm2CpuState *c) {
    for (uint32_t s = 1; s < MAX_DS_BUFS; ++s) {
        if (g_ds_in_use[s] && g_ds_soft3d[s]) {
            apply_slot_volume_and_3d(c, s);
        }
    }
}

static void ensure_host_ds8_ready(void) {
    if (!g_host_ds8) {
        typedef HRESULT (WINAPI *PFN_DSCreate8)(LPCGUID, LPDIRECTSOUND8 *, LPUNKNOWN);
        HMODULE hds = LoadLibraryA("dsound.dll");
        PFN_DSCreate8 pfn = hds ? (PFN_DSCreate8)(void *)GetProcAddress(hds, "DirectSoundCreate8") : NULL;
        if (pfn && SUCCEEDED(pfn(NULL, &g_host_ds8, NULL))) {
            HWND target_hw = g_game_hwnd ? g_game_hwnd : GetDesktopWindow();
            IDirectSound8_SetCooperativeLevel(g_host_ds8, target_hw, DSSCL_PRIORITY);
        }
    }
    if (g_host_ds8 && !g_host_ds_primary) {
        DSBUFFERDESC pbd;
        memset(&pbd, 0, sizeof(pbd));
        pbd.dwSize  = sizeof(pbd);
        pbd.dwFlags = DSBCAPS_PRIMARYBUFFER | DSBCAPS_CTRL3D | DSBCAPS_CTRLVOLUME;
        if (SUCCEEDED(IDirectSound8_CreateSoundBuffer(g_host_ds8, &pbd, &g_host_ds_primary, NULL)) && g_host_ds_primary) {
            IDirectSoundBuffer_QueryInterface(g_host_ds_primary, &k_iid_ds3dl, (void **)&g_host_ds3d_listener);
        }
    }
}

static void init_ds_pool(void) {
    memset(g_ds_in_use,      0, sizeof(g_ds_in_use));
    memset(g_ds_owns_shadow, 0, sizeof(g_ds_owns_shadow));
    memset(g_ds_soft3d,      0, sizeof(g_ds_soft3d));
    memset(g_ds_bits,        0, sizeof(g_ds_bits));
    memset((void *)g_ds_refcnt, 0, sizeof(g_ds_refcnt));
    memset(g_ds_guest_vol,   0, sizeof(g_ds_guest_vol));
    memset(g_ds_host_buf,    0, sizeof(g_ds_host_buf));
    memset(g_ds_host_3d,     0, sizeof(g_ds_host_3d));
    memset(g_ds_host_notify, 0, sizeof(g_ds_host_notify));
    memset(g_ds_shadow_va,   0, sizeof(g_ds_shadow_va));
    memset(g_ds_buf_bytes,   0, sizeof(g_ds_buf_bytes));
    memset(g_ds_pos_x,       0, sizeof(g_ds_pos_x));
    memset(g_ds_pos_y,       0, sizeof(g_ds_pos_y));
    memset(g_ds_pos_z,       0, sizeof(g_ds_pos_z));
    memset(g_ds_mode_3d,     0, sizeof(g_ds_mode_3d));
    for (int i = 0; i < MAX_DS_BUFS; ++i) {
        g_ds_min_dist[i] = 1.0f;
        g_ds_max_dist[i] = 1000000000.0f;
    }
    g_ds_lis_pos[0] = g_ds_lis_pos[1] = g_ds_lis_pos[2] = 0.0f;
    g_ds_lis_front[0] = 0.0f; g_ds_lis_front[1] = 0.0f; g_ds_lis_front[2] = 1.0f;
    g_ds_lis_top[0]   = 0.0f; g_ds_lis_top[1]   = 1.0f; g_ds_lis_top[2]   = 0.0f;
    g_ds_lis_rolloff  = 1.0f;
    g_ds_lis_dfactor  = 1.0f;
    g_ds_free_top = 0;
    for (int i = MAX_DS_BUFS - 1; i >= 1; --i) {
        g_ds_free_stack[g_ds_free_top++] = i;
    }
    memset((void *)&g_at, 0, sizeof(g_at));
    g_at.min_applied_vol_mb = DSBVOLUME_MAX;
    g_at.max_applied_vol_mb = DSBVOLUME_MIN;
    const char *at = getenv("HM2_AUDIO_TRACE");
    g_audio_trace_enabled = (at && at[0] == '1');
}

static int alloc_ds_slot(void) {
    extern void hm2_rt_arena_free(uint32_t);
    EnterCriticalSection(&g_ds_cs);
    int found = 0;
    if (g_ds_free_top > 0) {
        found = g_ds_free_stack[--g_ds_free_top];
    } else {
        found = MAX_DS_BUFS - 1;
        if (g_ds_host_notify[found]) { IDirectSoundNotify_Release(g_ds_host_notify[found]); g_ds_host_notify[found] = NULL; }
        if (g_ds_host_3d[found])     { IDirectSound3DBuffer_Release(g_ds_host_3d[found]);   g_ds_host_3d[found]     = NULL; }
        if (g_ds_host_buf[found])    { IDirectSoundBuffer_Release(g_ds_host_buf[found]);    g_ds_host_buf[found]    = NULL; }
        if (g_ds_owns_shadow[found] && g_ds_shadow_va[found]) {
            hm2_rt_arena_free(g_ds_shadow_va[found]);
        }
    }
    g_ds_in_use[found]      = 1;
    g_ds_owns_shadow[found] = 0;
    g_ds_soft3d[found]      = 0;
    g_ds_bits[found]        = 16;
    g_ds_refcnt[found]      = 1;
    g_ds_guest_vol[found]   = 0;
    g_ds_host_buf[found]    = NULL;
    g_ds_host_3d[found]     = NULL;
    g_ds_host_notify[found] = NULL;
    g_ds_shadow_va[found]   = 0;
    g_ds_buf_bytes[found]   = 0;
    g_ds_lock_off1[found]   = 0; g_ds_lock_len1[found] = 0;
    g_ds_lock_off2[found]   = 0; g_ds_lock_len2[found] = 0;
    g_ds_pos_x[found]       = 0.0f; g_ds_pos_y[found] = 0.0f; g_ds_pos_z[found] = 0.0f;
    g_ds_min_dist[found]    = 1.0f;
    g_ds_max_dist[found]    = 1000000000.0f;
    g_ds_mode_3d[found]     = DS3DMODE_NORMAL;
    LeaveCriticalSection(&g_ds_cs);
    return found;
}

static void release_ds_slot(uint32_t slot) {
    extern void hm2_rt_arena_free(uint32_t);
    if (slot == 0 || slot >= MAX_DS_BUFS) return;
    EnterCriticalSection(&g_ds_cs);
    if (g_ds_host_notify[slot]) { IDirectSoundNotify_Release(g_ds_host_notify[slot]); g_ds_host_notify[slot] = NULL; }
    if (g_ds_host_3d[slot])     { IDirectSound3DBuffer_Release(g_ds_host_3d[slot]);   g_ds_host_3d[slot]     = NULL; }
    if (g_ds_host_buf[slot]) {
        IDirectSoundBuffer_Stop(g_ds_host_buf[slot]);
        IDirectSoundBuffer_Release(g_ds_host_buf[slot]);
        g_ds_host_buf[slot] = NULL;
    }
    if (g_ds_owns_shadow[slot] && g_ds_shadow_va[slot]) {
        hm2_rt_arena_free(g_ds_shadow_va[slot]);
        g_ds_shadow_va[slot]   = 0;
        g_ds_owns_shadow[slot] = 0;
    }
    g_ds_soft3d[slot]    = 0;
    g_ds_guest_vol[slot] = 0;
    if (g_ds_in_use[slot]) {
        g_ds_in_use[slot] = 0;
        if (g_ds_free_top < MAX_DS_BUFS) {
            g_ds_free_stack[g_ds_free_top++] = (int)slot;
        }
        if (g_audio_trace_enabled) InterlockedIncrement(&g_at.released_slots);
    }
    LeaveCriticalSection(&g_ds_cs);
}

static uint32_t build_com_vtable(Hm2CpuState *cpu, uint32_t vt_va, const char *prefix, int method_count) {
    for (int m = 0; m < method_count; ++m) {
        char tname[64];
        snprintf(tname, sizeof(tname), "COM!%s_%d", prefix, m);
        uint32_t tva = hm2_rt_register_thunk(tname);
        hm2_w32(cpu, vt_va + (uint32_t)m * 4u, tva);
    }
    return vt_va;
}

static uint32_t create_com_obj(Hm2CpuState *cpu, uint32_t vt_va, uint32_t tag, uint32_t extra) {
    /* Allocate COM proxies in isolated Arena pool (0x6E010000+) so guest HeapFree can NEVER corrupt them! */
    EnterCriticalSection(&g_ds_cs);
    uint32_t obj = g_com_obj_bump;
    g_com_obj_bump += 32u;
    if (g_com_obj_bump >= HM2_COM_VTABLE_BASE + 0x00F00000u) {
        /* Keep first 64 KB (0x6E010000..0x6E01FFFF) untouched for permanent DI8/DS8 singletons */
        g_com_obj_bump = HM2_COM_VTABLE_BASE + 0x20000u;
    }
    LeaveCriticalSection(&g_ds_cs);
    hm2_w32(cpu, obj + 0,  vt_va);
    hm2_w32(cpu, obj + 4,  1u);    /* refcount */
    hm2_w32(cpu, obj + 8,  tag);   /* 1=kbd, 2=mouse, or ds_buf slot */
    hm2_w32(cpu, obj + 12, extra);
    return obj;
}

static void handle_com_thunk(Hm2CpuState *c, const char *sub) {
    uint32_t self = arg32(c, 0);
    uint32_t tag  = self ? hm2_r32(c, self + 8) : 0;

    if (strncmp(sub, "DI8_", 4) == 0) {
        int m = atoi(sub + 4);
        switch (m) {
            case 0: /* QueryInterface(this, riid, ppv) */
                if (arg32(c, 2)) hm2_w32(c, arg32(c, 2), self);
                stdcall_ret(c, 3, 0); return;
            case 1: stdcall_ret(c, 1, 2); return;
            case 2: stdcall_ret(c, 1, 0); return;
            case 3: { /* CreateDevice(this, rguid, lplpDevice, pUnkOuter) */
                uint32_t rguid = arg32(c, 1);
                uint32_t ppdev = arg32(c, 2);
                uint32_t d0 = rguid ? hm2_r32(c, rguid) : 0;
                /* GUID_SysMouse starts with 0x6F1D2B60, GUID_SysKeyboard with 0x6F1D2B61 */
                uint32_t dev_kind = (d0 == 0x6F1D2B60u) ? 2u : 1u;
                uint32_t dev_obj = create_com_obj(c, g_vt_didevice8, dev_kind, 0);
                if (ppdev) hm2_w32(c, ppdev, dev_obj);
                stdcall_ret(c, 4, 0);
                return;
            }
            case 4: { /* EnumDevices(this, dwDevType, lpCallback, pvRef, dwFlags) */
                uint32_t dtype = arg32(c, 1);
                uint32_t cb_va = arg32(c, 2);
                uint32_t pvref = arg32(c, 3);
                if (cb_va) {
                    uint32_t inst = hm2_rt_arena_alloc(c, 600);
                    /* 1. Enumerate Keyboard (DI8DEVCLASS_ALL=0, DI8DEVCLASS_KEYBOARD=3, DI8DEVTYPE_KEYBOARD=0x13) */
                    if (dtype == 0 || dtype == 3 || (dtype & 0xFFu) == 0x13u) {
                        memset(c->mem_base + inst, 0, 580);
                        hm2_w32(c, inst + 0, 580u);
                        static const uint8_t guid_kbd[16] = { 0x61,0x2B,0x1D,0x6F, 0xA0,0xD5, 0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00 };
                        memcpy(c->mem_base + inst + 4,  guid_kbd, 16);
                        memcpy(c->mem_base + inst + 20, guid_kbd, 16);
                        hm2_w32(c, inst + 36, 0x00000413u);
                        memcpy(c->mem_base + inst + 40,  "Keyboard", 9);
                        memcpy(c->mem_base + inst + 300, "Keyboard", 9);
                        uint32_t args[2] = { inst, pvref };
                        hm2_rt_invoke_stdcall_callback(c, cb_va, 2, args);
                    }
                    /* 2. Enumerate Mouse (DI8DEVCLASS_ALL=0, DI8DEVCLASS_POINTER=2, DI8DEVTYPE_MOUSE=0x12) */
                    if (dtype == 0 || dtype == 2 || (dtype & 0xFFu) == 0x12u) {
                        memset(c->mem_base + inst, 0, 580);
                        hm2_w32(c, inst + 0, 580u);
                        static const uint8_t guid_mse[16] = { 0x60,0x2B,0x1D,0x6F, 0xA0,0xD5, 0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00 };
                        memcpy(c->mem_base + inst + 4,  guid_mse, 16);
                        memcpy(c->mem_base + inst + 20, guid_mse, 16);
                        hm2_w32(c, inst + 36, 0x00000112u);
                        memcpy(c->mem_base + inst + 40,  "Mouse", 6);
                        memcpy(c->mem_base + inst + 300, "Mouse", 6);
                        uint32_t args[2] = { inst, pvref };
                        hm2_rt_invoke_stdcall_callback(c, cb_va, 2, args);
                    }
                }
                stdcall_ret(c, 5, 0); return;
            }
            case 7: stdcall_ret(c, 3, 0); return; /* Initialize */
            default: {
                static const int argc_di8[11] = { 3,1,1, 4,5,2,3,3,4,6,5 };
                stdcall_ret(c, (m >= 0 && m < 11) ? argc_di8[m] : 1, 0);
                return;
            }
        }
    }

    if (strncmp(sub, "DIDev_", 6) == 0) {
        int m = atoi(sub + 6);
        switch (m) {
            case 0: if (arg32(c, 2)) hm2_w32(c, arg32(c, 2), self); stdcall_ret(c, 3, 0); return;
            case 1: stdcall_ret(c, 1, 2); return;
            case 2: stdcall_ret(c, 1, 0); return;
            case 3: { /* GetCapabilities(this, lpDIDevCaps) */
                uint32_t caps = arg32(c, 1);
                if (caps) {
                    uint32_t csz = hm2_r32(c, caps);
                    if (csz < 24 || csz > 64) csz = 44;
                    memset(c->mem_base + caps, 0, csz);
                    hm2_w32(c, caps + 0,  csz);
                    hm2_w32(c, caps + 4,  1u /* DIDC_ATTACHED */);
                    hm2_w32(c, caps + 8,  (tag == 2) ? 0x00000112u : 0x00000413u);
                    hm2_w32(c, caps + 12, (tag == 2) ? 3u : 0u);   /* dwAxes */
                    hm2_w32(c, caps + 16, (tag == 2) ? 5u : 128u); /* dwButtons */
                }
                stdcall_ret(c, 2, 0); return;
            }
            case 4: { /* EnumObjects(this, lpCallback, pvRef, dwFlags) */
                uint32_t cb_va = arg32(c, 1);
                uint32_t pvref = arg32(c, 2);
                if (cb_va) {
                    uint32_t inst = hm2_rt_arena_alloc(c, 336);
                    if (tag == 1) { /* Keyboard: enumerate DIK keys 0x01..0xED */
                        static const uint8_t guid_key[16] = { 0x20,0x82,0x72,0x55, 0x3C,0xD3, 0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00 };
                        for (uint32_t dik = 1; dik <= 0xEDu; ++dik) {
                            char kname[64] = {0};
                            LONG lparam = (LONG)((dik & 0x7Fu) << 16) | ((dik & 0x80u) ? (1 << 24) : 0);
                            if (GetKeyNameTextA(lparam, kname, sizeof(kname) - 1) <= 0) continue;
                            memset(c->mem_base + inst, 0, 320);
                            hm2_w32(c, inst + 0,  320u);
                            memcpy(c->mem_base + inst + 4, guid_key, 16);
                            hm2_w32(c, inst + 20, dik);
                            hm2_w32(c, inst + 24, (dik << 8) | 0x04u /* DIDFT_PSHBUTTON */);
                            memcpy(c->mem_base + inst + 32, kname, strlen(kname) + 1);
                            uint32_t args[2] = { inst, pvref };
                            if (hm2_rt_invoke_stdcall_callback(c, cb_va, 2, args) == 0) break;
                        }
                    } else if (tag == 2) { /* Mouse: X/Y/Z relative axes + 5 buttons */
                        static const uint8_t guid_axes[3][16] = {
                            { 0xE0,0x02,0x6D,0xA3, 0x3C,0xD3, 0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00 },
                            { 0xE1,0x02,0x6D,0xA3, 0x3C,0xD3, 0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00 },
                            { 0xE2,0x02,0x6D,0xA3, 0x3C,0xD3, 0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00 }
                        };
                        static const char *ax_names[3] = { "X-axis", "Y-axis", "Wheel" };
                        for (uint32_t a = 0; a < 3; ++a) {
                            memset(c->mem_base + inst, 0, 320);
                            hm2_w32(c, inst + 0,  320u);
                            memcpy(c->mem_base + inst + 4, guid_axes[a], 16);
                            hm2_w32(c, inst + 20, a * 4u);
                            hm2_w32(c, inst + 24, (a << 8) | 0x01u /* DIDFT_RELAXIS */);
                            memcpy(c->mem_base + inst + 32, ax_names[a], strlen(ax_names[a]) + 1);
                            uint32_t args[2] = { inst, pvref };
                            if (hm2_rt_invoke_stdcall_callback(c, cb_va, 2, args) == 0) break;
                        }
                        static const uint8_t guid_btn[16] = { 0xF0,0x02,0x6D,0xA3, 0x3C,0xD3, 0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00 };
                        for (uint32_t b = 0; b < 5; ++b) {
                            char bname[32];
                            snprintf(bname, sizeof(bname), "Button %u", b);
                            memset(c->mem_base + inst, 0, 320);
                            hm2_w32(c, inst + 0,  320u);
                            memcpy(c->mem_base + inst + 4, guid_btn, 16);
                            hm2_w32(c, inst + 20, 12u + b);
                            hm2_w32(c, inst + 24, ((b + 3u) << 8) | 0x04u /* DIDFT_PSHBUTTON */);
                            memcpy(c->mem_base + inst + 32, bname, strlen(bname) + 1);
                            uint32_t args[2] = { inst, pvref };
                            if (hm2_rt_invoke_stdcall_callback(c, cb_va, 2, args) == 0) break;
                        }
                    }
                }
                stdcall_ret(c, 4, 0); return;
            }
            case 5: stdcall_ret(c, 3, 0); return; /* GetProperty */
            case 6: stdcall_ret(c, 3, 0); return; /* SetProperty */
            case 7: stdcall_ret(c, 1, 0); return; /* Acquire */
            case 8: stdcall_ret(c, 1, 0); return; /* Unacquire */
            case 9: { /* GetDeviceState(this, cbData, lpvData) */
                /* Poll Xbox / PlayStation / Generic gamepad (throttled inside) */
                {
                    static LARGE_INTEGER s_gp_freq = {0};
                    static LARGE_INTEGER s_gp_last = {0};
                    LARGE_INTEGER now;
                    if (s_gp_freq.QuadPart == 0) QueryPerformanceFrequency(&s_gp_freq);
                    QueryPerformanceCounter(&now);
                    double diff = (s_gp_last.QuadPart != 0 && s_gp_freq.QuadPart > 0)
                        ? (double)(now.QuadPart - s_gp_last.QuadPart) / (double)s_gp_freq.QuadPart
                        : (1.0 / 60.0);
                    if (diff >= 0.004) {
                        s_gp_last = now;
                        extern void hm2_win32_gp_poll_now(float dt);
                        hm2_win32_gp_poll_now((float)diff);
                    }
                }
                uint32_t cb  = arg32(c, 1);
                uint32_t ptr = arg32(c, 2);
                if (ptr && cb > 0) {
                    memset(c->mem_base + ptr, 0, cb);
                    if (tag == 1) { /* Keyboard (256 DIK bytes) */
                        uint32_t n = cb < 256 ? cb : 256;
                        memcpy(c->mem_base + ptr, g_dik_state, n);
                        if (g_mod_plugin_count > 0) {
                            for (uint32_t k = 0; k < n; ++k) {
                                if (c->mem_base[ptr + k] && mods_should_suppress_dik((uint8_t)k)) {
                                    c->mem_base[ptr + k] = 0;
                                }
                            }
                        }
                    } else if (tag == 2 && cb >= 16) { /* Mouse: DIMOUSESTATE / DIMOUSESTATE2 */
                        hm2_w32(c, ptr + 0, (uint32_t)g_mouse_dx);
                        hm2_w32(c, ptr + 4, (uint32_t)g_mouse_dy);
                        hm2_w32(c, ptr + 8, (uint32_t)g_mouse_dz);
                        g_mouse_dx = g_mouse_dy = g_mouse_dz = 0;
                        uint32_t nbtn = (cb >= 20) ? 8u : 4u;
                        memcpy(c->mem_base + ptr + 12, g_mouse_btns, nbtn);
                    }
                }
                stdcall_ret(c, 3, 0);
                return;
            }
            case 10: { /* GetDeviceData(this, cbObjectData, rgdod, pdwInOut, dwFlags) */
                uint32_t stride   = arg32(c, 1);
                uint32_t rgdod    = arg32(c, 2);
                uint32_t pdwInOut = arg32(c, 3);
                uint32_t flags    = arg32(c, 4);
                if (stride < 16) stride = 16;
                uint32_t max_items = pdwInOut ? hm2_r32(c, pdwInOut) : 0;
                uint32_t written = 0;
                bool peek = (flags & 1u) != 0; /* DIGDD_PEEK */

                if (tag == 1) {
                    int h = g_dik_head;
                    while (h != g_dik_tail && written < max_items) {
                        if (g_mod_plugin_count > 0 && mods_should_suppress_dik((uint8_t)g_dik_queue[h].ofs)) {
                            h = (h + 1) % DI_QUEUE_CAP;
                            continue;
                        }
                        if (rgdod) {
                            uint32_t dst = rgdod + written * stride;
                            memset(c->mem_base + dst, 0, stride);
                            hm2_w32(c, dst + 0,  g_dik_queue[h].ofs);
                            hm2_w32(c, dst + 4,  g_dik_queue[h].data);
                            hm2_w32(c, dst + 8,  g_dik_queue[h].ts);
                            hm2_w32(c, dst + 12, g_dik_queue[h].seq);
                        }
                        h = (h + 1) % DI_QUEUE_CAP;
                        written++;
                    }
                    if (!peek) g_dik_head = h;
                } else {
                    int h = g_dim_head;
                    while (h != g_dim_tail && written < max_items) {
                        if (rgdod) {
                            uint32_t dst = rgdod + written * stride;
                            memset(c->mem_base + dst, 0, stride);
                            hm2_w32(c, dst + 0,  g_dim_queue[h].ofs);
                            hm2_w32(c, dst + 4,  g_dim_queue[h].data);
                            hm2_w32(c, dst + 8,  g_dim_queue[h].ts);
                            hm2_w32(c, dst + 12, g_dim_queue[h].seq);
                        }
                        h = (h + 1) % DI_QUEUE_CAP;
                        written++;
                    }
                    if (!peek) g_dim_head = h;
                }
                if (pdwInOut) hm2_w32(c, pdwInOut, written);
                stdcall_ret(c, 5, 0);
                return;
            }
            case 11: stdcall_ret(c, 2, 0); return; /* SetDataFormat */
            case 12: stdcall_ret(c, 2, 0); return; /* SetEventNotification */
            case 13: stdcall_ret(c, 3, 0); return; /* SetCooperativeLevel */
            default: {
                static const int argc_didev[32] = { 3,1,1, 2,4,3,3,1,1,3,5,2,2,3, 4,2,3,4,5,4,3,2,2,4,2,1,5,5,5,4,4,2 };
                stdcall_ret(c, (m >= 0 && m < 32) ? argc_didev[m] : 1, 0);
                return;
            }
        }
    }

    if (strncmp(sub, "DS8_", 4) == 0) {
        int m = atoi(sub + 4);
        switch (m) {
            case 0: if (arg32(c, 2)) hm2_w32(c, arg32(c, 2), self); stdcall_ret(c, 3, 0); return;
            case 1: stdcall_ret(c, 1, 2); return;
            case 2: stdcall_ret(c, 1, 0); return;
            case 3: { /* CreateSoundBuffer(this, pcDSBufferDesc, ppDSBuffer, pUnkOuter) */
                uint32_t desc32 = arg32(c, 1);
                uint32_t ppbuf  = arg32(c, 2);
                uint32_t flags  = desc32 ? hm2_r32(c, desc32 + 4) : 0;
                uint32_t bbytes = desc32 ? hm2_r32(c, desc32 + 8) : 0;
                uint32_t wfx32  = desc32 ? hm2_r32(c, desc32 + 16) : 0;
                if (bbytes == 0) bbytes = 32768u;

                ensure_host_ds8_ready();
                int slot = alloc_ds_slot();
                g_ds_buf_bytes[slot]   = bbytes;
                g_ds_shadow_va[slot]   = hm2_rt_arena_alloc(c, bbytes + 64);
                g_ds_owns_shadow[slot] = 1;
                g_ds_guest_vol[slot]   = 0;
                if (g_audio_trace_enabled) InterlockedIncrement(&g_at.create_total);

                if (g_host_ds8 && !(flags & DSBCAPS_PRIMARYBUFFER) && wfx32 != 0) {
                    WAVEFORMATEX wfx;
                    memset(&wfx, 0, sizeof(wfx));
                    memcpy(&wfx, c->mem_base + wfx32, 16);
                    wfx.cbSize = 0;
                    g_ds_bits[slot] = (uint8_t)wfx.wBitsPerSample;

                    DWORD hflags = DSBCAPS_CTRLVOLUME | DSBCAPS_CTRLFREQUENCY | DSBCAPS_GLOBALFOCUS | DSBCAPS_GETCURRENTPOSITION2 | DSBCAPS_LOCSOFTWARE;
                    if (flags & DSBCAPS_CTRLPOSITIONNOTIFY) hflags |= DSBCAPS_CTRLPOSITIONNOTIFY;
                    if (flags & DSBCAPS_CTRL3D)             hflags |= DSBCAPS_CTRL3D | DSBCAPS_MUTE3DATMAXDISTANCE;
                    else                                    hflags |= DSBCAPS_CTRLPAN;

                    DSBUFFERDESC hd;
                    memset(&hd, 0, sizeof(hd));
                    hd.dwSize        = sizeof(hd);
                    hd.dwFlags       = hflags;
                    hd.dwBufferBytes = bbytes;
                    hd.lpwfxFormat   = &wfx;

                    HRESULT hr = IDirectSound8_CreateSoundBuffer(g_host_ds8, &hd, &g_ds_host_buf[slot], NULL);
                    bool used_soft3d = false;
                    if (FAILED(hr) && (hflags & DSBCAPS_CTRL3D)) {
                        /* Fallback for stereo buffers marked CTRL3D: emulate 3D distance/pan attenuation with CTRLPAN */
                        hd.dwFlags = (hflags & ~(DSBCAPS_CTRL3D | DSBCAPS_MUTE3DATMAXDISTANCE)) | DSBCAPS_CTRLPAN;
                        hr = IDirectSound8_CreateSoundBuffer(g_host_ds8, &hd, &g_ds_host_buf[slot], NULL);
                        if (SUCCEEDED(hr)) used_soft3d = true;
                    }
                    if (SUCCEEDED(hr) && g_ds_host_buf[slot]) {
                        g_ds_soft3d[slot] = used_soft3d ? 1 : 0;
                        /* Zero-fill host circular buffer on creation so unstreamed tail bytes are pure silence */
                        void *hp1 = NULL, *hp2 = NULL;
                        DWORD hl1 = 0, hl2 = 0;
                        if (SUCCEEDED(IDirectSoundBuffer_Lock(g_ds_host_buf[slot], 0, bbytes, &hp1, &hl1, &hp2, &hl2, DSBLOCK_ENTIREBUFFER))) {
                            int sil = (wfx.wBitsPerSample == 8) ? 0x80 : 0x00;
                            if (hp1 && hl1) memset(hp1, sil, hl1);
                            if (hp2 && hl2) memset(hp2, sil, hl2);
                            IDirectSoundBuffer_Unlock(g_ds_host_buf[slot], hp1, hl1, hp2, hl2);
                        }
                        if (hd.dwFlags & DSBCAPS_CTRL3D) {
                            IDirectSoundBuffer_QueryInterface(g_ds_host_buf[slot], &k_iid_ds3db, (void **)&g_ds_host_3d[slot]);
                        }
                        if (hd.dwFlags & DSBCAPS_CTRLPOSITIONNOTIFY) {
                            IDirectSoundBuffer_QueryInterface(g_ds_host_buf[slot], &k_iid_dsnotify, (void **)&g_ds_host_notify[slot]);
                        }
                        /* Sync Launcher master_volume immediately on creation */
                        LONG init_vol = hm2_apply_master_volume(c, 0, 0);
                        IDirectSoundBuffer_SetVolume(g_ds_host_buf[slot], init_vol);
                        trace_record_vol_mb(init_vol);
                        if (g_audio_trace_enabled) {
                            if (used_soft3d) InterlockedIncrement(&g_at.create_3d_soft_fallback);
                            else if (hd.dwFlags & DSBCAPS_CTRL3D) InterlockedIncrement(&g_at.create_3d);
                            else InterlockedIncrement(&g_at.create_2d);
                            if (hd.dwFlags & DSBCAPS_CTRLPOSITIONNOTIFY) InterlockedIncrement(&g_at.create_notify);
                        }
                    }
                }

                uint32_t bobj = create_com_obj(c, g_vt_dsbuf, (uint32_t)slot, flags);
                if (ppbuf) hm2_w32(c, ppbuf, bobj);
                stdcall_ret(c, 4, 0);
                return;
            }
            case 4: { /* GetCaps(this, pDSCaps) */
                uint32_t caps = arg32(c, 1);
                if (caps) {
                    DSCAPS hc;
                    memset(&hc, 0, sizeof(hc));
                    hc.dwSize = sizeof(hc);
                    if (g_host_ds8 && SUCCEEDED(IDirectSound8_GetCaps(g_host_ds8, &hc))) {
                        uint32_t gsz = hm2_r32(c, caps);
                        if (gsz < 20 || gsz > 96) gsz = 96;
                        memcpy(c->mem_base + caps, &hc, gsz);
                        hm2_w32(c, caps, gsz);
                    } else {
                        memset(c->mem_base + caps, 0, 96);
                        hm2_w32(c, caps, 96);
                    }
                }
                stdcall_ret(c, 2, 0);
                return;
            }
            case 5: { /* DuplicateSoundBuffer(this, pOriginal, ppDuplicate) */
                uint32_t orig  = arg32(c, 1);
                uint32_t ppdup = arg32(c, 2);
                uint32_t oslot = orig ? hm2_r32(c, orig + 8) : 0;
                int nslot = alloc_ds_slot();
                if (g_audio_trace_enabled) InterlockedIncrement(&g_at.duplicate_total);
                bool dup_ok = false;
                if (oslot > 0 && oslot < MAX_DS_BUFS) {
                    uint32_t obytes = g_ds_buf_bytes[oslot];
                    uint32_t osh    = g_ds_shadow_va[oslot];
                    if (obytes == 0) obytes = 32768u;
                    g_ds_buf_bytes[nslot]   = obytes;
                    g_ds_shadow_va[nslot]   = hm2_rt_arena_alloc(c, obytes + 64);
                    g_ds_owns_shadow[nslot] = 1;
                    if (osh && g_ds_shadow_va[nslot]) {
                        memcpy(c->mem_base + g_ds_shadow_va[nslot], c->mem_base + osh, obytes);
                    }
                    g_ds_bits[nslot]      = g_ds_bits[oslot];
                    g_ds_guest_vol[nslot] = g_ds_guest_vol[oslot];
                    g_ds_soft3d[nslot]    = g_ds_soft3d[oslot];
                    g_ds_pos_x[nslot]     = g_ds_pos_x[oslot];
                    g_ds_pos_y[nslot]     = g_ds_pos_y[oslot];
                    g_ds_pos_z[nslot]     = g_ds_pos_z[oslot];
                    g_ds_min_dist[nslot]  = g_ds_min_dist[oslot];
                    g_ds_max_dist[nslot]  = g_ds_max_dist[oslot];
                    g_ds_mode_3d[nslot]   = g_ds_mode_3d[oslot];

                    IDirectSoundBuffer *ob = acquire_host_ds_buf(oslot);
                    if (g_host_ds8 && ob) {
                        HRESULT hr = IDirectSound8_DuplicateSoundBuffer(g_host_ds8, ob, &g_ds_host_buf[nslot]);
                        IDirectSoundBuffer_Release(ob);
                        if (SUCCEEDED(hr) && g_ds_host_buf[nslot]) {
                            dup_ok = true;
                            if (!g_ds_soft3d[nslot]) {
                                IDirectSoundBuffer_QueryInterface(g_ds_host_buf[nslot], &k_iid_ds3db, (void **)&g_ds_host_3d[nslot]);
                            }
                            apply_slot_volume_and_3d(c, (uint32_t)nslot);
                        }
                    } else if (ob) {
                        IDirectSoundBuffer_Release(ob);
                    }
                }
                if (!dup_ok && g_audio_trace_enabled) InterlockedIncrement(&g_at.duplicate_failed);
                uint32_t dobj = create_com_obj(c, g_vt_dsbuf, (uint32_t)nslot, 0);
                if (ppdup) hm2_w32(c, ppdup, dobj);
                stdcall_ret(c, 3, 0);
                return;
            }
            case 6: stdcall_ret(c, 3, 0); return; /* SetCooperativeLevel */
            case 7: stdcall_ret(c, 1, 0); return; /* Compact */
            case 8: if (arg32(c, 1)) hm2_w32(c, arg32(c, 1), 0x4u /* DSSPEAKER_STEREO */); stdcall_ret(c, 2, 0); return;
            case 9: stdcall_ret(c, 2, 0); return; /* SetSpeakerConfig */
            case 10: stdcall_ret(c, 2, 0); return; /* Initialize */
            case 11: if (arg32(c, 1)) hm2_w32(c, arg32(c, 1), 0); stdcall_ret(c, 2, 0); return; /* VerifyCertification */
            default: stdcall_ret(c, 1, 0); return;
        }
    }

    if (strncmp(sub, "DSB_", 4) == 0) {
        int m = atoi(sub + 4);
        uint32_t s = (tag > 0 && tag < MAX_DS_BUFS) ? tag : 0u;
        switch (m) {
            case 0: { /* QueryInterface (IDirectSoundBuffer8 / IDirectSound3DBuffer / IDirectSound3DListener / IDirectSoundNotify) */
                uint32_t riid = arg32(c, 1);
                uint32_t ppv  = arg32(c, 2);
                uint32_t d0   = riid ? hm2_r32(c, riid) : 0;
                if (d0 == 0x279AFA85u || d0 == 0x6825A449u || d0 == 0x00000000u) {
                    if (s) InterlockedIncrement(&g_ds_refcnt[s]);
                    if (ppv) hm2_w32(c, ppv, self);
                    stdcall_ret(c, 3, 0);
                    return;
                }
                if (d0 == 0x279AFA84u) { /* IID_IDirectSound3DListener */
                    ensure_host_ds8_ready();
                    if (s) InterlockedIncrement(&g_ds_refcnt[s]);
                    uint32_t sub_obj = create_com_obj(c, g_vt_ds3dl, tag, 0);
                    if (ppv) hm2_w32(c, ppv, sub_obj);
                    stdcall_ret(c, 3, 0);
                    return;
                }
                if (d0 == 0x279AFA86u) { /* IID_IDirectSound3DBuffer */
                    EnterCriticalSection(&g_ds_cs);
                    if (s && g_ds_host_buf[s] && !g_ds_host_3d[s] && !g_ds_soft3d[s]) {
                        IDirectSoundBuffer_QueryInterface(g_ds_host_buf[s], &k_iid_ds3db, (void **)&g_ds_host_3d[s]);
                    }
                    LeaveCriticalSection(&g_ds_cs);
                    if (s) InterlockedIncrement(&g_ds_refcnt[s]);
                    uint32_t sub_obj = create_com_obj(c, g_vt_ds3db, tag, 0);
                    if (ppv) hm2_w32(c, ppv, sub_obj);
                    stdcall_ret(c, 3, 0);
                    return;
                }
                if (d0 == 0xB0210783u) { /* IID_IDirectSoundNotify — critical for stopping guard speech streams! */
                    EnterCriticalSection(&g_ds_cs);
                    if (s && g_ds_host_buf[s] && !g_ds_host_notify[s]) {
                        IDirectSoundBuffer_QueryInterface(g_ds_host_buf[s], &k_iid_dsnotify, (void **)&g_ds_host_notify[s]);
                    }
                    LeaveCriticalSection(&g_ds_cs);
                    if (s) InterlockedIncrement(&g_ds_refcnt[s]);
                    uint32_t sub_obj = create_com_obj(c, g_vt_dsnotify, tag, 0);
                    if (ppv) hm2_w32(c, ppv, sub_obj);
                    stdcall_ret(c, 3, 0);
                    return;
                }
                if (ppv) hm2_w32(c, ppv, 0);
                stdcall_ret(c, 3, 0x80004002u);
                return;
            }
            case 1: {
                LONG rc = s ? InterlockedIncrement(&g_ds_refcnt[s]) : 1;
                stdcall_ret(c, 1, (uint32_t)rc);
                return;
            }
            case 2: {
                LONG rc = s ? InterlockedDecrement(&g_ds_refcnt[s]) : 0;
                if (s && rc <= 0) release_ds_slot(s);
                stdcall_ret(c, 1, (rc > 0) ? (uint32_t)rc : 0u);
                return;
            }
            case 3: { /* GetCaps */
                uint32_t pcaps = arg32(c, 1);
                if (pcaps) {
                    DSBCAPS bc;
                    memset(&bc, 0, sizeof(bc));
                    bc.dwSize = sizeof(bc);
                    IDirectSoundBuffer *hb = acquire_host_ds_buf(s);
                    if (hb && SUCCEEDED(IDirectSoundBuffer_GetCaps(hb, &bc))) {
                        uint32_t gsz = hm2_r32(c, pcaps);
                        if (gsz < 16 || gsz > sizeof(DSBCAPS)) gsz = sizeof(DSBCAPS);
                        memcpy(c->mem_base + pcaps, &bc, gsz);
                        hm2_w32(c, pcaps, gsz);
                    } else {
                        hm2_w32(c, pcaps + 8, g_ds_buf_bytes[s]);
                    }
                    if (hb) IDirectSoundBuffer_Release(hb);
                }
                stdcall_ret(c, 2, 0); return;
            }
            case 4: { /* GetCurrentPosition(this, pdwPlay, pdwWrite) */
                if (g_audio_trace_enabled) InterlockedIncrement(&g_at.getpos_calls);
                uint32_t pplay = arg32(c, 1), pwrite = arg32(c, 2);
                DWORD hp = 0, hw = 0;
                IDirectSoundBuffer *hb = acquire_host_ds_buf(s);
                if (hb && SUCCEEDED(IDirectSoundBuffer_GetCurrentPosition(hb, &hp, &hw))) {
                    if (pplay)  hm2_w32(c, pplay,  hp);
                    if (pwrite) hm2_w32(c, pwrite, hw);
                } else {
                    uint32_t bsz = g_ds_buf_bytes[s];
                    uint32_t cur = (bsz > 0) ? ((uint32_t)(GetTickCount64() * 88ULL) % bsz) : 0;
                    if (pplay)  hm2_w32(c, pplay,  cur);
                    if (pwrite) hm2_w32(c, pwrite, (cur + 4096u) % (bsz ? bsz : 1u));
                }
                if (hb) IDirectSoundBuffer_Release(hb);
                stdcall_ret(c, 3, 0);
                return;
            }
            case 5: { /* GetFormat */
                uint32_t pwfx = arg32(c, 1), sz = arg32(c, 2), pwritten = arg32(c, 3);
                IDirectSoundBuffer *hb = acquire_host_ds_buf(s);
                DWORD wr = 0;
                HRESULT hr = (hb) ? IDirectSoundBuffer_GetFormat(hb, pwfx ? (LPWAVEFORMATEX)(c->mem_base + pwfx) : NULL, sz, pwritten ? &wr : NULL) : E_FAIL;
                if (hb) IDirectSoundBuffer_Release(hb);
                if (pwritten) hm2_w32(c, pwritten, wr);
                stdcall_ret(c, 4, SUCCEEDED(hr) ? 0u : (uint32_t)hr); return;
            }
            case 6: { /* GetVolume: return unscaled guest volume to avoid double attenuation */
                LONG vol = s ? g_ds_guest_vol[s] : 0;
                if (arg32(c, 1)) hm2_w32(c, arg32(c, 1), (uint32_t)vol);
                stdcall_ret(c, 2, 0); return;
            }
            case 7: {
                LONG pan = 0;
                IDirectSoundBuffer *hb = acquire_host_ds_buf(s);
                if (hb) { IDirectSoundBuffer_GetPan(hb, &pan); IDirectSoundBuffer_Release(hb); }
                if (arg32(c, 1)) hm2_w32(c, arg32(c, 1), (uint32_t)pan);
                stdcall_ret(c, 2, 0); return;
            }
            case 8: {
                DWORD fq = 44100;
                IDirectSoundBuffer *hb = acquire_host_ds_buf(s);
                if (hb) { IDirectSoundBuffer_GetFrequency(hb, &fq); IDirectSoundBuffer_Release(hb); }
                if (arg32(c, 1)) hm2_w32(c, arg32(c, 1), fq);
                stdcall_ret(c, 2, 0); return;
            }
            case 9: { /* GetStatus */
                DWORD st = 0;
                IDirectSoundBuffer *hb = acquire_host_ds_buf(s);
                if (hb) { IDirectSoundBuffer_GetStatus(hb, &st); IDirectSoundBuffer_Release(hb); }
                if (arg32(c, 1)) hm2_w32(c, arg32(c, 1), st);
                stdcall_ret(c, 2, 0);
                return;
            }
            case 10: stdcall_ret(c, 3, 0); return; /* Initialize */
            case 11: { /* Lock(this, dwOffset, dwBytes, ppv1, pdw1, ppv2, pdw2, dwFlags) */
                if (g_audio_trace_enabled) InterlockedIncrement(&g_at.lock_calls);
                uint32_t off   = arg32(c, 1);
                uint32_t bytes = arg32(c, 2);
                uint32_t ppv1  = arg32(c, 3), pdw1 = arg32(c, 4);
                uint32_t ppv2  = arg32(c, 5), pdw2 = arg32(c, 6);
                uint32_t flg   = arg32(c, 7);
                if (g_ds_buf_bytes[s] == 0) g_ds_buf_bytes[s] = 32768u;
                uint32_t bsz = g_ds_buf_bytes[s];
                if (flg & DSBLOCK_FROMWRITECURSOR) {
                    DWORD hp = 0, hw = 0;
                    IDirectSoundBuffer *hb = acquire_host_ds_buf(s);
                    if (hb && SUCCEEDED(IDirectSoundBuffer_GetCurrentPosition(hb, &hp, &hw))) {
                        off = hw;
                    }
                    if (hb) IDirectSoundBuffer_Release(hb);
                }
                if (flg & DSBLOCK_ENTIREBUFFER) { off = 0; bytes = bsz; }
                off %= bsz;
                if (bytes == 0 || bytes > bsz) bytes = bsz;
                uint32_t len1 = (off + bytes <= bsz) ? bytes : (bsz - off);
                uint32_t len2 = bytes - len1;
                g_ds_lock_off1[s] = off; g_ds_lock_len1[s] = len1;
                g_ds_lock_off2[s] = 0;   g_ds_lock_len2[s] = len2;
                if (ppv1) hm2_w32(c, ppv1, g_ds_shadow_va[s] + off);
                if (pdw1) hm2_w32(c, pdw1, len1);
                if (ppv2) hm2_w32(c, ppv2, len2 ? g_ds_shadow_va[s] : 0);
                if (pdw2) hm2_w32(c, pdw2, len2);
                stdcall_ret(c, 8, 0);
                return;
            }
            case 12: { /* Play(this, dwRes1, dwPriority, dwFlags) */
                DWORD pflags = arg32(c, 3) & DSBPLAY_LOOPING;
                if (g_audio_trace_enabled) {
                    if (pflags & DSBPLAY_LOOPING) InterlockedIncrement(&g_at.play_looping);
                    else InterlockedIncrement(&g_at.play_oneshot);
                }
                if (s) apply_slot_volume_and_3d(c, s);
                IDirectSoundBuffer *hb = acquire_host_ds_buf(s);
                if (hb) {
                    HRESULT hr = IDirectSoundBuffer_Play(hb, 0, 0, pflags);
                    if (hr == DSERR_BUFFERLOST) {
                        IDirectSoundBuffer_Restore(hb);
                        IDirectSoundBuffer_Play(hb, 0, 0, pflags);
                    }
                    IDirectSoundBuffer_Release(hb);
                }
                stdcall_ret(c, 4, 0);
                return;
            }
            case 13: { /* SetCurrentPosition */
                IDirectSoundBuffer *hb = acquire_host_ds_buf(s);
                if (hb) { IDirectSoundBuffer_SetCurrentPosition(hb, arg32(c, 1)); IDirectSoundBuffer_Release(hb); }
                stdcall_ret(c, 2, 0);
                return;
            }
            case 14: stdcall_ret(c, 2, 0); return; /* SetFormat */
            case 15: { /* SetVolume */
                LONG req_vol = (LONG)arg32(c, 1);
                if (s) {
                    g_ds_guest_vol[s] = req_vol;
                    if (g_audio_trace_enabled) InterlockedIncrement(&g_at.setvol_calls);
                    apply_slot_volume_and_3d(c, s);
                }
                stdcall_ret(c, 2, 0); return;
            }
            case 16: {
                if (s && !g_ds_soft3d[s]) {
                    IDirectSoundBuffer *hb = acquire_host_ds_buf(s);
                    if (hb) { IDirectSoundBuffer_SetPan(hb, (LONG)arg32(c, 1)); IDirectSoundBuffer_Release(hb); }
                }
                stdcall_ret(c, 2, 0); return;
            }
            case 17: {
                IDirectSoundBuffer *hb = acquire_host_ds_buf(s);
                if (hb) { IDirectSoundBuffer_SetFrequency(hb, arg32(c, 1)); IDirectSoundBuffer_Release(hb); }
                stdcall_ret(c, 2, 0); return;
            }
            case 18: {
                if (g_audio_trace_enabled) InterlockedIncrement(&g_at.stop_calls);
                IDirectSoundBuffer *hb = acquire_host_ds_buf(s);
                if (hb) { IDirectSoundBuffer_Stop(hb); IDirectSoundBuffer_Release(hb); }
                stdcall_ret(c, 1, 0); return;
            }
            case 19: { /* Unlock(this, pv1, dw1, pv2, dw2) */
                if (g_audio_trace_enabled) InterlockedIncrement(&g_at.unlock_calls);
                uint32_t pv1 = arg32(c, 1), dw1 = arg32(c, 2), pv2 = arg32(c, 3), dw2 = arg32(c, 4);
                uint32_t bsz = g_ds_buf_bytes[s];
                IDirectSoundBuffer *hb = acquire_host_ds_buf(s);
                if (hb && bsz > 0 && (dw1 > 0 || dw2 > 0)) {
                    if (dw1 > bsz) dw1 = bsz;
                    if (dw1 + dw2 > bsz) dw2 = bsz - dw1;
                    uint32_t sh = g_ds_shadow_va[s];
                    uint32_t off1 = (pv1 >= sh && pv1 < sh + bsz) ? (pv1 - sh) : g_ds_lock_off1[s];
                    void *hp1 = NULL, *hp2 = NULL;
                    DWORD hl1 = 0, hl2 = 0;
                    HRESULT hr = IDirectSoundBuffer_Lock(hb, off1, dw1 + dw2, &hp1, &hl1, &hp2, &hl2, 0);
                    if (hr == DSERR_BUFFERLOST) {
                        IDirectSoundBuffer_Restore(hb);
                        hr = IDirectSoundBuffer_Lock(hb, off1, dw1 + dw2, &hp1, &hl1, &hp2, &hl2, 0);
                    }
                    if (SUCCEEDED(hr)) {
                        const uint8_t *src1 = pv1 ? (c->mem_base + pv1) : (c->mem_base + sh + off1);
                        const uint8_t *src2 = pv2 ? (c->mem_base + pv2) : (c->mem_base + sh);
                        if (hp1 && hl1) memcpy(hp1, src1, hl1);
                        if (hp2 && hl2) memcpy(hp2, src2, hl2);
                        IDirectSoundBuffer_Unlock(hb, hp1, hl1, hp2, hl2);
                    }
                }
                if (hb) IDirectSoundBuffer_Release(hb);
                stdcall_ret(c, 5, 0);
                return;
            }
            case 20: {
                IDirectSoundBuffer *hb = acquire_host_ds_buf(s);
                if (hb) { IDirectSoundBuffer_Restore(hb); IDirectSoundBuffer_Release(hb); }
                stdcall_ret(c, 1, 0); return;
            }
            case 21: stdcall_ret(c, 4, 0); return; /* SetFX */
            case 22: stdcall_ret(c, 4, 0); return; /* AcquireResources */
            case 23: if (arg32(c,4)) hm2_w32(c, arg32(c,4), 0); stdcall_ret(c, 5, 0x80004002u); return;
            default: stdcall_ret(c, 1, 0); return;
        }
    }

    if (strncmp(sub, "DSNotify_", 9) == 0) {
        int m = atoi(sub + 9);
        uint32_t s = (tag > 0 && tag < MAX_DS_BUFS) ? tag : 0u;
        switch (m) {
            case 0: if (s) InterlockedIncrement(&g_ds_refcnt[s]); if (arg32(c,2)) hm2_w32(c, arg32(c,2), self); stdcall_ret(c, 3, 0); return;
            case 1: { LONG rc = s ? InterlockedIncrement(&g_ds_refcnt[s]) : 1; stdcall_ret(c, 1, (uint32_t)rc); return; }
            case 2: { LONG rc = s ? InterlockedDecrement(&g_ds_refcnt[s]) : 0; if (s && rc <= 0) release_ds_slot(s); stdcall_ret(c, 1, (rc > 0) ? (uint32_t)rc : 0u); return; }
            case 3: { /* SetNotificationPositions(this, dwPositionNotifies, pcPositionNotifies) */
                if (g_audio_trace_enabled) InterlockedIncrement(&g_at.notify_set_calls);
                uint32_t cnt = arg32(c, 1);
                uint32_t arr = arg32(c, 2);
                IDirectSoundNotify *hn = acquire_host_ds_notify(s);
                if (s && hn && cnt > 0 && cnt <= 64 && arr != 0) {
                    IDirectSoundBuffer *hb = acquire_host_ds_buf(s);
                    if (hb) { IDirectSoundBuffer_Stop(hb); IDirectSoundBuffer_Release(hb); }
                    DSBPOSITIONNOTIFY hpos[64];
                    DWORD valid_cnt = 0;
                    for (uint32_t i = 0; i < cnt; ++i) {
                        uint32_t off32 = hm2_r32(c, arr + i * 8u + 0u);
                        uint32_t ev32  = hm2_r32(c, arr + i * 8u + 4u);
                        int hi = lookup_handle_idx(ev32);
                        if (hi >= 0 && g_hdl_kind[hi] == HK_WIN_HANDLE && g_hdl_win[hi]) {
                            hpos[valid_cnt].dwOffset     = off32;
                            hpos[valid_cnt].hEventNotify = g_hdl_win[hi];
                            valid_cnt++;
                        }
                    }
                    if (valid_cnt > 0) {
                        HRESULT hr = IDirectSoundNotify_SetNotificationPositions(hn, valid_cnt, hpos);
                        if (g_audio_trace_enabled) {
                            if (SUCCEEDED(hr)) InterlockedIncrement(&g_at.notify_set_ok);
                            else InterlockedIncrement(&g_at.notify_set_fail);
                        }
                    } else if (g_audio_trace_enabled) {
                        InterlockedIncrement(&g_at.notify_set_fail);
                    }
                } else if (g_audio_trace_enabled) {
                    InterlockedIncrement(&g_at.notify_set_fail);
                }
                if (hn) IDirectSoundNotify_Release(hn);
                stdcall_ret(c, 3, 0);
                return;
            }
            default: stdcall_ret(c, 1, 0); return;
        }
    }

    if (strncmp(sub, "DS3DB_", 6) == 0) {
        int m = atoi(sub + 6);
        uint32_t s = (tag > 0 && tag < MAX_DS_BUFS) ? tag : 0u;
        IDirectSound3DBuffer *b3d = acquire_host_ds_3d(s);
        switch (m) {
            case 0: if (s) InterlockedIncrement(&g_ds_refcnt[s]); if (arg32(c,2)) hm2_w32(c, arg32(c,2), self); if (b3d) IDirectSound3DBuffer_Release(b3d); stdcall_ret(c, 3, 0); return;
            case 1: { LONG rc = s ? InterlockedIncrement(&g_ds_refcnt[s]) : 1; if (b3d) IDirectSound3DBuffer_Release(b3d); stdcall_ret(c, 1, (uint32_t)rc); return; }
            case 2: { LONG rc = s ? InterlockedDecrement(&g_ds_refcnt[s]) : 0; if (b3d) IDirectSound3DBuffer_Release(b3d); if (s && rc <= 0) release_ds_slot(s); stdcall_ret(c, 1, (rc > 0) ? (uint32_t)rc : 0u); return; }
            case 3:  if (b3d && arg32(c,1)) IDirectSound3DBuffer_GetAllParameters(b3d, (LPDS3DBUFFER)(c->mem_base + arg32(c,1))); if (b3d) IDirectSound3DBuffer_Release(b3d); stdcall_ret(c, 2, 0); return;
            case 4:  if (b3d) IDirectSound3DBuffer_GetConeAngles(b3d, arg32(c,1)?(LPDWORD)(c->mem_base+arg32(c,1)):NULL, arg32(c,2)?(LPDWORD)(c->mem_base+arg32(c,2)):NULL); if (b3d) IDirectSound3DBuffer_Release(b3d); stdcall_ret(c, 3, 0); return;
            case 5:  if (b3d && arg32(c,1)) IDirectSound3DBuffer_GetConeOrientation(b3d, (D3DVECTOR *)(c->mem_base + arg32(c,1))); if (b3d) IDirectSound3DBuffer_Release(b3d); stdcall_ret(c, 2, 0); return;
            case 6:  if (b3d && arg32(c,1)) IDirectSound3DBuffer_GetConeOutsideVolume(b3d, (LPLONG)(c->mem_base + arg32(c,1))); if (b3d) IDirectSound3DBuffer_Release(b3d); stdcall_ret(c, 2, 0); return;
            case 7:  if (b3d && arg32(c,1)) IDirectSound3DBuffer_GetMaxDistance(b3d, (D3DVALUE *)(c->mem_base + arg32(c,1))); if (b3d) IDirectSound3DBuffer_Release(b3d); stdcall_ret(c, 2, 0); return;
            case 8:  if (b3d && arg32(c,1)) IDirectSound3DBuffer_GetMinDistance(b3d, (D3DVALUE *)(c->mem_base + arg32(c,1))); if (b3d) IDirectSound3DBuffer_Release(b3d); stdcall_ret(c, 2, 0); return;
            case 9:  if (b3d && arg32(c,1)) IDirectSound3DBuffer_GetMode(b3d, (LPDWORD)(c->mem_base + arg32(c,1))); if (b3d) IDirectSound3DBuffer_Release(b3d); stdcall_ret(c, 2, 0); return;
            case 10: if (b3d && arg32(c,1)) IDirectSound3DBuffer_GetPosition(b3d, (D3DVECTOR *)(c->mem_base + arg32(c,1))); if (b3d) IDirectSound3DBuffer_Release(b3d); stdcall_ret(c, 2, 0); return;
            case 11: if (b3d && arg32(c,1)) IDirectSound3DBuffer_GetVelocity(b3d, (D3DVECTOR *)(c->mem_base + arg32(c,1))); if (b3d) IDirectSound3DBuffer_Release(b3d); stdcall_ret(c, 2, 0); return;
            case 12: {
                if (g_audio_trace_enabled) InterlockedIncrement(&g_at.ds3db_setall_calls);
                uint32_t p32 = arg32(c, 1), dwApply = arg32(c, 2);
                if (p32) {
                    LPCDS3DBUFFER pb = (LPCDS3DBUFFER)(c->mem_base + p32);
                    if (s) {
                        g_ds_pos_x[s] = pb->vPosition.x; g_ds_pos_y[s] = pb->vPosition.y; g_ds_pos_z[s] = pb->vPosition.z;
                        g_ds_min_dist[s] = pb->flMinDistance;
                        g_ds_max_dist[s] = pb->flMaxDistance;
                        g_ds_mode_3d[s]  = pb->dwMode;
                        if (g_ds_soft3d[s] && dwApply == DS3D_IMMEDIATE) apply_slot_volume_and_3d(c, s);
                    }
                    if (b3d) IDirectSound3DBuffer_SetAllParameters(b3d, pb, dwApply);
                }
                if (b3d) IDirectSound3DBuffer_Release(b3d);
                stdcall_ret(c, 3, 0); return;
            }
            case 13: if (b3d) IDirectSound3DBuffer_SetConeAngles(b3d, arg32(c,1), arg32(c,2), arg32(c,3)); if (b3d) IDirectSound3DBuffer_Release(b3d); stdcall_ret(c, 4, 0); return;
            case 14: if (b3d) IDirectSound3DBuffer_SetConeOrientation(b3d, argf32(c,1), argf32(c,2), argf32(c,3), arg32(c,4)); if (b3d) IDirectSound3DBuffer_Release(b3d); stdcall_ret(c, 5, 0); return;
            case 15: if (b3d) IDirectSound3DBuffer_SetConeOutsideVolume(b3d, (LONG)arg32(c,1), arg32(c,2)); if (b3d) IDirectSound3DBuffer_Release(b3d); stdcall_ret(c, 3, 0); return;
            case 16: {
                float md = argf32(c, 1); uint32_t dwApply = arg32(c, 2);
                if (s) { g_ds_max_dist[s] = md; if (g_ds_soft3d[s] && dwApply == DS3D_IMMEDIATE) apply_slot_volume_and_3d(c, s); }
                if (b3d) IDirectSound3DBuffer_SetMaxDistance(b3d, md, dwApply);
                if (b3d) IDirectSound3DBuffer_Release(b3d);
                stdcall_ret(c, 3, 0); return;
            }
            case 17: {
                float md = argf32(c, 1); uint32_t dwApply = arg32(c, 2);
                if (s) { g_ds_min_dist[s] = md; if (g_ds_soft3d[s] && dwApply == DS3D_IMMEDIATE) apply_slot_volume_and_3d(c, s); }
                if (b3d) IDirectSound3DBuffer_SetMinDistance(b3d, md, dwApply);
                if (b3d) IDirectSound3DBuffer_Release(b3d);
                stdcall_ret(c, 3, 0); return;
            }
            case 18: {
                uint32_t md = arg32(c, 1), dwApply = arg32(c, 2);
                if (s) { g_ds_mode_3d[s] = md; if (g_ds_soft3d[s] && dwApply == DS3D_IMMEDIATE) apply_slot_volume_and_3d(c, s); }
                if (b3d) IDirectSound3DBuffer_SetMode(b3d, md, dwApply);
                if (b3d) IDirectSound3DBuffer_Release(b3d);
                stdcall_ret(c, 3, 0); return;
            }
            case 19: {
                float px = argf32(c, 1), py = argf32(c, 2), pz = argf32(c, 3); uint32_t dwApply = arg32(c, 4);
                if (s) {
                    g_ds_pos_x[s] = px; g_ds_pos_y[s] = py; g_ds_pos_z[s] = pz;
                    if (g_ds_soft3d[s] && dwApply == DS3D_IMMEDIATE) apply_slot_volume_and_3d(c, s);
                }
                if (b3d) IDirectSound3DBuffer_SetPosition(b3d, px, py, pz, dwApply);
                if (b3d) IDirectSound3DBuffer_Release(b3d);
                stdcall_ret(c, 5, 0); return;
            }
            case 20: if (b3d) IDirectSound3DBuffer_SetVelocity(b3d, argf32(c,1), argf32(c,2), argf32(c,3), arg32(c,4)); if (b3d) IDirectSound3DBuffer_Release(b3d); stdcall_ret(c, 5, 0); return;
            default: if (b3d) IDirectSound3DBuffer_Release(b3d); stdcall_ret(c, 1, 0); return;
        }
    }

    if (strncmp(sub, "DS3DL_", 6) == 0) {
        int m = atoi(sub + 6);
        uint32_t s = (tag > 0 && tag < MAX_DS_BUFS) ? tag : 0u;
        IDirectSound3DListener *lis = g_host_ds3d_listener;
        switch (m) {
            case 0: if (s) InterlockedIncrement(&g_ds_refcnt[s]); if (arg32(c,2)) hm2_w32(c, arg32(c,2), self); stdcall_ret(c, 3, 0); return;
            case 1: { LONG rc = s ? InterlockedIncrement(&g_ds_refcnt[s]) : 1; stdcall_ret(c, 1, (uint32_t)rc); return; }
            case 2: { LONG rc = s ? InterlockedDecrement(&g_ds_refcnt[s]) : 0; if (s && rc <= 0) release_ds_slot(s); stdcall_ret(c, 1, (rc > 0) ? (uint32_t)rc : 0u); return; }
            case 3:  if (lis && arg32(c,1)) IDirectSound3DListener_GetAllParameters(lis, (LPDS3DLISTENER)(c->mem_base + arg32(c,1))); stdcall_ret(c, 2, 0); return;
            case 4:  if (lis && arg32(c,1)) IDirectSound3DListener_GetDistanceFactor(lis, (D3DVALUE *)(c->mem_base + arg32(c,1))); stdcall_ret(c, 2, 0); return;
            case 5:  if (lis && arg32(c,1)) IDirectSound3DListener_GetDopplerFactor(lis, (D3DVALUE *)(c->mem_base + arg32(c,1))); stdcall_ret(c, 2, 0); return;
            case 6:  if (lis) IDirectSound3DListener_GetOrientation(lis, arg32(c,1)?(D3DVECTOR*)(c->mem_base+arg32(c,1)):NULL, arg32(c,2)?(D3DVECTOR*)(c->mem_base+arg32(c,2)):NULL); stdcall_ret(c, 3, 0); return;
            case 7:  if (lis && arg32(c,1)) IDirectSound3DListener_GetPosition(lis, (D3DVECTOR *)(c->mem_base + arg32(c,1))); stdcall_ret(c, 2, 0); return;
            case 8:  if (lis && arg32(c,1)) IDirectSound3DListener_GetRolloffFactor(lis, (D3DVALUE *)(c->mem_base + arg32(c,1))); stdcall_ret(c, 2, 0); return;
            case 9:  if (lis && arg32(c,1)) IDirectSound3DListener_GetVelocity(lis, (D3DVECTOR *)(c->mem_base + arg32(c,1))); stdcall_ret(c, 2, 0); return;
            case 10: {
                if (g_audio_trace_enabled) InterlockedIncrement(&g_at.ds3dl_setall_calls);
                uint32_t p32 = arg32(c, 1), dwApply = arg32(c, 2);
                if (p32) {
                    LPCDS3DLISTENER pl = (LPCDS3DLISTENER)(c->mem_base + p32);
                    g_ds_lis_pos[0]   = pl->vPosition.x;    g_ds_lis_pos[1]   = pl->vPosition.y;    g_ds_lis_pos[2]   = pl->vPosition.z;
                    g_ds_lis_front[0] = pl->vOrientFront.x; g_ds_lis_front[1] = pl->vOrientFront.y; g_ds_lis_front[2] = pl->vOrientFront.z;
                    g_ds_lis_top[0]   = pl->vOrientTop.x;   g_ds_lis_top[1]   = pl->vOrientTop.y;   g_ds_lis_top[2]   = pl->vOrientTop.z;
                    g_ds_lis_dfactor  = pl->flDistanceFactor;
                    g_ds_lis_rolloff  = pl->flRolloffFactor;
                    if (dwApply == DS3D_IMMEDIATE) apply_all_soft3d_buffers(c);
                    if (lis) IDirectSound3DListener_SetAllParameters(lis, pl, dwApply);
                }
                stdcall_ret(c, 3, 0); return;
            }
            case 11: {
                float df = argf32(c, 1); uint32_t dwApply = arg32(c, 2);
                g_ds_lis_dfactor = df;
                if (lis) IDirectSound3DListener_SetDistanceFactor(lis, df, dwApply);
                stdcall_ret(c, 3, 0); return;
            }
            case 12: if (lis) IDirectSound3DListener_SetDopplerFactor(lis, argf32(c,1), arg32(c,2)); stdcall_ret(c, 3, 0); return;
            case 13: {
                float fx = argf32(c,1), fy = argf32(c,2), fz = argf32(c,3);
                float tx = argf32(c,4), ty = argf32(c,5), tz = argf32(c,6);
                uint32_t dwApply = arg32(c, 7);
                g_ds_lis_front[0] = fx; g_ds_lis_front[1] = fy; g_ds_lis_front[2] = fz;
                g_ds_lis_top[0]   = tx; g_ds_lis_top[1]   = ty; g_ds_lis_top[2]   = tz;
                if (dwApply == DS3D_IMMEDIATE) apply_all_soft3d_buffers(c);
                if (lis) IDirectSound3DListener_SetOrientation(lis, fx, fy, fz, tx, ty, tz, dwApply);
                stdcall_ret(c, 8, 0); return;
            }
            case 14: {
                float px = argf32(c,1), py = argf32(c,2), pz = argf32(c,3);
                uint32_t dwApply = arg32(c, 4);
                g_ds_lis_pos[0] = px; g_ds_lis_pos[1] = py; g_ds_lis_pos[2] = pz;
                if (dwApply == DS3D_IMMEDIATE) apply_all_soft3d_buffers(c);
                if (lis) IDirectSound3DListener_SetPosition(lis, px, py, pz, dwApply);
                stdcall_ret(c, 5, 0); return;
            }
            case 15: {
                float rf = argf32(c, 1); uint32_t dwApply = arg32(c, 2);
                g_ds_lis_rolloff = rf;
                if (dwApply == DS3D_IMMEDIATE) apply_all_soft3d_buffers(c);
                if (lis) IDirectSound3DListener_SetRolloffFactor(lis, rf, dwApply);
                stdcall_ret(c, 3, 0); return;
            }
            case 16: if (lis) IDirectSound3DListener_SetVelocity(lis, argf32(c,1), argf32(c,2), argf32(c,3), arg32(c,4)); stdcall_ret(c, 5, 0); return;
            case 17: {
                if (g_audio_trace_enabled) InterlockedIncrement(&g_at.ds3dl_commit_calls);
                apply_all_soft3d_buffers(c);
                if (lis) IDirectSound3DListener_CommitDeferredSettings(lis);
                stdcall_ret(c, 1, 0); return;
            }
            default: stdcall_ret(c, 1, 0); return;
        }
    }

    stdcall_ret(c, 1, 0);
}

/* ============================================================================
 * Virtual Hitman2.ini Synthesis & Dynamic .LOC Patching for 8 Languages
 * ============================================================================ */
static uint8_t *build_virtual_hitman2_ini(const Hm2Config *cfg, const char *scene_override, size_t *out_len) {
    char buf[2048];
    int n = snprintf(buf, sizeof(buf),
        "DefaultScene=%s\r\n"
        "SoundDll SoundEngine.dll\r\n"
        "ScriptDll SDL_Engine.dll\r\n"
        "ScriptIfDll ScriptInterfaces.dll\r\n"
        "DrawDll RenderOpenGL.dll\r\n"
        "LocaleFile=Locale\\English.xml\r\n"
        "AutoDumpName ScreenDump0000.jpg\r\n"
        "ColorDepth 32\r\n"
        "ErrorLog error.log\r\n"
        "EnableConsole\r\n"
        "Antialias 0\r\n"
        "ShadowDetail 2\r\n"
        "TextureResolution 0\r\n"
        "UseDirectInputMouse\r\n"
        "UseDirectInputKeyboard\r\n"
        "HeroControlMode 1\r\n"
        "MouseSpeed 0.850000\r\n"
        "SpeechVolume %d\r\n"
        "MusicVolume %d\r\n"
        "SoundEffectsVolume %d\r\n"
        "ConfigFile=Keyboard.cfg\r\n"
        "DisablePolyLimit\r\n"
        "UseEAX 0\r\n"
        "Resolution %dx%d\r\n"
        "DisableHWTnL 0\r\n"
        "Window 1\r\n"
        "EnableP5 0\r\n"
        "NumSoundBuffers 16\r\n"
        "DrawDistance 1.200000\r\n"
        "LevelOfDetail 2\r\n"
        "Subtitles 1\r\n"
        "WeatherEffects 1\r\n"
        "GammaValue 1.000000\r\n"
        "SoundRender DirectSound\r\n"
        "Anisotropy 1\r\n",
        (scene_override && scene_override[0]) ? scene_override : "AllLevels/Logos.gms",
        100, 100, 100,
        cfg->width, cfg->height);

    uint8_t *out = (uint8_t *)malloc((size_t)n + 1);
    memcpy(out, buf, (size_t)n + 1);
    *out_len = (size_t)n;
    return out;
}

static void normalize_rel_path(const Hm2CpuState *c, const char *in_path, char out_rel[HM2_MAX_PATH]) {
    if (!in_path) { out_rel[0] = '\0'; return; }
    while (*in_path == ' ' || *in_path == '\\' || *in_path == '/') in_path++;
    while (in_path[0] == '.' && (in_path[1] == '\\' || in_path[1] == '/')) in_path += 2;
    while (*in_path == '\\' || *in_path == '/') in_path++;
    /* Strip game_dir or userdata_dir prefix if guest passed an absolute path */
    size_t g_len = strlen(c->cfg->game_dir);
    if (g_len > 0 && _strnicmp(in_path, c->cfg->game_dir, g_len) == 0 && (in_path[g_len] == '\\' || in_path[g_len] == '/')) {
        in_path += g_len + 1;
    }
    size_t u_len = strlen(c->cfg->userdata_dir);
    if (u_len > 0 && _strnicmp(in_path, c->cfg->userdata_dir, u_len) == 0 && (in_path[u_len] == '\\' || in_path[u_len] == '/')) {
        in_path += u_len + 1;
    }
    while (*in_path == '\\' || *in_path == '/') in_path++;

    /* Normalize slashes and prevent '..' path traversal outside target root */
    size_t oi = 0;
    for (size_t i = 0; in_path[i] && oi + 1 < HM2_MAX_PATH; ++i) {
        char ch = (in_path[i] == '/') ? '\\' : in_path[i];
        if (ch == '.' && in_path[i + 1] == '.' &&
            (i == 0 || in_path[i - 1] == '\\' || in_path[i - 1] == '/') &&
            (in_path[i + 2] == '\0' || in_path[i + 2] == '\\' || in_path[i + 2] == '/')) {
            i++;
            if (in_path[i + 1] == '\\' || in_path[i + 1] == '/') i++;
            continue;
        }
        out_rel[oi++] = ch;
    }
    out_rel[oi] = '\0';
}

static void ensure_parent_dirs(const char *full_path) {
    char tmp[HM2_MAX_PATH];
    snprintf(tmp, sizeof(tmp), "%s", full_path);
    for (char *p = tmp; *p; ++p) {
        if (*p == '\\' || *p == '/') {
            if (p > tmp && *(p - 1) == ':') continue;
            *p = '\0';
            if (tmp[0]) CreateDirectoryA(tmp, NULL);
            *p = '\\';
        }
    }
}

static void make_userdata_path(const Hm2CpuState *c, const char *guest_path, char out_path[HM2_MAX_PATH]) {
    char rel[HM2_MAX_PATH];
    normalize_rel_path(c, guest_path, rel);
    snprintf(out_path, HM2_MAX_PATH, "%s\\%s", c->cfg->userdata_dir, rel);
    for (char *p = out_path; *p; ++p) if (*p == '/') *p = '\\';
}

/* ============================================================================
 * Bridge Initialization & Shutdown
 * ============================================================================ */
void hm2_win32_bridge_init(Hm2CpuState *cpu) {
    g_main_cpu = cpu;
    snprintf(g_audio_userdata_dir, sizeof(g_audio_userdata_dir), "%s", cpu->cfg->userdata_dir);
    g_audio_master_vol_cfg = cpu->cfg->master_volume;
    InitializeCriticalSection(&g_handle_cs);
    InitializeCriticalSection(&g_cs_table_lock);
    InitializeCriticalSection(&g_ds_cs);
    memset((void *)g_cs_va, 0, sizeof(g_cs_va));
    memset(g_worker_slot_used, 0, sizeof(g_worker_slot_used));
    g_cur_draw_buf = GL_BACK;
    g_front_dirty  = false;
    g_last_swap_ms = 0;
    g_last_front_present_ms = 0;
    g_pbo_primed   = false;
    g_pbo_idx      = 0;
    init_handle_pool();
    init_ds_pool();
    memset(g_dik_state, 0, sizeof(g_dik_state));
    memset(g_mouse_btns, 0, sizeof(g_mouse_btns));
    g_com_obj_bump = HM2_COM_VTABLE_BASE + 0x10000u;

    g_fb_w = cpu->cfg->width;
    g_fb_h = cpu->cfg->height;
    /* Pre-allocate fallback readback buffer once at init (zero malloc in SwapBuffers game loop!) */
    if (cpu->cfg->render_api != HM2_RENDER_OPENGL) {
        g_readback_rgba = (uint8_t *)malloc((size_t)g_fb_w * (size_t)g_fb_h * 4);
    }

    /* Build 32-bit COM vtables in reserved Arena space (0x6E000000+) */
    g_vt_dinput8   = build_com_vtable(cpu, HM2_COM_VTABLE_BASE + 0x0000u, "DI8",   12);
    g_vt_didevice8 = build_com_vtable(cpu, HM2_COM_VTABLE_BASE + 0x0100u, "DIDev", 32);
    g_vt_dsound8   = build_com_vtable(cpu, HM2_COM_VTABLE_BASE + 0x0200u, "DS8",   12);
    g_vt_dsbuf     = build_com_vtable(cpu, HM2_COM_VTABLE_BASE + 0x0300u, "DSB",   24);
    g_vt_ds3db     = build_com_vtable(cpu, HM2_COM_VTABLE_BASE + 0x0400u, "DS3DB",    21);
    g_vt_ds3dl     = build_com_vtable(cpu, HM2_COM_VTABLE_BASE + 0x0500u, "DS3DL",    18);
    g_vt_dsnotify  = build_com_vtable(cpu, HM2_COM_VTABLE_BASE + 0x0600u, "DSNotify",  4);

    load_enabled_mod_plugins(cpu);
    hm2_gamepad_init(&cpu->cfg->gamepad, ".");
}

static void gp_win32_inject_key(uint8_t dik, bool down) {
    if (dik) push_dik_event(dik, down);
}

static void gp_win32_inject_mouse_btn(int button, bool down) {
    uint8_t val = down ? 0x80u : 0x00u;
    if (button == 0)      { g_mouse_btns[0] = val; push_dim_event(12, val); }
    else if (button == 1) { g_mouse_btns[1] = val; push_dim_event(13, val); }
    else if (button == 2) { g_mouse_btns[2] = val; push_dim_event(14, val); }
}

static void gp_win32_inject_mouse_delta(int32_t dx, int32_t dy) {
    if (dx != 0) { g_mouse_dx += dx; push_dim_event(0, (uint32_t)dx); }
    if (dy != 0) { g_mouse_dy += dy; push_dim_event(4, (uint32_t)dy); }
}

void hm2_win32_gp_poll_now(float dt) {
    Hm2GamepadSink sink = {
        gp_win32_inject_key,
        gp_win32_inject_mouse_btn,
        gp_win32_inject_mouse_delta
    };
    hm2_gamepad_poll(&sink, dt);
}

void hm2_win32_bridge_shutdown(void) {
    hm2_gamepad_shutdown();
    if (g_audio_trace_enabled) {
        int active_slots = 0;
        EnterCriticalSection(&g_ds_cs);
        for (int i = 1; i < MAX_DS_BUFS; ++i) {
            if (g_ds_in_use[i]) active_slots++;
        }
        LeaveCriticalSection(&g_ds_cs);
        CreateDirectoryA(g_audio_userdata_dir, NULL);
        char apath[HM2_MAX_PATH];
        snprintf(apath, sizeof(apath), "%s\\audio_trace_report.txt", g_audio_userdata_dir);
        FILE *afp = fopen(apath, "wb");
        if (afp) {
            fprintf(afp, "master_volume=%d\n", g_audio_master_vol_cfg);
            fprintf(afp, "master_vol_mb=%ld\n", (long)hm2_master_volume_to_mb(g_audio_master_vol_cfg));
            fprintf(afp, "create_total=%ld\n", (long)g_at.create_total);
            fprintf(afp, "create_3d=%ld\n", (long)g_at.create_3d);
            fprintf(afp, "create_3d_soft_fallback=%ld\n", (long)g_at.create_3d_soft_fallback);
            fprintf(afp, "create_notify=%ld\n", (long)g_at.create_notify);
            fprintf(afp, "create_2d=%ld\n", (long)g_at.create_2d);
            fprintf(afp, "duplicate_total=%ld\n", (long)g_at.duplicate_total);
            fprintf(afp, "duplicate_failed=%ld\n", (long)g_at.duplicate_failed);
            fprintf(afp, "notify_set_calls=%ld\n", (long)g_at.notify_set_calls);
            fprintf(afp, "notify_set_ok=%ld\n", (long)g_at.notify_set_ok);
            fprintf(afp, "notify_set_fail=%ld\n", (long)g_at.notify_set_fail);
            fprintf(afp, "play_oneshot=%ld\n", (long)g_at.play_oneshot);
            fprintf(afp, "play_looping=%ld\n", (long)g_at.play_looping);
            fprintf(afp, "stop_calls=%ld\n", (long)g_at.stop_calls);
            fprintf(afp, "lock_calls=%ld\n", (long)g_at.lock_calls);
            fprintf(afp, "unlock_calls=%ld\n", (long)g_at.unlock_calls);
            fprintf(afp, "getpos_calls=%ld\n", (long)g_at.getpos_calls);
            fprintf(afp, "setvol_calls=%ld\n", (long)g_at.setvol_calls);
            fprintf(afp, "min_applied_vol_mb=%ld\n", (long)g_at.min_applied_vol_mb);
            fprintf(afp, "max_applied_vol_mb=%ld\n", (long)g_at.max_applied_vol_mb);
            fprintf(afp, "ds3db_setall_calls=%ld\n", (long)g_at.ds3db_setall_calls);
            fprintf(afp, "ds3dl_setall_calls=%ld\n", (long)g_at.ds3dl_setall_calls);
            fprintf(afp, "ds3dl_commit_calls=%ld\n", (long)g_at.ds3dl_commit_calls);
            fprintf(afp, "active_slots_at_shutdown=%d\n", active_slots);
            fprintf(afp, "released_slots=%ld\n", (long)g_at.released_slots);
            fclose(afp);
        }
    }
    unload_mod_plugins();
    if (g_dx_interop_obj && g_dx_interop_dev) {
        if (g_dx_interop_locked && g_pfnDXUnlockObjs) g_pfnDXUnlockObjs(g_dx_interop_dev, 1, &g_dx_interop_obj);
        if (g_pfnDXUnregObj) g_pfnDXUnregObj(g_dx_interop_dev, g_dx_interop_obj);
        g_dx_interop_obj = NULL;
        g_dx_interop_locked = false;
    }
    if (g_dx_interop_dev && g_pfnDXCloseDev) {
        g_pfnDXCloseDev(g_dx_interop_dev);
        g_dx_interop_dev = NULL;
    }
    if (g_presenter_gfx) { hm2_gfx_destroy(g_presenter_gfx); g_presenter_gfx = NULL; }
    if (g_gl_hglrc) { wglMakeCurrent(NULL, NULL); wglDeleteContext(g_gl_hglrc); g_gl_hglrc = NULL; }
    if (g_gl_hidden_hwnd && g_gl_hdc) { ReleaseDC(g_gl_hidden_hwnd, g_gl_hdc); DestroyWindow(g_gl_hidden_hwnd); }
    if (g_game_hwnd && g_game_hdc) { ReleaseDC(g_game_hwnd, g_game_hdc); }
    if (g_host_ds3d_listener) { IDirectSound3DListener_Release(g_host_ds3d_listener); g_host_ds3d_listener = NULL; }
    if (g_host_ds_primary)    { IDirectSoundBuffer_Release(g_host_ds_primary);        g_host_ds_primary    = NULL; }
    if (g_host_ds8)           { IDirectSound8_Release(g_host_ds8);                    g_host_ds8           = NULL; }
    flush_zip_cache();
    free(g_readback_rgba); g_readback_rgba = NULL;
    ClipCursor(NULL);
    DeleteCriticalSection(&g_ds_cs);
    DeleteCriticalSection(&g_handle_cs);
    DeleteCriticalSection(&g_cs_table_lock);
}

/* ============================================================================
 * Framebuffer Presentation & Red Loading Bar Restoration (D3D11 / Vulkan / GL)
 * ============================================================================ */
static inline bool is_front_draw_buf(GLenum m) {
    return (m == GL_FRONT || m == GL_FRONT_AND_BACK || m == GL_FRONT_LEFT);
}

static void dump_diagnostic_bmp(Hm2CpuState *c, const char *tag) {
    uint8_t *cap = (uint8_t *)malloc((size_t)g_fb_w * (size_t)g_fb_h * 3);
    if (!cap) return;
    if (!g_gl_fbo) glReadBuffer(GL_BACK);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, g_fb_w, g_fb_h, GL_BGR_EXT, GL_UNSIGNED_BYTE, cap);
    char bmp_path[HM2_MAX_PATH];
    snprintf(bmp_path, sizeof(bmp_path), "%s\\boot_frame_%s.bmp", c->cfg->userdata_dir, tag);
    FILE *fb = fopen(bmp_path, "wb");
    if (fb) {
        uint32_t img_bytes = (uint32_t)(g_fb_w * g_fb_h * 3);
        uint8_t bhdr[54] = {0};
        bhdr[0] = 'B'; bhdr[1] = 'M';
        uint32_t fsz = 54 + img_bytes; memcpy(bhdr + 2, &fsz, 4);
        uint32_t doff = 54;            memcpy(bhdr + 10, &doff, 4);
        uint32_t dibsz = 40;           memcpy(bhdr + 14, &dibsz, 4);
        memcpy(bhdr + 18, &g_fb_w, 4);
        memcpy(bhdr + 22, &g_fb_h, 4);
        uint16_t planes = 1, bpp = 24;
        memcpy(bhdr + 26, &planes, 2);
        memcpy(bhdr + 28, &bpp, 2);
        memcpy(bhdr + 34, &img_bytes, 4);
        fwrite(bhdr, 1, 54, fb);
        fwrite(cap, 1, img_bytes, fb);
        fclose(fb);
    }
    free(cap);
}

static void present_gl_framebuffer(Hm2CpuState *c, bool immediate_sync) {
    if (c->cfg->render_api == HM2_RENDER_OPENGL) {
        {
            typedef BOOL (WINAPI *PFN_wglSwapIntervalEXT)(int);
            static PFN_wglSwapIntervalEXT s_swap_interval = NULL;
            static int s_last_interval = -1;
            static bool s_checked_interval = false;
            if (!s_checked_interval) {
                s_checked_interval = true;
                s_swap_interval = (PFN_wglSwapIntervalEXT)(void *)wglGetProcAddress("wglSwapIntervalEXT");
            }
            int want = (immediate_sync || c->step_budget > 0 || !c->cfg->vsync) ? 0 : 1;
            if (s_swap_interval && s_last_interval != want) {
                s_swap_interval(want);
                s_last_interval = want;
            }
        }
        if (g_gl_fbo != 0) {
            typedef void (APIENTRY *PFN_glBindFB)(GLenum, GLuint);
            typedef void (APIENTRY *PFN_glBlitFB)(GLint,GLint,GLint,GLint,GLint,GLint,GLint,GLint,GLbitfield,GLenum);
            static PFN_glBindFB s_bind = NULL;
            static PFN_glBlitFB s_blit = NULL;
            if (!s_bind) s_bind = (PFN_glBindFB)(void *)wglGetProcAddress("glBindFramebuffer");
            if (!s_blit) s_blit = (PFN_glBlitFB)(void *)wglGetProcAddress("glBlitFramebuffer");
            if (s_bind && s_blit) {
                /* Disable GL_SCISSOR_TEST around full-frame blit so bottom red loading bar is never clipped! */
                GLboolean was_scissor = glIsEnabled(GL_SCISSOR_TEST);
                if (was_scissor) glDisable(GL_SCISSOR_TEST);
                int dx, dy, dw, dh;
                compute_present_rect(c->cfg, &dx, &dy, &dw, &dh);
                s_bind(0x8CA8 /* GL_READ_FRAMEBUFFER */, g_gl_fbo);
                s_bind(0x8CA9 /* GL_DRAW_FRAMEBUFFER */, 0);
                if (dx > 0 || dy > 0) {
                    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
                    glClear(GL_COLOR_BUFFER_BIT);
                }
                s_blit(0, 0, g_fb_w, g_fb_h, dx, dy, dx + dw, dy + dh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
                if (!immediate_sync && g_mod_plugin_count > 0) {
                    mods_collect_frame_overlays(c);
                    mods_flush_overlays_gl();
                }
                if (g_game_hdc) SwapBuffers(g_game_hdc);
                s_bind(0x8D40 /* GL_FRAMEBUFFER */, g_gl_fbo);
                if (was_scissor) glEnable(GL_SCISSOR_TEST);
            } else if (g_game_hdc) {
                SwapBuffers(g_game_hdc);
            }
        } else if (g_game_hdc) {
            if (immediate_sync) glFlush();
            else SwapBuffers(g_game_hdc);
        }
    } else if (g_presenter_gfx && g_gl_hdc) {
        ULONGLONG now_ms = GetTickCount64();
        bool sync_now = immediate_sync || (g_frames_swapped < 8) || (g_last_swap_ms == 0) ||
                        ((now_ms - g_last_swap_ms) > 35ULL);

        /* Zero-Copy VRAM Fast-Path via WGL_NV_DX_interop2 (0 glReadPixels, 0 CPU memcpy, 0 PCIe stall!) */
        if (g_dx_interop_obj && g_dx_interop_dev && g_pfnDXUnlockObjs && g_pfnDXLockObjs) {
            glFlush();
            if (g_dx_interop_locked) {
                g_pfnDXUnlockObjs(g_dx_interop_dev, 1, &g_dx_interop_obj);
                g_dx_interop_locked = false;
            }
            int dx, dy, dw, dh;
            compute_present_rect(c->cfg, &dx, &dy, &dw, &dh);
            hm2_gfx_begin_frame(g_presenter_gfx, 0.0f, 0.0f, 0.0f);
            hm2_gfx_draw_tex_rect_flipped(g_presenter_gfx, (float)dx, (float)dy, (float)dw, (float)dh, g_dx_interop_tex_id, 0xFFFFFFFFu);
            if (!immediate_sync && g_mod_plugin_count > 0) {
                mods_collect_frame_overlays(c);
                mods_flush_overlays_gfx(g_presenter_gfx);
            }
            hm2_gfx_end_frame(g_presenter_gfx, (immediate_sync || c->step_budget > 0) ? false : c->cfg->vsync);
            if (g_pfnDXLockObjs(g_dx_interop_dev, 1, &g_dx_interop_obj)) {
                g_dx_interop_locked = true;
            }
            if (sync_now && g_game_hwnd) {
                MSG wm;
                while (PeekMessageA(&wm, g_game_hwnd, WM_PAINT, WM_PAINT, PM_REMOVE)) DispatchMessageA(&wm);
            }
            return;
        }

        /* Fallback: Async PBO readback for smooth gameplay + 0-frame-lag sync readback for red loading bar! */
        typedef void (APIENTRY *PFN_glGenBuf)(GLsizei, GLuint *);
        typedef void (APIENTRY *PFN_glBindBuf)(GLenum, GLuint);
        typedef void (APIENTRY *PFN_glBufData)(GLenum, ptrdiff_t, const void *, GLenum);
        typedef void *(APIENTRY *PFN_glMapBuf)(GLenum, GLenum);
        typedef GLboolean (APIENTRY *PFN_glUnmapBuf)(GLenum);
        static PFN_glGenBuf   pGenBuf   = NULL;
        static PFN_glBindBuf  pBindBuf  = NULL;
        static PFN_glBufData  pBufData  = NULL;
        static PFN_glMapBuf   pMapBuf   = NULL;
        static PFN_glUnmapBuf pUnmapBuf = NULL;
        static bool pbo_checked = false;
        if (!pbo_checked) {
            pbo_checked = true;
            pGenBuf   = (PFN_glGenBuf)(void *)wglGetProcAddress("glGenBuffers");
            pBindBuf  = (PFN_glBindBuf)(void *)wglGetProcAddress("glBindBuffer");
            pBufData  = (PFN_glBufData)(void *)wglGetProcAddress("glBufferData");
            pMapBuf   = (PFN_glMapBuf)(void *)wglGetProcAddress("glMapBuffer");
            pUnmapBuf = (PFN_glUnmapBuf)(void *)wglGetProcAddress("glUnmapBuffer");
            if (pGenBuf && pBindBuf && pBufData && pMapBuf && pUnmapBuf) {
                size_t fb_bytes = (size_t)g_fb_w * (size_t)g_fb_h * 4;
                pGenBuf(2, g_pbo_ids);
                for (int b = 0; b < 2; ++b) {
                    pBindBuf(0x88EB /* GL_PIXEL_PACK_BUFFER */, g_pbo_ids[b]);
                    pBufData(0x88EB, (ptrdiff_t)fb_bytes, NULL, 0x88E1 /* GL_STREAM_READ */);
                }
                pBindBuf(0x88EB, 0);
            }
        }

        const uint8_t *frame_ptr = NULL;
        bool pbo_mapped = false;
        if (!g_gl_fbo) glReadBuffer(GL_BACK);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        if (g_pbo_ids[0] && pBindBuf && pMapBuf && pUnmapBuf) {
            int cur = g_pbo_idx;
            int nxt = 1 - cur;
            pBindBuf(0x88EB, g_pbo_ids[cur]);
            glReadPixels(0, 0, g_fb_w, g_fb_h, GL_RGBA, GL_UNSIGNED_BYTE, 0);
            if (!sync_now && g_pbo_primed) {
                pBindBuf(0x88EB, g_pbo_ids[nxt]);
                frame_ptr = (const uint8_t *)pMapBuf(0x88EB, 0x88B8 /* GL_READ_ONLY */);
                pbo_mapped = (frame_ptr != NULL);
            } else {
                frame_ptr = (const uint8_t *)pMapBuf(0x88EB, 0x88B8);
                pbo_mapped = (frame_ptr != NULL);
                g_pbo_primed = !sync_now;
            }
            g_pbo_idx = nxt;
        } else {
            if (!g_readback_rgba) g_readback_rgba = (uint8_t *)malloc((size_t)g_fb_w * (size_t)g_fb_h * 4);
            glReadPixels(0, 0, g_fb_w, g_fb_h, GL_RGBA, GL_UNSIGNED_BYTE, g_readback_rgba);
            frame_ptr = g_readback_rgba;
        }

        if (frame_ptr) {
            if (!g_frame_tex_id) {
                g_frame_tex_id = hm2_gfx_upload_rgba(g_presenter_gfx, g_fb_w, g_fb_h, frame_ptr);
            } else if (!hm2_gfx_update_rgba(g_presenter_gfx, g_frame_tex_id, g_fb_w, g_fb_h, frame_ptr)) {
                hm2_gfx_free_texture(g_presenter_gfx, g_frame_tex_id);
                g_frame_tex_id = hm2_gfx_upload_rgba(g_presenter_gfx, g_fb_w, g_fb_h, frame_ptr);
            }
        }
        if (pbo_mapped) {
            pUnmapBuf(0x88EB);
            pBindBuf(0x88EB, 0);
        } else if (g_pbo_ids[0] && pBindBuf) {
            pBindBuf(0x88EB, 0);
        }
        if (g_frame_tex_id) {
            int dx, dy, dw, dh;
            compute_present_rect(c->cfg, &dx, &dy, &dw, &dh);
            hm2_gfx_begin_frame(g_presenter_gfx, 0.0f, 0.0f, 0.0f);
            hm2_gfx_draw_tex_rect_flipped(g_presenter_gfx, (float)dx, (float)dy, (float)dw, (float)dh, g_frame_tex_id, 0xFFFFFFFFu);
            if (!immediate_sync && g_mod_plugin_count > 0) {
                mods_collect_frame_overlays(c);
                mods_flush_overlays_gfx(g_presenter_gfx);
            }
            hm2_gfx_end_frame(g_presenter_gfx, (immediate_sync || c->step_budget > 0) ? false : c->cfg->vsync);
        }
    }
}

static GLuint g_last_gen_tex = 0u;

static void handle_front_flush(Hm2CpuState *c, bool force_now) {
    if (!is_front_draw_buf(g_cur_draw_buf) || !g_front_dirty) return;
    ULONGLONG now_ms = GetTickCount64();
    if (!force_now && (now_ms - g_last_front_present_ms) < 14ULL) return;
    g_last_front_present_ms = now_ms;
    if (c->step_budget > 0) {
        static int s_loadbar_dumps = 0;
        if (s_loadbar_dumps < 2) {
            char tag[32];
            snprintf(tag, sizeof(tag), "loadbar_%d", ++s_loadbar_dumps);
            dump_diagnostic_bmp(c, tag);
        }
    }
    present_gl_framebuffer(c, true);
    g_front_dirty = false;
    g_postload_warmup = 0;
    g_postload_frames = 0;
    g_postload_t0.QuadPart = 0;
    g_postload_t1.QuadPart = 0;
}

static void handle_swap_buffers(Hm2CpuState *c) {
    g_frames_swapped++;
    g_front_dirty = false;
    /* During automated --boot-test, send Escape/Space to advance past Intro into MainMenu! */
    if (c->step_budget > 0 && (g_frames_swapped == 15 || g_frames_swapped == 45 || g_frames_swapped == 85 || g_frames_swapped == 205)) {
        push_dik_event(0x01 /* DIK_ESCAPE */, true);
        push_dik_event(0x39 /* DIK_SPACE */,  true);
    } else if (c->step_budget > 0 && (g_frames_swapped == 18 || g_frames_swapped == 48 || g_frames_swapped == 88 || g_frames_swapped == 208)) {
        push_dik_event(0x01, false);
        push_dik_event(0x39, false);
    }
    /* Optional diagnostic frame dump ONLY when HM2_DUMP_FRAMES=1 env var is set */
    {
        static int s_dump_env = -1;
        if (s_dump_env < 0) {
            const char *ev = getenv("HM2_DUMP_FRAMES");
            s_dump_env = (ev && ev[0] == '1') ? 1 : 0;
        }
        if (s_dump_env && c->step_budget > 0 && (g_frames_swapped == 15 || g_frames_swapped == 60 || g_frames_swapped == 190 || g_frames_swapped == 350 || g_frames_swapped == 2900)) {
            char tag[32];
            snprintf(tag, sizeof(tag), "%llu", (unsigned long long)g_frames_swapped);
            dump_diagnostic_bmp(c, tag);
        }
    }
    present_gl_framebuffer(c, false);
    g_last_swap_ms = GetTickCount64();
    if (g_postload_freq.QuadPart == 0) QueryPerformanceFrequency(&g_postload_freq);
    if (g_postload_warmup < 5) {
        g_postload_warmup++;
    } else if (g_postload_t0.QuadPart == 0) {
        QueryPerformanceCounter(&g_postload_t0);
        g_postload_t1 = g_postload_t0;
    } else {
        QueryPerformanceCounter(&g_postload_t1);
        g_postload_frames++;
    }

    /* High-precision frame pacing (prevents >60 FPS Glacier 1 physics/AI speed bugs) */
    if (c->step_budget == 0 && c->cfg->fps_limit > 0) {
        if (!g_qpc_freq.QuadPart) {
            QueryPerformanceFrequency(&g_qpc_freq);
            QueryPerformanceCounter(&g_qpc_last_swp);
            g_pacing_timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        } else {
            double target_s = 1.0 / (double)c->cfg->fps_limit;
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            double elapsed = (double)(now.QuadPart - g_qpc_last_swp.QuadPart) / (double)g_qpc_freq.QuadPart;
            if (elapsed < target_s) {
                double rem = target_s - elapsed;
                if (rem > 0.0015 && g_pacing_timer) {
                    LARGE_INTEGER due;
                    due.QuadPart = -(LONGLONG)((rem - 0.0006) * 10000000.0);
                    SetWaitableTimer(g_pacing_timer, &due, 0, NULL, NULL, FALSE);
                    WaitForSingleObject(g_pacing_timer, 20);
                }
                do {
                    QueryPerformanceCounter(&now);
                    elapsed = (double)(now.QuadPart - g_qpc_last_swp.QuadPart) / (double)g_qpc_freq.QuadPart;
                } while (elapsed < target_s);
            }
            g_qpc_last_swp = now;
        }
    }
}

/* ============================================================================
 * O(1) Thunk Jump-Table Dispatch (Eliminates strcmp Chains in 64k/sec Hot Loop!)
 * ============================================================================ */
typedef enum Hm2ThunkOp {
    TK_FALLBACK = 0,
    TK_COM,
    /* Hot OpenGL32.dll rendering thunks */
    TK_GL_BEGIN, TK_GL_END, TK_GL_VERTEX3F, TK_GL_VERTEX2F, TK_GL_VERTEX3FV,
    TK_GL_TEXCOORD2F, TK_GL_COLOR4F, TK_GL_COLOR4UB,
    TK_GL_BIND_TEXTURE, TK_GL_TEX_PARAM_I, TK_GL_TEX_ENV_I, TK_GL_TEX_ENV_F, TK_GL_TEX_GEN_F,
    TK_GL_ENABLE, TK_GL_DISABLE, TK_GL_BLEND_FUNC, TK_GL_ALPHA_FUNC,
    TK_GL_DEPTH_FUNC, TK_GL_DEPTH_MASK, TK_GL_CULL_FACE, TK_GL_SHADE_MODEL,
    TK_GL_POLYGON_MODE, TK_GL_COLOR_MATERIAL, TK_GL_CLEAR_COLOR, TK_GL_CLEAR,
    TK_GL_VIEWPORT, TK_GL_SCISSOR, TK_GL_MATRIX_MODE, TK_GL_LOAD_IDENTITY, TK_GL_LOAD_MATRIXF,
    TK_GL_ENABLE_CLIENT_STATE, TK_GL_DISABLE_CLIENT_STATE,
    TK_GL_VERTEX_POINTER, TK_GL_NORMAL_POINTER, TK_GL_COLOR_POINTER, TK_GL_TEXCOORD_POINTER,
    TK_GL_DRAW_ELEMENTS, TK_GL_FOGI, TK_GL_FOGF, TK_GL_FOGFV,
    TK_GL_LIGHTF, TK_GL_LIGHTFV, TK_GL_LIGHTMODELFV, TK_GL_MATERIALFV,
    TK_GL_DRAW_PIXELS, TK_GL_DRAW_BUFFER, TK_GL_READ_BUFFER, TK_GL_PIXEL_STORE_I,
    TK_GL_FLUSH, TK_GL_FINISH, TK_GL_BLEND_EQUATION, TK_GL_COMPRESSED_TEX2D,
    /* Hot GDI32 / KERNEL32 / USER32 / WINMM thunks */
    TK_SWAP_BUFFERS,
    TK_ENTER_CS, TK_LEAVE_CS,
    TK_GET_TICK_COUNT, TK_QPC, TK_SLEEP,
    TK_HEAP_ALLOC, TK_HEAP_FREE, TK_HEAP_REALLOC, TK_HEAP_SIZE,
    TK_READ_FILE, TK_SET_FILE_POINTER, TK_GET_LAST_ERROR,
    TK_PEEK_MESSAGE_A, TK_GET_CURSOR_POS, TK_GET_ASYNC_KEY_STATE, TK_WAIT_SINGLE_OBJ
} Hm2ThunkOp;

/* Zero-allocation SoA OpenGL driver state shadow (eliminates ~8,000 redundant WGL driver transitions per frame!) */
static int8_t   g_gl_light_en[8];
static int8_t   g_gl_client_en[8];
static int8_t   g_gl_cap_tex2d = -1, g_gl_cap_blend = -1, g_gl_cap_alpha = -1, g_gl_cap_depth = -1;
static int8_t   g_gl_cap_cull  = -1, g_gl_cap_light = -1, g_gl_cap_fog   = -1, g_gl_cap_colmat = -1;
static uint32_t g_gl_bound_tex2d = 0xFFFFFFFFu;
static uint32_t g_gl_blend_src   = 0xFFFFFFFFu, g_gl_blend_dst = 0xFFFFFFFFu, g_gl_blend_eq = 0xFFFFFFFFu;
static uint32_t g_gl_depth_func  = 0xFFFFFFFFu, g_gl_depth_msk = 0xFFFFFFFFu;
static uint32_t g_gl_cull_mode   = 0xFFFFFFFFu, g_gl_shade_mdl = 0xFFFFFFFFu;

static void reset_gl_state_shadow(void) {
    memset(g_gl_light_en,  -1, sizeof(g_gl_light_en));
    memset(g_gl_client_en, -1, sizeof(g_gl_client_en));
    g_gl_cap_tex2d = g_gl_cap_blend = g_gl_cap_alpha = g_gl_cap_depth = -1;
    g_gl_cap_cull  = g_gl_cap_light = g_gl_cap_fog   = g_gl_cap_colmat = -1;
    g_gl_bound_tex2d = 0xFFFFFFFFu;
    g_gl_blend_src   = g_gl_blend_dst = g_gl_blend_eq = 0xFFFFFFFFu;
    g_gl_depth_func  = g_gl_depth_msk = g_gl_cull_mode = g_gl_shade_mdl = 0xFFFFFFFFu;
}

static inline int8_t *gl_cap_shadow_slot(GLenum cap) {
    if ((cap & ~7u) == 0x4000u) return &g_gl_light_en[cap & 7u]; /* GL_LIGHT0..GL_LIGHT7 */
    switch (cap) {
        case GL_TEXTURE_2D:     return &g_gl_cap_tex2d;
        case GL_BLEND:          return &g_gl_cap_blend;
        case GL_ALPHA_TEST:     return &g_gl_cap_alpha;
        case GL_DEPTH_TEST:     return &g_gl_cap_depth;
        case GL_CULL_FACE:      return &g_gl_cap_cull;
        case GL_LIGHTING:       return &g_gl_cap_light;
        case GL_FOG:            return &g_gl_cap_fog;
        case GL_COLOR_MATERIAL: return &g_gl_cap_colmat;
        default:                return NULL;
    }
}

int hm2_win32_resolve_thunk_op(const char *thunk_name) {
    if (!thunk_name) return TK_FALLBACK;
    if (strncmp(thunk_name, "COM!", 4) == 0) return TK_COM;
    const char *bang = strchr(thunk_name, '!');
    const char *fn = bang ? (bang + 1) : thunk_name;

    if (_strnicmp(thunk_name, "OPENGL32", 8) == 0) {
        if (strcmp(fn, "glBindTexture") == 0)        return TK_GL_BIND_TEXTURE;
        if (strcmp(fn, "glDrawElements") == 0)       return TK_GL_DRAW_ELEMENTS;
        if (strcmp(fn, "glVertexPointer") == 0)      return TK_GL_VERTEX_POINTER;
        if (strcmp(fn, "glTexCoordPointer") == 0)    return TK_GL_TEXCOORD_POINTER;
        if (strcmp(fn, "glNormalPointer") == 0)      return TK_GL_NORMAL_POINTER;
        if (strcmp(fn, "glColorPointer") == 0)       return TK_GL_COLOR_POINTER;
        if (strcmp(fn, "glEnable") == 0)             return TK_GL_ENABLE;
        if (strcmp(fn, "glDisable") == 0)            return TK_GL_DISABLE;
        if (strcmp(fn, "glEnableClientState") == 0)  return TK_GL_ENABLE_CLIENT_STATE;
        if (strcmp(fn, "glDisableClientState") == 0) return TK_GL_DISABLE_CLIENT_STATE;
        if (strcmp(fn, "glLoadMatrixf") == 0)        return TK_GL_LOAD_MATRIXF;
        if (strcmp(fn, "glMatrixMode") == 0)         return TK_GL_MATRIX_MODE;
        if (strcmp(fn, "glLoadIdentity") == 0)       return TK_GL_LOAD_IDENTITY;
        if (strcmp(fn, "glBegin") == 0)              return TK_GL_BEGIN;
        if (strcmp(fn, "glEnd") == 0)                return TK_GL_END;
        if (strcmp(fn, "glVertex3f") == 0)           return TK_GL_VERTEX3F;
        if (strcmp(fn, "glVertex2f") == 0)           return TK_GL_VERTEX2F;
        if (strcmp(fn, "glVertex3fv") == 0)          return TK_GL_VERTEX3FV;
        if (strcmp(fn, "glTexCoord2f") == 0)         return TK_GL_TEXCOORD2F;
        if (strcmp(fn, "glColor4f") == 0)            return TK_GL_COLOR4F;
        if (strcmp(fn, "glColor4ub") == 0)           return TK_GL_COLOR4UB;
        if (strcmp(fn, "glBlendFunc") == 0)          return TK_GL_BLEND_FUNC;
        if (strcmp(fn, "glAlphaFunc") == 0)          return TK_GL_ALPHA_FUNC;
        if (strcmp(fn, "glDepthFunc") == 0)          return TK_GL_DEPTH_FUNC;
        if (strcmp(fn, "glDepthMask") == 0)          return TK_GL_DEPTH_MASK;
        if (strcmp(fn, "glCullFace") == 0)           return TK_GL_CULL_FACE;
        if (strcmp(fn, "glShadeModel") == 0)         return TK_GL_SHADE_MODEL;
        if (strcmp(fn, "glPolygonMode") == 0)        return TK_GL_POLYGON_MODE;
        if (strcmp(fn, "glColorMaterial") == 0)      return TK_GL_COLOR_MATERIAL;
        if (strcmp(fn, "glTexParameteri") == 0)      return TK_GL_TEX_PARAM_I;
        if (strcmp(fn, "glTexEnvi") == 0)            return TK_GL_TEX_ENV_I;
        if (strcmp(fn, "glTexEnvf") == 0)            return TK_GL_TEX_ENV_F;
        if (strcmp(fn, "glTexGenf") == 0)            return TK_GL_TEX_GEN_F;
        if (strcmp(fn, "glClearColor") == 0)         return TK_GL_CLEAR_COLOR;
        if (strcmp(fn, "glClear") == 0)              return TK_GL_CLEAR;
        if (strcmp(fn, "glViewport") == 0)           return TK_GL_VIEWPORT;
        if (strcmp(fn, "glScissor") == 0)            return TK_GL_SCISSOR;
        if (strcmp(fn, "glFogi") == 0)               return TK_GL_FOGI;
        if (strcmp(fn, "glFogf") == 0)               return TK_GL_FOGF;
        if (strcmp(fn, "glFogfv") == 0)              return TK_GL_FOGFV;
        if (strcmp(fn, "glLightf") == 0)             return TK_GL_LIGHTF;
        if (strcmp(fn, "glLightfv") == 0)            return TK_GL_LIGHTFV;
        if (strcmp(fn, "glLightModelfv") == 0)       return TK_GL_LIGHTMODELFV;
        if (strcmp(fn, "glMaterialfv") == 0)         return TK_GL_MATERIALFV;
        if (strcmp(fn, "glDrawPixels") == 0)         return TK_GL_DRAW_PIXELS;
        if (strcmp(fn, "glDrawBuffer") == 0)         return TK_GL_DRAW_BUFFER;
        if (strcmp(fn, "glReadBuffer") == 0)         return TK_GL_READ_BUFFER;
        if (strcmp(fn, "glPixelStorei") == 0)        return TK_GL_PIXEL_STORE_I;
        if (strcmp(fn, "glFlush") == 0)              return TK_GL_FLUSH;
        if (strcmp(fn, "glFinish") == 0)             return TK_GL_FINISH;
        if (strcmp(fn, "glBlendEquationEXT") == 0)   return TK_GL_BLEND_EQUATION;
        if (strcmp(fn, "glCompressedTexImage2DARB") == 0) return TK_GL_COMPRESSED_TEX2D;
        return TK_FALLBACK;
    }
    if (_strnicmp(thunk_name, "GDI32", 5) == 0) {
        if (strcmp(fn, "SwapBuffers") == 0)          return TK_SWAP_BUFFERS;
        return TK_FALLBACK;
    }
    if (_strnicmp(thunk_name, "USER32", 6) == 0) {
        if (strcmp(fn, "PeekMessageA") == 0)         return TK_PEEK_MESSAGE_A;
        if (strcmp(fn, "GetCursorPos") == 0)         return TK_GET_CURSOR_POS;
        if (strcmp(fn, "GetAsyncKeyState") == 0)     return TK_GET_ASYNC_KEY_STATE;
        return TK_FALLBACK;
    }
    if (strcmp(fn, "EnterCriticalSection") == 0)     return TK_ENTER_CS;
    if (strcmp(fn, "LeaveCriticalSection") == 0)     return TK_LEAVE_CS;
    if (strcmp(fn, "GetTickCount") == 0 || strcmp(fn, "timeGetTime") == 0) return TK_GET_TICK_COUNT;
    if (strcmp(fn, "QueryPerformanceCounter") == 0)  return TK_QPC;
    if (strcmp(fn, "HeapAlloc") == 0)                return TK_HEAP_ALLOC;
    if (strcmp(fn, "HeapFree") == 0)                 return TK_HEAP_FREE;
    if (strcmp(fn, "HeapReAlloc") == 0)              return TK_HEAP_REALLOC;
    if (strcmp(fn, "HeapSize") == 0)                 return TK_HEAP_SIZE;
    if (strcmp(fn, "ReadFile") == 0)                 return TK_READ_FILE;
    if (strcmp(fn, "SetFilePointer") == 0)           return TK_SET_FILE_POINTER;
    if (strcmp(fn, "Sleep") == 0)                    return TK_SLEEP;
    if (strcmp(fn, "GetLastError") == 0)             return TK_GET_LAST_ERROR;
    if (strcmp(fn, "WaitForSingleObject") == 0)      return TK_WAIT_SINGLE_OBJ;
    return TK_FALLBACK;
}

static void hm2_win32_execute_thunk_cold(Hm2CpuState *c, const char *thunk_name);

void hm2_win32_execute_thunk_op(Hm2CpuState *c, int thunk_op, const char *thunk_name) {
    switch ((Hm2ThunkOp)thunk_op) {
        case TK_COM:                   handle_com_thunk(c, thunk_name + 4); return;
        case TK_GL_BIND_TEXTURE: {
            GLenum tgt = arg32(c, 0);
            GLuint tex = arg32(c, 1);
            if (tgt == GL_TEXTURE_2D) {
                if (tex != 0u) g_last_gen_tex = 0u;
                if (g_gl_bound_tex2d == tex) { stdcall_ret(c, 2, 0); return; }
                g_gl_bound_tex2d = tex;
            }
            glBindTexture(tgt, tex);
            stdcall_ret(c, 2, 0); return;
        }
        case TK_GL_DRAW_ELEMENTS:      glDrawElements(arg32(c,0), (GLsizei)arg32(c,1), arg32(c,2), c->mem_base + arg32(c,3)); if (is_front_draw_buf(g_cur_draw_buf)) g_front_dirty = true; stdcall_ret(c, 4, 0); return;
        case TK_GL_VERTEX_POINTER:     glVertexPointer((GLint)arg32(c,0), arg32(c,1), (GLsizei)arg32(c,2), c->mem_base + arg32(c,3)); stdcall_ret(c, 4, 0); return;
        case TK_GL_TEXCOORD_POINTER:   glTexCoordPointer((GLint)arg32(c,0), arg32(c,1), (GLsizei)arg32(c,2), c->mem_base + arg32(c,3)); stdcall_ret(c, 4, 0); return;
        case TK_GL_NORMAL_POINTER:     glNormalPointer(arg32(c,0), (GLsizei)arg32(c,1), c->mem_base + arg32(c,2)); stdcall_ret(c, 3, 0); return;
        case TK_GL_COLOR_POINTER:      glColorPointer((GLint)arg32(c,0), arg32(c,1), (GLsizei)arg32(c,2), c->mem_base + arg32(c,3)); stdcall_ret(c, 4, 0); return;
        case TK_GL_ENABLE: {
            GLenum cap = arg32(c, 0);
            int8_t *ps = gl_cap_shadow_slot(cap);
            if (ps) { if (*ps == 1) { stdcall_ret(c, 1, 0); return; } *ps = 1; }
            glEnable(cap);
            stdcall_ret(c, 1, 0); return;
        }
        case TK_GL_DISABLE: {
            GLenum cap = arg32(c, 0);
            int8_t *ps = gl_cap_shadow_slot(cap);
            if (ps) { if (*ps == 0) { stdcall_ret(c, 1, 0); return; } *ps = 0; }
            glDisable(cap);
            stdcall_ret(c, 1, 0); return;
        }
        case TK_GL_ENABLE_CLIENT_STATE: {
            GLenum cap = arg32(c, 0);
            if (cap >= 0x8074u && cap <= 0x807Bu) {
                uint32_t k = cap - 0x8074u;
                if (g_gl_client_en[k] == 1) { stdcall_ret(c, 1, 0); return; }
                g_gl_client_en[k] = 1;
            }
            glEnableClientState(cap);
            stdcall_ret(c, 1, 0); return;
        }
        case TK_GL_DISABLE_CLIENT_STATE: {
            GLenum cap = arg32(c, 0);
            if (cap >= 0x8074u && cap <= 0x807Bu) {
                uint32_t k = cap - 0x8074u;
                if (g_gl_client_en[k] == 0) { stdcall_ret(c, 1, 0); return; }
                g_gl_client_en[k] = 0;
            }
            glDisableClientState(cap);
            stdcall_ret(c, 1, 0); return;
        }
        case TK_GL_BEGIN:              glBegin(arg32(c, 0)); stdcall_ret(c, 1, 0); return;
        case TK_GL_END:                glEnd(); if (is_front_draw_buf(g_cur_draw_buf)) g_front_dirty = true; stdcall_ret(c, 0, 0); return;
        case TK_GL_VERTEX3F:           glVertex3f(argf32(c, 0), argf32(c, 1), argf32(c, 2)); stdcall_ret(c, 3, 0); return;
        case TK_GL_VERTEX2F:           glVertex2f(argf32(c, 0), argf32(c, 1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_VERTEX3FV:          glVertex3fv((const GLfloat *)(c->mem_base + arg32(c, 0))); stdcall_ret(c, 1, 0); return;
        case TK_GL_TEXCOORD2F:         glTexCoord2f(argf32(c, 0), argf32(c, 1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_COLOR4F:            glColor4f(argf32(c, 0), argf32(c, 1), argf32(c, 2), argf32(c, 3)); stdcall_ret(c, 4, 0); return;
        case TK_GL_COLOR4UB:           glColor4ub((GLubyte)arg32(c,0), (GLubyte)arg32(c,1), (GLubyte)arg32(c,2), (GLubyte)arg32(c,3)); stdcall_ret(c, 4, 0); return;
        case TK_GL_BLEND_FUNC: {
            GLenum sf = arg32(c, 0), df = arg32(c, 1);
            if (g_gl_blend_src == sf && g_gl_blend_dst == df) { stdcall_ret(c, 2, 0); return; }
            g_gl_blend_src = sf; g_gl_blend_dst = df;
            glBlendFunc(sf, df);
            stdcall_ret(c, 2, 0); return;
        }
        case TK_GL_ALPHA_FUNC:         glAlphaFunc(arg32(c, 0), argf32(c, 1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_DEPTH_FUNC: {
            GLenum dfn = arg32(c, 0);
            if (g_gl_depth_func == dfn) { stdcall_ret(c, 1, 0); return; }
            g_gl_depth_func = dfn;
            glDepthFunc(dfn);
            stdcall_ret(c, 1, 0); return;
        }
        case TK_GL_DEPTH_MASK: {
            uint32_t dm = arg32(c, 0) ? 1u : 0u;
            if (g_gl_depth_msk == dm) { stdcall_ret(c, 1, 0); return; }
            g_gl_depth_msk = dm;
            glDepthMask((GLboolean)dm);
            stdcall_ret(c, 1, 0); return;
        }
        case TK_GL_CULL_FACE: {
            GLenum cm = arg32(c, 0);
            if (g_gl_cull_mode == cm) { stdcall_ret(c, 1, 0); return; }
            g_gl_cull_mode = cm;
            glCullFace(cm);
            stdcall_ret(c, 1, 0); return;
        }
        case TK_GL_SHADE_MODEL: {
            GLenum sm = arg32(c, 0);
            if (g_gl_shade_mdl == sm) { stdcall_ret(c, 1, 0); return; }
            g_gl_shade_mdl = sm;
            glShadeModel(sm);
            stdcall_ret(c, 1, 0); return;
        }
        case TK_GL_BLEND_EQUATION: {
            typedef void (APIENTRY *PFN_glBlendEq)(GLenum);
            static PFN_glBlendEq s_beq = NULL;
            GLenum eq = arg32(c, 0);
            if (g_gl_blend_eq == eq) { stdcall_ret(c, 1, 0); return; }
            g_gl_blend_eq = eq;
            if (!s_beq) s_beq = (PFN_glBlendEq)(void *)wglGetProcAddress("glBlendEquationEXT");
            if (!s_beq) s_beq = (PFN_glBlendEq)(void *)wglGetProcAddress("glBlendEquation");
            if (s_beq) s_beq(eq);
            stdcall_ret(c, 1, 0); return;
        }
        case TK_GL_COMPRESSED_TEX2D: {
            typedef void (APIENTRY *PFN_glCompTex2D)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *);
            static PFN_glCompTex2D s_comp = NULL;
            if (!s_comp) s_comp = (PFN_glCompTex2D)(void *)wglGetProcAddress("glCompressedTexImage2DARB");
            if (!s_comp) s_comp = (PFN_glCompTex2D)(void *)wglGetProcAddress("glCompressedTexImage2D");
            GLenum tgt = arg32(c, 0);
            GLint  lvl = (GLint)arg32(c, 1);
            uint32_t pix = arg32(c, 7);
            if (s_comp) {
                if (tgt == GL_TEXTURE_2D && g_last_gen_tex != 0u) {
                    GLint real_bind = 0;
                    glGetIntegerv(GL_TEXTURE_BINDING_2D, &real_bind);
                    if (real_bind == 0) {
                        /* Workaround RenderOpenGL.dll bug: after glDeleteTextures unbinds the active ID,
                           glGenTextures reuses that same ID and RenderOpenGL's internal cache skips glBindTexture! */
                        glBindTexture(GL_TEXTURE_2D, g_last_gen_tex);
                        g_gl_bound_tex2d = g_last_gen_tex;
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                        g_last_gen_tex = 0u;
                    }
                }
                s_comp(tgt, lvl, arg32(c,2), (GLsizei)arg32(c,3), (GLsizei)arg32(c,4),
                       (GLint)arg32(c,5), (GLsizei)arg32(c,6), pix ? (const void *)(c->mem_base + pix) : NULL);
                if (tgt == GL_TEXTURE_2D) {
                    if (lvl == 0) {
                        glTexParameteri(GL_TEXTURE_2D, 0x813Du /* GL_TEXTURE_MAX_LEVEL */, 0);
                    } else {
                        GLint cur_max = 0;
                        glGetTexParameteriv(GL_TEXTURE_2D, 0x813Du, &cur_max);
                        if (lvl > cur_max) glTexParameteri(GL_TEXTURE_2D, 0x813Du, lvl);
                    }
                }
            }
            stdcall_ret(c, 8, 0); return;
        }
        case TK_GL_POLYGON_MODE:       glPolygonMode(arg32(c, 0), arg32(c, 1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_COLOR_MATERIAL:     glColorMaterial(arg32(c, 0), arg32(c, 1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_TEX_PARAM_I:        glTexParameteri(arg32(c, 0), arg32(c, 1), (GLint)arg32(c, 2)); stdcall_ret(c, 3, 0); return;
        case TK_GL_TEX_ENV_I:          glTexEnvi(arg32(c, 0), arg32(c, 1), (GLint)arg32(c, 2)); stdcall_ret(c, 3, 0); return;
        case TK_GL_TEX_ENV_F:          glTexEnvf(arg32(c, 0), arg32(c, 1), argf32(c, 2)); stdcall_ret(c, 3, 0); return;
        case TK_GL_TEX_GEN_F:          glTexGenf(arg32(c, 0), arg32(c, 1), argf32(c, 2)); stdcall_ret(c, 3, 0); return;
        case TK_GL_CLEAR_COLOR:        glClearColor(argf32(c, 0), argf32(c, 1), argf32(c, 2), argf32(c, 3)); stdcall_ret(c, 4, 0); return;
        case TK_GL_CLEAR:              glClear(arg32(c, 0)); if (is_front_draw_buf(g_cur_draw_buf)) g_front_dirty = true; stdcall_ret(c, 1, 0); return;
        case TK_GL_VIEWPORT:           glViewport((GLint)arg32(c,0), (GLint)arg32(c,1), (GLsizei)arg32(c,2), (GLsizei)arg32(c,3)); stdcall_ret(c, 4, 0); return;
        case TK_GL_SCISSOR:            glScissor((GLint)arg32(c,0), (GLint)arg32(c,1), (GLsizei)arg32(c,2), (GLsizei)arg32(c,3)); stdcall_ret(c, 4, 0); return;
        case TK_GL_MATRIX_MODE:        g_cur_matrix_mode = arg32(c, 0); glMatrixMode(g_cur_matrix_mode); stdcall_ret(c, 1, 0); return;
        case TK_GL_LOAD_IDENTITY:      glLoadIdentity(); stdcall_ret(c, 0, 0); return;
        case TK_GL_LOAD_MATRIXF: {
            const float *m = (const float *)(c->mem_base + arg32(c, 0));
            if (g_cur_matrix_mode == GL_PROJECTION && m[15] == 0.0f && m[0] > 0.0f && m[5] > 0.0f) {
                float mat[16];
                memcpy(mat, m, sizeof(mat));
                if (c->cfg->aspect_mode != HM2_ASPECT_STRETCH) {
                    float orig_ratio = mat[5] / mat[0];
                    float target_ratio = compute_target_aspect(c->cfg);
                    if (fabsf(orig_ratio - 1.3333f) < 0.15f && target_ratio > 1.40f) {
                        mat[0] = mat[5] / target_ratio;
                    }
                }
                memcpy(g_win_last_3d_proj, mat, sizeof(mat));
                g_win_has_3d_proj = true;
                glLoadMatrixf(mat);
            } else {
                if (g_cur_matrix_mode == GL_MODELVIEW && g_win_has_3d_proj) {
                    memcpy(g_win_last_3d_view, m, sizeof(g_win_last_3d_view));
                    g_win_has_3d_view = true;
                }
                glLoadMatrixf(m);
            }
            stdcall_ret(c, 1, 0); return;
        }
        case TK_GL_FOGI:               glFogi(arg32(c, 0), (GLint)arg32(c, 1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_FOGF:               glFogf(arg32(c, 0), argf32(c, 1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_FOGFV:              glFogfv(arg32(c, 0), (const GLfloat *)(c->mem_base + arg32(c, 1))); stdcall_ret(c, 2, 0); return;
        case TK_GL_LIGHTF:             glLightf(arg32(c, 0), arg32(c, 1), argf32(c, 2)); stdcall_ret(c, 3, 0); return;
        case TK_GL_LIGHTFV:            glLightfv(arg32(c, 0), arg32(c, 1), (const GLfloat *)(c->mem_base + arg32(c, 2))); stdcall_ret(c, 3, 0); return;
        case TK_GL_LIGHTMODELFV:       glLightModelfv(arg32(c, 0), (const GLfloat *)(c->mem_base + arg32(c, 1))); stdcall_ret(c, 2, 0); return;
        case TK_GL_MATERIALFV:         glMaterialfv(arg32(c, 0), arg32(c, 1), (const GLfloat *)(c->mem_base + arg32(c, 2))); stdcall_ret(c, 3, 0); return;
        case TK_GL_DRAW_PIXELS:        glDrawPixels((GLsizei)arg32(c,0), (GLsizei)arg32(c,1), arg32(c,2), arg32(c,3), c->mem_base + arg32(c,4)); if (is_front_draw_buf(g_cur_draw_buf)) g_front_dirty = true; stdcall_ret(c, 5, 0); return;
        case TK_GL_DRAW_BUFFER: {
            GLenum mode = arg32(c, 0);
            if (is_front_draw_buf(g_cur_draw_buf) && !is_front_draw_buf(mode)) {
                handle_front_flush(c, true);
            }
            g_cur_draw_buf = mode;
            if (!g_gl_fbo) glDrawBuffer(mode);
            stdcall_ret(c, 1, 0); return;
        }
        case TK_GL_READ_BUFFER:        if (!g_gl_fbo) glReadBuffer(arg32(c, 0)); stdcall_ret(c, 1, 0); return;
        case TK_GL_PIXEL_STORE_I:      glPixelStorei(arg32(c, 0), (GLint)arg32(c, 1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_FLUSH:              glFlush(); handle_front_flush(c, false); stdcall_ret(c, 0, 0); return;
        case TK_GL_FINISH:             glFinish(); handle_front_flush(c, true); stdcall_ret(c, 0, 0); return;
        case TK_SWAP_BUFFERS:          g_gl_bound_tex2d = 0xFFFFFFFFu; handle_swap_buffers(c); stdcall_ret(c, 1, 1u); return;
        case TK_ENTER_CS:              EnterCriticalSection(get_or_init_cs(arg32(c, 0))); stdcall_ret(c, 1, 0); return;
        case TK_LEAVE_CS:              LeaveCriticalSection(get_or_init_cs(arg32(c, 0))); stdcall_ret(c, 1, 0); return;
        case TK_GET_TICK_COUNT:        stdcall_ret(c, 0, (uint32_t)GetTickCount64()); return;
        case TK_QPC: {
            LARGE_INTEGER pc; QueryPerformanceCounter(&pc);
            if (arg32(c, 0)) hm2_w64(c, arg32(c, 0), (uint64_t)pc.QuadPart);
            stdcall_ret(c, 1, 1); return;
        }
        case TK_SLEEP:                 Sleep(arg32(c, 0)); stdcall_ret(c, 1, 0); return;
        case TK_HEAP_ALLOC:            stdcall_ret(c, 3, hm2_rt_arena_alloc(c, arg32(c, 2))); return;
        case TK_HEAP_FREE:             { extern void hm2_rt_arena_free(uint32_t); hm2_rt_arena_free(arg32(c, 2)); stdcall_ret(c, 3, 1); return; }
        case TK_HEAP_REALLOC:          stdcall_ret(c, 4, hm2_rt_arena_realloc(c, arg32(c, 2), arg32(c, 3))); return;
        case TK_HEAP_SIZE:             stdcall_ret(c, 3, hm2_rt_arena_msize(c, arg32(c, 2))); return;
        case TK_READ_FILE: {
            int hi = lookup_handle_idx(arg32(c, 0));
            uint32_t buf = arg32(c, 1), to_read = arg32(c, 2), pread = arg32(c, 3);
            if (hi < 0) { stdcall_ret(c, 5, 0); return; }
            if (is_mem_hdl(g_hdl_kind[hi])) {
                size_t avail = (g_hdl_mem[hi].pos < g_hdl_mem[hi].size) ? (g_hdl_mem[hi].size - g_hdl_mem[hi].pos) : 0;
                size_t n = (to_read < avail) ? to_read : avail;
                if (n && buf) memcpy(c->mem_base + buf, g_hdl_mem[hi].data + g_hdl_mem[hi].pos, n);
                g_hdl_mem[hi].pos += n;
                if (pread) hm2_w32(c, pread, (uint32_t)n);
                stdcall_ret(c, 5, 1); return;
            }
            DWORD rd = 0;
            BOOL ok = ReadFile(g_hdl_win[hi], buf ? (c->mem_base + buf) : NULL, to_read, &rd, NULL);
            if (pread) hm2_w32(c, pread, rd);
            stdcall_ret(c, 5, ok ? 1u : 0u); return;
        }
        case TK_SET_FILE_POINTER: {
            int hi = lookup_handle_idx(arg32(c, 0));
            int32_t dist = (int32_t)arg32(c, 1);
            uint32_t phigh = arg32(c, 2), method = arg32(c, 3);
            if (hi < 0) { stdcall_ret(c, 4, 0xFFFFFFFFu); return; }
            if (is_mem_hdl(g_hdl_kind[hi])) {
                int64_t base = (method == FILE_CURRENT) ? (int64_t)g_hdl_mem[hi].pos : ((method == FILE_END) ? (int64_t)g_hdl_mem[hi].size : 0);
                int64_t np = base + dist;
                if (np < 0) np = 0;
                g_hdl_mem[hi].pos = (size_t)np;
                if (phigh) hm2_w32(c, phigh, 0);
                stdcall_ret(c, 4, (uint32_t)g_hdl_mem[hi].pos); return;
            }
            LONG hi_l = phigh ? (LONG)hm2_r32(c, phigh) : 0;
            DWORD r = SetFilePointer(g_hdl_win[hi], dist, phigh ? &hi_l : NULL, method);
            if (phigh) hm2_w32(c, phigh, (uint32_t)hi_l);
            stdcall_ret(c, 4, r); return;
        }
        case TK_GET_LAST_ERROR:        stdcall_ret(c, 0, GetLastError()); return;
        case TK_PEEK_MESSAGE_A: {
            uint32_t msg32 = arg32(c, 0);
            uint32_t flg   = arg32(c, 4);
            MSG m;
            BOOL has = PeekMessageA(&m, NULL, arg32(c,2), arg32(c,3), flg);
            if (has && msg32) {
                hm2_w32(c, msg32 + 0,  0x00020001u);
                hm2_w32(c, msg32 + 4,  m.message);
                hm2_w32(c, msg32 + 8,  (uint32_t)m.wParam);
                hm2_w32(c, msg32 + 12, (uint32_t)m.lParam);
                hm2_w32(c, msg32 + 16, m.time);
                hm2_w32(c, msg32 + 20, (uint32_t)m.pt.x);
                hm2_w32(c, msg32 + 24, (uint32_t)m.pt.y);
                if (m.message == WM_QUIT) c->halted = true;
            }
            stdcall_ret(c, 5, has ? 1u : 0u); return;
        }
        case TK_GET_CURSOR_POS: {
            POINT pt; GetCursorPos(&pt);
            if (g_game_hwnd) ScreenToClient(g_game_hwnd, &pt);
            win_to_fb_point(c->cfg, &pt.x, &pt.y);
            uint32_t p32 = arg32(c, 0);
            if (p32) { hm2_w32(c, p32, (uint32_t)pt.x); hm2_w32(c, p32 + 4, (uint32_t)pt.y); }
            stdcall_ret(c, 1, 1); return;
        }
        case TK_GET_ASYNC_KEY_STATE:   stdcall_ret(c, 1, (uint32_t)(uint16_t)GetAsyncKeyState((int)arg32(c, 0))); return;
        case TK_WAIT_SINGLE_OBJ: {
            int hi = lookup_handle_idx(arg32(c, 0));
            DWORD res = (hi >= 0 && g_hdl_kind[hi] == HK_WIN_HANDLE) ? WaitForSingleObject(g_hdl_win[hi], arg32(c, 1)) : WAIT_OBJECT_0;
            stdcall_ret(c, 2, res); return;
        }
        default:
            hm2_win32_execute_thunk_cold(c, thunk_name);
            return;
    }
}

/* ============================================================================
 * Cold / Init-Time Win32 / OpenGL / DirectSound / DirectInput8 Thunk Executor
 * ============================================================================ */
static void hm2_win32_execute_thunk_cold(Hm2CpuState *c, const char *thunk_name) {
    const char *bang = strchr(thunk_name, '!');
    const char *fn = bang ? (bang + 1) : thunk_name;

    if (strncmp(thunk_name, "COM!", 4) == 0) {
        handle_com_thunk(c, fn);
        return;
    }

    /* ---------------- OPENGL32.dll (All 64 Glacier Functions) ---------------- */
    if (_strnicmp(thunk_name, "OPENGL32", 8) == 0) {
        if (strcmp(fn, "glBegin") == 0)             { glBegin(arg32(c, 0)); stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "glEnd") == 0)               { glEnd(); stdcall_ret(c, 0, 0); return; }
        if (strcmp(fn, "glVertex3f") == 0)          { glVertex3f(argf32(c, 0), argf32(c, 1), argf32(c, 2)); stdcall_ret(c, 3, 0); return; }
        if (strcmp(fn, "glVertex2f") == 0)          { glVertex2f(argf32(c, 0), argf32(c, 1)); stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "glVertex3fv") == 0)         { glVertex3fv((const GLfloat *)(c->mem_base + arg32(c, 0))); stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "glTexCoord2f") == 0)        { glTexCoord2f(argf32(c, 0), argf32(c, 1)); stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "glColor4f") == 0)           { glColor4f(argf32(c, 0), argf32(c, 1), argf32(c, 2), argf32(c, 3)); stdcall_ret(c, 4, 0); return; }
        if (strcmp(fn, "glColor4ub") == 0)          { glColor4ub((GLubyte)arg32(c,0), (GLubyte)arg32(c,1), (GLubyte)arg32(c,2), (GLubyte)arg32(c,3)); stdcall_ret(c, 4, 0); return; }
        if (strcmp(fn, "glBindTexture") == 0)       { GLenum tgt = arg32(c, 0); GLuint tex = arg32(c, 1); if (tgt == GL_TEXTURE_2D) g_gl_bound_tex2d = tex; glBindTexture(tgt, tex); stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "glGenTextures") == 0) {
            g_gl_bound_tex2d = 0xFFFFFFFFu;
            GLsizei cnt = (GLsizei)arg32(c, 0);
            GLuint *out = (GLuint *)(c->mem_base + arg32(c, 1));
            glGenTextures(cnt, out);
            g_last_gen_tex = (cnt == 1) ? out[0] : 0u;
            stdcall_ret(c, 2, 0); return;
        }
        if (strcmp(fn, "glDeleteTextures") == 0) {
            reset_gl_state_shadow();
            g_last_gen_tex = 0u;
            glDeleteTextures((GLsizei)arg32(c, 0), (const GLuint *)(c->mem_base + arg32(c, 1)));
            stdcall_ret(c, 2, 0); return;
        }
        if (strcmp(fn, "glTexParameteri") == 0)     { glTexParameteri(arg32(c, 0), arg32(c, 1), (GLint)arg32(c, 2)); stdcall_ret(c, 3, 0); return; }
        if (strcmp(fn, "glTexEnvi") == 0)           { glTexEnvi(arg32(c, 0), arg32(c, 1), (GLint)arg32(c, 2)); stdcall_ret(c, 3, 0); return; }
        if (strcmp(fn, "glTexEnvf") == 0)           { glTexEnvf(arg32(c, 0), arg32(c, 1), argf32(c, 2)); stdcall_ret(c, 3, 0); return; }
        if (strcmp(fn, "glTexGenf") == 0)           { glTexGenf(arg32(c, 0), arg32(c, 1), argf32(c, 2)); stdcall_ret(c, 3, 0); return; }
        if (strcmp(fn, "glTexImage2D") == 0) {
            GLenum tgt = arg32(c, 0);
            GLint  lvl = (GLint)arg32(c, 1);
            GLint  ifmt = (GLint)arg32(c, 2);
            GLsizei tw = (GLsizei)arg32(c, 3);
            GLsizei th = (GLsizei)arg32(c, 4);
            GLenum fmt = arg32(c, 6);
            GLenum typ = arg32(c, 7);
            uint32_t pix = arg32(c, 8);
            if (tgt == GL_TEXTURE_2D && g_last_gen_tex != 0u) {
                GLint real_bind = 0;
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &real_bind);
                if (real_bind == 0) {
                    /* Workaround RenderOpenGL.dll bug: after glDeleteTextures unbinds the active ID,
                       glGenTextures reuses that same ID and RenderOpenGL's internal cache skips glBindTexture! */
                    glBindTexture(GL_TEXTURE_2D, g_last_gen_tex);
                    g_gl_bound_tex2d = g_last_gen_tex;
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    g_last_gen_tex = 0u;
                }
            }
            glTexImage2D(tgt, lvl, ifmt, tw, th, (GLint)arg32(c,5), fmt, typ, pix ? (const void *)(c->mem_base + pix) : NULL);
            if (tgt == GL_TEXTURE_2D) {
                if (lvl == 0) {
                    glTexParameteri(GL_TEXTURE_2D, 0x813Du /* GL_TEXTURE_MAX_LEVEL */, 0);
                } else {
                    GLint cur_max = 0;
                    glGetTexParameteriv(GL_TEXTURE_2D, 0x813Du, &cur_max);
                    if (lvl > cur_max) glTexParameteri(GL_TEXTURE_2D, 0x813Du, lvl);
                }
            }
            stdcall_ret(c, 9, 0); return;
        }
        if (strcmp(fn, "glTexSubImage2D") == 0) {
            uint32_t pix = arg32(c, 8);
            glTexSubImage2D(arg32(c,0), (GLint)arg32(c,1), (GLint)arg32(c,2), (GLint)arg32(c,3), (GLsizei)arg32(c,4),
                            (GLsizei)arg32(c,5), arg32(c,6), arg32(c,7), pix ? (const void *)(c->mem_base + pix) : NULL);
            stdcall_ret(c, 9, 0); return;
        }
        if (strcmp(fn, "glEnable") == 0)            { glEnable(arg32(c, 0)); stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "glDisable") == 0)           { glDisable(arg32(c, 0)); stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "glBlendFunc") == 0)         { glBlendFunc(arg32(c, 0), arg32(c, 1)); stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "glAlphaFunc") == 0)         { glAlphaFunc(arg32(c, 0), argf32(c, 1)); stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "glDepthFunc") == 0)         { glDepthFunc(arg32(c, 0)); stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "glDepthMask") == 0)         { glDepthMask((GLboolean)arg32(c, 0)); stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "glCullFace") == 0)          { glCullFace(arg32(c, 0)); stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "glShadeModel") == 0)        { glShadeModel(arg32(c, 0)); stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "glPolygonMode") == 0)       { glPolygonMode(arg32(c, 0), arg32(c, 1)); stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "glColorMaterial") == 0)     { glColorMaterial(arg32(c, 0), arg32(c, 1)); stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "glClearColor") == 0)        { glClearColor(argf32(c, 0), argf32(c, 1), argf32(c, 2), argf32(c, 3)); stdcall_ret(c, 4, 0); return; }
        if (strcmp(fn, "glClear") == 0)             { glClear(arg32(c, 0)); stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "glViewport") == 0)          { glViewport((GLint)arg32(c,0), (GLint)arg32(c,1), (GLsizei)arg32(c,2), (GLsizei)arg32(c,3)); stdcall_ret(c, 4, 0); return; }
        if (strcmp(fn, "glScissor") == 0)           { glScissor((GLint)arg32(c,0), (GLint)arg32(c,1), (GLsizei)arg32(c,2), (GLsizei)arg32(c,3)); stdcall_ret(c, 4, 0); return; }
        if (strcmp(fn, "glMatrixMode") == 0)        { g_cur_matrix_mode = arg32(c, 0); glMatrixMode(g_cur_matrix_mode); stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "glLoadIdentity") == 0)      { glLoadIdentity(); stdcall_ret(c, 0, 0); return; }
        if (strcmp(fn, "glLoadMatrixf") == 0) {
            const float *m = (const float *)(c->mem_base + arg32(c, 0));
            if (g_cur_matrix_mode == GL_PROJECTION && c->cfg->aspect_mode != HM2_ASPECT_STRETCH && m[15] == 0.0f && m[0] > 0.0f && m[5] > 0.0f) {
                /* Automatic Hor+ Widescreen FOV correction on 3D perspective matrices! */
                float mat[16];
                memcpy(mat, m, sizeof(mat));
                float orig_ratio = mat[5] / mat[0];
                float target_ratio = compute_target_aspect(c->cfg);
                if (fabsf(orig_ratio - 1.3333f) < 0.15f && target_ratio > 1.40f) {
                    mat[0] = mat[5] / target_ratio;
                }
                glLoadMatrixf(mat);
            } else {
                glLoadMatrixf(m);
            }
            stdcall_ret(c, 1, 0); return;
        }
        if (strcmp(fn, "glFrustum") == 0) {
            double l = argf64_slot(c, 0), r = argf64_slot(c, 2), b = argf64_slot(c, 4),
                   t = argf64_slot(c, 6), zn = argf64_slot(c, 8), zf = argf64_slot(c, 10);
            if (c->cfg->aspect_mode != HM2_ASPECT_STRETCH) {
                double aspect = (double)compute_target_aspect(c->cfg);
                double half_h = (t - b) * 0.5;
                double cx = (r + l) * 0.5;
                if (fabs((r - l) / (t - b) - 1.3333) < 0.15 && aspect > 1.4) {
                    l = cx - half_h * aspect;
                    r = cx + half_h * aspect;
                }
            }
            glFrustum(l, r, b, t, zn, zf);
            stdcall_ret(c, 12, 0); return;
        }
        if (strcmp(fn, "glOrtho") == 0) {
            double l = argf64_slot(c, 0), r = argf64_slot(c, 2), b = argf64_slot(c, 4),
                   t = argf64_slot(c, 6), zn = argf64_slot(c, 8), zf = argf64_slot(c, 10);
            glOrtho(l, r, b, t, zn, zf);
            stdcall_ret(c, 12, 0); return;
        }
        if (strcmp(fn, "glEnableClientState") == 0)  { glEnableClientState(arg32(c, 0)); stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "glDisableClientState") == 0) { glDisableClientState(arg32(c, 0)); stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "glVertexPointer") == 0)      { glVertexPointer((GLint)arg32(c,0), arg32(c,1), (GLsizei)arg32(c,2), c->mem_base + arg32(c,3)); stdcall_ret(c, 4, 0); return; }
        if (strcmp(fn, "glNormalPointer") == 0)      { glNormalPointer(arg32(c,0), (GLsizei)arg32(c,1), c->mem_base + arg32(c,2)); stdcall_ret(c, 3, 0); return; }
        if (strcmp(fn, "glColorPointer") == 0)       { glColorPointer((GLint)arg32(c,0), arg32(c,1), (GLsizei)arg32(c,2), c->mem_base + arg32(c,3)); stdcall_ret(c, 4, 0); return; }
        if (strcmp(fn, "glTexCoordPointer") == 0)    { glTexCoordPointer((GLint)arg32(c,0), arg32(c,1), (GLsizei)arg32(c,2), c->mem_base + arg32(c,3)); stdcall_ret(c, 4, 0); return; }
        if (strcmp(fn, "glDrawElements") == 0)       { glDrawElements(arg32(c,0), (GLsizei)arg32(c,1), arg32(c,2), c->mem_base + arg32(c,3)); stdcall_ret(c, 4, 0); return; }
        if (strcmp(fn, "glFogi") == 0)               { glFogi(arg32(c, 0), (GLint)arg32(c, 1)); stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "glFogf") == 0)               { glFogf(arg32(c, 0), argf32(c, 1)); stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "glFogfv") == 0)              { glFogfv(arg32(c, 0), (const GLfloat *)(c->mem_base + arg32(c, 1))); stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "glLightf") == 0)             { glLightf(arg32(c, 0), arg32(c, 1), argf32(c, 2)); stdcall_ret(c, 3, 0); return; }
        if (strcmp(fn, "glLightfv") == 0)            { glLightfv(arg32(c, 0), arg32(c, 1), (const GLfloat *)(c->mem_base + arg32(c, 2))); stdcall_ret(c, 3, 0); return; }
        if (strcmp(fn, "glLightModelfv") == 0)       { glLightModelfv(arg32(c, 0), (const GLfloat *)(c->mem_base + arg32(c, 1))); stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "glMaterialfv") == 0)         { glMaterialfv(arg32(c, 0), arg32(c, 1), (const GLfloat *)(c->mem_base + arg32(c, 2))); stdcall_ret(c, 3, 0); return; }
        if (strcmp(fn, "glRasterPos2i") == 0)        { glRasterPos2i((GLint)arg32(c, 0), (GLint)arg32(c, 1)); stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "glDrawPixels") == 0)         { glDrawPixels((GLsizei)arg32(c,0), (GLsizei)arg32(c,1), arg32(c,2), arg32(c,3), c->mem_base + arg32(c,4)); stdcall_ret(c, 5, 0); return; }
        if (strcmp(fn, "glReadPixels") == 0)         { glReadPixels((GLint)arg32(c,0), (GLint)arg32(c,1), (GLsizei)arg32(c,2), (GLsizei)arg32(c,3), arg32(c,4), arg32(c,5), c->mem_base + arg32(c,6)); stdcall_ret(c, 7, 0); return; }
        if (strcmp(fn, "glDrawBuffer") == 0)         { if (!g_gl_fbo) glDrawBuffer(arg32(c, 0)); stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "glReadBuffer") == 0)         { if (!g_gl_fbo) glReadBuffer(arg32(c, 0)); stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "glPixelStorei") == 0)        { glPixelStorei(arg32(c, 0), (GLint)arg32(c, 1)); stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "glFlush") == 0)              { glFlush(); stdcall_ret(c, 0, 0); return; }
        if (strcmp(fn, "glFinish") == 0)             { glFinish(); stdcall_ret(c, 0, 0); return; }
        if (strcmp(fn, "glCompressedTexImage2DARB") == 0) {
            typedef void (APIENTRY *PFN_glCompTex2D)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *);
            static PFN_glCompTex2D s_comp = NULL;
            if (!s_comp) s_comp = (PFN_glCompTex2D)(void *)wglGetProcAddress("glCompressedTexImage2DARB");
            if (!s_comp) s_comp = (PFN_glCompTex2D)(void *)wglGetProcAddress("glCompressedTexImage2D");
            uint32_t pix = arg32(c, 7);
            if (s_comp) {
                s_comp(arg32(c,0), (GLint)arg32(c,1), arg32(c,2), (GLsizei)arg32(c,3), (GLsizei)arg32(c,4),
                       (GLint)arg32(c,5), (GLsizei)arg32(c,6), pix ? (const void *)(c->mem_base + pix) : NULL);
            }
            stdcall_ret(c, 8, 0); return;
        }
        if (strcmp(fn, "glBlendEquationEXT") == 0) {
            typedef void (APIENTRY *PFN_glBlendEq)(GLenum);
            static PFN_glBlendEq s_beq = NULL;
            if (!s_beq) s_beq = (PFN_glBlendEq)(void *)wglGetProcAddress("glBlendEquationEXT");
            if (!s_beq) s_beq = (PFN_glBlendEq)(void *)wglGetProcAddress("glBlendEquation");
            if (s_beq) s_beq(arg32(c, 0));
            stdcall_ret(c, 1, 0); return;
        }
        if (strcmp(fn, "glGetIntegerv") == 0) {
            GLenum pname = arg32(c, 0);
            GLint *dst = (GLint *)(c->mem_base + arg32(c, 1));
            if (pname == 0x86A2 /* GL_NUM_COMPRESSED_TEXTURE_FORMATS_ARB */) {
                if (dst) *dst = 4;
            } else if (pname == 0x86A3 /* GL_COMPRESSED_TEXTURE_FORMATS_ARB */) {
                if (dst) { dst[0] = 0x83F0; dst[1] = 0x83F1; dst[2] = 0x83F2; dst[3] = 0x83F3; }
            } else if (dst) {
                glGetIntegerv(pname, dst);
            }
            stdcall_ret(c, 2, 0); return;
        }
        if (strcmp(fn, "glGetString") == 0) {
            GLenum sname = arg32(c, 0);
            uint32_t *slot = &g_gl_str_vendor;
            if (sname == GL_RENDERER) slot = &g_gl_str_renderer;
            else if (sname == GL_VERSION) slot = &g_gl_str_version;
            else if (sname == GL_EXTENSIONS) slot = &g_gl_str_exts;
            if (*slot == 0) {
                /* Expose hardware S3TC/DXT compression + anisotropic filtering (cuts VRAM 6-8x & eliminates software DXT decode!) */
                const char *val = (sname == GL_EXTENSIONS)
                    ? "GL_EXT_bgra GL_ARB_texture_compression GL_EXT_texture_compression_s3tc GL_EXT_texture_filter_anisotropic GL_EXT_texture_env_add GL_EXT_blend_subtract "
                    : (const char *)glGetString(sname);
                if (!val) val = "OpenGL 3.3+ x64";
                size_t sl = strlen(val) + 1;
                *slot = hm2_rt_arena_alloc(c, (uint32_t)sl);
                memcpy(c->mem_base + *slot, val, sl);
            }
            stdcall_ret(c, 1, *slot); return;
        }
        if (strcmp(fn, "wglCreateContext") == 0) {
            HDC target_dc = (c->cfg->render_api == HM2_RENDER_OPENGL) ? g_game_hdc : g_gl_hdc;
            if (!g_gl_hglrc && target_dc) g_gl_hglrc = wglCreateContext(target_dc);
            stdcall_ret(c, 1, 0x00C00001u); return;
        }
        if (strcmp(fn, "wglMakeCurrent") == 0) {
            reset_gl_state_shadow();
            HDC target_dc = (c->cfg->render_api == HM2_RENDER_OPENGL) ? g_game_hdc : g_gl_hdc;
            BOOL ok = (target_dc && g_gl_hglrc) ? wglMakeCurrent(target_dc, g_gl_hglrc) : TRUE;
            bool need_fbo = true;
            if (ok && need_fbo && g_gl_fbo == 0 && g_gl_hglrc) {
                typedef void (APIENTRY *PFN_glGenFB)(GLsizei, GLuint *);
                typedef void (APIENTRY *PFN_glBindFB)(GLenum, GLuint);
                typedef void (APIENTRY *PFN_glGenRB)(GLsizei, GLuint *);
                typedef void (APIENTRY *PFN_glBindRB)(GLenum, GLuint);
                typedef void (APIENTRY *PFN_glRBStorage)(GLenum, GLenum, GLsizei, GLsizei);
                typedef void (APIENTRY *PFN_glFBRB)(GLenum, GLenum, GLenum, GLuint);
                typedef GLenum (APIENTRY *PFN_glCheckFB)(GLenum);
                PFN_glGenFB     pGenFB   = (PFN_glGenFB)(void *)wglGetProcAddress("glGenFramebuffers");
                PFN_glBindFB    pBindFB  = (PFN_glBindFB)(void *)wglGetProcAddress("glBindFramebuffer");
                PFN_glGenRB     pGenRB   = (PFN_glGenRB)(void *)wglGetProcAddress("glGenRenderbuffers");
                PFN_glBindRB    pBindRB  = (PFN_glBindRB)(void *)wglGetProcAddress("glBindRenderbuffer");
                PFN_glRBStorage pRBStor  = (PFN_glRBStorage)(void *)wglGetProcAddress("glRenderbufferStorage");
                PFN_glFBRB      pFBRB    = (PFN_glFBRB)(void *)wglGetProcAddress("glFramebufferRenderbuffer");
                PFN_glCheckFB   pCheckFB = (PFN_glCheckFB)(void *)wglGetProcAddress("glCheckFramebufferStatus");
                if (pGenFB && pBindFB && pGenRB && pBindRB && pRBStor && pFBRB) {
                    pGenFB(1, &g_gl_fbo);
                    pBindFB(0x8D40 /* GL_FRAMEBUFFER */, g_gl_fbo);
                    pGenRB(1, &g_gl_rbo_color);

                    bool interop_ok = false;
                    if (c->cfg->render_api == HM2_RENDER_D3D11 && g_presenter_gfx && pCheckFB) {
                        g_pfnDXOpenDev    = (PFN_wglDXOpenDeviceNV)(void *)wglGetProcAddress("wglDXOpenDeviceNV");
                        g_pfnDXCloseDev   = (PFN_wglDXCloseDeviceNV)(void *)wglGetProcAddress("wglDXCloseDeviceNV");
                        g_pfnDXRegObj     = (PFN_wglDXRegisterObjectNV)(void *)wglGetProcAddress("wglDXRegisterObjectNV");
                        g_pfnDXUnregObj   = (PFN_wglDXUnregisterObjectNV)(void *)wglGetProcAddress("wglDXUnregisterObjectNV");
                        g_pfnDXLockObjs   = (PFN_wglDXLockObjectsNV)(void *)wglGetProcAddress("wglDXLockObjectsNV");
                        g_pfnDXUnlockObjs = (PFN_wglDXUnlockObjectsNV)(void *)wglGetProcAddress("wglDXUnlockObjectsNV");
                        if (g_pfnDXOpenDev && g_pfnDXRegObj && g_pfnDXLockObjs && g_pfnDXUnlockObjs) {
                            void *d3d_dev = NULL, *d3d_tex = NULL;
                            if (hm2_gfx_d3d11_create_interop_tex(g_presenter_gfx, g_fb_w, g_fb_h, &g_dx_interop_tex_id, &d3d_dev, &d3d_tex)) {
                                g_dx_interop_dev = g_pfnDXOpenDev(d3d_dev);
                                if (g_dx_interop_dev) {
                                    g_dx_interop_obj = g_pfnDXRegObj(g_dx_interop_dev, d3d_tex, g_gl_rbo_color,
                                                                     0x8D41 /* GL_RENDERBUFFER */, 0x0002 /* WGL_ACCESS_READ_WRITE_NV */);
                                    if (g_dx_interop_obj && g_pfnDXLockObjs(g_dx_interop_dev, 1, &g_dx_interop_obj)) {
                                        g_dx_interop_locked = true;
                                        pFBRB(0x8D40, 0x8CE0 /* GL_COLOR_ATTACHMENT0 */, 0x8D41, g_gl_rbo_color);
                                        pGenRB(1, &g_gl_rbo_depth);
                                        pBindRB(0x8D41, g_gl_rbo_depth);
                                        pRBStor(0x8D41, 0x88F0 /* GL_DEPTH24_STENCIL8 */, g_fb_w, g_fb_h);
                                        pFBRB(0x8D40, 0x821A /* GL_DEPTH_STENCIL_ATTACHMENT */, 0x8D41, g_gl_rbo_depth);
                                        if (pCheckFB(0x8D40) == 0x8CD5 /* GL_FRAMEBUFFER_COMPLETE */) {
                                            interop_ok = true;
                                        } else {
                                            g_pfnDXUnlockObjs(g_dx_interop_dev, 1, &g_dx_interop_obj);
                                            g_dx_interop_locked = false;
                                            if (g_pfnDXUnregObj) g_pfnDXUnregObj(g_dx_interop_dev, g_dx_interop_obj);
                                            g_dx_interop_obj = NULL;
                                            if (g_pfnDXCloseDev) g_pfnDXCloseDev(g_dx_interop_dev);
                                            g_dx_interop_dev = NULL;
                                        }
                                    }
                                }
                            }
                        }
                    }

                    if (!interop_ok) {
                        pBindRB(0x8D41 /* GL_RENDERBUFFER */, g_gl_rbo_color);
                        pRBStor(0x8D41, 0x8058 /* GL_RGBA8 */, g_fb_w, g_fb_h);
                        pFBRB(0x8D40, 0x8CE0 /* GL_COLOR_ATTACHMENT0 */, 0x8D41, g_gl_rbo_color);
                        if (!g_gl_rbo_depth) pGenRB(1, &g_gl_rbo_depth);
                        pBindRB(0x8D41, g_gl_rbo_depth);
                        pRBStor(0x8D41, 0x88F0 /* GL_DEPTH24_STENCIL8 */, g_fb_w, g_fb_h);
                        pFBRB(0x8D40, 0x821A /* GL_DEPTH_STENCIL_ATTACHMENT */, 0x8D41, g_gl_rbo_depth);
                    }
                }
            }
            stdcall_ret(c, 2, ok ? 1u : 0u); return;
        }
        if (strcmp(fn, "wglDeleteContext") == 0)     { stdcall_ret(c, 1, 1u); return; }
        if (strcmp(fn, "wglGetProcAddress") == 0) {
            uint32_t p32 = arg32(c, 0);
            const char *proc = p32 ? (const char *)(c->mem_base + p32) : "";
            if (strcmp(proc, "glCompressedTexImage2DARB") == 0 || strcmp(proc, "glCompressedTexImage2D") == 0) {
                stdcall_ret(c, 1, hm2_rt_register_thunk("OPENGL32.dll!glCompressedTexImage2DARB"));
                return;
            }
            if (strcmp(proc, "glBlendEquationEXT") == 0 || strcmp(proc, "glBlendEquation") == 0) {
                stdcall_ret(c, 1, hm2_rt_register_thunk("OPENGL32.dll!glBlendEquationEXT"));
                return;
            }
            stdcall_ret(c, 1, 0u); return;
        }
    }

    /* ---------------- GDI32.dll ---------------- */
    if (_strnicmp(thunk_name, "GDI32", 5) == 0) {
        if (strcmp(fn, "GetStockObject") == 0)      { stdcall_ret(c, 1, 0x00030001u); return; }
        if (strcmp(fn, "ChoosePixelFormat") == 0)   { stdcall_ret(c, 2, 1u); return; }
        if (strcmp(fn, "DescribePixelFormat") == 0) {
            uint32_t ppfd = arg32(c, 3);
            if (ppfd) {
                PIXELFORMATDESCRIPTOR pfd;
                memset(&pfd, 0, sizeof(pfd));
                pfd.nSize = sizeof(pfd); pfd.nVersion = 1;
                pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
                pfd.iPixelType = PFD_TYPE_RGBA; pfd.cColorBits = 32; pfd.cDepthBits = 24; pfd.cStencilBits = 8;
                memcpy(c->mem_base + ppfd, &pfd, sizeof(pfd));
            }
            stdcall_ret(c, 4, 1u); return;
        }
        if (strcmp(fn, "GetPixelFormat") == 0)      { stdcall_ret(c, 1, 1u); return; }
        if (strcmp(fn, "SetPixelFormat") == 0)      { stdcall_ret(c, 3, 1u); return; }
        if (strcmp(fn, "SetDeviceGammaRamp") == 0)  { stdcall_ret(c, 2, 1u); return; }
        if (strcmp(fn, "GetDeviceCaps") == 0) {
            int cap = (int)arg32(c, 1);
            int val = (cap == BITSPIXEL) ? 32 : ((cap == HORZRES) ? g_fb_w : ((cap == VERTRES) ? g_fb_h : 1));
            stdcall_ret(c, 2, (uint32_t)val); return;
        }
        if (strcmp(fn, "SwapBuffers") == 0) {
            g_gl_bound_tex2d = 0xFFFFFFFFu;
            handle_swap_buffers(c);
            stdcall_ret(c, 1, 1u); return;
        }
    }

    /* ---------------- DINPUT8.dll / DSOUND.dll / EAX.DLL / ADVAPI32.dll ---------------- */
    if (_strnicmp(thunk_name, "DINPUT8", 7) == 0) {
        /* DirectInput8Create(hinst, dwVersion, riidltf, ppvOut, punkOuter) */
        uint32_t ppv = arg32(c, 3);
        uint32_t di_obj = create_com_obj(c, g_vt_dinput8, 0, 0);
        if (ppv) hm2_w32(c, ppv, di_obj);
        stdcall_ret(c, 5, 0);
        return;
    }
    if (_strnicmp(thunk_name, "DSOUND", 6) == 0 || _strnicmp(thunk_name, "EAX", 3) == 0) {
        if (strcmp(fn, "ord_2") == 0 || strcmp(fn, "DirectSoundEnumerateA") == 0) {
            uint32_t cb_va = arg32(c, 0), ctx = arg32(c, 1);
            if (cb_va) {
                uint32_t dstr = hm2_rt_arena_alloc(c, 64);
                memcpy(c->mem_base + dstr, "Primary Sound Driver", 21);
                uint32_t args[4] = { 0u, dstr, dstr, ctx };
                hm2_rt_invoke_stdcall_callback(c, cb_va, 4, args);
            }
            stdcall_ret(c, 2, 0); return;
        }
        /* EAXDirectSoundCreate8 (ord_6) / DirectSoundCreate / DirectSoundCreate8 (3 args) */
        uint32_t ppds = arg32(c, 1);
        ensure_host_ds8_ready();
        uint32_t ds_obj = create_com_obj(c, g_vt_dsound8, 0, 0);
        if (ppds) hm2_w32(c, ppds, ds_obj);
        stdcall_ret(c, 3, 0);
        return;
    }
    if (_strnicmp(thunk_name, "ADVAPI32", 8) == 0) {
        if (strcmp(fn, "RegOpenKeyExA") == 0)   { if (arg32(c,4)) hm2_w32(c, arg32(c,4), 0x5001u); stdcall_ret(c, 5, 0); return; }
        if (strcmp(fn, "RegCreateKeyExA") == 0) { if (arg32(c,7)) hm2_w32(c, arg32(c,7), 0x5001u); stdcall_ret(c, 9, 0); return; }
        if (strcmp(fn, "RegQueryValueExA") == 0){ stdcall_ret(c, 6, 2u /* ERROR_FILE_NOT_FOUND */); return; }
        if (strcmp(fn, "RegCloseKey") == 0)     { stdcall_ret(c, 1, 0); return; }
    }

    /* ---------------- USER32.dll ---------------- */
    if (_strnicmp(thunk_name, "USER32", 6) == 0) {
        if (strcmp(fn, "RegisterClassExA") == 0) {
            uint32_t wcx = arg32(c, 0);
            if (wcx) g_guest_wndproc_va = hm2_r32(c, wcx + 8);
            stdcall_ret(c, 1, 0xC001u); return;
        }
        if (strcmp(fn, "GetClassInfoExA") == 0) { stdcall_ret(c, 3, 0); return; }
        if (strcmp(fn, "UnregisterClassA") == 0){ stdcall_ret(c, 2, 1); return; }
        if (strcmp(fn, "CreateWindowExA") == 0) {
            if (!g_game_hwnd) {
                WNDCLASSEXA wc;
                memset(&wc, 0, sizeof(wc));
                wc.cbSize        = sizeof(wc);
                wc.style         = CS_OWNDC | CS_HREDRAW | CS_VREDRAW;
                wc.lpfnWndProc   = host_game_wndproc;
                wc.hInstance     = GetModuleHandleA(NULL);
                wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
                wc.lpszClassName = "Hm2NativeGameWnd";
                RegisterClassExA(&wc);

                DWORD wstyle = (c->cfg->window_mode == HM2_WIN_WINDOWED) ? WS_OVERLAPPEDWINDOW : WS_POPUP;
                if (c->cfg->window_mode == HM2_WIN_WINDOWED) {
                    g_win_w = g_fb_w;
                    g_win_h = g_fb_h;
                } else {
                    g_win_w = GetSystemMetrics(SM_CXSCREEN);
                    g_win_h = GetSystemMetrics(SM_CYSCREEN);
                }
                RECT rc = { 0, 0, g_win_w, g_win_h };
                if (wstyle == WS_OVERLAPPEDWINDOW) AdjustWindowRect(&rc, wstyle, FALSE);
                int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
                int wx = (c->cfg->window_mode == HM2_WIN_WINDOWED) ? ((GetSystemMetrics(SM_CXSCREEN) - ww) / 2) : 0;
                int wy = (c->cfg->window_mode == HM2_WIN_WINDOWED) ? ((GetSystemMetrics(SM_CYSCREEN) - wh) / 2) : 0;

                g_game_hwnd = CreateWindowExA(0, wc.lpszClassName, "Hitman 2: Silent Assassin (x64 Recomp)",
                                              wstyle | WS_VISIBLE, wx, wy, ww, wh, NULL, NULL, wc.hInstance, NULL);
                g_game_hdc  = GetDC(g_game_hwnd);

                /* Register modern Windows Raw Input mouse for infinite 360-degree camera rotation */
                RAWINPUTDEVICE rid = { 0x01 /* HID_USAGE_PAGE_GENERIC */, 0x02 /* HID_USAGE_GENERIC_MOUSE */, 0, g_game_hwnd };
                RegisterRawInputDevices(&rid, 1, sizeof(rid));

                PIXELFORMATDESCRIPTOR pfd;
                memset(&pfd, 0, sizeof(pfd));
                pfd.nSize = sizeof(pfd); pfd.nVersion = 1;
                pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
                pfd.iPixelType = PFD_TYPE_RGBA; pfd.cColorBits = 32; pfd.cDepthBits = 24; pfd.cStencilBits = 8;

                if (c->cfg->render_api == HM2_RENDER_OPENGL) {
                    int pf = ChoosePixelFormat(g_game_hdc, &pfd);
                    SetPixelFormat(g_game_hdc, pf, &pfd);
                } else {
                    /* Create offscreen OpenGL raster host + visible D3D11 or Vulkan Swapchain on g_game_hwnd! */
                    g_gl_hidden_hwnd = CreateWindowExA(0, wc.lpszClassName, "Hm2GLOffscreen", WS_POPUP,
                                                       -4000, -4000, g_fb_w, g_fb_h, NULL, NULL, wc.hInstance, NULL);
                    g_gl_hdc = GetDC(g_gl_hidden_hwnd);
                    int pf = ChoosePixelFormat(g_gl_hdc, &pfd);
                    SetPixelFormat(g_gl_hdc, pf, &pfd);
                    g_presenter_gfx = hm2_gfx_create(g_game_hwnd, g_win_w, g_win_h, c->cfg->render_api);
                }
                if (g_host_ds8) IDirectSound8_SetCooperativeLevel(g_host_ds8, g_game_hwnd, DSSCL_PRIORITY);
            }
            stdcall_ret(c, 12, 0x00020001u); return;
        }
        if (strcmp(fn, "DestroyWindow") == 0)   { stdcall_ret(c, 1, 1); return; }
        if (strcmp(fn, "ShowWindow") == 0)      { if (g_game_hwnd) ShowWindow(g_game_hwnd, SW_SHOW); stdcall_ret(c, 2, 1); return; }
        if (strcmp(fn, "SetForegroundWindow") == 0) { if (g_game_hwnd) SetForegroundWindow(g_game_hwnd); stdcall_ret(c, 1, 1); return; }
        if (strcmp(fn, "SetFocus") == 0)        { stdcall_ret(c, 1, 0x00020001u); return; }
        if (strcmp(fn, "GetDesktopWindow") == 0){ stdcall_ret(c, 0, 0x00020000u); return; }
        if (strcmp(fn, "GetActiveWindow") == 0) { stdcall_ret(c, 0, 0x00020001u); return; }
        if (strcmp(fn, "GetLastActivePopup") == 0) { stdcall_ret(c, 1, arg32(c, 0)); return; }
        if (strcmp(fn, "GetParent") == 0)       { stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "FindWindowA") == 0)     { stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "GetDC") == 0 || strcmp(fn, "GetWindowDC") == 0) { stdcall_ret(c, 1, 0x00040001u); return; }
        if (strcmp(fn, "ReleaseDC") == 0)       { stdcall_ret(c, 2, 1); return; }
        if (strcmp(fn, "GetClientRect") == 0 || strcmp(fn, "GetWindowRect") == 0) {
            uint32_t rc = arg32(c, 1);
            if (rc) { hm2_w32(c, rc, 0); hm2_w32(c, rc+4, 0); hm2_w32(c, rc+8, (uint32_t)g_fb_w); hm2_w32(c, rc+12, (uint32_t)g_fb_h); }
            stdcall_ret(c, 2, 1); return;
        }
        if (strcmp(fn, "AdjustWindowRectEx") == 0) { stdcall_ret(c, 4, 1); return; }
        if (strcmp(fn, "MoveWindow") == 0)      { stdcall_ret(c, 6, 1); return; }
        if (strcmp(fn, "SetWindowPos") == 0)    { stdcall_ret(c, 7, 1); return; }
        if (strcmp(fn, "SetWindowTextA") == 0)  { stdcall_ret(c, 2, 1); return; }
        if (strcmp(fn, "SetWindowLongA") == 0) {
            int idx = (int)arg32(c, 1);
            uint32_t val = arg32(c, 2);
            uint32_t prev = (idx == -4 /* GWL_WNDPROC */) ? g_guest_wndproc_va : 0;
            if (idx == -4 && val) g_guest_wndproc_va = val;
            stdcall_ret(c, 3, prev); return;
        }
        if (strcmp(fn, "GetWindowLongA") == 0)  { stdcall_ret(c, 2, (arg32(c,1) == (uint32_t)-4) ? g_guest_wndproc_va : (uint32_t)WS_POPUP); return; }
        if (strcmp(fn, "DefWindowProcA") == 0) {
            /* MUST call real DefWindowProcA on g_game_hwnd so WM_PAINT validates the update region! */
            LRESULT lr = g_game_hwnd ? DefWindowProcA(g_game_hwnd, arg32(c, 1), arg32(c, 2), (LPARAM)(int32_t)arg32(c, 3)) : 0;
            stdcall_ret(c, 4, (uint32_t)lr); return;
        }
        if (strcmp(fn, "GetSystemMetrics") == 0) {
            int idx = (int)arg32(c, 0);
            int val = (idx == SM_CXSCREEN) ? g_fb_w : ((idx == SM_CYSCREEN) ? g_fb_h : GetSystemMetrics(idx));
            stdcall_ret(c, 1, (uint32_t)val); return;
        }
        if (strcmp(fn, "SystemParametersInfoA") == 0) { stdcall_ret(c, 4, 1); return; }
        if (strcmp(fn, "EnumDisplaySettingsA") == 0) {
            uint32_t modeNum = arg32(c, 1), devm = arg32(c, 2);
            if (modeNum > 4) { stdcall_ret(c, 3, 0); return; }
            if (devm) {
                memset(c->mem_base + devm, 0, 156);
                hm2_w16(c, devm + 36, 156);
                hm2_w32(c, devm + 104, 32); /* dmBitsPerPel */
                hm2_w32(c, devm + 108, (uint32_t)g_fb_w);
                hm2_w32(c, devm + 112, (uint32_t)g_fb_h);
                hm2_w32(c, devm + 120, 60); /* dmDisplayFrequency */
            }
            stdcall_ret(c, 3, 1); return;
        }
        if (strcmp(fn, "ChangeDisplaySettingsA") == 0) { stdcall_ret(c, 2, 0 /* DISP_CHANGE_SUCCESSFUL */); return; }
        if (strcmp(fn, "LoadCursorA") == 0 || strcmp(fn, "LoadIconA") == 0) { stdcall_ret(c, 2, 0x00050001u); return; }
        if (strcmp(fn, "GetCursor") == 0 || strcmp(fn, "SetCursor") == 0) { stdcall_ret(c, (strcmp(fn,"SetCursor")==0)?1:0, 0x00050001u); return; }
        if (strcmp(fn, "ShowCursor") == 0)      { int sh = (int)arg32(c, 0); ShowCursor(sh); stdcall_ret(c, 1, sh ? 1u : (uint32_t)-1); return; }
        if (strcmp(fn, "SetCapture") == 0)      { g_mouse_captured = true; stdcall_ret(c, 1, 0x00020001u); return; }
        if (strcmp(fn, "ReleaseCapture") == 0)  { g_mouse_captured = false; stdcall_ret(c, 0, 1); return; }
        if (strcmp(fn, "ClipCursor") == 0) {
            if (g_game_hwnd && GetForegroundWindow() == g_game_hwnd) {
                update_cursor_clip(g_game_hwnd, arg32(c, 0) != 0);
            }
            stdcall_ret(c, 1, 1); return;
        }
        if (strcmp(fn, "GetCursorPos") == 0) {
            POINT pt; GetCursorPos(&pt);
            if (g_game_hwnd) ScreenToClient(g_game_hwnd, &pt);
            win_to_fb_point(c->cfg, &pt.x, &pt.y);
            uint32_t p32 = arg32(c, 0);
            if (p32) { hm2_w32(c, p32, (uint32_t)pt.x); hm2_w32(c, p32 + 4, (uint32_t)pt.y); }
            stdcall_ret(c, 1, 1); return;
        }
        if (strcmp(fn, "SetCursorPos") == 0) {
            POINT pt = { (LONG)arg32(c, 0), (LONG)arg32(c, 1) };
            g_last_mouse_pt = pt;
            fb_to_win_point(c->cfg, &pt.x, &pt.y);
            if (g_game_hwnd) ClientToScreen(g_game_hwnd, &pt);
            SetCursorPos(pt.x, pt.y);
            stdcall_ret(c, 2, 1); return;
        }
        if (strcmp(fn, "ScreenToClient") == 0 || strcmp(fn, "ClientToScreen") == 0) { stdcall_ret(c, 2, 1); return; }
        if (strcmp(fn, "GetAsyncKeyState") == 0){ stdcall_ret(c, 1, (uint32_t)(uint16_t)GetAsyncKeyState((int)arg32(c, 0))); return; }
        if (strcmp(fn, "GetKeyboardState") == 0){ GetKeyboardState(c->mem_base + arg32(c, 0)); stdcall_ret(c, 1, 1); return; }
        if (strcmp(fn, "MapVirtualKeyA") == 0)  { stdcall_ret(c, 2, MapVirtualKeyA(arg32(c, 0), arg32(c, 1))); return; }
        if (strcmp(fn, "GetKeyNameTextA") == 0) { stdcall_ret(c, 3, (uint32_t)GetKeyNameTextA((LONG)arg32(c,0), (LPSTR)(c->mem_base + arg32(c,1)), (int)arg32(c,2))); return; }
        if (strcmp(fn, "ToAscii") == 0) {
            WORD outw = 0;
            int r = ToAscii(arg32(c,0), arg32(c,1), c->mem_base + arg32(c,2), &outw, arg32(c,4));
            if (arg32(c,3)) hm2_w16(c, arg32(c,3), outw);
            stdcall_ret(c, 5, (uint32_t)r); return;
        }
        if (strcmp(fn, "PeekMessageA") == 0) {
            uint32_t msg32 = arg32(c, 0);
            uint32_t flg   = arg32(c, 4);
            MSG m;
            BOOL has = PeekMessageA(&m, NULL, arg32(c,2), arg32(c,3), flg);
            if (has && msg32) {
                hm2_w32(c, msg32 + 0,  0x00020001u);
                hm2_w32(c, msg32 + 4,  m.message);
                hm2_w32(c, msg32 + 8,  (uint32_t)m.wParam);
                hm2_w32(c, msg32 + 12, (uint32_t)m.lParam);
                hm2_w32(c, msg32 + 16, m.time);
                hm2_w32(c, msg32 + 20, (uint32_t)m.pt.x);
                hm2_w32(c, msg32 + 24, (uint32_t)m.pt.y);
                if (m.message == WM_QUIT) c->halted = true;
            }
            stdcall_ret(c, 5, has ? 1u : 0u); return;
        }
        if (strcmp(fn, "GetMessageA") == 0) {
            uint32_t msg32 = arg32(c, 0);
            MSG m;
            BOOL r = GetMessageA(&m, NULL, arg32(c,2), arg32(c,3));
            if (msg32) {
                hm2_w32(c, msg32 + 0,  0x00020001u);
                hm2_w32(c, msg32 + 4,  m.message);
                hm2_w32(c, msg32 + 8,  (uint32_t)m.wParam);
                hm2_w32(c, msg32 + 12, (uint32_t)m.lParam);
                hm2_w32(c, msg32 + 16, m.time);
                hm2_w32(c, msg32 + 20, (uint32_t)m.pt.x);
                hm2_w32(c, msg32 + 24, (uint32_t)m.pt.y);
            }
            if (r <= 0) c->halted = true;
            stdcall_ret(c, 4, (uint32_t)r); return;
        }
        if (strcmp(fn, "TranslateMessage") == 0) {
            uint32_t msg32 = arg32(c, 0);
            if (msg32) {
                MSG m = { g_game_hwnd, hm2_r32(c, msg32+4), hm2_r32(c, msg32+8), (LPARAM)(int32_t)hm2_r32(c, msg32+12), hm2_r32(c, msg32+16), { (LONG)hm2_r32(c, msg32+20), (LONG)hm2_r32(c, msg32+24) } };
                TranslateMessage(&m);
            }
            stdcall_ret(c, 1, 1); return;
        }
        if (strcmp(fn, "DispatchMessageA") == 0) {
            uint32_t msg32 = arg32(c, 0);
            if (msg32) {
                MSG m = { g_game_hwnd, hm2_r32(c, msg32+4), hm2_r32(c, msg32+8), (LPARAM)(int32_t)hm2_r32(c, msg32+12), hm2_r32(c, msg32+16), { (LONG)hm2_r32(c, msg32+20), (LONG)hm2_r32(c, msg32+24) } };
                DispatchMessageA(&m);
            }
            stdcall_ret(c, 1, 0); return;
        }
        if (strcmp(fn, "WaitMessage") == 0)      { WaitMessage(); stdcall_ret(c, 0, 1); return; }
        if (strcmp(fn, "PostMessageA") == 0 || strcmp(fn, "SendMessageA") == 0) { stdcall_ret(c, 4, 0); return; }
        if (strcmp(fn, "PostQuitMessage") == 0)  { c->halted = true; PostQuitMessage((int)arg32(c,0)); stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "RegisterWindowMessageA") == 0) { stdcall_ret(c, 1, RegisterWindowMessageA((LPCSTR)(c->mem_base + arg32(c,0)))); return; }
        if (strcmp(fn, "MessageBoxA") == 0) {
            const char *txt = arg32(c,1) ? (const char *)(c->mem_base + arg32(c,1)) : "";
            const char *cap = arg32(c,2) ? (const char *)(c->mem_base + arg32(c,2)) : "Hitman 2";
            int r = MessageBoxA(g_game_hwnd, txt, cap, arg32(c,3));
            stdcall_ret(c, 4, (uint32_t)r); return;
        }
        if (strcmp(fn, "wsprintfA") == 0 || strcmp(fn, "wvsprintfA") == 0) {
            bool is_va = (strcmp(fn, "wvsprintfA") == 0);
            uint32_t dst32 = is_va ? arg32(c, 0) : hm2_r32(c, c->esp + 4);
            uint32_t fmt32 = is_va ? arg32(c, 1) : hm2_r32(c, c->esp + 8);
            uint32_t vap   = is_va ? arg32(c, 2) : (c->esp + 12);
            char *dst = (char *)(c->mem_base + dst32);
            const char *fmt = fmt32 ? (const char *)(c->mem_base + fmt32) : "";
            size_t o = 0;
            for (size_t i = 0; fmt[i] && o < 1000; ++i) {
                if (fmt[i] != '%') { dst[o++] = fmt[i]; continue; }
                i++;
                if (fmt[i] == '%') { dst[o++] = '%'; continue; }
                char spec[32] = "%";
                size_t si = 1;
                while (fmt[i] && strchr("-+0 #0123456789.hlI", fmt[i]) && si < 28) {
                    if (fmt[i] != 'h' && fmt[i] != 'l' && fmt[i] != 'I') spec[si++] = fmt[i];
                    i++;
                }
                char conv = fmt[i];
                if (!conv) break;
                spec[si++] = conv;
                spec[si]   = '\0';
                uint32_t av = hm2_r32(c, vap);
                vap += 4;
                char chunk[512] = {0};
                if (conv == 's' || conv == 'S') {
                    const char *sarg = av ? (const char *)(c->mem_base + av) : "(null)";
                    snprintf(chunk, sizeof(chunk), spec, sarg);
                } else if (conv == 'c') {
                    snprintf(chunk, sizeof(chunk), spec, (int)(av & 0xFFu));
                } else if (conv == 'd' || conv == 'i') {
                    snprintf(chunk, sizeof(chunk), spec, (int32_t)av);
                } else {
                    snprintf(chunk, sizeof(chunk), spec, av);
                }
                size_t cl = strlen(chunk);
                if (o + cl < 1020) { memcpy(dst + o, chunk, cl); o += cl; }
            }
            dst[o] = '\0';
            if (is_va) { stdcall_ret(c, 3, (uint32_t)o); }
            else { uint32_t rip = hm2_pop32(c); c->eax = (uint32_t)o; c->eip = rip; }
            return;
        }
    }

    /* ---------------- KERNEL32.dll ---------------- */
    if (strcmp(fn, "GetVersion") == 0)             { stdcall_ret(c, 0, 0x0A280105u); return; }
    if (strcmp(fn, "IsProcessorFeaturePresent") == 0) { stdcall_ret(c, 1, 0u); return; }
    if (strcmp(fn, "GetTickCount") == 0 || strcmp(fn, "timeGetTime") == 0) { stdcall_ret(c, 0, (uint32_t)GetTickCount64()); return; }
    if (strcmp(fn, "GetVersionExA") == 0) {
        uint32_t lp = arg32(c, 0);
        if (lp) { hm2_w32(c, lp+4, 5); hm2_w32(c, lp+8, 1); hm2_w32(c, lp+12, 2600); hm2_w32(c, lp+16, 2); }
        stdcall_ret(c, 1, 1); return;
    }
    if (strcmp(fn, "GetCommandLineA") == 0) {
        static uint32_t s_cmd = 0;
        if (!s_cmd) { s_cmd = hm2_rt_arena_alloc(c, 64); memcpy(c->mem_base + s_cmd, "hitman2.exe", 12); }
        stdcall_ret(c, 0, s_cmd); return;
    }
    if (strcmp(fn, "GetStartupInfoA") == 0)        { if (arg32(c,0)) memset(c->mem_base + arg32(c,0), 0, 68); stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "GetModuleHandleA") == 0) {
        uint32_t nm = arg32(c, 0);
        if (!nm) { stdcall_ret(c, 1, 0x00400000u); return; }
        stdcall_ret(c, 1, hm2_rt_load_pe_dll(c, (const char *)(c->mem_base + nm), false)); return;
    }
    if (strcmp(fn, "GetModuleFileNameA") == 0) {
        uint32_t buf = arg32(c, 1), cap = arg32(c, 2);
        char fake[HM2_MAX_PATH];
        snprintf(fake, sizeof(fake), "%s\\hitman2.exe", c->cfg->game_dir);
        size_t l = strlen(fake);
        if (buf && cap > l) memcpy(c->mem_base + buf, fake, l + 1);
        stdcall_ret(c, 3, (uint32_t)l); return;
    }
    if (strcmp(fn, "LoadLibraryA") == 0) {
        const char *nm = (const char *)(c->mem_base + arg32(c, 0));
        uint32_t hmod = hm2_rt_load_pe_dll(c, nm, true);
        stdcall_ret(c, 1, hmod); return;
    }
    if (strcmp(fn, "FreeLibrary") == 0)            { stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "GetProcAddress") == 0) {
        uint32_t hmod = arg32(c, 0), p = arg32(c, 1);
        uint32_t res = 0;
        if (p < 0x10000u) res = hm2_rt_get_proc_address(c, hmod, (const char *)(uintptr_t)p, true);
        else              res = hm2_rt_get_proc_address(c, hmod, (const char *)(c->mem_base + p), false);
        stdcall_ret(c, 2, res); return;
    }
    if (strcmp(fn, "HeapCreate") == 0)             { stdcall_ret(c, 3, 0x00BEEF01u); return; }
    if (strcmp(fn, "HeapDestroy") == 0)            { stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "GetProcessHeap") == 0)         { stdcall_ret(c, 0, 0x00BEEF01u); return; }
    if (strcmp(fn, "HeapAlloc") == 0)              { stdcall_ret(c, 3, hm2_rt_arena_alloc(c, arg32(c, 2))); return; }
    if (strcmp(fn, "HeapReAlloc") == 0)            { stdcall_ret(c, 4, hm2_rt_arena_realloc(c, arg32(c, 2), arg32(c, 3))); return; }
    if (strcmp(fn, "HeapSize") == 0)               { stdcall_ret(c, 3, hm2_rt_arena_msize(c, arg32(c, 2))); return; }
    if (strcmp(fn, "HeapFree") == 0)               { hm2_rt_arena_free(arg32(c, 2)); stdcall_ret(c, 3, 1); return; }
    if (strcmp(fn, "LocalFree") == 0)              { hm2_rt_arena_free(arg32(c, 0)); stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "VirtualAlloc") == 0) {
        uint32_t addr = arg32(c, 0), sz = arg32(c, 1);
        if (addr != 0 && addr >= HM2_HEAP32_BASE && addr + sz < HM2_HEAP32_LIMIT) {
            VirtualAlloc(c->mem_base + (addr & ~0xFFFFu), (sz + 0x1FFFFu) & ~0xFFFFu, MEM_COMMIT, PAGE_READWRITE);
            stdcall_ret(c, 4, addr); return;
        }
        stdcall_ret(c, 4, hm2_rt_arena_alloc(c, sz)); return;
    }
    if (strcmp(fn, "VirtualFree") == 0) {
        uint32_t addr = arg32(c, 0), sz = arg32(c, 1), ftype = arg32(c, 2);
        if ((ftype & MEM_RELEASE) || sz == 0) hm2_rt_arena_free(addr);
        stdcall_ret(c, 3, 1); return;
    }
    if (strcmp(fn, "VirtualQuery") == 0) {
        uint32_t addr = arg32(c, 0), mbi = arg32(c, 1), len = arg32(c, 2);
        if (mbi && len >= 28) {
            hm2_w32(c, mbi + 0,  addr & ~0xFFFu);
            hm2_w32(c, mbi + 4,  0x00400000u);
            hm2_w32(c, mbi + 8,  PAGE_READWRITE);
            hm2_w32(c, mbi + 12, 0x10000u);
            hm2_w32(c, mbi + 16, MEM_COMMIT);
            hm2_w32(c, mbi + 20, PAGE_READWRITE);
            hm2_w32(c, mbi + 24, MEM_PRIVATE);
        }
        stdcall_ret(c, 3, 28u); return;
    }
    if (strcmp(fn, "IsBadReadPtr") == 0 || strcmp(fn, "IsBadWritePtr") == 0) { stdcall_ret(c, 2, (arg32(c,0) < 0x10000u) ? 1u : 0u); return; }
    if (strcmp(fn, "IsBadCodePtr") == 0)           { stdcall_ret(c, 1, (arg32(c,0) < 0x10000u) ? 1u : 0u); return; }
    if (strcmp(fn, "GetStdHandle") == 0)           { stdcall_ret(c, 1, 0x00000010u); return; }
    if (strcmp(fn, "SetStdHandle") == 0)           { stdcall_ret(c, 2, 1); return; }
    if (strcmp(fn, "GetFileType") == 0) {
        int hi = lookup_handle_idx(arg32(c, 0));
        stdcall_ret(c, 1, (hi >= 0) ? 1u /* FILE_TYPE_DISK */ : 2u /* FILE_TYPE_CHAR */); return;
    }
    if (strcmp(fn, "SetHandleCount") == 0)         { stdcall_ret(c, 1, arg32(c, 0)); return; }
    if (strcmp(fn, "GetACP") == 0 || strcmp(fn, "GetOEMCP") == 0) { stdcall_ret(c, 0, 1252u); return; }
    if (strcmp(fn, "GetCPInfo") == 0) {
        uint32_t lp = arg32(c, 1);
        if (lp) { memset(c->mem_base + lp, 0, 20); hm2_w32(c, lp, 1); hm2_w8(c, lp + 4, '?'); }
        stdcall_ret(c, 2, 1); return;
    }
    if (strcmp(fn, "GetEnvironmentStrings") == 0)  { stdcall_ret(c, 0, hm2_rt_arena_alloc(c, 8)); return; }
    if (strcmp(fn, "GetEnvironmentStringsW") == 0) { stdcall_ret(c, 0, hm2_rt_arena_alloc(c, 8)); return; }
    if (strcmp(fn, "FreeEnvironmentStringsA") == 0 || strcmp(fn, "FreeEnvironmentStringsW") == 0) { stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "GetEnvironmentVariableA") == 0){ stdcall_ret(c, 3, 0); return; }
    if (strcmp(fn, "SetEnvironmentVariableA") == 0){ stdcall_ret(c, 2, 1); return; }
    if (strcmp(fn, "WideCharToMultiByte") == 0) {
        LPCWSTR wsrc = arg32(c, 2) ? (LPCWSTR)(c->mem_base + arg32(c, 2)) : L"";
        LPSTR   dst  = arg32(c, 4) ? (LPSTR)(c->mem_base + arg32(c, 4)) : NULL;
        int r = WideCharToMultiByte(arg32(c,0), arg32(c,1), wsrc, (int)arg32(c,3), dst, (int)arg32(c,5),
                                    arg32(c,6) ? (LPCSTR)(c->mem_base + arg32(c,6)) : NULL,
                                    arg32(c,7) ? (LPBOOL)(c->mem_base + arg32(c,7)) : NULL);
        stdcall_ret(c, 8, (uint32_t)r); return;
    }
    if (strcmp(fn, "MultiByteToWideChar") == 0) {
        LPCSTR src  = arg32(c, 2) ? (LPCSTR)(c->mem_base + arg32(c, 2)) : "";
        LPWSTR wdst = arg32(c, 4) ? (LPWSTR)(c->mem_base + arg32(c, 4)) : NULL;
        int r = MultiByteToWideChar(arg32(c,0), arg32(c,1), src, (int)arg32(c,3), wdst, (int)arg32(c,5));
        stdcall_ret(c, 6, (uint32_t)r); return;
    }
    if (strcmp(fn, "LCMapStringA") == 0) {
        int r = LCMapStringA(arg32(c,0), arg32(c,1), (LPCSTR)(c->mem_base + arg32(c,2)), (int)arg32(c,3),
                             arg32(c,4) ? (LPSTR)(c->mem_base + arg32(c,4)) : NULL, (int)arg32(c,5));
        stdcall_ret(c, 6, (uint32_t)r); return;
    }
    if (strcmp(fn, "LCMapStringW") == 0) {
        int r = LCMapStringW(arg32(c,0), arg32(c,1), (LPCWSTR)(c->mem_base + arg32(c,2)), (int)arg32(c,3),
                             arg32(c,4) ? (LPWSTR)(c->mem_base + arg32(c,4)) : NULL, (int)arg32(c,5));
        stdcall_ret(c, 6, (uint32_t)r); return;
    }
    if (strcmp(fn, "GetStringTypeA") == 0) {
        BOOL r = GetStringTypeA(arg32(c,0), arg32(c,1), (LPCSTR)(c->mem_base + arg32(c,2)), (int)arg32(c,3), (LPWORD)(c->mem_base + arg32(c,4)));
        stdcall_ret(c, 5, (uint32_t)r); return;
    }
    if (strcmp(fn, "GetStringTypeW") == 0) {
        BOOL r = GetStringTypeW(arg32(c,0), (LPCWSTR)(c->mem_base + arg32(c,1)), (int)arg32(c,2), (LPWORD)(c->mem_base + arg32(c,3)));
        stdcall_ret(c, 4, (uint32_t)r); return;
    }
    if (strcmp(fn, "CompareStringA") == 0) {
        int r = CompareStringA(arg32(c,0), arg32(c,1), (LPCSTR)(c->mem_base + arg32(c,2)), (int)arg32(c,3), (LPCSTR)(c->mem_base + arg32(c,4)), (int)arg32(c,5));
        stdcall_ret(c, 6, (uint32_t)r); return;
    }
    if (strcmp(fn, "CompareStringW") == 0) {
        int r = CompareStringW(arg32(c,0), arg32(c,1), (LPCWSTR)(c->mem_base + arg32(c,2)), (int)arg32(c,3), (LPCWSTR)(c->mem_base + arg32(c,4)), (int)arg32(c,5));
        stdcall_ret(c, 6, (uint32_t)r); return;
    }

    /* File I/O routed through Mod Overlay VFS (game_files/ stays 100% untouched!) */
    if (strcmp(fn, "CreateFileA") == 0) {
        const char *fname = (const char *)(c->mem_base + arg32(c, 0));
        uint32_t access   = arg32(c, 1);
        uint32_t share    = arg32(c, 2);
        uint32_t disp     = arg32(c, 4);
        uint32_t flags    = arg32(c, 5);

        char rel[HM2_MAX_PATH];
        normalize_rel_path(c, fname, rel);

        /* Track active Glacier scene name (e.g., MainMenu, C1-1, C2-1) for Co-op mods */
        {
            const char *sc = strstr(rel, "Scenes/");
            if (!sc) sc = strstr(rel, "scenes/");
            if (!sc) sc = strstr(rel, "Scenes\\");
            if (!sc) sc = strstr(rel, "scenes\\");
            if (sc) {
                sc += 7;
                const char *sl = sc;
                while (*sl && *sl != '/' && *sl != '\\') sl++;
                if (sl > sc && (size_t)(sl - sc) < sizeof(g_win_active_scene) - 1) {
                    size_t n = (size_t)(sl - sc);
                    memcpy(g_win_active_scene, sc, n);
                    g_win_active_scene[n] = '\0';
                }
            }
        }

        /* Enforce Host-only Save Lock when connected as Co-op Player 2 (Client) */
        if (g_win_save_blocked && (access & GENERIC_WRITE)) {
            if (strstr(rel, "Save/") || strstr(rel, "Save\\") || strstr(rel, "save/") ||
                strstr(rel, "save\\") || strstr(rel, ".sav") || strstr(rel, ".SAV")) {
                SetLastError(ERROR_ACCESS_DENIED);
                stdcall_ret(c, 7, (uint32_t)(uintptr_t)INVALID_HANDLE_VALUE);
                return;
            }
        }

        /* Intercept Hitman2.ini to inject user's resolution, OpenGL bridge, and volume settings! */
        if (_stricmp(rel, "Hitman2.ini") == 0 && !(access & GENERIC_WRITE)) {
            size_t ini_sz = 0;
            uint8_t *ini_buf = build_virtual_hitman2_ini(c->cfg, c->boot_scene_override, &ini_sz);
            stdcall_ret(c, 7, alloc_mem_handle(ini_buf, ini_sz));
            return;
        }

        char real_path[HM2_MAX_PATH];
        if (access & GENERIC_WRITE) {
            /* Redirect ALL writes (Save/, Keyboard.cfg, error.log, CrossLevelInv.dat) to user_data/! */
            CreateDirectoryA(c->cfg->userdata_dir, NULL);
            char save_dir[HM2_MAX_PATH];
            snprintf(save_dir, sizeof(save_dir), "%s\\Save", c->cfg->userdata_dir);
            CreateDirectoryA(save_dir, NULL);
            snprintf(real_path, sizeof(real_path), "%s\\%s", c->cfg->userdata_dir, rel);
            for (char *p = real_path; *p; ++p) if (*p == '/') *p = '\\';
            ensure_parent_dirs(real_path);
            /* If opening existing writable file (e.g. Keyboard.cfg) not yet in user_data, seed from VFS */
            if (GetFileAttributesA(real_path) == INVALID_FILE_ATTRIBUTES && (disp == OPEN_EXISTING || disp == OPEN_ALWAYS)) {
                char seed_src[HM2_MAX_PATH];
                if (hm2_vfs_resolve_read(c->vfs, rel, seed_src, NULL)) {
                    CopyFileA(seed_src, real_path, TRUE);
                }
            }
        } else {
            /* Check user_data/ first (for saved games!), then VFS (mods/ -> game_files/) */
            char ud_cand[HM2_MAX_PATH];
            snprintf(ud_cand, sizeof(ud_cand), "%s\\%s", c->cfg->userdata_dir, rel);
            for (char *p = ud_cand; *p; ++p) if (*p == '/') *p = '\\';
            if (GetFileAttributesA(ud_cand) != INVALID_FILE_ATTRIBUTES) {
                snprintf(real_path, sizeof(real_path), "%s", ud_cand);
            } else if (!hm2_vfs_resolve_read(c->vfs, rel, real_path, NULL)) {
                SetLastError(ERROR_FILE_NOT_FOUND);
                stdcall_ret(c, 7, 0xFFFFFFFFu);
                return;
            } else {
                /* If opening a Scene .ZIP archive, inject active external UTF-8 translations & loose mod files via LRU cache! */
                size_t rlen = strlen(real_path);
                if (rlen > 4 && _stricmp(real_path + rlen - 4, ".ZIP") == 0) {
                    uint32_t mh = open_or_cache_patched_zip(c->i18n, c->vfs, real_path);
                    if (mh != 0 && mh != 0xFFFFFFFFu) {
                        stdcall_ret(c, 7, mh);
                        return;
                    }
                }
            }
        }

        HANDLE h = CreateFileA(real_path, access, share | FILE_SHARE_READ, NULL, disp, flags, NULL);
        stdcall_ret(c, 7, alloc_win_handle(h));
        return;
    }
    if (strcmp(fn, "ReadFile") == 0) {
        int hi = lookup_handle_idx(arg32(c, 0));
        uint32_t buf = arg32(c, 1), to_read = arg32(c, 2), pread = arg32(c, 3);
        if (hi < 0) { stdcall_ret(c, 5, 0); return; }
        if (is_mem_hdl(g_hdl_kind[hi])) {
            size_t avail = (g_hdl_mem[hi].pos < g_hdl_mem[hi].size) ? (g_hdl_mem[hi].size - g_hdl_mem[hi].pos) : 0;
            size_t n = (to_read < avail) ? to_read : avail;
            if (n && buf) memcpy(c->mem_base + buf, g_hdl_mem[hi].data + g_hdl_mem[hi].pos, n);
            g_hdl_mem[hi].pos += n;
            if (pread) hm2_w32(c, pread, (uint32_t)n);
            stdcall_ret(c, 5, 1); return;
        }
        DWORD rd = 0;
        BOOL ok = ReadFile(g_hdl_win[hi], buf ? (c->mem_base + buf) : NULL, to_read, &rd, NULL);
        if (pread) hm2_w32(c, pread, rd);
        stdcall_ret(c, 5, ok ? 1u : 0u); return;
    }
    if (strcmp(fn, "WriteFile") == 0) {
        int hi = lookup_handle_idx(arg32(c, 0));
        uint32_t buf = arg32(c, 1), to_wr = arg32(c, 2), pwr = arg32(c, 3);
        if (hi < 0 || g_hdl_kind[hi] != HK_WIN_HANDLE) { if (pwr) hm2_w32(c, pwr, to_wr); stdcall_ret(c, 5, 1); return; }
        DWORD wr = 0;
        BOOL ok = WriteFile(g_hdl_win[hi], buf ? (c->mem_base + buf) : NULL, to_wr, &wr, NULL);
        if (pwr) hm2_w32(c, pwr, wr);
        stdcall_ret(c, 5, ok ? 1u : 0u); return;
    }
    if (strcmp(fn, "SetFilePointer") == 0) {
        int hi = lookup_handle_idx(arg32(c, 0));
        int32_t dist = (int32_t)arg32(c, 1);
        uint32_t phigh = arg32(c, 2), method = arg32(c, 3);
        if (hi < 0) { stdcall_ret(c, 4, 0xFFFFFFFFu); return; }
        if (is_mem_hdl(g_hdl_kind[hi])) {
            int64_t base = (method == FILE_CURRENT) ? (int64_t)g_hdl_mem[hi].pos : ((method == FILE_END) ? (int64_t)g_hdl_mem[hi].size : 0);
            int64_t np = base + dist;
            if (np < 0) np = 0;
            g_hdl_mem[hi].pos = (size_t)np;
            if (phigh) hm2_w32(c, phigh, 0);
            stdcall_ret(c, 4, (uint32_t)g_hdl_mem[hi].pos); return;
        }
        LONG hi_l = phigh ? (LONG)hm2_r32(c, phigh) : 0;
        DWORD r = SetFilePointer(g_hdl_win[hi], dist, phigh ? &hi_l : NULL, method);
        if (phigh) hm2_w32(c, phigh, (uint32_t)hi_l);
        stdcall_ret(c, 4, r); return;
    }
    if (strcmp(fn, "GetFileSize") == 0) {
        int hi = lookup_handle_idx(arg32(c, 0));
        uint32_t phigh = arg32(c, 1);
        if (hi < 0) { stdcall_ret(c, 2, 0xFFFFFFFFu); return; }
        if (is_mem_hdl(g_hdl_kind[hi])) { if (phigh) hm2_w32(c, phigh, 0); stdcall_ret(c, 2, (uint32_t)g_hdl_mem[hi].size); return; }
        DWORD hi_d = 0;
        DWORD sz = GetFileSize(g_hdl_win[hi], &hi_d);
        if (phigh) hm2_w32(c, phigh, hi_d);
        stdcall_ret(c, 2, sz); return;
    }
    if (strcmp(fn, "SetEndOfFile") == 0) {
        int hi = lookup_handle_idx(arg32(c, 0));
        BOOL ok = (hi >= 0 && g_hdl_kind[hi] == HK_WIN_HANDLE) ? SetEndOfFile(g_hdl_win[hi]) : TRUE;
        stdcall_ret(c, 1, ok ? 1u : 0u); return;
    }
    if (strcmp(fn, "FlushFileBuffers") == 0) { stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "GetFileTime") == 0) {
        int hi = lookup_handle_idx(arg32(c, 0));
        BOOL ok = (hi >= 0 && g_hdl_kind[hi] == HK_WIN_HANDLE) ? GetFileTime(g_hdl_win[hi],
            arg32(c,1)?(LPFILETIME)(c->mem_base+arg32(c,1)):NULL,
            arg32(c,2)?(LPFILETIME)(c->mem_base+arg32(c,2)):NULL,
            arg32(c,3)?(LPFILETIME)(c->mem_base+arg32(c,3)):NULL) : TRUE;
        stdcall_ret(c, 4, ok ? 1u : 0u); return;
    }
    if (strcmp(fn, "CloseHandle") == 0) {
        int hi = lookup_handle_idx(arg32(c, 0));
        if (hi >= 0) {
            if (g_hdl_kind[hi] == HK_WIN_HANDLE) {
                CloseHandle(g_hdl_win[hi]);
            } else if (g_hdl_kind[hi] == HK_MEM_STREAM) {
                free(g_hdl_mem[hi].data);
                g_hdl_mem[hi].data = NULL;
            } else if (g_hdl_kind[hi] == HK_MEM_BORROWED) {
                EnterCriticalSection(&g_handle_cs);
                int cs = g_hdl_mem[hi].cache_slot;
                if (cs >= 0 && cs < ZIP_CACHE_SLOTS && g_zip_cache[cs].refcnt > 0) {
                    g_zip_cache[cs].refcnt--;
                }
                LeaveCriticalSection(&g_handle_cs);
            }
            free_handle_idx(hi);
        }
        stdcall_ret(c, 1, 1); return;
    }
    if (strcmp(fn, "FindFirstFileA") == 0) {
        const char *pat = (const char *)(c->mem_base + arg32(c, 0));
        uint32_t fd32 = arg32(c, 1);
        char rel[HM2_MAX_PATH], ud_pat[HM2_MAX_PATH], real_pat[HM2_MAX_PATH];
        normalize_rel_path(c, pat, rel);
        snprintf(ud_pat, sizeof(ud_pat), "%s\\%s", c->cfg->userdata_dir, rel);
        for (char *p = ud_pat; *p; ++p) if (*p == '/') *p = '\\';

        WIN32_FIND_DATAA fd;
        HANDLE hf = INVALID_HANDLE_VALUE;
        /* Check user_data/ first for Save/, CrossLevelInv*, Keyboard*, or any existing user_data match */
        if (_strnicmp(rel, "Save", 4) == 0 || _strnicmp(rel, "CrossLevelInv", 13) == 0 || _strnicmp(rel, "Keyboard", 8) == 0) {
            hf = FindFirstFileA(ud_pat, &fd);
        } else {
            hf = FindFirstFileA(ud_pat, &fd);
            if (hf == INVALID_HANDLE_VALUE) {
                snprintf(real_pat, sizeof(real_pat), "%s\\%s", c->cfg->game_dir, rel);
                for (char *p = real_pat; *p; ++p) if (*p == '/') *p = '\\';
                hf = FindFirstFileA(real_pat, &fd);
            }
        }
        if (hf == INVALID_HANDLE_VALUE) { stdcall_ret(c, 2, 0xFFFFFFFFu); return; }
        if (fd32) memcpy(c->mem_base + fd32, &fd, sizeof(WIN32_FIND_DATAA)); /* 320 bytes identical on x86/x64! */
        uint32_t hid = alloc_win_handle(hf);
        int hi = lookup_handle_idx(hid);
        if (hi >= 0) g_hdl_kind[hi] = HK_FIND_FILE;
        stdcall_ret(c, 2, hid); return;
    }
    if (strcmp(fn, "FindNextFileA") == 0) {
        int hi = lookup_handle_idx(arg32(c, 0));
        uint32_t fd32 = arg32(c, 1);
        if (hi < 0) { stdcall_ret(c, 2, 0); return; }
        WIN32_FIND_DATAA fd;
        BOOL ok = FindNextFileA(g_hdl_win[hi], &fd);
        if (ok && fd32) memcpy(c->mem_base + fd32, &fd, sizeof(WIN32_FIND_DATAA));
        stdcall_ret(c, 2, ok ? 1u : 0u); return;
    }
    if (strcmp(fn, "FindClose") == 0) {
        int hi = lookup_handle_idx(arg32(c, 0));
        if (hi >= 0) { FindClose(g_hdl_win[hi]); free_handle_idx(hi); }
        stdcall_ret(c, 1, 1); return;
    }
    if (strcmp(fn, "GetCurrentDirectoryA") == 0) {
        uint32_t cap = arg32(c, 0), buf = arg32(c, 1);
        size_t l = strlen(c->cfg->game_dir);
        if (buf && cap > l) memcpy(c->mem_base + buf, c->cfg->game_dir, l + 1);
        stdcall_ret(c, 2, (uint32_t)l); return;
    }
    if (strcmp(fn, "SetCurrentDirectoryA") == 0) { stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "CreateDirectoryA") == 0) {
        char ud[HM2_MAX_PATH];
        make_userdata_path(c, (const char *)(c->mem_base + arg32(c, 0)), ud);
        ensure_parent_dirs(ud);
        BOOL ok = CreateDirectoryA(ud, NULL);
        if (!ok && GetLastError() == ERROR_ALREADY_EXISTS) ok = TRUE;
        stdcall_ret(c, 2, ok ? 1u : 0u); return;
    }
    if (strcmp(fn, "RemoveDirectoryA") == 0) {
        char ud[HM2_MAX_PATH];
        make_userdata_path(c, (const char *)(c->mem_base + arg32(c, 0)), ud);
        stdcall_ret(c, 1, RemoveDirectoryA(ud) ? 1u : 0u); return;
    }
    if (strcmp(fn, "DeleteFileA") == 0) {
        char ud[HM2_MAX_PATH];
        make_userdata_path(c, (const char *)(c->mem_base + arg32(c, 0)), ud);
        stdcall_ret(c, 1, DeleteFileA(ud) ? 1u : 0u); return;
    }
    if (strcmp(fn, "MoveFileA") == 0) {
        char src_ud[HM2_MAX_PATH], dst_ud[HM2_MAX_PATH];
        make_userdata_path(c, (const char *)(c->mem_base + arg32(c, 0)), src_ud);
        make_userdata_path(c, (const char *)(c->mem_base + arg32(c, 1)), dst_ud);
        ensure_parent_dirs(dst_ud);
        stdcall_ret(c, 2, MoveFileExA(src_ud, dst_ud, MOVEFILE_REPLACE_EXISTING) ? 1u : 0u); return;
    }
    if (strcmp(fn, "CopyFileA") == 0) {
        const char *gsrc = (const char *)(c->mem_base + arg32(c, 0));
        const char *gdst = (const char *)(c->mem_base + arg32(c, 1));
        BOOL fail_if_exists = (BOOL)arg32(c, 2);
        char src_rel[HM2_MAX_PATH], src_path[HM2_MAX_PATH], dst_ud[HM2_MAX_PATH];
        normalize_rel_path(c, gsrc, src_rel);
        make_userdata_path(c, gsrc, src_path);
        if (GetFileAttributesA(src_path) == INVALID_FILE_ATTRIBUTES) {
            if (!hm2_vfs_resolve_read(c->vfs, src_rel, src_path, NULL)) {
                SetLastError(ERROR_FILE_NOT_FOUND);
                stdcall_ret(c, 3, 0u); return;
            }
        }
        make_userdata_path(c, gdst, dst_ud);
        ensure_parent_dirs(dst_ud);
        stdcall_ret(c, 3, CopyFileA(src_path, dst_ud, fail_if_exists) ? 1u : 0u); return;
    }
    if (strcmp(fn, "GetFileAttributesA") == 0) {
        const char *gp = (const char *)(c->mem_base + arg32(c, 0));
        char rel[HM2_MAX_PATH], path[HM2_MAX_PATH];
        normalize_rel_path(c, gp, rel);
        make_userdata_path(c, gp, path);
        DWORD attr = GetFileAttributesA(path);
        if (attr == INVALID_FILE_ATTRIBUTES && hm2_vfs_resolve_read(c->vfs, rel, path, NULL)) {
            attr = GetFileAttributesA(path);
        }
        if (attr == INVALID_FILE_ATTRIBUTES) SetLastError(ERROR_FILE_NOT_FOUND);
        stdcall_ret(c, 1, attr); return;
    }
    if (strcmp(fn, "SetFileAttributesA") == 0) {
        char ud[HM2_MAX_PATH];
        make_userdata_path(c, (const char *)(c->mem_base + arg32(c, 0)), ud);
        if (GetFileAttributesA(ud) != INVALID_FILE_ATTRIBUTES) {
            stdcall_ret(c, 2, SetFileAttributesA(ud, arg32(c, 1)) ? 1u : 0u); return;
        }
        stdcall_ret(c, 2, 1u); return;
    }
    if (strcmp(fn, "GetDiskFreeSpaceExA") == 0) {
        if (arg32(c, 1)) hm2_w64(c, arg32(c, 1), 10ULL * 1024 * 1024 * 1024);
        if (arg32(c, 2)) hm2_w64(c, arg32(c, 2), 100ULL * 1024 * 1024 * 1024);
        if (arg32(c, 3)) hm2_w64(c, arg32(c, 3), 10ULL * 1024 * 1024 * 1024);
        stdcall_ret(c, 4, 1); return;
    }

    /* Threads, Sync & Timing (with Frame Pacing!) */
    if (strcmp(fn, "QueryPerformanceFrequency") == 0) {
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        if (arg32(c, 0)) hm2_w64(c, arg32(c, 0), (uint64_t)fq.QuadPart);
        stdcall_ret(c, 1, 1); return;
    }
    if (strcmp(fn, "QueryPerformanceCounter") == 0) {
        LARGE_INTEGER pc; QueryPerformanceCounter(&pc);
        if (arg32(c, 0)) hm2_w64(c, arg32(c, 0), (uint64_t)pc.QuadPart);
        stdcall_ret(c, 1, 1); return;
    }
    if (strcmp(fn, "Sleep") == 0)                  { Sleep(arg32(c, 0)); stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "GetSystemTime") == 0)          { GetSystemTime((LPSYSTEMTIME)(c->mem_base + arg32(c,0))); stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "GetLocalTime") == 0)           { GetLocalTime((LPSYSTEMTIME)(c->mem_base + arg32(c,0))); stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "GetSystemTimeAsFileTime") == 0){ GetSystemTimeAsFileTime((LPFILETIME)(c->mem_base + arg32(c,0))); stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "FileTimeToLocalFileTime") == 0){ FileTimeToLocalFileTime((const FILETIME*)(c->mem_base+arg32(c,0)), (LPFILETIME)(c->mem_base+arg32(c,1))); stdcall_ret(c, 2, 1); return; }
    if (strcmp(fn, "FileTimeToSystemTime") == 0)   { FileTimeToSystemTime((const FILETIME*)(c->mem_base+arg32(c,0)), (LPSYSTEMTIME)(c->mem_base+arg32(c,1))); stdcall_ret(c, 2, 1); return; }
    if (strcmp(fn, "FileTimeToDosDateTime") == 0)  { FileTimeToDosDateTime((const FILETIME*)(c->mem_base+arg32(c,0)), (LPWORD)(c->mem_base+arg32(c,1)), (LPWORD)(c->mem_base+arg32(c,2))); stdcall_ret(c, 3, 1); return; }
    if (strcmp(fn, "DosDateTimeToFileTime") == 0)  { DosDateTimeToFileTime((WORD)arg32(c,0), (WORD)arg32(c,1), (LPFILETIME)(c->mem_base+arg32(c,2))); stdcall_ret(c, 3, 1); return; }
    if (strcmp(fn, "GetTimeZoneInformation") == 0) { stdcall_ret(c, 1, GetTimeZoneInformation((LPTIME_ZONE_INFORMATION)(c->mem_base + arg32(c,0)))); return; }

    if (strcmp(fn, "InitializeCriticalSection") == 0) { (void)get_or_init_cs(arg32(c, 0)); stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "EnterCriticalSection") == 0)      { EnterCriticalSection(get_or_init_cs(arg32(c, 0))); stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "LeaveCriticalSection") == 0)      { LeaveCriticalSection(get_or_init_cs(arg32(c, 0))); stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "DeleteCriticalSection") == 0)     { stdcall_ret(c, 1, 0); return; }

    if (strcmp(fn, "CreateEventA") == 0) {
        HANDLE he = CreateEventA(NULL, (BOOL)arg32(c,1), (BOOL)arg32(c,2), arg32(c,3) ? (LPCSTR)(c->mem_base+arg32(c,3)) : NULL);
        stdcall_ret(c, 4, alloc_win_handle(he)); return;
    }
    if (strcmp(fn, "SetEvent") == 0)   { int hi = lookup_handle_idx(arg32(c,0)); if (hi >= 0) SetEvent(g_hdl_win[hi]); stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "ResetEvent") == 0) { int hi = lookup_handle_idx(arg32(c,0)); if (hi >= 0) ResetEvent(g_hdl_win[hi]); stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "CreateMutexA") == 0) {
        HANDLE hm = CreateMutexA(NULL, (BOOL)arg32(c,1), arg32(c,2) ? (LPCSTR)(c->mem_base+arg32(c,2)) : NULL);
        stdcall_ret(c, 3, alloc_win_handle(hm)); return;
    }
    if (strcmp(fn, "WaitForSingleObject") == 0) {
        int hi = lookup_handle_idx(arg32(c, 0));
        DWORD res = (hi >= 0 && g_hdl_kind[hi] == HK_WIN_HANDLE) ? WaitForSingleObject(g_hdl_win[hi], arg32(c, 1)) : WAIT_OBJECT_0;
        stdcall_ret(c, 2, res); return;
    }
    if (strcmp(fn, "WaitForMultipleObjects") == 0) {
        uint32_t cnt = arg32(c, 0), arr = arg32(c, 1), wait_all = arg32(c, 2), ms = arg32(c, 3);
        HANDLE hh[64];
        DWORD valid = 0;
        if (arr && cnt > 0 && cnt <= 64) {
            for (uint32_t i = 0; i < cnt; ++i) {
                int hi = lookup_handle_idx(hm2_r32(c, arr + i * 4u));
                if (hi >= 0 && g_hdl_kind[hi] == HK_WIN_HANDLE && g_hdl_win[hi]) hh[valid++] = g_hdl_win[hi];
            }
        }
        DWORD res = (valid > 0) ? WaitForMultipleObjects(valid, hh, (BOOL)wait_all, ms) : WAIT_OBJECT_0;
        stdcall_ret(c, 4, res); return;
    }
    if (strcmp(fn, "CreateThread") == 0) {
        uint32_t start_va = arg32(c, 2), param32 = arg32(c, 3), flags = arg32(c, 4), ptid = arg32(c, 5);
        int slot = alloc_worker_slot();
        if (slot < 0) {
            SetLastError(ERROR_TOO_MANY_TCBS);
            stdcall_ret(c, 6, 0u); return;
        }
        ThreadStartPack *pk = (ThreadStartPack *)malloc(sizeof(ThreadStartPack));
        pk->parent   = c;
        pk->start_va = start_va;
        pk->param32  = param32;
        pk->slot     = slot;
        DWORD host_tid = 0;
        HANDLE ht = CreateThread(NULL, 0, guest_thread_proc, pk, flags & CREATE_SUSPENDED, &host_tid);
        if (!ht) {
            free_worker_slot(slot);
            free(pk);
            stdcall_ret(c, 6, 0u); return;
        }
        if (ptid) hm2_w32(c, ptid, host_tid);
        stdcall_ret(c, 6, alloc_win_handle(ht)); return;
    }
    if (strcmp(fn, "GetCurrentProcess") == 0)      { stdcall_ret(c, 0, 0x7FFFFFFFu); return; }
    if (strcmp(fn, "GetCurrentThread") == 0)       { stdcall_ret(c, 0, 0x7FFFFFFEu); return; }
    if (strcmp(fn, "SetThreadPriority") == 0)      { stdcall_ret(c, 2, 1); return; }
    if (strcmp(fn, "SetThreadPriorityBoost") == 0) { stdcall_ret(c, 2, 1); return; }
    if (strcmp(fn, "DisableThreadLibraryCalls") == 0) { stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "GetLastError") == 0)           { stdcall_ret(c, 0, GetLastError()); return; }
    if (strcmp(fn, "FormatMessageA") == 0)         { stdcall_ret(c, 7, 0); return; }
    if (strcmp(fn, "OutputDebugStringA") == 0)     { stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "GlobalAddAtomA") == 0)         { stdcall_ret(c, 1, GlobalAddAtomA((LPCSTR)(c->mem_base + arg32(c,0)))); return; }
    if (strcmp(fn, "GlobalDeleteAtom") == 0)       { stdcall_ret(c, 1, GlobalDeleteAtom((ATOM)arg32(c,0))); return; }
    if (strcmp(fn, "GlobalGetAtomNameA") == 0)     { stdcall_ret(c, 3, GlobalGetAtomNameA((ATOM)arg32(c,0), (LPSTR)(c->mem_base+arg32(c,1)), (int)arg32(c,2))); return; }
    if (strcmp(fn, "ReadProcessMemory") == 0) {
        uint32_t src = arg32(c,1), dst = arg32(c,2), sz = arg32(c,3), prd = arg32(c,4);
        if (src && dst && sz) memcpy(c->mem_base + dst, c->mem_base + src, sz);
        if (prd) hm2_w32(c, prd, sz);
        stdcall_ret(c, 5, 1); return;
    }
    if (strcmp(fn, "SetUnhandledExceptionFilter") == 0) { stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "UnhandledExceptionFilter") == 0)    { stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "SetConsoleCtrlHandler") == 0)       { stdcall_ret(c, 2, 1); return; }
    if (strcmp(fn, "RtlUnwind") == 0)                   { stdcall_ret(c, 4, 0); return; }
    if (strcmp(fn, "ExitProcess") == 0)            { c->exit_code = (int)arg32(c,0); c->halted = true; stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "TerminateProcess") == 0)       { c->exit_code = (int)arg32(c,1); c->halted = true; stdcall_ret(c, 2, 1); return; }

    /* Diagnostic trace if any unexpected import is ever hit */
    FILE *flog = fopen("recomp_unhandled_thunk.log", "ab");
    if (flog) { fprintf(flog, "UNHANDLED THUNK: %s\n", thunk_name); fclose(flog); }
    c->halted = true;
}
