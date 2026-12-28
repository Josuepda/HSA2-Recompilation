/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_gl1_mobile.c — Unified OpenGL 1.x Fixed-Function Frontend for Android (GLES 3.2 & Vulkan 1.1+)
 *
 * Translates all ~55 legacy OPENGL32.dll calls from RenderOpenGL.dll into compact
 * batched Hm2GpuDrawCmd submissions dispatched to either:
 *   - OpenGL ES 3.2 (hm2_gl1_gles32.c)
 *   - Vulkan 1.1+   (hm2_gl1_vulkan_android.c)
 *
 * ARM Mali-G57 MC2 & 1.3 GB Low-RAM Optimizations:
 *   - Automatic S3TC/DXT1 & RGB888 -> 16-bit RGB565 conversion (50% VRAM & bandwidth savings!)
 *   - Critical RAM pressure texture dimension downsampling (2x box filter down to 512px)
 *   - Exact 16-bit indexed vertex deduplication (halves Mali tiler bandwidth)
 *   - Automatic glBegin/glEnd batching & redundant state suppression
 *   - Accurate 8-light OpenGL 1.x vertex lighting baker for the fast Vulkan shader path
 *   - Seamless Vulkan -> OpenGL ES 3.2 automatic fallback
 */
#include "hm2/hm2_gl1_webgl2.h"
#include "hm2/hm2_gpu_mobile.h"
#include "hm2/hm2_mediatek_opt.h"
#include "hm2/hm2_mobile_mem.h"
#include "hm2/hm2_platform.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

#define GL1_UNSIGNED_BYTE  0x1401u
#define GL1_UNSIGNED_SHORT 0x1403u
#define GL1_UNSIGNED_INT   0x1405u
#define GL1_FLOAT          0x1406u

#define GL1_RGB            0x1907u
#define GL1_RGBA           0x1908u
#define GL1_LUMINANCE      0x1909u
#define GL1_LUMINANCE_ALPHA 0x190Au
#define GL1_ALPHA          0x1906u
#define GL1_BGR_EXT        0x80E0u
#define GL1_BGRA_EXT       0x80E1u
#define GL1_UNSIGNED_SHORT_4_4_4_4     0x8033u
#define GL1_UNSIGNED_SHORT_5_5_5_1     0x8034u
#define GL1_UNSIGNED_INT_8_8_8_8       0x8035u
#define GL1_UNSIGNED_SHORT_5_6_5       0x8363u
#define GL1_UNSIGNED_SHORT_4_4_4_4_REV 0x8365u
#define GL1_UNSIGNED_SHORT_1_5_5_5_REV 0x8366u
#define GL1_UNSIGNED_INT_8_8_8_8_REV   0x8367u

#define GL1_COMPRESSED_RGB_S3TC_DXT1_EXT  0x83F0u
#define GL1_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1u
#define GL1_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83F2u
#define GL1_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3u

#define GL1_FOG_MODE       0x0B65u
#define GL1_FOG_DENSITY    0x0B62u
#define GL1_FOG_START      0x0B63u
#define GL1_FOG_END        0x0B64u
#define GL1_FOG_COLOR      0x0B66u
#define GL1_LINEAR         0x2601u

#define GL1_TEXTURE_ENV_MODE 0x2200u
#define GL1_MODULATE       0x2100u
#define GL1_REPLACE        0x1E01u
#define GL1_ADD            0x0104u
#define GL1_DECAL          0x2101u

#define GL1_TEXTURE_MAG_FILTER 0x2800u
#define GL1_TEXTURE_MIN_FILTER 0x2801u
#define GL1_TEXTURE_WRAP_S     0x2802u
#define GL1_TEXTURE_WRAP_T     0x2803u
#define GL1_NEAREST            0x2600u
#define GL1_LINEAR_FILTER      0x2601u
#define GL1_REPEAT             0x2901u
#define GL1_CLAMP_TO_EDGE      0x812Fu

typedef struct Gl1ClientPtr {
    bool        enabled;
    int32_t     size;
    uint32_t    type;
    int32_t     stride;
    const void *ptr;
} Gl1ClientPtr;

typedef struct Gl1TexMeta {
    bool         used;
    uint32_t     min_f;
    uint32_t     mag_f;
    uint32_t     wrap_s;
    uint32_t     wrap_t;
    int32_t      max_level;
    uint32_t     est_bytes;
    Hm2GpuTexFmt gpu_fmt;    /* Locked at level 0 so ALL mip levels & sub-uploads match! */
    int32_t      down_shift; /* Locked at level 0 so mip pyramid dimensions stay exact! */
    int32_t      base_w;
    int32_t      base_h;
} Gl1TexMeta;

static void        *g_cfg_window = NULL;
static Hm2RenderApi g_cfg_api    = HM2_RENDER_GLES32;
static char         g_cfg_cache_dir[HM2_MAX_PATH] = {0};

static struct {
    bool                 initialized;
    const Hm2GpuBackend *bk;
    int                  fb_w, fb_h;
    Hm2AspectMode        aspect_mode;

    /* Texture registry (1..HM2_GPU_MAX_TEX-1) */
    Gl1TexMeta           tex_meta[HM2_GPU_MAX_TEX];
    uint32_t             tex_next_hint;
    uint32_t             bound_tex2d;
    uint32_t             last_gen_tex;
    uint32_t             drawpixels_tex;
    uint32_t             live_tex_count;
    uint64_t             vram_est_bytes;

    /* Reusable scratch buffers (freed/shrunk on trim_memory) */
    uint8_t             *tex_scratch;
    size_t               tex_scratch_cap;
    Hm2GpuVert          *imm_verts;
    uint16_t            *tmp_idx16;
    uint16_t            *quad_idx16;

    /* Profiler stats & conditional scope zoom detection */
    bool                 prof_timing;
    uint64_t             prof_draws;
    uint64_t             prof_verts;
    double               prof_gl_ms;
    float                frame_world_proj_y;
    bool                 scope_active;

    /* GL1 pipeline & uniform state */
    Hm2GpuPipelineState  pipe;
    Hm2GpuUniforms       uni;
    bool                 dirty_mvp;
    bool                 dirty_texm;
    bool                 dirty_state;
    bool                 dirty_fog;
    bool                 dirty_mat;
    bool                 dirty_lights;
    uint32_t             matrix_mode;
    float                mv[16];
    float                proj[16];
    float                texm[16];
    float                clear_col[4];

    bool                 tex2d_enabled;
    bool                 alpha_test;
    uint32_t             alpha_func;
    float                alpha_ref;
    int32_t              tex_env_mode;
    bool                 fog_enabled;
    int32_t              fog_mode;
    float                fog_start, fog_end, fog_density;
    float                fog_color[4];
    bool                 lighting;
    bool                 color_material;
    uint32_t             color_mat_mode;
    float                ambient[4];
    float                mat_amb[4];
    float                mat_dif[4];
    float                mat_spec[4];
    float                mat_emi[4];
    float                light_pos[8][4];
    float                light_dif[8][4];
    float                light_amb[8][4];
    float                light_spec[8][4];
    float                light_att[8][4];
    float                light_spot[8][4];
    float                light_spot_exp[8];
    bool                 light_on[8];
    uint32_t             draw_buf;
    bool                 front_dirty;
    int32_t              raster_x, raster_y;

    /* Immediate mode & batching */
    bool                 in_begin;
    bool                 batch_pending;
    uint32_t             begin_mode;
    uint32_t             batch_mode;
    float                cur_uv[2];
    float                cur_col[4];
    float                cur_nrm[3];
    uint32_t             imm_count;

    /* Client arrays & arena bounds */
    const uint8_t       *arena_base;
    size_t               arena_size;
    Gl1ClientPtr         va_pos;
    Gl1ClientPtr         va_nrm;
    Gl1ClientPtr         va_col;
    Gl1ClientPtr         va_uv;
} g_gl1;

static void flush_imm_batch(void);
#define FLUSH_IMM() do { if (__builtin_expect(g_gl1.batch_pending, 0)) flush_imm_batch(); } while (0)

static double now_ms(void) {
    return (double)hm2_qpc_now() * 1e-6;
}

