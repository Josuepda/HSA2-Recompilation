/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_gl1_webgl2.c — OpenGL 1.x Fixed-Function Pipeline Translator over WebGL 2.0
 */
#ifdef __EMSCRIPTEN__

#include "hm2/hm2_gl1_webgl2.h"
#include "hm2/hm2_gfx.h"
#include <GLES3/gl3.h>
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern EMSCRIPTEN_WEBGL_CONTEXT_HANDLE hm2_webgl2_ensure_context(const char *canvas_selector, int width, int height);

/* ---- OpenGL 1.x Constants ---- */
#define GL1_POINTS         0x0000u
#define GL1_LINES          0x0001u
#define GL1_LINE_LOOP      0x0002u
#define GL1_LINE_STRIP     0x0003u
#define GL1_TRIANGLES      0x0004u
#define GL1_TRIANGLE_STRIP 0x0005u
#define GL1_TRIANGLE_FAN   0x0006u
#define GL1_QUADS          0x0007u

#define GL1_MODELVIEW      0x1700u
#define GL1_PROJECTION     0x1701u
#define GL1_TEXTURE        0x1702u

#define GL1_ALPHA_TEST     0x0BC0u
#define GL1_LIGHTING       0x0B50u
#define GL1_FOG            0x0B60u
#define GL1_COLOR_MATERIAL 0x0B57u
#define GL1_TEXTURE_2D     0x0DE1u
#define GL1_BLEND          0x0BE2u
#define GL1_DEPTH_TEST     0x0B71u
#define GL1_CULL_FACE      0x0B44u
#define GL1_SCISSOR_TEST   0x0C11u

#define GL1_VERTEX_ARRAY        0x8074u
#define GL1_NORMAL_ARRAY        0x8075u
#define GL1_COLOR_ARRAY         0x8076u
#define GL1_TEXTURE_COORD_ARRAY 0x8078u

#define GL1_FRONT          0x0404u
#define GL1_BACK           0x0405u
#define GL1_FRONT_AND_BACK 0x0408u
#define GL1_FRONT_LEFT     0x0400u
#define GL1_LINE           0x1B01u
#define GL1_FILL           0x1B02u

#define GL1_BGR_EXT        0x80E0u
#define GL1_BGRA_EXT       0x80E1u
#define GL1_UNSIGNED_SHORT_4_4_4_4 0x8033u
#define GL1_UNSIGNED_SHORT_5_5_5_1 0x8034u
#define GL1_UNSIGNED_SHORT_5_6_5   0x8363u

#define GL1_COMPRESSED_RGB_S3TC_DXT1_EXT  0x83F0u
#define GL1_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1u
#define GL1_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83F2u
#define GL1_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3u

#define GL1_FOG_MODE       0x0B65u
#define GL1_FOG_DENSITY    0x0B62u
#define GL1_FOG_START      0x0B63u
#define GL1_FOG_END        0x0B64u
#define GL1_FOG_COLOR      0x0B66u
#define GL1_EXP            0x0800u
#define GL1_EXP2           0x0801u
#define GL1_LINEAR         0x2601u

#define GL1_TEXTURE_ENV_MODE 0x2200u
#define GL1_MODULATE       0x2100u
#define GL1_REPLACE        0x1E01u
#define GL1_ADD            0x0104u

#define GL1_MAX_VERTS      32768
#define GL1_MAX_INDICES    65536

typedef struct Gl1Vert {
    float px, py, pz;
    float nx, ny, nz;
    float u, v;
    float r, g, b, a;
} Gl1Vert;

typedef struct Gl1ClientPtr {
    bool        enabled;
    int32_t     size;
    uint32_t    type;
    int32_t     stride;
    const void *ptr;
} Gl1ClientPtr;

typedef struct Gl1ProgLocs {
    GLuint prog;
    GLint  u_mvp;
    GLint  u_mv;
    GLint  u_nrm_mat;
    GLint  u_tex_mat;
    GLint  u_use_tex;
    GLint  u_tex_env;
    GLint  u_alpha_test;
    GLint  u_alpha_func;
    GLint  u_alpha_ref;
    GLint  u_fog_enabled;
    GLint  u_fog_mode;
    GLint  u_fog_start;
    GLint  u_fog_end;
    GLint  u_fog_density;
    GLint  u_fog_color;
    GLint  u_lighting;
    GLint  u_ambient;
    GLint  u_mat_amb;
    GLint  u_mat_dif;
    GLint  u_mat_spec;
    GLint  u_mat_emi;
    GLint  u_color_mat;
    GLint  u_light_pos;
    GLint  u_light_dif;
    GLint  u_light_amb;
    GLint  u_light_spec;
    GLint  u_light_att;
    GLint  u_light_spot;
    GLint  u_tex;
} Gl1ProgLocs;

static struct {
    bool          initialized;
    int           fb_w, fb_h;
    Hm2AspectMode aspect_mode;
    bool          has_s3tc;

    Gl1ProgLocs   progs[2]; /* 0 = Unlit Fast Shader, 1 = Lit Shader */
    int8_t        active_prog;
    GLuint        vao;
    GLuint        vbo;
    GLuint        ibo;       /* Static pre-computed quad index buffer */
    GLuint        dyn_ibo;   /* Streaming dynamic index buffer for indexed glDrawElements */
    GLuint        bound_ibo;
    uint32_t      vbo_cursor;
    uint32_t      ibo_cursor;
    bool          vao_bound;
    GLuint        white_tex;
    GLuint        drawpixels_tex;
    GLuint        bound_tex2d;
    GLuint        last_gen_tex;
    uint32_t      live_tex_count;
    int32_t       last_mip_level;
    uint8_t      *tex_scratch;
    size_t        tex_scratch_cap;

    /* Phase O1 zero-overhead micro-profiler counters */
    bool          prof_timing;
    uint64_t      prof_draws;
    uint64_t      prof_verts;
    double        prof_gl_ms;

    /* GL hardware state shadow cache (avoids redundant WASM->JS WebGL2 calls!) */
    int8_t        cap_blend;
    int8_t        cap_depth;
    int8_t        cap_cull;
    int8_t        cap_scissor;
    uint32_t      blend_src;
    uint32_t      blend_dst;
    uint32_t      blend_eq;
    uint32_t      depth_func;
    int8_t        depth_mask;
    uint32_t      cull_mode;

    /* Per-program dirty bitmasks (bit 0 = unlit, bit 1 = lit) for WASM->WebGL2 uniform caching */
    uint8_t       dirty_mvp_mask;
    uint8_t       dirty_texm_mask;
    uint8_t       dirty_state_mask;
    uint8_t       dirty_fog_mask;
    bool          dirty_mat;
    bool          dirty_lights;
    GLuint        last_synced_tex;

    /* Matrix state */
    uint32_t      matrix_mode;
    float         mv[16];
    float         proj[16];
    float         texm[16];

    /* Pipeline state */
    bool          tex2d_enabled;
    bool          alpha_test;
    uint32_t      alpha_func;
    float         alpha_ref;
    int32_t       tex_env_mode;
    bool          fog_enabled;
    int32_t       fog_mode;
    float         fog_start, fog_end, fog_density;
    float         fog_color[4];
    bool          lighting;
    bool          color_material;
    uint32_t      color_mat_mode;
    bool          wireframe;
    float         ambient[4];
    float         mat_amb[4];
    float         mat_dif[4];
    float         mat_spec[4]; /* rgb = specular, a = shininess */
    float         mat_emi[4];
    float         light_pos[8][4];  /* eye-space position/direction (transformed by MV at glLightfv time) */
    float         light_dif[8][4];
    float         light_amb[8][4];
    float         light_spec[8][4];
    float         light_att[8][4];  /* (const, linear, quad, enabled) */
    float         light_spot[8][4]; /* (dir.xyz in eye space, cosCutoff or -2.0 if disabled) */
    float         light_spot_exp[8];
    bool          light_on[8];
    uint32_t      draw_buf;
    bool          front_dirty;
    int32_t       raster_x, raster_y;

    /* Immediate mode & deferred batching */
    bool          in_begin;
    bool          batch_pending;
    uint32_t      begin_mode;
    uint32_t      batch_mode;
    float         cur_uv[2];
    float         cur_col[4];
    float         cur_nrm[3];
    uint32_t      imm_count;
    Gl1Vert      *imm_verts;
    uint32_t     *tmp_indices;

    /* Client arrays & arena bounds safety */
    const uint8_t *arena_base;
    size_t         arena_size;
    Gl1ClientPtr  va_pos;
    Gl1ClientPtr  va_nrm;
    Gl1ClientPtr  va_col;
    Gl1ClientPtr  va_uv;
} g_gl1;

static void flush_imm_batch(void);
#define FLUSH_IMM() do { if (__builtin_expect(g_gl1.batch_pending, 0)) flush_imm_batch(); } while (0)

