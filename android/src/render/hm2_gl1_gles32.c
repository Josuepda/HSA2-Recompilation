/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_gl1_gles32.c — Native OpenGL ES 3.2 + EGL Backend Tuned for ARM Mali-G57 MC2 (Valhall)
 *
 * Key ARM Mali-G57 MC2 & Low-RAM Optimizations:
 *   - Dynamic dlopen("libEGL.so") + dlopen("libGLESv3.so") (compiles on Android NDK & Linux host!)
 *   - 4 Specialized #version 320 es shaders:
 *       0: Unlit Opaque (NO discard -> full Mali Early-Z / HSR + mediump FP16!)
 *       1: Unlit AlphaTest (discard enabled only when needed)
 *       2: Lit Opaque (8-light eye-space vertex lighting, NO discard -> full Early-Z!)
 *       3: Lit AlphaTest
 *   - glInvalidateFramebuffer(GL_DEPTH, GL_STENCIL) before eglSwapBuffers() to eliminate DRAM writeback
 *   - Optional dynamic resolution scaling offscreen FBO (e.g. 0.72x–0.85x under MediaTek thermal load)
 *   - 16-bit GL_UNSIGNED_SHORT ring IBO + GL_STREAM_DRAW buffer orphaning VBO (zero pipeline stalls)
 *   - Compact GL_RGB565 texture upload (50% less VRAM & LPDDR4X texture bandwidth!)
 */
#include "hm2/hm2_gpu_mobile.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Minimal EGL 1.5 & OpenGL ES 3.2 C ABI (zero external header dependency) ---- */
typedef void    *EGLDisplay;
typedef void    *EGLConfig;
typedef void    *EGLSurface;
typedef void    *EGLContext;
typedef int32_t  EGLint;
typedef uint32_t EGLBoolean;
typedef uint32_t EGLenum;

typedef uint32_t GLenum;
typedef uint32_t GLuint;
typedef int32_t  GLint;
typedef int32_t  GLsizei;
typedef uint32_t GLbitfield;
typedef uint8_t  GLboolean;
typedef float    GLfloat;
typedef ptrdiff_t GLintptr;
typedef ptrdiff_t GLsizeiptr;

#define EGL_DEFAULT_DISPLAY        ((void *)0)
#define EGL_NO_DISPLAY             ((void *)0)
#define EGL_NO_SURFACE             ((void *)0)
#define EGL_NO_CONTEXT             ((void *)0)
#define EGL_NONE                   0x3038
#define EGL_RED_SIZE               0x3024
#define EGL_GREEN_SIZE             0x3023
#define EGL_BLUE_SIZE              0x3022
#define EGL_ALPHA_SIZE             0x3021
#define EGL_DEPTH_SIZE             0x3025
#define EGL_STENCIL_SIZE           0x3026
#define EGL_SURFACE_TYPE           0x3033
#define EGL_WINDOW_BIT             0x0004
#define EGL_RENDERABLE_TYPE        0x3040
#define EGL_OPENGL_ES3_BIT         0x0040
#define EGL_CONTEXT_MAJOR_VERSION  0x3098
#define EGL_CONTEXT_MINOR_VERSION  0x30FB
#define EGL_WIDTH                  0x3057
#define EGL_HEIGHT                 0x3056

#define GL_FALSE                   0
#define GL_TRUE                    1
#define GL_POINTS                  0x0000
#define GL_LINES                   0x0001
#define GL_LINE_STRIP              0x0003
#define GL_TRIANGLES               0x0004
#define GL_TRIANGLE_STRIP          0x0005
#define GL_TRIANGLE_FAN            0x0006
#define GL_UNSIGNED_BYTE           0x1401
#define GL_UNSIGNED_SHORT          0x1403
#define GL_FLOAT                   0x1406
#define GL_UNSIGNED_SHORT_5_6_5    0x8363
#define GL_UNSIGNED_SHORT_4_4_4_4  0x8033
#define GL_RGB                     0x1907
#define GL_RGBA                    0x1908
#define GL_RGB565                  0x8D62
#define GL_RGBA4                   0x8056
#define GL_RGBA8                   0x8058
#define GL_DEPTH_COMPONENT16       0x81A5
#define GL_DEPTH_COMPONENT24       0x81A6
#define GL_TEXTURE_2D              0x0DE1
#define GL_TEXTURE0                0x84C0
#define GL_TEXTURE_MAG_FILTER      0x2800
#define GL_TEXTURE_MIN_FILTER      0x2801
#define GL_TEXTURE_WRAP_S          0x2802
#define GL_TEXTURE_WRAP_T          0x2803
#define GL_TEXTURE_MAX_LEVEL       0x813D
#define GL_UNPACK_ALIGNMENT        0x0CF5
#define GL_ZERO                    0
#define GL_ONE                     1
#define GL_NEAREST                 0x2600
#define GL_LINEAR                  0x2601
#define GL_CLAMP_TO_EDGE           0x812F
#define GL_ARRAY_BUFFER            0x8892
#define GL_ELEMENT_ARRAY_BUFFER    0x8893
#define GL_STREAM_DRAW             0x88E0
#define GL_MAP_WRITE_BIT           0x0002
#define GL_MAP_INVALIDATE_RANGE_BIT 0x0004
#define GL_MAP_UNSYNCHRONIZED_BIT  0x0020
#define ES32_RING_SLOTS            4
#define GL_FRAGMENT_SHADER         0x8B30
#define GL_VERTEX_SHADER           0x8B31
#define GL_COMPILE_STATUS          0x8B81
#define GL_LINK_STATUS             0x8B82
#define GL_BLEND                   0x0BE2
#define GL_DEPTH_TEST              0x0B71
#define GL_CULL_FACE               0x0B44
#define GL_SCISSOR_TEST            0x0C11
#define GL_COLOR_BUFFER_BIT        0x4000
#define GL_DEPTH_BUFFER_BIT        0x0100
#define GL_STENCIL_BUFFER_BIT      0x0400
#define GL_FRAMEBUFFER             0x8D40
#define GL_READ_FRAMEBUFFER        0x8CA8
#define GL_DRAW_FRAMEBUFFER        0x8CA9
#define GL_RENDERBUFFER            0x8D41
#define GL_COLOR_ATTACHMENT0       0x8CE0
#define GL_DEPTH_ATTACHMENT        0x8D00
#define GL_STENCIL_ATTACHMENT      0x8D20
#define GL_DEPTH                   0x1801
#define GL_STENCIL                 0x1802
#define GL_FRAMEBUFFER_COMPLETE    0x8CD5
#define GL_RENDERER                0x1F01
#define GL_VERSION                 0x1F02

typedef struct Gles32Prog {
    GLuint prog;
    GLint  u_mvp, u_mv, u_nrm_mat, u_tex_mat;
    GLint  u_use_tex, u_tex_env, u_alpha_func, u_alpha_ref;
    GLint  u_fog_enabled, u_fog_mode, u_fog_start, u_fog_end, u_fog_density, u_fog_color;
    GLint  u_color_mat, u_ambient, u_mat_amb, u_mat_dif, u_mat_spec, u_mat_emi;
    GLint  u_light_pos, u_light_dif, u_light_amb, u_light_spec, u_light_att, u_light_spot;
    GLint  u_tex;
    /* Per-program uniform generation caches (eliminates >90% redundant glUniform* calls!) */
    uint32_t g_mvp, g_texm, g_state, g_fog, g_mat, g_lights;
} Gles32Prog;

static struct {
    bool        inited;
    void       *lib_egl;
    void       *lib_gles;
    EGLDisplay  dpy;
    EGLSurface  surf;
    EGLContext  ctx;
    int         win_w, win_h;
    float       render_scale;
    int         rt_w, rt_h;
    char        renderer_str[256];

    /* Offscreen FBO for thermal dynamic resolution scaling on Mali-G57 MC2 */
    GLuint      scale_fbo;
    GLuint      scale_color_tex;
    GLuint      scale_depth_rb;
    GLuint      bound_fbo;

    Gles32Prog  progs[4]; /* 0:unlit_op, 1:unlit_at, 2:lit_op, 3:lit_at */
    int         active_prog;
    GLuint      vaos[ES32_RING_SLOTS];
    GLuint      vbos[ES32_RING_SLOTS];
    GLuint      ibos[ES32_RING_SLOTS];
    int         ring_idx;
    uint32_t    vbo_cur, ibo_cur;
    uint16_t   *idx_scratch;
    GLuint      white_tex;
    GLuint      gl_tex[HM2_GPU_MAX_TEX];
    GLuint      bound_tex;

