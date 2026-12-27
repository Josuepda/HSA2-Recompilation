/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * OpenGL 3.3+ Compatibility / WGL Native Windows x64 Backend
 */
#include "hm2_gfx_internal.h"
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

typedef BOOL (WINAPI *PFNWGLSWAPINTERVALEXTPROC)(int interval);

typedef struct GlState {
    HDC                       hdc;
    HGLRC                     hglrc;
    PFNWGLSWAPINTERVALEXTPROC wglSwapIntervalEXT;
} GlState;

static bool gl_init(Hm2Gfx *gfx) {
    GlState *st = (GlState *)calloc(1, sizeof(GlState));
    st->hdc = GetDC(gfx->hwnd);
    if (!st->hdc) { free(st); return false; }

    PIXELFORMATDESCRIPTOR pfd;
    memset(&pfd, 0, sizeof(pfd));
    pfd.nSize        = sizeof(pfd);
    pfd.nVersion     = 1;
    pfd.dwFlags      = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType   = PFD_TYPE_RGBA;
    pfd.cColorBits   = 32;
    pfd.cDepthBits   = 24;
    pfd.cStencilBits = 8;
    pfd.iLayerType   = PFD_MAIN_PLANE;

    int pf = ChoosePixelFormat(st->hdc, &pfd);
    if (!pf || !SetPixelFormat(st->hdc, pf, &pfd)) {
        ReleaseDC(gfx->hwnd, st->hdc);
        free(st);
        return false;
    }

    st->hglrc = wglCreateContext(st->hdc);
    if (!st->hglrc || !wglMakeCurrent(st->hdc, st->hglrc)) {
        if (st->hglrc) wglDeleteContext(st->hglrc);
        ReleaseDC(gfx->hwnd, st->hdc);
        free(st);
        return false;
    }

    st->wglSwapIntervalEXT = (PFNWGLSWAPINTERVALEXTPROC)(void *)wglGetProcAddress("wglSwapIntervalEXT");
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    const char *version  = (const char *)glGetString(GL_VERSION);
    snprintf(gfx->adapter_name, sizeof(gfx->adapter_name), "OpenGL %s (%s)",
             version ? version : "3.3+", renderer ? renderer : "Hardware GPU");

    gfx->backend_data = st;
    return true;
}

static void gl_shutdown(Hm2Gfx *gfx) {
    GlState *st = (GlState *)gfx->backend_data;
    if (!st) return;
    wglMakeCurrent(NULL, NULL);
    if (st->hglrc) wglDeleteContext(st->hglrc);
    if (st->hdc) ReleaseDC(gfx->hwnd, st->hdc);
    free(st);
    gfx->backend_data = NULL;
}

static void gl_resize(Hm2Gfx *gfx, int w, int h) {
    (void)gfx;
    glViewport(0, 0, w, h);
}

static uint32_t gl_upload_rgba(Hm2Gfx *gfx, int w, int h, const uint8_t *rgba) {
    (void)gfx;
    GLuint tid = 0;
    glGenTextures(1, &tid);
    glBindTexture(GL_TEXTURE_2D, tid);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    return (uint32_t)tid;
}

static void gl_free_tex(Hm2Gfx *gfx, uint32_t tex_id) {
    (void)gfx;
    GLuint tid = (GLuint)tex_id;
    if (tid) glDeleteTextures(1, &tid);
}

static void gl_begin_frame(Hm2Gfx *gfx, float r, float g, float b) {
    glViewport(0, 0, gfx->width, gfx->height);
    glClearColor(r, g, b, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

static void gl_draw_mesh(Hm2Gfx *gfx, const Hm2Mesh *mesh, const Hm2Mat4 *mvp,
                         uint32_t tex_id, bool wireframe, uint32_t tint_rgba) {
    (void)gfx;
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    glMatrixMode(GL_PROJECTION);
    glLoadMatrixf(mvp->m);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    if (wireframe || mesh->is_lines) {
        glDisable(GL_TEXTURE_2D);
        glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    } else {
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, (GLuint)tex_id);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    }

    float tr = (float)(tint_rgba & 0xFFu) / 255.0f;
    float tg = (float)((tint_rgba >> 8) & 0xFFu) / 255.0f;
    float tb = (float)((tint_rgba >> 16) & 0xFFu) / 255.0f;
    float ta = (float)((tint_rgba >> 24) & 0xFFu) / 255.0f;

    GLenum mode = mesh->is_lines ? GL_LINES : GL_TRIANGLES;
    glBegin(mode);
    for (uint32_t i = 0; i < mesh->index_count; ++i) {
        const Hm2Vertex *v = &mesh->vertices[mesh->indices[i]];
        /* Simple directional shading from normal + ambient floor */
        float ndotl = v->nx * 0.45f + v->ny * 0.75f + v->nz * 0.48f;
        float shade = 0.58f + 0.42f * (ndotl > 0.0f ? ndotl : -ndotl * 0.35f);
        if (wireframe || mesh->is_lines) shade = 1.0f;
        glColor4f(tr * shade, tg * shade, tb * shade, ta);
        glTexCoord2f(v->u, v->v);
        glVertex3f(v->px, v->py, v->pz);
    }
    glEnd();
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
}

static void gl_draw_quad(Hm2Gfx *gfx, const Hm2Quad2D *q) {
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, (GLuint)q->tex_id);

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (double)gfx->width, (double)gfx->height, 0.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    uint8_t r = (uint8_t)(q->color_rgba & 0xFFu);
    uint8_t g = (uint8_t)((q->color_rgba >> 8) & 0xFFu);
    uint8_t b = (uint8_t)((q->color_rgba >> 16) & 0xFFu);
    uint8_t a = (uint8_t)((q->color_rgba >> 24) & 0xFFu);
    glColor4ub(r, g, b, a);

    glBegin(GL_QUADS);
    glTexCoord2f(q->u0, q->v0); glVertex2f(q->x,        q->y);
    glTexCoord2f(q->u1, q->v0); glVertex2f(q->x + q->w, q->y);
    glTexCoord2f(q->u1, q->v1); glVertex2f(q->x + q->w, q->y + q->h);
    glTexCoord2f(q->u0, q->v1); glVertex2f(q->x,        q->y + q->h);
    glEnd();
}

static void gl_end_frame(Hm2Gfx *gfx, bool vsync) {
    GlState *st = (GlState *)gfx->backend_data;
    if (st->wglSwapIntervalEXT) st->wglSwapIntervalEXT(vsync ? 1 : 0);
    SwapBuffers(st->hdc);
}

bool hm2_backend_opengl_setup(Hm2Gfx *gfx) {
    gfx->ops.init        = gl_init;
    gfx->ops.shutdown    = gl_shutdown;
    gfx->ops.resize      = gl_resize;
    gfx->ops.upload_rgba = gl_upload_rgba;
    gfx->ops.free_tex    = gl_free_tex;
    gfx->ops.begin_frame = gl_begin_frame;
    gfx->ops.draw_mesh   = gl_draw_mesh;
    gfx->ops.draw_quad   = gl_draw_quad;
    gfx->ops.end_frame   = gl_end_frame;
    return true;
}
