/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_gl1_linux.c — Native Linux OpenGL 1.x Compatibility Profile Backend (via SDL2 + libGL)
 *
 * Implements the hm2_gl1_* interface directly on top of hardware desktop OpenGL,
 * passing Hitman 2's Glacier 1 Engine OpenGL calls straight to the GPU with
 * Hor+ Widescreen projection scaling.
 */
#if defined(__linux__) && !defined(__EMSCRIPTEN__)

#include "hm2/hm2_gl1_webgl2.h"
#include "hm2/hm2_sdl2_dyn.h"
#include "hm2/hm2_gl_overlay.h"
#include "hm2/hm2_platform.h"
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Standard OpenGL constants */
#define GL_PROJECTION 0x1701u
#define GL_MODELVIEW  0x1700u
#define GL_FRONT      0x0404u
#define GL_FRONT_LEFT 0x0400u
#define GL_EXTENSIONS 0x1F03u
#define GL_VENDOR     0x1F00u
#define GL_RENDERER   0x1F01u
#define GL_VERSION    0x1F02u

/* Dynamically loaded OpenGL 1.x / 2.x function pointers */
typedef struct Hm2GlApi {
    void *lib_gl;
    void (*GenTextures)(int32_t, uint32_t *);
    void (*DeleteTextures)(int32_t, const uint32_t *);
    void (*BindTexture)(uint32_t, uint32_t);
    void (*TexParameteri)(uint32_t, uint32_t, int32_t);
    void (*TexEnvi)(uint32_t, uint32_t, int32_t);
    void (*TexEnvf)(uint32_t, uint32_t, float);
    void (*TexGenf)(uint32_t, uint32_t, float);
    void (*TexImage2D)(uint32_t, int32_t, int32_t, int32_t, int32_t, int32_t, uint32_t, uint32_t, const void *);
    void (*TexSubImage2D)(uint32_t, int32_t, int32_t, int32_t, int32_t, int32_t, uint32_t, uint32_t, const void *);
    void (*CompressedTexImage2D)(uint32_t, int32_t, uint32_t, int32_t, int32_t, int32_t, int32_t, const void *);
    void (*PixelStorei)(uint32_t, int32_t);
    void (*ActiveTexture)(uint32_t);

    void (*Enable)(uint32_t);
    void (*Disable)(uint32_t);
    void (*BlendFunc)(uint32_t, uint32_t);
    void (*BlendEquation)(uint32_t);
    void (*AlphaFunc)(uint32_t, float);
    void (*DepthFunc)(uint32_t);
    void (*DepthMask)(uint8_t);
    void (*CullFace)(uint32_t);
    void (*ShadeModel)(uint32_t);
    void (*PolygonMode)(uint32_t, uint32_t);
    void (*ColorMaterial)(uint32_t, uint32_t);
    void (*ClearColor)(float, float, float, float);
    void (*Clear)(uint32_t);
    void (*Viewport)(int32_t, int32_t, int32_t, int32_t);
    void (*Scissor)(int32_t, int32_t, int32_t, int32_t);
    void (*DrawBuffer)(uint32_t);
    void (*ReadBuffer)(uint32_t);
    void (*Flush)(void);
    void (*Finish)(void);

    void (*MatrixMode)(uint32_t);
    void (*LoadIdentity)(void);
    void (*LoadMatrixf)(const float *);
    void (*PushMatrix)(void);
    void (*PopMatrix)(void);
    void (*PushAttrib)(uint32_t);
    void (*PopAttrib)(void);
    void (*LineWidth)(float);
    void (*Frustum)(double, double, double, double, double, double);
    void (*Ortho)(double, double, double, double, double, double);

    void (*Fogi)(uint32_t, int32_t);
    void (*Fogf)(uint32_t, float);
    void (*Fogfv)(uint32_t, const float *);
    void (*Lightf)(uint32_t, uint32_t, float);
    void (*Lightfv)(uint32_t, uint32_t, const float *);
    void (*LightModelfv)(uint32_t, const float *);
    void (*Materialfv)(uint32_t, uint32_t, const float *);

    void (*Begin)(uint32_t);
    void (*End)(void);
    void (*Vertex2f)(float, float);
    void (*Vertex3f)(float, float, float);
    void (*Vertex3fv)(const float *);
    void (*TexCoord2f)(float, float);
    void (*Color4f)(float, float, float, float);
    void (*Color4ub)(uint8_t, uint8_t, uint8_t, uint8_t);

    void (*EnableClientState)(uint32_t);
    void (*DisableClientState)(uint32_t);
    void (*VertexPointer)(int32_t, uint32_t, int32_t, const void *);
    void (*NormalPointer)(uint32_t, int32_t, const void *);
    void (*ColorPointer)(int32_t, uint32_t, int32_t, const void *);
    void (*TexCoordPointer)(int32_t, uint32_t, int32_t, const void *);
    void (*DrawElements)(uint32_t, int32_t, uint32_t, const void *);

    void (*RasterPos2i)(int32_t, int32_t);
    void (*DrawPixels)(int32_t, int32_t, uint32_t, uint32_t, const void *);
    void (*ReadPixels)(int32_t, int32_t, int32_t, int32_t, uint32_t, uint32_t, void *);
    void (*GetIntegerv)(uint32_t, int32_t *);
    const uint8_t *(*GetString)(uint32_t);
} Hm2GlApi;

static Hm2GlApi      g_gl;
static void         *g_sdl_win       = NULL;
static void         *g_sdl_glctx     = NULL;
static int           g_fb_w          = 1280;
static int           g_fb_h          = 720;
static Hm2WindowMode g_win_mode      = HM2_WIN_WINDOWED;
static Hm2AspectMode g_aspect_mode   = HM2_ASPECT_AUTO_HORPLUS;

void hm2_gl1_set_window_mode(Hm2WindowMode mode) {
    g_win_mode = mode;
}
static uint32_t      g_matrix_mode   = GL_MODELVIEW;
static uint32_t      g_draw_buf      = 0x0405u; /* GL_BACK */
static bool          g_front_dirty   = false;
static uint32_t      g_live_textures = 0;

/* Profiling counters */
static bool     g_prof_timing = false;
static uint64_t g_prof_draws  = 0;
static uint64_t g_prof_verts  = 0;
static double   g_prof_gl_ms  = 0.0;

void *hm2_linux_get_sdl_window(void) {
    return g_sdl_win;
}

static void *gl_sym(const char *name) {
    void *p = NULL;
    if (g_hm2_sdl.GL_GetProcAddress) p = g_hm2_sdl.GL_GetProcAddress(name);
    if (!p && g_gl.lib_gl) p = dlsym(g_gl.lib_gl, name);
    return p;
}

