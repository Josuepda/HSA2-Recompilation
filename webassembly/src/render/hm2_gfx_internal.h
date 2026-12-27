/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HM2_GFX_INTERNAL_H
#define HM2_GFX_INTERNAL_H

#include "hm2/hm2_gfx.h"

#define HM2_MAX_TEXTURES   4096
#define HM2_TEXT_CACHE_CAP 256

typedef struct Hm2BackendOps {
    bool     (*init)(Hm2Gfx *gfx);
    void     (*shutdown)(Hm2Gfx *gfx);
    void     (*resize)(Hm2Gfx *gfx, int w, int h);
    uint32_t (*upload_rgba)(Hm2Gfx *gfx, int w, int h, const uint8_t *rgba);
    bool     (*update_rgba)(Hm2Gfx *gfx, uint32_t tex_id, int w, int h, const uint8_t *rgba);
    void     (*free_tex)(Hm2Gfx *gfx, uint32_t tex_id);
    void     (*begin_frame)(Hm2Gfx *gfx, float r, float g, float b);
    void     (*draw_mesh)(Hm2Gfx *gfx, const Hm2Mesh *mesh, const Hm2Mat4 *mvp,
                          uint32_t tex_id, bool wireframe, uint32_t tint_rgba);
    void     (*draw_quad)(Hm2Gfx *gfx, const Hm2Quad2D *q);
    void     (*end_frame)(Hm2Gfx *gfx, bool vsync);
} Hm2BackendOps;

typedef struct Hm2TextCacheEntry {
    uint64_t hash;
    int      px_height;
    char     text[512];
    uint32_t tex_id;
    int      tex_w;
    int      tex_h;
    uint64_t last_used;
} Hm2TextCacheEntry;

struct Hm2Gfx {
    Hm2NativeWindow   hwnd;
    int               width;
    int               height;
    Hm2RenderApi      api;
    char              adapter_name[128];
    Hm2Mat4           view;
    Hm2Mat4           proj;
    Hm2Mat4           vp;
    uint32_t          white_tex;
    uint64_t          frame_no;
    Hm2TextCacheEntry text_cache[HM2_TEXT_CACHE_CAP];
#ifdef _WIN32
    HDC               font_dc;
    HFONT             cached_hfont;
    int               cached_font_px;
#endif
    Hm2BackendOps     ops;
    void             *backend_data;
};

bool hm2_backend_d3d11_setup(Hm2Gfx *gfx);
bool hm2_backend_vulkan_setup(Hm2Gfx *gfx);
bool hm2_backend_opengl_setup(Hm2Gfx *gfx);
bool hm2_backend_webgl2_setup(Hm2Gfx *gfx);

#endif /* HM2_GFX_INTERNAL_H */
