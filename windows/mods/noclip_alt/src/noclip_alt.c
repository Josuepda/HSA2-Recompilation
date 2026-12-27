/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * noclip_alt.dll — 100% Independent No-Clip Mod Plugin for Hitman 2: Silent Assassin Recomp (x64)
 *
 * Press Alt in-game to toggle free 6-DOF No-Clip flight (WASD / Arrows + Space / Ctrl + Shift).
 * Zero code inside hm2_recomp.exe — loaded dynamically from mods/noclip_alt/noclip_alt.dll
 * only when enabled in the Launcher.
 */

#include "hm2/hm2_mod_api.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static Hm2ModHostApi  g_api;
static volatile bool  g_active      = false;
static volatile bool  g_want_toggle = false;
static uint32_t       g_last_player = 0;
static uint32_t       g_scratch_va  = 0;
static float          g_pos[3]      = { 0.0f, 0.0f, 0.0f };
static float          g_fwd_sign    = 1.0f;
static bool           g_sign_known  = false;
static LARGE_INTEGER  g_qpc_freq    = {0};
static LARGE_INTEGER  g_qpc_prev    = {0};

static inline uint32_t zgeom_get_matpos(const uint8_t *mem, uint32_t zgeom_va) {
    if (zgeom_va < 0x10000u) return 0u;
    uint32_t base = *(const uint32_t *)(mem + zgeom_va + 0x08u);
    return (base >= 0x10000u) ? base : 0u;
}

static void geom_local_to_world_pos(const uint8_t *mem, uint32_t matpos_va, float out[3]) {
    float vx = 0.0f, vy = 0.0f, vz = 0.0f;
    uint32_t node = matpos_va;
    for (int guard = 0; node >= 0x10000u && guard < 32; ++guard) {
        const float *m = (const float *)(mem + node);
        float nx = vx * m[6] + vy * m[3] + vz * m[0] + m[9];
        float ny = vx * m[7] + vy * m[4] + vz * m[1] + m[10];
        float nz = vx * m[8] + vy * m[5] + vz * m[2] + m[11];
        vx = nx; vy = ny; vz = nz;
        node = *(const uint32_t *)(mem + node + 0x50u);
    }
    out[0] = vx; out[1] = vy; out[2] = vz;
}