/* Fast Unlit Vertex Shader (menus, HUD, fonts, sky, particles, lightmaps — 0 lighting uniforms/loops!) */
static const char g_gl1_vs_unlit[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "layout(location = 0) in vec3 aPos;\n"
    "layout(location = 2) in vec2 aUv;\n"
    "layout(location = 3) in vec4 aCol;\n"
    "uniform mat4 uMvp;\n"
    "uniform mat4 uMv;\n"
    "uniform mat4 uTexMat;\n"
    "out vec2 vUv;\n"
    "out vec4 vCol;\n"
    "out float vEyeZ;\n"
    "void main() {\n"
    "    vEyeZ = abs((uMv * vec4(aPos, 1.0)).z);\n"
    "    gl_Position = uMvp * vec4(aPos, 1.0);\n"
    "    vUv = (uTexMat * vec4(aUv, 0.0, 1.0)).xy;\n"
    "    vCol = aCol;\n"
    "}\n";

static const char g_gl1_vs[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "layout(location = 0) in vec3 aPos;\n"
    "layout(location = 1) in vec3 aNrm;\n"
    "layout(location = 2) in vec2 aUv;\n"
    "layout(location = 3) in vec4 aCol;\n"
    "uniform mat4 uMvp;\n"
    "uniform mat4 uMv;\n"
    "uniform mat3 uNrmMat;\n"
    "uniform mat4 uTexMat;\n"
    "uniform int  uLighting;\n"
    "uniform int  uColorMat;\n" /* 0=off, 1=AMBIENT_AND_DIFFUSE, 2=DIFFUSE, 3=AMBIENT, 4=EMISSION, 5=SPECULAR */
    "uniform vec4 uAmbient;\n"
    "uniform vec4 uMatAmb;\n"
    "uniform vec4 uMatDif;\n"
    "uniform vec4 uMatSpec;\n"
    "uniform vec4 uMatEmi;\n"
    "uniform vec4 uLightPos[8];\n"
    "uniform vec4 uLightDif[8];\n"
    "uniform vec4 uLightAmb[8];\n"
    "uniform vec4 uLightSpec[8];\n"
    "uniform vec4 uLightAtt[8];\n"
    "uniform vec4 uLightSpot[8];\n" /* xyz=spotDir, w=cosCutoff (<-1.5 means omni/no spot) */
    "out vec2 vUv;\n"
    "out vec4 vCol;\n"
    "out float vEyeZ;\n"
    "void main() {\n"
    "    vec4 eyePos = uMv * vec4(aPos, 1.0);\n"
    "    vEyeZ = abs(eyePos.z);\n"
    "    gl_Position = uMvp * vec4(aPos, 1.0);\n"
    "    vUv = (uTexMat * vec4(aUv, 0.0, 1.0)).xy;\n"
    "    if (uLighting != 0) {\n"
    "        vec3 n = uNrmMat * aNrm;\n"
    "        float nlen = length(n);\n"
    "        n = (nlen > 0.0001) ? (n / nlen) : vec3(0.0, 0.0, 1.0);\n"
    "        vec3 mAmb  = (uColorMat == 1 || uColorMat == 3) ? aCol.rgb : uMatAmb.rgb;\n"
    "        vec4 mDif  = (uColorMat == 1 || uColorMat == 2) ? aCol     : uMatDif;\n"
    "        vec3 mEmi  = (uColorMat == 4)                   ? aCol.rgb : uMatEmi.rgb;\n"
    "        vec3 mSpec = (uColorMat == 5)                   ? aCol.rgb : uMatSpec.rgb;\n"
    "        float shin = uMatSpec.a;\n"
    "        vec3 V = vec3(0.0, 0.0, 1.0);\n"
    "        vec3 lit = mEmi + uAmbient.rgb * mAmb;\n"
    "        for (int i = 0; i < 8; ++i) {\n"
    "            if (uLightAtt[i].w < 0.5) continue;\n"
    "            vec3 L;\n"
    "            float att = 1.0;\n"
    "            if (abs(uLightPos[i].w) > 0.0001) {\n"
    "                vec3 diff = uLightPos[i].xyz - eyePos.xyz;\n"
    "                float dist = length(diff);\n"
    "                L = (dist > 0.0001) ? (diff / dist) : vec3(0.0, 1.0, 0.0);\n"
    "                float denom = uLightAtt[i].x + uLightAtt[i].y * dist + uLightAtt[i].z * dist * dist;\n"
    "                att = 1.0 / max(denom, 0.0001);\n"
    "                if (uLightSpot[i].w > -1.5) {\n"
    "                    float spotCos = dot(-L, uLightSpot[i].xyz);\n"
    "                    if (spotCos < uLightSpot[i].w) att = 0.0;\n"
    "                    else att *= pow(max(spotCos, 0.0), max(uLightSpec[i].a, 0.0));\n"
    "                }\n"
    "            } else {\n"
    "                float llen = length(uLightPos[i].xyz);\n"
    "                L = (llen > 0.0001) ? (uLightPos[i].xyz / llen) : vec3(0.0, 0.0, 1.0);\n"
    "            }\n"
    "            float ndl = max(dot(n, L), 0.0);\n"
    "            vec3 contrib = uLightAmb[i].rgb * mAmb + uLightDif[i].rgb * mDif.rgb * ndl;\n"
    "            if (ndl > 0.0 && shin > 0.0 && (mSpec.r + mSpec.g + mSpec.b) > 0.001) {\n"
    "                vec3 H = normalize(L + V);\n"
    "                float ndh = max(dot(n, H), 0.0);\n"
    "                contrib += uLightSpec[i].rgb * mSpec * pow(ndh, shin);\n"
    "            }\n"
    "            lit += att * contrib;\n"
    "        }\n"
    "        vCol = vec4(clamp(lit, 0.0, 1.0), mDif.a);\n"
    "    } else {\n"
    "        vCol = aCol;\n"
    "    }\n"
    "}\n";

static const char g_gl1_fs[] =
    "#version 300 es\n"
    "precision mediump float;\n"
    "in vec2 vUv;\n"
    "in vec4 vCol;\n"
    "in float vEyeZ;\n"
    "uniform sampler2D uTex;\n"
    "uniform int   uUseTex;\n"
    "uniform int   uTexEnv;\n"
    "uniform int   uAlphaTest;\n"
    "uniform int   uAlphaFunc;\n"
    "uniform float uAlphaRef;\n"
    "uniform int   uFogEnabled;\n"
    "uniform int   uFogMode;\n"
    "uniform float uFogStart;\n"
    "uniform float uFogEnd;\n"
    "uniform float uFogDensity;\n"
    "uniform vec4  uFogColor;\n"
    "out vec4 outColor;\n"
    "void main() {\n"
    "    vec4 texCol = (uUseTex != 0) ? texture(uTex, vUv) : vec4(1.0);\n"
    "    vec4 col;\n"
    "    if (uUseTex != 0 && uTexEnv == 1) col = vec4(texCol.rgb, texCol.a);\n"
    "    else if (uUseTex != 0 && uTexEnv == 2) col = vec4(clamp(texCol.rgb + vCol.rgb, 0.0, 1.0), texCol.a * vCol.a);\n"
    "    else if (uUseTex != 0 && uTexEnv == 3) col = vec4(mix(vCol.rgb, texCol.rgb, texCol.a), vCol.a);\n"
    "    else col = texCol * vCol;\n"
    "    if (uAlphaTest != 0) {\n"
    "        bool pass = true;\n"
    "        if (uAlphaFunc == 0x0204) pass = (col.a > uAlphaRef);\n"
    "        else if (uAlphaFunc == 0x0206) pass = (col.a >= uAlphaRef);\n"
    "        else if (uAlphaFunc == 0x0201) pass = (col.a < uAlphaRef);\n"
    "        else if (uAlphaFunc == 0x0203) pass = (col.a <= uAlphaRef);\n"
    "        else if (uAlphaFunc == 0x0205) pass = (col.a != uAlphaRef);\n"
    "        else if (uAlphaFunc == 0x0202) pass = (col.a == uAlphaRef);\n"
    "        else if (uAlphaFunc == 0x0200) pass = false;\n"
    "        if (!pass) discard;\n"
    "    }\n"
    "    if (uFogEnabled != 0) {\n"
    "        float f = 1.0;\n"
    "        if (uFogMode == 0x2601) {\n"
    "            f = clamp((uFogEnd - vEyeZ) / max(uFogEnd - uFogStart, 0.0001), 0.0, 1.0);\n"
    "        } else if (uFogMode == 0x0800) {\n"
    "            f = clamp(exp(-uFogDensity * vEyeZ), 0.0, 1.0);\n"
    "        } else {\n"
    "            float d = uFogDensity * vEyeZ;\n"
    "            f = clamp(exp(-d * d), 0.0, 1.0);\n"
    "        }\n"
    "        col.rgb = mix(uFogColor.rgb, col.rgb, f);\n"
    "    }\n"
    "    outColor = col;\n"
    "}\n";

static void mat4_ident(float m[16]) {
    memset(m, 0, sizeof(float) * 16);
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void mat4_mul(const float a[16], const float b[16], float out[16]) {
    float r[16];
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            r[col * 4 + row] =
                a[0 * 4 + row] * b[col * 4 + 0] +
                a[1 * 4 + row] * b[col * 4 + 1] +
                a[2 * 4 + row] * b[col * 4 + 2] +
                a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
    memcpy(out, r, sizeof(r));
}

static float compute_target_aspect(void) {
    float fb_aspect = (float)g_gl1.fb_w / (float)(g_gl1.fb_h > 0 ? g_gl1.fb_h : 1);
    switch (g_gl1.aspect_mode) {
        case HM2_ASPECT_16_9:       return 16.0f / 9.0f;
        case HM2_ASPECT_21_9:       return 21.0f / 9.0f;
        case HM2_ASPECT_4_3_PILLAR: return 4.0f / 3.0f;
        case HM2_ASPECT_STRETCH:    return 4.0f / 3.0f;
        default:                    return fb_aspect;
    }
}

static GLuint compile_es3_shader(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = {0};
        glGetShaderInfoLog(s, sizeof(log) - 1, NULL, log);
        fprintf(stderr, "[HM2 GL1] Shader compile error: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static int encode_color_mat_mode(void) {
    if (!g_gl1.color_material) return 0;
    if (g_gl1.color_mat_mode == 0x1201u /* GL_DIFFUSE */)  return 2;
    if (g_gl1.color_mat_mode == 0x1200u /* GL_AMBIENT */)  return 3;
    if (g_gl1.color_mat_mode == 0x1600u /* GL_EMISSION */) return 4;
    if (g_gl1.color_mat_mode == 0x1202u /* GL_SPECULAR */) return 5;
    return 1; /* GL_AMBIENT_AND_DIFFUSE */
}

static void compute_normal_mat3(const float mv[16], float out3[9]) {
    float a00 = mv[0], a01 = mv[1], a02 = mv[2];
    float a10 = mv[4], a11 = mv[5], a12 = mv[6];
    float a20 = mv[8], a21 = mv[9], a22 = mv[10];
    float c00 = a11 * a22 - a12 * a21;
    float c01 = -(a10 * a22 - a12 * a20);
    float c02 = a10 * a21 - a11 * a20;
    float det = a00 * c00 + a01 * c01 + a02 * c02;
    if (fabsf(det) > 1e-6f) {
        float inv = 1.0f / det;
        out3[0] = c00 * inv;
        out3[1] = c01 * inv;
        out3[2] = c02 * inv;
        out3[3] = -(a01 * a22 - a02 * a21) * inv;
        out3[4] =  (a00 * a22 - a02 * a20) * inv;
        out3[5] = -(a00 * a21 - a01 * a20) * inv;
        out3[6] =  (a01 * a12 - a02 * a11) * inv;
        out3[7] = -(a00 * a12 - a02 * a10) * inv;
        out3[8] =  (a00 * a11 - a01 * a10) * inv;
    } else {
        out3[0] = a00; out3[1] = a01; out3[2] = a02;
        out3[3] = a10; out3[4] = a11; out3[5] = a12;
        out3[6] = a20; out3[7] = a21; out3[8] = a22;
    }
}

static bool link_gl1_program(Gl1ProgLocs *dst, const char *vs_src, const char *fs_src, bool is_lit) {
    memset(dst, 0, sizeof(*dst));
    GLuint vs = compile_es3_shader(GL_VERTEX_SHADER, vs_src);
    GLuint fs = compile_es3_shader(GL_FRAGMENT_SHADER, fs_src);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[1024] = {0};
        glGetProgramInfoLog(p, sizeof(log) - 1, NULL, log);
        fprintf(stderr, "[HM2 GL1] Program link error: %s\n", log);
        glDeleteProgram(p);
        return false;
    }
    dst->prog          = p;
    dst->u_mvp         = glGetUniformLocation(p, "uMvp");
    dst->u_mv          = glGetUniformLocation(p, "uMv");
    dst->u_tex_mat     = glGetUniformLocation(p, "uTexMat");
    dst->u_use_tex     = glGetUniformLocation(p, "uUseTex");
    dst->u_tex_env     = glGetUniformLocation(p, "uTexEnv");
    dst->u_alpha_test  = glGetUniformLocation(p, "uAlphaTest");
    dst->u_alpha_func  = glGetUniformLocation(p, "uAlphaFunc");
    dst->u_alpha_ref   = glGetUniformLocation(p, "uAlphaRef");
    dst->u_fog_enabled = glGetUniformLocation(p, "uFogEnabled");
    dst->u_fog_mode    = glGetUniformLocation(p, "uFogMode");
    dst->u_fog_start   = glGetUniformLocation(p, "uFogStart");
    dst->u_fog_end     = glGetUniformLocation(p, "uFogEnd");
    dst->u_fog_density = glGetUniformLocation(p, "uFogDensity");
    dst->u_fog_color   = glGetUniformLocation(p, "uFogColor");
    dst->u_tex         = glGetUniformLocation(p, "uTex");
    if (is_lit) {
        dst->u_nrm_mat    = glGetUniformLocation(p, "uNrmMat");
        dst->u_lighting   = glGetUniformLocation(p, "uLighting");
        dst->u_color_mat  = glGetUniformLocation(p, "uColorMat");
        dst->u_ambient    = glGetUniformLocation(p, "uAmbient");
        dst->u_mat_amb    = glGetUniformLocation(p, "uMatAmb");
        dst->u_mat_dif    = glGetUniformLocation(p, "uMatDif");
        dst->u_mat_spec   = glGetUniformLocation(p, "uMatSpec");
        dst->u_mat_emi    = glGetUniformLocation(p, "uMatEmi");
        dst->u_light_pos  = glGetUniformLocation(p, "uLightPos");
        dst->u_light_dif  = glGetUniformLocation(p, "uLightDif");
        dst->u_light_amb  = glGetUniformLocation(p, "uLightAmb");
        dst->u_light_spec = glGetUniformLocation(p, "uLightSpec");
        dst->u_light_att  = glGetUniformLocation(p, "uLightAtt");
        dst->u_light_spot = glGetUniformLocation(p, "uLightSpot");
    } else {
        dst->u_nrm_mat = dst->u_lighting = dst->u_color_mat = -1;
        dst->u_ambient = dst->u_mat_amb = dst->u_mat_dif = dst->u_mat_spec = dst->u_mat_emi = -1;
        dst->u_light_pos = dst->u_light_dif = dst->u_light_amb = dst->u_light_spec = dst->u_light_att = dst->u_light_spot = -1;
    }
    glUseProgram(p);
    glUniform1i(dst->u_tex, 0);
    return true;
}

static void sync_shader_uniforms(void) {
    const int8_t pi = g_gl1.lighting ? 1 : 0;
    const uint8_t bit = (uint8_t)(1u << pi);
    const Gl1ProgLocs *pr = &g_gl1.progs[pi];

    if (g_gl1.active_prog != pi) {
        glUseProgram(pr->prog);
        if (g_gl1.active_prog < 0) {
            glActiveTexture(GL_TEXTURE0);
        }
        g_gl1.active_prog = pi;
    }
    if (g_gl1.dirty_mvp_mask & bit) {
        float mvp[16];
        mat4_mul(g_gl1.proj, g_gl1.mv, mvp);
        glUniformMatrix4fv(pr->u_mvp, 1, GL_FALSE, mvp);
        glUniformMatrix4fv(pr->u_mv,  1, GL_FALSE, g_gl1.mv);
        if (pi == 1 && pr->u_nrm_mat >= 0) {
            float nmat[9];
            compute_normal_mat3(g_gl1.mv, nmat);
            glUniformMatrix3fv(pr->u_nrm_mat, 1, GL_FALSE, nmat);
        }
        g_gl1.dirty_mvp_mask &= (uint8_t)~bit;
    }
    if (g_gl1.dirty_texm_mask & bit) {
        glUniformMatrix4fv(pr->u_tex_mat, 1, GL_FALSE, g_gl1.texm);
        g_gl1.dirty_texm_mask &= (uint8_t)~bit;
    }
    if (g_gl1.dirty_state_mask & bit) {
        glUniform1i(pr->u_use_tex, (g_gl1.tex2d_enabled && !g_gl1.wireframe) ? 1 : 0);
        int env = 0;
        if (g_gl1.tex_env_mode == (int32_t)GL1_REPLACE) env = 1;
        else if (g_gl1.tex_env_mode == (int32_t)GL1_ADD) env = 2;
        else if (g_gl1.tex_env_mode == 0x2101 /* GL_DECAL */) env = 3;
        glUniform1i(pr->u_tex_env,    env);
        glUniform1i(pr->u_alpha_test, g_gl1.alpha_test ? 1 : 0);
        glUniform1i(pr->u_alpha_func, (GLint)g_gl1.alpha_func);
        glUniform1f(pr->u_alpha_ref,  g_gl1.alpha_ref);
        if (pi == 1) {
            glUniform1i(pr->u_lighting,  1);
            glUniform1i(pr->u_color_mat, encode_color_mat_mode());
        }
        g_gl1.dirty_state_mask &= (uint8_t)~bit;
    }
    if (g_gl1.dirty_fog_mask & bit) {
        glUniform1i(pr->u_fog_enabled, g_gl1.fog_enabled ? 1 : 0);
        glUniform1i(pr->u_fog_mode,    g_gl1.fog_mode);
        glUniform1f(pr->u_fog_start,   g_gl1.fog_start);
        glUniform1f(pr->u_fog_end,     g_gl1.fog_end);
        glUniform1f(pr->u_fog_density, g_gl1.fog_density);
        glUniform4fv(pr->u_fog_color,  1, g_gl1.fog_color);
        g_gl1.dirty_fog_mask &= (uint8_t)~bit;
    }
    if (pi == 1) {
        if (g_gl1.dirty_mat) {
            glUniform4fv(pr->u_ambient,  1, g_gl1.ambient);
            glUniform4fv(pr->u_mat_amb,  1, g_gl1.mat_amb);
            glUniform4fv(pr->u_mat_dif,  1, g_gl1.mat_dif);
            glUniform4fv(pr->u_mat_spec, 1, g_gl1.mat_spec);
            glUniform4fv(pr->u_mat_emi,  1, g_gl1.mat_emi);
            g_gl1.dirty_mat = false;
        }
        if (g_gl1.dirty_lights) {
            float lpos[32], ldif[32], lamb[32], lspec[32], latt[32], lspot[32];
            for (int i = 0; i < 8; ++i) {
                memcpy(&lpos[i * 4],  g_gl1.light_pos[i],  16);
                memcpy(&ldif[i * 4],  g_gl1.light_dif[i],  16);
                memcpy(&lamb[i * 4],  g_gl1.light_amb[i],  16);
                memcpy(&lspec[i * 4], g_gl1.light_spec[i], 16);
                lspec[i * 4 + 3] = g_gl1.light_spot_exp[i];
                latt[i * 4 + 0] = g_gl1.light_att[i][0];
                latt[i * 4 + 1] = g_gl1.light_att[i][1];
                latt[i * 4 + 2] = g_gl1.light_att[i][2];
                latt[i * 4 + 3] = g_gl1.light_on[i] ? 1.0f : 0.0f;
                memcpy(&lspot[i * 4], g_gl1.light_spot[i], 16);
            }
            glUniform4fv(pr->u_light_pos,  8, lpos);
            glUniform4fv(pr->u_light_dif,  8, ldif);
            glUniform4fv(pr->u_light_amb,  8, lamb);
            glUniform4fv(pr->u_light_spec, 8, lspec);
            glUniform4fv(pr->u_light_att,  8, latt);
            glUniform4fv(pr->u_light_spot, 8, lspot);
            g_gl1.dirty_lights = false;
        }
    }

    GLuint target_tex = g_gl1.bound_tex2d ? g_gl1.bound_tex2d : g_gl1.white_tex;
    if (target_tex != g_gl1.last_synced_tex) {
        glBindTexture(GL_TEXTURE_2D, target_tex);
        g_gl1.last_synced_tex = target_tex;
    }
}

bool hm2_gl1_init(int fb_w, int fb_h) {
    if (g_gl1.initialized) return true;
    memset(&g_gl1, 0, sizeof(g_gl1));
    g_gl1.fb_w = (fb_w > 0) ? fb_w : 1920;
    g_gl1.fb_h = (fb_h > 0) ? fb_h : 1080;

    if (hm2_webgl2_ensure_context("#canvas", g_gl1.fb_w, g_gl1.fb_h) <= 0) {
        return false;
    }

    const char *exts = (const char *)glGetString(GL_EXTENSIONS);
    g_gl1.has_s3tc = (exts && strstr(exts, "compressed_texture_s3tc") != NULL);

    if (!link_gl1_program(&g_gl1.progs[0], g_gl1_vs_unlit, g_gl1_fs, false)) return false;
    if (!link_gl1_program(&g_gl1.progs[1], g_gl1_vs,       g_gl1_fs, true))  return false;
    g_gl1.active_prog = -1;

    g_gl1.imm_verts   = (Gl1Vert *)malloc(sizeof(Gl1Vert) * GL1_MAX_VERTS);
    g_gl1.tmp_indices = (uint32_t *)malloc(sizeof(uint32_t) * GL1_MAX_INDICES);
    /* Pre-compute static quad index buffer ONCE so GL1_QUADS never stalls or calls glBufferSubData on IBO! */
    uint32_t max_quads = GL1_MAX_VERTS / 4u;
    for (uint32_t q = 0; q < max_quads; ++q) {
        uint32_t b = q * 4u;
        uint32_t o = q * 6u;
        g_gl1.tmp_indices[o + 0] = b + 0u;
        g_gl1.tmp_indices[o + 1] = b + 1u;
        g_gl1.tmp_indices[o + 2] = b + 2u;
        g_gl1.tmp_indices[o + 3] = b + 0u;
        g_gl1.tmp_indices[o + 4] = b + 2u;
        g_gl1.tmp_indices[o + 5] = b + 3u;
    }

    glGenVertexArrays(1, &g_gl1.vao);
    glBindVertexArray(g_gl1.vao);
    glGenBuffers(1, &g_gl1.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, g_gl1.vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(Gl1Vert) * GL1_MAX_VERTS), NULL, GL_STREAM_DRAW);
    glGenBuffers(1, &g_gl1.ibo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_gl1.ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof(uint32_t) * max_quads * 6u), g_gl1.tmp_indices, GL_STATIC_DRAW);
    glGenBuffers(1, &g_gl1.dyn_ibo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_gl1.dyn_ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof(uint32_t) * GL1_MAX_INDICES), NULL, GL_STREAM_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_gl1.ibo);
    g_gl1.bound_ibo = g_gl1.ibo;

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Gl1Vert), (const void *)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Gl1Vert), (const void *)(3 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(Gl1Vert), (const void *)(6 * sizeof(float)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, sizeof(Gl1Vert), (const void *)(8 * sizeof(float)));
    g_gl1.vao_bound  = true;
    g_gl1.vbo_cursor = 0;
    g_gl1.ibo_cursor = 0;

    uint8_t white_px[16];
    memset(white_px, 255, sizeof(white_px));
    glGenTextures(1, &g_gl1.white_tex);
    glBindTexture(GL_TEXTURE_2D, g_gl1.white_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, white_px);

    glGenTextures(1, &g_gl1.drawpixels_tex);

    hm2_gl1_reset_state_shadow();
    g_gl1.initialized = true;
    return true;
}

