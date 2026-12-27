/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "hm2_gfx_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>

EM_JS(uint8_t *, hm2_js_rasterize_utf8_text, (const char *utf8_ptr, int px_height, int *out_w, int *out_h), {
    var text = UTF8ToString(utf8_ptr);
    if (!Module._hm2FontCanvas) {
        Module._hm2FontCanvas = document.createElement('canvas');
        Module._hm2FontCtx = Module._hm2FontCanvas.getContext('2d', { willReadFrequently: true });
    }
    var ctx = Module._hm2FontCtx;
    var fontSpec = '600 ' + px_height + 'px "Segoe UI", system-ui, -apple-system, sans-serif';
    ctx.font = fontSpec;
    var m = ctx.measureText(text);
    var tw = Math.max(4, Math.min(2048, Math.ceil(m.width) + 6));
    var th = Math.max(4, Math.min(256, Math.ceil(px_height * 1.35) + 4));
    Module._hm2FontCanvas.width = tw;
    Module._hm2FontCanvas.height = th;
    ctx.font = fontSpec;
    ctx.clearRect(0, 0, tw, th);
    ctx.textBaseline = 'top';
    ctx.fillStyle = '#ffffff';
    ctx.fillText(text, 2, 2);
    var img = ctx.getImageData(0, 0, tw, th).data;
    var nbytes = tw * th * 4;
    var ptr = _malloc(nbytes);
    HEAPU8.set(img, ptr);
    setValue(out_w, tw, 'i32');
    setValue(out_h, th, 'i32');
    return ptr;
});
#endif

/* ============================================================================
 * 3D Math & Widescreen Hor+ Projection
 * ============================================================================ */
Hm2Mat4 hm2_mat4_identity(void) {
    Hm2Mat4 r;
    memset(&r, 0, sizeof(r));
    r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
    return r;
}

Hm2Mat4 hm2_mat4_mul(const Hm2Mat4 *a, const Hm2Mat4 *b) {
    Hm2Mat4 r;
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            r.m[col * 4 + row] =
                a->m[0 * 4 + row] * b->m[col * 4 + 0] +
                a->m[1 * 4 + row] * b->m[col * 4 + 1] +
                a->m[2 * 4 + row] * b->m[col * 4 + 2] +
                a->m[3 * 4 + row] * b->m[col * 4 + 3];
        }
    }
    return r;
}

Hm2Mat4 hm2_mat4_perspective_horplus(float base_vfov_deg, int win_w, int win_h,
                                     Hm2AspectMode mode, float znear, float zfar) {
    if (win_h <= 0) win_h = 1;
    if (win_w <= 0) win_w = 1;
    float real_aspect = (float)win_w / (float)win_h;
    float eff_aspect = real_aspect;

    if (mode == HM2_ASPECT_16_9) eff_aspect = 16.0f / 9.0f;
    else if (mode == HM2_ASPECT_21_9) eff_aspect = 21.0f / 9.0f;
    else if (mode == HM2_ASPECT_4_3_PILLAR) eff_aspect = real_aspect;
    else if (mode == HM2_ASPECT_STRETCH) eff_aspect = 4.0f / 3.0f;

    /* Hor+ keeps vertical FOV constant relative to 4:3 baseline and expands horizontal FOV cleanly */
    float vfov_rad = base_vfov_deg * (3.1415926535f / 180.0f);
    float f = 1.0f / tanf(vfov_rad * 0.5f);

    Hm2Mat4 r;
    memset(&r, 0, sizeof(r));
    r.m[0]  = f / eff_aspect;
    r.m[5]  = f;
    r.m[10] = zfar / (znear - zfar);
    r.m[11] = -1.0f;
    r.m[14] = (zfar * znear) / (znear - zfar);
    return r;
}

Hm2Mat4 hm2_mat4_lookat(Hm2Vec3 eye, Hm2Vec3 target, Hm2Vec3 up) {
    float fx = target.x - eye.x, fy = target.y - eye.y, fz = target.z - eye.z;
    float fl = sqrtf(fx*fx + fy*fy + fz*fz);
    if (fl > 1e-6f) { fx /= fl; fy /= fl; fz /= fl; }

    float sx = fy * up.z - fz * up.y;
    float sy = fz * up.x - fx * up.z;
    float sz = fx * up.y - fy * up.x;
    float sl = sqrtf(sx*sx + sy*sy + sz*sz);
    if (sl > 1e-6f) { sx /= sl; sy /= sl; sz /= sl; }

    float ux = sy * fz - sz * fy;
    float uy = sz * fx - sx * fz;
    float uz = sx * fy - sy * fx;

    Hm2Mat4 r = hm2_mat4_identity();
    r.m[0] = sx;  r.m[4] = sy;  r.m[8]  = sz;  r.m[12] = -(sx*eye.x + sy*eye.y + sz*eye.z);
    r.m[1] = ux;  r.m[5] = uy;  r.m[9]  = uz;  r.m[13] = -(ux*eye.x + uy*eye.y + uz*eye.z);
    r.m[2] = -fx; r.m[6] = -fy; r.m[10] = -fz; r.m[14] =  (fx*eye.x + fy*eye.y + fz*eye.z);
    return r;
}