    /* Shadowed GL state */
    int8_t      s_blend, s_depth, s_cull, s_scissor, s_dmask;
    uint32_t    s_bsrc, s_bdst, s_beq, s_dfunc, s_cmode;
    GLint       s_vpx, s_vpy, s_vpw, s_vph;
    GLint       s_scx, s_scy, s_scw, s_sch;

    /* EGL pointers */
    EGLDisplay (*eglGetDisplay)(void *);
    EGLBoolean (*eglInitialize)(EGLDisplay, EGLint *, EGLint *);
    EGLBoolean (*eglChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
    EGLSurface (*eglCreateWindowSurface)(EGLDisplay, EGLConfig, void *, const EGLint *);
    EGLContext (*eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
    EGLBoolean (*eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    EGLBoolean (*eglSwapBuffers)(EGLDisplay, EGLSurface);
    EGLBoolean (*eglSwapInterval)(EGLDisplay, EGLint);
    EGLBoolean (*eglQuerySurface)(EGLDisplay, EGLSurface, EGLint, EGLint *);
    EGLBoolean (*eglDestroySurface)(EGLDisplay, EGLSurface);
    EGLBoolean (*eglDestroyContext)(EGLDisplay, EGLContext);
    EGLBoolean (*eglTerminate)(EGLDisplay);

    /* GLES 3.2 pointers */
    const uint8_t *(*glGetString)(GLenum);
    GLuint (*glCreateShader)(GLenum);
    void   (*glShaderSource)(GLuint, GLsizei, const char *const *, const GLint *);
    void   (*glCompileShader)(GLuint);
    void   (*glGetShaderiv)(GLuint, GLenum, GLint *);
    void   (*glGetShaderInfoLog)(GLuint, GLsizei, GLsizei *, char *);
    void   (*glDeleteShader)(GLuint);
    GLuint (*glCreateProgram)(void);
    void   (*glAttachShader)(GLuint, GLuint);
    void   (*glLinkProgram)(GLuint);
    void   (*glGetProgramiv)(GLuint, GLenum, GLint *);
    void   (*glGetProgramInfoLog)(GLuint, GLsizei, GLsizei *, char *);
    void   (*glDeleteProgram)(GLuint);
    void   (*glUseProgram)(GLuint);
    GLint  (*glGetUniformLocation)(GLuint, const char *);
    void   (*glUniform1i)(GLint, GLint);
    void   (*glUniform1f)(GLint, GLfloat);
    void   (*glUniform4fv)(GLint, GLsizei, const GLfloat *);
    void   (*glUniformMatrix3fv)(GLint, GLsizei, GLboolean, const GLfloat *);
    void   (*glUniformMatrix4fv)(GLint, GLsizei, GLboolean, const GLfloat *);
    void   (*glGenVertexArrays)(GLsizei, GLuint *);
    void   (*glBindVertexArray)(GLuint);
    void   (*glDeleteVertexArrays)(GLsizei, const GLuint *);
    void   (*glGenBuffers)(GLsizei, GLuint *);
    void   (*glBindBuffer)(GLenum, GLuint);
    void   (*glBufferData)(GLenum, GLsizeiptr, const void *, GLenum);
    void   (*glBufferSubData)(GLenum, GLintptr, GLsizeiptr, const void *);
    void  *(*glMapBufferRange)(GLenum, GLintptr, GLsizeiptr, GLbitfield);
    GLboolean (*glUnmapBuffer)(GLenum);
    void   (*glDeleteBuffers)(GLsizei, const GLuint *);
    void   (*glEnableVertexAttribArray)(GLuint);
    void   (*glVertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
    void   (*glGenTextures)(GLsizei, GLuint *);
    void   (*glDeleteTextures)(GLsizei, const GLuint *);
    void   (*glActiveTexture)(GLenum);
    void   (*glBindTexture)(GLenum, GLuint);
    void   (*glTexParameteri)(GLenum, GLenum, GLint);
    void   (*glTexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
    void   (*glTexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
    void   (*glEnable)(GLenum);
    void   (*glDisable)(GLenum);
    void   (*glBlendFunc)(GLenum, GLenum);
    void   (*glBlendFuncSeparate)(GLenum, GLenum, GLenum, GLenum);
    void   (*glBlendEquation)(GLenum);
    void   (*glPixelStorei)(GLenum, GLint);
    void   (*glDepthFunc)(GLenum);
    void   (*glDepthMask)(GLboolean);
    void   (*glCullFace)(GLenum);
    void   (*glViewport)(GLint, GLint, GLsizei, GLsizei);
    void   (*glScissor)(GLint, GLint, GLsizei, GLsizei);
    void   (*glClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
    void   (*glClear)(GLbitfield);
    void   (*glDrawArrays)(GLenum, GLint, GLsizei);
    void   (*glDrawElements)(GLenum, GLsizei, GLenum, const void *);
    void   (*glReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
    void   (*glInvalidateFramebuffer)(GLenum, GLsizei, const GLenum *);
    void   (*glGenFramebuffers)(GLsizei, GLuint *);
    void   (*glBindFramebuffer)(GLenum, GLuint);
    void   (*glDeleteFramebuffers)(GLsizei, const GLuint *);
    void   (*glFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
    void   (*glGenRenderbuffers)(GLsizei, GLuint *);
    void   (*glBindRenderbuffer)(GLenum, GLuint);
    void   (*glRenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
    void   (*glFramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
    void   (*glDeleteRenderbuffers)(GLsizei, const GLuint *);
    GLenum (*glCheckFramebufferStatus)(GLenum);
    void   (*glBlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
} g_es;

/* ---- OpenGL ES 3.2 Shaders (ARM Mali-G57 MC2 Valhall: highp UV/EyeZ/Fog + mediump color + Early-Z!) ---- */
static const char k_es32_vs_unlit[] =
    "#version 320 es\n"
    "precision highp float;\n"
    "layout(location = 0) in vec3 aPos;\n"
    "layout(location = 2) in vec2 aUv;\n"
    "layout(location = 3) in mediump vec4 aCol;\n"
    "uniform mat4 uMvp;\n"
    "uniform mat4 uMv;\n"
    "uniform mat4 uTexMat;\n"
    "out highp vec2 vUv;\n"
    "out mediump vec4 vCol;\n"
    "out highp float vEyeZ;\n"
    "void main() {\n"
    "    vec4 p = vec4(aPos, 1.0);\n"
    "    vEyeZ = abs((uMv * p).z);\n"
    "    gl_Position = uMvp * p;\n"
    "    vUv = (uTexMat * vec4(aUv, 0.0, 1.0)).xy;\n"
    "    vCol = aCol;\n"
    "}\n";

static const char k_es32_vs_lit[] =
    "#version 320 es\n"
    "precision highp float;\n"
    "layout(location = 0) in vec3 aPos;\n"
    "layout(location = 1) in vec3 aNrm;\n"
    "layout(location = 2) in vec2 aUv;\n"
    "layout(location = 3) in mediump vec4 aCol;\n"
    "uniform mat4 uMvp;\n"
    "uniform mat4 uMv;\n"
    "uniform mat3 uNrmMat;\n"
    "uniform mat4 uTexMat;\n"
    "uniform int  uColorMat;\n"
    "uniform mediump vec4 uAmbient, uMatAmb, uMatDif, uMatSpec, uMatEmi;\n"
    "uniform vec4 uLightPos[8], uLightDif[8], uLightAmb[8], uLightSpec[8], uLightAtt[8], uLightSpot[8];\n"
    "out highp vec2 vUv;\n"
    "out mediump vec4 vCol;\n"
    "out highp float vEyeZ;\n"
    "void main() {\n"
    "    vec4 eyePos = uMv * vec4(aPos, 1.0);\n"
    "    vEyeZ = abs(eyePos.z);\n"
    "    gl_Position = uMvp * vec4(aPos, 1.0);\n"
    "    vUv = (uTexMat * vec4(aUv, 0.0, 1.0)).xy;\n"
    "    vec3 n = uNrmMat * aNrm;\n"
    "    float nl = length(n);\n"
    "    n = (nl > 0.0001) ? (n / nl) : vec3(0.0, 0.0, 1.0);\n"
    "    vec3 mAmb  = (uColorMat == 1 || uColorMat == 3) ? aCol.rgb : uMatAmb.rgb;\n"
    "    vec4 mDif  = (uColorMat == 1 || uColorMat == 2) ? aCol     : uMatDif;\n"
    "    vec3 mEmi  = (uColorMat == 4)                   ? aCol.rgb : uMatEmi.rgb;\n"
    "    vec3 mSpec = (uColorMat == 5)                   ? aCol.rgb : uMatSpec.rgb;\n"
    "    float shin = uMatSpec.a;\n"
    "    vec3 lit = mEmi + uAmbient.rgb * mAmb;\n"
    "    for (int i = 0; i < 8; ++i) {\n"
    "        if (uLightAtt[i].w < 0.5) continue;\n"
    "        vec3 L;\n"
    "        float att = 1.0;\n"
    "        if (abs(uLightPos[i].w) > 0.0001) {\n"
    "            vec3 d = uLightPos[i].xyz - eyePos.xyz;\n"
    "            float dist = length(d);\n"
    "            L = (dist > 0.0001) ? (d / dist) : vec3(0.0, 1.0, 0.0);\n"
    "            att = 1.0 / max(uLightAtt[i].x + uLightAtt[i].y * dist + uLightAtt[i].z * dist * dist, 0.0001);\n"
    "            if (uLightSpot[i].w > -1.5) {\n"
    "                float sc = dot(-L, uLightSpot[i].xyz);\n"
    "                att = (sc < uLightSpot[i].w) ? 0.0 : (att * pow(max(sc, 0.0), max(uLightSpec[i].a, 0.0)));\n"
    "            }\n"
    "        } else {\n"
    "            float ll = length(uLightPos[i].xyz);\n"
    "            L = (ll > 0.0001) ? (uLightPos[i].xyz / ll) : vec3(0.0, 0.0, 1.0);\n"
    "        }\n"
    "        float ndl = max(dot(n, L), 0.0);\n"
    "        vec3 c = uLightAmb[i].rgb * mAmb + uLightDif[i].rgb * mDif.rgb * ndl;\n"
    "        if (ndl > 0.0 && shin > 0.0 && (mSpec.r + mSpec.g + mSpec.b) > 0.001) {\n"
    "            vec3 H = normalize(L + vec3(0.0, 0.0, 1.0));\n"
    "            c += uLightSpec[i].rgb * mSpec * pow(max(dot(n, H), 0.0), shin);\n"
    "        }\n"
    "        lit += att * c;\n"
    "    }\n"
    "    vCol = vec4(clamp(lit, 0.0, 1.0), mDif.a);\n"
    "}\n";

/* Opaque Fragment Shader: ZERO discard -> 100% Mali Valhall Early-Z! highp UV & fog prevents Mali FP16 warping/NaN! */
static const char k_es32_fs_opaque[] =
    "#version 320 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "in highp vec2 vUv;\n"
    "in mediump vec4 vCol;\n"
    "in highp float vEyeZ;\n"
    "uniform sampler2D uTex;\n"
    "uniform int   uUseTex, uTexEnv, uFogEnabled, uFogMode;\n"
    "uniform highp float uFogStart, uFogEnd, uFogDensity;\n"
    "uniform mediump vec4 uFogColor;\n"
    "out mediump vec4 outColor;\n"
    "void main() {\n"
    "    mediump vec4 t = (uUseTex != 0) ? texture(uTex, vUv) : vec4(1.0);\n"
    "    mediump vec4 col = (uUseTex != 0 && uTexEnv == 1) ? t :\n"
    "                       (uUseTex != 0 && uTexEnv == 2) ? vec4(clamp(t.rgb + vCol.rgb, 0.0, 1.0), t.a * vCol.a) :\n"
    "                       (uUseTex != 0 && uTexEnv == 3) ? vec4(mix(vCol.rgb, t.rgb, t.a), vCol.a) : (t * vCol);\n"
    "    if (uFogEnabled != 0) {\n"
    "        highp float f = (uFogMode == 0x2601) ? clamp((uFogEnd - vEyeZ) / max(uFogEnd - uFogStart, 0.0001), 0.0, 1.0) :\n"
    "                        (uFogMode == 0x0800) ? clamp(exp(-uFogDensity * vEyeZ), 0.0, 1.0) :\n"
    "                        clamp(exp(-(uFogDensity * vEyeZ) * (uFogDensity * vEyeZ)), 0.0, 1.0);\n"
    "        col.rgb = mix(uFogColor.rgb, col.rgb, f);\n"
    "    }\n"
    "    outColor = col;\n"
    "}\n";

/* Alpha-Test Fragment Shader: bound ONLY when GL_ALPHA_TEST is enabled */
static const char k_es32_fs_alphatest[] =
    "#version 320 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "in highp vec2 vUv;\n"
    "in mediump vec4 vCol;\n"
    "in highp float vEyeZ;\n"
    "uniform sampler2D uTex;\n"
    "uniform int   uUseTex, uTexEnv, uAlphaFunc, uFogEnabled, uFogMode;\n"
    "uniform highp float uAlphaRef, uFogStart, uFogEnd, uFogDensity;\n"
    "uniform mediump vec4 uFogColor;\n"
    "out mediump vec4 outColor;\n"
    "void main() {\n"
    "    mediump vec4 t = (uUseTex != 0) ? texture(uTex, vUv) : vec4(1.0);\n"
    "    mediump vec4 col = (uUseTex != 0 && uTexEnv == 1) ? t :\n"
    "                       (uUseTex != 0 && uTexEnv == 2) ? vec4(clamp(t.rgb + vCol.rgb, 0.0, 1.0), t.a * vCol.a) :\n"
    "                       (uUseTex != 0 && uTexEnv == 3) ? vec4(mix(vCol.rgb, t.rgb, t.a), vCol.a) : (t * vCol);\n"
    "    highp float a = col.a;\n"
    "    bool pass = true;\n"
    "    if (uAlphaFunc == 0x0204) pass = (a > uAlphaRef);\n"
    "    else if (uAlphaFunc == 0x0206) pass = (a >= uAlphaRef);\n"
    "    else if (uAlphaFunc == 0x0201) pass = (a < uAlphaRef);\n"
    "    else if (uAlphaFunc == 0x0203) pass = (a <= uAlphaRef);\n"
    "    else if (uAlphaFunc == 0x0205) pass = (a != uAlphaRef);\n"
    "    else if (uAlphaFunc == 0x0202) pass = (a == uAlphaRef);\n"
    "    else if (uAlphaFunc == 0x0200) pass = false;\n"
    "    if (!pass) discard;\n"
    "    if (uFogEnabled != 0) {\n"
    "        highp float f = (uFogMode == 0x2601) ? clamp((uFogEnd - vEyeZ) / max(uFogEnd - uFogStart, 0.0001), 0.0, 1.0) :\n"
    "                        (uFogMode == 0x0800) ? clamp(exp(-uFogDensity * vEyeZ), 0.0, 1.0) :\n"
    "                        clamp(exp(-(uFogDensity * vEyeZ) * (uFogDensity * vEyeZ)), 0.0, 1.0);\n"
    "        col.rgb = mix(uFogColor.rgb, col.rgb, f);\n"
    "    }\n"
    "    outColor = col;\n"
    "}\n";

#define LOAD_SYM(lib, name) do { *(void **)(&g_es.name) = dlsym((lib), #name); if (!g_es.name) return false; } while (0)

static bool load_egl_gles_symbols(void) {
    g_es.lib_egl  = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
    if (!g_es.lib_egl) g_es.lib_egl = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
    g_es.lib_gles = dlopen("libGLESv3.so", RTLD_NOW | RTLD_LOCAL);
    if (!g_es.lib_gles) g_es.lib_gles = dlopen("libGLESv2.so", RTLD_NOW | RTLD_LOCAL);
    if (!g_es.lib_egl || !g_es.lib_gles) return false;

    LOAD_SYM(g_es.lib_egl, eglGetDisplay);
    LOAD_SYM(g_es.lib_egl, eglInitialize);
    LOAD_SYM(g_es.lib_egl, eglChooseConfig);
    LOAD_SYM(g_es.lib_egl, eglCreateWindowSurface);
    LOAD_SYM(g_es.lib_egl, eglCreateContext);
    LOAD_SYM(g_es.lib_egl, eglMakeCurrent);
    LOAD_SYM(g_es.lib_egl, eglSwapBuffers);
    LOAD_SYM(g_es.lib_egl, eglSwapInterval);
    LOAD_SYM(g_es.lib_egl, eglQuerySurface);
    LOAD_SYM(g_es.lib_egl, eglDestroySurface);
    LOAD_SYM(g_es.lib_egl, eglDestroyContext);
    LOAD_SYM(g_es.lib_egl, eglTerminate);

    LOAD_SYM(g_es.lib_gles, glGetString);
    LOAD_SYM(g_es.lib_gles, glCreateShader);
    LOAD_SYM(g_es.lib_gles, glShaderSource);
    LOAD_SYM(g_es.lib_gles, glCompileShader);
    LOAD_SYM(g_es.lib_gles, glGetShaderiv);
    LOAD_SYM(g_es.lib_gles, glGetShaderInfoLog);
    LOAD_SYM(g_es.lib_gles, glDeleteShader);
    LOAD_SYM(g_es.lib_gles, glCreateProgram);
    LOAD_SYM(g_es.lib_gles, glAttachShader);
    LOAD_SYM(g_es.lib_gles, glLinkProgram);
    LOAD_SYM(g_es.lib_gles, glGetProgramiv);
    LOAD_SYM(g_es.lib_gles, glGetProgramInfoLog);
    LOAD_SYM(g_es.lib_gles, glDeleteProgram);
    LOAD_SYM(g_es.lib_gles, glUseProgram);
    LOAD_SYM(g_es.lib_gles, glGetUniformLocation);
    LOAD_SYM(g_es.lib_gles, glUniform1i);
    LOAD_SYM(g_es.lib_gles, glUniform1f);
    LOAD_SYM(g_es.lib_gles, glUniform4fv);
    LOAD_SYM(g_es.lib_gles, glUniformMatrix3fv);
    LOAD_SYM(g_es.lib_gles, glUniformMatrix4fv);
    LOAD_SYM(g_es.lib_gles, glGenVertexArrays);
    LOAD_SYM(g_es.lib_gles, glBindVertexArray);
    LOAD_SYM(g_es.lib_gles, glDeleteVertexArrays);
    LOAD_SYM(g_es.lib_gles, glGenBuffers);
    LOAD_SYM(g_es.lib_gles, glBindBuffer);
    LOAD_SYM(g_es.lib_gles, glBufferData);
    LOAD_SYM(g_es.lib_gles, glBufferSubData);
    LOAD_SYM(g_es.lib_gles, glMapBufferRange);
    LOAD_SYM(g_es.lib_gles, glUnmapBuffer);
    LOAD_SYM(g_es.lib_gles, glDeleteBuffers);
    LOAD_SYM(g_es.lib_gles, glEnableVertexAttribArray);
    LOAD_SYM(g_es.lib_gles, glVertexAttribPointer);
    LOAD_SYM(g_es.lib_gles, glGenTextures);
    LOAD_SYM(g_es.lib_gles, glDeleteTextures);
    LOAD_SYM(g_es.lib_gles, glActiveTexture);
    LOAD_SYM(g_es.lib_gles, glBindTexture);
    LOAD_SYM(g_es.lib_gles, glTexParameteri);
    LOAD_SYM(g_es.lib_gles, glTexImage2D);
    LOAD_SYM(g_es.lib_gles, glTexSubImage2D);
    LOAD_SYM(g_es.lib_gles, glEnable);
    LOAD_SYM(g_es.lib_gles, glDisable);
    LOAD_SYM(g_es.lib_gles, glBlendFunc);
    LOAD_SYM(g_es.lib_gles, glBlendFuncSeparate);
    LOAD_SYM(g_es.lib_gles, glBlendEquation);
    LOAD_SYM(g_es.lib_gles, glPixelStorei);
    LOAD_SYM(g_es.lib_gles, glDepthFunc);
    LOAD_SYM(g_es.lib_gles, glDepthMask);
    LOAD_SYM(g_es.lib_gles, glCullFace);
    LOAD_SYM(g_es.lib_gles, glViewport);
    LOAD_SYM(g_es.lib_gles, glScissor);
    LOAD_SYM(g_es.lib_gles, glClearColor);
    LOAD_SYM(g_es.lib_gles, glClear);
    LOAD_SYM(g_es.lib_gles, glDrawArrays);
    LOAD_SYM(g_es.lib_gles, glDrawElements);
    LOAD_SYM(g_es.lib_gles, glReadPixels);
    LOAD_SYM(g_es.lib_gles, glInvalidateFramebuffer);
    LOAD_SYM(g_es.lib_gles, glGenFramebuffers);
    LOAD_SYM(g_es.lib_gles, glBindFramebuffer);
    LOAD_SYM(g_es.lib_gles, glDeleteFramebuffers);
    LOAD_SYM(g_es.lib_gles, glFramebufferTexture2D);
    LOAD_SYM(g_es.lib_gles, glGenRenderbuffers);
    LOAD_SYM(g_es.lib_gles, glBindRenderbuffer);
    LOAD_SYM(g_es.lib_gles, glRenderbufferStorage);
    LOAD_SYM(g_es.lib_gles, glFramebufferRenderbuffer);
    LOAD_SYM(g_es.lib_gles, glDeleteRenderbuffers);
    LOAD_SYM(g_es.lib_gles, glCheckFramebufferStatus);
    LOAD_SYM(g_es.lib_gles, glBlitFramebuffer);
    return true;
}

static GLuint compile_shader(GLenum type, const char *src) {
    GLuint s = g_es.glCreateShader(type);
    g_es.glShaderSource(s, 1, &src, NULL);
    g_es.glCompileShader(s);
    GLint ok = 0;
    g_es.glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {0};
        g_es.glGetShaderInfoLog(s, sizeof(log) - 1, NULL, log);
        fprintf(stderr, "[HM2 GLES3.2] Shader compile error: %s\n", log);
        g_es.glDeleteShader(s);
        return 0;
    }
    return s;
}

static bool build_prog(Gles32Prog *p, const char *vs_src, const char *fs_src, bool lit) {
    memset(p, 0, sizeof(*p));
    GLuint vs = compile_shader(GL_VERTEX_SHADER, vs_src);
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, fs_src);
    if (!vs || !fs) {
        if (vs) g_es.glDeleteShader(vs);
        if (fs) g_es.glDeleteShader(fs);
        return false;
    }
    GLuint pr = g_es.glCreateProgram();
    g_es.glAttachShader(pr, vs);
    g_es.glAttachShader(pr, fs);
    g_es.glLinkProgram(pr);
    g_es.glDeleteShader(vs);
    g_es.glDeleteShader(fs);
    GLint ok = 0;
    g_es.glGetProgramiv(pr, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512] = {0};
        g_es.glGetProgramInfoLog(pr, sizeof(log) - 1, NULL, log);
        fprintf(stderr, "[HM2 GLES3.2] Program link error: %s\n", log);
        g_es.glDeleteProgram(pr);
        return false;
    }
    p->prog          = pr;
    p->u_mvp         = g_es.glGetUniformLocation(pr, "uMvp");
    p->u_mv          = g_es.glGetUniformLocation(pr, "uMv");
    p->u_tex_mat     = g_es.glGetUniformLocation(pr, "uTexMat");
    p->u_use_tex     = g_es.glGetUniformLocation(pr, "uUseTex");
    p->u_tex_env     = g_es.glGetUniformLocation(pr, "uTexEnv");
    p->u_alpha_func  = g_es.glGetUniformLocation(pr, "uAlphaFunc");
    p->u_alpha_ref   = g_es.glGetUniformLocation(pr, "uAlphaRef");
    p->u_fog_enabled = g_es.glGetUniformLocation(pr, "uFogEnabled");
    p->u_fog_mode    = g_es.glGetUniformLocation(pr, "uFogMode");
    p->u_fog_start   = g_es.glGetUniformLocation(pr, "uFogStart");
    p->u_fog_end     = g_es.glGetUniformLocation(pr, "uFogEnd");
    p->u_fog_density = g_es.glGetUniformLocation(pr, "uFogDensity");
    p->u_fog_color   = g_es.glGetUniformLocation(pr, "uFogColor");
    p->u_tex         = g_es.glGetUniformLocation(pr, "uTex");
    if (lit) {
        p->u_nrm_mat    = g_es.glGetUniformLocation(pr, "uNrmMat");
        p->u_color_mat  = g_es.glGetUniformLocation(pr, "uColorMat");
        p->u_ambient    = g_es.glGetUniformLocation(pr, "uAmbient");
        p->u_mat_amb    = g_es.glGetUniformLocation(pr, "uMatAmb");
        p->u_mat_dif    = g_es.glGetUniformLocation(pr, "uMatDif");
        p->u_mat_spec   = g_es.glGetUniformLocation(pr, "uMatSpec");
        p->u_mat_emi    = g_es.glGetUniformLocation(pr, "uMatEmi");
        p->u_light_pos  = g_es.glGetUniformLocation(pr, "uLightPos");
        p->u_light_dif  = g_es.glGetUniformLocation(pr, "uLightDif");
        p->u_light_amb  = g_es.glGetUniformLocation(pr, "uLightAmb");
        p->u_light_spec = g_es.glGetUniformLocation(pr, "uLightSpec");
        p->u_light_att  = g_es.glGetUniformLocation(pr, "uLightAtt");
        p->u_light_spot = g_es.glGetUniformLocation(pr, "uLightSpot");
    }
    g_es.glUseProgram(pr);
    g_es.glUniform1i(p->u_tex, 0);
    return true;
}

static void destroy_scale_fbo(void) {
    if (g_es.scale_fbo) { g_es.glDeleteFramebuffers(1, &g_es.scale_fbo); g_es.scale_fbo = 0; }
    if (g_es.scale_color_tex) { g_es.glDeleteTextures(1, &g_es.scale_color_tex); g_es.scale_color_tex = 0; }
    if (g_es.scale_depth_rb) { g_es.glDeleteRenderbuffers(1, &g_es.scale_depth_rb); g_es.scale_depth_rb = 0; }
}

static void rebuild_scale_fbo(void) {
    destroy_scale_fbo();
    if (g_es.render_scale >= 0.99f) {
        g_es.rt_w = g_es.win_w;
        g_es.rt_h = g_es.win_h;
        g_es.glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return;
    }
    g_es.rt_w = (int)((float)g_es.win_w * g_es.render_scale);
    g_es.rt_h = (int)((float)g_es.win_h * g_es.render_scale);
    if (g_es.rt_w < 320) g_es.rt_w = 320;
    if (g_es.rt_h < 200) g_es.rt_h = 200;

    g_es.glGenFramebuffers(1, &g_es.scale_fbo);
    g_es.glBindFramebuffer(GL_FRAMEBUFFER, g_es.scale_fbo);

    g_es.glGenTextures(1, &g_es.scale_color_tex);
    g_es.glBindTexture(GL_TEXTURE_2D, g_es.scale_color_tex);
    g_es.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    g_es.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    g_es.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    g_es.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    g_es.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB565, g_es.rt_w, g_es.rt_h, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, NULL);
    g_es.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_es.scale_color_tex, 0);

    g_es.glGenRenderbuffers(1, &g_es.scale_depth_rb);
    g_es.glBindRenderbuffer(GL_RENDERBUFFER, g_es.scale_depth_rb);
    g_es.glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, g_es.rt_w, g_es.rt_h);
    g_es.glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g_es.scale_depth_rb);

    if (g_es.glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        destroy_scale_fbo();
        g_es.rt_w = g_es.win_w;
        g_es.rt_h = g_es.win_h;
        g_es.glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    g_es.bound_tex = 0xFFFFFFFFu;
}

static bool es32_init(void *native_window, int fb_w, int fb_h, const char *cache_dir) {
    (void)cache_dir;
    if (!native_window) return false;
    memset(&g_es, 0, sizeof(g_es));
    if (!load_egl_gles_symbols()) return false;

    g_es.dpy = g_es.eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g_es.dpy == EGL_NO_DISPLAY) return false;
    EGLint maj = 0, min = 0;
    if (!g_es.eglInitialize(g_es.dpy, &maj, &min)) return false;

    /* Prefer opaque RGB888/RGBX8888 surface (EGL_ALPHA_SIZE=0) so Android SurfaceFlinger
     * NEVER punches black/void holes through alpha-blended tree foliage or decals! */
    const EGLint cfg_attrs_opaque[] = {
        EGL_SURFACE_TYPE,    EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE,        8,
        EGL_GREEN_SIZE,      8,
        EGL_BLUE_SIZE,       8,
        EGL_ALPHA_SIZE,      0,
        EGL_DEPTH_SIZE,      24,
        EGL_STENCIL_SIZE,    0,
        EGL_NONE
    };
    const EGLint cfg_attrs_rgba[] = {
        EGL_SURFACE_TYPE,    EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE,        8,
        EGL_GREEN_SIZE,      8,
        EGL_BLUE_SIZE,       8,
        EGL_ALPHA_SIZE,      8,
        EGL_DEPTH_SIZE,      24,
        EGL_STENCIL_SIZE,    0,
        EGL_NONE
    };
    EGLConfig cfg = NULL;
    EGLint num_cfg = 0;
    if ((!g_es.eglChooseConfig(g_es.dpy, cfg_attrs_opaque, &cfg, 1, &num_cfg) || num_cfg == 0) &&
        (!g_es.eglChooseConfig(g_es.dpy, cfg_attrs_rgba, &cfg, 1, &num_cfg) || num_cfg == 0)) {
        return false;
    }

    g_es.surf = g_es.eglCreateWindowSurface(g_es.dpy, cfg, native_window, NULL);
    if (g_es.surf == EGL_NO_SURFACE) return false;

    /* Request OpenGL ES 3.2 first, fall back to 3.0 if driver reports 3.0 */
    const EGLint ctx32[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 2, EGL_NONE };
    const EGLint ctx30[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE };
    g_es.ctx = g_es.eglCreateContext(g_es.dpy, cfg, EGL_NO_CONTEXT, ctx32);
    if (g_es.ctx == EGL_NO_CONTEXT) {
        g_es.ctx = g_es.eglCreateContext(g_es.dpy, cfg, EGL_NO_CONTEXT, ctx30);
    }
    if (g_es.ctx == EGL_NO_CONTEXT) return false;
    if (!g_es.eglMakeCurrent(g_es.dpy, g_es.surf, g_es.surf, g_es.ctx)) return false;

    /* Disable blocking EGL swap interval (our C11 loop already paces FPS accurately; avoids Mali 30->15 FPS cliff!) */
    g_es.eglSwapInterval(g_es.dpy, 0);
    EGLint sw = fb_w, sh = fb_h;
    g_es.eglQuerySurface(g_es.dpy, g_es.surf, EGL_WIDTH, &sw);
    g_es.eglQuerySurface(g_es.dpy, g_es.surf, EGL_HEIGHT, &sh);
    g_es.win_w = (sw > 0) ? sw : fb_w;
    g_es.win_h = (sh > 0) ? sh : fb_h;
    g_es.render_scale = 1.0f;
    g_es.rt_w = g_es.win_w;
    g_es.rt_h = g_es.win_h;
    g_es.idx_scratch = (uint16_t *)malloc(sizeof(uint16_t) * HM2_GPU_MAX_INDICES);
    g_es.bound_fbo = 0xFFFFFFFFu;
    g_es.s_vpw = g_es.s_vph = -1;
    g_es.s_scw = g_es.s_sch = -1;

    const char *rstr = (const char *)g_es.glGetString(GL_RENDERER);
    const char *vstr = (const char *)g_es.glGetString(GL_VERSION);
    snprintf(g_es.renderer_str, sizeof(g_es.renderer_str), "OpenGL ES 3.2 [%s | %s]",
             rstr ? rstr : "Mali", vstr ? vstr : "3.2");

    if (!build_prog(&g_es.progs[0], k_es32_vs_unlit, k_es32_fs_opaque,    false)) return false;
    if (!build_prog(&g_es.progs[1], k_es32_vs_unlit, k_es32_fs_alphatest, false)) return false;
    if (!build_prog(&g_es.progs[2], k_es32_vs_lit,   k_es32_fs_opaque,    true))  return false;
    if (!build_prog(&g_es.progs[3], k_es32_vs_lit,   k_es32_fs_alphatest, true))  return false;
    g_es.active_prog = -1;

    /* 4-Ring Rotating VAO/VBO/IBO pools -> eliminates ARM Mali glBufferSubData ghost-copy stalls! */
    g_es.glGenVertexArrays(ES32_RING_SLOTS, g_es.vaos);
    g_es.glGenBuffers(ES32_RING_SLOTS, g_es.vbos);
    g_es.glGenBuffers(ES32_RING_SLOTS, g_es.ibos);
    for (int r = 0; r < ES32_RING_SLOTS; ++r) {
        g_es.glBindVertexArray(g_es.vaos[r]);
        g_es.glBindBuffer(GL_ARRAY_BUFFER, g_es.vbos[r]);
        g_es.glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(Hm2GpuVert) * HM2_GPU_MAX_VERTS), NULL, GL_STREAM_DRAW);
        g_es.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_es.ibos[r]);
        g_es.glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof(uint16_t) * HM2_GPU_MAX_INDICES), NULL, GL_STREAM_DRAW);

        g_es.glEnableVertexAttribArray(0);
        g_es.glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Hm2GpuVert), (const void *)0);
        g_es.glEnableVertexAttribArray(1);
        g_es.glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Hm2GpuVert), (const void *)(3 * sizeof(float)));
        g_es.glEnableVertexAttribArray(2);
        g_es.glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(Hm2GpuVert), (const void *)(6 * sizeof(float)));
        g_es.glEnableVertexAttribArray(3);
        g_es.glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, sizeof(Hm2GpuVert), (const void *)(8 * sizeof(float)));
    }
    g_es.ring_idx = 0;
    g_es.glBindVertexArray(g_es.vaos[0]);
    g_es.glBindBuffer(GL_ARRAY_BUFFER, g_es.vbos[0]);
    g_es.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_es.ibos[0]);

    /* Critical for 16-bit RGB565 1x1 / odd-width mipmaps (prevents row misalignment / corruption!) */
    g_es.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    uint8_t white[16];
    memset(white, 255, sizeof(white));
    g_es.glActiveTexture(GL_TEXTURE0);
    g_es.glGenTextures(1, &g_es.white_tex);
    g_es.glBindTexture(GL_TEXTURE_2D, g_es.white_tex);
    g_es.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    g_es.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    g_es.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);

    g_es.s_blend = g_es.s_depth = g_es.s_cull = g_es.s_scissor = g_es.s_dmask = -1;
    g_es.s_bsrc = g_es.s_bdst = g_es.s_beq = g_es.s_dfunc = g_es.s_cmode = 0xFFFFFFFFu;
    g_es.bound_tex = 0xFFFFFFFFu;
    g_es.inited = true;
    return true;
}