void hm2_gl1_shutdown(void) {
    if (!g_gl1.initialized) return;
    if (g_gl1.drawpixels_tex) glDeleteTextures(1, &g_gl1.drawpixels_tex);
    if (g_gl1.white_tex) glDeleteTextures(1, &g_gl1.white_tex);
    if (g_gl1.dyn_ibo) glDeleteBuffers(1, &g_gl1.dyn_ibo);
    if (g_gl1.ibo) glDeleteBuffers(1, &g_gl1.ibo);
    if (g_gl1.vbo) glDeleteBuffers(1, &g_gl1.vbo);
    if (g_gl1.vao) glDeleteVertexArrays(1, &g_gl1.vao);
    if (g_gl1.progs[0].prog) glDeleteProgram(g_gl1.progs[0].prog);
    if (g_gl1.progs[1].prog) glDeleteProgram(g_gl1.progs[1].prog);
    free(g_gl1.imm_verts);
    free(g_gl1.tmp_indices);
    free(g_gl1.tex_scratch);
    memset(&g_gl1, 0, sizeof(g_gl1));
}

#ifdef __EMSCRIPTEN_PTHREADS__
EM_JS(void, hm2_js_worker_resize_offscreen, (int w, int h), {
    var oc = Module.hm2Offscreen;
    if (oc && w > 0 && h > 0 && (oc.width !== w || oc.height !== h)) {
        oc.width = w;
        oc.height = h;
    }
    if (w > 0 && h > 0) {
        self.postMessage({ cmd: 'hm2_resize', w: w, h: h });
    }
});
#endif

void hm2_gl1_resize(int fb_w, int fb_h) {
    g_gl1.fb_w = (fb_w > 0) ? fb_w : 1;
    g_gl1.fb_h = (fb_h > 0) ? fb_h : 1;
#ifdef __EMSCRIPTEN_PTHREADS__
    hm2_js_worker_resize_offscreen(g_gl1.fb_w, g_gl1.fb_h);
#else
    emscripten_set_canvas_element_size("#canvas", g_gl1.fb_w, g_gl1.fb_h);
#endif
}

void hm2_gl1_set_arena_bounds(const uint8_t *arena_base, size_t arena_size) {
    g_gl1.arena_base = arena_base;
    g_gl1.arena_size = arena_size;
}

void hm2_gl1_set_aspect(Hm2AspectMode mode, int fb_w, int fb_h) {
    g_gl1.aspect_mode = mode;
    if (fb_w > 0) g_gl1.fb_w = fb_w;
    if (fb_h > 0) g_gl1.fb_h = fb_h;
}

void hm2_gl1_reset_state_shadow(void) {
    g_gl1.matrix_mode = GL1_MODELVIEW;
    mat4_ident(g_gl1.mv);
    mat4_ident(g_gl1.proj);
    mat4_ident(g_gl1.texm);
    g_gl1.cur_col[0] = g_gl1.cur_col[1] = g_gl1.cur_col[2] = g_gl1.cur_col[3] = 1.0f;
    g_gl1.cur_nrm[0] = 0.0f; g_gl1.cur_nrm[1] = 1.0f; g_gl1.cur_nrm[2] = 0.0f;
    g_gl1.cur_uv[0]  = 0.0f; g_gl1.cur_uv[1]  = 0.0f;
    g_gl1.fog_mode   = (int32_t)GL1_LINEAR;
    g_gl1.fog_end    = 1.0f;
    g_gl1.fog_density = 1.0f;
    g_gl1.ambient[0] = g_gl1.ambient[1] = g_gl1.ambient[2] = 0.2f; g_gl1.ambient[3] = 1.0f;
    g_gl1.mat_amb[0] = g_gl1.mat_amb[1] = g_gl1.mat_amb[2] = 0.2f; g_gl1.mat_amb[3] = 1.0f;
    g_gl1.mat_dif[0] = g_gl1.mat_dif[1] = g_gl1.mat_dif[2] = 0.8f; g_gl1.mat_dif[3] = 1.0f;
    g_gl1.mat_spec[0] = g_gl1.mat_spec[1] = g_gl1.mat_spec[2] = 0.0f; g_gl1.mat_spec[3] = 0.0f;
    g_gl1.mat_emi[0] = g_gl1.mat_emi[1] = g_gl1.mat_emi[2] = 0.0f; g_gl1.mat_emi[3] = 1.0f;
    g_gl1.color_material = false;
    g_gl1.color_mat_mode = 0x1602u; /* GL_AMBIENT_AND_DIFFUSE */
    for (int i = 0; i < 8; ++i) {
        g_gl1.light_on[i] = false;
        g_gl1.light_pos[i][0] = 0.0f; g_gl1.light_pos[i][1] = 0.0f; g_gl1.light_pos[i][2] = 1.0f; g_gl1.light_pos[i][3] = 0.0f;
        g_gl1.light_amb[i][0] = 0.0f; g_gl1.light_amb[i][1] = 0.0f; g_gl1.light_amb[i][2] = 0.0f; g_gl1.light_amb[i][3] = 1.0f;
        float d = (i == 0) ? 1.0f : 0.0f;
        g_gl1.light_dif[i][0] = d; g_gl1.light_dif[i][1] = d; g_gl1.light_dif[i][2] = d; g_gl1.light_dif[i][3] = 1.0f;
        g_gl1.light_spec[i][0] = d; g_gl1.light_spec[i][1] = d; g_gl1.light_spec[i][2] = d; g_gl1.light_spec[i][3] = 1.0f;
        g_gl1.light_att[i][0] = 1.0f; g_gl1.light_att[i][1] = 0.0f; g_gl1.light_att[i][2] = 0.0f; g_gl1.light_att[i][3] = 0.0f;
        g_gl1.light_spot[i][0] = 0.0f; g_gl1.light_spot[i][1] = 0.0f; g_gl1.light_spot[i][2] = -1.0f; g_gl1.light_spot[i][3] = -2.0f;
        g_gl1.light_spot_exp[i] = 0.0f;
    }
    g_gl1.active_prog = -1;
    g_gl1.batch_pending = false;
    g_gl1.imm_count = 0;
    g_gl1.dirty_mvp_mask = g_gl1.dirty_texm_mask = g_gl1.dirty_state_mask = g_gl1.dirty_fog_mask = 0x3u;
    g_gl1.dirty_mat = g_gl1.dirty_lights = true;
    g_gl1.last_synced_tex = 0xFFFFFFFFu;
    g_gl1.cap_blend = g_gl1.cap_depth = g_gl1.cap_cull = g_gl1.cap_scissor = -1;
    g_gl1.depth_mask = -1;
    g_gl1.blend_src = g_gl1.blend_dst = g_gl1.blend_eq = g_gl1.depth_func = g_gl1.cull_mode = 0xFFFFFFFFu;
    g_gl1.draw_buf   = GL1_BACK;
    g_gl1.bound_tex2d = 0;
    g_gl1.va_pos.enabled = false; g_gl1.va_pos.ptr = NULL;
    g_gl1.va_nrm.enabled = false; g_gl1.va_nrm.ptr = NULL;
    g_gl1.va_col.enabled = false; g_gl1.va_col.ptr = NULL;
    g_gl1.va_uv.enabled  = false; g_gl1.va_uv.ptr  = NULL;
}

/* ---- Textures ---- */
void hm2_gl1_gen_textures(int32_t n, uint32_t *out_ids) {
    if (n <= 0 || !out_ids) return;
    glGenTextures((GLsizei)n, (GLuint *)out_ids);
    g_gl1.live_tex_count += (uint32_t)n;
    g_gl1.last_gen_tex = (n == 1) ? out_ids[0] : 0u;
}

void hm2_gl1_delete_textures(int32_t n, const uint32_t *ids) {
    if (n <= 0 || !ids) return;
    for (int32_t i = 0; i < n; ++i) {
        if (ids[i] == g_gl1.bound_tex2d) g_gl1.bound_tex2d = 0;
        if (ids[i] == g_gl1.last_synced_tex) g_gl1.last_synced_tex = 0xFFFFFFFFu;
    }
    if (g_gl1.live_tex_count >= (uint32_t)n) g_gl1.live_tex_count -= (uint32_t)n;
    else g_gl1.live_tex_count = 0;
    g_gl1.last_gen_tex = 0;
    glDeleteTextures((GLsizei)n, (const GLuint *)ids);
}

void hm2_gl1_bind_texture(uint32_t target, uint32_t tex) {
    if (target == GL1_TEXTURE_2D) {
        if (tex != 0) g_gl1.last_gen_tex = 0;
        if (g_gl1.bound_tex2d == tex && g_gl1.last_synced_tex == (tex ? tex : g_gl1.white_tex)) return;
        FLUSH_IMM();
        g_gl1.bound_tex2d = tex;
        g_gl1.last_synced_tex = tex ? tex : 0xFFFFFFFFu;
    }
    glBindTexture((GLenum)target, (GLuint)tex);
}