static bool load_gl_functions(void) {
    memset(&g_gl, 0, sizeof(g_gl));
    g_gl.lib_gl = dlopen("libGL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!g_gl.lib_gl) g_gl.lib_gl = dlopen("libGL.so", RTLD_LAZY | RTLD_LOCAL);

#define LOAD_GL(field, name) do { g_gl.field = gl_sym(name); } while (0)
    LOAD_GL(GenTextures, "glGenTextures");
    LOAD_GL(DeleteTextures, "glDeleteTextures");
    LOAD_GL(BindTexture, "glBindTexture");
    LOAD_GL(TexParameteri, "glTexParameteri");
    LOAD_GL(TexEnvi, "glTexEnvi");
    LOAD_GL(TexEnvf, "glTexEnvf");
    LOAD_GL(TexGenf, "glTexGenf");
    LOAD_GL(TexImage2D, "glTexImage2D");
    LOAD_GL(TexSubImage2D, "glTexSubImage2D");
    LOAD_GL(CompressedTexImage2D, "glCompressedTexImage2D");
    if (!g_gl.CompressedTexImage2D) LOAD_GL(CompressedTexImage2D, "glCompressedTexImage2DARB");
    LOAD_GL(PixelStorei, "glPixelStorei");
    g_gl.ActiveTexture = (void (*)(uint32_t))g_hm2_sdl.GL_GetProcAddress("glActiveTexture");

    LOAD_GL(Enable, "glEnable");
    LOAD_GL(Disable, "glDisable");
    LOAD_GL(BlendFunc, "glBlendFunc");
    LOAD_GL(BlendEquation, "glBlendEquation");
    LOAD_GL(AlphaFunc, "glAlphaFunc");
    LOAD_GL(DepthFunc, "glDepthFunc");
    LOAD_GL(DepthMask, "glDepthMask");
    LOAD_GL(CullFace, "glCullFace");
    LOAD_GL(ShadeModel, "glShadeModel");
    LOAD_GL(PolygonMode, "glPolygonMode");
    LOAD_GL(ColorMaterial, "glColorMaterial");
    LOAD_GL(ClearColor, "glClearColor");
    LOAD_GL(Clear, "glClear");
    LOAD_GL(Viewport, "glViewport");
    LOAD_GL(Scissor, "glScissor");
    LOAD_GL(DrawBuffer, "glDrawBuffer");
    LOAD_GL(ReadBuffer, "glReadBuffer");
    LOAD_GL(Flush, "glFlush");
    LOAD_GL(Finish, "glFinish");

    LOAD_GL(MatrixMode, "glMatrixMode");
    LOAD_GL(LoadIdentity, "glLoadIdentity");
    LOAD_GL(LoadMatrixf, "glLoadMatrixf");
    LOAD_GL(PushMatrix, "glPushMatrix");
    LOAD_GL(PopMatrix, "glPopMatrix");
    LOAD_GL(PushAttrib, "glPushAttrib");
    LOAD_GL(PopAttrib, "glPopAttrib");
    LOAD_GL(LineWidth, "glLineWidth");
    LOAD_GL(Frustum, "glFrustum");
    LOAD_GL(Ortho, "glOrtho");

    LOAD_GL(Fogi, "glFogi");
    LOAD_GL(Fogf, "glFogf");
    LOAD_GL(Fogfv, "glFogfv");
    LOAD_GL(Lightf, "glLightf");
    LOAD_GL(Lightfv, "glLightfv");
    LOAD_GL(LightModelfv, "glLightModelfv");
    LOAD_GL(Materialfv, "glMaterialfv");

    LOAD_GL(Begin, "glBegin");
    LOAD_GL(End, "glEnd");
    LOAD_GL(Vertex2f, "glVertex2f");
    LOAD_GL(Vertex3f, "glVertex3f");
    LOAD_GL(Vertex3fv, "glVertex3fv");
    LOAD_GL(TexCoord2f, "glTexCoord2f");
    LOAD_GL(Color4f, "glColor4f");
    LOAD_GL(Color4ub, "glColor4ub");

    LOAD_GL(EnableClientState, "glEnableClientState");
    LOAD_GL(DisableClientState, "glDisableClientState");
    LOAD_GL(VertexPointer, "glVertexPointer");
    LOAD_GL(NormalPointer, "glNormalPointer");
    LOAD_GL(ColorPointer, "glColorPointer");
    LOAD_GL(TexCoordPointer, "glTexCoordPointer");
    LOAD_GL(DrawElements, "glDrawElements");

    LOAD_GL(RasterPos2i, "glRasterPos2i");
    LOAD_GL(DrawPixels, "glDrawPixels");
    LOAD_GL(ReadPixels, "glReadPixels");
    LOAD_GL(GetIntegerv, "glGetIntegerv");
    LOAD_GL(GetString, "glGetString");
#undef LOAD_GL

    return (g_gl.Begin != NULL && g_gl.DrawElements != NULL && g_gl.Clear != NULL);
}

bool hm2_gl1_init(int fb_w, int fb_h) {
    if (fb_w <= 0) fb_w = 1280;
    if (fb_h <= 0) fb_h = 720;
    g_fb_w = fb_w;
    g_fb_h = fb_h;

    if (!hm2_sdl_load()) return false;
    if (g_hm2_sdl.Init(HM2_SDL_INIT_VIDEO | HM2_SDL_INIT_AUDIO | HM2_SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "[HM2 LINUX] SDL_Init failed: %s\n", g_hm2_sdl.GetError());
        return false;
    }

    g_hm2_sdl.GL_SetAttribute(HM2_SDL_GL_RED_SIZE, 8);
    g_hm2_sdl.GL_SetAttribute(HM2_SDL_GL_GREEN_SIZE, 8);
    g_hm2_sdl.GL_SetAttribute(HM2_SDL_GL_BLUE_SIZE, 8);
    g_hm2_sdl.GL_SetAttribute(HM2_SDL_GL_ALPHA_SIZE, 8);
    g_hm2_sdl.GL_SetAttribute(HM2_SDL_GL_DOUBLEBUFFER, 1);
    g_hm2_sdl.GL_SetAttribute(HM2_SDL_GL_DEPTH_SIZE, 24);
    g_hm2_sdl.GL_SetAttribute(HM2_SDL_GL_STENCIL_SIZE, 8);
    g_hm2_sdl.GL_SetAttribute(HM2_SDL_GL_CONTEXT_PROFILE_MASK, HM2_SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);

    uint32_t wflags = HM2_SDL_WINDOW_OPENGL | HM2_SDL_WINDOW_SHOWN;
    if (g_win_mode == HM2_WIN_BORDERLESS) {
        wflags |= HM2_SDL_WINDOW_FULLSCREEN_DESKTOP;
    } else if (g_win_mode == HM2_WIN_FULLSCREEN) {
        wflags |= HM2_SDL_WINDOW_FULLSCREEN;
    } else {
        wflags |= HM2_SDL_WINDOW_RESIZABLE;
    }
    g_sdl_win = g_hm2_sdl.CreateWindow(
        "Hitman 2: Silent Assassin (Linux Native)",
        HM2_SDL_WINDOWPOS_CENTERED, HM2_SDL_WINDOWPOS_CENTERED,
        fb_w, fb_h, wflags);
    if (!g_sdl_win) {
        fprintf(stderr, "[HM2 LINUX] SDL_CreateWindow failed: %s\n", g_hm2_sdl.GetError());
        return false;
    }
    if (g_hm2_sdl.GetWindowSize) {
        int actual_w = fb_w, actual_h = fb_h;
        g_hm2_sdl.GetWindowSize(g_sdl_win, &actual_w, &actual_h);
        if (actual_w > 0 && actual_h > 0) {
            g_fb_w = actual_w;
            g_fb_h = actual_h;
        }
    }

    g_sdl_glctx = g_hm2_sdl.GL_CreateContext(g_sdl_win);
    if (!g_sdl_glctx) {
        fprintf(stderr, "[HM2 LINUX] SDL_GL_CreateContext failed: %s\n", g_hm2_sdl.GetError());
        g_hm2_sdl.DestroyWindow(g_sdl_win);
        g_sdl_win = NULL;
        return false;
    }

    g_hm2_sdl.GL_MakeCurrent(g_sdl_win, g_sdl_glctx);
    g_hm2_sdl.GL_SetSwapInterval(1);

    if (!load_gl_functions()) {
        fprintf(stderr, "[HM2 LINUX] Failed to resolve OpenGL 1.x Compatibility functions!\n");
        return false;
    }

    const char *vend = g_gl.GetString ? (const char *)g_gl.GetString(GL_VENDOR)   : "Unknown";
    const char *rend = g_gl.GetString ? (const char *)g_gl.GetString(GL_RENDERER) : "Unknown";
    const char *ver  = g_gl.GetString ? (const char *)g_gl.GetString(GL_VERSION)  : "Unknown";
    printf("[HM2 LINUX] OpenGL ready: %s | %s | %s (%dx%d)\n",
           vend ? vend : "?", rend ? rend : "?", ver ? ver : "?", fb_w, fb_h);
    fflush(stdout);

    if (g_gl.Viewport) g_gl.Viewport(0, 0, fb_w, fb_h);
    return true;
}

void hm2_gl1_set_arena_bounds(const uint8_t *arena_base, size_t arena_size) {
    (void)arena_base;
    (void)arena_size;
}

void hm2_gl1_shutdown(void) {
    if (g_sdl_glctx && g_hm2_sdl.GL_DeleteContext) {
        g_hm2_sdl.GL_DeleteContext(g_sdl_glctx);
        g_sdl_glctx = NULL;
    }
    if (g_sdl_win && g_hm2_sdl.DestroyWindow) {
        g_hm2_sdl.DestroyWindow(g_sdl_win);
        g_sdl_win = NULL;
    }
    if (g_gl.lib_gl) {
        dlclose(g_gl.lib_gl);
        g_gl.lib_gl = NULL;
    }
    if (g_hm2_sdl.Quit) {
        g_hm2_sdl.Quit();
    }
    hm2_sdl_unload();
}

void hm2_gl1_resize(int fb_w, int fb_h) {
    if (fb_w <= 0 || fb_h <= 0) return;
    g_fb_w = fb_w;
    g_fb_h = fb_h;
    if (g_gl.Viewport) g_gl.Viewport(0, 0, fb_w, fb_h);
}

void hm2_gl1_set_aspect(Hm2AspectMode mode, int fb_w, int fb_h) {
    g_aspect_mode = mode;
    if (fb_w > 0) g_fb_w = fb_w;
    if (fb_h > 0) g_fb_h = fb_h;
}

void hm2_gl1_reset_state_shadow(void) {
    g_matrix_mode = GL_MODELVIEW;
}

/* Texture & Pixel Operations */
void hm2_gl1_gen_textures(int32_t n, uint32_t *out_ids) {
    if (!g_gl.GenTextures || n <= 0 || !out_ids) return;
    g_gl.GenTextures(n, out_ids);
    g_live_textures += (uint32_t)n;
}

void hm2_gl1_delete_textures(int32_t n, const uint32_t *ids) {
    if (!g_gl.DeleteTextures || n <= 0 || !ids) return;
    g_gl.DeleteTextures(n, ids);
    if (g_live_textures >= (uint32_t)n) g_live_textures -= (uint32_t)n;
    else g_live_textures = 0;
}

void hm2_gl1_bind_texture(uint32_t target, uint32_t tex) {
    if (g_gl.BindTexture) g_gl.BindTexture(target, tex);
}

void hm2_gl1_tex_parameter_i(uint32_t target, uint32_t pname, int32_t param) {
    if (g_gl.TexParameteri) g_gl.TexParameteri(target, pname, param);
}

void hm2_gl1_tex_env_i(uint32_t target, uint32_t pname, int32_t param) {
    if (g_gl.TexEnvi) g_gl.TexEnvi(target, pname, param);
}

void hm2_gl1_tex_env_f(uint32_t target, uint32_t pname, float param) {
    if (g_gl.TexEnvf) g_gl.TexEnvf(target, pname, param);
}

void hm2_gl1_tex_gen_f(uint32_t coord, uint32_t pname, float param) {
    if (g_gl.TexGenf) g_gl.TexGenf(coord, pname, param);
}

void hm2_gl1_tex_image_2d(uint32_t target, int32_t level, int32_t internalformat,
                          int32_t width, int32_t height, int32_t border,
                          uint32_t format, uint32_t type, const void *pixels) {
    if (g_gl.TexImage2D) {
        g_gl.TexImage2D(target, level, internalformat, width, height, border, format, type, pixels);
    }
}

void hm2_gl1_tex_sub_image_2d(uint32_t target, int32_t level, int32_t xoffset, int32_t yoffset,
                              int32_t width, int32_t height, uint32_t format, uint32_t type, const void *pixels) {
    if (g_gl.TexSubImage2D) {
        g_gl.TexSubImage2D(target, level, xoffset, yoffset, width, height, format, type, pixels);
    }
}

void hm2_gl1_compressed_tex_image_2d(uint32_t target, int32_t level, uint32_t internalformat,
                                     int32_t width, int32_t height, int32_t border,
                                     int32_t image_size, const void *data) {
    if (g_gl.CompressedTexImage2D) {
        g_gl.CompressedTexImage2D(target, level, internalformat, width, height, border, image_size, data);
    }
}

void hm2_gl1_pixel_store_i(uint32_t pname, int32_t param) {
    if (g_gl.PixelStorei) g_gl.PixelStorei(pname, param);
}

/* State & Frame Operations */
void hm2_gl1_enable(uint32_t cap)  { if (g_gl.Enable) g_gl.Enable(cap); }
void hm2_gl1_disable(uint32_t cap) { if (g_gl.Disable) g_gl.Disable(cap); }
void hm2_gl1_blend_func(uint32_t sfactor, uint32_t dfactor) { if (g_gl.BlendFunc) g_gl.BlendFunc(sfactor, dfactor); }
void hm2_gl1_blend_equation(uint32_t mode) { if (g_gl.BlendEquation) g_gl.BlendEquation(mode); }
void hm2_gl1_alpha_func(uint32_t func, float ref) { if (g_gl.AlphaFunc) g_gl.AlphaFunc(func, ref); }
void hm2_gl1_depth_func(uint32_t func) { if (g_gl.DepthFunc) g_gl.DepthFunc(func); }
void hm2_gl1_depth_mask(uint8_t flag) { if (g_gl.DepthMask) g_gl.DepthMask(flag); }
void hm2_gl1_cull_face(uint32_t mode) { if (g_gl.CullFace) g_gl.CullFace(mode); }
void hm2_gl1_shade_model(uint32_t mode) { if (g_gl.ShadeModel) g_gl.ShadeModel(mode); }
void hm2_gl1_polygon_mode(uint32_t face, uint32_t mode) { if (g_gl.PolygonMode) g_gl.PolygonMode(face, mode); }
void hm2_gl1_color_material(uint32_t face, uint32_t mode) { if (g_gl.ColorMaterial) g_gl.ColorMaterial(face, mode); }
void hm2_gl1_clear_color(float r, float g, float b, float a) { if (g_gl.ClearColor) g_gl.ClearColor(r, g, b, a); }
void hm2_gl1_clear(uint32_t mask) { if (g_gl.Clear) g_gl.Clear(mask); }
void hm2_gl1_get_fb_size(int *out_w, int *out_h) {
    if (out_w) *out_w = g_fb_w;
    if (out_h) *out_h = g_fb_h;
}

static float compute_target_aspect(void) {
    switch (g_aspect_mode) {
        case HM2_ASPECT_16_9:       return 16.0f / 9.0f;
        case HM2_ASPECT_21_9:       return 21.0f / 9.0f;
        case HM2_ASPECT_4_3_PILLAR: return 4.0f / 3.0f;
        case HM2_ASPECT_STRETCH:    return 4.0f / 3.0f;
        default:                    return (g_fb_h > 0) ? ((float)g_fb_w / (float)g_fb_h) : (16.0f / 9.0f);
    }
}

void hm2_gl1_viewport(int32_t x, int32_t y, int32_t w, int32_t h) {
    if (g_gl.Viewport) g_gl.Viewport(x, y, w, h);
}
void hm2_gl1_scissor(int32_t x, int32_t y, int32_t w, int32_t h) { if (g_gl.Scissor) g_gl.Scissor(x, y, w, h); }
void hm2_gl1_draw_buffer(uint32_t mode) {
    g_draw_buf = mode;
    if (g_gl.DrawBuffer) g_gl.DrawBuffer(mode);
}
void hm2_gl1_read_buffer(uint32_t mode) { if (g_gl.ReadBuffer) g_gl.ReadBuffer(mode); }
void hm2_gl1_flush(void)  { if (g_gl.Flush) g_gl.Flush(); }
void hm2_gl1_finish(void) { if (g_gl.Finish) g_gl.Finish(); }

/* Matrix Stack (with Hor+ Widescreen FOV adjustment) */
void hm2_gl1_matrix_mode(uint32_t mode) {
    g_matrix_mode = mode;
    if (g_gl.MatrixMode) g_gl.MatrixMode(mode);
}

void hm2_gl1_load_identity(void) {
    if (g_gl.LoadIdentity) g_gl.LoadIdentity();
}

static float g_last_3d_proj[16];
static float g_last_3d_view[16];
static bool  g_has_3d_proj = false;
static bool  g_has_3d_view = false;

void hm2_gl1_load_matrixf(const float *m) {
    if (!g_gl.LoadMatrixf || !m) return;
    if (g_matrix_mode == GL_PROJECTION && m[15] == 0.0f && m[0] > 0.0f && m[5] > 0.0f) {
        float adj[16];
        memcpy(adj, m, sizeof(adj));
        if (g_aspect_mode != HM2_ASPECT_STRETCH) {
            float orig_ratio = adj[5] / adj[0];
            float target_ratio = compute_target_aspect();
            if (fabsf(orig_ratio - 1.3333f) < 0.15f && target_ratio > 1.40f) {
                adj[0] = adj[5] / target_ratio;
            }
        }
        memcpy(g_last_3d_proj, adj, sizeof(adj));
        g_has_3d_proj = true;
        g_gl.LoadMatrixf(adj);
        return;
    }
    if (g_matrix_mode == GL_MODELVIEW && g_has_3d_proj) {
        memcpy(g_last_3d_view, m, sizeof(g_last_3d_view));
        g_has_3d_view = true;
    }
    g_gl.LoadMatrixf(m);
}

void hm2_gl1_frustum(double l, double r, double b, double t, double zn, double zf) {
    if (g_gl.Frustum) g_gl.Frustum(l, r, b, t, zn, zf);
}

void hm2_gl1_ortho(double l, double r, double b, double t, double zn, double zf) {
    if (g_gl.Ortho) g_gl.Ortho(l, r, b, t, zn, zf);
}

/* Fog & Lighting */
void hm2_gl1_fogi(uint32_t pname, int32_t param) { if (g_gl.Fogi) g_gl.Fogi(pname, param); }
void hm2_gl1_fogf(uint32_t pname, float param) { if (g_gl.Fogf) g_gl.Fogf(pname, param); }
void hm2_gl1_fogfv(uint32_t pname, const float *params) { if (g_gl.Fogfv) g_gl.Fogfv(pname, params); }
void hm2_gl1_lightf(uint32_t light, uint32_t pname, float param) { if (g_gl.Lightf) g_gl.Lightf(light, pname, param); }
void hm2_gl1_lightfv(uint32_t light, uint32_t pname, const float *params) { if (g_gl.Lightfv) g_gl.Lightfv(light, pname, params); }
void hm2_gl1_light_modelfv(uint32_t pname, const float *params) { if (g_gl.LightModelfv) g_gl.LightModelfv(pname, params); }
void hm2_gl1_materialfv(uint32_t face, uint32_t pname, const float *params) { if (g_gl.Materialfv) g_gl.Materialfv(face, pname, params); }

/* Immediate Mode & Client Arrays */
void hm2_gl1_begin(uint32_t mode) {
    if (g_gl.Begin) g_gl.Begin(mode);
    g_prof_draws++;
    if (g_draw_buf == GL_FRONT || g_draw_buf == GL_FRONT_LEFT) g_front_dirty = true;
}
void hm2_gl1_end(void) { if (g_gl.End) g_gl.End(); }
void hm2_gl1_vertex2f(float x, float y) { if (g_gl.Vertex2f) g_gl.Vertex2f(x, y); g_prof_verts++; }
void hm2_gl1_vertex3f(float x, float y, float z) { if (g_gl.Vertex3f) g_gl.Vertex3f(x, y, z); g_prof_verts++; }
void hm2_gl1_vertex3fv(const float *v) { if (g_gl.Vertex3fv) g_gl.Vertex3fv(v); g_prof_verts++; }
void hm2_gl1_tex_coord2f(float s, float t) { if (g_gl.TexCoord2f) g_gl.TexCoord2f(s, t); }
void hm2_gl1_color4f(float r, float g, float b, float a) { if (g_gl.Color4f) g_gl.Color4f(r, g, b, a); }
void hm2_gl1_color4ub(uint8_t r, uint8_t g, uint8_t b, uint8_t a) { if (g_gl.Color4ub) g_gl.Color4ub(r, g, b, a); }

void hm2_gl1_enable_client_state(uint32_t cap) { if (g_gl.EnableClientState) g_gl.EnableClientState(cap); }
void hm2_gl1_disable_client_state(uint32_t cap) { if (g_gl.DisableClientState) g_gl.DisableClientState(cap); }
void hm2_gl1_vertex_pointer(int32_t size, uint32_t type, int32_t stride, const void *ptr) {
    if (g_gl.VertexPointer) g_gl.VertexPointer(size, type, stride, ptr);
}
void hm2_gl1_normal_pointer(uint32_t type, int32_t stride, const void *ptr) {
    if (g_gl.NormalPointer) g_gl.NormalPointer(type, stride, ptr);
}
void hm2_gl1_color_pointer(int32_t size, uint32_t type, int32_t stride, const void *ptr) {
    if (g_gl.ColorPointer) g_gl.ColorPointer(size, type, stride, ptr);
}
void hm2_gl1_tex_coord_pointer(int32_t size, uint32_t type, int32_t stride, const void *ptr) {
    if (g_gl.TexCoordPointer) g_gl.TexCoordPointer(size, type, stride, ptr);
}
void hm2_gl1_draw_elements(uint32_t mode, int32_t count, uint32_t type, const void *indices) {
    if (!g_gl.DrawElements || count <= 0) return;
    uint64_t t0 = g_prof_timing ? hm2_qpc_now() : 0;
    g_gl.DrawElements(mode, count, type, indices);
    if (g_prof_timing) g_prof_gl_ms += (double)(hm2_qpc_now() - t0) * 1e-6;
    g_prof_draws++;
    g_prof_verts += (uint64_t)count;
    if (g_draw_buf == GL_FRONT || g_draw_buf == GL_FRONT_LEFT) g_front_dirty = true;
}

/* Pixels & Queries */
void hm2_gl1_raster_pos2i(int32_t x, int32_t y) { if (g_gl.RasterPos2i) g_gl.RasterPos2i(x, y); }
void hm2_gl1_draw_pixels(int32_t width, int32_t height, uint32_t format, uint32_t type, const void *pixels) {
    if (g_gl.DrawPixels) g_gl.DrawPixels(width, height, format, type, pixels);
    if (g_draw_buf == GL_FRONT || g_draw_buf == GL_FRONT_LEFT) g_front_dirty = true;
}
void hm2_gl1_read_pixels(int32_t x, int32_t y, int32_t width, int32_t height, uint32_t format, uint32_t type, void *pixels) {
    if (g_gl.ReadPixels) g_gl.ReadPixels(x, y, width, height, format, type, pixels);
}
void hm2_gl1_get_integerv(uint32_t pname, int32_t *params) {
    if (g_gl.GetIntegerv && params) g_gl.GetIntegerv(pname, params);
}
const char *hm2_gl1_get_string(uint32_t name) {
    if (g_gl.GetString) {
        const char *s = (const char *)g_gl.GetString(name);
        if (s) return s;
    }
    if (name == GL_EXTENSIONS) return "GL_ARB_multitexture GL_EXT_texture_compression_s3tc";
    return "";
}

void hm2_gl1_flush_pending(void) {
    if (g_gl.Flush) g_gl.Flush();
}

/* ---- Mod Overlay 2D & 3D Queue (rendered right before SwapWindow) ---- */
typedef struct Hm2LinuxModOvCmd {
    int      kind; /* 0=rect, 1=text, 2=3d_avatar, 3=3d_item */
    float    x, y, w, h;
    float    pos[3];
    float    yaw;
    uint32_t rgba_or_flags;
    uint32_t style_flags;
    char     text[256];
} Hm2LinuxModOvCmd;

#define HM2_LINUX_OV_MAX 256
static Hm2LinuxModOvCmd g_ov_cmds[HM2_LINUX_OV_MAX];
static int              g_ov_count = 0;

void hm2_gl1_mod_queue_rect(float x, float y, float w, float h, uint32_t rgba) {
    if (g_ov_count >= HM2_LINUX_OV_MAX) return;
    Hm2LinuxModOvCmd *c = &g_ov_cmds[g_ov_count++];
    memset(c, 0, sizeof(*c));
    c->kind = 0; c->x = x; c->y = y; c->w = w; c->h = h; c->rgba_or_flags = rgba;
}

void hm2_gl1_mod_queue_text_styled(float x, float y, float px, uint32_t rgba, uint32_t style_flags, const char *utf8) {
    if (!utf8 || !utf8[0] || g_ov_count >= HM2_LINUX_OV_MAX) return;
    Hm2LinuxModOvCmd *c = &g_ov_cmds[g_ov_count++];
    memset(c, 0, sizeof(*c));
    c->kind = 1; c->x = x; c->y = y; c->h = px; c->rgba_or_flags = rgba; c->style_flags = style_flags;
    snprintf(c->text, sizeof(c->text), "%s", utf8);
}

void hm2_gl1_mod_queue_text(float x, float y, float px, uint32_t rgba, const char *utf8) {
    hm2_gl1_mod_queue_text_styled(x, y, px, rgba, 0u, utf8);
}

/* ---- Smooth Antialiased TrueType Text Renderer (dynamic libcairo.so.2 + GL texture cache) ---- */
typedef struct Hm2SdkCairoApi {
    bool  tried;
    bool  ok;
    void *lib;
    void *(*image_surface_create)(int, int, int);
    void  (*surface_destroy)(void *);
    void  (*surface_flush)(void *);
    unsigned char *(*image_surface_get_data)(void *);
    int   (*image_surface_get_stride)(void *);
    void *(*create)(void *);
    void  (*destroy)(void *);
    void  (*scale)(void *, double, double);
    void  (*set_source_rgba)(void *, double, double, double, double);
    void  (*select_font_face)(void *, const char *, int, int);
    void  (*set_font_size)(void *, double);
    void  (*move_to)(void *, double, double);
    void  (*show_text)(void *, const char *);
    void  (*text_extents)(void *, const char *, double *);
} Hm2SdkCairoApi;

static Hm2SdkCairoApi g_sdk_cairo;

typedef struct Hm2SdkTextTex {
    bool     used;
    uint32_t tex_id;
    int      w, h;
    int      px_key;
    uint32_t rgba;
    uint32_t style;
    char     text[256];
    uint32_t last_use;
} Hm2SdkTextTex;

#define HM2_SDK_TEXT_CACHE_MAX 48
static Hm2SdkTextTex g_sdk_tcache[HM2_SDK_TEXT_CACHE_MAX];
static uint32_t      g_sdk_tcache_tick = 1;

static bool sdk_cairo_init(void) {
    if (g_sdk_cairo.tried) return g_sdk_cairo.ok;
    g_sdk_cairo.tried = true;
    void *h = dlopen("libcairo.so.2", RTLD_LAZY | RTLD_LOCAL);
    if (!h) return false;
    g_sdk_cairo.lib                      = h;
    g_sdk_cairo.image_surface_create     = dlsym(h, "cairo_image_surface_create");
    g_sdk_cairo.surface_destroy          = dlsym(h, "cairo_surface_destroy");
    g_sdk_cairo.surface_flush            = dlsym(h, "cairo_surface_flush");
    g_sdk_cairo.image_surface_get_data   = dlsym(h, "cairo_image_surface_get_data");
    g_sdk_cairo.image_surface_get_stride = dlsym(h, "cairo_image_surface_get_stride");
    g_sdk_cairo.create                   = dlsym(h, "cairo_create");
    g_sdk_cairo.destroy                  = dlsym(h, "cairo_destroy");
    g_sdk_cairo.scale                    = dlsym(h, "cairo_scale");
    g_sdk_cairo.set_source_rgba          = dlsym(h, "cairo_set_source_rgba");
    g_sdk_cairo.select_font_face         = dlsym(h, "cairo_select_font_face");
    g_sdk_cairo.set_font_size            = dlsym(h, "cairo_set_font_size");
    g_sdk_cairo.move_to                  = dlsym(h, "cairo_move_to");
    g_sdk_cairo.show_text                = dlsym(h, "cairo_show_text");
    g_sdk_cairo.text_extents             = dlsym(h, "cairo_text_extents");
    g_sdk_cairo.ok = (g_sdk_cairo.image_surface_create && g_sdk_cairo.surface_destroy &&
                      g_sdk_cairo.surface_flush && g_sdk_cairo.image_surface_get_data &&
                      g_sdk_cairo.image_surface_get_stride && g_sdk_cairo.create &&
                      g_sdk_cairo.destroy && g_sdk_cairo.set_source_rgba &&
                      g_sdk_cairo.select_font_face && g_sdk_cairo.set_font_size &&
                      g_sdk_cairo.move_to && g_sdk_cairo.show_text && g_sdk_cairo.text_extents);
    return g_sdk_cairo.ok;
}

static bool sdk_draw_text_truetype(float x, float y, float px, uint32_t rgba, uint32_t style, const char *txt) {
    if (!sdk_cairo_init() || !g_gl.GenTextures || !g_gl.BindTexture ||
        !g_gl.TexImage2D || !g_gl.TexCoord2f || !txt || !txt[0]) {
        return false;
    }

    int px_key = (int)(px * 2.0f + 0.5f);
    if (px_key < 14) px_key = 14;

    int slot = -1, oldest = 0;
    uint32_t oldest_tick = 0xFFFFFFFFu;
    for (int i = 0; i < HM2_SDK_TEXT_CACHE_MAX; ++i) {
        if (g_sdk_tcache[i].used && g_sdk_tcache[i].px_key == px_key &&
            g_sdk_tcache[i].rgba == rgba && g_sdk_tcache[i].style == style &&
            strcmp(g_sdk_tcache[i].text, txt) == 0) {
            slot = i;
            break;
        }
        if (!g_sdk_tcache[i].used) { oldest = i; oldest_tick = 0; }
        else if (g_sdk_tcache[i].last_use < oldest_tick) { oldest_tick = g_sdk_tcache[i].last_use; oldest = i; }
    }

    if (slot < 0) {
        slot = oldest;
        Hm2SdkTextTex *e = &g_sdk_tcache[slot];
        if (e->used && e->tex_id && g_gl.DeleteTextures) {
            g_gl.DeleteTextures(1, &e->tex_id);
            e->tex_id = 0;
        }
        bool bold       = (style & 1u) != 0;
        bool small_caps = (style & 2u) != 0;
        double fsize = (double)px * (small_caps ? 1.06 : 1.12);
        if (fsize < 9.0) fsize = 9.0;

        int tex_w = (int)(fsize * (double)strlen(txt) * (small_caps ? 1.16 : 0.85)) + 32;
        int tex_h = (int)(fsize * 1.48) + 8;
        if (tex_w < 16) tex_w = 16;
        if (tex_w > 1024) tex_w = 1024;
        if (tex_h < 12) tex_h = 12;
        if (tex_h > 128) tex_h = 128;

        void *surf = g_sdk_cairo.image_surface_create(0 /* ARGB32 */, tex_w, tex_h);
        void *cr   = g_sdk_cairo.create(surf);
        double r = (double)(rgba & 0xFFu) / 255.0;
        double g = (double)((rgba >> 8) & 0xFFu) / 255.0;
        double b = (double)((rgba >> 16) & 0xFFu) / 255.0;
        double a = (double)((rgba >> 24) & 0xFFu) / 255.0;
        g_sdk_cairo.set_source_rgba(cr, r, g, b, a);
        /* Match Hitman 2's original COPRGTB.TTF (Copperplate Gothic Bold: wide bold small-caps with subtle serifs) */
        g_sdk_cairo.select_font_face(cr, small_caps ? "DejaVu Serif" : "DejaVu Sans", 0, (small_caps || bold) ? 1 : 0);
        if (small_caps && g_sdk_cairo.scale) g_sdk_cairo.scale(cr, 1.18, 0.94);

        double base = fsize * 1.05;
        if (small_caps) {
            double cx = 1.0;
            bool word_start = true;
            const char *p = txt;
            while (*p) {
                char gbuf[8] = {0};
                int glen = 1;
                unsigned char c0 = (unsigned char)*p;
                if ((c0 & 0xE0u) == 0xC0u && p[1]) glen = 2;
                else if ((c0 & 0xF0u) == 0xE0u && p[1] && p[2]) glen = 3;
                memcpy(gbuf, p, (size_t)glen);
                gbuf[glen] = '\0';
                p += glen;

                g_sdk_cairo.set_font_size(cr, word_start ? fsize : (fsize * 0.76));
                g_sdk_cairo.move_to(cr, cx, base);
                g_sdk_cairo.show_text(cr, gbuf);
                double ext[6] = {0};
                g_sdk_cairo.text_extents(cr, gbuf, ext);
                cx += ext[4] + fsize * 0.04;
                word_start = (gbuf[0] == ' ' || gbuf[0] == ':');
            }
        } else {
            g_sdk_cairo.set_font_size(cr, fsize);
            g_sdk_cairo.move_to(cr, 2.0, base);
            g_sdk_cairo.show_text(cr, txt);
        }

        g_sdk_cairo.surface_flush(surf);
        unsigned char *src = g_sdk_cairo.image_surface_get_data(surf);
        int stride = g_sdk_cairo.image_surface_get_stride(surf);
        uint8_t *buf = (uint8_t *)malloc((size_t)tex_w * (size_t)tex_h * 4u);
        if (buf) {
            for (int row = 0; row < tex_h; ++row) {
                const uint8_t *srow = src + row * stride;
                uint8_t *drow = buf + row * tex_w * 4;
                for (int col = 0; col < tex_w; ++col) {
                    uint8_t pb = srow[col * 4 + 0];
                    uint8_t pg = srow[col * 4 + 1];
                    uint8_t pr = srow[col * 4 + 2];
                    uint8_t pa = srow[col * 4 + 3];
                    if (pa > 0 && pa < 255) {
                        pr = (uint8_t)((pr * 255u) / pa);
                        pg = (uint8_t)((pg * 255u) / pa);
                        pb = (uint8_t)((pb * 255u) / pa);
                    }
                    drow[col * 4 + 0] = pr;
                    drow[col * 4 + 1] = pg;
                    drow[col * 4 + 2] = pb;
                    drow[col * 4 + 3] = pa;
                }
            }
            if (g_gl.PixelStorei) {
                g_gl.PixelStorei(0x0CF5u /* GL_UNPACK_ALIGNMENT */, 1);
                g_gl.PixelStorei(0x0CF2u /* GL_UNPACK_ROW_LENGTH */, 0);
            }
            uint32_t tid = 0;
            g_gl.GenTextures(1, &tid);
            g_gl.BindTexture(0x0DE1u, tid);
            if (g_gl.TexParameteri) {
                g_gl.TexParameteri(0x0DE1u, 0x2801u, 0x2601);
                g_gl.TexParameteri(0x0DE1u, 0x2800u, 0x2601);
            }
            g_gl.TexImage2D(0x0DE1u, 0, 0x1908, tex_w, tex_h, 0, 0x1908, 0x1401u, buf);
            free(buf);

            e->used   = true;
            e->tex_id = tid;
            e->w      = tex_w;
            e->h      = tex_h;
            e->px_key = px_key;
            e->rgba   = rgba;
            e->style  = style;
            snprintf(e->text, sizeof(e->text), "%s", txt);
        }
        g_sdk_cairo.destroy(cr);
        g_sdk_cairo.surface_destroy(surf);
    }

    Hm2SdkTextTex *e = &g_sdk_tcache[slot];
    if (!e->used || !e->tex_id) return false;
    e->last_use = g_sdk_tcache_tick++;

    if (g_gl.Enable) g_gl.Enable(0x0DE1u /* GL_TEXTURE_2D */);
    if (g_gl.TexEnvi) g_gl.TexEnvi(0x2300u /* GL_TEXTURE_ENV */, 0x2200u /* GL_TEXTURE_ENV_MODE */, 0x2100 /* GL_MODULATE */);
    g_gl.BindTexture(0x0DE1u, e->tex_id);
    g_gl.Color4ub(255, 255, 255, 255);
    g_gl.Begin(0x0007u /* GL_QUADS */);
    g_gl.TexCoord2f(0.0f, 0.0f); g_gl.Vertex2f(x, y);
    g_gl.TexCoord2f(1.0f, 0.0f); g_gl.Vertex2f(x + (float)e->w, y);
    g_gl.TexCoord2f(1.0f, 1.0f); g_gl.Vertex2f(x + (float)e->w, y + (float)e->h);
    g_gl.TexCoord2f(0.0f, 1.0f); g_gl.Vertex2f(x, y + (float)e->h);
    g_gl.End();
    if (g_gl.Disable) g_gl.Disable(0x0DE1u);
    return true;
}

void hm2_gl1_mod_queue_avatar_3d(const float pos[3], float yaw_rad, uint32_t flags, const char *label) {
    if (!pos || g_ov_count >= HM2_LINUX_OV_MAX) return;
    Hm2LinuxModOvCmd *c = &g_ov_cmds[g_ov_count++];
    memset(c, 0, sizeof(*c));
    c->kind = 2; c->pos[0] = pos[0]; c->pos[1] = pos[1]; c->pos[2] = pos[2];
    c->yaw = yaw_rad; c->rgba_or_flags = flags;
    if (label) snprintf(c->text, sizeof(c->text), "%s", label);
}

void hm2_gl1_mod_queue_item_3d(const float pos[3], uint32_t item_type, const char *label) {
    if (!pos || g_ov_count >= HM2_LINUX_OV_MAX) return;
    Hm2LinuxModOvCmd *c = &g_ov_cmds[g_ov_count++];
    memset(c, 0, sizeof(*c));
    c->kind = 3; c->pos[0] = pos[0]; c->pos[1] = pos[1]; c->pos[2] = pos[2];
    c->rgba_or_flags = item_type;
    if (label) snprintf(c->text, sizeof(c->text), "%s", label);
}

void hm2_gl1_flush_mod_overlays(void) {
    if (g_ov_count <= 0 || !g_gl.Begin || !g_gl.End || !g_gl.MatrixMode) {
        g_ov_count = 0;
        return;
    }
    Hm2GlOverlayVtbl vtbl = {
        g_gl.Begin, g_gl.End, g_gl.Vertex2f, g_gl.Vertex3f, g_gl.Color4ub, g_gl.LineWidth
    };
    if (g_gl.PushAttrib) g_gl.PushAttrib(0x000FFFFFu /* GL_ALL_ATTRIB_BITS */);
    if (g_gl.ActiveTexture) g_gl.ActiveTexture(0x84C0u /* GL_TEXTURE0 */);
    if (g_gl.Viewport)   g_gl.Viewport(0, 0, g_fb_w, g_fb_h);
    if (g_gl.Disable) {
        g_gl.Disable(0x0B50u /* GL_LIGHTING */);
        g_gl.Disable(0x0B60u /* GL_FOG */);
        g_gl.Disable(0x0BC0u /* GL_ALPHA_TEST */);
        g_gl.Disable(0x0B57u /* GL_COLOR_MATERIAL */);
        g_gl.Disable(0x0C60u /* GL_TEXTURE_GEN_S */);
        g_gl.Disable(0x0C61u /* GL_TEXTURE_GEN_T */);
        g_gl.Disable(0x0DE1u /* GL_TEXTURE_2D */);
        g_gl.Disable(0x0C11u /* GL_SCISSOR_TEST */);
        g_gl.Disable(0x0B44u /* GL_CULL_FACE */);
    }
    if (g_gl.Enable)    g_gl.Enable(0x0BE2u /* GL_BLEND */);
    if (g_gl.BlendFunc) g_gl.BlendFunc(0x0302u, 0x0303u);

    /* 1. 3D Pass (2nd Hitman Co-op Avatar & Dropped World Items) */
    if (g_has_3d_proj && g_has_3d_view) {
        if (g_gl.Enable) g_gl.Enable(0x0B71u /* GL_DEPTH_TEST */);
        g_gl.MatrixMode(GL_PROJECTION);
        if (g_gl.PushMatrix) g_gl.PushMatrix();
        g_gl.LoadMatrixf(g_last_3d_proj);
        g_gl.MatrixMode(GL_MODELVIEW);
        if (g_gl.PushMatrix) g_gl.PushMatrix();
        g_gl.LoadMatrixf(g_last_3d_view);

        for (int i = 0; i < g_ov_count; ++i) {
            const Hm2LinuxModOvCmd *c = &g_ov_cmds[i];
            if (c->kind == 2)      hm2_gl_draw_hitman_3d(&vtbl, c->pos, c->yaw, c->rgba_or_flags);
            else if (c->kind == 3) hm2_gl_draw_item_3d(&vtbl, c->pos, c->rgba_or_flags);
        }

        if (g_gl.PopMatrix) g_gl.PopMatrix();
        g_gl.MatrixMode(GL_PROJECTION);
        if (g_gl.PopMatrix) g_gl.PopMatrix();
        g_gl.MatrixMode(GL_MODELVIEW);
    }

    /* 2. 2D Pass (Main Menu "MULTIJOGADOR" option, LAN Lobby, Co-op HUD) */
    if (g_gl.Disable) g_gl.Disable(0x0B71u /* GL_DEPTH_TEST */);
    g_gl.MatrixMode(GL_PROJECTION);
    if (g_gl.PushMatrix) g_gl.PushMatrix();
    if (g_gl.LoadIdentity) g_gl.LoadIdentity();
    if (g_gl.Ortho) g_gl.Ortho(0.0, (double)g_fb_w, (double)g_fb_h, 0.0, -1.0, 1.0);
    g_gl.MatrixMode(GL_MODELVIEW);
    if (g_gl.PushMatrix) g_gl.PushMatrix();
    if (g_gl.LoadIdentity) g_gl.LoadIdentity();

    for (int i = 0; i < g_ov_count; ++i) {
        const Hm2LinuxModOvCmd *c = &g_ov_cmds[i];
        if (c->kind == 0) {
            uint8_t r = (uint8_t)(c->rgba_or_flags & 0xFFu);
            uint8_t g = (uint8_t)((c->rgba_or_flags >> 8) & 0xFFu);
            uint8_t b = (uint8_t)((c->rgba_or_flags >> 16) & 0xFFu);
            uint8_t a = (uint8_t)((c->rgba_or_flags >> 24) & 0xFFu);
            g_gl.Color4ub(r, g, b, a);
            g_gl.Begin(0x0007u /* GL_QUADS */);
            g_gl.Vertex2f(c->x, c->y);
            g_gl.Vertex2f(c->x + c->w, c->y);
            g_gl.Vertex2f(c->x + c->w, c->y + c->h);
            g_gl.Vertex2f(c->x, c->y + c->h);
            g_gl.End();
        } else if (c->kind == 1) {
            if (!sdk_draw_text_truetype(c->x, c->y, c->h, c->rgba_or_flags, c->style_flags, c->text)) {
                hm2_gl_draw_text_2d(&vtbl, c->x, c->y, c->h, c->rgba_or_flags, c->text);
            }
        }
    }

    if (g_gl.PopMatrix) g_gl.PopMatrix();
    g_gl.MatrixMode(GL_PROJECTION);
    if (g_gl.PopMatrix) g_gl.PopMatrix();
    g_gl.MatrixMode(GL_MODELVIEW);
    if (g_gl.PopAttrib) g_gl.PopAttrib();
    g_ov_count = 0;
}

void hm2_gl1_commit_frame(void) {
    hm2_gl1_flush_mod_overlays();
    if (g_sdl_win && g_hm2_sdl.GL_SwapWindow) {
        g_hm2_sdl.GL_SwapWindow(g_sdl_win);
    }
    g_has_3d_proj = false;
    g_has_3d_view = false;
}

bool hm2_gl1_is_front_dirty(void)      { return g_front_dirty; }
void hm2_gl1_clear_front_dirty(void)   { g_front_dirty = false; }
uint32_t hm2_gl1_get_live_texture_count(void) { return g_live_textures; }
void hm2_gl1_set_prof_timing(bool enable) { g_prof_timing = enable; }
void hm2_gl1_consume_prof_stats(uint64_t *out_draws, uint64_t *out_verts, double *out_gl_ms) {
    if (out_draws) *out_draws = g_prof_draws;
    if (out_verts) *out_verts = g_prof_verts;
    if (out_gl_ms) *out_gl_ms = g_prof_gl_ms;
    g_prof_draws = 0;
    g_prof_verts = 0;
    g_prof_gl_ms = 0.0;
}

#endif /* __linux__ && !__EMSCRIPTEN__ */