static void es32_shutdown(void) {
    if (!g_es.inited) return;
    destroy_scale_fbo();
    for (uint32_t i = 1; i < HM2_GPU_MAX_TEX; ++i) {
        if (g_es.gl_tex[i]) { g_es.glDeleteTextures(1, &g_es.gl_tex[i]); g_es.gl_tex[i] = 0; }
    }
    if (g_es.white_tex) g_es.glDeleteTextures(1, &g_es.white_tex);
    g_es.glDeleteBuffers(ES32_RING_SLOTS, g_es.ibos);
    g_es.glDeleteBuffers(ES32_RING_SLOTS, g_es.vbos);
    g_es.glDeleteVertexArrays(ES32_RING_SLOTS, g_es.vaos);
    for (int i = 0; i < 4; ++i) if (g_es.progs[i].prog) g_es.glDeleteProgram(g_es.progs[i].prog);
    g_es.eglMakeCurrent(g_es.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (g_es.ctx)  g_es.eglDestroyContext(g_es.dpy, g_es.ctx);
    if (g_es.surf) g_es.eglDestroySurface(g_es.dpy, g_es.surf);
    if (g_es.dpy)  g_es.eglTerminate(g_es.dpy);
    if (g_es.lib_gles) dlclose(g_es.lib_gles);
    if (g_es.lib_egl)  dlclose(g_es.lib_egl);
    free(g_es.idx_scratch);
    memset(&g_es, 0, sizeof(g_es));
}

static void es32_resize(int fb_w, int fb_h) {
    if (!g_es.inited) return;
    g_es.win_w = (fb_w > 0) ? fb_w : 1;
    g_es.win_h = (fb_h > 0) ? fb_h : 1;
    rebuild_scale_fbo();
}

static void es32_set_render_scale(float scale) {
    if (!g_es.inited) return;
    if (scale < 0.5f) scale = 0.5f;
    if (scale > 1.0f) scale = 1.0f;
    if (scale != g_es.render_scale) {
        g_es.render_scale = scale;
        rebuild_scale_fbo();
    }
}

static void es32_rotate_ring(void) {
    g_es.ring_idx = (g_es.ring_idx + 1) % ES32_RING_SLOTS;
    g_es.glBindVertexArray(g_es.vaos[g_es.ring_idx]);
    g_es.glBindBuffer(GL_ARRAY_BUFFER, g_es.vbos[g_es.ring_idx]);
    g_es.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_es.ibos[g_es.ring_idx]);
    g_es.vbo_cur = 0;
    g_es.ibo_cur = 0;
}

