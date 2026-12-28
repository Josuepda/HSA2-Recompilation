/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_android_api.h — Native Android Input, Telemetry & Lifecycle API for Hitman 2 C11 Port
 */
#ifndef HM2_ANDROID_API_H
#define HM2_ANDROID_API_H

#include "hm2/hm2_types.h"
#include "hm2/hm2_config.h"

typedef struct Hm2AndroidTelemetry {
    int      fps;
    int      rss_mb;
    int      avail_mb;
    int      arena_live_mb;
    int      vram_mb;
    int      tex_count;
    int      draws_per_frame;
    float    cpu_ms;
    float    gl_ms;
    float    thermal_c;
    float    render_scale;
    bool     static_recomp;
    char     active_scene[128];
    char     gpu_api[64];
} Hm2AndroidTelemetry;

/* Thread-safe touch / virtual gamepad / keyboard input injection from Android UI thread */
void hm2_android_push_key(uint8_t dik_code, bool down);
void hm2_android_push_mouse_delta(int32_t dx, int32_t dy);
void hm2_android_push_mouse_abs(int32_t x, int32_t y);
void hm2_android_push_touch_mouse(int32_t x, int32_t y); /* Direct touchscreen-to-mouse (syncs both GetCursorPos & DirectInput8 dx/dy!) */
void hm2_android_push_mouse_button(int button_idx, bool down); /* 0=LMB, 1=RMB, 2=MMB */
void hm2_android_push_mouse_wheel(int32_t dz); /* Standard Windows mouse wheel delta (e.g. +120 / -120) */
void hm2_android_push_resize(int width, int height);
void hm2_android_push_surface_destroyed(void);
void hm2_android_push_surface_created(void *native_window, int width, int height);
void hm2_android_request_quit(void);

/* Telemetry & conditional UI state snapshots for Android HUD */
void hm2_android_get_telemetry(Hm2AndroidTelemetry *out_tel);
bool hm2_android_is_scope_active(void);

#endif /* HM2_ANDROID_API_H */