static void ensure_gl1_tex_bound(void) {
    if (g_gl1.last_gen_tex != 0 && g_gl1.bound_tex2d == 0) {
        g_gl1.bound_tex2d = g_gl1.last_gen_tex;
        glBindTexture(GL_TEXTURE_2D, g_gl1.last_gen_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        g_gl1.last_gen_tex = 0;
    }
}

void hm2_gl1_tex_parameter_i(uint32_t target, uint32_t pname, int32_t param) {
    if (target == GL1_TEXTURE_2D) {
        ensure_gl1_tex_bound();
        if (g_gl1.bound_tex2d == 0) return;
    }
    if ((pname == GL_TEXTURE_WRAP_S || pname == GL_TEXTURE_WRAP_T) && param == 0x2900 /* GL_CLAMP */) {
        param = GL_CLAMP_TO_EDGE;
    }
    glTexParameteri((GLenum)target, (GLenum)pname, (GLint)param);
}

void hm2_gl1_tex_env_i(uint32_t target, uint32_t pname, int32_t param) {
    (void)target;
    if (pname == GL1_TEXTURE_ENV_MODE && g_gl1.tex_env_mode != param) {
        FLUSH_IMM();
        g_gl1.tex_env_mode = param;
        g_gl1.dirty_state_mask = 0x3u;
    }
}

void hm2_gl1_tex_env_f(uint32_t target, uint32_t pname, float param) {
    (void)target;
    if (pname == GL1_TEXTURE_ENV_MODE && g_gl1.tex_env_mode != (int32_t)param) {
        FLUSH_IMM();
        g_gl1.tex_env_mode = (int32_t)param;
        g_gl1.dirty_state_mask = 0x3u;
    }
}

void hm2_gl1_tex_gen_f(uint32_t coord, uint32_t pname, float param) {
    (void)coord; (void)pname; (void)param;
}

static uint8_t *convert_pixels_to_rgba(int w, int h, uint32_t format, uint32_t type, const void *pixels) {
    if (!pixels || w <= 0 || h <= 0) return NULL;
    size_t npix = (size_t)w * (size_t)h;
    size_t need = npix * 4u;
    if (need > g_gl1.tex_scratch_cap) {
        size_t ncap = need < 65536u ? 65536u : need;
        uint8_t *nb = (uint8_t *)realloc(g_gl1.tex_scratch, ncap);
        if (!nb) return NULL;
        g_gl1.tex_scratch = nb;
        g_gl1.tex_scratch_cap = ncap;
    }
    uint8_t *out = g_gl1.tex_scratch;
    const uint8_t *src = (const uint8_t *)pixels;

    if (type == GL_UNSIGNED_BYTE) {
        if (format == GL_RGBA) {
            memcpy(out, src, npix * 4u);
        } else if (format == GL1_BGRA_EXT) {
            for (size_t i = 0; i < npix; ++i) {
                out[i * 4 + 0] = src[i * 4 + 2];
                out[i * 4 + 1] = src[i * 4 + 1];
                out[i * 4 + 2] = src[i * 4 + 0];
                out[i * 4 + 3] = src[i * 4 + 3];
            }
        } else if (format == GL_RGB) {
            for (size_t i = 0; i < npix; ++i) {
                out[i * 4 + 0] = src[i * 3 + 0];
                out[i * 4 + 1] = src[i * 3 + 1];
                out[i * 4 + 2] = src[i * 3 + 2];
                out[i * 4 + 3] = 255;
            }
        } else if (format == GL1_BGR_EXT) {
            for (size_t i = 0; i < npix; ++i) {
                out[i * 4 + 0] = src[i * 3 + 2];
                out[i * 4 + 1] = src[i * 3 + 1];
                out[i * 4 + 2] = src[i * 3 + 0];
                out[i * 4 + 3] = 255;
            }
        } else if (format == GL_LUMINANCE) {
            for (size_t i = 0; i < npix; ++i) {
                out[i * 4 + 0] = out[i * 4 + 1] = out[i * 4 + 2] = src[i];
                out[i * 4 + 3] = 255;
            }
        } else if (format == GL_ALPHA) {
            for (size_t i = 0; i < npix; ++i) {
                out[i * 4 + 0] = out[i * 4 + 1] = out[i * 4 + 2] = 255;
                out[i * 4 + 3] = src[i];
            }
        } else {
            memcpy(out, src, npix * 4u);
        }
    } else if (type == GL1_UNSIGNED_SHORT_4_4_4_4) {
        const uint16_t *s16 = (const uint16_t *)pixels;
        for (size_t i = 0; i < npix; ++i) {
            uint16_t p = s16[i];
            out[i * 4 + 0] = (uint8_t)(((p >> 12) & 0xFu) * 17u);
            out[i * 4 + 1] = (uint8_t)(((p >>  8) & 0xFu) * 17u);
            out[i * 4 + 2] = (uint8_t)(((p >>  4) & 0xFu) * 17u);
            out[i * 4 + 3] = (uint8_t)(( p        & 0xFu) * 17u);
        }
    } else if (type == GL1_UNSIGNED_SHORT_5_6_5) {
        const uint16_t *s16 = (const uint16_t *)pixels;
        for (size_t i = 0; i < npix; ++i) {
            uint16_t p = s16[i];
            out[i * 4 + 0] = (uint8_t)(((p >> 11) & 0x1Fu) * 255u / 31u);
            out[i * 4 + 1] = (uint8_t)(((p >>  5) & 0x3Fu) * 255u / 63u);
            out[i * 4 + 2] = (uint8_t)(( p        & 0x1Fu) * 255u / 31u);
            out[i * 4 + 3] = 255;
        }
    } else if (type == GL1_UNSIGNED_SHORT_5_5_5_1) {
        const uint16_t *s16 = (const uint16_t *)pixels;
        for (size_t i = 0; i < npix; ++i) {
            uint16_t p = s16[i];
            out[i * 4 + 0] = (uint8_t)(((p >> 11) & 0x1Fu) * 255u / 31u);
            out[i * 4 + 1] = (uint8_t)(((p >>  6) & 0x1Fu) * 255u / 31u);
            out[i * 4 + 2] = (uint8_t)(((p >>  1) & 0x1Fu) * 255u / 31u);
            out[i * 4 + 3] = (p & 1u) ? 255u : 0u;
        }
    } else {
        memset(out, 255, npix * 4u);
    }
    return out;
}

void hm2_gl1_tex_image_2d(uint32_t target, int32_t level, int32_t internalformat,
                          int32_t width, int32_t height, int32_t border,
                          uint32_t format, uint32_t type, const void *pixels) {
    (void)internalformat; (void)border;
    if (target == GL1_TEXTURE_2D) ensure_gl1_tex_bound();
    const void *upload_ptr = pixels;
    if (pixels && !(type == GL_UNSIGNED_BYTE && format == GL_RGBA)) {
        upload_ptr = convert_pixels_to_rgba(width, height, format, type, pixels);
    }
    glTexImage2D((GLenum)target, level, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, upload_ptr);
    if (target == GL1_TEXTURE_2D) {
        if (level == 0) {
            g_gl1.last_mip_level = 0;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        } else if (level > g_gl1.last_mip_level) {
            g_gl1.last_mip_level = level;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, level);
        }
    }
}

void hm2_gl1_tex_sub_image_2d(uint32_t target, int32_t level, int32_t xoffset, int32_t yoffset,
                              int32_t width, int32_t height, uint32_t format, uint32_t type, const void *pixels) {
    if (!pixels) return;
    const void *upload_ptr = pixels;
    if (!(type == GL_UNSIGNED_BYTE && format == GL_RGBA)) {
        upload_ptr = convert_pixels_to_rgba(width, height, format, type, pixels);
    }
    if (upload_ptr) {
        glTexSubImage2D((GLenum)target, level, xoffset, yoffset, width, height, GL_RGBA, GL_UNSIGNED_BYTE, upload_ptr);
    }
}

static void decode_dxt_block_rgb(uint16_t c0, uint16_t c1, uint32_t lut, bool is_dxt1, uint8_t out[16][4]) {
    uint8_t r[4], g[4], b[4], a[4];
    r[0] = (uint8_t)(((c0 >> 11) & 0x1Fu) * 255u / 31u);
    g[0] = (uint8_t)(((c0 >>  5) & 0x3Fu) * 255u / 63u);
    b[0] = (uint8_t)(( c0        & 0x1Fu) * 255u / 31u);
    a[0] = 255;

    r[1] = (uint8_t)(((c1 >> 11) & 0x1Fu) * 255u / 31u);
    g[1] = (uint8_t)(((c1 >>  5) & 0x3Fu) * 255u / 63u);
    b[1] = (uint8_t)(( c1        & 0x1Fu) * 255u / 31u);
    a[1] = 255;

    if (!is_dxt1 || c0 > c1) {
        r[2] = (uint8_t)((2 * r[0] + r[1]) / 3); g[2] = (uint8_t)((2 * g[0] + g[1]) / 3); b[2] = (uint8_t)((2 * b[0] + b[1]) / 3); a[2] = 255;
        r[3] = (uint8_t)((r[0] + 2 * r[1]) / 3); g[3] = (uint8_t)((g[0] + 2 * g[1]) / 3); b[3] = (uint8_t)((b[0] + 2 * b[1]) / 3); a[3] = 255;
    } else {
        r[2] = (uint8_t)((r[0] + r[1]) / 2); g[2] = (uint8_t)((g[0] + g[1]) / 2); b[2] = (uint8_t)((b[0] + b[1]) / 2); a[2] = 255;
        r[3] = g[3] = b[3] = 0; a[3] = 0;
    }
    for (int i = 0; i < 16; ++i) {
        uint32_t idx = (lut >> (i * 2)) & 3u;
        out[i][0] = r[idx]; out[i][1] = g[idx]; out[i][2] = b[idx]; out[i][3] = a[idx];
    }
}

static uint8_t *software_decode_s3tc(uint32_t fmt, int w, int h, const uint8_t *src) {
    if (!src || w <= 0 || h <= 0) return NULL;
    uint8_t *dst = (uint8_t *)calloc((size_t)w * (size_t)h, 4u);
    if (!dst) return NULL;
    int bw = (w + 3) / 4, bh = (h + 3) / 4;
    bool is_dxt1 = (fmt == GL1_COMPRESSED_RGB_S3TC_DXT1_EXT || fmt == GL1_COMPRESSED_RGBA_S3TC_DXT1_EXT);
    int bsize = is_dxt1 ? 8 : 16;

    for (int by = 0; by < bh; ++by) {
        for (int bx = 0; bx < bw; ++bx) {
            const uint8_t *blk = src + ((size_t)by * bw + bx) * (size_t)bsize;
            const uint8_t *cblk = is_dxt1 ? blk : (blk + 8);
            uint16_t c0 = (uint16_t)(cblk[0] | (cblk[1] << 8));
            uint16_t c1 = (uint16_t)(cblk[2] | (cblk[3] << 8));
            uint32_t lut = (uint32_t)cblk[4] | ((uint32_t)cblk[5] << 8) | ((uint32_t)cblk[6] << 16) | ((uint32_t)cblk[7] << 24);
            uint8_t px[16][4];
            decode_dxt_block_rgb(c0, c1, lut, is_dxt1, px);

            if (fmt == GL1_COMPRESSED_RGBA_S3TC_DXT3_EXT) {
                for (int i = 0; i < 16; ++i) {
                    uint8_t ab = blk[i / 2];
                    uint8_t nib = (i & 1) ? (ab >> 4) : (ab & 0xFu);
                    px[i][3] = (uint8_t)(nib * 17u);
                }
            } else if (fmt == GL1_COMPRESSED_RGBA_S3TC_DXT5_EXT) {
                uint8_t a0 = blk[0], a1 = blk[1];
                uint8_t at[8];
                at[0] = a0; at[1] = a1;
                if (a0 > a1) {
                    for (int k = 1; k <= 6; ++k) at[k + 1] = (uint8_t)(((7 - k) * a0 + k * a1) / 7);
                } else {
                    for (int k = 1; k <= 4; ++k) at[k + 1] = (uint8_t)(((5 - k) * a0 + k * a1) / 5);
                    at[6] = 0; at[7] = 255;
                }
                uint64_t abits = 0;
                for (int k = 0; k < 6; ++k) abits |= ((uint64_t)blk[2 + k] << (k * 8));
                for (int i = 0; i < 16; ++i) px[i][3] = at[(abits >> (i * 3)) & 7u];
            }

            for (int py = 0; py < 4; ++py) {
                int y = by * 4 + py;
                if (y >= h) continue;
                for (int pxx = 0; pxx < 4; ++pxx) {
                    int x = bx * 4 + pxx;
                    if (x >= w) continue;
                    memcpy(dst + ((size_t)y * w + x) * 4u, px[py * 4 + pxx], 4);
                }
            }
        }
    }
    return dst;
}

void hm2_gl1_compressed_tex_image_2d(uint32_t target, int32_t level, uint32_t internalformat,
                                     int32_t width, int32_t height, int32_t border,
                                     int32_t image_size, const void *data) {
    (void)border;
    if (target == GL1_TEXTURE_2D) ensure_gl1_tex_bound();
    if (g_gl1.has_s3tc) {
        glCompressedTexImage2D((GLenum)target, level, (GLenum)internalformat, width, height, 0, image_size, data);
    } else if (data) {
        uint8_t *rgba = software_decode_s3tc(internalformat, width, height, (const uint8_t *)data);
        if (rgba) {
            glTexImage2D((GLenum)target, level, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
            free(rgba);
        }
    }
    if (target == GL1_TEXTURE_2D) {
        if (level == 0) {
            g_gl1.last_mip_level = 0;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        } else if (level > g_gl1.last_mip_level) {
            g_gl1.last_mip_level = level;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, level);
        }
    }
}

void hm2_gl1_pixel_store_i(uint32_t pname, int32_t param) {
    if (pname == GL_PACK_ALIGNMENT || pname == GL_UNPACK_ALIGNMENT) {
        glPixelStorei((GLenum)pname, (GLint)param);
    }
}

/* ---- State & Frame ---- */
void hm2_gl1_enable(uint32_t cap) {
    if (cap >= 0x4000u && cap < 0x4008u) {
        uint32_t i = cap - 0x4000u;
        if (!g_gl1.light_on[i]) { FLUSH_IMM(); g_gl1.light_on[i] = true; g_gl1.dirty_lights = true; }
        return;
    }
    switch (cap) {
        case GL1_TEXTURE_2D:     if (!g_gl1.tex2d_enabled)  { FLUSH_IMM(); g_gl1.tex2d_enabled  = true; g_gl1.dirty_state_mask = 0x3u; } break;
        case GL1_ALPHA_TEST:     if (!g_gl1.alpha_test)     { FLUSH_IMM(); g_gl1.alpha_test     = true; g_gl1.dirty_state_mask = 0x3u; } break;
        case GL1_FOG:            if (!g_gl1.fog_enabled)    { FLUSH_IMM(); g_gl1.fog_enabled    = true; g_gl1.dirty_fog_mask   = 0x3u; } break;
        case GL1_LIGHTING:       if (!g_gl1.lighting)       { FLUSH_IMM(); g_gl1.lighting       = true; g_gl1.dirty_state_mask |= 0x2u; g_gl1.dirty_lights = true; g_gl1.dirty_mvp_mask |= 0x2u; } break;
        case GL1_COLOR_MATERIAL: if (!g_gl1.color_material) { FLUSH_IMM(); g_gl1.color_material = true; g_gl1.dirty_state_mask |= 0x2u; } break;
        case GL1_BLEND:          if (g_gl1.cap_blend   != 1) { FLUSH_IMM(); g_gl1.cap_blend   = 1; glEnable(GL_BLEND); } break;
        case GL1_DEPTH_TEST:     if (g_gl1.cap_depth   != 1) { FLUSH_IMM(); g_gl1.cap_depth   = 1; glEnable(GL_DEPTH_TEST); } break;
        case GL1_CULL_FACE:      if (g_gl1.cap_cull    != 1) { FLUSH_IMM(); g_gl1.cap_cull    = 1; glEnable(GL_CULL_FACE); } break;
        case GL1_SCISSOR_TEST:   if (g_gl1.cap_scissor != 1) { FLUSH_IMM(); g_gl1.cap_scissor = 1; glEnable(GL_SCISSOR_TEST); } break;
        default: break;
    }
}