static void es32_clear(uint32_t mask, float r, float g, float b, float a, const Hm2GpuPipelineState *st) {
    (void)a;
    if (!g_es.inited) return;
    if (g_es.bound_fbo != g_es.scale_fbo) {
        g_es.glBindFramebuffer(GL_FRAMEBUFFER, g_es.scale_fbo);
        g_es.bound_fbo = g_es.scale_fbo;
    }
    /* CRITICAL FIX #1: Sync scissor state BEFORE glClear (fixes olive cutscene letterbox bars!) */
    if (st) {
        if (st->scissor_enable) {
            int log_w = (st->logical_w > 0) ? st->logical_w : g_es.win_w;
            int log_h = (st->logical_h > 0) ? st->logical_h : g_es.win_h;
            float sx = (log_w > 0) ? ((float)g_es.rt_w / (float)log_w) : 1.0f;
            float sy = (log_h > 0) ? ((float)g_es.rt_h / (float)log_h) : 1.0f;
            GLint scx = (GLint)(st->scissor_x * sx + 0.5f);
            GLint scy = (GLint)(st->scissor_y * sy + 0.5f);
            GLint scw = (GLint)(st->scissor_w * sx + 0.5f);
            GLint sch = (GLint)(st->scissor_h * sy + 0.5f);
            /* If cutscene clears a partial scissored box, clear the outer letterbox bars to pure black first! */
            if ((mask & GL_COLOR_BUFFER_BIT) && (scw < g_es.rt_w || sch < g_es.rt_h)) {
                if (g_es.s_scissor != 0) { g_es.s_scissor = 0; g_es.glDisable(GL_SCISSOR_TEST); }
                g_es.glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
                g_es.glClear(GL_COLOR_BUFFER_BIT);
            }
            if (g_es.s_scissor != 1) { g_es.s_scissor = 1; g_es.glEnable(GL_SCISSOR_TEST); }
            if (scx != g_es.s_scx || scy != g_es.s_scy || scw != g_es.s_scw || sch != g_es.s_sch) {
                g_es.s_scx = scx; g_es.s_scy = scy; g_es.s_scw = scw; g_es.s_sch = sch;
                g_es.glScissor(scx, scy, scw, sch);
            }
        } else if (g_es.s_scissor != 0) {
            g_es.s_scissor = 0;
            g_es.glDisable(GL_SCISSOR_TEST);
        }
    }
    /* CRITICAL FIX #2: Ensure glDepthMask(GL_TRUE) before glClear(GL_DEPTH_BUFFER_BIT)!
     * Without this, a previous frame ending in HUD/glDrawPixels (glDepthMask=FALSE) silently blocked
     * depth clearing, leaving stale Z-buffer regions that cut olive #8E9672 holes behind trees & grass! */
    if ((mask & GL_DEPTH_BUFFER_BIT) && g_es.s_dmask != 1) {
        g_es.s_dmask = 1;
        g_es.glDepthMask(GL_TRUE);
    }
    /* Always clear framebuffer alpha to 1.0 so Android SurfaceFlinger stays 100% opaque */
    g_es.glClearColor(r, g, b, 1.0f);
    g_es.glClear((GLbitfield)mask);
}

