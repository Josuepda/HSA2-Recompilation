/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HM2_GFX_H
#define HM2_GFX_H

#include "hm2_types.h"
#include "hm2_config.h"
#include "hm2_formats.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
typedef HWND Hm2NativeWindow;
#else
typedef void *Hm2NativeWindow;
#endif

typedef struct Hm2Quad2D {
    float    x, y, w, h;
    float    u0, v0, u1, v1;
    uint32_t color_rgba; /* 0xAABBGGRR or 0xRRGGBBAA: packed R|(G<<8)|(B<<16)|(A<<24) */
    uint32_t tex_id;     /* 0 = solid white internal texture */
} Hm2Quad2D;

typedef struct Hm2Gfx Hm2Gfx;

/* Lifecycle & Backend Switching (Direct3D 11, Vulkan, OpenGL 3.3+, WebGL 2) */
Hm2Gfx     *hm2_gfx_create(Hm2NativeWindow window, int width, int height, Hm2RenderApi requested_api);
void        hm2_gfx_destroy(Hm2Gfx *gfx);
void        hm2_gfx_resize(Hm2Gfx *gfx, int width, int height);
Hm2RenderApi hm2_gfx_active_api(const Hm2Gfx *gfx);
const char *hm2_gfx_adapter_name(const Hm2Gfx *gfx);

/* Texture Management */
uint32_t    hm2_gfx_upload_rgba(Hm2Gfx *gfx, int w, int h, const uint8_t *rgba);
bool        hm2_gfx_update_rgba(Hm2Gfx *gfx, uint32_t tex_id, int w, int h, const uint8_t *rgba);
void        hm2_gfx_free_texture(Hm2Gfx *gfx, uint32_t tex_id);
bool        hm2_gfx_d3d11_create_interop_tex(Hm2Gfx *gfx, int w, int h, uint32_t *out_tex_id,
                                             void **out_d3d_dev, void **out_d3d_tex);

/* Frame & 3D/2D Submission */
void        hm2_gfx_begin_frame(Hm2Gfx *gfx, float r, float g, float b);
void        hm2_gfx_set_camera_3d(Hm2Gfx *gfx, const Hm2Mat4 *view, const Hm2Mat4 *proj);
void        hm2_gfx_draw_mesh(Hm2Gfx *gfx, const Hm2Mesh *mesh, const Hm2Mat4 *model,
                              uint32_t tex_id, bool wireframe, uint32_t tint_rgba);

/* Scaled 2D HUD & Unicode Font Rendering (Supports Latin, Cyrillic, Chinese, Japanese!) */
void        hm2_gfx_draw_rect(Hm2Gfx *gfx, float x, float y, float w, float h, uint32_t rgba);
void        hm2_gfx_draw_tex_rect(Hm2Gfx *gfx, float x, float y, float w, float h,
                                  uint32_t tex_id, uint32_t tint_rgba);
void        hm2_gfx_draw_tex_rect_flipped(Hm2Gfx *gfx, float x, float y, float w, float h,
                                          uint32_t tex_id, uint32_t tint_rgba);
float       hm2_gfx_draw_text_utf8(Hm2Gfx *gfx, float x, float y, float pixel_height,
                                   uint32_t rgba, const char *utf8_text);
float       hm2_gfx_measure_text_utf8(Hm2Gfx *gfx, float pixel_height, const char *utf8_text);
void        hm2_gfx_end_frame(Hm2Gfx *gfx, bool vsync);

/* Matrix & Widescreen Hor+ Helpers */
Hm2Mat4     hm2_mat4_identity(void);
Hm2Mat4     hm2_mat4_mul(const Hm2Mat4 *a, const Hm2Mat4 *b);
Hm2Mat4     hm2_mat4_perspective_horplus(float base_vfov_deg, int win_w, int win_h,
                                         Hm2AspectMode mode, float znear, float zfar);
Hm2Mat4     hm2_mat4_lookat(Hm2Vec3 eye, Hm2Vec3 target, Hm2Vec3 up);
Hm2Mat4     hm2_mat4_translate_scale_rot_y(Hm2Vec3 pos, float scale, float yaw_rad);

#endif /* HM2_GFX_H */