Hm2Mat4 hm2_mat4_translate_scale_rot_y(Hm2Vec3 pos, float scale, float yaw_rad) {
    float c = cosf(yaw_rad) * scale;
    float s = sinf(yaw_rad) * scale;
    Hm2Mat4 r = hm2_mat4_identity();
    r.m[0]  =  c; r.m[8]  = s;
    r.m[5]  =  scale;
    r.m[2]  = -s; r.m[10] = c;
    r.m[12] = pos.x; r.m[13] = pos.y; r.m[14] = pos.z;
    return r;
}

/* ============================================================================
 * Unicode UTF-8 Text Rasterizer Cache (Supports PT/ES/FR/DE/IT + RU + ZH + JA!)
 * ============================================================================ */
static uint64_t fnv1a_str(const char *s, int px) {
    uint64_t h = 1469598103934665603ULL ^ (uint64_t)(uint32_t)px;
    while (*s) {
        h ^= (uint8_t)*s++;
        h *= 1099511628211ULL;
    }
    return h;
}

static Hm2TextCacheEntry *get_or_rasterize_text(Hm2Gfx *gfx, int px_height, const char *utf8_text) {
    if (!utf8_text || !utf8_text[0]) return NULL;
    if (px_height < 10) px_height = 10;
    if (px_height > 72) px_height = 72;
    /* Quantize height to multiples of 2px to maximize cache hit rate during HUD scaling */
    px_height = (px_height + 1) & ~1;

    uint64_t h = fnv1a_str(utf8_text, px_height);
    int victim = 0;
    uint64_t oldest = UINT64_MAX;

    for (int i = 0; i < HM2_TEXT_CACHE_CAP; ++i) {
        Hm2TextCacheEntry *e = &gfx->text_cache[i];
        if (e->tex_id != 0 && e->hash == h && e->px_height == px_height && strcmp(e->text, utf8_text) == 0) {
            e->last_used = gfx->frame_no;
            return e;
        }
        if (e->tex_id == 0) {
            victim = i;
            oldest = 0;
        } else if (e->last_used < oldest) {
            oldest = e->last_used;
            victim = i;
        }
    }

    int tw = 0, th = 0;
    uint8_t *rgba = NULL;
#ifdef _WIN32
    if (!gfx->font_dc) {
        gfx->font_dc = CreateCompatibleDC(NULL);
    }
    if (gfx->cached_font_px != px_height || !gfx->cached_hfont) {
        if (gfx->cached_hfont) DeleteObject(gfx->cached_hfont);
        gfx->cached_hfont = CreateFontW(
            -px_height, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI"
        );
        gfx->cached_font_px = px_height;
    }
    SelectObject(gfx->font_dc, gfx->cached_hfont);

    wchar_t wbuf[512];
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8_text, -1, wbuf, 511);
    if (wlen <= 1) return NULL;

    RECT rc = { 0, 0, 2048, 256 };
    DrawTextW(gfx->font_dc, wbuf, -1, &rc, DT_CALCRECT | DT_NOPREFIX | DT_SINGLELINE);
    tw = (rc.right - rc.left) + 6;
    th = (rc.bottom - rc.top) + 4;
    if (tw < 4) tw = 4;
    if (th < 4) th = 4;
    if (tw > 2048) tw = 2048;
    if (th > 256) th = 256;

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = tw;
    bmi.bmiHeader.biHeight      = -th; /* Top-down DIB */
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    uint8_t *dib_bits = NULL;
    HBITMAP hbm = CreateDIBSection(gfx->font_dc, &bmi, DIB_RGB_COLORS, (void **)&dib_bits, NULL, 0);
    if (!hbm || !dib_bits) return NULL;

    HGDIOBJ old_bm = SelectObject(gfx->font_dc, hbm);
    memset(dib_bits, 0, (size_t)tw * th * 4);
    SetBkMode(gfx->font_dc, TRANSPARENT);
    SetTextColor(gfx->font_dc, RGB(255, 255, 255));
    RECT draw_rc = { 2, 2, tw - 2, th - 2 };
    DrawTextW(gfx->font_dc, wbuf, -1, &draw_rc, DT_LEFT | DT_TOP | DT_NOPREFIX | DT_SINGLELINE);

    rgba = (uint8_t *)malloc((size_t)tw * th * 4);
    for (int i = 0; i < tw * th; ++i) {
        uint8_t b = dib_bits[i * 4 + 0];
        uint8_t g = dib_bits[i * 4 + 1];
        uint8_t r = dib_bits[i * 4 + 2];
        uint8_t lum = (uint8_t)(((int)r + (int)g * 2 + (int)b) / 4);
        rgba[i * 4 + 0] = 255;
        rgba[i * 4 + 1] = 255;
        rgba[i * 4 + 2] = 255;
        rgba[i * 4 + 3] = lum;
    }

    SelectObject(gfx->font_dc, old_bm);
    DeleteObject(hbm);