static void geom_local_to_world_dir(const uint8_t *mem, uint32_t matpos_va, float ix, float iy, float iz, float out[3]) {
    float vx = ix, vy = iy, vz = iz;
    uint32_t node = matpos_va;
    for (int guard = 0; node >= 0x10000u && guard < 32; ++guard) {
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

static void geom_world_mat3(const uint8_t *mem, uint32_t matpos_va, float out_m[9]) {
    geom_local_to_world_dir(mem, matpos_va, 0.0f, 0.0f, 1.0f, &out_m[0]);
    geom_local_to_world_dir(mem, matpos_va, 0.0f, 1.0f, 0.0f, &out_m[3]);
    geom_local_to_world_dir(mem, matpos_va, 1.0f, 0.0f, 0.0f, &out_m[6]);
}

static bool noclip_on_window_msg(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT *out_res) {
    (void)hwnd;
    if (msg == WM_SYSCOMMAND && (wp & 0xFFF0u) == SC_KEYMENU) {
        *out_res = 0;
        return true; /* Prevent Alt from triggering Windows titlebar system menu */
    }
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && wp == VK_MENU) {
        if (!(lp & (1L << 30))) {
            g_want_toggle = true;
        }
        *out_res = 0;
        return true;
    }
    return false;
}

static bool noclip_should_suppress_dik(uint8_t dik) {
    if (!g_active) return false;
    switch (dik) {
        case 0x11: /* W */ case 0x1E: /* A */ case 0x1F: /* S */ case 0x20: /* D */
        case 0xC8: /* UP */ case 0xD0: /* DOWN */ case 0xCB: /* LEFT */ case 0xCD: /* RIGHT */
        case 0x39: /* SPACE */ case 0x1D: /* LCTRL */ case 0x9D: /* RCTRL */
        case 0x2A: /* LSHIFT */ case 0x36: /* RSHIFT */
        case 0x38: /* LALT */ case 0xB8: /* RALT */ case 0x2E: /* C */
            return true;
        default:
            return false;
    }
}

static void noclip_on_player_update(void *cpu, uint32_t zplayer) {
    uint8_t *mem = g_api.mem_base;
    if (!mem || zplayer < 0x10000u) return;

    if (zplayer != g_last_player) {
        g_last_player = zplayer;
        g_active      = false;
        g_want_toggle = false;
        g_sign_known  = false;
        g_api.set_window_title("Hitman 2: Silent Assassin (x64 Recomp)");
    }

    uint32_t vtbl = *(const uint32_t *)(mem + zplayer);
    if (vtbl < 0x00400000u || vtbl >= 0x00700000u) return;
    uint32_t fn_get_geom = *(const uint32_t *)(mem + vtbl + 0x24u);
    uint32_t fn_teleport = *(const uint32_t *)(mem + vtbl + 0x34Cu);
    if (fn_get_geom < 0x00400000u || fn_teleport < 0x00400000u) return;

    if (g_want_toggle) {
        g_want_toggle = false;
        g_active = !g_active;
        if (g_active) {
            uint32_t pgeom = g_api.invoke_thiscall(cpu, fn_get_geom, zplayer, 0, NULL);
            uint32_t pbase = zgeom_get_matpos(mem, pgeom);
            if (pbase) {
                geom_local_to_world_pos(mem, pbase, g_pos);
            }
            QueryPerformanceFrequency(&g_qpc_freq);
            QueryPerformanceCounter(&g_qpc_prev);
            g_api.set_window_title("Hitman 2: Silent Assassin (x64 Recomp) [NO-CLIP: ON | Alt: Desativar | WASD + Espaco/Ctrl + Shift]");
        } else {
            g_api.set_window_title("Hitman 2: Silent Assassin (x64 Recomp)");
        }
    }

    if (!g_active) return;

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    float dt = (g_qpc_freq.QuadPart > 0)
        ? (float)((double)(now.QuadPart - g_qpc_prev.QuadPart) / (double)g_qpc_freq.QuadPart)
        : 0.016f;
    g_qpc_prev = now;
    if (dt < 0.001f) dt = 0.001f;
    if (dt > 0.05f)  dt = 0.05f;

    uint32_t pgeom = g_api.invoke_thiscall(cpu, fn_get_geom, zplayer, 0, NULL);
    uint32_t pbase = zgeom_get_matpos(mem, pgeom);
    float fwd[3] = { 0.0f, 0.0f, 1.0f };
    float rgt[3] = { 1.0f, 0.0f, 0.0f };
    float cpos[3] = { 0.0f, 0.0f, 0.0f };

    bool has_cam = (g_api.get_camera_pose != NULL) &&
                   g_api.get_camera_pose(cpu, cpos, fwd, rgt);
    if (has_cam) {
        if (!g_sign_known) {
            float dx = g_pos[0] - cpos[0];
            float dy = g_pos[1] - cpos[1];
            float dz = g_pos[2] - cpos[2];
            if (dx * dx + dy * dy + dz * dz > 100.0f) {
                float d = fwd[0] * dx + fwd[1] * dy + fwd[2] * dz;
                g_fwd_sign   = (d >= 0.0f) ? 1.0f : -1.0f;
                g_sign_known = true;
            }
        }
        fwd[0] *= g_fwd_sign;
        fwd[1] *= g_fwd_sign;
        fwd[2] *= g_fwd_sign;
    } else if (pbase) {
        geom_local_to_world_dir(mem, pbase, 0.0f, 0.0f, 1.0f, fwd);
        geom_local_to_world_dir(mem, pbase, 1.0f, 0.0f, 0.0f, rgt);
        fwd[0] *= g_fwd_sign;
        fwd[1] *= g_fwd_sign;
        fwd[2] *= g_fwd_sign;
    }

    float move_f = 0.0f, move_r = 0.0f, move_u = 0.0f;
    if ((GetAsyncKeyState('W') & 0x8000) || (GetAsyncKeyState(VK_UP)    & 0x8000)) move_f += 1.0f;
    if ((GetAsyncKeyState('S') & 0x8000) || (GetAsyncKeyState(VK_DOWN)  & 0x8000)) move_f -= 1.0f;
    if ((GetAsyncKeyState('D') & 0x8000) || (GetAsyncKeyState(VK_RIGHT) & 0x8000)) move_r += 1.0f;
    if ((GetAsyncKeyState('A') & 0x8000) || (GetAsyncKeyState(VK_LEFT)  & 0x8000)) move_r -= 1.0f;
    if (GetAsyncKeyState(VK_SPACE) & 0x8000) move_u += 1.0f;
    if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) || (GetAsyncKeyState('C') & 0x8000)) move_u -= 1.0f;

    float speed = (GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 1400.0f : 450.0f;
    g_pos[0] += (fwd[0] * move_f + rgt[0] * move_r) * speed * dt;
    g_pos[1] += (fwd[1] * move_f + rgt[1] * move_r + move_u) * speed * dt;
    g_pos[2] += (fwd[2] * move_f + rgt[2] * move_r) * speed * dt;

    if (!g_scratch_va) {
        g_scratch_va = g_api.arena_alloc(cpu, 64);
    }
    if (g_scratch_va) {
        uint32_t mat_va = g_scratch_va;
        uint32_t pos_va = g_scratch_va + 36u;
        float pmat[9] = { 0,0,1, 0,1,0, 1,0,0 };
        if (pbase) {
            geom_world_mat3(mem, pbase, pmat);
        }
        memcpy(mem + mat_va, pmat, 36);
        memcpy(mem + pos_va, g_pos, 12);
        uint32_t targs[2] = { mat_va, pos_va };
        g_api.invoke_thiscall(cpu, fn_teleport, zplayer, 2, targs);
    }
}

