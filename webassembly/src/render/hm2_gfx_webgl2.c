/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_gfx_webgl2.c — WebGL 2.0 / OpenGL ES 3.0 Hardware Backend for Emscripten
 *
 * Provides:
 *   1. Shared Emscripten WebGL2 context initialization on HTML5 <canvas>
 *   2. GLSL ES 3.00 2D/3D presenter & mod HUD overlay rendering via Hm2Gfx
 */
#include "hm2_gfx_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <GLES3/gl3.h>
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>

static EMSCRIPTEN_WEBGL_CONTEXT_HANDLE g_shared_webgl_ctx = 0;

#ifdef __EMSCRIPTEN_PTHREADS__
EM_JS(int, hm2_js_worker_prepare_offscreen, (int w, int h), {
    if (typeof OffscreenCanvas === 'undefined') return 0;
    if (!Module.hm2Offscreen) {
        Module.hm2Offscreen = new OffscreenCanvas(w > 0 ? w : 1280, h > 0 ? h : 720);
    } else if (w > 0 && h > 0 && (Module.hm2Offscreen.width !== w || Module.hm2Offscreen.height !== h)) {
        Module.hm2Offscreen.width = w;
        Module.hm2Offscreen.height = h;
    }
    if (typeof GL !== 'undefined') {
        if (!GL.offscreenCanvases) GL.offscreenCanvases = {};
        GL.offscreenCanvases['canvas'] = {
            offscreenCanvas: Module.hm2Offscreen,
            id: 'canvas'
        };
    }
    return 1;
});
#endif

EMSCRIPTEN_WEBGL_CONTEXT_HANDLE hm2_webgl2_ensure_context(const char *canvas_selector, int width, int height) {
    if (g_shared_webgl_ctx > 0) {
        emscripten_webgl_make_context_current(g_shared_webgl_ctx);
        return g_shared_webgl_ctx;
    }
    const char *target = (canvas_selector && canvas_selector[0]) ? canvas_selector : "#canvas";
#ifdef __EMSCRIPTEN_PTHREADS__
    hm2_js_worker_prepare_offscreen(width > 0 ? width : 1280, height > 0 ? height : 720);
#else
    if (width > 0 && height > 0) {
        emscripten_set_canvas_element_size(target, width, height);
    }
#endif

    EmscriptenWebGLContextAttributes attrs;
    emscripten_webgl_init_context_attributes(&attrs);
    attrs.majorVersion = 2;
    attrs.minorVersion = 0;
    attrs.alpha        = 0;
    attrs.depth        = 1;
    attrs.stencil      = 1;
    attrs.antialias    = 0;
#ifdef __EMSCRIPTEN_PTHREADS__
    attrs.preserveDrawingBuffer = 0;
    attrs.explicitSwapControl   = 1;
#else
    attrs.preserveDrawingBuffer = 0;
#endif
    attrs.powerPreference = EM_WEBGL_POWER_PREFERENCE_HIGH_PERFORMANCE;

    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx = emscripten_webgl_create_context(target, &attrs);
    if (ctx <= 0) {
        return 0;
    }
    emscripten_webgl_make_context_current(ctx);
    g_shared_webgl_ctx = ctx;
    return ctx;
}

typedef struct WebGl2Vert {
    float x, y, z;
    float u, v;
    float r, g, b, a;
} WebGl2Vert;

#define WGL2_DYN_VMAX 65536

typedef struct WebGl2State {
    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx;
    GLuint     prog;
    GLint      loc_mvp;
    GLint      loc_tex;
    GLuint     vao;
    GLuint     vbo;
    WebGl2Vert *dyn_verts;
} WebGl2State;

static const char g_vs_es3[] =
    "#version 300 es\n"
    "layout(location = 0) in vec3 aPos;\n"
    "layout(location = 1) in vec2 aUv;\n"
    "layout(location = 2) in vec4 aCol;\n"
    "uniform mat4 uMvp;\n"
    "out vec2 vUv;\n"
    "out vec4 vCol;\n"
    "void main() {\n"
    "    gl_Position = uMvp * vec4(aPos, 1.0);\n"
    "    vUv  = aUv;\n"
    "    vCol = aCol;\n"
    "}\n";

static const char g_fs_es3[] =
    "#version 300 es\n"
    "precision mediump float;\n"
    "in vec2 vUv;\n"
    "in vec4 vCol;\n"
    "uniform sampler2D uTex;\n"
    "out vec4 outColor;\n"
    "void main() {\n"
    "    outColor = texture(uTex, vUv) * vCol;\n"
    "}\n";