static void es32_create_tex(uint32_t id) {
    if (!g_es.inited || id == 0 || id >= HM2_GPU_MAX_TEX) return;
    g_es.glGenTextures(1, &g_es.gl_tex[id]);
}

static void es32_delete_tex(uint32_t id) {
    if (!g_es.inited || id == 0 || id >= HM2_GPU_MAX_TEX || !g_es.gl_tex[id]) return;
    if (g_es.bound_tex == g_es.gl_tex[id]) g_es.bound_tex = 0xFFFFFFFFu;
    g_es.glDeleteTextures(1, &g_es.gl_tex[id]);
    g_es.gl_tex[id] = 0;
}

static void es32_upload_tex(uint32_t id, int level, int w, int h, Hm2GpuTexFmt fmt, const void *pixels) {
    if (!g_es.inited || id == 0 || id >= HM2_GPU_MAX_TEX) return;
    if (!g_es.gl_tex[id]) g_es.glGenTextures(1, &g_es.gl_tex[id]);
    g_es.glBindTexture(GL_TEXTURE_2D, g_es.gl_tex[id]);
    g_es.bound_tex = g_es.gl_tex[id];
    if (fmt == HM2_TEX_RGB565) {
        g_es.glTexImage2D(GL_TEXTURE_2D, level, GL_RGB565, w, h, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, pixels);
    } else if (fmt == HM2_TEX_RGBA4444) {
        g_es.glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA4, w, h, 0, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, pixels);
    } else {
        g_es.glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    }
}