void hm2_gl1_disable(uint32_t cap) {
    if (cap >= 0x4000u && cap < 0x4008u) {
        uint32_t i = cap - 0x4000u;
        if (g_gl1.light_on[i]) { FLUSH_IMM(); g_gl1.light_on[i] = false; g_gl1.dirty_lights = true; }
        return;
    }
    switch (cap) {
        case GL1_TEXTURE_2D:     if (g_gl1.tex2d_enabled)  { FLUSH_IMM(); g_gl1.tex2d_enabled  = false; g_gl1.dirty_state_mask = 0x3u; } break;
        case GL1_ALPHA_TEST:     if (g_gl1.alpha_test)     { FLUSH_IMM(); g_gl1.alpha_test     = false; g_gl1.dirty_state_mask = 0x3u; } break;
        case GL1_FOG:            if (g_gl1.fog_enabled)    { FLUSH_IMM(); g_gl1.fog_enabled    = false; g_gl1.dirty_fog_mask   = 0x3u; } break;
        case GL1_LIGHTING:       if (g_gl1.lighting)       { FLUSH_IMM(); g_gl1.lighting       = false; } break;
        case GL1_COLOR_MATERIAL: if (g_gl1.color_material) { FLUSH_IMM(); g_gl1.color_material = false; g_gl1.dirty_state_mask |= 0x2u; } break;
        case GL1_BLEND:          if (g_gl1.cap_blend   != 0) { FLUSH_IMM(); g_gl1.cap_blend   = 0; glDisable(GL_BLEND); } break;
        case GL1_DEPTH_TEST:     if (g_gl1.cap_depth   != 0) { FLUSH_IMM(); g_gl1.cap_depth   = 0; glDisable(GL_DEPTH_TEST); } break;
        case GL1_CULL_FACE:      if (g_gl1.cap_cull    != 0) { FLUSH_IMM(); g_gl1.cap_cull    = 0; glDisable(GL_CULL_FACE); } break;
        case GL1_SCISSOR_TEST:   if (g_gl1.cap_scissor != 0) { FLUSH_IMM(); g_gl1.cap_scissor = 0; glDisable(GL_SCISSOR_TEST); } break;
        default: break;
    }
}

void hm2_gl1_blend_func(uint32_t sfactor, uint32_t dfactor) {
    if (g_gl1.blend_src == sfactor && g_gl1.blend_dst == dfactor) return;
    FLUSH_IMM();
    g_gl1.blend_src = sfactor; g_gl1.blend_dst = dfactor;
    glBlendFunc((GLenum)sfactor, (GLenum)dfactor);
}
void hm2_gl1_blend_equation(uint32_t mode) {
    if (g_gl1.blend_eq == mode) return;
    FLUSH_IMM();
    g_gl1.blend_eq = mode;
    glBlendEquation((GLenum)mode);
}
void hm2_gl1_alpha_func(uint32_t func, float ref) {
    if (g_gl1.alpha_func == func && g_gl1.alpha_ref == ref) return;
    FLUSH_IMM();
    g_gl1.alpha_func = func; g_gl1.alpha_ref = ref; g_gl1.dirty_state_mask = 0x3u;
}
void hm2_gl1_depth_func(uint32_t func) {
    if (g_gl1.depth_func == func) return;
    FLUSH_IMM();
    g_gl1.depth_func = func;
    glDepthFunc((GLenum)func);
}
void hm2_gl1_depth_mask(uint8_t flag) {
    int8_t f = flag ? 1 : 0;
    if (g_gl1.depth_mask == f) return;
    FLUSH_IMM();
    g_gl1.depth_mask = f;
    glDepthMask((GLboolean)flag);
}
void hm2_gl1_cull_face(uint32_t mode) {
    if (g_gl1.cull_mode == mode) return;
    FLUSH_IMM();
    g_gl1.cull_mode = mode;
    glCullFace((GLenum)mode);
}
void hm2_gl1_shade_model(uint32_t mode) { (void)mode; }
void hm2_gl1_polygon_mode(uint32_t face, uint32_t mode) {
    (void)face;
    bool wf = (mode == GL1_LINE);
    if (g_gl1.wireframe != wf) { FLUSH_IMM(); g_gl1.wireframe = wf; g_gl1.dirty_state_mask = 0x3u; }
}
void hm2_gl1_color_material(uint32_t face, uint32_t mode) {
    (void)face;
    if (g_gl1.color_mat_mode != mode) { FLUSH_IMM(); g_gl1.color_mat_mode = mode; g_gl1.dirty_state_mask |= 0x2u; }
}
void hm2_gl1_clear_color(float r, float g, float b, float a) { glClearColor(r, g, b, a); }
void hm2_gl1_clear(uint32_t mask) {
    FLUSH_IMM();
    glClear((GLbitfield)mask);
    if (g_gl1.draw_buf == GL1_FRONT || g_gl1.draw_buf == GL1_FRONT_AND_BACK || g_gl1.draw_buf == GL1_FRONT_LEFT) {
        g_gl1.front_dirty = true;
    }
}
void hm2_gl1_viewport(int32_t x, int32_t y, int32_t w, int32_t h) { FLUSH_IMM(); glViewport(x, y, w, h); }
void hm2_gl1_scissor(int32_t x, int32_t y, int32_t w, int32_t h) { FLUSH_IMM(); glScissor(x, y, w, h); }
void hm2_gl1_draw_buffer(uint32_t mode) { if (g_gl1.draw_buf != mode) { FLUSH_IMM(); g_gl1.draw_buf = mode; } }
void hm2_gl1_read_buffer(uint32_t mode) { (void)mode; }
void hm2_gl1_flush(void) { FLUSH_IMM(); }
void hm2_gl1_finish(void) { FLUSH_IMM(); }

/* ---- Matrix Stack ---- */
static float *active_matrix_ptr(void) {
    if (g_gl1.matrix_mode == GL1_PROJECTION) return g_gl1.proj;
    if (g_gl1.matrix_mode == GL1_TEXTURE)    return g_gl1.texm;
    return g_gl1.mv;
}

static void mark_active_matrix_dirty(void) {
    if (g_gl1.matrix_mode == GL1_TEXTURE) g_gl1.dirty_texm_mask = 0x3u;
    else g_gl1.dirty_mvp_mask = 0x3u;
}

void hm2_gl1_matrix_mode(uint32_t mode) { g_gl1.matrix_mode = mode; }
void hm2_gl1_load_identity(void) { FLUSH_IMM(); mat4_ident(active_matrix_ptr()); mark_active_matrix_dirty(); }

void hm2_gl1_load_matrixf(const float *m) {
    if (!m) return;
    FLUSH_IMM();
    float *dst = active_matrix_ptr();
    memcpy(dst, m, sizeof(float) * 16);
    if (g_gl1.matrix_mode == GL1_PROJECTION && g_gl1.aspect_mode != HM2_ASPECT_STRETCH &&
        dst[15] == 0.0f && dst[0] > 0.0f && dst[5] > 0.0f) {
        float orig_ratio = dst[5] / dst[0];
        float target_ratio = compute_target_aspect();
        if (fabsf(orig_ratio - 1.3333f) < 0.15f && target_ratio > 1.40f) {
            dst[0] = dst[5] / target_ratio;
        }
    }
    mark_active_matrix_dirty();
}

void hm2_gl1_frustum(double l, double r, double b, double t, double zn, double zf) {
    FLUSH_IMM();
    if (g_gl1.aspect_mode != HM2_ASPECT_STRETCH) {
        double aspect = (double)compute_target_aspect();
        double half_h = (t - b) * 0.5;
        double cx = (r + l) * 0.5;
        if (fabs((r - l) / (t - b) - 1.3333) < 0.15 && aspect > 1.4) {
            l = cx - half_h * aspect;
            r = cx + half_h * aspect;
        }
    }
    float f[16];
    memset(f, 0, sizeof(f));
    f[0]  = (float)((2.0 * zn) / (r - l));
    f[5]  = (float)((2.0 * zn) / (t - b));
    f[8]  = (float)((r + l) / (r - l));
    f[9]  = (float)((t + b) / (t - b));
    f[10] = (float)(-(zf + zn) / (zf - zn));
    f[11] = -1.0f;
    f[14] = (float)(-(2.0 * zf * zn) / (zf - zn));
    float res[16];
    mat4_mul(active_matrix_ptr(), f, res);
    memcpy(active_matrix_ptr(), res, sizeof(res));
    mark_active_matrix_dirty();
}

void hm2_gl1_ortho(double l, double r, double b, double t, double zn, double zf) {
    FLUSH_IMM();
    float o[16];
    memset(o, 0, sizeof(o));
    o[0]  = (float)(2.0 / (r - l));
    o[5]  = (float)(2.0 / (t - b));
    o[10] = (float)(-2.0 / (zf - zn));
    o[12] = (float)(-(r + l) / (r - l));
    o[13] = (float)(-(t + b) / (t - b));
    o[14] = (float)(-(zf + zn) / (zf - zn));
    o[15] = 1.0f;
    float res[16];
    mat4_mul(active_matrix_ptr(), o, res);
    memcpy(active_matrix_ptr(), res, sizeof(res));
    mark_active_matrix_dirty();
}

/* ---- Fog & Lighting ---- */
void hm2_gl1_fogi(uint32_t pname, int32_t param) {
    if (pname == GL1_FOG_MODE && g_gl1.fog_mode != param) { FLUSH_IMM(); g_gl1.fog_mode = param; g_gl1.dirty_fog_mask = 0x3u; }
}
void hm2_gl1_fogf(uint32_t pname, float param) {
    FLUSH_IMM();
    if (pname == GL1_FOG_DENSITY) g_gl1.fog_density = param;
    else if (pname == GL1_FOG_START) g_gl1.fog_start = param;
    else if (pname == GL1_FOG_END) g_gl1.fog_end = param;
    else if (pname == GL1_FOG_MODE) g_gl1.fog_mode = (int32_t)param;
    g_gl1.dirty_fog_mask = 0x3u;
}
void hm2_gl1_fogfv(uint32_t pname, const float *params) {
    if (!params) return;
    if (pname == GL1_FOG_COLOR) { FLUSH_IMM(); memcpy(g_gl1.fog_color, params, 16); g_gl1.dirty_fog_mask = 0x3u; }
    else hm2_gl1_fogf(pname, params[0]);
}
void hm2_gl1_lightf(uint32_t light, uint32_t pname, float param) {
    if (light < 0x4000u || light >= 0x4008u) return;
    FLUSH_IMM();
    uint32_t idx = light - 0x4000u;
    if (pname == 0x1207u /* GL_CONSTANT_ATTENUATION */)       g_gl1.light_att[idx][0] = param;
    else if (pname == 0x1208u /* GL_LINEAR_ATTENUATION */)    g_gl1.light_att[idx][1] = param;
    else if (pname == 0x1209u /* GL_QUADRATIC_ATTENUATION */) g_gl1.light_att[idx][2] = param;
    else if (pname == 0x1205u /* GL_SPOT_EXPONENT */)         g_gl1.light_spot_exp[idx] = param;
    else if (pname == 0x1206u /* GL_SPOT_CUTOFF */) {
        g_gl1.light_spot[idx][3] = (param >= 179.9f) ? -2.0f : cosf(param * 0.01745329252f);
    }
    g_gl1.dirty_lights = true;
}
void hm2_gl1_lightfv(uint32_t light, uint32_t pname, const float *params) {
    if (!params || light < 0x4000u || light >= 0x4008u) return;
    FLUSH_IMM();
    uint32_t idx = light - 0x4000u;
    if (pname == 0x1203u /* GL_POSITION */) {
        const float *m = g_gl1.mv;
        float x = params[0], y = params[1], z = params[2], w = params[3];
        g_gl1.light_pos[idx][0] = m[0] * x + m[4] * y + m[8]  * z + m[12] * w;
        g_gl1.light_pos[idx][1] = m[1] * x + m[5] * y + m[9]  * z + m[13] * w;
        g_gl1.light_pos[idx][2] = m[2] * x + m[6] * y + m[10] * z + m[14] * w;
        g_gl1.light_pos[idx][3] = w;
    } else if (pname == 0x1204u /* GL_SPOT_DIRECTION */) {
        const float *m = g_gl1.mv;
        float x = params[0], y = params[1], z = params[2];
        float dx = m[0] * x + m[4] * y + m[8]  * z;
        float dy = m[1] * x + m[5] * y + m[9]  * z;
        float dz = m[2] * x + m[6] * y + m[10] * z;
        float dl = sqrtf(dx * dx + dy * dy + dz * dz);
        if (dl > 0.0001f) { dx /= dl; dy /= dl; dz /= dl; }
        g_gl1.light_spot[idx][0] = dx;
        g_gl1.light_spot[idx][1] = dy;
        g_gl1.light_spot[idx][2] = dz;
    } else if (pname == 0x1201u /* GL_DIFFUSE */) {
        memcpy(g_gl1.light_dif[idx], params, 16);
    } else if (pname == 0x1200u /* GL_AMBIENT */) {
        memcpy(g_gl1.light_amb[idx], params, 16);
    } else if (pname == 0x1202u /* GL_SPECULAR */) {
        memcpy(g_gl1.light_spec[idx], params, 16);
    } else if (pname == 0x1207u || pname == 0x1208u || pname == 0x1209u || pname == 0x1205u || pname == 0x1206u) {
        hm2_gl1_lightf(light, pname, params[0]);
        return;
    }
    g_gl1.dirty_lights = true;
}
void hm2_gl1_light_modelfv(uint32_t pname, const float *params) {
    if (params && pname == 0x0B53u /* GL_LIGHT_MODEL_AMBIENT */) {
        FLUSH_IMM();
        memcpy(g_gl1.ambient, params, 16);
        g_gl1.dirty_mat = true;
    }
}
void hm2_gl1_materialfv(uint32_t face, uint32_t pname, const float *params) {
    (void)face;
    if (!params) return;
    FLUSH_IMM();
    if (pname == 0x1200u /* GL_AMBIENT */)               memcpy(g_gl1.mat_amb, params, 16);
    else if (pname == 0x1201u /* GL_DIFFUSE */)          memcpy(g_gl1.mat_dif, params, 16);
    else if (pname == 0x1202u /* GL_SPECULAR */)         memcpy(g_gl1.mat_spec, params, 12);
    else if (pname == 0x1601u /* GL_SHININESS */)        g_gl1.mat_spec[3] = params[0];
    else if (pname == 0x1600u /* GL_EMISSION */)         memcpy(g_gl1.mat_emi, params, 16);
    else if (pname == 0x1602u /* GL_AMBIENT_AND_DIFFUSE */) {
        memcpy(g_gl1.mat_amb, params, 16);
        memcpy(g_gl1.mat_dif, params, 16);
    }
    g_gl1.dirty_mat = true;
}