static void noclip_on_frame_present(void *cpu, int fb_w, int fb_h) {
    (void)cpu; (void)fb_w; (void)fb_h;
    if (!g_active) return;
    if (g_api.host_struct_size < sizeof(Hm2ModHostApi) || !g_api.hud_draw_rect || !g_api.hud_draw_text) return;
    char hud[192];
    snprintf(hud, sizeof(hud), "NO-CLIP ON | X: %.1f  Y: %.1f  Z: %.1f | Alt: Sair | Shift: Turbo",
             g_pos[0], g_pos[1], g_pos[2]);
    g_api.hud_draw_rect(14.0f, 14.0f, 540.0f, 32.0f, 0xCC14161Cu);
    g_api.hud_draw_rect(14.0f, 14.0f, 4.0f, 32.0f, 0xFF261EC8u);
    g_api.hud_draw_text(26.0f, 20.0f, 16.0f, 0xFFF4F6FAu, hud);
}

static void noclip_on_shutdown(void) {
    g_active = false;
}

__declspec(dllexport) bool hm2_mod_init(const Hm2ModHostApi *api, Hm2ModCallbacks *out_cb) {
    if (!api || !out_cb || api->api_version != HM2_MOD_API_VERSION) return false;
    g_api = *api;
    out_cb->on_player_update    = noclip_on_player_update;
    out_cb->on_window_msg       = noclip_on_window_msg;
    out_cb->should_suppress_dik = noclip_should_suppress_dik;
    out_cb->on_shutdown         = noclip_on_shutdown;
    out_cb->on_frame_present    = noclip_on_frame_present;
    return true;
}