static GLuint compile_shader(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static bool wgl2_init(Hm2Gfx *gfx) {
    const char *sel = (const char *)gfx->hwnd;
    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx = hm2_webgl2_ensure_context(sel, gfx->width, gfx->height);
    if (ctx <= 0) return false;

    GLuint vs = compile_shader(GL_VERTEX_SHADER, g_vs_es3);
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, g_fs_es3);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }

    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        glDeleteProgram(prog);
        return false;
    }

    WebGl2State *st = (WebGl2State *)calloc(1, sizeof(WebGl2State));
    if (!st) {
        glDeleteProgram(prog);
        return false;
    }
    st->ctx       = ctx;
    st->prog      = prog;
    st->loc_mvp   = glGetUniformLocation(prog, "uMvp");
    st->loc_tex   = glGetUniformLocation(prog, "uTex");
    st->dyn_verts = (WebGl2Vert *)malloc(sizeof(WebGl2Vert) * WGL2_DYN_VMAX);

    glGenVertexArrays(1, &st->vao);
    glBindVertexArray(st->vao);
    glGenBuffers(1, &st->vbo);
    glBindBuffer(GL_ARRAY_BUFFER, st->vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(WebGl2Vert) * WGL2_DYN_VMAX), NULL, GL_DYNAMIC_DRAW);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(WebGl2Vert), (const void *)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(WebGl2Vert), (const void *)(3 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(WebGl2Vert), (const void *)(5 * sizeof(float)));
    glBindVertexArray(0);

    const char *renderer = (const char *)glGetString(GL_RENDERER);
    snprintf(gfx->adapter_name, sizeof(gfx->adapter_name), "WebGL 2.0 (%s)",
             renderer ? renderer : "Browser GPU");

    gfx->backend_data = st;
    return true;
}

static void wgl2_shutdown(Hm2Gfx *gfx) {
    WebGl2State *st = (WebGl2State *)gfx->backend_data;
    if (!st) return;
    if (st->vbo) glDeleteBuffers(1, &st->vbo);
    if (st->vao) glDeleteVertexArrays(1, &st->vao);
    if (st->prog) glDeleteProgram(st->prog);
    free(st->dyn_verts);
    free(st);
    gfx->backend_data = NULL;
}

static void wgl2_resize(Hm2Gfx *gfx, int w, int h) {
    const char *sel = (gfx->hwnd && ((const char *)gfx->hwnd)[0]) ? (const char *)gfx->hwnd : "#canvas";
    emscripten_set_canvas_element_size(sel, w, h);
    glViewport(0, 0, w, h);
}

static uint32_t wgl2_upload_rgba(Hm2Gfx *gfx, int w, int h, const uint8_t *rgba) {
    (void)gfx;
    GLuint tid = 0;
    glGenTextures(1, &tid);
    glBindTexture(GL_TEXTURE_2D, tid);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    return (uint32_t)tid;
}

static bool wgl2_update_rgba(Hm2Gfx *gfx, uint32_t tex_id, int w, int h, const uint8_t *rgba) {
    (void)gfx;
    if (!tex_id || !rgba) return false;
    glBindTexture(GL_TEXTURE_2D, (GLuint)tex_id);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    return true;
}

static void wgl2_free_tex(Hm2Gfx *gfx, uint32_t tex_id) {
    (void)gfx;
    GLuint tid = (GLuint)tex_id;
    if (tid) glDeleteTextures(1, &tid);
}