/* ---- Immediate Mode & Client Arrays ---- */
static inline bool is_batchable_mode(uint32_t mode) {
    return (mode == GL1_QUADS || mode == GL1_TRIANGLES || mode == GL1_LINES || mode == GL1_POINTS);
}

void hm2_gl1_begin(uint32_t mode) {
    if (g_gl1.batch_pending) {
        if (g_gl1.batch_mode == mode && is_batchable_mode(mode) && g_gl1.imm_count + 256u < GL1_MAX_VERTS) {
            g_gl1.in_begin   = true;
            g_gl1.begin_mode = mode;
            return;
        }
        flush_imm_batch();
    }
    g_gl1.in_begin   = true;
    g_gl1.begin_mode = mode;
    g_gl1.imm_count  = 0;
}

void hm2_gl1_vertex3f(float x, float y, float z) {
    if (!g_gl1.in_begin || g_gl1.imm_count >= GL1_MAX_VERTS) return;
    g_gl1.imm_verts[g_gl1.imm_count++] = (Gl1Vert){
        x, y, z,
        g_gl1.cur_nrm[0], g_gl1.cur_nrm[1], g_gl1.cur_nrm[2],
        g_gl1.cur_uv[0], g_gl1.cur_uv[1],
        g_gl1.cur_col[0], g_gl1.cur_col[1], g_gl1.cur_col[2], g_gl1.cur_col[3]
    };
}

void hm2_gl1_vertex2f(float x, float y) { hm2_gl1_vertex3f(x, y, 0.0f); }
void hm2_gl1_vertex3fv(const float *v) { if (v) hm2_gl1_vertex3f(v[0], v[1], v[2]); }
void hm2_gl1_tex_coord2f(float s, float t) { g_gl1.cur_uv[0] = s; g_gl1.cur_uv[1] = t; }
void hm2_gl1_color4f(float r, float g, float b, float a) { g_gl1.cur_col[0] = r; g_gl1.cur_col[1] = g; g_gl1.cur_col[2] = b; g_gl1.cur_col[3] = a; }
void hm2_gl1_color4ub(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    g_gl1.cur_col[0] = r / 255.0f; g_gl1.cur_col[1] = g / 255.0f;
    g_gl1.cur_col[2] = b / 255.0f; g_gl1.cur_col[3] = a / 255.0f;
}

/* Zero-stall streaming VBO upload with ring-buffer cursor & buffer orphaning */
static uint32_t stream_vbo_upload(const Gl1Vert *verts, uint32_t vcount, bool align4) {
    if (!g_gl1.vao_bound) {
        glBindVertexArray(g_gl1.vao);
        glBindBuffer(GL_ARRAY_BUFFER, g_gl1.vbo);
        g_gl1.vao_bound = true;
    }
    uint32_t cur = align4 ? ((g_gl1.vbo_cursor + 3u) & ~3u) : g_gl1.vbo_cursor;
    if (cur + vcount > GL1_MAX_VERTS) {
        /* Orphan VBO so ANGLE/D3D11/Metal never stalls waiting on previous draw calls */
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(Gl1Vert) * GL1_MAX_VERTS), NULL, GL_STREAM_DRAW);
        cur = 0;
    }
    glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)((size_t)cur * sizeof(Gl1Vert)),
                    (GLsizeiptr)((size_t)vcount * sizeof(Gl1Vert)), verts);
    g_gl1.vbo_cursor = cur + vcount;
    return cur;
}

/* Zero-stall streaming IBO upload for true indexed glDrawElements */
static uint32_t stream_ibo_upload(const uint32_t *indices, uint32_t icount) {
    if (!g_gl1.vao_bound) {
        glBindVertexArray(g_gl1.vao);
        glBindBuffer(GL_ARRAY_BUFFER, g_gl1.vbo);
        g_gl1.vao_bound = true;
    }
    if (g_gl1.bound_ibo != g_gl1.dyn_ibo) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_gl1.dyn_ibo);
        g_gl1.bound_ibo = g_gl1.dyn_ibo;
    }
    uint32_t cur = g_gl1.ibo_cursor;
    if (cur + icount > GL1_MAX_INDICES) {
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof(uint32_t) * GL1_MAX_INDICES), NULL, GL_STREAM_DRAW);
        cur = 0;
    }
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, (GLintptr)((size_t)cur * sizeof(uint32_t)),
                    (GLsizeiptr)((size_t)icount * sizeof(uint32_t)), indices);
    g_gl1.ibo_cursor = cur + icount;
    return cur;
}

static void submit_quad_batch(const Gl1Vert *verts, uint32_t vcount) {
    if (vcount < 4) return;
    double t0 = g_gl1.prof_timing ? emscripten_get_now() : 0.0;
    uint32_t nq = vcount / 4u;
    uint32_t used_v = nq * 4u;
    uint32_t base_v = stream_vbo_upload(verts, used_v, true);
    if (g_gl1.bound_ibo != g_gl1.ibo) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_gl1.ibo);
        g_gl1.bound_ibo = g_gl1.ibo;
    }
    uint32_t q0 = base_v / 4u;
    glDrawElements(GL_TRIANGLES, (GLsizei)(nq * 6u), GL_UNSIGNED_INT,
                   (const void *)(uintptr_t)((size_t)q0 * 6u * sizeof(uint32_t)));
    g_gl1.prof_draws++;
    g_gl1.prof_verts += used_v;
    if (g_gl1.prof_timing) g_gl1.prof_gl_ms += (emscripten_get_now() - t0);
}

static void flush_imm_batch(void) {
    if (!g_gl1.batch_pending) return;
    g_gl1.batch_pending = false;
    uint32_t count = g_gl1.imm_count;
    uint32_t mode  = g_gl1.batch_mode;
    g_gl1.imm_count = 0;
    if (count == 0) return;

    double t0 = g_gl1.prof_timing ? emscripten_get_now() : 0.0;
    sync_shader_uniforms();
    if (mode == GL1_QUADS) {
        submit_quad_batch(g_gl1.imm_verts, count);
    } else {
        GLenum gl_mode = GL_TRIANGLES;
        if (mode == GL1_LINES) gl_mode = GL_LINES;
        else if (mode == GL1_LINE_LOOP) gl_mode = GL_LINE_LOOP;
        else if (mode == GL1_LINE_STRIP) gl_mode = GL_LINE_STRIP;
        else if (mode == GL1_TRIANGLE_STRIP) gl_mode = GL_TRIANGLE_STRIP;
        else if (mode == GL1_TRIANGLE_FAN) gl_mode = GL_TRIANGLE_FAN;
        else if (mode == GL1_POINTS) gl_mode = GL_POINTS;

        uint32_t base_v = stream_vbo_upload(g_gl1.imm_verts, count, false);
        glDrawArrays(gl_mode, (GLint)base_v, (GLsizei)count);
        g_gl1.prof_draws++;
        g_gl1.prof_verts += count;
        if (g_gl1.prof_timing) g_gl1.prof_gl_ms += (emscripten_get_now() - t0);
    }
    if (g_gl1.draw_buf == GL1_FRONT || g_gl1.draw_buf == GL1_FRONT_AND_BACK || g_gl1.draw_buf == GL1_FRONT_LEFT) {
        g_gl1.front_dirty = true;
    }
}

void hm2_gl1_flush_pending(void) {
    FLUSH_IMM();
}

void hm2_gl1_end(void) {
    if (!g_gl1.in_begin) return;
    g_gl1.in_begin = false;
    if (g_gl1.imm_count == 0) return;

    g_gl1.batch_pending = true;
    g_gl1.batch_mode    = g_gl1.begin_mode;
    if (!is_batchable_mode(g_gl1.begin_mode) ||
        g_gl1.draw_buf != GL1_BACK ||
        g_gl1.imm_count >= GL1_MAX_VERTS - 256u) {
        flush_imm_batch();
    }
}

void hm2_gl1_enable_client_state(uint32_t cap) {
    if (cap == GL1_VERTEX_ARRAY) g_gl1.va_pos.enabled = true;
    else if (cap == GL1_NORMAL_ARRAY) g_gl1.va_nrm.enabled = true;
    else if (cap == GL1_COLOR_ARRAY) g_gl1.va_col.enabled = true;
    else if (cap == GL1_TEXTURE_COORD_ARRAY) g_gl1.va_uv.enabled = true;
}

void hm2_gl1_disable_client_state(uint32_t cap) {
    if (cap == GL1_VERTEX_ARRAY) g_gl1.va_pos.enabled = false;
    else if (cap == GL1_NORMAL_ARRAY) g_gl1.va_nrm.enabled = false;
    else if (cap == GL1_COLOR_ARRAY) g_gl1.va_col.enabled = false;
    else if (cap == GL1_TEXTURE_COORD_ARRAY) g_gl1.va_uv.enabled = false;
}

void hm2_gl1_vertex_pointer(int32_t size, uint32_t type, int32_t stride, const void *ptr) {
    g_gl1.va_pos.size = size; g_gl1.va_pos.type = type; g_gl1.va_pos.stride = stride; g_gl1.va_pos.ptr = ptr;
}
void hm2_gl1_normal_pointer(uint32_t type, int32_t stride, const void *ptr) {
    g_gl1.va_nrm.size = 3; g_gl1.va_nrm.type = type; g_gl1.va_nrm.stride = stride; g_gl1.va_nrm.ptr = ptr;
}
void hm2_gl1_color_pointer(int32_t size, uint32_t type, int32_t stride, const void *ptr) {
    g_gl1.va_col.size = size; g_gl1.va_col.type = type; g_gl1.va_col.stride = stride; g_gl1.va_col.ptr = ptr;
}
void hm2_gl1_tex_coord_pointer(int32_t size, uint32_t type, int32_t stride, const void *ptr) {
    g_gl1.va_uv.size = size; g_gl1.va_uv.type = type; g_gl1.va_uv.stride = stride; g_gl1.va_uv.ptr = ptr;
}

static inline bool ptr_in_arena(const uint8_t *p, size_t need_bytes) {
    if (!p) return false;
    if (!g_gl1.arena_base || g_gl1.arena_size == 0) return true;
    if (p < g_gl1.arena_base) return false;
    size_t off = (size_t)(p - g_gl1.arena_base);
    return (off <= g_gl1.arena_size && need_bytes <= (g_gl1.arena_size - off));
}