static void es32_upload_tex_sub(uint32_t id, int level, int x, int y, int w, int h, Hm2GpuTexFmt fmt, const void *pixels) {
    if (!g_es.inited || id == 0 || id >= HM2_GPU_MAX_TEX || !g_es.gl_tex[id]) return;
    g_es.glBindTexture(GL_TEXTURE_2D, g_es.gl_tex[id]);
    g_es.bound_tex = g_es.gl_tex[id];
    if (fmt == HM2_TEX_RGB565) {
        g_es.glTexSubImage2D(GL_TEXTURE_2D, level, x, y, w, h, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, pixels);
    } else {
        g_es.glTexSubImage2D(GL_TEXTURE_2D, level, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    }
}

static void es32_set_tex_params(uint32_t id, uint32_t min_f, uint32_t mag_f, uint32_t ws, uint32_t wt, int32_t max_lvl) {
    if (!g_es.inited || id == 0 || id >= HM2_GPU_MAX_TEX || !g_es.gl_tex[id]) return;
    g_es.glBindTexture(GL_TEXTURE_2D, g_es.gl_tex[id]);
    g_es.bound_tex = g_es.gl_tex[id];
    g_es.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)min_f);
    g_es.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (GLint)mag_f);
    g_es.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, (GLint)ws);
    g_es.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, (GLint)wt);
    g_es.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, max_lvl);
}