#elif defined(__EMSCRIPTEN__)
    rgba = hm2_js_rasterize_utf8_text(utf8_text, px_height, &tw, &th);
    if (!rgba || tw <= 0 || th <= 0) {
        free(rgba);
        return NULL;
    }
#else
    return NULL;
#endif

    Hm2TextCacheEntry *slot = &gfx->text_cache[victim];
    if (slot->tex_id != 0) {
        gfx->ops.free_tex(gfx, slot->tex_id);
    }
    slot->hash      = h;
    slot->px_height = px_height;
    snprintf(slot->text, sizeof(slot->text), "%s", utf8_text);
    slot->tex_id    = gfx->ops.upload_rgba(gfx, tw, th, rgba);
    slot->tex_w     = tw;
    slot->tex_h     = th;
    slot->last_used = gfx->frame_no;
    free(rgba);
    return slot;
}

/* ============================================================================
 * Public Graphics API Dispatch
 * ============================================================================ */
Hm2Gfx *hm2_gfx_create(Hm2NativeWindow window, int width, int height, Hm2RenderApi requested_api) {
    Hm2Gfx *gfx = (Hm2Gfx *)calloc(1, sizeof(Hm2Gfx));
    if (!gfx) return NULL;
    gfx->hwnd   = window;
    gfx->width  = (width > 64) ? width : 1920;
    gfx->height = (height > 64) ? height : 1080;
    gfx->view   = hm2_mat4_identity();
    gfx->proj   = hm2_mat4_identity();
    gfx->vp     = hm2_mat4_identity();

    bool ok = false;
#ifdef __EMSCRIPTEN__
    (void)requested_api;
    gfx->api = HM2_RENDER_WEBGL2;
    if (hm2_backend_webgl2_setup(gfx)) ok = gfx->ops.init(gfx);
#else
    /* Try requested API first; fallback gracefully if hardware/driver is unavailable */
    Hm2RenderApi order[3] = { requested_api, HM2_RENDER_D3D11, HM2_RENDER_OPENGL };
    if (requested_api == HM2_RENDER_D3D11) {
        order[1] = HM2_RENDER_OPENGL;
        order[2] = HM2_RENDER_VULKAN;
    }

    for (int i = 0; i < 3 && !ok; ++i) {
        gfx->api = order[i];
        if (order[i] == HM2_RENDER_D3D11 && hm2_backend_d3d11_setup(gfx)) ok = gfx->ops.init(gfx);
        else if (order[i] == HM2_RENDER_VULKAN && hm2_backend_vulkan_setup(gfx)) ok = gfx->ops.init(gfx);
        else if (order[i] == HM2_RENDER_OPENGL && hm2_backend_opengl_setup(gfx)) ok = gfx->ops.init(gfx);
    }
#endif
    if (!ok) {
        free(gfx);
        return NULL;
    }

    uint8_t white_px[16];
    memset(white_px, 255, sizeof(white_px));
    gfx->white_tex = gfx->ops.upload_rgba(gfx, 2, 2, white_px);
    return gfx;
}

void hm2_gfx_destroy(Hm2Gfx *gfx) {
    if (!gfx) return;
    for (int i = 0; i < HM2_TEXT_CACHE_CAP; ++i) {
        if (gfx->text_cache[i].tex_id) gfx->ops.free_tex(gfx, gfx->text_cache[i].tex_id);
    }
    if (gfx->white_tex) gfx->ops.free_tex(gfx, gfx->white_tex);
    if (gfx->ops.shutdown) gfx->ops.shutdown(gfx);
#ifdef _WIN32
    if (gfx->cached_hfont) DeleteObject(gfx->cached_hfont);
    if (gfx->font_dc) DeleteDC(gfx->font_dc);
#endif
    free(gfx);
}

void hm2_gfx_resize(Hm2Gfx *gfx, int width, int height) {
    if (!gfx || width < 16 || height < 16) return;
    if (gfx->width == width && gfx->height == height) return;
    gfx->width  = width;
    gfx->height = height;
    if (gfx->ops.resize) gfx->ops.resize(gfx, width, height);
}