static void wgl2_begin_frame(Hm2Gfx *gfx, float r, float g, float b) {
    glViewport(0, 0, gfx->width, gfx->height);
    glClearColor(r, g, b, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

static void wgl2_draw_mesh(Hm2Gfx *gfx, const Hm2Mesh *mesh, const Hm2Mat4 *mvp,
                           uint32_t tex_id, bool wireframe, uint32_t tint_rgba) {
    WebGl2State *st = (WebGl2State *)gfx->backend_data;
    if (!st || !mesh || mesh->index_count == 0) return;

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(st->prog);
    glUniformMatrix4fv(st->loc_mvp, 1, GL_FALSE, mvp->m);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, (GLuint)(tex_id ? tex_id : gfx->white_tex));
    glUniform1i(st->loc_tex, 0);

    float tr = (float)(tint_rgba & 0xFFu) / 255.0f;
    float tg = (float)((tint_rgba >> 8) & 0xFFu) / 255.0f;
    float tb = (float)((tint_rgba >> 16) & 0xFFu) / 255.0f;
    float ta = (float)((tint_rgba >> 24) & 0xFFu) / 255.0f;

    uint32_t total = mesh->index_count;
    uint32_t step = mesh->is_lines ? (WGL2_DYN_VMAX & ~1u) : ((WGL2_DYN_VMAX / 3u) * 3u);
    glBindVertexArray(st->vao);
    glBindBuffer(GL_ARRAY_BUFFER, st->vbo);

    for (uint32_t base = 0; base < total; base += step) {
        uint32_t cnt = (total - base < step) ? (total - base) : step;
        for (uint32_t i = 0; i < cnt; ++i) {
            const Hm2Vertex *v = &mesh->vertices[mesh->indices[base + i]];
            float ndotl = v->nx * 0.45f + v->ny * 0.75f + v->nz * 0.48f;
            float shade = (wireframe || mesh->is_lines) ? 1.0f : (0.58f + 0.42f * (ndotl > 0.0f ? ndotl : -ndotl * 0.35f));
            st->dyn_verts[i] = (WebGl2Vert){ v->px, v->py, v->pz, v->u, v->v, tr * shade, tg * shade, tb * shade, ta };
        }
        glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)(cnt * sizeof(WebGl2Vert)), st->dyn_verts);
        glDrawArrays(mesh->is_lines ? GL_LINES : GL_TRIANGLES, 0, (GLsizei)cnt);
    }
    glBindVertexArray(0);
}

static void wgl2_draw_quad(Hm2Gfx *gfx, const Hm2Quad2D *q) {
    WebGl2State *st = (WebGl2State *)gfx->backend_data;
    if (!st || !q) return;

    Hm2Mat4 ortho = hm2_mat4_identity();
    ortho.m[0]  =  2.0f / (float)gfx->width;
    ortho.m[5]  = -2.0f / (float)gfx->height;
    ortho.m[12] = -1.0f;
    ortho.m[13] =  1.0f;

    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(st->prog);
    glUniformMatrix4fv(st->loc_mvp, 1, GL_FALSE, ortho.m);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, (GLuint)(q->tex_id ? q->tex_id : gfx->white_tex));
    glUniform1i(st->loc_tex, 0);

    float r = (float)(q->color_rgba & 0xFFu) / 255.0f;
    float g = (float)((q->color_rgba >> 8) & 0xFFu) / 255.0f;
    float b = (float)((q->color_rgba >> 16) & 0xFFu) / 255.0f;
    float a = (float)((q->color_rgba >> 24) & 0xFFu) / 255.0f;

    float x0 = q->x, y0 = q->y, x1 = q->x + q->w, y1 = q->y + q->h;
    WebGl2Vert quad[6] = {
        { x0, y0, 0.0f, q->u0, q->v0, r, g, b, a },
        { x1, y0, 0.0f, q->u1, q->v0, r, g, b, a },
        { x1, y1, 0.0f, q->u1, q->v1, r, g, b, a },
        { x0, y0, 0.0f, q->u0, q->v0, r, g, b, a },
        { x1, y1, 0.0f, q->u1, q->v1, r, g, b, a },
        { x0, y1, 0.0f, q->u0, q->v1, r, g, b, a }
    };
    glBindVertexArray(st->vao);
    glBindBuffer(GL_ARRAY_BUFFER, st->vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(quad), quad);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

static void wgl2_end_frame(Hm2Gfx *gfx, bool vsync) {
    (void)gfx;
    (void)vsync;
    glFlush();
}

bool hm2_backend_webgl2_setup(Hm2Gfx *gfx) {
    gfx->ops.init        = wgl2_init;
    gfx->ops.shutdown    = wgl2_shutdown;
    gfx->ops.resize      = wgl2_resize;
    gfx->ops.upload_rgba = wgl2_upload_rgba;
    gfx->ops.update_rgba = wgl2_update_rgba;
    gfx->ops.free_tex    = wgl2_free_tex;
    gfx->ops.begin_frame = wgl2_begin_frame;
    gfx->ops.draw_mesh   = wgl2_draw_mesh;
    gfx->ops.draw_quad   = wgl2_draw_quad;
    gfx->ops.end_frame   = wgl2_end_frame;
    return true;
}

#else

bool hm2_backend_webgl2_setup(Hm2Gfx *gfx) {
    (void)gfx;
    return false;
}

#endif /* __EMSCRIPTEN__ */