void hm2_gl1_draw_elements(uint32_t mode, int32_t count, uint32_t type, const void *indices) {
    if (!g_gl1.va_pos.enabled || !g_gl1.va_pos.ptr || count <= 0 || !indices) return;
    FLUSH_IMM();
    double t0 = g_gl1.prof_timing ? emscripten_get_now() : 0.0;

    int32_t pos_stride = g_gl1.va_pos.stride ? g_gl1.va_pos.stride : (g_gl1.va_pos.size * 4);
    int32_t nrm_stride = g_gl1.va_nrm.stride ? g_gl1.va_nrm.stride : 12;
    int32_t uv_stride  = g_gl1.va_uv.stride  ? g_gl1.va_uv.stride  : (g_gl1.va_uv.size * 4);
    int32_t col_stride = g_gl1.va_col.stride ? g_gl1.va_col.stride :
                         ((g_gl1.va_col.type == GL_UNSIGNED_BYTE) ? g_gl1.va_col.size : (g_gl1.va_col.size * 4));
    if (pos_stride <= 0 || nrm_stride <= 0 || uv_stride <= 0 || col_stride <= 0) return;

    uint32_t max_draw = (uint32_t)count;
    if (max_draw > GL1_MAX_INDICES) max_draw = GL1_MAX_INDICES;

    size_t idx_esz = (type == GL_UNSIGNED_SHORT) ? 2u : ((type == GL_UNSIGNED_INT) ? 4u : 1u);
    if (!ptr_in_arena((const uint8_t *)indices, (size_t)max_draw * idx_esz)) return;

    const uint8_t * __restrict p_base = (const uint8_t *)g_gl1.va_pos.ptr;
    const uint8_t * __restrict n_base = (const uint8_t *)g_gl1.va_nrm.ptr;
    const uint8_t * __restrict u_base = (const uint8_t *)g_gl1.va_uv.ptr;
    const uint8_t * __restrict c_base = (const uint8_t *)g_gl1.va_col.ptr;
    if (!ptr_in_arena(p_base, 12u)) return;
    const bool use_nrm = g_gl1.lighting && g_gl1.va_nrm.enabled && ptr_in_arena(n_base, 12u);
    const bool use_uv  = g_gl1.tex2d_enabled && g_gl1.va_uv.enabled && ptr_in_arena(u_base, 8u);
    const bool use_col = g_gl1.va_col.enabled && ptr_in_arena(c_base, 4u);
    const bool col_u8  = (g_gl1.va_col.type == GL_UNSIGNED_BYTE);
    const bool col_a   = (g_gl1.va_col.size >= 4);
    const int32_t pos_sz = g_gl1.va_pos.size;
    const int32_t uv_sz  = g_gl1.va_uv.size;
    const float cn0 = g_gl1.cur_nrm[0], cn1 = g_gl1.cur_nrm[1], cn2 = g_gl1.cur_nrm[2];
    const float cu0 = g_gl1.cur_uv[0],  cu1 = g_gl1.cur_uv[1];
    const float cc0 = g_gl1.cur_col[0], cc1 = g_gl1.cur_col[1], cc2 = g_gl1.cur_col[2], cc3 = g_gl1.cur_col[3];
    const float inv255 = 1.0f / 255.0f;
    Gl1Vert * __restrict out_v = g_gl1.imm_verts;

    const size_t col_elem  = col_u8 ? (col_a ? 4u : 3u) : (col_a ? 16u : 12u);
    const size_t rem_p     = g_gl1.arena_base ? (g_gl1.arena_size - (size_t)(p_base - g_gl1.arena_base)) : 0x7FFFFFFFu;
    const size_t rem_n     = (use_nrm && g_gl1.arena_base) ? (g_gl1.arena_size - (size_t)(n_base - g_gl1.arena_base)) : 0x7FFFFFFFu;
    const size_t rem_u     = (use_uv  && g_gl1.arena_base) ? (g_gl1.arena_size - (size_t)(u_base - g_gl1.arena_base)) : 0x7FFFFFFFu;
    const size_t rem_c     = (use_col && g_gl1.arena_base) ? (g_gl1.arena_size - (size_t)(c_base - g_gl1.arena_base)) : 0x7FFFFFFFu;
    const size_t max_p_idx = (rem_p >= 12u) ? ((rem_p - 12u) / (size_t)pos_stride) : 0u;
    const size_t max_n_idx = (rem_n >= 12u) ? ((rem_n - 12u) / (size_t)nrm_stride) : 0u;
    const size_t max_u_idx = (rem_u >= 8u)  ? ((rem_u - 8u)  / (size_t)uv_stride)  : 0u;
    const size_t max_c_idx = (rem_c >= col_elem) ? ((rem_c - col_elem) / (size_t)col_stride) : 0u;

    /* Fast-path: true indexed glDrawElements for shared-vertex 3D meshes (avoids 2x-4x CPU vertex duplication!) */
    if (mode != GL1_QUADS && max_draw >= 12u && type == GL_UNSIGNED_SHORT) {
        const uint16_t * __restrict idx16 = (const uint16_t *)indices;
        uint32_t min_i = idx16[0], max_i = idx16[0];
        for (uint32_t i = 1; i < max_draw; ++i) {
            uint32_t k = idx16[i];
            if (k < min_i) min_i = k;
            if (k > max_i) max_i = k;
        }
        uint32_t span = (max_i - min_i) + 1u;
        if (span < max_draw && span <= GL1_MAX_VERTS && (size_t)max_i <= max_p_idx &&
            (!use_nrm || (size_t)max_i <= max_n_idx) &&
            (!use_uv  || (size_t)max_i <= max_u_idx) &&
            (!use_col || (size_t)max_i <= max_c_idx)) {
            for (uint32_t s = 0; s < span; ++s) {
                size_t idx = (size_t)(min_i + s);
                Gl1Vert *v = &out_v[s];
                const float *fp = (const float *)(p_base + idx * (size_t)pos_stride);
                v->px = fp[0];
                v->py = (pos_sz >= 2) ? fp[1] : 0.0f;
                v->pz = (pos_sz >= 3) ? fp[2] : 0.0f;
                if (use_nrm) {
                    const float *fn = (const float *)(n_base + idx * (size_t)nrm_stride);
                    v->nx = fn[0]; v->ny = fn[1]; v->nz = fn[2];
                } else {
                    v->nx = cn0; v->ny = cn1; v->nz = cn2;
                }
                if (use_uv) {
                    const float *fu = (const float *)(u_base + idx * (size_t)uv_stride);
                    v->u = fu[0]; v->v = (uv_sz >= 2) ? fu[1] : 0.0f;
                } else {
                    v->u = cu0; v->v = cu1;
                }
                if (use_col) {
                    if (col_u8) {
                        const uint8_t *cb = c_base + idx * (size_t)col_stride;
                        v->r = cb[0] * inv255; v->g = cb[1] * inv255; v->b = cb[2] * inv255;
                        v->a = col_a ? (cb[3] * inv255) : 1.0f;
                    } else {
                        const float *fc = (const float *)(c_base + idx * (size_t)col_stride);
                        v->r = fc[0]; v->g = fc[1]; v->b = fc[2];
                        v->a = col_a ? fc[3] : 1.0f;
                    }
                } else {
                    v->r = cc0; v->g = cc1; v->b = cc2; v->a = cc3;
                }
            }

            sync_shader_uniforms();
            GLenum gl_mode = GL_TRIANGLES;
            if (mode == GL1_LINES) gl_mode = GL_LINES;
            else if (mode == GL1_LINE_STRIP) gl_mode = GL_LINE_STRIP;
            else if (mode == GL1_LINE_LOOP) gl_mode = GL_LINE_LOOP;
            else if (mode == GL1_TRIANGLE_STRIP) gl_mode = GL_TRIANGLE_STRIP;
            else if (mode == GL1_TRIANGLE_FAN) gl_mode = GL_TRIANGLE_FAN;
            else if (mode == GL1_POINTS) gl_mode = GL_POINTS;

            uint32_t base_v = stream_vbo_upload(out_v, span, false);
            uint32_t * __restrict out_idx = g_gl1.tmp_indices;
            uint32_t idx_off = base_v - min_i;
            for (uint32_t i = 0; i < max_draw; ++i) {
                out_idx[i] = (uint32_t)idx16[i] + idx_off;
            }
            uint32_t base_i = stream_ibo_upload(out_idx, max_draw);
            glDrawElements(gl_mode, (GLsizei)max_draw, GL_UNSIGNED_INT,
                           (const void *)(uintptr_t)((size_t)base_i * sizeof(uint32_t)));
            g_gl1.prof_draws++;
            g_gl1.prof_verts += span;
            if (g_gl1.prof_timing) g_gl1.prof_gl_ms += (emscripten_get_now() - t0);
            if (g_gl1.draw_buf == GL1_FRONT || g_gl1.draw_buf == GL1_FRONT_AND_BACK || g_gl1.draw_buf == GL1_FRONT_LEFT) {
                g_gl1.front_dirty = true;
            }
            return;
        }
    }

    if (max_draw > GL1_MAX_VERTS) max_draw = GL1_MAX_VERTS;

    for (uint32_t i = 0; i < max_draw; ++i) {
        uint32_t idx = (type == GL_UNSIGNED_SHORT) ? ((const uint16_t *)indices)[i]
                     : ((type == GL_UNSIGNED_INT) ? ((const uint32_t *)indices)[i]
                     : ((const uint8_t *)indices)[i]);

        Gl1Vert *v = &out_v[i];
        if (__builtin_expect((size_t)idx > max_p_idx, 0)) {
            *v = (Gl1Vert){ 0,0,0, cn0,cn1,cn2, cu0,cu1, cc0,cc1,cc2,cc3 };
            continue;
        }
        const float *fp = (const float *)(p_base + (size_t)idx * (size_t)pos_stride);
        v->px = fp[0];
        v->py = (pos_sz >= 2) ? fp[1] : 0.0f;
        v->pz = (pos_sz >= 3) ? fp[2] : 0.0f;

        if (use_nrm && (size_t)idx <= max_n_idx) {
            const float *fn = (const float *)(n_base + (size_t)idx * (size_t)nrm_stride);
            v->nx = fn[0]; v->ny = fn[1]; v->nz = fn[2];
        } else {
            v->nx = cn0; v->ny = cn1; v->nz = cn2;
        }

        if (use_uv && (size_t)idx <= max_u_idx) {
            const float *fu = (const float *)(u_base + (size_t)idx * (size_t)uv_stride);
            v->u = fu[0]; v->v = (uv_sz >= 2) ? fu[1] : 0.0f;
        } else {
            v->u = cu0; v->v = cu1;
        }

        if (use_col && (size_t)idx <= max_c_idx) {
            if (col_u8) {
                const uint8_t *cb = c_base + (size_t)idx * (size_t)col_stride;
                v->r = cb[0] * inv255; v->g = cb[1] * inv255; v->b = cb[2] * inv255;
                v->a = col_a ? (cb[3] * inv255) : 1.0f;
            } else {
                const float *fc = (const float *)(c_base + (size_t)idx * (size_t)col_stride);
                v->r = fc[0]; v->g = fc[1]; v->b = fc[2];
                v->a = col_a ? fc[3] : 1.0f;
            }
        } else {
            v->r = cc0; v->g = cc1; v->b = cc2; v->a = cc3;
        }
    }

    sync_shader_uniforms();
    if (mode == GL1_QUADS) {
        submit_quad_batch(g_gl1.imm_verts, max_draw);
    } else {
        GLenum gl_mode = GL_TRIANGLES;
        if (mode == GL1_LINES) gl_mode = GL_LINES;
        else if (mode == GL1_LINE_STRIP) gl_mode = GL_LINE_STRIP;
        else if (mode == GL1_LINE_LOOP) gl_mode = GL_LINE_LOOP;
        else if (mode == GL1_TRIANGLE_STRIP) gl_mode = GL_TRIANGLE_STRIP;
        else if (mode == GL1_TRIANGLE_FAN) gl_mode = GL_TRIANGLE_FAN;
        else if (mode == GL1_POINTS) gl_mode = GL_POINTS;

        uint32_t base_v = stream_vbo_upload(g_gl1.imm_verts, max_draw, false);
        glDrawArrays(gl_mode, (GLint)base_v, (GLsizei)max_draw);
        g_gl1.prof_draws++;
        g_gl1.prof_verts += max_draw;
        if (g_gl1.prof_timing) g_gl1.prof_gl_ms += (emscripten_get_now() - t0);
    }

    if (g_gl1.draw_buf == GL1_FRONT || g_gl1.draw_buf == GL1_FRONT_AND_BACK || g_gl1.draw_buf == GL1_FRONT_LEFT) {
        g_gl1.front_dirty = true;
    }
}

/* ---- Pixels & Queries ---- */
void hm2_gl1_raster_pos2i(int32_t x, int32_t y) {
    g_gl1.raster_x = x;
    g_gl1.raster_y = y;
}

void hm2_gl1_draw_pixels(int32_t width, int32_t height, uint32_t format, uint32_t type, const void *pixels) {
    if (!pixels || width <= 0 || height <= 0) return;
    FLUSH_IMM();
    const void *upload_ptr = pixels;
    if (!(type == GL_UNSIGNED_BYTE && format == GL_RGBA)) {
        upload_ptr = convert_pixels_to_rgba(width, height, format, type, pixels);
    }
    if (!upload_ptr) return;

    glBindTexture(GL_TEXTURE_2D, g_gl1.drawpixels_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, upload_ptr);

    float save_mv[16], save_proj[16];
    memcpy(save_mv, g_gl1.mv, sizeof(save_mv));
    memcpy(save_proj, g_gl1.proj, sizeof(save_proj));
    bool save_tex = g_gl1.tex2d_enabled;
    bool save_fog = g_gl1.fog_enabled;
    bool save_lit = g_gl1.lighting;
    bool save_at  = g_gl1.alpha_test;
    GLuint save_b = g_gl1.bound_tex2d;

    mat4_ident(g_gl1.mv);
    mat4_ident(g_gl1.proj);
    g_gl1.proj[0]  = 2.0f / (float)g_gl1.fb_w;
    g_gl1.proj[5]  = 2.0f / (float)g_gl1.fb_h;
    g_gl1.proj[12] = -1.0f;
    g_gl1.proj[13] = -1.0f;
    g_gl1.tex2d_enabled = true;
    g_gl1.fog_enabled   = false;
    g_gl1.lighting      = false;
    g_gl1.alpha_test    = false;
    g_gl1.bound_tex2d   = g_gl1.drawpixels_tex;
    g_gl1.dirty_mvp_mask = g_gl1.dirty_state_mask = g_gl1.dirty_fog_mask = 0x3u;
    g_gl1.last_synced_tex = 0xFFFFFFFFu;

    bool was_depth = (g_gl1.cap_depth == 1);
    if (was_depth) { g_gl1.cap_depth = 0; glDisable(GL_DEPTH_TEST); }
    sync_shader_uniforms();

    float x0 = (float)g_gl1.raster_x, y0 = (float)g_gl1.raster_y;
    float x1 = x0 + (float)width, y1 = y0 + (float)height;
    Gl1Vert quad[4] = {
        { x0, y0, 0, 0,0,1, 0, 0, 1,1,1,1 },
        { x1, y0, 0, 0,0,1, 1, 0, 1,1,1,1 },
        { x1, y1, 0, 0,0,1, 1, 1, 1,1,1,1 },
        { x0, y1, 0, 0,0,1, 0, 1, 1,1,1,1 }
    };
    submit_quad_batch(quad, 4);

    if (was_depth) { g_gl1.cap_depth = 1; glEnable(GL_DEPTH_TEST); }
    memcpy(g_gl1.mv, save_mv, sizeof(save_mv));
    memcpy(g_gl1.proj, save_proj, sizeof(save_proj));
    g_gl1.tex2d_enabled = save_tex;
    g_gl1.fog_enabled   = save_fog;
    g_gl1.lighting      = save_lit;
    g_gl1.alpha_test    = save_at;
    g_gl1.bound_tex2d   = save_b;
    g_gl1.dirty_mvp_mask = g_gl1.dirty_state_mask = g_gl1.dirty_fog_mask = 0x3u;
    g_gl1.last_synced_tex = 0xFFFFFFFFu;

    if (g_gl1.draw_buf == GL1_FRONT || g_gl1.draw_buf == GL1_FRONT_AND_BACK || g_gl1.draw_buf == GL1_FRONT_LEFT) {
        g_gl1.front_dirty = true;
    }
}

void hm2_gl1_read_pixels(int32_t x, int32_t y, int32_t width, int32_t height, uint32_t format, uint32_t type, void *pixels) {
    if (!pixels) return;
    FLUSH_IMM();
    glReadPixels(x, y, width, height, (GLenum)format, (GLenum)type, pixels);
}