Hm2RenderApi hm2_gfx_active_api(const Hm2Gfx *gfx) { return gfx ? gfx->api : HM2_RENDER_D3D11; }
const char  *hm2_gfx_adapter_name(const Hm2Gfx *gfx) { return gfx ? gfx->adapter_name : ""; }

uint32_t hm2_gfx_upload_rgba(Hm2Gfx *gfx, int w, int h, const uint8_t *rgba) {
    if (!gfx || !rgba || w <= 0 || h <= 0) return 0;
    return gfx->ops.upload_rgba(gfx, w, h, rgba);
}

bool hm2_gfx_update_rgba(Hm2Gfx *gfx, uint32_t tex_id, int w, int h, const uint8_t *rgba) {
    if (!gfx || !rgba || tex_id == 0 || w <= 0 || h <= 0 || !gfx->ops.update_rgba) return false;
    return gfx->ops.update_rgba(gfx, tex_id, w, h, rgba);
}

void hm2_gfx_free_texture(Hm2Gfx *gfx, uint32_t tex_id) {
    if (!gfx || tex_id == 0 || tex_id == gfx->white_tex) return;
    gfx->ops.free_tex(gfx, tex_id);
}

void hm2_gfx_begin_frame(Hm2Gfx *gfx, float r, float g, float b) {
    if (!gfx) return;
    gfx->frame_no++;
    gfx->ops.begin_frame(gfx, r, g, b);
}

void hm2_gfx_set_camera_3d(Hm2Gfx *gfx, const Hm2Mat4 *view, const Hm2Mat4 *proj) {
    if (!gfx) return;
    gfx->view = *view;
    gfx->proj = *proj;
    gfx->vp   = hm2_mat4_mul(proj, view);
}

void hm2_gfx_draw_mesh(Hm2Gfx *gfx, const Hm2Mesh *mesh, const Hm2Mat4 *model,
                       uint32_t tex_id, bool wireframe, uint32_t tint_rgba) {
    if (!gfx || !mesh || mesh->index_count == 0) return;
    Hm2Mat4 mvp = model ? hm2_mat4_mul(&gfx->vp, model) : gfx->vp;
    uint32_t tid = tex_id ? tex_id : gfx->white_tex;
    gfx->ops.draw_mesh(gfx, mesh, &mvp, tid, wireframe, tint_rgba);
}

void hm2_gfx_draw_rect(Hm2Gfx *gfx, float x, float y, float w, float h, uint32_t rgba) {
    if (!gfx) return;
    Hm2Quad2D q = { x, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, rgba, gfx->white_tex };
    gfx->ops.draw_quad(gfx, &q);
}

void hm2_gfx_draw_tex_rect(Hm2Gfx *gfx, float x, float y, float w, float h,
                           uint32_t tex_id, uint32_t tint_rgba) {
    if (!gfx) return;
    Hm2Quad2D q = { x, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, tint_rgba, tex_id ? tex_id : gfx->white_tex };
    gfx->ops.draw_quad(gfx, &q);
}

void hm2_gfx_draw_tex_rect_flipped(Hm2Gfx *gfx, float x, float y, float w, float h,
                                   uint32_t tex_id, uint32_t tint_rgba) {
    if (!gfx) return;
    Hm2Quad2D q = { x, y, w, h, 0.0f, 1.0f, 1.0f, 0.0f, tint_rgba, tex_id ? tex_id : gfx->white_tex };
    gfx->ops.draw_quad(gfx, &q);
}

float hm2_gfx_draw_text_utf8(Hm2Gfx *gfx, float x, float y, float pixel_height,
                             uint32_t rgba, const char *utf8_text) {
    if (!gfx || !utf8_text || !utf8_text[0]) return 0.0f;
    Hm2TextCacheEntry *e = get_or_rasterize_text(gfx, (int)(pixel_height + 0.5f), utf8_text);
    if (!e || !e->tex_id) return 0.0f;
    float scale = pixel_height / (float)e->px_height;
    float dw = (float)e->tex_w * scale;
    float dh = (float)e->tex_h * scale;
    Hm2Quad2D q = { x, y, dw, dh, 0.0f, 0.0f, 1.0f, 1.0f, rgba, e->tex_id };
    gfx->ops.draw_quad(gfx, &q);
    return dw;
}

float hm2_gfx_measure_text_utf8(Hm2Gfx *gfx, float pixel_height, const char *utf8_text) {
    if (!gfx || !utf8_text || !utf8_text[0]) return 0.0f;
    Hm2TextCacheEntry *e = get_or_rasterize_text(gfx, (int)(pixel_height + 0.5f), utf8_text);
    if (!e) return 0.0f;
    return (float)e->tex_w * (pixel_height / (float)e->px_height);
}

void hm2_gfx_end_frame(Hm2Gfx *gfx, bool vsync) {
    if (!gfx) return;
    gfx->ops.end_frame(gfx, vsync);
}