static void es32_draw(const Hm2GpuDrawCmd *cmd) {
    if (!g_es.inited || !cmd || cmd->vert_count == 0) return;
    const Hm2GpuPipelineState *st = cmd->pipe;
    const Hm2GpuUniforms      *u  = cmd->uniforms;

    if (g_es.bound_fbo != g_es.scale_fbo) {
        g_es.glBindFramebuffer(GL_FRAMEBUFFER, g_es.scale_fbo);
        g_es.bound_fbo = g_es.scale_fbo;
    }

    /* Scale Hitman 2's logical viewport (logical_w x logical_h) cleanly to actual render target (rt_w x rt_h)! */
    int log_w = (st->logical_w > 0) ? st->logical_w : g_es.win_w;
    int log_h = (st->logical_h > 0) ? st->logical_h : g_es.win_h;
    float sx = (log_w > 0) ? ((float)g_es.rt_w / (float)log_w) : 1.0f;
    float sy = (log_h > 0) ? ((float)g_es.rt_h / (float)log_h) : 1.0f;
    GLint vx = (GLint)(st->vp_x * sx + 0.5f);
    GLint vy = (GLint)(st->vp_y * sy + 0.5f);
    GLint vw = (GLint)(st->vp_w * sx + 0.5f);
    GLint vh = (GLint)(st->vp_h * sy + 0.5f);
    if (vw <= 0) vw = g_es.rt_w;
    if (vh <= 0) vh = g_es.rt_h;
    if (vx != g_es.s_vpx || vy != g_es.s_vpy || vw != g_es.s_vpw || vh != g_es.s_vph) {
        g_es.s_vpx = vx; g_es.s_vpy = vy; g_es.s_vpw = vw; g_es.s_vph = vh;
        g_es.glViewport(vx, vy, vw, vh);
    }

    if (st->scissor_enable) {
        if (g_es.s_scissor != 1) { g_es.s_scissor = 1; g_es.glEnable(GL_SCISSOR_TEST); }
        GLint scx = (GLint)(st->scissor_x * sx + 0.5f);
        GLint scy = (GLint)(st->scissor_y * sy + 0.5f);
        GLint scw = (GLint)(st->scissor_w * sx + 0.5f);
        GLint sch = (GLint)(st->scissor_h * sy + 0.5f);
        if (scx != g_es.s_scx || scy != g_es.s_scy || scw != g_es.s_scw || sch != g_es.s_sch) {
            g_es.s_scx = scx; g_es.s_scy = scy; g_es.s_scw = scw; g_es.s_sch = sch;
            g_es.glScissor(scx, scy, scw, sch);
        }
    } else if (g_es.s_scissor != 0) {
        g_es.s_scissor = 0; g_es.glDisable(GL_SCISSOR_TEST);
    }

    if (g_es.s_blend != (int8_t)st->blend_enable) {
        g_es.s_blend = (int8_t)st->blend_enable;
        if (st->blend_enable) g_es.glEnable(GL_BLEND); else g_es.glDisable(GL_BLEND);
    }
    if (st->blend_enable) {
        if (g_es.s_bsrc != st->blend_src || g_es.s_bdst != st->blend_dst) {
            g_es.s_bsrc = st->blend_src; g_es.s_bdst = st->blend_dst;
            /* Preserve opaque destination alpha = 1.0 on Android SurfaceView (prevents leaf/decal void cutouts!) */
            g_es.glBlendFuncSeparate(st->blend_src, st->blend_dst, GL_ZERO, GL_ONE);
        }
        if (g_es.s_beq != st->blend_eq) {
            g_es.s_beq = st->blend_eq;
            g_es.glBlendEquation(st->blend_eq);
        }
    }
    if (g_es.s_depth != (int8_t)st->depth_test) {
        g_es.s_depth = (int8_t)st->depth_test;
        if (st->depth_test) g_es.glEnable(GL_DEPTH_TEST); else g_es.glDisable(GL_DEPTH_TEST);
    }
    if (g_es.s_dfunc != st->depth_func) { g_es.s_dfunc = st->depth_func; g_es.glDepthFunc(st->depth_func); }
    if (g_es.s_dmask != (int8_t)st->depth_write) { g_es.s_dmask = (int8_t)st->depth_write; g_es.glDepthMask(st->depth_write ? GL_TRUE : GL_FALSE); }
    if (g_es.s_cull != (int8_t)st->cull_enable) {
        g_es.s_cull = (int8_t)st->cull_enable;
        if (st->cull_enable) g_es.glEnable(GL_CULL_FACE); else g_es.glDisable(GL_CULL_FACE);
    }
    if (st->cull_enable && g_es.s_cmode != st->cull_mode) { g_es.s_cmode = st->cull_mode; g_es.glCullFace(st->cull_mode); }

    /* Select specialized Early-Z / Lit shader program with per-program dirty-generation caching! */
    int pi = (u->lighting ? 2 : 0) | (u->alpha_test ? 1 : 0);
    Gles32Prog *pr = &g_es.progs[pi];
    if (g_es.active_prog != pi) {
        g_es.glUseProgram(pr->prog);
        g_es.active_prog = pi;
    }

    if (pr->g_mvp != u->gen_mvp) {
        pr->g_mvp = u->gen_mvp;
        g_es.glUniformMatrix4fv(pr->u_mvp, 1, GL_FALSE, u->mvp);
        g_es.glUniformMatrix4fv(pr->u_mv,  1, GL_FALSE, u->mv);
        if (u->lighting) g_es.glUniformMatrix3fv(pr->u_nrm_mat, 1, GL_FALSE, u->nrm_mat);
    }
    if (pr->g_texm != u->gen_texm) {
        pr->g_texm = u->gen_texm;
        g_es.glUniformMatrix4fv(pr->u_tex_mat, 1, GL_FALSE, u->tex_mat);
    }
    if (pr->g_state != u->gen_state) {
        pr->g_state = u->gen_state;
        g_es.glUniform1i(pr->u_use_tex, u->use_tex);
        g_es.glUniform1i(pr->u_tex_env, u->tex_env);
        if (u->alpha_test) {
            g_es.glUniform1i(pr->u_alpha_func, u->alpha_func);
            g_es.glUniform1f(pr->u_alpha_ref,  u->alpha_ref);
        }
        if (u->lighting) g_es.glUniform1i(pr->u_color_mat, u->color_mat_mode);
    }
    if (pr->g_fog != u->gen_fog) {
        pr->g_fog = u->gen_fog;
        g_es.glUniform1i(pr->u_fog_enabled, u->fog_enabled);
        if (u->fog_enabled) {
            g_es.glUniform1i(pr->u_fog_mode,    u->fog_mode);
            g_es.glUniform1f(pr->u_fog_start,   u->fog_start);
            g_es.glUniform1f(pr->u_fog_end,     u->fog_end);
            g_es.glUniform1f(pr->u_fog_density, u->fog_density);
            g_es.glUniform4fv(pr->u_fog_color,  1, u->fog_color);
        }
    }
    if (u->lighting) {
        if (pr->g_mat != u->gen_mat) {
            pr->g_mat = u->gen_mat;
            g_es.glUniform4fv(pr->u_ambient,  1, u->ambient);
            g_es.glUniform4fv(pr->u_mat_amb,  1, u->mat_amb);
            g_es.glUniform4fv(pr->u_mat_dif,  1, u->mat_dif);
            g_es.glUniform4fv(pr->u_mat_spec, 1, u->mat_spec);
            g_es.glUniform4fv(pr->u_mat_emi,  1, u->mat_emi);
        }
        if (pr->g_lights != u->gen_lights) {
            pr->g_lights = u->gen_lights;
            g_es.glUniform4fv(pr->u_light_pos,  8, &u->light_pos[0][0]);
            g_es.glUniform4fv(pr->u_light_dif,  8, &u->light_dif[0][0]);
            g_es.glUniform4fv(pr->u_light_amb,  8, &u->light_amb[0][0]);
            g_es.glUniform4fv(pr->u_light_spec, 8, &u->light_spec[0][0]);
            g_es.glUniform4fv(pr->u_light_att,  8, &u->light_att[0][0]);
            g_es.glUniform4fv(pr->u_light_spot, 8, &u->light_spot[0][0]);
        }
    }

    GLuint target_tex = (cmd->tex_id && cmd->tex_id < HM2_GPU_MAX_TEX && g_es.gl_tex[cmd->tex_id])
                        ? g_es.gl_tex[cmd->tex_id] : g_es.white_tex;
    if (g_es.bound_tex != target_tex) {
        g_es.glBindTexture(GL_TEXTURE_2D, target_tex);
        g_es.bound_tex = target_tex;
    }

    /* Zero-Stall Unsynchronized Ring-Mapped VBO (eliminates Mali glBufferSubData 1.5MB ghost-copies!) */
    if (g_es.vbo_cur + cmd->vert_count > HM2_GPU_MAX_VERTS) {
        es32_rotate_ring();
        g_es.glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(Hm2GpuVert) * HM2_GPU_MAX_VERTS), NULL, GL_STREAM_DRAW);
        g_es.glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof(uint16_t) * HM2_GPU_MAX_INDICES), NULL, GL_STREAM_DRAW);
    }
    uint32_t base_v = g_es.vbo_cur;
    size_t v_off   = (size_t)base_v * sizeof(Hm2GpuVert);
    size_t v_bytes = (size_t)cmd->vert_count * sizeof(Hm2GpuVert);
    void *vmap = g_es.glMapBufferRange(GL_ARRAY_BUFFER, (GLintptr)v_off, (GLsizeiptr)v_bytes,
                                       GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
    if (vmap) {
        memcpy(vmap, cmd->verts, v_bytes);
        g_es.glUnmapBuffer(GL_ARRAY_BUFFER);
    } else {
        g_es.glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)v_off, (GLsizeiptr)v_bytes, cmd->verts);
    }
    g_es.vbo_cur += cmd->vert_count;

    GLenum gl_mode = GL_TRIANGLES;
    if (cmd->topo == HM2_TOPO_TRIANGLE_STRIP) gl_mode = GL_TRIANGLE_STRIP;
    else if (cmd->topo == HM2_TOPO_TRIANGLE_FAN) gl_mode = GL_TRIANGLE_FAN;
    else if (cmd->topo == HM2_TOPO_LINES) gl_mode = GL_LINES;
    else if (cmd->topo == HM2_TOPO_LINE_STRIP) gl_mode = GL_LINE_STRIP;
    else if (cmd->topo == HM2_TOPO_POINTS) gl_mode = GL_POINTS;

    if (cmd->indices16 && cmd->index_count > 0 && g_es.idx_scratch) {
        uint32_t ic = (cmd->index_count <= HM2_GPU_MAX_INDICES) ? cmd->index_count : HM2_GPU_MAX_INDICES;
        if (g_es.ibo_cur + ic > HM2_GPU_MAX_INDICES) {
            g_es.glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof(uint16_t) * HM2_GPU_MAX_INDICES), NULL, GL_STREAM_DRAW);
            g_es.ibo_cur = 0;
        }
        uint32_t base_i = g_es.ibo_cur;
        size_t i_off   = (size_t)base_i * sizeof(uint16_t);
        size_t i_bytes = (size_t)ic * sizeof(uint16_t);
        uint16_t *imap = (uint16_t *)g_es.glMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, (GLintptr)i_off, (GLsizeiptr)i_bytes,
                                                           GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
        const uint16_t * __restrict src_i = cmd->indices16;
        if (imap) {
            for (uint32_t i = 0; i < ic; ++i) imap[i] = (uint16_t)(src_i[i] + base_v);
            g_es.glUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER);
        } else {
            uint16_t * __restrict rebased = g_es.idx_scratch;
            for (uint32_t i = 0; i < ic; ++i) rebased[i] = (uint16_t)(src_i[i] + base_v);
            g_es.glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, (GLintptr)i_off, (GLsizeiptr)i_bytes, rebased);
        }
        g_es.ibo_cur += ic;
        g_es.glDrawElements(gl_mode, (GLsizei)ic, GL_UNSIGNED_SHORT, (const void *)(uintptr_t)i_off);
    } else {
        g_es.glDrawArrays(gl_mode, (GLint)base_v, (GLsizei)cmd->vert_count);
    }
}