void hm2_gl1_get_integerv(uint32_t pname, int32_t *params) {
    if (!params) return;
    if (pname == 0x86A2u /* GL_NUM_COMPRESSED_TEXTURE_FORMATS_ARB */) {
        *params = 4;
    } else if (pname == 0x86A3u /* GL_COMPRESSED_TEXTURE_FORMATS_ARB */) {
        params[0] = (int32_t)GL1_COMPRESSED_RGB_S3TC_DXT1_EXT;
        params[1] = (int32_t)GL1_COMPRESSED_RGBA_S3TC_DXT1_EXT;
        params[2] = (int32_t)GL1_COMPRESSED_RGBA_S3TC_DXT3_EXT;
        params[3] = (int32_t)GL1_COMPRESSED_RGBA_S3TC_DXT5_EXT;
    } else {
        glGetIntegerv((GLenum)pname, (GLint *)params);
    }
}

const char *hm2_gl1_get_string(uint32_t name) {
    if (name == 0x1F03u /* GL_EXTENSIONS */) {
        return "GL_EXT_bgra GL_ARB_texture_compression GL_EXT_texture_compression_s3tc GL_EXT_texture_filter_anisotropic GL_EXT_texture_env_add GL_EXT_blend_subtract ";
    }
    const char *s = (const char *)glGetString((GLenum)name);
    return s ? s : "WebGL 2.0 (OpenGL ES 3.0)";
}

#ifdef __EMSCRIPTEN_PTHREADS__
EM_JS(void, hm2_js_worker_present_frame, (void), {
    var oc = Module.hm2Offscreen;
    if (!oc || typeof oc.transferToImageBitmap !== 'function') return;
    try {
        var bmp = oc.transferToImageBitmap();
        self.postMessage({ cmd: 'hm2_present', bmp: bmp }, [bmp]);
    } catch (_) {}
});
#endif

/* ============================================================================
 * Mod SDK v2.0 2D HUD & 3D Entity Overlay Queue (WebGL 2.0)
 * ============================================================================ */
#define HM2_WASM_MOD_MAX_RECTS 512
#define HM2_WASM_MOD_MAX_TEXTS 256
#define HM2_WASM_MOD_MAX_3D    32

typedef struct Hm2ModRectCmd {
    float x, y, w, h;
    uint32_t rgba;
} Hm2ModRectCmd;

typedef struct Hm2ModTextCmd {
    float x, y, px;
    uint32_t rgba;
    uint32_t style_flags;
    char text[128];
} Hm2ModTextCmd;

typedef struct Hm2Mod3dCmd {
    bool is_avatar;
    float pos[3];
    float yaw;
    uint32_t flags_or_type;
    char label[64];
} Hm2Mod3dCmd;

static Hm2ModRectCmd g_mod_rects[HM2_WASM_MOD_MAX_RECTS];
static int           g_mod_rect_count = 0;
static Hm2ModTextCmd g_mod_texts[HM2_WASM_MOD_MAX_TEXTS];
static int           g_mod_text_count = 0;
static Hm2Mod3dCmd   g_mod_3ds[HM2_WASM_MOD_MAX_3D];
static int           g_mod_3d_count   = 0;

/* Compact 5x7 ASCII bitmap font (32..95) for dependency-free WebGL2 HUD text */
static const uint8_t k_font5x7[64][5] = {
    {0x00,0x00,0x00,0x00,0x00}, {0x00,0x00,0x5F,0x00,0x00}, {0x00,0x07,0x00,0x07,0x00}, {0x14,0x7F,0x14,0x7F,0x14},
    {0x24,0x2A,0x7F,0x2A,0x12}, {0x23,0x13,0x08,0x64,0x62}, {0x36,0x49,0x55,0x22,0x50}, {0x00,0x05,0x03,0x00,0x00},
    {0x00,0x1C,0x22,0x41,0x00}, {0x00,0x41,0x22,0x1C,0x00}, {0x14,0x08,0x3E,0x08,0x14}, {0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00}, {0x08,0x08,0x08,0x08,0x08}, {0x00,0x60,0x60,0x00,0x00}, {0x20,0x10,0x08,0x04,0x02},
    {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00}, {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39}, {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E}, {0x00,0x36,0x36,0x00,0x00}, {0x00,0x56,0x36,0x00,0x00},
    {0x08,0x14,0x22,0x41,0x00}, {0x14,0x14,0x14,0x14,0x14}, {0x00,0x41,0x22,0x14,0x08}, {0x02,0x01,0x51,0x09,0x06},
    {0x32,0x49,0x79,0x41,0x3E}, {0x7E,0x11,0x11,0x11,0x7E}, {0x7F,0x49,0x49,0x49,0x36}, {0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C}, {0x7F,0x49,0x49,0x49,0x41}, {0x7F,0x09,0x09,0x09,0x01}, {0x3E,0x41,0x49,0x49,0x7A},
    {0x7F,0x08,0x08,0x08,0x7F}, {0x00,0x41,0x7F,0x41,0x00}, {0x20,0x40,0x41,0x3F,0x01}, {0x7F,0x08,0x14,0x22,0x41},
    {0x7F,0x40,0x40,0x40,0x40}, {0x7F,0x02,0x0C,0x02,0x7F}, {0x7F,0x04,0x08,0x10,0x7F}, {0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06}, {0x3E,0x41,0x51,0x21,0x5E}, {0x7F,0x09,0x19,0x29,0x46}, {0x46,0x49,0x49,0x49,0x31},
    {0x01,0x01,0x7F,0x01,0x01}, {0x3F,0x40,0x40,0x40,0x3F}, {0x1F,0x20,0x40,0x20,0x1F}, {0x3F,0x40,0x38,0x40,0x3F},
    {0x63,0x14,0x08,0x14,0x63}, {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43}, {0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20}, {0x00,0x41,0x41,0x7F,0x00}, {0x04,0x02,0x01,0x02,0x04}, {0x40,0x40,0x40,0x40,0x40}
};

void hm2_gl1_mod_queue_rect(float x, float y, float w, float h, uint32_t rgba) {
    if (g_mod_rect_count >= HM2_WASM_MOD_MAX_RECTS) return;
    Hm2ModRectCmd *r = &g_mod_rects[g_mod_rect_count++];
    r->x = x; r->y = y; r->w = w; r->h = h; r->rgba = rgba;
}

void hm2_gl1_mod_queue_text_styled(float x, float y, float px, uint32_t rgba, uint32_t style_flags, const char *utf8) {
    if (!utf8 || !utf8[0] || g_mod_text_count >= HM2_WASM_MOD_MAX_TEXTS) return;
    Hm2ModTextCmd *t = &g_mod_texts[g_mod_text_count++];
    t->x = x; t->y = y; t->px = px; t->rgba = rgba; t->style_flags = style_flags;
    snprintf(t->text, sizeof(t->text), "%s", utf8);
}

void hm2_gl1_mod_queue_text(float x, float y, float px, uint32_t rgba, const char *utf8) {
    hm2_gl1_mod_queue_text_styled(x, y, px, rgba, 0u, utf8);
}

void hm2_gl1_mod_queue_avatar_3d(const float pos[3], float yaw_rad, uint32_t flags, const char *label) {
    if (!pos || g_mod_3d_count >= HM2_WASM_MOD_MAX_3D) return;
    Hm2Mod3dCmd *c = &g_mod_3ds[g_mod_3d_count++];
    c->is_avatar = true;
    memcpy(c->pos, pos, 12);
    c->yaw = yaw_rad;
    c->flags_or_type = flags;
    snprintf(c->label, sizeof(c->label), "%s", label ? label : "");
}

void hm2_gl1_mod_queue_item_3d(const float pos[3], uint32_t item_type, const char *label) {
    if (!pos || g_mod_3d_count >= HM2_WASM_MOD_MAX_3D) return;
    Hm2Mod3dCmd *c = &g_mod_3ds[g_mod_3d_count++];
    c->is_avatar = false;
    memcpy(c->pos, pos, 12);
    c->yaw = 0.0f;
    c->flags_or_type = item_type;
    snprintf(c->label, sizeof(c->label), "%s", label ? label : "");
}

static void draw_mod_quad_2d(float x, float y, float w, float h, uint32_t rgba) {
    float a = (float)((rgba >> 24) & 0xFFu) / 255.0f;
    float b = (float)((rgba >> 16) & 0xFFu) / 255.0f;
    float g = (float)((rgba >>  8) & 0xFFu) / 255.0f;
    float r = (float)((rgba >>  0) & 0xFFu) / 255.0f;
    hm2_gl1_color4f(r, g, b, a);
    hm2_gl1_begin(0x0007u /* GL_QUADS */);
    hm2_gl1_vertex3f(x,     y,     0.0f);
    hm2_gl1_vertex3f(x + w, y,     0.0f);
    hm2_gl1_vertex3f(x + w, y + h, 0.0f);
    hm2_gl1_vertex3f(x,     y + h, 0.0f);
    hm2_gl1_end();
}

void hm2_gl1_mod_flush_overlays(void) {
    if (g_mod_rect_count == 0 && g_mod_text_count == 0 && g_mod_3d_count == 0) return;
    FLUSH_IMM();

    int w = g_gl1.fb_w > 0 ? g_gl1.fb_w : 1280;
    int h = g_gl1.fb_h > 0 ? g_gl1.fb_h : 720;

    bool prev_tex   = g_gl1.tex2d_enabled[0];
    bool prev_depth = g_gl1.depth_test;
    bool prev_cull  = g_gl1.cull_face;
    bool prev_light = g_gl1.lighting;
    bool prev_fog   = g_gl1.fog_enabled;
    bool prev_blend = g_gl1.blend;
    bool prev_alpha = g_gl1.alpha_test;
    uint32_t prev_mm = g_gl1.matrix_mode;

    hm2_gl1_disable(0x0DE1u /* GL_TEXTURE_2D */);
    hm2_gl1_disable(0x0B71u /* GL_DEPTH_TEST */);
    hm2_gl1_disable(0x0B44u /* GL_CULL_FACE */);
    hm2_gl1_disable(0x0B50u /* GL_LIGHTING */);
    hm2_gl1_disable(0x0B60u /* GL_FOG */);
    hm2_gl1_disable(0x0BC0u /* GL_ALPHA_TEST */);
    hm2_gl1_enable(0x0BE2u  /* GL_BLEND */);
    hm2_gl1_blend_func(0x0302u /* GL_SRC_ALPHA */, 0x0303u /* GL_ONE_MINUS_SRC_ALPHA */);
    hm2_gl1_viewport(0, 0, w, h);

    hm2_gl1_matrix_mode(0x1701u /* GL_PROJECTION */);
    hm2_gl1_push_matrix();
    hm2_gl1_load_identity();
    hm2_gl1_ortho(0.0, (double)w, (double)h, 0.0, -1.0, 1.0);

    hm2_gl1_matrix_mode(0x1700u /* GL_MODELVIEW */);
    hm2_gl1_push_matrix();
    hm2_gl1_load_identity();

    for (int i = 0; i < g_mod_rect_count; ++i) {
        draw_mod_quad_2d(g_mod_rects[i].x, g_mod_rects[i].y, g_mod_rects[i].w, g_mod_rects[i].h, g_mod_rects[i].rgba);
    }

    for (int i = 0; i < g_mod_text_count; ++i) {
        const Hm2ModTextCmd *t = &g_mod_texts[i];
        float scale = (t->px > 1.0f ? t->px : 14.0f) / 7.0f;
        float cx = t->x;
        bool bold = (t->style_flags & 1u) != 0u;
        for (const char *p = t->text; *p; ++p) {
            unsigned char ch = (unsigned char)*p;
            if (ch >= 'a' && ch <= 'z') ch = (unsigned char)(ch - 32);
            if (ch >= 32 && ch < 96) {
                const uint8_t *cols = k_font5x7[ch - 32];
                for (int col = 0; col < 5; ++col) {
                    uint8_t bits = cols[col];
                    for (int row = 0; row < 7; ++row) {
                        if (bits & (1u << row)) {
                            draw_mod_quad_2d(cx + (float)col * scale, t->y + (float)row * scale,
                                             scale * (bold ? 1.25f : 1.0f), scale, t->rgba);
                        }
                    }
                }
            }
            cx += 6.0f * scale;
        }
    }

    FLUSH_IMM();
    hm2_gl1_pop_matrix();
    hm2_gl1_matrix_mode(0x1701u /* GL_PROJECTION */);
    hm2_gl1_pop_matrix();
    hm2_gl1_matrix_mode(prev_mm);

    if (prev_tex)   hm2_gl1_enable(0x0DE1u);
    if (prev_depth) hm2_gl1_enable(0x0B71u);
    if (prev_cull)  hm2_gl1_enable(0x0B44u);
    if (prev_light) hm2_gl1_enable(0x0B50u);
    if (prev_fog)   hm2_gl1_enable(0x0B60u);
    if (prev_alpha) hm2_gl1_enable(0x0BC0u);
    if (!prev_blend) hm2_gl1_disable(0x0BE2u);

    g_mod_rect_count = 0;
    g_mod_text_count = 0;
    g_mod_3d_count   = 0;
}

void hm2_gl1_commit_frame(void) {
    hm2_gl1_mod_flush_overlays();
    FLUSH_IMM();
#ifdef __EMSCRIPTEN_PTHREADS__
    hm2_js_worker_present_frame();
#endif
}

bool     hm2_gl1_is_front_dirty(void)        { return g_gl1.front_dirty; }
void     hm2_gl1_clear_front_dirty(void)     { g_gl1.front_dirty = false; }
uint32_t hm2_gl1_get_live_texture_count(void){ return g_gl1.live_tex_count; }
void     hm2_gl1_set_prof_timing(bool enable){ g_gl1.prof_timing = enable; }
void     hm2_gl1_consume_prof_stats(uint64_t *out_draws, uint64_t *out_verts, double *out_gl_ms) {
    if (out_draws) *out_draws = g_gl1.prof_draws;
    if (out_verts) *out_verts = g_gl1.prof_verts;
    if (out_gl_ms) *out_gl_ms = g_gl1.prof_gl_ms;
    g_gl1.prof_draws = 0;
    g_gl1.prof_verts = 0;
    g_gl1.prof_gl_ms = 0.0;
}

#endif /* __EMSCRIPTEN__ */