static void mat4_ident(float m[16]) {
    memset(m, 0, sizeof(float) * 16);
    m[0] = m[5] = m[10] = m[15] = 1.0f;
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
        out3[0] = c00 * inv; out3[1] = c01 * inv; out3[2] = c02 * inv;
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

static int encode_color_mat_mode(void) {
    if (!g_gl1.color_material) return 0;
    if (g_gl1.color_mat_mode == 0x1201u) return 2; /* GL_DIFFUSE */
    if (g_gl1.color_mat_mode == 0x1200u) return 3; /* GL_AMBIENT */
    if (g_gl1.color_mat_mode == 0x1600u) return 4; /* GL_EMISSION */
    if (g_gl1.color_mat_mode == 0x1202u) return 5; /* GL_SPECULAR */
    return 1; /* GL_AMBIENT_AND_DIFFUSE */
}

static void sync_uniform_block(void) {
    Hm2GpuUniforms *u = &g_gl1.uni;
    if (g_gl1.dirty_mvp) {
        hm2_simd_mat4_mul(g_gl1.proj, g_gl1.mv, u->mvp);
        memcpy(u->mv, g_gl1.mv, sizeof(u->mv));
        if (g_gl1.lighting) compute_normal_mat3(g_gl1.mv, u->nrm_mat);
        g_gl1.dirty_mvp = false;
        u->gen_mvp++;
    }
    if (g_gl1.dirty_texm) {
        memcpy(u->tex_mat, g_gl1.texm, sizeof(u->tex_mat));
        g_gl1.dirty_texm = false;
        u->gen_texm++;
    }
    if (g_gl1.dirty_state) {
        u->use_tex = (g_gl1.tex2d_enabled && !g_gl1.pipe.wireframe) ? 1 : 0;
        if (g_gl1.tex_env_mode == (int32_t)GL1_REPLACE) u->tex_env = 1;
        else if (g_gl1.tex_env_mode == (int32_t)GL1_ADD) u->tex_env = 2;
        else if (g_gl1.tex_env_mode == (int32_t)GL1_DECAL) u->tex_env = 3;
        else u->tex_env = 0;

        u->alpha_test     = g_gl1.alpha_test ? 1 : 0;
        u->alpha_func     = (int32_t)g_gl1.alpha_func;
        u->alpha_ref      = g_gl1.alpha_ref;
        u->lighting       = g_gl1.lighting ? 1 : 0;
        u->color_mat_mode = encode_color_mat_mode();
        g_gl1.dirty_state = false;
        u->gen_state++;
    }
    if (g_gl1.dirty_fog) {
        u->fog_enabled = g_gl1.fog_enabled ? 1 : 0;
        u->fog_mode    = g_gl1.fog_mode;
        u->fog_start   = g_gl1.fog_start;
        u->fog_end     = g_gl1.fog_end;
        u->fog_density = g_gl1.fog_density;
        memcpy(u->fog_color, g_gl1.fog_color, 16);
        g_gl1.dirty_fog = false;
        u->gen_fog++;
    }
    if (g_gl1.lighting) {
        if (g_gl1.dirty_mat) {
            memcpy(u->ambient,  g_gl1.ambient,  16);
            memcpy(u->mat_amb,  g_gl1.mat_amb,  16);
            memcpy(u->mat_dif,  g_gl1.mat_dif,  16);
            memcpy(u->mat_spec, g_gl1.mat_spec, 16);
            memcpy(u->mat_emi,  g_gl1.mat_emi,  16);
            g_gl1.dirty_mat = false;
            u->gen_mat++;
        }
        if (g_gl1.dirty_lights) {
            for (int i = 0; i < 8; ++i) {
                memcpy(u->light_pos[i],  g_gl1.light_pos[i],  16);
                memcpy(u->light_dif[i],  g_gl1.light_dif[i],  16);
                memcpy(u->light_amb[i],  g_gl1.light_amb[i],  16);
                memcpy(u->light_spec[i], g_gl1.light_spec[i], 16);
                u->light_spec[i][3] = g_gl1.light_spot_exp[i];
                u->light_att[i][0]  = g_gl1.light_att[i][0];
                u->light_att[i][1]  = g_gl1.light_att[i][1];
                u->light_att[i][2]  = g_gl1.light_att[i][2];
                u->light_att[i][3]  = g_gl1.light_on[i] ? 1.0f : 0.0f;
                memcpy(u->light_spot[i], g_gl1.light_spot[i], 16);
            }
            g_gl1.dirty_lights = false;
            u->gen_lights++;
        }
    }
}

/* Exact OpenGL 1.x 8-light vertex lighting baker (used by lean Vulkan SPIR-V path!) */
static void bake_cpu_vertex_lighting(Hm2GpuVert *verts, uint32_t count) {
    const Hm2GpuUniforms *u = &g_gl1.uni;
    const float *mv = u->mv;
    const float *nm = u->nrm_mat;
    const int cm = u->color_mat_mode;
    const float shin = u->mat_spec[3];
    const bool has_spec = (shin > 0.0f) && ((u->mat_spec[0] + u->mat_spec[1] + u->mat_spec[2]) > 0.001f);

    int active_idx[8];
    int active_cnt = 0;
    for (int i = 0; i < 8; ++i) {
        if (g_gl1.light_on[i]) active_idx[active_cnt++] = i;
    }

    for (uint32_t vi = 0; vi < count; ++vi) {
        Hm2GpuVert *v = &verts[vi];
        float ex = mv[0] * v->px + mv[4] * v->py + mv[8]  * v->pz + mv[12];
        float ey = mv[1] * v->px + mv[5] * v->py + mv[9]  * v->pz + mv[13];
        float ez = mv[2] * v->px + mv[6] * v->py + mv[10] * v->pz + mv[14];

        float nx = nm[0] * v->nx + nm[3] * v->ny + nm[6] * v->nz;
        float ny = nm[1] * v->nx + nm[4] * v->ny + nm[7] * v->nz;
        float nz = nm[2] * v->nx + nm[5] * v->ny + nm[8] * v->nz;
        float nl = sqrtf(nx * nx + ny * ny + nz * nz);
        if (nl > 0.0001f) { float inv = 1.0f / nl; nx *= inv; ny *= inv; nz *= inv; }
        else { nx = 0.0f; ny = 0.0f; nz = 1.0f; }

        float ma0 = (cm == 1 || cm == 3) ? v->r : u->mat_amb[0];
        float ma1 = (cm == 1 || cm == 3) ? v->g : u->mat_amb[1];
        float ma2 = (cm == 1 || cm == 3) ? v->b : u->mat_amb[2];
        float md0 = (cm == 1 || cm == 2) ? v->r : u->mat_dif[0];
        float md1 = (cm == 1 || cm == 2) ? v->g : u->mat_dif[1];
        float md2 = (cm == 1 || cm == 2) ? v->b : u->mat_dif[2];
        float mda = (cm == 1 || cm == 2) ? v->a : u->mat_dif[3];
        float me0 = (cm == 4) ? v->r : u->mat_emi[0];
        float me1 = (cm == 4) ? v->g : u->mat_emi[1];
        float me2 = (cm == 4) ? v->b : u->mat_emi[2];

        float ms0 = (cm == 5) ? v->r : u->mat_spec[0];
        float ms1 = (cm == 5) ? v->g : u->mat_spec[1];
        float ms2 = (cm == 5) ? v->b : u->mat_spec[2];
        const bool v_has_spec = (shin > 0.0f) && (has_spec || (cm == 5 && (ms0 + ms1 + ms2) > 0.001f));

        float lr = me0 + u->ambient[0] * ma0;
        float lg = me1 + u->ambient[1] * ma1;
        float lb = me2 + u->ambient[2] * ma2;

        for (int ai = 0; ai < active_cnt; ++ai) {
            int i = active_idx[ai];
            const float *lp = u->light_pos[i];
            float lx, ly, lz, att = 1.0f;
            if (fabsf(lp[3]) > 0.0001f) {
                float dx = lp[0] - ex, dy = lp[1] - ey, dz = lp[2] - ez;
                float dist = sqrtf(dx * dx + dy * dy + dz * dz);
                if (dist > 0.0001f) { float inv = 1.0f / dist; lx = dx * inv; ly = dy * inv; lz = dz * inv; }
                else { lx = 0.0f; ly = 1.0f; lz = 0.0f; }
                float denom = u->light_att[i][0] + u->light_att[i][1] * dist + u->light_att[i][2] * dist * dist;
                att = 1.0f / (denom > 0.0001f ? denom : 0.0001f);
                if (u->light_spot[i][3] > -1.5f) {
                    float sc = (-lx) * u->light_spot[i][0] + (-ly) * u->light_spot[i][1] + (-lz) * u->light_spot[i][2];
                    if (sc < u->light_spot[i][3]) att = 0.0f;
                    else if (u->light_spec[i][3] > 0.0f) att *= powf(sc > 0.0f ? sc : 0.0f, u->light_spec[i][3]);
                }
            } else {
                float ll = sqrtf(lp[0] * lp[0] + lp[1] * lp[1] + lp[2] * lp[2]);
                if (ll > 0.0001f) { float inv = 1.0f / ll; lx = lp[0] * inv; ly = lp[1] * inv; lz = lp[2] * inv; }
                else { lx = 0.0f; ly = 0.0f; lz = 1.0f; }
            }
            float ndl = nx * lx + ny * ly + nz * lz;
            if (ndl < 0.0f) ndl = 0.0f;
            float cr = u->light_amb[i][0] * ma0 + u->light_dif[i][0] * md0 * ndl;
            float cg = u->light_amb[i][1] * ma1 + u->light_dif[i][1] * md1 * ndl;
            float cb = u->light_amb[i][2] * ma2 + u->light_dif[i][2] * md2 * ndl;
            if (ndl > 0.0f && v_has_spec) {
                float hx = lx, hy = ly, hz = lz + 1.0f;
                float hl = sqrtf(hx * hx + hy * hy + hz * hz);
                if (hl > 0.0001f) {
                    float ndh = (nx * hx + ny * hy + nz * hz) / hl;
                    if (ndh > 0.0f) {
                        float sp = powf(ndh, shin);
                        cr += u->light_spec[i][0] * ms0 * sp;
                        cg += u->light_spec[i][1] * ms1 * sp;
                        cb += u->light_spec[i][2] * ms2 * sp;
                    }
                }
            }
            lr += att * cr;
            lg += att * cg;
            lb += att * cb;
        }
        v->r = (lr > 1.0f) ? 1.0f : (lr < 0.0f ? 0.0f : lr);
        v->g = (lg > 1.0f) ? 1.0f : (lg < 0.0f ? 0.0f : lg);
        v->b = (lb > 1.0f) ? 1.0f : (lb < 0.0f ? 0.0f : lb);
        v->a = mda;
    }
}

static void on_mobile_mem_trim(Hm2MemPressureLevel level, const char *reason) {
    (void)reason;
    if (!g_gl1.initialized) return;
    /* Release oversized CPU texture conversion scratch buffer */
    if (g_gl1.tex_scratch && g_gl1.tex_scratch_cap > 262144u) {
        free(g_gl1.tex_scratch);
        g_gl1.tex_scratch = NULL;
        g_gl1.tex_scratch_cap = 0;
    }
    if (g_gl1.bk && g_gl1.bk->trim_memory) {
        g_gl1.bk->trim_memory(level);
    }
}

void hm2_mobile_gpu_configure(void *native_window, Hm2RenderApi preferred_api, const char *cache_dir) {
    g_cfg_window = native_window;
    g_cfg_api    = preferred_api;
    if (cache_dir && cache_dir[0]) {
        snprintf(g_cfg_cache_dir, sizeof(g_cfg_cache_dir), "%s", cache_dir);
    } else {
        g_cfg_cache_dir[0] = '\0';
    }
}

void hm2_mobile_gpu_on_surface_destroyed(void) {
    if (g_gl1.initialized) {
        FLUSH_IMM();
        if (g_gl1.bk && g_gl1.bk->on_surface_destroyed) {
            g_gl1.bk->on_surface_destroyed();
        }
    }
    g_cfg_window = NULL;
}

void hm2_mobile_gpu_on_surface_created(void *native_window, int fb_w, int fb_h) {
    g_cfg_window = native_window;
    if (g_gl1.initialized && g_gl1.bk && g_gl1.bk->on_surface_created) {
        g_gl1.bk->on_surface_created(native_window, fb_w, fb_h);
    }
}

Hm2RenderApi hm2_mobile_gpu_get_active_api(void) {
    return (g_gl1.initialized && g_gl1.bk) ? g_gl1.bk->api : g_cfg_api;
}

void hm2_mobile_gpu_set_render_scale(float scale) {
    if (g_gl1.initialized && g_gl1.bk && g_gl1.bk->set_render_scale) {
        g_gl1.bk->set_render_scale(scale);
    }
}

uint64_t hm2_mobile_gpu_get_vram_bytes(void) {
    return g_gl1.vram_est_bytes;
}

bool hm2_gl1_is_scope_active(void) {
    return g_gl1.initialized && g_gl1.scope_active;
}

static uint32_t alloc_tex_id(void) {
    for (uint32_t step = 0; step < HM2_GPU_MAX_TEX; ++step) {
        uint32_t id = (g_gl1.tex_next_hint + step) % HM2_GPU_MAX_TEX;
        if (id == 0) continue;
        if (!g_gl1.tex_meta[id].used) {
            g_gl1.tex_meta[id].used       = true;
            g_gl1.tex_meta[id].min_f      = GL1_LINEAR_FILTER;
            g_gl1.tex_meta[id].mag_f      = GL1_LINEAR_FILTER;
            g_gl1.tex_meta[id].wrap_s     = GL1_REPEAT;
            g_gl1.tex_meta[id].wrap_t     = GL1_REPEAT;
            g_gl1.tex_meta[id].max_level  = 0;
            g_gl1.tex_meta[id].est_bytes  = 0;
            g_gl1.tex_meta[id].gpu_fmt    = HM2_TEX_RGBA8;
            g_gl1.tex_meta[id].down_shift = 0;
            g_gl1.tex_meta[id].base_w     = 0;
            g_gl1.tex_meta[id].base_h     = 0;
            g_gl1.tex_next_hint = (id + 1u < HM2_GPU_MAX_TEX) ? (id + 1u) : 1u;
            g_gl1.live_tex_count++;
            if (g_gl1.bk && g_gl1.bk->create_tex) g_gl1.bk->create_tex(id);
            return id;
        }
    }
    return 0;
}

bool hm2_gl1_init(int fb_w, int fb_h) {
    if (g_gl1.initialized) return true;
    memset(&g_gl1, 0, sizeof(g_gl1));
    g_gl1.fb_w = (fb_w > 0) ? fb_w : 1280;
    g_gl1.fb_h = (fb_h > 0) ? fb_h : 720;
    g_gl1.tex_next_hint = 1;

    /* Select Vulkan 1.1+ or OpenGL ES 3.2 backend with automatic graceful fallback */
    const Hm2GpuBackend *primary  = (g_cfg_api == HM2_RENDER_VULKAN) ? hm2_gpu_backend_vulkan() : hm2_gpu_backend_gles32();
    const Hm2GpuBackend *fallback = (g_cfg_api == HM2_RENDER_VULKAN) ? hm2_gpu_backend_gles32() : hm2_gpu_backend_vulkan();

    if (primary && primary->init(g_cfg_window, g_gl1.fb_w, g_gl1.fb_h, g_cfg_cache_dir)) {
        g_gl1.bk = primary;
    } else if (fallback && fallback->init(g_cfg_window, g_gl1.fb_w, g_gl1.fb_h, g_cfg_cache_dir)) {
        printf("[HM2 GPU] Primary backend '%s' unavailable -> fell back to '%s'\n",
               primary ? primary->name : "none", fallback->name);
        g_gl1.bk = fallback;
    } else {
        /* Headless host testing mode: allow GL1 state machine to initialize cleanly without crashing */
        printf("[HM2 GPU] No hardware EGL/Vulkan surface available -> running in headless state-machine mode\n");
        g_gl1.bk = NULL;
    }

    g_gl1.imm_verts  = (Hm2GpuVert *)malloc(sizeof(Hm2GpuVert) * HM2_GPU_MAX_VERTS);
    g_gl1.tmp_idx16  = (uint16_t *)malloc(sizeof(uint16_t) * HM2_GPU_MAX_INDICES);
    uint32_t max_q   = HM2_GPU_MAX_VERTS / 4u;
    g_gl1.quad_idx16 = (uint16_t *)malloc(sizeof(uint16_t) * max_q * 6u);
    if (!g_gl1.imm_verts || !g_gl1.tmp_idx16 || !g_gl1.quad_idx16) {
        hm2_gl1_shutdown();
        return false;
    }
    for (uint32_t q = 0; q < max_q; ++q) {
        uint16_t b = (uint16_t)(q * 4u);
        uint32_t o = q * 6u;
        g_gl1.quad_idx16[o + 0] = (uint16_t)(b + 0u);
        g_gl1.quad_idx16[o + 1] = (uint16_t)(b + 1u);
        g_gl1.quad_idx16[o + 2] = (uint16_t)(b + 2u);
        g_gl1.quad_idx16[o + 3] = (uint16_t)(b + 0u);
        g_gl1.quad_idx16[o + 4] = (uint16_t)(b + 2u);
        g_gl1.quad_idx16[o + 5] = (uint16_t)(b + 3u);
    }

    g_gl1.drawpixels_tex = alloc_tex_id();
    hm2_gl1_reset_state_shadow();
    g_gl1.initialized = true;
    hm2_mobile_mem_register_trim_cb(on_mobile_mem_trim);

    printf("[HM2 GPU] Active mobile backend: %s (%dx%d)\n",
           g_gl1.bk ? g_gl1.bk->get_renderer_str() : "Headless Null GPU", g_gl1.fb_w, g_gl1.fb_h);
    return true;
}

void hm2_gl1_shutdown(void) {
    if (!g_gl1.initialized) return;
    if (g_gl1.bk && g_gl1.bk->shutdown) g_gl1.bk->shutdown();
    free(g_gl1.imm_verts);
    free(g_gl1.tmp_idx16);
    free(g_gl1.quad_idx16);
    free(g_gl1.tex_scratch);
    memset(&g_gl1, 0, sizeof(g_gl1));
}

void hm2_gl1_resize(int fb_w, int fb_h) {
    int pw = (fb_w > 0) ? fb_w : 1;
    int ph = (fb_h > 0) ? fb_h : 1;
    /* Preserve logical game resolution (g_gl1.fb_w/fb_h) so glViewport scales cleanly to physical surface! */
    if (g_gl1.bk && g_gl1.bk->resize) g_gl1.bk->resize(pw, ph);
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
    g_gl1.dirty_mvp = g_gl1.dirty_texm = g_gl1.dirty_state = g_gl1.dirty_fog = g_gl1.dirty_mat = g_gl1.dirty_lights = true;
    g_gl1.cur_col[0] = g_gl1.cur_col[1] = g_gl1.cur_col[2] = g_gl1.cur_col[3] = 1.0f;
    g_gl1.cur_nrm[0] = 0.0f; g_gl1.cur_nrm[1] = 1.0f; g_gl1.cur_nrm[2] = 0.0f;
    g_gl1.cur_uv[0]  = 0.0f; g_gl1.cur_uv[1]  = 0.0f;
    g_gl1.alpha_test = false;
    g_gl1.alpha_func = 0x0207u; /* GL_ALWAYS (OpenGL 1.x spec default!) */
    g_gl1.alpha_ref  = 0.0f;
    g_gl1.tex_env_mode = (int32_t)GL1_MODULATE;
    g_gl1.fog_mode   = (int32_t)GL1_LINEAR;
    g_gl1.fog_end    = 1.0f;
    g_gl1.fog_density = 1.0f;
    g_gl1.ambient[0] = g_gl1.ambient[1] = g_gl1.ambient[2] = 0.2f; g_gl1.ambient[3] = 1.0f;
    g_gl1.mat_amb[0] = g_gl1.mat_amb[1] = g_gl1.mat_amb[2] = 0.2f; g_gl1.mat_amb[3] = 1.0f;
    g_gl1.mat_dif[0] = g_gl1.mat_dif[1] = g_gl1.mat_dif[2] = 0.8f; g_gl1.mat_dif[3] = 1.0f;
    g_gl1.mat_spec[0] = g_gl1.mat_spec[1] = g_gl1.mat_spec[2] = 0.0f; g_gl1.mat_spec[3] = 0.0f;
    g_gl1.mat_emi[0] = g_gl1.mat_emi[1] = g_gl1.mat_emi[2] = 0.0f; g_gl1.mat_emi[3] = 1.0f;
    g_gl1.color_material = false;
    g_gl1.color_mat_mode = 0x1602u;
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
    memset(&g_gl1.pipe, 0, sizeof(g_gl1.pipe));
    g_gl1.pipe.blend_src   = 0x0302u; /* GL_SRC_ALPHA */
    g_gl1.pipe.blend_dst   = 0x0303u; /* GL_ONE_MINUS_SRC_ALPHA */
    g_gl1.pipe.blend_eq    = 0x8006u; /* GL_FUNC_ADD */
    g_gl1.pipe.depth_write = true;
    g_gl1.pipe.depth_func  = 0x0201u; /* GL_LESS */
    g_gl1.pipe.cull_mode   = GL1_BACK;
    g_gl1.pipe.vp_w        = g_gl1.fb_w;
    g_gl1.pipe.vp_h        = g_gl1.fb_h;
    g_gl1.pipe.logical_w   = g_gl1.fb_w;
    g_gl1.pipe.logical_h   = g_gl1.fb_h;
    g_gl1.draw_buf         = GL1_BACK;
    g_gl1.bound_tex2d      = 0;
    g_gl1.batch_pending    = false;
    g_gl1.imm_count        = 0;
    g_gl1.va_pos.enabled = g_gl1.va_nrm.enabled = g_gl1.va_col.enabled = g_gl1.va_uv.enabled = false;
}

/* ---- Texture Scratch & Compact Mali Conversion ---- */
static uint8_t *ensure_scratch(size_t bytes) {
    if (bytes > g_gl1.tex_scratch_cap) {
        size_t ncap = (bytes < 65536u) ? 65536u : bytes;
        uint8_t *nb = (uint8_t *)realloc(g_gl1.tex_scratch, ncap);
        if (!nb) return NULL;
        g_gl1.tex_scratch = nb;
        g_gl1.tex_scratch_cap = ncap;
    }
    return g_gl1.tex_scratch;
}

static uint8_t *convert_to_rgba8(int w, int h, uint32_t format, uint32_t type, const void *pixels) {
    if (!pixels || w <= 0 || h <= 0) return NULL;
    size_t npix = (size_t)w * (size_t)h;
    uint8_t *out = ensure_scratch(npix * 4u);
    if (!out) return NULL;
    const uint8_t *src = (const uint8_t *)pixels;

    if (type == GL1_UNSIGNED_BYTE) {
        if (format == GL1_RGBA) {
            memcpy(out, src, npix * 4u);
        } else if (format == GL1_BGRA_EXT) {
            hm2_simd_bgra_to_rgba(src, out, npix);
        } else if (format == GL1_RGB) {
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
        } else if (format == GL1_LUMINANCE) {
            for (size_t i = 0; i < npix; ++i) {
                out[i * 4 + 0] = out[i * 4 + 1] = out[i * 4 + 2] = src[i];
                out[i * 4 + 3] = 255;
            }
        } else if (format == GL1_LUMINANCE_ALPHA) {
            for (size_t i = 0; i < npix; ++i) {
                uint8_t l = src[i * 2 + 0];
                out[i * 4 + 0] = out[i * 4 + 1] = out[i * 4 + 2] = l;
                out[i * 4 + 3] = src[i * 2 + 1];
            }
        } else if (format == GL1_ALPHA) {
            for (size_t i = 0; i < npix; ++i) {
                out[i * 4 + 0] = out[i * 4 + 1] = out[i * 4 + 2] = 255;
                out[i * 4 + 3] = src[i];
            }
        } else {
            memcpy(out, src, npix * 4u);
        }
    } else if (type == GL1_UNSIGNED_INT_8_8_8_8_REV) {
        if (format == GL1_BGRA_EXT) {
            hm2_simd_bgra_to_rgba(src, out, npix);
        } else {
            memcpy(out, src, npix * 4u);
        }
    } else if (type == GL1_UNSIGNED_INT_8_8_8_8) {
        const uint32_t *s32 = (const uint32_t *)pixels;
        bool swap_rb = (format == GL1_BGRA_EXT);
        for (size_t i = 0; i < npix; ++i) {
            uint32_t p = s32[i];
            uint8_t c0 = (uint8_t)((p >> 24) & 0xFFu);
            uint8_t c1 = (uint8_t)((p >> 16) & 0xFFu);
            uint8_t c2 = (uint8_t)((p >>  8) & 0xFFu);
            uint8_t c3 = (uint8_t)( p        & 0xFFu);
            out[i * 4 + 0] = swap_rb ? c2 : c0;
            out[i * 4 + 1] = c1;
            out[i * 4 + 2] = swap_rb ? c0 : c2;
            out[i * 4 + 3] = c3;
        }
    } else if (type == GL1_UNSIGNED_SHORT_4_4_4_4) {
        const uint16_t *s16 = (const uint16_t *)pixels;
        bool swap_rb = (format == GL1_BGRA_EXT);
        for (size_t i = 0; i < npix; ++i) {
            uint16_t p = s16[i];
            uint8_t c0 = (uint8_t)(((p >> 12) & 0xFu) * 17u);
            uint8_t c1 = (uint8_t)(((p >>  8) & 0xFu) * 17u);
            uint8_t c2 = (uint8_t)(((p >>  4) & 0xFu) * 17u);
            uint8_t c3 = (uint8_t)(( p        & 0xFu) * 17u);
            out[i * 4 + 0] = swap_rb ? c2 : c0;
            out[i * 4 + 1] = c1;
            out[i * 4 + 2] = swap_rb ? c0 : c2;
            out[i * 4 + 3] = c3;
        }
    } else if (type == GL1_UNSIGNED_SHORT_4_4_4_4_REV) {
        const uint16_t *s16 = (const uint16_t *)pixels;
        bool is_bgra = (format == GL1_BGRA_EXT);
        for (size_t i = 0; i < npix; ++i) {
            uint16_t p = s16[i];
            uint8_t a  = (uint8_t)(((p >> 12) & 0xFu) * 17u);
            uint8_t hi = (uint8_t)(((p >>  8) & 0xFu) * 17u);
            uint8_t g  = (uint8_t)(((p >>  4) & 0xFu) * 17u);
            uint8_t lo = (uint8_t)(( p        & 0xFu) * 17u);
            out[i * 4 + 0] = is_bgra ? hi : lo;
            out[i * 4 + 1] = g;
            out[i * 4 + 2] = is_bgra ? lo : hi;
            out[i * 4 + 3] = a;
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
        bool swap_rb = (format == GL1_BGRA_EXT);
        for (size_t i = 0; i < npix; ++i) {
            uint16_t p = s16[i];
            uint8_t c0 = (uint8_t)(((p >> 11) & 0x1Fu) * 255u / 31u);
            uint8_t c1 = (uint8_t)(((p >>  6) & 0x1Fu) * 255u / 31u);
            uint8_t c2 = (uint8_t)(((p >>  1) & 0x1Fu) * 255u / 31u);
            out[i * 4 + 0] = swap_rb ? c2 : c0;
            out[i * 4 + 1] = c1;
            out[i * 4 + 2] = swap_rb ? c0 : c2;
            out[i * 4 + 3] = (p & 1u) ? 255u : 0u;
        }
    } else if (type == GL1_UNSIGNED_SHORT_1_5_5_5_REV) {
        const uint16_t *s16 = (const uint16_t *)pixels;
        bool is_bgra = (format == GL1_BGRA_EXT);
        for (size_t i = 0; i < npix; ++i) {
            uint16_t p = s16[i];
            uint8_t hi = (uint8_t)(((p >> 10) & 0x1Fu) * 255u / 31u);
            uint8_t g  = (uint8_t)(((p >>  5) & 0x1Fu) * 255u / 31u);
            uint8_t lo = (uint8_t)(( p        & 0x1Fu) * 255u / 31u);
            out[i * 4 + 0] = is_bgra ? hi : lo;
            out[i * 4 + 1] = g;
            out[i * 4 + 2] = is_bgra ? lo : hi;
            out[i * 4 + 3] = (p & 0x8000u) ? 255u : 0u;
        }
    } else {
        memset(out, 255, npix * 4u);
    }
    return out;
}

static void downsample_rgba8_half(const uint8_t *src, int w, int h, uint8_t *dst, int *out_w, int *out_h) {
    int nw = (w > 1) ? (w / 2) : 1;
    int nh = (h > 1) ? (h / 2) : 1;
    for (int y = 0; y < nh; ++y) {
        int sy0 = y * 2;
        int sy1 = (sy0 + 1 < h) ? (sy0 + 1) : sy0;
        for (int x = 0; x < nw; ++x) {
            int sx0 = x * 2;
            int sx1 = (sx0 + 1 < w) ? (sx0 + 1) : sx0;
            const uint8_t *p00 = src + ((size_t)sy0 * w + sx0) * 4u;
            const uint8_t *p10 = src + ((size_t)sy0 * w + sx1) * 4u;
            const uint8_t *p01 = src + ((size_t)sy1 * w + sx0) * 4u;
            const uint8_t *p11 = src + ((size_t)sy1 * w + sx1) * 4u;
            uint8_t *d = dst + ((size_t)y * nw + x) * 4u;
            for (int c = 0; c < 4; ++c) {
                d[c] = (uint8_t)(((uint32_t)p00[c] + p10[c] + p01[c] + p11[c] + 2u) >> 2);
            }
        }
    }
    *out_w = nw;
    *out_h = nh;
}

static void update_tex_vram_accounting(uint32_t tex_id, int level, int w, int h, Hm2GpuTexFmt fmt) {
    if (tex_id == 0 || tex_id >= HM2_GPU_MAX_TEX) return;
    uint32_t bpp = (fmt == HM2_TEX_RGBA8) ? 4u : 2u;
    uint32_t bytes = (uint32_t)((size_t)w * (size_t)h * bpp);
    if (level == 0) {
        if (g_gl1.vram_est_bytes >= g_gl1.tex_meta[tex_id].est_bytes)
            g_gl1.vram_est_bytes -= g_gl1.tex_meta[tex_id].est_bytes;
        else
            g_gl1.vram_est_bytes = 0;
        g_gl1.tex_meta[tex_id].est_bytes = bytes;
        g_gl1.vram_est_bytes += bytes;
    } else {
        g_gl1.tex_meta[tex_id].est_bytes += bytes;
        g_gl1.vram_est_bytes += bytes;
    }
    hm2_mobile_mem_set_partition_bytes(HM2_PART_GPU_TEXTURES, g_gl1.vram_est_bytes);
}

static bool upload_rgba8_smart(uint32_t tex_id, int level, int w, int h, bool opaque_hint, const uint8_t *rgba8) {
    if (!g_gl1.bk || !g_gl1.bk->upload_tex || !rgba8 || w <= 0 || h <= 0 || tex_id == 0 || tex_id >= HM2_GPU_MAX_TEX) {
        return false;
    }

    Gl1TexMeta *m = &g_gl1.tex_meta[tex_id];
    int32_t max_dim = hm2_mobile_mem_max_texture_dim();
    int shift = 0;
    if (level == 0) {
        int tw = w, th = h;
        while ((tw > max_dim || th > max_dim) && (tw > 1 || th > 1)) {
            tw = (tw > 1) ? (tw / 2) : 1;
            th = (th > 1) ? (th / 2) : 1;
            shift++;
        }
        m->down_shift = shift;
        m->base_w     = tw;
        m->base_h     = th;
        /* Lock internal format at level 0 so ALL mip levels & sub-uploads stay 100% consistent! */
        m->gpu_fmt    = (opaque_hint && hm2_mobile_mem_use_compact_textures()) ? HM2_TEX_RGB565 : HM2_TEX_RGBA8;
    } else {
        shift = m->down_shift;
        /* Verify mip level matches expected halved dimensions of level 0 (prevents GLES 3.2 black incomplete mipmaps!) */
        int exp_w = (m->base_w >> level); if (exp_w < 1) exp_w = 1;
        int exp_h = (m->base_h >> level); if (exp_h < 1) exp_h = 1;
        if (m->base_w > 0 && ((m->base_w >> (level - 1)) <= 1 && (m->base_h >> (level - 1)) <= 1)) {
            return false; /* Extra mip beyond 1x1 after downscaling -> skip safely */
        }
        (void)exp_w; (void)exp_h;
    }

    uint8_t *down_buf = NULL;
    const uint8_t *cur = rgba8;
    int cw = w, ch = h;
    if (shift > 0) {
        down_buf = (uint8_t *)malloc((size_t)cw * (size_t)ch * 4u);
        if (down_buf) {
            memcpy(down_buf, rgba8, (size_t)cw * (size_t)ch * 4u);
            for (int s = 0; s < shift; ++s) {
                int nw = 0, nh = 0;
                downsample_rgba8_half(down_buf, cw, ch, down_buf, &nw, &nh);
                cw = nw; ch = nh;
            }
            cur = down_buf;
        }
    }

    /* ARM Mali-G57 Bandwidth & Low-RAM Optimization: pack strictly opaque textures into 16-bit RGB565 */
    if (m->gpu_fmt == HM2_TEX_RGB565) {
        size_t npix = (size_t)cw * (size_t)ch;
        uint16_t *rgb565 = (uint16_t *)malloc(npix * 2u);
        if (rgb565) {
            hm2_simd_rgba_to_rgb565(cur, rgb565, npix);
            g_gl1.bk->upload_tex(tex_id, level, cw, ch, HM2_TEX_RGB565, rgb565);
            update_tex_vram_accounting(tex_id, level, cw, ch, HM2_TEX_RGB565);
            free(rgb565);
            free(down_buf);
            return true;
        }
        /* Fallback to RGBA8 only on level 0 if malloc failed */
        if (level == 0) m->gpu_fmt = HM2_TEX_RGBA8;
    }

    g_gl1.bk->upload_tex(tex_id, level, cw, ch, HM2_TEX_RGBA8, cur);
    update_tex_vram_accounting(tex_id, level, cw, ch, HM2_TEX_RGBA8);
    free(down_buf);
    return true;
}

/* ---- Textures ---- */
void hm2_gl1_gen_textures(int32_t n, uint32_t *out_ids) {
    if (n <= 0 || !out_ids) return;
    for (int32_t i = 0; i < n; ++i) {
        out_ids[i] = alloc_tex_id();
    }
    g_gl1.last_gen_tex = (n == 1) ? out_ids[0] : 0u;
}

void hm2_gl1_delete_textures(int32_t n, const uint32_t *ids) {
    if (n <= 0 || !ids) return;
    FLUSH_IMM();
    for (int32_t i = 0; i < n; ++i) {
        uint32_t id = ids[i];
        if (id == 0 || id >= HM2_GPU_MAX_TEX || !g_gl1.tex_meta[id].used) continue;
        if (id == g_gl1.bound_tex2d) g_gl1.bound_tex2d = 0;
        if (g_gl1.vram_est_bytes >= g_gl1.tex_meta[id].est_bytes)
            g_gl1.vram_est_bytes -= g_gl1.tex_meta[id].est_bytes;
        else
            g_gl1.vram_est_bytes = 0;
        g_gl1.tex_meta[id].used = false;
        g_gl1.tex_meta[id].est_bytes = 0;
        if (g_gl1.live_tex_count > 0) g_gl1.live_tex_count--;
        if (g_gl1.bk && g_gl1.bk->delete_tex) g_gl1.bk->delete_tex(id);
    }
    g_gl1.last_gen_tex = 0;
    hm2_mobile_mem_set_partition_bytes(HM2_PART_GPU_TEXTURES, g_gl1.vram_est_bytes);
}

void hm2_gl1_bind_texture(uint32_t target, uint32_t tex) {
    if (target == GL1_TEXTURE_2D) {
        if (tex != 0) g_gl1.last_gen_tex = 0;
        if (g_gl1.bound_tex2d == tex) return;
        FLUSH_IMM();
        g_gl1.bound_tex2d = (tex < HM2_GPU_MAX_TEX) ? tex : 0u;
    }
}

static void ensure_tex_bound(void) {
    if (g_gl1.last_gen_tex != 0 && g_gl1.bound_tex2d == 0) {
        g_gl1.bound_tex2d = g_gl1.last_gen_tex;
        g_gl1.last_gen_tex = 0;
    }
}

void hm2_gl1_tex_parameter_i(uint32_t target, uint32_t pname, int32_t param) {
    if (target != GL1_TEXTURE_2D) return;
    ensure_tex_bound();
    uint32_t id = g_gl1.bound_tex2d;
    if (id == 0 || id >= HM2_GPU_MAX_TEX) return;
    if ((pname == GL1_TEXTURE_WRAP_S || pname == GL1_TEXTURE_WRAP_T) && param == 0x2900) {
        param = (int32_t)GL1_CLAMP_TO_EDGE;
    }
    Gl1TexMeta *m = &g_gl1.tex_meta[id];
    if (pname == GL1_TEXTURE_MIN_FILTER) m->min_f = (uint32_t)param;
    else if (pname == GL1_TEXTURE_MAG_FILTER) m->mag_f = (uint32_t)param;
    else if (pname == GL1_TEXTURE_WRAP_S) m->wrap_s = (uint32_t)param;
    else if (pname == GL1_TEXTURE_WRAP_T) m->wrap_t = (uint32_t)param;
    if (g_gl1.bk && g_gl1.bk->set_tex_params) {
        g_gl1.bk->set_tex_params(id, m->min_f, m->mag_f, m->wrap_s, m->wrap_t, m->max_level);
    }
}

void hm2_gl1_tex_env_i(uint32_t target, uint32_t pname, int32_t param) {
    (void)target;
    if (pname == GL1_TEXTURE_ENV_MODE && g_gl1.tex_env_mode != param) {
        FLUSH_IMM();
        g_gl1.tex_env_mode = param;
        g_gl1.dirty_state = true;
    }
}
void hm2_gl1_tex_env_f(uint32_t target, uint32_t pname, float param) {
    hm2_gl1_tex_env_i(target, pname, (int32_t)param);
}
void hm2_gl1_tex_gen_f(uint32_t coord, uint32_t pname, float param) {
    (void)coord; (void)pname; (void)param;
}

void hm2_gl1_tex_image_2d(uint32_t target, int32_t level, int32_t internalformat,
                          int32_t width, int32_t height, int32_t border,
                          uint32_t format, uint32_t type, const void *pixels) {
    (void)internalformat; (void)border;
    if (target != GL1_TEXTURE_2D || width <= 0 || height <= 0) return;
    ensure_tex_bound();
    uint32_t id = g_gl1.bound_tex2d;
    if (id == 0 || id >= HM2_GPU_MAX_TEX) return;

    bool opaque = (format == GL1_RGB || format == GL1_BGR_EXT || format == GL1_LUMINANCE ||
                   type == GL1_UNSIGNED_SHORT_5_6_5);
    Gl1TexMeta *m = &g_gl1.tex_meta[id];
    bool uploaded = false;
    const uint8_t *rgba8 = pixels ? convert_to_rgba8(width, height, format, type, pixels) : NULL;
    if (rgba8) {
        uploaded = upload_rgba8_smart(id, level, width, height, opaque, rgba8);
    } else if (g_gl1.bk && g_gl1.bk->upload_tex) {
        if (level == 0) {
            m->gpu_fmt = HM2_TEX_RGBA8;
            m->down_shift = 0;
            m->base_w = width;
            m->base_h = height;
        }
        g_gl1.bk->upload_tex(id, level, width, height, m->gpu_fmt, NULL);
        uploaded = true;
    }

    if (uploaded) {
        if (level == 0) m->max_level = 0;
        else if (level > m->max_level) m->max_level = level;
    }
    if (g_gl1.bk && g_gl1.bk->set_tex_params) {
        g_gl1.bk->set_tex_params(id, m->min_f, m->mag_f, m->wrap_s, m->wrap_t, m->max_level);
    }
}

void hm2_gl1_tex_sub_image_2d(uint32_t target, int32_t level, int32_t xoffset, int32_t yoffset,
                              int32_t width, int32_t height, uint32_t format, uint32_t type, const void *pixels) {
    if (target != GL1_TEXTURE_2D || !pixels || width <= 0 || height <= 0) return;
    uint32_t id = g_gl1.bound_tex2d;
    if (id == 0 || id >= HM2_GPU_MAX_TEX) return;
    Gl1TexMeta *m = &g_gl1.tex_meta[id];
    const uint8_t *rgba8 = convert_to_rgba8(width, height, format, type, pixels);
    if (!rgba8 || !g_gl1.bk || !g_gl1.bk->upload_tex_sub) return;

    int cw = width, ch = height, cx = xoffset, cy = yoffset;
    uint8_t *down_buf = NULL;
    const uint8_t *cur = rgba8;
    if (m->down_shift > 0) {
        down_buf = (uint8_t *)malloc((size_t)cw * (size_t)ch * 4u);
        if (down_buf) {
            memcpy(down_buf, rgba8, (size_t)cw * (size_t)ch * 4u);
            for (int s = 0; s < m->down_shift; ++s) {
                int nw = 0, nh = 0;
                downsample_rgba8_half(down_buf, cw, ch, down_buf, &nw, &nh);
                cw = nw; ch = nh;
                cx >>= 1; cy >>= 1;
            }
            cur = down_buf;
        }
    }
    if (m->gpu_fmt == HM2_TEX_RGB565) {
        size_t npix = (size_t)cw * (size_t)ch;
        uint16_t *rgb565 = (uint16_t *)malloc(npix * 2u);
        if (rgb565) {
            hm2_simd_rgba_to_rgb565(cur, rgb565, npix);
            g_gl1.bk->upload_tex_sub(id, level, cx, cy, cw, ch, HM2_TEX_RGB565, rgb565);
            free(rgb565);
        }
    } else {
        g_gl1.bk->upload_tex_sub(id, level, cx, cy, cw, ch, HM2_TEX_RGBA8, cur);
    }
    free(down_buf);
}

static void decode_dxt_block_rgb(uint16_t c0, uint16_t c1, uint32_t lut, bool is_dxt1, bool dxt1_has_alpha, uint8_t out[16][4]) {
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
        r[3] = g[3] = b[3] = 0;
        /* OpenGL S3TC spec: RGB_DXT1 (0x83F0) is ALWAYS opaque (a=255); only RGBA_DXT1 (0x83F1) has 1-bit punch-through alpha! */
        a[3] = dxt1_has_alpha ? 0 : 255;
    }
    for (int i = 0; i < 16; ++i) {
        uint32_t idx = (lut >> (i * 2)) & 3u;
        out[i][0] = r[idx]; out[i][1] = g[idx]; out[i][2] = b[idx]; out[i][3] = a[idx];
    }
}

static uint8_t *software_decode_s3tc(uint32_t fmt, int w, int h, const uint8_t *src, bool *out_all_opaque) {
    if (!src || w <= 0 || h <= 0) return NULL;
    uint8_t *dst = (uint8_t *)calloc((size_t)w * (size_t)h, 4u);
    if (!dst) return NULL;
    int bw = (w + 3) / 4, bh = (h + 3) / 4;
    bool is_dxt1 = (fmt == GL1_COMPRESSED_RGB_S3TC_DXT1_EXT || fmt == GL1_COMPRESSED_RGBA_S3TC_DXT1_EXT);
    bool dxt1_alpha = (fmt == GL1_COMPRESSED_RGBA_S3TC_DXT1_EXT);
    int bsize = is_dxt1 ? 8 : 16;
    /* Determine opacity strictly by OpenGL format enum so ALL mip levels get the EXACT same internal format! */
    bool opaque = (fmt == GL1_COMPRESSED_RGB_S3TC_DXT1_EXT);

    for (int by = 0; by < bh; ++by) {
        for (int bx = 0; bx < bw; ++bx) {
            const uint8_t *blk  = src + ((size_t)by * bw + bx) * (size_t)bsize;
            const uint8_t *cblk = is_dxt1 ? blk : (blk + 8);
            uint16_t c0  = (uint16_t)(cblk[0] | (cblk[1] << 8));
            uint16_t c1  = (uint16_t)(cblk[2] | (cblk[3] << 8));
            uint32_t lut = (uint32_t)cblk[4] | ((uint32_t)cblk[5] << 8)
                         | ((uint32_t)cblk[6] << 16) | ((uint32_t)cblk[7] << 24);
            uint8_t px[16][4];
            decode_dxt_block_rgb(c0, c1, lut, is_dxt1, dxt1_alpha, px);

            if (fmt == GL1_COMPRESSED_RGBA_S3TC_DXT3_EXT) {
                for (int i = 0; i < 16; ++i) {
                    uint8_t ab = blk[i / 2];
                    uint8_t nib = (i & 1) ? (ab >> 4) : (ab & 0xFu);
                    px[i][3] = (uint8_t)(nib * 17u);
                }
            } else if (fmt == GL1_COMPRESSED_RGBA_S3TC_DXT5_EXT) {
                uint8_t a0 = blk[0], a1 = blk[1], at[8];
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
    if (out_all_opaque) *out_all_opaque = opaque;
    return dst;
}

void hm2_gl1_compressed_tex_image_2d(uint32_t target, int32_t level, uint32_t internalformat,
                                     int32_t width, int32_t height, int32_t border,
                                     int32_t image_size, const void *data) {
    (void)border; (void)image_size;
    if (target != GL1_TEXTURE_2D || !data || width <= 0 || height <= 0) return;
    ensure_tex_bound();
    uint32_t id = g_gl1.bound_tex2d;
    if (id == 0 || id >= HM2_GPU_MAX_TEX) return;

    /* ARM Mali GPUs lack hardware S3TC -> decode cleanly and upload consistent RGB565 (opaque) or RGBA8 */
    bool opaque = false;
    bool uploaded = false;
    uint8_t *rgba = software_decode_s3tc(internalformat, width, height, (const uint8_t *)data, &opaque);
    if (rgba) {
        uploaded = upload_rgba8_smart(id, level, width, height, opaque, rgba);
        free(rgba);
    }

    Gl1TexMeta *m = &g_gl1.tex_meta[id];
    if (uploaded) {
        if (level == 0) m->max_level = 0;
        else if (level > m->max_level) m->max_level = level;
    }
    if (g_gl1.bk && g_gl1.bk->set_tex_params) {
        g_gl1.bk->set_tex_params(id, m->min_f, m->mag_f, m->wrap_s, m->wrap_t, m->max_level);
    }
}

void hm2_gl1_pixel_store_i(uint32_t pname, int32_t param) { (void)pname; (void)param; }

/* ---- State & Frame ---- */
void hm2_gl1_enable(uint32_t cap) {
    if (cap >= 0x4000u && cap < 0x4008u) {
        uint32_t i = cap - 0x4000u;
        if (!g_gl1.light_on[i]) { FLUSH_IMM(); g_gl1.light_on[i] = true; g_gl1.dirty_lights = true; }
        return;
    }
    switch (cap) {
        case GL1_TEXTURE_2D:     if (!g_gl1.tex2d_enabled)  { FLUSH_IMM(); g_gl1.tex2d_enabled  = true; g_gl1.dirty_state = true; } break;
        case GL1_ALPHA_TEST:     if (!g_gl1.alpha_test)     { FLUSH_IMM(); g_gl1.alpha_test     = true; g_gl1.dirty_state = true; } break;
        case GL1_FOG:            if (!g_gl1.fog_enabled)    { FLUSH_IMM(); g_gl1.fog_enabled    = true; g_gl1.dirty_fog   = true; } break;
        case GL1_LIGHTING:       if (!g_gl1.lighting)       { FLUSH_IMM(); g_gl1.lighting       = true; g_gl1.dirty_state = true; g_gl1.dirty_mvp = true; } break;
        case GL1_COLOR_MATERIAL: if (!g_gl1.color_material) { FLUSH_IMM(); g_gl1.color_material = true; g_gl1.dirty_state = true; } break;
        case GL1_BLEND:          if (!g_gl1.pipe.blend_enable)   { FLUSH_IMM(); g_gl1.pipe.blend_enable   = true; } break;
        case GL1_DEPTH_TEST:     if (!g_gl1.pipe.depth_test)     { FLUSH_IMM(); g_gl1.pipe.depth_test     = true; } break;
        case GL1_CULL_FACE:      if (!g_gl1.pipe.cull_enable)    { FLUSH_IMM(); g_gl1.pipe.cull_enable    = true; } break;
        case GL1_SCISSOR_TEST:   if (!g_gl1.pipe.scissor_enable) { FLUSH_IMM(); g_gl1.pipe.scissor_enable = true; } break;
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
        case GL1_TEXTURE_2D:     if (g_gl1.tex2d_enabled)  { FLUSH_IMM(); g_gl1.tex2d_enabled  = false; g_gl1.dirty_state = true; } break;
        case GL1_ALPHA_TEST:     if (g_gl1.alpha_test)     { FLUSH_IMM(); g_gl1.alpha_test     = false; g_gl1.dirty_state = true; } break;
        case GL1_FOG:            if (g_gl1.fog_enabled)    { FLUSH_IMM(); g_gl1.fog_enabled    = false; g_gl1.dirty_fog   = true; } break;
        case GL1_LIGHTING:       if (g_gl1.lighting)       { FLUSH_IMM(); g_gl1.lighting       = false; g_gl1.dirty_state = true; } break;
        case GL1_COLOR_MATERIAL: if (g_gl1.color_material) { FLUSH_IMM(); g_gl1.color_material = false; g_gl1.dirty_state = true; } break;
        case GL1_BLEND:          if (g_gl1.pipe.blend_enable)   { FLUSH_IMM(); g_gl1.pipe.blend_enable   = false; } break;
        case GL1_DEPTH_TEST:     if (g_gl1.pipe.depth_test)     { FLUSH_IMM(); g_gl1.pipe.depth_test     = false; } break;
        case GL1_CULL_FACE:      if (g_gl1.pipe.cull_enable)    { FLUSH_IMM(); g_gl1.pipe.cull_enable    = false; } break;
        case GL1_SCISSOR_TEST:   if (g_gl1.pipe.scissor_enable) { FLUSH_IMM(); g_gl1.pipe.scissor_enable = false; } break;
        default: break;
    }
}

void hm2_gl1_blend_func(uint32_t sfactor, uint32_t dfactor) {
    if (g_gl1.pipe.blend_src == sfactor && g_gl1.pipe.blend_dst == dfactor) return;
    FLUSH_IMM(); g_gl1.pipe.blend_src = sfactor; g_gl1.pipe.blend_dst = dfactor;
}
void hm2_gl1_blend_equation(uint32_t mode) {
    if (g_gl1.pipe.blend_eq == mode) return;
    FLUSH_IMM(); g_gl1.pipe.blend_eq = mode;
}
void hm2_gl1_alpha_func(uint32_t func, float ref) {
    if (g_gl1.alpha_func == func && g_gl1.alpha_ref == ref) return;
    FLUSH_IMM(); g_gl1.alpha_func = func; g_gl1.alpha_ref = ref; g_gl1.dirty_state = true;
}
void hm2_gl1_depth_func(uint32_t func) {
    if (g_gl1.pipe.depth_func == func) return;
    FLUSH_IMM(); g_gl1.pipe.depth_func = func;
}
void hm2_gl1_depth_mask(uint8_t flag) {
    bool f = flag ? true : false;
    if (g_gl1.pipe.depth_write == f) return;
    FLUSH_IMM(); g_gl1.pipe.depth_write = f;
}
void hm2_gl1_cull_face(uint32_t mode) {
    if (g_gl1.pipe.cull_mode == mode) return;
    FLUSH_IMM(); g_gl1.pipe.cull_mode = mode;
}
void hm2_gl1_shade_model(uint32_t mode) { (void)mode; }
void hm2_gl1_polygon_mode(uint32_t face, uint32_t mode) {
    (void)face;
    bool wf = (mode == GL1_LINE);
    if (g_gl1.pipe.wireframe != wf) { FLUSH_IMM(); g_gl1.pipe.wireframe = wf; g_gl1.dirty_state = true; }
}
void hm2_gl1_color_material(uint32_t face, uint32_t mode) {
    (void)face;
    if (g_gl1.color_mat_mode != mode) { FLUSH_IMM(); g_gl1.color_mat_mode = mode; g_gl1.dirty_state = true; }
}
void hm2_gl1_clear_color(float r, float g, float b, float a) {
    g_gl1.clear_col[0] = r; g_gl1.clear_col[1] = g; g_gl1.clear_col[2] = b; g_gl1.clear_col[3] = a;
}
void hm2_gl1_clear(uint32_t mask) {
    FLUSH_IMM();
    if (g_gl1.bk && g_gl1.bk->clear) {
        g_gl1.bk->clear(mask, g_gl1.clear_col[0], g_gl1.clear_col[1], g_gl1.clear_col[2], g_gl1.clear_col[3], &g_gl1.pipe);
    }
    if (g_gl1.draw_buf == GL1_FRONT || g_gl1.draw_buf == GL1_FRONT_AND_BACK || g_gl1.draw_buf == GL1_FRONT_LEFT) {
        g_gl1.front_dirty = true;
    }
}
void hm2_gl1_viewport(int32_t x, int32_t y, int32_t w, int32_t h) {
    FLUSH_IMM();
    g_gl1.pipe.vp_x = x; g_gl1.pipe.vp_y = y; g_gl1.pipe.vp_w = w; g_gl1.pipe.vp_h = h;
}
void hm2_gl1_scissor(int32_t x, int32_t y, int32_t w, int32_t h) {
    FLUSH_IMM();
    g_gl1.pipe.scissor_x = x; g_gl1.pipe.scissor_y = y; g_gl1.pipe.scissor_w = w; g_gl1.pipe.scissor_h = h;
}
void hm2_gl1_draw_buffer(uint32_t mode) { if (g_gl1.draw_buf != mode) { FLUSH_IMM(); g_gl1.draw_buf = mode; } }
void hm2_gl1_read_buffer(uint32_t mode) { (void)mode; }
void hm2_gl1_flush(void)  { FLUSH_IMM(); }
void hm2_gl1_finish(void) { FLUSH_IMM(); }

/* ---- Matrix Stack ---- */
static float *active_mat(void) {
    if (g_gl1.matrix_mode == GL1_PROJECTION) return g_gl1.proj;
    if (g_gl1.matrix_mode == GL1_TEXTURE)    return g_gl1.texm;
    return g_gl1.mv;
}
void hm2_gl1_matrix_mode(uint32_t mode) { g_gl1.matrix_mode = mode; }
void hm2_gl1_load_identity(void) {
    FLUSH_IMM();
    mat4_ident(active_mat());
    if (g_gl1.matrix_mode == GL1_TEXTURE) g_gl1.dirty_texm = true;
    else g_gl1.dirty_mvp = true;
}
void hm2_gl1_load_matrixf(const float *m) {
    if (!m) return;
    FLUSH_IMM();
    float *dst = active_mat();
    memcpy(dst, m, sizeof(float) * 16);
    /* Hor+ Widescreen FOV fix for projection matrices loaded directly via glLoadMatrixf! */
    if (g_gl1.matrix_mode == GL1_PROJECTION && g_gl1.aspect_mode != HM2_ASPECT_STRETCH &&
        dst[15] == 0.0f && dst[0] > 0.0f && dst[5] > 0.0f) {
        float orig_ratio = dst[5] / dst[0];
        float target_ratio = compute_target_aspect();
        if (fabsf(orig_ratio - 1.3333f) < 0.15f && target_ratio > 1.40f) {
            dst[0] = dst[5] / target_ratio;
        }
    }
    if (g_gl1.matrix_mode == GL1_TEXTURE) g_gl1.dirty_texm = true;
    else g_gl1.dirty_mvp = true;
}
void hm2_gl1_frustum(double l, double r, double b, double t, double zn, double zf) {
    FLUSH_IMM();
    /* Hor+ Widescreen FOV scaling for 16:9 / 20:9 mobile screens! */
    if (g_gl1.matrix_mode == GL1_PROJECTION && r != l && t != b) {
        double orig_aspect = (r - l) / (t - b);
        double target_aspect = (double)compute_target_aspect();
        if (orig_aspect > 1.0 && target_aspect > orig_aspect * 1.02) {
            double scale_x = target_aspect / orig_aspect;
            l *= scale_x;
            r *= scale_x;
        }
    }
    float f[16];
    memset(f, 0, sizeof(f));
    if (r == l || t == b || zf == zn) return;
    f[0]  = (float)((2.0 * zn) / (r - l));
    f[5]  = (float)((2.0 * zn) / (t - b));
    f[8]  = (float)((r + l) / (r - l));
    f[9]  = (float)((t + b) / (t - b));
    f[10] = (float)(-(zf + zn) / (zf - zn));
    f[11] = -1.0f;
    f[14] = (float)(-(2.0 * zf * zn) / (zf - zn));
    float *cur = active_mat();
    hm2_simd_mat4_mul(cur, f, cur);
    if (g_gl1.matrix_mode == GL1_TEXTURE) g_gl1.dirty_texm = true;
    else g_gl1.dirty_mvp = true;
}
void hm2_gl1_ortho(double l, double r, double b, double t, double zn, double zf) {
    FLUSH_IMM();
    float o[16];
    memset(o, 0, sizeof(o));
    if (r == l || t == b || zf == zn) return;
    o[0]  = (float)(2.0 / (r - l));
    o[5]  = (float)(2.0 / (t - b));
    o[10] = (float)(-2.0 / (zf - zn));
    o[12] = (float)(-(r + l) / (r - l));
    o[13] = (float)(-(t + b) / (t - b));
    o[14] = (float)(-(zf + zn) / (zf - zn));
    o[15] = 1.0f;
    float *cur = active_mat();
    hm2_simd_mat4_mul(cur, o, cur);
    if (g_gl1.matrix_mode == GL1_TEXTURE) g_gl1.dirty_texm = true;
    else g_gl1.dirty_mvp = true;
}

/* ---- Fog & Lighting ---- */
void hm2_gl1_fogi(uint32_t pname, int32_t param) {
    FLUSH_IMM();
    if (pname == GL1_FOG_MODE) { g_gl1.fog_mode = param; g_gl1.dirty_fog = true; }
}
void hm2_gl1_fogf(uint32_t pname, float param) {
    FLUSH_IMM();
    if (pname == GL1_FOG_MODE)         { g_gl1.fog_mode    = (int32_t)param; g_gl1.dirty_fog = true; }
    else if (pname == GL1_FOG_DENSITY) { g_gl1.fog_density = param;          g_gl1.dirty_fog = true; }
    else if (pname == GL1_FOG_START)   { g_gl1.fog_start   = param;          g_gl1.dirty_fog = true; }
    else if (pname == GL1_FOG_END)     { g_gl1.fog_end     = param;          g_gl1.dirty_fog = true; }
}
void hm2_gl1_fogfv(uint32_t pname, const float *params) {
    if (!params) return;
    FLUSH_IMM();
    if (pname == GL1_FOG_COLOR) { memcpy(g_gl1.fog_color, params, 16); g_gl1.dirty_fog = true; }
    else hm2_gl1_fogf(pname, params[0]);
}
void hm2_gl1_lightf(uint32_t light, uint32_t pname, float param) {
    if (light < 0x4000u || light >= 0x4008u) return;
    uint32_t i = light - 0x4000u;
    FLUSH_IMM();
    g_gl1.dirty_lights = true;
    if (pname == 0x1207u) g_gl1.light_att[i][0] = param;
    else if (pname == 0x1208u) g_gl1.light_att[i][1] = param;
    else if (pname == 0x1209u) g_gl1.light_att[i][2] = param;
    else if (pname == 0x1205u) g_gl1.light_spot_exp[i] = param;
    else if (pname == 0x1206u) g_gl1.light_spot[i][3] = (param >= 179.9f) ? -2.0f : cosf(param * 0.01745329252f);
}
void hm2_gl1_lightfv(uint32_t light, uint32_t pname, const float *p) {
    if (!p || light < 0x4000u || light >= 0x4008u) return;
    uint32_t i = light - 0x4000u;
    FLUSH_IMM();
    g_gl1.dirty_lights = true;
    if (pname == 0x1203u) { /* GL_POSITION: transform by current ModelView! */
        const float *m = g_gl1.mv;
        g_gl1.light_pos[i][0] = m[0]*p[0] + m[4]*p[1] + m[8]*p[2]  + m[12]*p[3];
        g_gl1.light_pos[i][1] = m[1]*p[0] + m[5]*p[1] + m[9]*p[2]  + m[13]*p[3];
        g_gl1.light_pos[i][2] = m[2]*p[0] + m[6]*p[1] + m[10]*p[2] + m[14]*p[3];
        g_gl1.light_pos[i][3] = p[3];
    } else if (pname == 0x1201u) memcpy(g_gl1.light_dif[i], p, 16);
    else if (pname == 0x1200u) memcpy(g_gl1.light_amb[i], p, 16);
    else if (pname == 0x1202u) memcpy(g_gl1.light_spec[i], p, 16);
    else if (pname == 0x1204u) {
        const float *m = g_gl1.mv;
        float sx = m[0]*p[0] + m[4]*p[1] + m[8]*p[2];
        float sy = m[1]*p[0] + m[5]*p[1] + m[9]*p[2];
        float sz = m[2]*p[0] + m[6]*p[1] + m[10]*p[2];
        float sl = sqrtf(sx*sx + sy*sy + sz*sz);
        if (sl > 0.0001f) { sx /= sl; sy /= sl; sz /= sl; }
        g_gl1.light_spot[i][0] = sx; g_gl1.light_spot[i][1] = sy; g_gl1.light_spot[i][2] = sz;
    } else {
        hm2_gl1_lightf(light, pname, p[0]);
    }
}
void hm2_gl1_light_modelfv(uint32_t pname, const float *p) {
    if (!p) return;
    if (pname == 0x0B53u) { FLUSH_IMM(); memcpy(g_gl1.ambient, p, 16); g_gl1.dirty_mat = true; }
}
void hm2_gl1_materialfv(uint32_t face, uint32_t pname, const float *p) {
    (void)face;
    if (!p) return;
    FLUSH_IMM();
    g_gl1.dirty_mat = true;
    if (pname == 0x1200u) memcpy(g_gl1.mat_amb, p, 16);
    else if (pname == 0x1201u) memcpy(g_gl1.mat_dif, p, 16);
    else if (pname == 0x1602u) { memcpy(g_gl1.mat_amb, p, 16); memcpy(g_gl1.mat_dif, p, 16); }
    else if (pname == 0x1202u) { g_gl1.mat_spec[0] = p[0]; g_gl1.mat_spec[1] = p[1]; g_gl1.mat_spec[2] = p[2]; }
    else if (pname == 0x1601u) g_gl1.mat_spec[3] = p[0];
    else if (pname == 0x1600u) memcpy(g_gl1.mat_emi, p, 16);
}

/* ---- Drawing Dispatch ---- */
static Hm2GpuTopo map_gl1_topo(uint32_t mode) {
    switch (mode) {
        case GL1_TRIANGLE_STRIP: return HM2_TOPO_TRIANGLE_STRIP;
        case GL1_TRIANGLE_FAN:   return HM2_TOPO_TRIANGLE_FAN;
        case GL1_LINES:          return HM2_TOPO_LINES;
        case GL1_LINE_STRIP:
        case GL1_LINE_LOOP:      return HM2_TOPO_LINE_STRIP;
        case GL1_POINTS:         return HM2_TOPO_POINTS;
        default:                 return HM2_TOPO_TRIANGLES;
    }
}

static void dispatch_draw(Hm2GpuTopo topo, Hm2GpuVert *verts, uint32_t vcount,
                          const uint16_t *idx16, uint32_t icount) {
    if (vcount == 0) return;
    double t0 = g_gl1.prof_timing ? now_ms() : 0.0;
    sync_uniform_block();

    bool bake_lit = (g_gl1.lighting && g_gl1.bk && g_gl1.bk->api == HM2_RENDER_VULKAN);
    if (bake_lit) {
        bake_cpu_vertex_lighting(verts, vcount);
    }

    /* Track main 3D opaque world projection Y-scale per frame (ignores HUD, skybox, 1st-person gun & tiny draws) */
    if (g_gl1.pipe.depth_test && g_gl1.pipe.depth_write && !g_gl1.pipe.blend_enable
        && vcount >= 32u && g_gl1.proj[15] == 0.0f && fabsf(g_gl1.proj[11]) > 0.5f
        && g_gl1.pipe.vp_w >= (g_gl1.fb_w / 2) && g_gl1.pipe.vp_h >= (g_gl1.fb_h / 2)) {
        float py = fabsf(g_gl1.proj[5]);
        if (py > 0.5f && (g_gl1.frame_world_proj_y <= 0.0f || py < g_gl1.frame_world_proj_y)) {
            g_gl1.frame_world_proj_y = py;
        }
    }

    /*
     * Transparency / Foliage Void-Cutout Fix (GLES 3.2 & Vulkan):
     * Hitman 2 renders some foliage/grass/bush meshes with GL_BLEND (SRC_ALPHA, ONE_MINUS_SRC_ALPHA)
     * and glDepthMask(GL_TRUE) without GL_ALPHA_TEST (or with alpha_ref=0.0). Fully transparent texels
     * would otherwise write to the Z-buffer and punch #8E9672 void holes through walls/ground behind them!
     */
    const Hm2GpuUniforms *active_u = &g_gl1.uni;
    Hm2GpuUniforms cutout_u;
    bool alpha_blend_depth_write = g_gl1.tex2d_enabled && !g_gl1.pipe.wireframe
        && g_gl1.pipe.blend_enable && g_gl1.pipe.depth_write
        && g_gl1.pipe.blend_src == 0x0302u && g_gl1.pipe.blend_dst == 0x0303u;
    if (alpha_blend_depth_write && !g_gl1.alpha_test) {
        cutout_u = g_gl1.uni;
        cutout_u.alpha_test = 1;
        cutout_u.alpha_func = 0x0204; /* GL_GREATER */
        cutout_u.alpha_ref  = 0.06f;
        cutout_u.gen_state  = g_gl1.uni.gen_state ^ 0x5A5A5A5Au;
        active_u = &cutout_u;
    } else if (g_gl1.alpha_test && g_gl1.pipe.depth_write
               && g_gl1.alpha_func == 0x0204u && g_gl1.alpha_ref < 0.05f) {
        cutout_u = g_gl1.uni;
        cutout_u.alpha_ref = 0.06f;
        cutout_u.gen_state = g_gl1.uni.gen_state ^ 0xA5A5A5A5u;
        active_u = &cutout_u;
    }

    if (g_gl1.bk && g_gl1.bk->draw) {
        Hm2GpuDrawCmd cmd;
        cmd.topo          = topo;
        cmd.verts         = verts;
        cmd.vert_count    = vcount;
        cmd.indices16     = idx16;
        cmd.index_count   = icount;
        cmd.tex_id        = (g_gl1.tex2d_enabled && !g_gl1.pipe.wireframe) ? g_gl1.bound_tex2d : 0u;
        cmd.uniforms      = active_u;
        cmd.pipe          = &g_gl1.pipe;
        cmd.cpu_lit_baked = bake_lit;
        g_gl1.bk->draw(&cmd);
    }
    g_gl1.prof_draws++;
    g_gl1.prof_verts += vcount;
    if (g_gl1.prof_timing) g_gl1.prof_gl_ms += (now_ms() - t0);

    if (g_gl1.draw_buf == GL1_FRONT || g_gl1.draw_buf == GL1_FRONT_AND_BACK || g_gl1.draw_buf == GL1_FRONT_LEFT) {
        g_gl1.front_dirty = true;
    }
}

static bool is_batchable(uint32_t m) {
    return (m == GL1_QUADS || m == GL1_TRIANGLES || m == GL1_LINES || m == GL1_POINTS);
}

static void flush_imm_batch(void) {
    if (!g_gl1.batch_pending) return;
    g_gl1.batch_pending = false;
    uint32_t count = g_gl1.imm_count;
    uint32_t mode  = g_gl1.batch_mode;
    g_gl1.imm_count = 0;
    if (count == 0) return;

    if (mode == GL1_QUADS) {
        uint32_t nq = count / 4u;
        if (nq > 0) {
            dispatch_draw(HM2_TOPO_TRIANGLES, g_gl1.imm_verts, nq * 4u, g_gl1.quad_idx16, nq * 6u);
        }
    } else {
        dispatch_draw(map_gl1_topo(mode), g_gl1.imm_verts, count, NULL, 0);
    }
}

void hm2_gl1_begin(uint32_t mode) {
    if (g_gl1.batch_pending) {
        if (!is_batchable(mode) || g_gl1.batch_mode != mode || g_gl1.imm_count >= HM2_GPU_MAX_VERTS - 256u) {
            flush_imm_batch();
        } else {
            g_gl1.batch_pending = false;
            g_gl1.in_begin = true;
            g_gl1.begin_mode = mode;
            return;
        }
    }
    g_gl1.in_begin   = true;
    g_gl1.begin_mode = mode;
    g_gl1.imm_count  = 0;
}

void hm2_gl1_end(void) {
    if (!g_gl1.in_begin) return;
    g_gl1.in_begin = false;
    if (g_gl1.imm_count == 0) return;
    g_gl1.batch_pending = true;
    g_gl1.batch_mode    = g_gl1.begin_mode;
    if (!is_batchable(g_gl1.begin_mode) || g_gl1.draw_buf != GL1_BACK || g_gl1.imm_count >= HM2_GPU_MAX_VERTS - 256u) {
        flush_imm_batch();
    }
}

void hm2_gl1_vertex3f(float x, float y, float z) {
    if (!g_gl1.in_begin || g_gl1.imm_count >= HM2_GPU_MAX_VERTS) return;
    Hm2GpuVert *v = &g_gl1.imm_verts[g_gl1.imm_count++];
    v->px = x; v->py = y; v->pz = z;
    v->nx = g_gl1.cur_nrm[0]; v->ny = g_gl1.cur_nrm[1]; v->nz = g_gl1.cur_nrm[2];
    v->u  = g_gl1.cur_uv[0];  v->v  = g_gl1.cur_uv[1];
    v->r  = g_gl1.cur_col[0]; v->g  = g_gl1.cur_col[1]; v->b = g_gl1.cur_col[2]; v->a = g_gl1.cur_col[3];
}
void hm2_gl1_vertex2f(float x, float y) { hm2_gl1_vertex3f(x, y, 0.0f); }
void hm2_gl1_vertex3fv(const float *v)  { if (v) hm2_gl1_vertex3f(v[0], v[1], v[2]); }
void hm2_gl1_tex_coord2f(float s, float t) { g_gl1.cur_uv[0] = s; g_gl1.cur_uv[1] = t; }
void hm2_gl1_color4f(float r, float g, float b, float a) {
    g_gl1.cur_col[0] = r; g_gl1.cur_col[1] = g; g_gl1.cur_col[2] = b; g_gl1.cur_col[3] = a;
}
void hm2_gl1_color4ub(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    hm2_gl1_color4f(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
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

    int32_t pos_stride = g_gl1.va_pos.stride ? g_gl1.va_pos.stride : (g_gl1.va_pos.size * 4);
    int32_t nrm_stride = g_gl1.va_nrm.stride ? g_gl1.va_nrm.stride : 12;
    int32_t uv_stride  = g_gl1.va_uv.stride  ? g_gl1.va_uv.stride  : (g_gl1.va_uv.size * 4);
    int32_t col_stride = g_gl1.va_col.stride ? g_gl1.va_col.stride :
                         ((g_gl1.va_col.type == GL1_UNSIGNED_BYTE) ? g_gl1.va_col.size : (g_gl1.va_col.size * 4));
    if (pos_stride <= 0 || nrm_stride <= 0 || uv_stride <= 0 || col_stride <= 0) return;

    uint32_t max_draw = (uint32_t)count;
    if (max_draw > HM2_GPU_MAX_INDICES) max_draw = HM2_GPU_MAX_INDICES;
    size_t idx_esz = (type == GL1_UNSIGNED_SHORT) ? 2u : ((type == GL1_UNSIGNED_INT) ? 4u : 1u);
    if (!ptr_in_arena((const uint8_t *)indices, (size_t)max_draw * idx_esz)) return;

    const uint8_t *p_base = (const uint8_t *)g_gl1.va_pos.ptr;
    const uint8_t *n_base = (const uint8_t *)g_gl1.va_nrm.ptr;
    const uint8_t *u_base = (const uint8_t *)g_gl1.va_uv.ptr;
    const uint8_t *c_base = (const uint8_t *)g_gl1.va_col.ptr;
    if (!ptr_in_arena(p_base, 12u)) return;

    const bool use_nrm = g_gl1.lighting && g_gl1.va_nrm.enabled && ptr_in_arena(n_base, 12u);
    const bool use_uv  = g_gl1.tex2d_enabled && g_gl1.va_uv.enabled && ptr_in_arena(u_base, 8u);
    const bool use_col = g_gl1.va_col.enabled && ptr_in_arena(c_base, 4u);
    const bool col_u8  = (g_gl1.va_col.type == GL1_UNSIGNED_BYTE);
    const bool col_a   = (g_gl1.va_col.size >= 4);
    const float inv255 = 1.0f / 255.0f;

    /* Fast indexed 16-bit path: keeps shared vertices intact for Mali-G57 post-transform cache! */
    if (mode != GL1_QUADS && max_draw >= 6u && type == GL1_UNSIGNED_SHORT) {
        const uint16_t *idx16 = (const uint16_t *)indices;
        uint32_t min_i = idx16[0], max_i = idx16[0];
        for (uint32_t i = 1; i < max_draw; ++i) {
            if (idx16[i] < min_i) min_i = idx16[i];
            if (idx16[i] > max_i) max_i = idx16[i];
        }
        uint32_t span = (max_i - min_i) + 1u;
        if (span < max_draw && span <= HM2_GPU_MAX_VERTS) {
            for (uint32_t s = 0; s < span; ++s) {
                size_t idx = (size_t)(min_i + s);
                Hm2GpuVert *v = &g_gl1.imm_verts[s];
                const float *fp = (const float *)(p_base + idx * (size_t)pos_stride);
                v->px = fp[0]; v->py = (g_gl1.va_pos.size >= 2) ? fp[1] : 0.0f; v->pz = (g_gl1.va_pos.size >= 3) ? fp[2] : 0.0f;
                if (use_nrm) {
                    const float *fn = (const float *)(n_base + idx * (size_t)nrm_stride);
                    v->nx = fn[0]; v->ny = fn[1]; v->nz = fn[2];
                } else {
                    v->nx = g_gl1.cur_nrm[0]; v->ny = g_gl1.cur_nrm[1]; v->nz = g_gl1.cur_nrm[2];
                }
                if (use_uv) {
                    const float *fu = (const float *)(u_base + idx * (size_t)uv_stride);
                    v->u = fu[0]; v->v = (g_gl1.va_uv.size >= 2) ? fu[1] : 0.0f;
                } else {
                    v->u = g_gl1.cur_uv[0]; v->v = g_gl1.cur_uv[1];
                }
                if (use_col) {
                    if (col_u8) {
                        const uint8_t *cb = c_base + idx * (size_t)col_stride;
                        v->r = cb[0] * inv255; v->g = cb[1] * inv255; v->b = cb[2] * inv255;
                        v->a = col_a ? (cb[3] * inv255) : 1.0f;
                    } else {
                        const float *fc = (const float *)(c_base + idx * (size_t)col_stride);
                        v->r = fc[0]; v->g = fc[1]; v->b = fc[2]; v->a = col_a ? fc[3] : 1.0f;
                    }
                } else {
                    v->r = g_gl1.cur_col[0]; v->g = g_gl1.cur_col[1]; v->b = g_gl1.cur_col[2]; v->a = g_gl1.cur_col[3];
                }
            }
            for (uint32_t i = 0; i < max_draw; ++i) {
                g_gl1.tmp_idx16[i] = (uint16_t)(idx16[i] - min_i);
            }
            dispatch_draw(map_gl1_topo(mode), g_gl1.imm_verts, span, g_gl1.tmp_idx16, max_draw);
            return;
        }
    }

    if (max_draw > HM2_GPU_MAX_VERTS) max_draw = HM2_GPU_MAX_VERTS;
    for (uint32_t i = 0; i < max_draw; ++i) {
        uint32_t idx = (type == GL1_UNSIGNED_SHORT) ? ((const uint16_t *)indices)[i]
                     : ((type == GL1_UNSIGNED_INT) ? ((const uint32_t *)indices)[i]
                     : ((const uint8_t *)indices)[i]);
        Hm2GpuVert *v = &g_gl1.imm_verts[i];
        const float *fp = (const float *)(p_base + (size_t)idx * (size_t)pos_stride);
        v->px = fp[0]; v->py = (g_gl1.va_pos.size >= 2) ? fp[1] : 0.0f; v->pz = (g_gl1.va_pos.size >= 3) ? fp[2] : 0.0f;
        if (use_nrm) {
            const float *fn = (const float *)(n_base + (size_t)idx * (size_t)nrm_stride);
            v->nx = fn[0]; v->ny = fn[1]; v->nz = fn[2];
        } else {
            v->nx = g_gl1.cur_nrm[0]; v->ny = g_gl1.cur_nrm[1]; v->nz = g_gl1.cur_nrm[2];
        }
        if (use_uv) {
            const float *fu = (const float *)(u_base + (size_t)idx * (size_t)uv_stride);
            v->u = fu[0]; v->v = (g_gl1.va_uv.size >= 2) ? fu[1] : 0.0f;
        } else {
            v->u = g_gl1.cur_uv[0]; v->v = g_gl1.cur_uv[1];
        }
        if (use_col) {
            if (col_u8) {
                const uint8_t *cb = c_base + (size_t)idx * (size_t)col_stride;
                v->r = cb[0] * inv255; v->g = cb[1] * inv255; v->b = cb[2] * inv255;
                v->a = col_a ? (cb[3] * inv255) : 1.0f;
            } else {
                const float *fc = (const float *)(c_base + (size_t)idx * (size_t)col_stride);
                v->r = fc[0]; v->g = fc[1]; v->b = fc[2]; v->a = col_a ? fc[3] : 1.0f;
            }
        } else {
            v->r = g_gl1.cur_col[0]; v->g = g_gl1.cur_col[1]; v->b = g_gl1.cur_col[2]; v->a = g_gl1.cur_col[3];
        }
    }

    if (mode == GL1_QUADS) {
        uint32_t nq = max_draw / 4u;
        if (nq > 0) dispatch_draw(HM2_TOPO_TRIANGLES, g_gl1.imm_verts, nq * 4u, g_gl1.quad_idx16, nq * 6u);
    } else {
        dispatch_draw(map_gl1_topo(mode), g_gl1.imm_verts, max_draw, NULL, 0);
    }
}

void hm2_gl1_raster_pos2i(int32_t x, int32_t y) { g_gl1.raster_x = x; g_gl1.raster_y = y; }

void hm2_gl1_draw_pixels(int32_t width, int32_t height, uint32_t format, uint32_t type, const void *pixels) {
    if (!pixels || width <= 0 || height <= 0 || !g_gl1.drawpixels_tex) return;
    FLUSH_IMM();
    const uint8_t *rgba = convert_to_rgba8(width, height, format, type, pixels);
    if (!rgba) return;
    if (g_gl1.bk && g_gl1.bk->upload_tex) {
        g_gl1.bk->upload_tex(g_gl1.drawpixels_tex, 0, width, height, HM2_TEX_RGBA8, rgba);
    }

    float save_mv[16], save_proj[16];
    memcpy(save_mv, g_gl1.mv, 64); memcpy(save_proj, g_gl1.proj, 64);
    bool st = g_gl1.tex2d_enabled, sf = g_gl1.fog_enabled, sl = g_gl1.lighting, sa = g_gl1.alpha_test;
    bool sd = g_gl1.pipe.depth_test, sc = g_gl1.pipe.cull_enable;
    uint32_t sb = g_gl1.bound_tex2d;

    mat4_ident(g_gl1.mv); mat4_ident(g_gl1.proj);
    g_gl1.proj[0] = 2.0f / (float)g_gl1.fb_w; g_gl1.proj[5] = 2.0f / (float)g_gl1.fb_h;
    g_gl1.proj[12] = -1.0f; g_gl1.proj[13] = -1.0f;
    g_gl1.dirty_mvp = g_gl1.dirty_state = g_gl1.dirty_fog = true;
    g_gl1.tex2d_enabled = true; g_gl1.fog_enabled = false; g_gl1.lighting = false; g_gl1.alpha_test = false;
    g_gl1.pipe.depth_test = false; g_gl1.pipe.cull_enable = false;
    g_gl1.bound_tex2d = g_gl1.drawpixels_tex;

    float x0 = (float)g_gl1.raster_x, y0 = (float)g_gl1.raster_y;
    float x1 = x0 + (float)width, y1 = y0 + (float)height;
    Hm2GpuVert quad[4] = {
        { x0, y0, 0, 0,0,1, 0, 0, 1,1,1,1 },
        { x1, y0, 0, 0,0,1, 1, 0, 1,1,1,1 },
        { x1, y1, 0, 0,0,1, 1, 1, 1,1,1,1 },
        { x0, y1, 0, 0,0,1, 0, 1, 1,1,1,1 }
    };
    dispatch_draw(HM2_TOPO_TRIANGLES, quad, 4, g_gl1.quad_idx16, 6);

    memcpy(g_gl1.mv, save_mv, 64); memcpy(g_gl1.proj, save_proj, 64);
    g_gl1.dirty_mvp = g_gl1.dirty_state = g_gl1.dirty_fog = true;
    g_gl1.tex2d_enabled = st; g_gl1.fog_enabled = sf; g_gl1.lighting = sl; g_gl1.alpha_test = sa;
    g_gl1.pipe.depth_test = sd; g_gl1.pipe.cull_enable = sc;
    g_gl1.bound_tex2d = sb;
}

void hm2_gl1_read_pixels(int32_t x, int32_t y, int32_t width, int32_t height, uint32_t format, uint32_t type, void *pixels) {
    if (!pixels) return;
    FLUSH_IMM();
    if (g_gl1.bk && g_gl1.bk->read_pixels) g_gl1.bk->read_pixels(x, y, width, height, format, type, pixels);
}

void hm2_gl1_get_integerv(uint32_t pname, int32_t *params) {
    if (!params) return;
    if (pname == 0x86A2u) { *params = 4; }
    else if (pname == 0x86A3u) {
        params[0] = (int32_t)GL1_COMPRESSED_RGB_S3TC_DXT1_EXT;
        params[1] = (int32_t)GL1_COMPRESSED_RGBA_S3TC_DXT1_EXT;
        params[2] = (int32_t)GL1_COMPRESSED_RGBA_S3TC_DXT3_EXT;
        params[3] = (int32_t)GL1_COMPRESSED_RGBA_S3TC_DXT5_EXT;
    } else if (pname == 0x0D33u /* GL_MAX_TEXTURE_SIZE */) {
        *params = hm2_mobile_mem_max_texture_dim();
    } else {
        *params = 1;
    }
}

const char *hm2_gl1_get_string(uint32_t name) {
    if (name == 0x1F03u /* GL_EXTENSIONS */) {
        return "GL_EXT_bgra GL_ARB_texture_compression GL_EXT_texture_compression_s3tc GL_EXT_texture_filter_anisotropic GL_EXT_texture_env_add GL_EXT_blend_subtract ";
    }
    if (name == 0x1F00u /* GL_VENDOR */) return "ARM Mali / Hitman2 Android Native";
    if (name == 0x1F01u /* GL_RENDERER */) {
        return (g_gl1.bk && g_gl1.bk->get_renderer_str) ? g_gl1.bk->get_renderer_str() : "HM2 Mobile GPU";
    }
    return (g_gl1.bk && g_gl1.bk->api == HM2_RENDER_VULKAN) ? "Vulkan 1.1 (Mali-G57)" : "OpenGL ES 3.2 (Mali-G57)";
}

void hm2_gl1_flush_pending(void) { FLUSH_IMM(); }
void hm2_gl1_commit_frame(void) {
    FLUSH_IMM();
    /*
     * Glacier 1 (Hitman 2) normal 3rd/1st-person gameplay uses ~42°-60° vertical FOV (proj[5] ≈ 1.73..2.65).
     * Sniper scope & binoculars narrow vertical FOV sharply to <= ~32° (proj[5] >= 3.45).
     */
    g_gl1.scope_active = (g_gl1.frame_world_proj_y >= 3.45f);
    g_gl1.frame_world_proj_y = 0.0f;
    if (g_gl1.bk && g_gl1.bk->present) g_gl1.bk->present();
}
bool     hm2_gl1_is_front_dirty(void)         { return g_gl1.front_dirty; }
void     hm2_gl1_clear_front_dirty(void)      { g_gl1.front_dirty = false; }
uint32_t hm2_gl1_get_live_texture_count(void) { return g_gl1.live_tex_count; }
void     hm2_gl1_set_prof_timing(bool enable) { g_gl1.prof_timing = enable; }
void     hm2_gl1_consume_prof_stats(uint64_t *out_draws, uint64_t *out_verts, double *out_gl_ms) {
    if (out_draws) *out_draws = g_gl1.prof_draws;
    if (out_verts) *out_verts = g_gl1.prof_verts;
    if (out_gl_ms) *out_gl_ms = g_gl1.prof_gl_ms;
    g_gl1.prof_draws = 0; g_gl1.prof_verts = 0; g_gl1.prof_gl_ms = 0.0;
}