static void es32_present(void) {
    if (!g_es.inited) return;
    if (g_es.scale_fbo) {
        const GLenum fbo_disc[2] = { GL_DEPTH_ATTACHMENT, GL_STENCIL_ATTACHMENT };
        g_es.glBindFramebuffer(GL_FRAMEBUFFER, g_es.scale_fbo);
        g_es.glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, fbo_disc);

        g_es.glBindFramebuffer(GL_READ_FRAMEBUFFER, g_es.scale_fbo);
        g_es.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        g_es.glBlitFramebuffer(0, 0, g_es.rt_w, g_es.rt_h, 0, 0, g_es.win_w, g_es.win_h, GL_COLOR_BUFFER_BIT, GL_LINEAR);

        const GLenum col_disc[1] = { GL_COLOR_ATTACHMENT0 };
        g_es.glInvalidateFramebuffer(GL_READ_FRAMEBUFFER, 1, col_disc);
        g_es.glBindFramebuffer(GL_FRAMEBUFFER, 0);
        g_es.bound_fbo = 0;
    }

    const GLenum def_disc[2] = { GL_DEPTH, GL_STENCIL };
    g_es.glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, def_disc);
    g_es.eglSwapBuffers(g_es.dpy, g_es.surf);
    /* Rotate to next idle VBO/IBO ring for the next frame -> 100% zero GPU sync stalls! */
    es32_rotate_ring();
}

static void es32_read_pixels(int x, int y, int w, int h, uint32_t format, uint32_t type, void *pixels) {
    if (!g_es.inited) return;
    g_es.glReadPixels(x, y, w, h, (GLenum)format, (GLenum)type, pixels);
}

static void es32_trim_memory(Hm2MemPressureLevel level) {
    if (!g_es.inited) return;
    if (level == HM2_MEM_CRITICAL && g_es.render_scale > 0.75f) {
        es32_set_render_scale(0.75f);
    }
}

static const char *es32_get_renderer_str(void) {
    return g_es.renderer_str[0] ? g_es.renderer_str : "OpenGL ES 3.2 (ARM Mali)";
}

static const Hm2GpuBackend k_gles32_backend = {
    "OpenGL ES 3.2 (Mali-G57)",
    HM2_RENDER_GLES32,
    es32_init,
    es32_shutdown,
    es32_resize,
    NULL,
    NULL,
    es32_set_render_scale,
    es32_clear,
    es32_create_tex,
    es32_delete_tex,
    es32_upload_tex,
    es32_upload_tex_sub,
    es32_set_tex_params,
    es32_draw,
    es32_present,
    es32_read_pixels,
    es32_trim_memory,
    es32_get_renderer_str
};

const Hm2GpuBackend *hm2_gpu_backend_gles32(void) {
    return &k_gles32_backend;
}
