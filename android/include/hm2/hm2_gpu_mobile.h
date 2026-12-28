/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_gpu_mobile.h — Unified Mobile GPU Backend Contract (OpenGL ES 3.2 & Vulkan 1.1+ for ARM Mali)
 */
#ifndef HM2_GPU_MOBILE_H
#define HM2_GPU_MOBILE_H

#include "hm2/hm2_types.h"
#include "hm2/hm2_config.h"
#include "hm2/hm2_mobile_mem.h"

#define HM2_GPU_MAX_VERTS   32768u
#define HM2_GPU_MAX_INDICES 65536u
#define HM2_GPU_MAX_TEX     4096u

typedef struct Hm2GpuVert {
    float px, py, pz;
    float nx, ny, nz;
    float u, v;
    float r, g, b, a;
} Hm2GpuVert;

typedef enum Hm2GpuTexFmt {
    HM2_TEX_RGBA8    = 0, /* 32-bit RGBA8888 (alpha textures) */
    HM2_TEX_RGB565   = 1, /* 16-bit RGB565 (opaque textures -> 50% Mali VRAM & bandwidth!) */
    HM2_TEX_RGBA4444 = 2  /* 16-bit RGBA4444 (low-RAM critical fallback) */
} Hm2GpuTexFmt;

typedef enum Hm2GpuTopo {
    HM2_TOPO_TRIANGLES      = 0,
    HM2_TOPO_TRIANGLE_STRIP = 1,
    HM2_TOPO_TRIANGLE_FAN   = 2,
    HM2_TOPO_LINES          = 3,
    HM2_TOPO_LINE_STRIP     = 4,
    HM2_TOPO_POINTS         = 5
} Hm2GpuTopo;

typedef struct Hm2GpuUniforms {
    float   mvp[16];
    float   mv[16];
    float   nrm_mat[9];
    float   tex_mat[16];
    int32_t use_tex;
    int32_t tex_env;      /* 0=modulate, 1=replace, 2=add, 3=decal */
    int32_t alpha_test;
    int32_t alpha_func;
    float   alpha_ref;
    int32_t fog_enabled;
    int32_t fog_mode;
    float   fog_start;
    float   fog_end;
    float   fog_density;
    float   fog_color[4];
    int32_t lighting;
    int32_t color_mat_mode;
    float   ambient[4];
    float   mat_amb[4];
    float   mat_dif[4];
    float   mat_spec[4];
    float   mat_emi[4];
    float   light_pos[8][4];
    float   light_dif[8][4];
    float   light_amb[8][4];
    float   light_spec[8][4];
    float   light_att[8][4];
    float   light_spot[8][4];
    uint32_t gen_mvp;
    uint32_t gen_texm;
    uint32_t gen_state;
    uint32_t gen_fog;
    uint32_t gen_mat;
    uint32_t gen_lights;
} Hm2GpuUniforms;

typedef struct Hm2GpuPipelineState {
    bool     blend_enable;
    uint32_t blend_src;
    uint32_t blend_dst;
    uint32_t blend_eq;
    bool     depth_test;
    bool     depth_write;
    uint32_t depth_func;
    bool     cull_enable;
    uint32_t cull_mode;
    bool     scissor_enable;
    int32_t  scissor_x, scissor_y, scissor_w, scissor_h;
    int32_t  vp_x, vp_y, vp_w, vp_h;
    int32_t  logical_w, logical_h; /* Game's logical framebuffer dimensions for exact viewport scaling */
    bool     wireframe;
} Hm2GpuPipelineState;

typedef struct Hm2GpuDrawCmd {
    Hm2GpuTopo                topo;
    const Hm2GpuVert         *verts;
    uint32_t                  vert_count;
    const uint16_t           *indices16;  /* NULL => non-indexed DrawArrays */
    uint32_t                  index_count;
    uint32_t                  tex_id;     /* 0 => bound white fallback texture */
    const Hm2GpuUniforms     *uniforms;
    const Hm2GpuPipelineState *pipe;
    bool                      cpu_lit_baked; /* True if 8-light vertex colors already baked into verts */
} Hm2GpuDrawCmd;

typedef struct Hm2GpuBackend {
    const char *name;
    Hm2RenderApi api;
    bool (*init)(void *native_window, int fb_w, int fb_h, const char *cache_dir);
    void (*shutdown)(void);
    void (*resize)(int fb_w, int fb_h);
    void (*on_surface_destroyed)(void);
    bool (*on_surface_created)(void *native_window, int fb_w, int fb_h);
    void (*set_render_scale)(float scale);
    void (*clear)(uint32_t mask, float r, float g, float b, float a, const Hm2GpuPipelineState *pipe);
    void (*create_tex)(uint32_t id);
    void (*delete_tex)(uint32_t id);
    void (*upload_tex)(uint32_t id, int level, int w, int h, Hm2GpuTexFmt fmt, const void *pixels);
    void (*upload_tex_sub)(uint32_t id, int level, int x, int y, int w, int h, Hm2GpuTexFmt fmt, const void *pixels);
    void (*set_tex_params)(uint32_t id, uint32_t min_f, uint32_t mag_f, uint32_t wrap_s, uint32_t wrap_t, int32_t max_level);
    void (*draw)(const Hm2GpuDrawCmd *cmd);
    void (*present)(void);
    void (*read_pixels)(int x, int y, int w, int h, uint32_t format, uint32_t type, void *pixels);
    void (*trim_memory)(Hm2MemPressureLevel level);
    const char *(*get_renderer_str)(void);
} Hm2GpuBackend;

/* Native Mobile Platform Hooks (called from Android JNI / Bridge before hm2_gl1_init) */
void hm2_mobile_gpu_configure(void *native_window, Hm2RenderApi preferred_api, const char *cache_dir);
void hm2_mobile_gpu_on_surface_destroyed(void);
void hm2_mobile_gpu_on_surface_created(void *native_window, int fb_w, int fb_h);
Hm2RenderApi hm2_mobile_gpu_get_active_api(void);
void hm2_mobile_gpu_set_render_scale(float scale);
uint64_t hm2_mobile_gpu_get_vram_bytes(void);
bool hm2_gl1_is_scope_active(void);

/* Backend singletons */
const Hm2GpuBackend *hm2_gpu_backend_gles32(void);
const Hm2GpuBackend *hm2_gpu_backend_vulkan(void);

#endif /* HM2_GPU_MOBILE_H */
